// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_importer.h"

#include <algorithm>
#include <fcntl.h>
#include <map>
#include <memory>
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
#include "base/no_destructor.h"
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

bool IsRegularNonSymlink(const base::FilePath& path) {
  struct stat st {};
  return stat(path.value().c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool IsDirectoryNonSymlink(const base::FilePath& path) {
  struct stat st {};
  return stat(path.value().c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool OpenTempSqliteCopy(const base::FilePath& src,
                        const char* temp_name,
                        base::ScopedTempDir* temp_dir,
                        std::unique_ptr<sql::Database>* db_out) {
  if (!IsRegularNonSymlink(src) || !temp_dir->CreateUniqueTempDir()) {
    return false;
  }
  const base::FilePath dst = temp_dir->GetPath().AppendASCII(temp_name);
  if (!base::CopyFile(src, dst)) {
    return false;
  }
  bool copied_wal = false;
  // Never copy `*-shm` from a live browser process; SQLite rebuilds `-shm`
  // cleanly from `-wal` when absent instead of tripping over stale mmap locks.
  for (const char* suffix : {"-wal", "-journal"}) {
    base::FilePath side_src(src.value() + suffix);
    if (IsRegularNonSymlink(side_src)) {
      base::FilePath side_dst(dst.value() + suffix);
      if (base::CopyFile(side_src, side_dst)) {
        chmod(side_dst.value().c_str(), 0600);
        if (std::string_view(suffix) == "-wal") {
          copied_wal = true;
        }
      }
    }
  }
  chmod(dst.value().c_str(), 0600);

  sql::DatabaseOptions wal_opts;
  wal_opts.set_exclusive_locking(false);
  wal_opts.set_wal_mode(true);
  auto wal_db = std::make_unique<sql::Database>(wal_opts, kImporterDbTag);
  if (wal_db->Open(dst)) {
    *db_out = std::move(wal_db);
    return true;
  }

  auto default_db =
      std::make_unique<sql::Database>(sql::DatabaseOptions(), kImporterDbTag);
  if (default_db->Open(dst)) {
    *db_out = std::move(default_db);
    return true;
  }

  if (copied_wal) {
    base::DeleteFile(base::FilePath(dst.value() + "-wal"));
    base::DeleteFile(base::FilePath(dst.value() + "-shm"));
    auto clean_db =
        std::make_unique<sql::Database>(sql::DatabaseOptions(), kImporterDbTag);
    if (clean_db->Open(dst)) {
      *db_out = std::move(clean_db);
      return true;
    }
  }
  return false;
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
  std::unique_ptr<sql::Database> db;
  if (!OpenTempSqliteCopy(db_path, "History", &temp_dir, &db) ||
      !db->DoesTableExist("urls")) {
    return;
  }
  sql::Statement stmt(db->GetUniqueStatement(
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

base::FilePath ResolveChromiumBaseDir(const base::FilePath& app_sup,
                                      const MacBrowserSpec& spec) {
  if (app_sup.empty() || spec.app_support_rel.empty()) {
    return base::FilePath();
  }
  base::FilePath base_dir = app_sup.AppendASCII(spec.app_support_rel);
  base::FilePath ud = base_dir.AppendASCII("User Data");
  if (IsDirectoryNonSymlink(ud) &&
      (IsRegularNonSymlink(ud.AppendASCII("Local State")) ||
       IsDirectoryNonSymlink(ud.AppendASCII("Default")) ||
       IsRegularNonSymlink(ud.AppendASCII("Bookmarks")) ||
       IsRegularNonSymlink(ud.AppendASCII("History")))) {
    return ud;
  }
  return base_dir;
}

base::FilePath ResolveChromiumUserDataDir(const base::FilePath& app_sup,
                                          std::string_view source) {
  if (auto spec = FindMacBrowserSpec(source);
      spec && spec->engine == BrowserEngineKind::kChromium) {
    return ResolveChromiumBaseDir(app_sup, *spec);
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
  std::unique_ptr<sql::Database> db;
  if (!OpenTempSqliteCopy(places_path, "places.sqlite", &temp_dir, &db)) {
    return;
  }
  if (db->DoesTableExist("moz_bookmarks") && db->DoesTableExist("moz_places")) {
    sql::Statement b_stmt(db->GetUniqueStatement(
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
  if (db->DoesTableExist("moz_places")) {
    sql::Statement h_stmt(db->GetUniqueStatement(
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
  std::unique_ptr<sql::Database> db;
  if (!tcc_denied && OpenTempSqliteCopy(hist_path, "History.db", &temp_dir, &db) &&
      db->DoesTableExist("history_items") &&
      db->DoesTableExist("history_visits")) {
    sql::Statement stmt(db->GetUniqueStatement(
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

std::string SanitizeAutoKey(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (base::IsAsciiAlpha(c) || base::IsAsciiDigit(c) || c == '-' ||
        c == '_') {
      out.push_back(base::ToLowerASCII(c));
    } else if (c == ' ' || c == '.' || c == '/') {
      if (!out.empty() && out.back() != '_') {
        out.push_back('_');
      }
    }
    if (out.size() >= 56) {
      break;
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  return out;
}

bool ShouldSkipAutoDiscoveryDir(std::string_view name) {
  if (name.empty() || name[0] == '.') {
    return true;
  }
  std::string low = base::ToLowerASCII(name);
  if (low == "ass" || low == "apple" || low == "crashreporter" ||
      low == "caches" || low == "logs" || low == "addressbook" ||
      low == "calendars" || low == "callhistorydb" || low == "clouddocs" ||
      low == "dock" || low == "fileprovider" || low == "knowledge" ||
      low == "mobilesync" || low == "quick look" || low == "spotlight" ||
      low == "syncservices" || low == "steam" || low == "discord" ||
      low == "slack" || low == "code" || low == "cursor" ||
      low == "obsidian" || low == "notion" || low == "spotify" ||
      low == "zoom.us" || base::StartsWith(low, "com.apple.")) {
    return true;
  }
  return false;
}

std::optional<BrowserEngineKind> DetectBrowserDirEngine(
    const base::FilePath& dir) {
  if (!IsDirectoryNonSymlink(dir)) {
    return std::nullopt;
  }
  auto has_chromium_markers = [](const base::FilePath& d) {
    return IsRegularNonSymlink(d.AppendASCII("Local State")) ||
           IsRegularNonSymlink(d.AppendASCII("Default").AppendASCII("Bookmarks")) ||
           IsRegularNonSymlink(d.AppendASCII("Default").AppendASCII("History")) ||
           IsDirectoryNonSymlink(d.AppendASCII("Profile 1")) ||
           IsRegularNonSymlink(d.AppendASCII("Bookmarks")) ||
           IsRegularNonSymlink(d.AppendASCII("History"));
  };
  if (has_chromium_markers(dir) ||
      has_chromium_markers(dir.AppendASCII("User Data"))) {
    return BrowserEngineKind::kChromium;
  }
  if (IsRegularNonSymlink(dir.AppendASCII("profiles.ini")) ||
      IsDirectoryNonSymlink(dir.AppendASCII("Profiles"))) {
    return BrowserEngineKind::kGecko;
  }
  return std::nullopt;
}

std::string DeriveDisplayNameFromRel(const base::FilePath& dir,
                                     const base::FilePath& parent) {
  std::string base_name = dir.BaseName().AsUTF8Unsafe();
  if ((base::EqualsCaseInsensitiveASCII(base_name, "User Data") ||
       base::EqualsCaseInsensitiveASCII(base_name, "Browser") ||
       base::EqualsCaseInsensitiveASCII(base_name, "BrowserData")) &&
      !parent.empty()) {
    base_name = parent.BaseName().AsUTF8Unsafe();
  }
  // Strip common reverse-DNS vendor prefixes if present (e.g. com.acme.Foo).
  size_t last_dot = base_name.rfind('.');
  if (base_name.starts_with("com.") || base_name.starts_with("org.") ||
      base_name.starts_with("net.") || base_name.starts_with("app.") ||
      base_name.starts_with("io.")) {
    if (last_dot != std::string::npos && last_dot + 1 < base_name.size()) {
      base_name = base_name.substr(last_dot + 1);
    }
  }
  std::string clean = SanitizeChromeText(base_name, 48);
  return clean.empty() ? std::string("Browser") : clean;
}

}  // namespace

const std::vector<MacBrowserSpec>& GetMacBrowserRegistry() {
  static const base::NoDestructor<std::vector<MacBrowserSpec>> kRegistry([] {
    std::vector<MacBrowserSpec> list;
    auto add = [&](const char* id, const char* name, BrowserEngineKind eng,
                   const char* rel, const char* bid, const char* alt_bid,
                   const char* app, const char* alt_app, bool sidebar = false) {
      MacBrowserSpec s;
      s.browser_id = id;
      s.display_name = name;
      s.engine = eng;
      s.app_support_rel = rel ? rel : "";
      s.bundle_id = bid ? bid : "";
      s.alt_bundle_id = alt_bid ? alt_bid : "";
      s.app_name = app ? app : name;
      s.alt_app_name = alt_app ? alt_app : "";
      s.has_arc_sidebar = sidebar;
      list.push_back(std::move(s));
    };

    constexpr auto C = BrowserEngineKind::kChromium;
    constexpr auto G = BrowserEngineKind::kGecko;
    constexpr auto S = BrowserEngineKind::kWebKitSafari;
    constexpr auto O = BrowserEngineKind::kOrion;

    // Core priority browsers
    add("chrome", "Chrome", C, "Google/Chrome", "com.google.Chrome", nullptr, "Google Chrome", nullptr);
    add("arc", "Arc", C, "Arc/User Data", "company.thebrowser.Browser", nullptr, "Arc", nullptr, true);
    add("byearc", "ByeArc", C, "ByeArc", "app.byearc.ByeArc", "com.byearc.ByeArc", "ByeArc", "ByeArc Browser", true);
    add("dia", "Dia", C, "Dia", "company.thebrowser.dia", "company.thebrowser.Dia", "Dia", nullptr);
    add("safari", "Safari", S, "", "com.apple.Safari", nullptr, "Safari", nullptr);
    add("zen", "Zen", G, "zen", "app.zen-browser.zen", nullptr, "Zen", "Zen Browser");
    add("brave", "Brave", C, "BraveSoftware/Brave-Browser", "com.brave.Browser", nullptr, "Brave Browser", "Brave");
    add("firefox", "Firefox", G, "Firefox", "org.mozilla.firefox", nullptr, "Firefox", nullptr);
    add("edge", "Edge", C, "Microsoft Edge", "com.microsoft.edgemac", nullptr, "Microsoft Edge", nullptr);
    add("vivaldi", "Vivaldi", C, "Vivaldi", "com.vivaldi.Vivaldi", nullptr, "Vivaldi", nullptr);
    add("opera", "Opera", C, "com.operasoftware.Opera", "com.operasoftware.Opera", nullptr, "Opera", nullptr);
    add("orion", "Orion", O, "Orion", "com.kagi.kagimacOS", nullptr, "Orion", nullptr);
    add("helium", "Helium", C, "net.imput.helium", "net.imput.helium", nullptr, "Helium", nullptr);

    // Chrome channels & Chromium variants
    add("chrome_beta", "Chrome Beta", C, "Google/Chrome Beta", "com.google.Chrome.beta", nullptr, "Google Chrome Beta", nullptr);
    add("chrome_dev", "Chrome Dev", C, "Google/Chrome Dev", "com.google.Chrome.dev", nullptr, "Google Chrome Dev", nullptr);
    add("chrome_canary", "Chrome Canary", C, "Google/Chrome Canary", "com.google.Chrome.canary", nullptr, "Google Chrome Canary", nullptr);
    add("chromium", "Chromium", C, "Chromium", "org.chromium.Chromium", nullptr, "Chromium", nullptr);
    add("chromium_dev", "Chromium Dev", C, "ChromiumDev", "org.chromium.Chromium.dev", nullptr, "Chromium Dev", nullptr);
    add("ungoogled_chromium", "Ungoogled Chromium", C, "Ungoogled Chromium", "org.ungoogled-software.ungoogled-chromium", "com.eloston.Chromium", "Ungoogled Chromium", nullptr);
    add("ungoogled_beta", "Ungoogled Chromium Beta", C, "Ungoogled Chromium Beta", "io.github.ungoogled_software.chromium", nullptr, "Ungoogled Chromium Beta", nullptr);
    add("eloston", "Eloston Chromium", C, "Eloston/Chromium", "io.github.eloston.chromium", nullptr, "Chromium", nullptr);
    add("thorium", "Thorium", C, "Thorium", "com.alex313031.Thorium", nullptr, "Thorium", nullptr);
    add("thorium_avx2", "Thorium AVX2", C, "Thorium-AVX2", "com.alex313031.ThoriumAVX2", nullptr, "Thorium AVX2", nullptr);
    add("supermium", "Supermium", C, "Supermium", "com.win32ss.supermium", nullptr, "Supermium", nullptr);
    add("cromite", "Cromite", C, "Cromite", "org.uazo.cromite", nullptr, "Cromite", nullptr);
    add("bromite", "Bromite", C, "Bromite", "org.bromite.bromite", nullptr, "Bromite", nullptr);
    add("kiwi", "Kiwi Browser", C, "Kiwi", "com.kiwibrowser.browser", nullptr, "Kiwi Browser", nullptr);
    add("vanadium", "Vanadium", C, "Vanadium", "app.vanadium.browser", nullptr, "Vanadium", nullptr);
    add("cent", "Cent Browser", C, "CentBrowser", "com.centbrowser.CentBrowser", nullptr, "Cent Browser", nullptr);
    add("iridium", "Iridium", C, "Iridium", "de.iridiumbrowser", nullptr, "Iridium", nullptr);
    add("iron", "SRWare Iron", C, "SRWare/Iron", "org.srware.iron", nullptr, "SRWare Iron", "Iron");
    add("iron_beta", "SRWare Iron Beta", C, "SRWare/IronBeta", "org.srware.iron.beta", nullptr, "SRWare Iron Beta", nullptr);

    // Safari & WebKit family
    add("safari_tp", "Safari Technology Preview", S, "", "com.apple.SafariTechnologyPreview", nullptr, "Safari Technology Preview", nullptr);
    add("orion_rc", "Orion RC", O, "Orion RC", "com.kagi.kagimacOS.RC", nullptr, "Orion RC", nullptr);
    add("kagi_browser", "Kagi Browser", O, "Kagi", "com.kagi.browser", nullptr, "Kagi Browser", nullptr);
    add("icab", "iCab", S, "iCab", "de.icab.iCab", nullptr, "iCab", nullptr);
    add("omniweb", "OmniWeb", S, "OmniGroup/OmniWeb 6", "com.omnigroup.OmniWeb6", nullptr, "OmniWeb", nullptr);
    add("epiphany", "GNOME Web", S, "epiphany", "org.gnome.Epiphany", nullptr, "GNOME Web", "Epiphany");
    add("ladybird", "Ladybird", S, "Ladybird", "org.ladybird.Ladybird", nullptr, "Ladybird", nullptr);
    add("beam", "Beam", S, "Beam", "so.beam.Beam", nullptr, "Beam", nullptr);
    add("flow", "Flow", S, "Flow", "io.ekioh.flow", nullptr, "Flow", nullptr);

    // Zen, Firefox & Gecko family
    add("zen_twilight", "Zen Twilight", G, "zen-twilight", "app.zen-browser.twilight", nullptr, "Zen Twilight", nullptr);
    add("zen_nightly", "Zen Nightly", G, "zen-nightly", "app.zen-browser.nightly", nullptr, "Zen Nightly", nullptr);
    add("firefox_beta", "Firefox Beta", G, "FirefoxBeta", "org.mozilla.firefoxbeta", nullptr, "Firefox Beta", nullptr);
    add("firefox_dev", "Firefox Developer Edition", G, "FirefoxDeveloperEdition", "org.mozilla.firefoxdeveloperedition", nullptr, "Firefox Developer Edition", nullptr);
    add("firefox_nightly", "Firefox Nightly", G, "FirefoxNightly", "org.mozilla.nightly", nullptr, "Firefox Nightly", nullptr);
    add("firefox_esr", "Firefox ESR", G, "FirefoxESR", "org.mozilla.firefoxesr", nullptr, "Firefox ESR", nullptr);
    add("floorp", "Floorp", G, "Floorp", "org.ablaze.floorp", nullptr, "Floorp", nullptr);
    add("librewolf", "LibreWolf", G, "LibreWolf", "org.mozilla.librewolf", nullptr, "LibreWolf", nullptr);
    add("waterfox", "Waterfox", G, "Waterfox", "net.waterfox.waterfox", nullptr, "Waterfox", nullptr);
    add("waterfox_current", "Waterfox Current", G, "Waterfox Current", "net.waterfox.waterfoxcurrent", nullptr, "Waterfox Current", nullptr);
    add("waterfox_classic", "Waterfox Classic", G, "Waterfox Classic", "net.waterfox.waterfoxclassic", nullptr, "Waterfox Classic", nullptr);
    add("mullvad", "Mullvad Browser", G, "MullvadBrowser", "net.mullvad.mullvadbrowser", nullptr, "Mullvad Browser", nullptr);
    add("tor", "Tor Browser", G, "TorBrowser-Data/Browser", "org.torproject.torbrowser", nullptr, "Tor Browser", nullptr);
    add("mull", "Mull", G, "Mull", "us.spotco.mull", nullptr, "Mull", nullptr);
    add("pulse", "Pulse Browser", G, "pulse-browser", "org.fushra.pulse", nullptr, "Pulse Browser", nullptr);
    add("basilisk", "Basilisk", G, "Basilisk", "org.basilisk-browser.basilisk", nullptr, "Basilisk", nullptr);
    add("palemoon", "Pale Moon", G, "Pale Moon", "org.mozilla.palemoon", nullptr, "Pale Moon", nullptr);
    add("seamonkey", "SeaMonkey", G, "SeaMonkey", "org.mozilla.seamonkey", nullptr, "SeaMonkey", nullptr);
    add("mercury", "Mercury", G, "mercury", "org.mozilla.mercury", "org.chromium.mercury", "Mercury", nullptr);
    add("firedragon", "FireDragon", G, "firedragon", "org.garudalinux.firedragon", nullptr, "FireDragon", nullptr);
    add("icecat", "GNU IceCat", G, "IceCat", "org.gnu.icecat", nullptr, "GNU IceCat", "IceCat");
    add("r3dfox", "R3dfox", G, "R3dfox", "net.eclipsecommunity.r3dfox", nullptr, "R3dfox", nullptr);
    add("cachy", "Cachy Browser", G, "Cachy-Browser", "org.cachyos.cachy-browser", nullptr, "Cachy Browser", nullptr);
    add("abrowser", "ABrowser", G, "ABrowser", "org.trisquel.abrowser", nullptr, "ABrowser", nullptr);
    add("cyberfox", "Cyberfox", G, "Cyberfox", "org.8pecxstudios.cyberfox", nullptr, "Cyberfox", nullptr);
    add("kmeleon", "K-Meleon", G, "K-Meleon", "org.kmeleon.kmeleon", nullptr, "K-Meleon", nullptr);
    add("glide", "Glide", G, "Glide", "app.glide.Glide", nullptr, "Glide", nullptr);
    add("midori", "Midori", G, "midori", "org.astian.midori", nullptr, "Midori", nullptr);
    add("midori_ng", "Midori NG", G, "Midori Next Generation", "org.astian.midori.ng", nullptr, "Midori Next Generation", nullptr);
    add("camino", "Camino", G, "Camino", "org.mozilla.camino", nullptr, "Camino", nullptr);

    // Brave, Edge, Vivaldi, Opera channels
    add("brave_beta", "Brave Beta", C, "BraveSoftware/Brave-Browser-Beta", "com.brave.Browser.beta", nullptr, "Brave Browser Beta", nullptr);
    add("brave_nightly", "Brave Nightly", C, "BraveSoftware/Brave-Browser-Nightly", "com.brave.Browser.nightly", nullptr, "Brave Browser Nightly", nullptr);
    add("brave_dev", "Brave Dev", C, "BraveSoftware/Brave-Browser-Dev", "com.brave.Browser.dev", nullptr, "Brave Browser Dev", nullptr);
    add("edge_beta", "Edge Beta", C, "Microsoft Edge Beta", "com.microsoft.edgemac.Beta", nullptr, "Microsoft Edge Beta", nullptr);
    add("edge_dev", "Edge Dev", C, "Microsoft Edge Dev", "com.microsoft.edgemac.Dev", nullptr, "Microsoft Edge Dev", nullptr);
    add("edge_canary", "Edge Canary", C, "Microsoft Edge Canary", "com.microsoft.edgemac.Canary", nullptr, "Microsoft Edge Canary", nullptr);
    add("vivaldi_snapshot", "Vivaldi Snapshot", C, "Vivaldi Snapshot", "com.vivaldi.Vivaldi.snapshot", nullptr, "Vivaldi Snapshot", nullptr);
    add("vivaldi_dev", "Vivaldi Dev", C, "Vivaldi Dev", "com.vivaldi.Vivaldi.dev", nullptr, "Vivaldi Dev", nullptr);
    add("opera_gx", "Opera GX", C, "com.operasoftware.OperaGX", "com.operasoftware.OperaGX", nullptr, "Opera GX", nullptr);
    add("opera_air", "Opera Air", C, "com.operasoftware.OperaAir", "com.operasoftware.OperaAir", nullptr, "Opera Air", nullptr);
    add("opera_neon", "Opera Neon", C, "com.operasoftware.OperaNeon", "com.operasoftware.OperaNeon", nullptr, "Opera Neon", nullptr);
    add("opera_crypto", "Opera Crypto", C, "com.operasoftware.OperaCrypto", "com.operasoftware.OperaCrypto", nullptr, "Opera Crypto", nullptr);
    add("opera_beta", "Opera Beta", C, "com.operasoftware.OperaNext", "com.operasoftware.OperaNext", nullptr, "Opera Beta", nullptr);
    add("opera_developer", "Opera Developer", C, "com.operasoftware.OperaDeveloper", "com.operasoftware.OperaDeveloper", nullptr, "Opera Developer", nullptr);

    // AI, Workspace, Productivity, Privacy, Regional & Developer browsers
    add("comet", "Comet", C, "Comet", "ai.perplexity.comet", nullptr, "Comet", nullptr);
    add("perplexity", "Perplexity", C, "Perplexity", "ai.perplexity.app", nullptr, "Perplexity", nullptr);
    add("chatgpt_atlas", "ChatGPT Atlas", C, "com.openai.atlas", "com.openai.atlas", nullptr, "ChatGPT Atlas", "Atlas");
    add("sigmaos", "SigmaOS", S, "SigmaOS", "com.sigmaos.sigmaos.macos", nullptr, "SigmaOS", nullptr);
    add("sidekick", "Sidekick", C, "Sidekick", "com.pushplaylabs.sidekick", nullptr, "Sidekick", nullptr);
    add("wavebox", "Wavebox", C, "WaveboxApp", "com.bookry.wavebox", nullptr, "Wavebox", nullptr);
    add("duckduckgo", "DuckDuckGo", S, "DuckDuckGo", "com.duckduckgo.macos.browser", nullptr, "DuckDuckGo", nullptr);
    add("yandex", "Yandex", C, "Yandex/YandexBrowser", "ru.yandex.desktop.yandex-browser", nullptr, "Yandex", nullptr);
    add("yandex_beta", "Yandex Beta", C, "Yandex/YandexBrowserBeta", "ru.yandex.desktop.yandex-browser.beta", nullptr, "Yandex Beta", nullptr);
    add("coccoc", "CocCoc", C, "CocCoc/Browser", "com.coccoc.Browser", nullptr, "CocCoc", "Cốc Cốc");
    add("coccoc_beta", "CocCoc Beta", C, "CocCoc/BrowserBeta", "com.coccoc.Browser.beta", nullptr, "CocCoc Beta", nullptr);
    add("whale", "Whale", C, "Naver/Whale", "com.naver.Whale", nullptr, "Whale", "NAVER Whale");
    add("whale_beta", "Whale Beta", C, "Naver/WhaleBeta", "com.naver.Whale.beta", nullptr, "Whale Beta", nullptr);
    add("maxthon", "Maxthon", C, "Maxthon", "com.maxthon.mac.Maxthon", nullptr, "Maxthon", nullptr);
    add("mx5", "Maxthon 5", C, "Maxthon5", "com.maxthon.mx5", nullptr, "Maxthon 5", nullptr);
    add("slimjet", "Slimjet", C, "Slimjet", "com.flashpeak.slimjet", nullptr, "Slimjet", nullptr);
    add("epic", "Epic Privacy Browser", C, "HiddenReflex/Epic", "com.hiddenreflex.Epic", nullptr, "Epic", "Epic Privacy Browser");
    add("falkon", "Falkon", C, "falkon", "org.kde.falkon", nullptr, "Falkon", nullptr);
    add("falkon_nightly", "Falkon Nightly", C, "FalkonNightly", "org.kde.falkon.nightly", nullptr, "Falkon Nightly", nullptr);
    add("polypane", "Polypane", C, "Polypane", "com.firstversionist.polypane", nullptr, "Polypane", nullptr);
    add("responsively", "Responsively", C, "ResponsivelyApp", "app.responsively", nullptr, "Responsively", "ResponsivelyApp");
    add("blisk", "Blisk", C, "Blisk", "com.blisk.blisk", nullptr, "Blisk", nullptr);
    add("shift", "Shift", C, "Shift", "com.rdbrck.shift", nullptr, "Shift", nullptr);
    add("rambox", "Rambox", C, "Rambox", "com.grupovirtualia.ramboxpro", nullptr, "Rambox", nullptr);
    add("ferdium", "Ferdium", C, "Ferdium", "org.ferdium.ferdium-app", nullptr, "Ferdium", nullptr);
    add("station", "Station", C, "Station", "org.getstation.Station", nullptr, "Station", nullptr);
    add("biscuit", "Biscuit", C, "Biscuit", "com.eatbiscuit.biscuit", nullptr, "Biscuit", nullptr);
    add("webcatalog", "WebCatalog", C, "WebCatalog", "com.webcatalog.jordan", nullptr, "WebCatalog", nullptr);
    add("tangram", "Tangram", C, "Tangram", "re.sonny.Tangram", nullptr, "Tangram", nullptr);
    add("ghost", "Ghost Browser", C, "GhostBrowser", "com.ghostbrowser.ghost", nullptr, "Ghost Browser", nullptr);
    add("island", "Island", C, "Island", "io.island.Island", nullptr, "Island", nullptr);
    add("horse", "Horse Browser", C, "Horse", "app.browser.horse", nullptr, "Horse", "Horse Browser");
    add("min", "Min", C, "Min", "com.electron.min", nullptr, "Min", nullptr);
    add("stack", "Stack", C, "Stack", "com.stackbrowser.stack", nullptr, "Stack", nullptr);
    add("fierce", "Fierce", C, "Fierce", "com.fiercebrowser.fierce", nullptr, "Fierce", nullptr);
    add("sleipnir", "Sleipnir", C, "Fenrir Inc/Sleipnir", "jp.co.fenrir.Sleipnir", nullptr, "Sleipnir", nullptr);
    add("qqbrowser", "QQ Browser", C, "QQBrowser", "com.tencent.QQBrowser", nullptr, "QQBrowser", "QQ Browser");
    add("360", "360 Browser", C, "360Chrome", "com.qihoo.360browser", nullptr, "360 Browser", nullptr);
    add("avast", "Avast Secure Browser", C, "AVAST Software/Browser", "com.avast.browser", nullptr, "Avast Secure Browser", nullptr);
    add("avg", "AVG Secure Browser", C, "AVG/Browser", "com.avg.browser", nullptr, "AVG Secure Browser", nullptr);
    add("ccleaner", "CCleaner Browser", C, "CCleaner Browser", "com.piriform.ccleaner.browser", nullptr, "CCleaner Browser", nullptr);
    add("norton", "Norton Private Browser", C, "Norton/Secure Browser", "com.norton.browser", nullptr, "Norton Private Browser", nullptr);
    add("wave", "Wave Browser", C, "WaveBrowser", "com.wavesor.wavebrowser", nullptr, "Wave Browser", nullptr);
    add("aloha", "Aloha", C, "Aloha", "com.alohamobile.aloha", nullptr, "Aloha", nullptr);
    add("colibri", "Colibri", C, "Colibri", "opqr.co.colibri", nullptr, "Colibri", nullptr);
    add("vortex", "Vortex", C, "Vortex", "io.vortex.browser", nullptr, "Vortex", nullptr);
    add("hyperbeam", "Hyperbeam", C, "Hyperbeam", "com.hyperbeam.desktop", nullptr, "Hyperbeam", nullptr);
    add("mighty", "Mighty", C, "Mighty", "com.mightyapp.mighty", nullptr, "Mighty", nullptr);
    add("ur", "UR Browser", C, "UR Browser", "com.adaptivebee.ur", nullptr, "UR Browser", nullptr);
    add("icedragon", "Comodo IceDragon", G, "Comodo/IceDragon", "com.comodo.icedragon", nullptr, "Comodo IceDragon", nullptr);
    add("dragon", "Comodo Dragon", C, "Comodo/Dragon", "com.comodo.dragon", nullptr, "Comodo Dragon", nullptr);
    add("torch", "Torch", C, "Torch", "com.torchmedia.torch", nullptr, "Torch", nullptr);
    add("avant", "Avant Browser", C, "Avant", "com.avantforce.avant", nullptr, "Avant Browser", nullptr);
    add("lunascape", "Lunascape", C, "Lunascape", "jp.co.lunascape.Orion", nullptr, "Lunascape", nullptr);
    add("rockmelt", "Rockmelt", C, "Rockmelt", "com.rockmelt.rockmelt", nullptr, "Rockmelt", nullptr);
    add("flock", "Flock", C, "Flock", "com.flock.flock", nullptr, "Flock", nullptr);
    add("kinza", "Kinza", C, "Kinza", "jp.kinza.Kinza", nullptr, "Kinza", nullptr);
    add("atom", "Atom", C, "Mail.Ru/Atom", "ru.mail.atom", nullptr, "Atom", nullptr);
    add("amigo", "Amigo", C, "Mail.Ru/Amigo", "ru.mail.amigo", nullptr, "Amigo", nullptr);
    add("sputnik", "Sputnik", C, "Sputnik", "ru.sputnik.browser", nullptr, "Sputnik", nullptr);
    add("uc", "UC Browser", C, "UCBrowser", "com.uc.browser", nullptr, "UC Browser", nullptr);
    add("sogou", "Sogou Explorer", C, "SogouExplorer", "com.sogou.SogouExplorer", nullptr, "Sogou Explorer", nullptr);
    add("liebao", "Cheetah Browser", C, "liebao", "com.cmcm.liebao", nullptr, "Cheetah Browser", nullptr);
    add("deta_surf", "Deta Surf", C, "Deta/Surf", "space.deta.surf", nullptr, "Surf", nullptr);
    add("browse", "Browse", C, "Browse", "com.browse.browser", nullptr, "Browse", nullptr);
    add("qutebrowser", "qutebrowser", C, "qutebrowser", "org.qutebrowser.qutebrowser", nullptr, "qutebrowser", nullptr);
    add("vieb", "Vieb", C, "Vieb", "com.github.jelmerro.vieb", nullptr, "Vieb", nullptr);
    add("nyxt", "Nyxt", S, "nyxt", "engineer.atlas.nyxt", nullptr, "Nyxt", nullptr);
    add("otter", "Otter Browser", C, "Otter", "org.otter-browser.otter-browser", nullptr, "Otter Browser", nullptr);
    add("konqueror", "Konqueror", S, "konqueror", "org.kde.konqueror", nullptr, "Konqueror", nullptr);
    add("netsurf", "NetSurf", S, "NetSurf", "org.netsurf-browser.netsurf", nullptr, "NetSurf", nullptr);
    add("surf", "surf", S, "surf", "org.suckless.surf", nullptr, "surf", nullptr);
    add("luakit", "luakit", S, "luakit", "org.luakit.luakit", nullptr, "luakit", nullptr);
    add("badwolf", "Badwolf", S, "badwolf", "me.hacktivis.badwolf", nullptr, "Badwolf", nullptr);
    add("dooble", "Dooble", C, "Dooble", "io.github.textbrowser.dooble", nullptr, "Dooble", nullptr);
    add("amaya", "Amaya", S, "Amaya", "org.w3.amaya", nullptr, "Amaya", nullptr);
    add("gologin", "Orbita (GoLogin)", C, "GoLogin", "com.gologin.orbita", nullptr, "Orbita", nullptr);
    add("adspower", "SunBrowser", C, "AdsPower", "com.adspower.sunbrowser", nullptr, "SunBrowser", nullptr);
    add("dolphin_anty", "Dolphin Anty", C, "Dolphin Anty", "ru.dolphin.anty", nullptr, "Dolphin Anty", nullptr);
    add("octo", "Octo Browser", C, "OctoBrowser", "net.octobrowser.app", nullptr, "Octo Browser", nullptr);
    add("multilogin", "Mimic", C, "Multilogin/Mimic", "com.multilogin.mimic", nullptr, "Mimic", nullptr);
    add("incogniton", "Incogniton", C, "Incogniton", "com.incogniton.app", nullptr, "Incogniton", nullptr);

    return list;
  }());
  return *kRegistry;
}

std::vector<MacBrowserSpec> DiscoverAllMacBrowsers() {
  std::vector<MacBrowserSpec> result = GetMacBrowserRegistry();
  std::set<std::string> claimed_rels;
  std::set<std::string> claimed_bids;
  std::set<std::string> claimed_names;

  auto register_claims = [&](const MacBrowserSpec& s) {
    if (!s.app_support_rel.empty()) {
      std::string rel_low = base::ToLowerASCII(s.app_support_rel);
      claimed_rels.insert(rel_low);
      if (rel_low.ends_with("/user data") && rel_low.size() > 10) {
        claimed_rels.insert(rel_low.substr(0, rel_low.size() - 10));
      } else {
        claimed_rels.insert(rel_low + "/user data");
      }
    }
    if (!s.bundle_id.empty()) {
      claimed_bids.insert(base::ToLowerASCII(s.bundle_id));
    }
    if (!s.alt_bundle_id.empty()) {
      claimed_bids.insert(base::ToLowerASCII(s.alt_bundle_id));
    }
    if (!s.display_name.empty()) {
      claimed_names.insert(base::ToLowerASCII(s.display_name));
    }
    if (!s.app_name.empty()) {
      claimed_names.insert(base::ToLowerASCII(s.app_name));
    }
    if (!s.alt_app_name.empty()) {
      claimed_names.insert(base::ToLowerASCII(s.alt_app_name));
    }
  };
  for (const MacBrowserSpec& s : result) {
    register_claims(s);
  }

  std::vector<DiscoveredMacBrowserApp> installed_apps =
      DiscoverInstalledBrowserAppsMac();

  // Match installed `.app` bundles to known registry specs when explicit_app_path
  // is empty so every known browser gets its exact native `.app` bundle path.
  for (MacBrowserSpec& spec : result) {
    const std::string bid_lo = base::ToLowerASCII(spec.bundle_id);
    const std::string alt_lo = base::ToLowerASCII(spec.alt_bundle_id);
    const std::string name_lo = base::ToLowerASCII(spec.app_name);
    const std::string alt_name_lo = base::ToLowerASCII(spec.alt_app_name);
    for (const DiscoveredMacBrowserApp& app : installed_apps) {
      const std::string abid = base::ToLowerASCII(app.bundle_id);
      const std::string aname = base::ToLowerASCII(app.display_name);
      if ((!bid_lo.empty() && abid == bid_lo) ||
          (!alt_lo.empty() && abid == alt_lo) ||
          (!name_lo.empty() && aname == name_lo) ||
          (!alt_name_lo.empty() && aname == alt_name_lo)) {
        spec.explicit_app_path = app.app_path;
        break;
      }
    }
  }

  const base::FilePath home = ResolveHomeDir();
  const base::FilePath app_sup =
      home.empty()
          ? base::FilePath()
          : home.AppendASCII("Library").AppendASCII("Application Support");

  std::set<std::string> emitted_ids;
  for (const auto& s : result) {
    emitted_ids.insert(s.browser_id);
  }

  auto find_app_for_rel =
      [&](const std::string& display_name,
          const std::string& raw_dir_name) -> const DiscoveredMacBrowserApp* {
    std::string d_lo = base::ToLowerASCII(display_name);
    std::string r_lo = base::ToLowerASCII(raw_dir_name);
    for (const DiscoveredMacBrowserApp& app : installed_apps) {
      std::string abid = base::ToLowerASCII(app.bundle_id);
      std::string aname = base::ToLowerASCII(app.display_name);
      if (aname == d_lo || aname == r_lo || abid == r_lo) {
        return &app;
      }
    }
    return nullptr;
  };

  if (!app_sup.empty() && IsDirectoryNonSymlink(app_sup)) {
    size_t scanned = 0;
    base::FileEnumerator top_enum(app_sup, false,
                                  base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = top_enum.Next(); !p.empty() && scanned < 220;
         p = top_enum.Next()) {
      ++scanned;
      std::string top_name = p.BaseName().AsUTF8Unsafe();
      if (ShouldSkipAutoDiscoveryDir(top_name)) {
        continue;
      }
      auto maybe_add_dir = [&](const base::FilePath& dir,
                               const base::FilePath& parent,
                               const std::string& rel) {
        std::string rel_lo = base::ToLowerASCII(rel);
        if (claimed_rels.contains(rel_lo)) {
          return false;
        }
        std::optional<BrowserEngineKind> eng = DetectBrowserDirEngine(dir);
        if (!eng) {
          return false;
        }
        std::string key = SanitizeAutoKey(rel);
        if (key.empty()) {
          return false;
        }
        std::string bid = "auto:" + key;
        if (!emitted_ids.insert(bid).second) {
          return true;
        }
        MacBrowserSpec auto_spec;
        auto_spec.browser_id = std::move(bid);
        auto_spec.display_name = DeriveDisplayNameFromRel(dir, parent);
        auto_spec.engine = *eng;
        auto_spec.app_support_rel = rel;
        auto_spec.app_name = auto_spec.display_name;
        auto_spec.is_auto_discovered = true;
        if (const DiscoveredMacBrowserApp* matched_app =
                find_app_for_rel(auto_spec.display_name,
                                 dir.BaseName().AsUTF8Unsafe())) {
          auto_spec.bundle_id = matched_app->bundle_id;
          auto_spec.explicit_app_path = matched_app->app_path;
        }
        register_claims(auto_spec);
        result.push_back(std::move(auto_spec));
        return true;
      };

      if (maybe_add_dir(p, base::FilePath(), top_name)) {
        continue;
      }
      if (claimed_rels.contains(base::ToLowerASCII(top_name))) {
        continue;
      }
      // Depth-2 vendor subdirectory scan (e.g. Vendor/BrowserName).
      size_t sub_scanned = 0;
      base::FileEnumerator sub_enum(p, false, base::FileEnumerator::DIRECTORIES);
      for (base::FilePath sp = sub_enum.Next(); !sp.empty() && sub_scanned < 24;
           sp = sub_enum.Next()) {
        ++sub_scanned;
        std::string sub_name = sp.BaseName().AsUTF8Unsafe();
        if (ShouldSkipAutoDiscoveryDir(sub_name)) {
          continue;
        }
        maybe_add_dir(sp, p, top_name + "/" + sub_name);
      }
    }
  }

  // Also include any installed macOS browser `.app` bundle not yet claimed
  // (e.g. newly installed browser with or without a named Application Support dir).
  for (const DiscoveredMacBrowserApp& app : installed_apps) {
    std::string abid = base::ToLowerASCII(app.bundle_id);
    std::string aname = base::ToLowerASCII(app.display_name);
    if ((!abid.empty() && claimed_bids.contains(abid)) ||
        (!aname.empty() && claimed_names.contains(aname))) {
      continue;
    }
    std::string key = SanitizeAutoKey(
        !app.bundle_id.empty() ? app.bundle_id : app.display_name);
    if (key.empty()) {
      continue;
    }
    std::string bid = "auto:app_" + key;
    if (!emitted_ids.insert(bid).second) {
      continue;
    }
    MacBrowserSpec auto_spec;
    auto_spec.browser_id = std::move(bid);
    auto_spec.display_name = app.display_name;
    auto_spec.bundle_id = app.bundle_id;
    auto_spec.app_name = app.display_name;
    auto_spec.explicit_app_path = app.app_path;
    auto_spec.is_auto_discovered = true;
    auto_spec.engine = BrowserEngineKind::kChromium;
    if (!app_sup.empty()) {
      for (const std::string& cand : {app.display_name, app.bundle_id}) {
        if (cand.empty()) continue;
        base::FilePath d = app_sup.AppendASCII(cand);
        if (auto eng = DetectBrowserDirEngine(d)) {
          auto_spec.engine = *eng;
          auto_spec.app_support_rel = cand;
          break;
        }
      }
    }
    register_claims(auto_spec);
    result.push_back(std::move(auto_spec));
  }

  return result;
}

std::optional<MacBrowserSpec> FindMacBrowserSpec(std::string_view source) {
  for (const MacBrowserSpec& s : GetMacBrowserRegistry()) {
    if (s.browser_id == source) {
      return s;
    }
  }
  if (base::StartsWith(source, "auto:", base::CompareCase::SENSITIVE)) {
    for (const MacBrowserSpec& s : DiscoverAllMacBrowsers()) {
      if (s.browser_id == source) {
        return s;
      }
    }
  }
  return std::nullopt;
}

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

  if (source == "html") {
    out.display_name = "HTML Bookmarks";
    ImportHtmlBookmarksExport(home, /*safari_hint=*/false, &out);
    return out;
  }
  if (source == "safari_html") {
    out.display_name = "Safari HTML";
    ImportHtmlBookmarksExport(home, /*safari_hint=*/true, &out);
    return out;
  }
  if (source == "ass_bundle") {
    out.display_name = "ass bundle";
    ImportAssHandoverBundle(home, &out);
    return out;
  }

  std::optional<MacBrowserSpec> spec = FindMacBrowserSpec(source);
  if (!spec) {
    out.error = "Unsupported import source.";
    return out;
  }
  out.display_name = spec->display_name;

  if (spec->engine == BrowserEngineKind::kWebKitSafari &&
      (spec->browser_id == "safari" || spec->browser_id == "safari_tp")) {
    base::FilePath dir =
        spec->browser_id == "safari"
            ? home.AppendASCII("Library").AppendASCII("Safari")
            : home.AppendASCII("Library").AppendASCII("SafariTechnologyPreview");
    ImportSafariData(dir, &out);
  } else if (spec->engine == BrowserEngineKind::kGecko &&
             !spec->app_support_rel.empty()) {
    base::FilePath profiles_dir =
        app_sup.AppendASCII(spec->app_support_rel).AppendASCII("Profiles");
    if (IsDirectoryNonSymlink(profiles_dir)) {
      std::set<std::string> seen_urls;
      std::set<std::string> seen_history;
      base::FileEnumerator e(profiles_dir, false,
                             base::FileEnumerator::DIRECTORIES);
      for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
        base::FilePath places = p.AppendASCII("places.sqlite");
        if (IsRegularNonSymlink(places)) {
          ImportZenPlacesDb(places, &out, &seen_urls, &seen_history);
        }
        ImportZenFallbackFiles(p, &out, &seen_urls);
      }
    }
    out.ok = true;
  } else if (!spec->app_support_rel.empty()) {
    base::FilePath ud = ResolveChromiumBaseDir(app_sup, *spec);
    ImportChromiumUserDataDir(ud, spec->browser_id, selected_profiles, &out);
    if (spec->has_arc_sidebar) {
      ImportArcSidebar(ud.BaseName().AsUTF8Unsafe() == "User Data"
                           ? ud.DirName()
                           : ud,
                       &out);
    }
    out.ok = true;
  } else {
    out.ok = true;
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
