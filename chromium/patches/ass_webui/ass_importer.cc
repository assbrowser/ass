// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_importer.h"

#include <algorithm>
#include <fcntl.h>
#include <map>
#include <set>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

// Existing Chromium DB tag accepted by sql/histograms.xml consteval check.
inline constexpr sql::Database::Tag kImporterDbTag{"FirefoxImporter"};
constexpr size_t kMaxImportBytes = 16 * 1024 * 1024;
constexpr size_t kMaxBookmarksPerImport = 10000;
constexpr size_t kMaxHistoryPerImport = 2000;
constexpr double kCoreDataEpochOffsetSeconds = 978307200.0;

base::FilePath ResolveHomeDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::optional<std::string> home = env->GetVar("CFFIXED_USER_HOME");
  if (!home || home->empty()) {
    home = env->GetVar("HOME");
  }
  if (!home || home->empty()) {
    return base::FilePath();
  }
  return base::FilePath::FromUTF8Unsafe(*home);
}

bool IsImportableHttpUrl(const GURL& url) {
  return url.is_valid() && url.SchemeIsHTTPOrHTTPS() &&
         url.spec().size() <= 2048;
}

bool CopySqliteWithSidecars(const base::FilePath& src,
                            const base::FilePath& dst) {
  if (!base::PathExists(src) || !base::CopyFile(src, dst)) {
    return false;
  }
  for (const char* suffix : {"-wal", "-shm", "-journal"}) {
    base::FilePath side_src(src.value() + suffix);
    if (base::PathExists(side_src)) {
      base::CopyFile(side_src, base::FilePath(dst.value() + suffix));
    }
  }
  return true;
}

bool ApplyRustImportJsonResult(std::string_view result_json,
                               BrowserImportData* data,
                               std::set<std::string>* seen_urls) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(result_json, base::JSON_PARSE_RFC);
  const base::DictValue* dict = parsed ? parsed->GetIfDict() : nullptr;
  if (!dict) {
    return false;
  }

  if (const base::ListValue* bm = dict->FindList("bookmarks")) {
    for (const base::Value& entry : *bm) {
      if (data->bookmarks.size() >= kMaxBookmarksPerImport) {
        break;
      }
      const base::DictValue* d = entry.GetIfDict();
      const std::string* raw_url = d ? d->FindString("url") : nullptr;
      if (!raw_url) {
        continue;
      }
      GURL gurl(*raw_url);
      if (!IsImportableHttpUrl(gurl) || !seen_urls->insert(gurl.spec()).second) {
        continue;
      }
      const std::string* title = d->FindString("title");
      const std::string* folder = d->FindString("folder");
      std::string clean_title =
          title ? SanitizeChromeText(*title, 140) : std::string();
      std::string clean_folder =
          folder ? SanitizeChromeText(*folder, 48) : std::string();
      data->bookmarks.push_back(ImportedBookmarkItem{
          gurl.spec(),
          clean_title.empty() ? std::string(gurl.host()) : clean_title,
          clean_folder.empty() ? "Bookmarks" : clean_folder,
      });
    }
  }

  if (const base::ListValue* sp = dict->FindList("spaces")) {
    for (const base::Value& entry : *sp) {
      if (data->spaces.size() >= 12) {
        break;
      }
      if (const base::DictValue* sd = entry.GetIfDict()) {
        data->spaces.Append(sd->Clone());
      }
    }
  }

  if (const base::DictValue* theme = dict->FindDict("theme")) {
    data->theme_config = theme->Clone();
  }
  return true;
}

bool ParseBookmarksWithRustJson(std::string_view browser,
                                std::string_view raw_json,
                                BrowserImportData* data,
                                std::set<std::string>* seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_json(
      browser.data(), browser.size(), raw_json.data(), raw_json.size(),
      out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRustImportJsonResult(out_json.as_string_view(), data, seen_urls);
}

bool ParseBookmarksWithRustHtml(std::string_view raw_html,
                                BrowserImportData* data,
                                std::set<std::string>* seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_html(
      raw_html.data(), raw_html.size(), out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRustImportJsonResult(out_json.as_string_view(), data, seen_urls);
}

bool ParseSafariXmlWithRust(std::string_view raw_xml,
                            BrowserImportData* data,
                            std::set<std::string>* seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_safari_xml(
      raw_xml.data(), raw_xml.size(), out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRustImportJsonResult(out_json.as_string_view(), data, seen_urls);
}

void ImportChromiumBookmarksFile(const base::FilePath& file,
                                 std::string_view browser_id,
                                 BrowserImportData* data,
                                 std::set<std::string>* seen_urls) {
  std::string raw;
  if (!base::PathExists(file) ||
      !base::ReadFileToStringWithMaxSize(file, &raw, kMaxImportBytes)) {
    return;
  }
  ParseBookmarksWithRustJson(browser_id, raw, data, seen_urls);
}

void ImportChromiumHistoryDb(const base::FilePath& db_path,
                             BrowserImportData* data,
                             std::set<std::string>* seen_history) {
  base::ScopedTempDir temp_dir;
  if (!temp_dir.CreateUniqueTempDir()) {
    return;
  }
  base::FilePath temp_db = temp_dir.GetPath().AppendASCII("History");
  if (!CopySqliteWithSidecars(db_path, temp_db)) {
    return;
  }
  sql::Database db(sql::DatabaseOptions().set_read_only(true), kImporterDbTag);
  if (!db.Open(temp_db)) {
    return;
  }
  sql::Statement stmt(db.GetUniqueStatement(
      "SELECT url, title, last_visit_time FROM urls "
      "WHERE hidden = 0 AND last_visit_time > 0 "
      "ORDER BY last_visit_time DESC LIMIT 500"));
  if (!stmt.is_valid()) {
    return;
  }
  while (stmt.Step() && data->history.size() < kMaxHistoryPerImport) {
    GURL gurl(stmt.ColumnStringView(0));
    if (!IsImportableHttpUrl(gurl) ||
        !seen_history->insert(gurl.spec()).second) {
      continue;
    }
    std::string title = SanitizeChromeText(stmt.ColumnString(1), 140);
    int64_t raw_ts = stmt.ColumnInt64(2);
    base::Time visit_time =
        raw_ts > 0 ? base::Time::FromDeltaSinceWindowsEpoch(
                         base::Microseconds(raw_ts))
                   : base::Time::Now();
    data->history.push_back(ImportedHistoryItem{
        gurl.spec(),
        title.empty() ? std::string(gurl.host()) : title,
        visit_time,
    });
  }
}

bool IsRegularNonSymlink(const base::FilePath& path) {
  struct stat st {};
  return lstat(path.value().c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool IsDirectoryNonSymlink(const base::FilePath& path) {
  struct stat st {};
  return lstat(path.value().c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

base::FilePath ResolveChromiumUserDataDir(const base::FilePath& app_sup,
                                          std::string_view source) {
  if (source == "chrome") {
    return app_sup.AppendASCII("Google").AppendASCII("Chrome");
  }
  if (source == "brave") {
    return app_sup.AppendASCII("BraveSoftware").AppendASCII("Brave-Browser");
  }
  if (source == "edge") {
    return app_sup.AppendASCII("Microsoft Edge");
  }
  if (source == "dia") {
    base::FilePath dia_root = app_sup.AppendASCII("Dia");
    if (IsDirectoryNonSymlink(dia_root.AppendASCII("User Data"))) {
      return dia_root.AppendASCII("User Data");
    }
    return dia_root;
  }
  if (source == "arc") {
    return app_sup.AppendASCII("Arc").AppendASCII("User Data");
  }
  return base::FilePath();
}

std::vector<SourceBrowserProfileInfo> EnumerateChromiumProfiles(
    const base::FilePath& user_data_dir) {
  std::vector<SourceBrowserProfileInfo> out;
  if (user_data_dir.empty() || !IsDirectoryNonSymlink(user_data_dir)) {
    return out;
  }

  std::map<std::string, std::string> names_from_local_state;
  base::FilePath local_state_path = user_data_dir.AppendASCII("Local State");
  std::string ls_raw;
  if (IsRegularNonSymlink(local_state_path) &&
      base::ReadFileToStringWithMaxSize(local_state_path, &ls_raw,
                                        kMaxImportBytes)) {
    if (auto parsed = base::JSONReader::Read(ls_raw, base::JSON_PARSE_RFC);
        parsed && parsed->is_dict()) {
      if (const base::DictValue* prof_dict =
              parsed->GetDict().FindDict("profile")) {
        if (const base::DictValue* cache = prof_dict->FindDict("info_cache")) {
          for (const auto [dir_key, val] : *cache) {
            if (!IsSafeChromiumProfileDirName(dir_key)) {
              continue;
            }
            const base::DictValue* info = val.GetIfDict();
            if (!info) {
              continue;
            }
            std::string chosen;
            for (const char* field : {"name", "shortcut_name", "gaia_name"}) {
              if (const std::string* s = info->FindString(field)) {
                std::string clean = SanitizeSpaceLabel(*s, 24);
                if (!clean.empty()) {
                  chosen = std::move(clean);
                  break;
                }
              }
            }
            if (chosen.empty()) {
              chosen = dir_key;
            }
            names_from_local_state[dir_key] = std::move(chosen);
          }
        }
      }
    }
  }

  std::set<std::string> dir_names;
  for (const auto& [dir_key, _] : names_from_local_state) {
    if (IsDirectoryNonSymlink(user_data_dir.AppendASCII(dir_key))) {
      dir_names.insert(dir_key);
    }
  }
  if (IsDirectoryNonSymlink(user_data_dir.AppendASCII("Default"))) {
    dir_names.insert("Default");
  }
  base::FileEnumerator prof_enum(
      user_data_dir, false, base::FileEnumerator::DIRECTORIES, "Profile *");
  for (base::FilePath p = prof_enum.Next(); !p.empty(); p = prof_enum.Next()) {
    std::string base_name = p.BaseName().AsUTF8Unsafe();
    if (IsSafeChromiumProfileDirName(base_name) && IsDirectoryNonSymlink(p)) {
      dir_names.insert(std::move(base_name));
    }
  }

  std::vector<std::string> ordered(dir_names.begin(), dir_names.end());
  auto profile_sort_key = [](const std::string& name) -> std::pair<int, int> {
    if (name == "Default") {
      return {0, 0};
    }
    int num = 999999;
    if (base::StartsWith(name, "Profile ", base::CompareCase::SENSITIVE)) {
      base::StringToInt(name.substr(8), &num);
    }
    return {1, num};
  };
  std::sort(ordered.begin(), ordered.end(),
            [&](const std::string& a, const std::string& b) {
              return profile_sort_key(a) < profile_sort_key(b);
            });

  for (const std::string& dir_name : ordered) {
    if (out.size() >= 12) {
      break;
    }
    base::FilePath prof_dir = user_data_dir.AppendASCII(dir_name);
    SourceBrowserProfileInfo info;
    info.dir_name = dir_name;
    auto it = names_from_local_state.find(dir_name);
    info.display_name =
        (it != names_from_local_state.end() && !it->second.empty())
            ? it->second
            : dir_name;
    info.has_bookmarks =
        IsRegularNonSymlink(prof_dir.AppendASCII("Bookmarks"));
    info.has_history = IsRegularNonSymlink(prof_dir.AppendASCII("History"));
    out.push_back(std::move(info));
  }
  return out;
}

void ImportChromiumUserDataDir(const base::FilePath& user_data_dir,
                               std::string_view browser_id,
                               const std::vector<std::string>& selected_dirs,
                               BrowserImportData* data) {
  if (!IsDirectoryNonSymlink(user_data_dir)) {
    return;
  }
  std::vector<SourceBrowserProfileInfo> discovered =
      EnumerateChromiumProfiles(user_data_dir);
  if (discovered.empty()) {
    if (IsRegularNonSymlink(user_data_dir.AppendASCII("Bookmarks")) ||
        IsRegularNonSymlink(user_data_dir.AppendASCII("History"))) {
      std::set<std::string> seen_urls;
      std::set<std::string> seen_history;
      ImportChromiumBookmarksFile(user_data_dir.AppendASCII("Bookmarks"),
                                  browser_id, data, &seen_urls);
      ImportChromiumHistoryDb(user_data_dir.AppendASCII("History"), data,
                              &seen_history);
    }
    return;
  }

  std::set<std::string> filter;
  for (const std::string& s : selected_dirs) {
    if (IsSafeChromiumProfileDirName(s)) {
      filter.insert(s);
    }
  }

  for (const SourceBrowserProfileInfo& prof_info : discovered) {
    if (!filter.empty() && !filter.contains(prof_info.dir_name)) {
      continue;
    }
    base::FilePath prof_dir = user_data_dir.AppendASCII(prof_info.dir_name);
    if (!IsDirectoryNonSymlink(prof_dir)) {
      continue;
    }
    BrowserImportData bucket_tmp;
    std::set<std::string> seen_urls;
    std::set<std::string> seen_history;
    if (IsRegularNonSymlink(prof_dir.AppendASCII("Bookmarks"))) {
      ImportChromiumBookmarksFile(prof_dir.AppendASCII("Bookmarks"), browser_id,
                                  &bucket_tmp, &seen_urls);
    }
    if (IsRegularNonSymlink(prof_dir.AppendASCII("History"))) {
      ImportChromiumHistoryDb(prof_dir.AppendASCII("History"), &bucket_tmp,
                              &seen_history);
    }
    ImportedProfileBucket bucket;
    bucket.dir_name = prof_info.dir_name;
    bucket.display_name = prof_info.display_name;
    bucket.bookmarks = std::move(bucket_tmp.bookmarks);
    bucket.history = std::move(bucket_tmp.history);
    data->profiles.push_back(std::move(bucket));
  }
}

void ImportArcSidebar(const base::FilePath& arc_root, BrowserImportData* data) {
  base::FilePath sidebar_path = arc_root.AppendASCII("StorableSidebar.json");
  std::string raw;
  if (!base::PathExists(sidebar_path) ||
      !base::ReadFileToStringWithMaxSize(sidebar_path, &raw, kMaxImportBytes)) {
    return;
  }
  std::set<std::string> seen_urls;
  for (const auto& b : data->bookmarks) {
    seen_urls.insert(b.url);
  }
  ParseBookmarksWithRustJson("arc_sidebar", raw, data, &seen_urls);
}

void ImportZenPlacesDb(const base::FilePath& places_path,
                       BrowserImportData* data,
                       std::set<std::string>* seen_urls,
                       std::set<std::string>* seen_history) {
  base::ScopedTempDir temp_dir;
  if (!temp_dir.CreateUniqueTempDir()) {
    return;
  }
  base::FilePath temp_db = temp_dir.GetPath().AppendASCII("places.sqlite");
  if (!CopySqliteWithSidecars(places_path, temp_db)) {
    return;
  }
  sql::Database db(sql::DatabaseOptions().set_read_only(true), kImporterDbTag);
  if (!db.Open(temp_db)) {
    return;
  }
  {
    sql::Statement b_stmt(db.GetUniqueStatement(
        "SELECT p.url, COALESCE(NULLIF(b.title, ''), p.title), "
        "COALESCE(parent.title, 'Zen Bookmarks') "
        "FROM moz_bookmarks b "
        "JOIN moz_places p ON b.fk = p.id "
        "LEFT JOIN moz_bookmarks parent ON b.parent = parent.id "
        "WHERE b.type = 1 AND p.url LIKE 'http%' "
        "ORDER BY b.dateAdded DESC LIMIT 2000"));
    if (b_stmt.is_valid()) {
      while (b_stmt.Step() && data->bookmarks.size() < kMaxBookmarksPerImport) {
        GURL gurl(b_stmt.ColumnStringView(0));
        if (!IsImportableHttpUrl(gurl) ||
            !seen_urls->insert(gurl.spec()).second) {
          continue;
        }
        std::string title = SanitizeChromeText(b_stmt.ColumnString(1), 140);
        std::string folder = SanitizeChromeText(b_stmt.ColumnString(2), 48);
        data->bookmarks.push_back(ImportedBookmarkItem{
            gurl.spec(),
            title.empty() ? std::string(gurl.host()) : title,
            folder.empty() ? "Zen Bookmarks" : folder,
        });
      }
    }
  }
  {
    sql::Statement h_stmt(db.GetUniqueStatement(
        "SELECT url, title, last_visit_date FROM moz_places "
        "WHERE hidden = 0 AND last_visit_date > 0 AND url LIKE 'http%' "
        "ORDER BY last_visit_date DESC LIMIT 500"));
    if (h_stmt.is_valid()) {
      while (h_stmt.Step() && data->history.size() < kMaxHistoryPerImport) {
        GURL gurl(h_stmt.ColumnStringView(0));
        if (!IsImportableHttpUrl(gurl) ||
            !seen_history->insert(gurl.spec()).second) {
          continue;
        }
        std::string title = SanitizeChromeText(h_stmt.ColumnString(1), 140);
        int64_t pr_us = h_stmt.ColumnInt64(2);
        base::Time visit_time =
            pr_us > 0 ? base::Time::FromSecondsSinceUnixEpoch(
                            static_cast<double>(pr_us) / 1000000.0)
                      : base::Time::Now();
        data->history.push_back(ImportedHistoryItem{
            gurl.spec(),
            title.empty() ? std::string(gurl.host()) : title,
            visit_time,
        });
      }
    }
  }
}

void ImportZenFallbackFiles(const base::FilePath& profile_dir,
                            BrowserImportData* data,
                            std::set<std::string>* seen_urls) {
  base::FilePath html_file = profile_dir.AppendASCII("bookmarks.html");
  std::string raw;
  if (base::PathExists(html_file) &&
      base::ReadFileToStringWithMaxSize(html_file, &raw, kMaxImportBytes)) {
    ParseBookmarksWithRustHtml(raw, data, seen_urls);
  }
  base::FilePath backups_dir = profile_dir.AppendASCII("bookmarkbackups");
  if (!base::DirectoryExists(backups_dir)) {
    return;
  }
  base::FileEnumerator e(backups_dir, false, base::FileEnumerator::FILES,
                         "*.json");
  for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
    std::string json_raw;
    if (base::ReadFileToStringWithMaxSize(p, &json_raw, kMaxImportBytes)) {
      ParseBookmarksWithRustJson("zen", json_raw, data, seen_urls);
    }
  }
}

void ImportSafariData(const base::FilePath& safari_dir, BrowserImportData* data) {
  base::FilePath plist_path = safari_dir.AppendASCII("Bookmarks.plist");
  bool tcc_denied = false;
  std::string err;
  std::string xml_raw;
  std::set<std::string> seen_urls;

  // XML Safari Bookmarks.plist parses in memory-safe Rust; binary plists stay
  // on NSPropertyListSerialization in `ass_importer_mac.mm`.
  if (base::PathExists(plist_path) &&
      base::ReadFileToStringWithMaxSize(plist_path, &xml_raw, kMaxImportBytes) &&
      base::TrimWhitespaceASCII(xml_raw, base::TRIM_LEADING).starts_with("<")) {
    ParseSafariXmlWithRust(xml_raw, data, &seen_urls);
  } else {
    ReadSafariBookmarksPlistMac(plist_path, &data->bookmarks, &tcc_denied,
                                &err);
  }

  base::FilePath hist_path = safari_dir.AppendASCII("History.db");
  base::ScopedTempDir temp_dir;
  if (!tcc_denied && base::PathExists(hist_path) &&
      temp_dir.CreateUniqueTempDir()) {
    base::FilePath temp_db = temp_dir.GetPath().AppendASCII("History.db");
    if (CopySqliteWithSidecars(hist_path, temp_db)) {
      sql::Database db(sql::DatabaseOptions().set_read_only(true),
                       kImporterDbTag);
      if (db.Open(temp_db)) {
        sql::Statement stmt(db.GetUniqueStatement(
            "SELECT hi.url, hv.title, hv.visit_time "
            "FROM history_items hi "
            "JOIN history_visits hv ON hv.history_item = hi.id "
            "ORDER BY hv.visit_time DESC LIMIT 500"));
        if (stmt.is_valid()) {
          std::set<std::string> seen;
          while (stmt.Step() && data->history.size() < kMaxHistoryPerImport) {
            GURL gurl(stmt.ColumnStringView(0));
            if (!IsImportableHttpUrl(gurl) || !seen.insert(gurl.spec()).second) {
              continue;
            }
            std::string title = SanitizeChromeText(stmt.ColumnString(1), 140);
            double cf_sec = stmt.ColumnDouble(2);
            base::Time vt =
                cf_sec > 0
                    ? base::Time::FromSecondsSinceUnixEpoch(
                          kCoreDataEpochOffsetSeconds + cf_sec)
                    : base::Time::Now();
            data->history.push_back(ImportedHistoryItem{
                gurl.spec(),
                title.empty() ? std::string(gurl.host()) : title,
                vt,
            });
          }
        }
      }
    }
  }

  if (data->bookmarks.empty() && data->history.empty()) {
    data->ok = false;
    data->error = tcc_denied
                      ? "macOS Privacy blocked Safari data. Grant Full Disk "
                        "Access to ass in System Settings, or try Chrome/Arc/Zen."
                      : "No readable Safari bookmarks or history found.";
  } else {
    data->ok = true;
  }
}

void ImportHtmlBookmarksExport(const base::FilePath& home,
                               bool safari_hint,
                               BrowserImportData* data) {
  std::vector<base::FilePath> candidates;
  if (safari_hint) {
    candidates.push_back(
        home.AppendASCII("Downloads").AppendASCII("Safari Bookmarks.html"));
    candidates.push_back(
        home.AppendASCII("Desktop").AppendASCII("Safari Bookmarks.html"));
  }
  candidates.push_back(
      home.AppendASCII("Downloads").AppendASCII("Bookmarks.html"));
  candidates.push_back(
      home.AppendASCII("Downloads").AppendASCII("bookmarks.html"));
  candidates.push_back(
      home.AppendASCII("Desktop").AppendASCII("Bookmarks.html"));

  std::set<std::string> seen_urls;
  bool found_any_file = false;
  for (const auto& candidate : candidates) {
    std::string raw;
    if (!base::PathExists(candidate) ||
        !base::ReadFileToStringWithMaxSize(candidate, &raw, kMaxImportBytes)) {
      continue;
    }
    found_any_file = true;
    ParseBookmarksWithRustHtml(raw, data, &seen_urls);
  }
  if (!found_any_file) {
    data->ok = false;
    data->error =
        "Place Bookmarks.html in Downloads or Desktop to import HTML bookmarks.";
    return;
  }
  data->ok = true;
}

void ImportAssHandoverBundle(const base::FilePath& home,
                             BrowserImportData* data) {
  base::FilePath path =
      home.AppendASCII("Downloads").AppendASCII("ass-handover-bundle.json");
  if (!base::PathExists(path)) {
    base::FilePath legacy =
        home.AppendASCII("Downloads").AppendASCII("Ass-Handover-Bundle.json");
    if (base::PathExists(legacy)) {
      path = std::move(legacy);
    }
  }
  std::string raw;
  if (!base::PathExists(path) ||
      !base::ReadFileToStringWithMaxSize(path, &raw, kMaxImportBytes)) {
    data->ok = false;
    data->error =
        "Place ass-handover-bundle.json in Downloads to import an ass bundle.";
    return;
  }
  std::set<std::string> seen_urls;
  if (!ParseBookmarksWithRustJson("ass_bundle", raw, data, &seen_urls)) {
    data->ok = false;
    data->error = "ass-handover-bundle.json is not valid JSON.";
    return;
  }
  data->ok = true;
}

}  // namespace

ImportedProfileBucket::ImportedProfileBucket() = default;
ImportedProfileBucket::ImportedProfileBucket(ImportedProfileBucket&&) = default;
ImportedProfileBucket& ImportedProfileBucket::operator=(
    ImportedProfileBucket&&) = default;
ImportedProfileBucket::~ImportedProfileBucket() = default;

BrowserImportData::BrowserImportData() = default;
BrowserImportData::BrowserImportData(BrowserImportData&&) = default;
BrowserImportData& BrowserImportData::operator=(BrowserImportData&&) = default;
BrowserImportData::~BrowserImportData() = default;

bool IsSafeChromiumProfileDirName(std::string_view name) {
  if (name == "Default") {
    return true;
  }
  if (name.size() <= 8 || name.size() > 24 ||
      !base::StartsWith(name, "Profile ", base::CompareCase::SENSITIVE)) {
    return false;
  }
  for (size_t i = 8; i < name.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') {
      return false;
    }
  }
  return true;
}

std::vector<SourceBrowserProfileInfo> ListExternalBrowserProfilesOnWorker(
    const std::string& source) {
  base::FilePath home = ResolveHomeDir();
  if (home.empty()) {
    return {};
  }
  base::FilePath app_sup =
      home.AppendASCII("Library").AppendASCII("Application Support");
  base::FilePath user_data_dir = ResolveChromiumUserDataDir(app_sup, source);
  if (user_data_dir.empty()) {
    return {};
  }
  return EnumerateChromiumProfiles(user_data_dir);
}

BrowserImportData ReadExternalBrowserDataOnWorker(
    const std::string& source,
    std::vector<std::string> selected_profiles) {
  BrowserImportData out;
  out.source = source;
  base::FilePath home = ResolveHomeDir();
  if (home.empty()) {
    out.error = "Unable to locate home directory.";
    return out;
  }
  base::FilePath app_sup =
      home.AppendASCII("Library").AppendASCII("Application Support");

  if (source == "chrome") {
    out.display_name = "Google Chrome";
    ImportChromiumUserDataDir(
        app_sup.AppendASCII("Google").AppendASCII("Chrome"), "chrome",
        selected_profiles, &out);
    out.ok = true;
  } else if (source == "brave") {
    out.display_name = "Brave";
    ImportChromiumUserDataDir(
        app_sup.AppendASCII("BraveSoftware").AppendASCII("Brave-Browser"),
        "brave", selected_profiles, &out);
    out.ok = true;
  } else if (source == "edge") {
    out.display_name = "Microsoft Edge";
    ImportChromiumUserDataDir(app_sup.AppendASCII("Microsoft Edge"), "edge",
                              selected_profiles, &out);
    out.ok = true;
  } else if (source == "dia") {
    out.display_name = "Dia";
    base::FilePath dia_root = app_sup.AppendASCII("Dia");
    if (IsDirectoryNonSymlink(dia_root.AppendASCII("User Data"))) {
      ImportChromiumUserDataDir(dia_root.AppendASCII("User Data"), "dia",
                                selected_profiles, &out);
    } else {
      ImportChromiumUserDataDir(dia_root, "dia", selected_profiles, &out);
    }
    out.ok = true;
  } else if (source == "arc") {
    out.display_name = "Arc";
    base::FilePath arc_root = app_sup.AppendASCII("Arc");
    ImportChromiumUserDataDir(arc_root.AppendASCII("User Data"), "arc",
                              selected_profiles, &out);
    ImportArcSidebar(arc_root, &out);
    out.ok = true;
  } else if (source == "zen") {
    out.display_name = "Zen";
    base::FilePath zen_profiles =
        app_sup.AppendASCII("zen").AppendASCII("Profiles");
    if (base::DirectoryExists(zen_profiles)) {
      std::set<std::string> seen_urls;
      std::set<std::string> seen_history;
      base::FileEnumerator e(zen_profiles, false,
                             base::FileEnumerator::DIRECTORIES);
      for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
        base::FilePath places = p.AppendASCII("places.sqlite");
        if (base::PathExists(places)) {
          ImportZenPlacesDb(places, &out, &seen_urls, &seen_history);
        }
        ImportZenFallbackFiles(p, &out, &seen_urls);
      }
    }
    out.ok = true;
  } else if (source == "safari") {
    out.display_name = "Safari";
    ImportSafariData(home.AppendASCII("Library").AppendASCII("Safari"), &out);
  } else if (source == "html") {
    out.display_name = "HTML Bookmarks";
    ImportHtmlBookmarksExport(home, /*safari_hint=*/false, &out);
  } else if (source == "safari_html") {
    out.display_name = "Safari HTML";
    ImportHtmlBookmarksExport(home, /*safari_hint=*/true, &out);
  } else if (source == "ass_bundle") {
    out.display_name = "ass bundle";
    ImportAssHandoverBundle(home, &out);
  } else {
    out.error = "Unsupported import source.";
  }

  return out;
}

ExportBundleResult WriteExportBundleOnWorker(base::DictValue bundle_dict) {
  ExportBundleResult res;
  base::FilePath home = ResolveHomeDir();
  if (home.empty()) {
    res.error = "Unable to locate home directory.";
    return res;
  }
  base::FilePath downloads = home.AppendASCII("Downloads");
  if (!base::DirectoryExists(downloads)) {
    base::CreateDirectory(downloads);
  }
  base::FilePath dst = downloads.AppendASCII("ass-handover-bundle.json");
  std::string json;
  if (!base::JSONWriter::WriteWithOptions(
          bundle_dict, base::JSONWriter::OPTIONS_PRETTY_PRINT, &json)) {
    res.error = "Failed to serialize export bundle.";
    return res;
  }
  int dirfd =
      open(downloads.value().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dirfd < 0) {
    res.error = "Downloads directory could not be opened safely.";
    return res;
  }
  base::ScopedFD scoped_dir(dirfd);
  struct stat dst_st {};
  if (fstatat(scoped_dir.get(), "ass-handover-bundle.json", &dst_st,
              AT_SYMLINK_NOFOLLOW) == 0 &&
      (S_ISLNK(dst_st.st_mode) || !S_ISREG(dst_st.st_mode))) {
    res.error = "Refusing to overwrite symlink or non-regular file in Downloads.";
    return res;
  }
  const std::string tmp_name =
      ".ass-handover-bundle.tmp." + base::NumberToString(base::RandUint64());
  int tfd = openat(scoped_dir.get(), tmp_name.c_str(),
                   O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (tfd < 0) {
    res.error = "Could not create temporary bundle file in Downloads.";
    return res;
  }
  base::ScopedFD scoped_tmp(tfd);
  if (!base::WriteFileDescriptor(scoped_tmp.get(), json) ||
      fsync(scoped_tmp.get()) != 0) {
    scoped_tmp.reset();
    unlinkat(scoped_dir.get(), tmp_name.c_str(), 0);
    res.error = "Could not write bundle file in Downloads.";
    return res;
  }
  scoped_tmp.reset();
  if (renameat(scoped_dir.get(), tmp_name.c_str(), scoped_dir.get(),
               "ass-handover-bundle.json") != 0) {
    unlinkat(scoped_dir.get(), tmp_name.c_str(), 0);
    res.error = "Could not finalize bundle file in Downloads.";
    return res;
  }
  res.ok = true;
  res.path = dst.AsUTF8Unsafe();
  return res;
}

}  // namespace ass_webui
