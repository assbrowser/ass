// Copyright 2026 The Ass Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_session_snapshot.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/containers/flat_map.h"
#include "base/containers/flat_set.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/posix/eintr_wrapper.h"
#include "base/scoped_observation.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/supports_user_data.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "components/prefs/pref_change_registrar.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

constexpr const void* const kSessionSnapshotTrackerKey =
    &kSessionSnapshotTrackerKey;

constexpr char kSnapshotFilename[] = "AssSessionSnapshot.json";
constexpr char kSnapshotTempPrefix[] = ".AssSessionSnapshot.json.tmp.";
constexpr char kCrashGuardFilename[] = "AssCrashGuard.json";
constexpr char kCrashGuardTempPrefix[] = ".AssCrashGuard.json.tmp.";

constexpr int kSnapshotVersion = 1;
constexpr size_t kMaxSnapshotBytes = 2 * 1024 * 1024;
constexpr size_t kMaxSavedTabs = 256;
constexpr double kCrashLoopWindowSeconds = 10.0;
constexpr size_t kCrashLoopThreshold = 2;

AddRestoredTabFn g_add_restored_tab_fn = nullptr;
AckCrashFn g_ack_crash_fn = nullptr;

class AssSessionSnapshotTracker;

std::vector<AssSessionSnapshotTracker*>& LiveTrackers() {
  static base::NoDestructor<std::vector<AssSessionSnapshotTracker*>> trackers;
  return *trackers;
}

std::string NormalizeUrlForMatch(const GURL& url) {
  if (!url.is_valid()) {
    return std::string();
  }
  return url.spec();
}

GURL CanonicalizeUrlForStorage(const GURL& raw_url, Profile* profile) {
  if (!raw_url.is_valid() || raw_url.is_empty()) {
    return GURL();
  }
  GURL copy = raw_url;
  AssWebUIController::HandleAssURLReverse(&copy, profile);
  if (IsAssBlankStartUrl(copy)) {
    return GURL();
  }
  return copy;
}

GURL CanonicalizeUrlForRestore(std::string_view raw_spec, Profile* profile) {
  GURL url(raw_spec);
  if (!url.is_valid() || url.is_empty()) {
    return GURL();
  }
  AssWebUIController::HandleAssURLRewrite(&url, profile);
  if (IsAssBlankStartUrl(url)) {
    return GURL();
  }
  return url;
}

bool WriteJsonAtomicallyInProfileDir(const base::FilePath& profile_dir,
                                     const char* final_name,
                                     const char* temp_prefix,
                                     const base::Value& value,
                                     bool sync_disk) {
  if (profile_dir.empty()) {
    return false;
  }
  std::optional<std::string> json = base::WriteJson(value);
  if (!json) {
    return false;
  }

  int dir_fd = HANDLE_EINTR(
      open(profile_dir.value().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dir_fd < 0) {
    return false;
  }

  const std::string tmp_name =
      std::string(temp_prefix) + base::NumberToString(static_cast<int>(getpid()));
  HANDLE_EINTR(unlinkat(dir_fd, tmp_name.c_str(), 0));

  int fd = HANDLE_EINTR(openat(
      dir_fd, tmp_name.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (fd < 0) {
    IGNORE_EINTR(close(dir_fd));
    return false;
  }

  const bool wrote =
      base::WriteFileDescriptor(fd, *json) && (!sync_disk || HANDLE_EINTR(fsync(fd)) == 0);
  IGNORE_EINTR(close(fd));

  bool ok = wrote && (HANDLE_EINTR(renameat(dir_fd, tmp_name.c_str(), dir_fd,
                                            final_name)) == 0);
  if (!ok) {
    HANDLE_EINTR(unlinkat(dir_fd, tmp_name.c_str(), 0));
  }
  IGNORE_EINTR(close(dir_fd));
  return ok;
}

std::optional<base::DictValue> ReadDictAtomicallyFromProfileDir(
    const base::FilePath& profile_dir,
    const char* filename) {
  if (profile_dir.empty()) {
    return std::nullopt;
  }
  int dir_fd = HANDLE_EINTR(
      open(profile_dir.value().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dir_fd < 0) {
    return std::nullopt;
  }
  int fd = HANDLE_EINTR(
      openat(dir_fd, filename, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  IGNORE_EINTR(close(dir_fd));
  if (fd < 0) {
    return std::nullopt;
  }

  struct stat st = {};
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      static_cast<size_t>(st.st_size) > kMaxSnapshotBytes) {
    IGNORE_EINTR(close(fd));
    return std::nullopt;
  }

  std::string content(static_cast<size_t>(st.st_size), '\0');
  size_t total_read = 0;
  while (total_read < content.size()) {
    ssize_t n = HANDLE_EINTR(
        read(fd, &content[total_read], content.size() - total_read));
    if (n <= 0) {
      break;
    }
    total_read += static_cast<size_t>(n);
  }
  IGNORE_EINTR(close(fd));
  content.resize(total_read);

  std::optional<base::Value> parsed =
      base::JSONReader::Read(content, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  return std::move(*parsed).TakeDict();
}

struct SnapshotTabEntry {
  GURL url;
  std::string title;
  std::string space_id;
  bool pinned = false;
  std::string split_group;
  double last_active_ms = 0.0;
};

struct ParsedSnapshot {
  double updated_at = 0.0;
  std::string active_space_id = "personal";
  int active_tab_index = -1;
  std::vector<SnapshotTabEntry> tabs;
};

std::string ValidateSpaceId(const base::ListValue& spaces,
                            std::string_view raw) {
  std::string norm = NormalizeSpaceId(raw);
  if (norm == kDraftSpaceId) {
    norm = "personal";
  }
  if (!HasSpaceId(spaces, norm)) {
    return "personal";
  }
  return norm;
}

ParsedSnapshot ParseSnapshotDict(const base::DictValue& dict,
                                 Profile* profile,
                                 const base::ListValue& spaces) {
  ParsedSnapshot out;
  if (std::optional<double> ts = dict.FindDouble("updated_at")) {
    out.updated_at = *ts;
  }
  if (const std::string* active_sp = dict.FindString("active_space_id")) {
    out.active_space_id = ValidateSpaceId(spaces, *active_sp);
  }
  if (std::optional<int> active_idx = dict.FindInt("active_tab_index")) {
    out.active_tab_index = *active_idx;
  }
  const base::ListValue* raw_tabs = dict.FindList("tabs");
  if (!raw_tabs) {
    return out;
  }
  for (const base::Value& item : *raw_tabs) {
    if (!item.is_dict() || out.tabs.size() >= kMaxSavedTabs) {
      continue;
    }
    const base::DictValue& td = item.GetDict();
    const std::string* raw_url = td.FindString("url");
    if (!raw_url || raw_url->empty()) {
      continue;
    }
    GURL url = CanonicalizeUrlForRestore(*raw_url, profile);
    if (!url.is_valid()) {
      continue;
    }
    SnapshotTabEntry entry;
    entry.url = std::move(url);
    if (const std::string* title = td.FindString("title")) {
      entry.title = SanitizeChromeText(*title, 200);
    }
    const std::string* raw_space = td.FindString("space_id");
    entry.space_id =
        ValidateSpaceId(spaces, raw_space ? *raw_space : std::string_view());
    entry.pinned = td.FindBool("pinned").value_or(false);
    if (const std::string* sg = td.FindString("split_group")) {
      entry.split_group = *sg;
    }
    if (std::optional<double> la = td.FindDouble("last_active_ms")) {
      entry.last_active_ms = *la;
    }
    out.tabs.push_back(std::move(entry));
  }
  if (out.tabs.empty()) {
    out.active_tab_index = -1;
  } else if (out.active_tab_index < 0 ||
             out.active_tab_index >= static_cast<int>(out.tabs.size())) {
    out.active_tab_index = 0;
  }
  return out;
}

int CountDistinctSpaces(const ParsedSnapshot& snap) {
  base::flat_set<std::string> seen;
  for (const auto& t : snap.tabs) {
    seen.insert(t.space_id);
  }
  return static_cast<int>(seen.size());
}

void ApplySplitGroups(TabStripModel* model,
                      const std::vector<SnapshotTabEntry>& entries,
                      const std::vector<content::WebContents*>& restored_wcs) {
  if (!model || entries.size() != restored_wcs.size()) {
    return;
  }
  std::map<std::string, std::vector<content::WebContents*>> groups;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (!entries[i].split_group.empty() && restored_wcs[i]) {
      groups[entries[i].split_group].push_back(restored_wcs[i]);
    }
  }
  for (const auto& [group_id, wcs] : groups) {
    if (wcs.size() < 2) {
      continue;
    }
    int idx_a = model->GetIndexOfWebContents(wcs[0]);
    int idx_b = model->GetIndexOfWebContents(wcs[1]);
    if (idx_a == TabStripModel::kNoTab || idx_b == TabStripModel::kNoTab ||
        idx_a == idx_b || model->IsTabPinned(idx_a) || model->IsTabPinned(idx_b) ||
        model->GetSplitForTab(idx_a).has_value() ||
        model->GetSplitForTab(idx_b).has_value()) {
      continue;
    }
    model->AddToNewSplit(
        {idx_a, idx_b},
        split_tabs::SplitTabVisualData(split_tabs::SplitTabLayout::kSideBySide),
        split_tabs::SplitTabCreatedSource::kTabContextMenu);
  }
}

class AssSessionSnapshotTracker : public base::SupportsUserData::Data,
                                  public ProfileObserver,
                                  public BrowserCollectionObserver,
                                  public TabStripModelObserver {
 public:
  explicit AssSessionSnapshotTracker(Profile* profile);
  AssSessionSnapshotTracker(const AssSessionSnapshotTracker&) = delete;
  AssSessionSnapshotTracker& operator=(const AssSessionSnapshotTracker&) =
      delete;
  ~AssSessionSnapshotTracker() override;

  bool is_shut_down() const { return shut_down_; }
  void Shutdown();
  Profile* profile() { return profile_; }

  void CaptureAndFlush(bool sync_disk, bool commit_prefs);
  void NotifyBrowserClosing(BrowserWindowInterface* browser, bool is_quitting);
  void NotifyTabSpaceChanged(content::WebContents* wc);
  void FlushOnTerminate();

  void ReconcileStartup(BrowserWindowInterface* browser,
                        bool is_process_startup,
                        bool is_post_crash_launch);
  void ReconcileOnReopen(BrowserWindowInterface* browser);

  std::optional<StartupRestorePrompt> GetPendingPrompt() const;
  bool RestorePreviousForBrowser(BrowserWindowInterface* browser);
  void DismissPrompt();
  base::DictValue LoadBestSnapshotDict() const;

 private:
  class TabObserver : public content::WebContentsObserver {
   public:
    TabObserver(AssSessionSnapshotTracker* owner, content::WebContents* wc)
        : content::WebContentsObserver(wc), owner_(owner) {}
    ~TabObserver() override = default;

    void DidFinishNavigation(
        content::NavigationHandle* navigation_handle) override;
    void DidStopLoading() override;
    void TitleWasSet(content::NavigationEntry* entry) override;
    void WebContentsDestroyed() override;

   private:
    raw_ptr<AssSessionSnapshotTracker> owner_;
  };

  void AttachToExistingBrowsers();
  void ObserveBrowser(BrowserWindowInterface* browser);
  void UnobserveBrowser(BrowserWindowInterface* browser);
  void EnsureTabObserver(content::WebContents* wc);
  void RemoveTabObserver(content::WebContents* wc);

  void ScheduleTitleFlush();
  void OnPrefChanged();

  std::optional<base::DictValue> BuildSnapshotDictFromLiveState(
      bool include_closing_browsers) const;
  bool WriteSnapshotDict(const base::DictValue& dict,
                         bool sync_disk,
                         bool commit_prefs);
  bool HasNonEmptySavedSnapshot() const;

  std::vector<double> LoadCrashTimestamps() const;
  void SaveCrashTimestamps(const std::vector<double>& timestamps, bool sync_disk);
  void ClearCrashGuardIfHealthy();

  bool RestoreSnapshotIntoBrowser(BrowserWindowInterface* browser,
                                  const ParsedSnapshot& snap,
                                  const base::ListValue& spaces);

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

  // BrowserCollectionObserver:
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;
  void OnBrowserActivated(BrowserWindowInterface* browser) override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override;
  void OnSplitTabChanged(const SplitTabChange& change) override;
  void WillCloseAllTabs(TabStripModel* tab_strip_model) override;
  void CloseAllTabsStopped(TabStripModel* tab_strip_model,
                           CloseAllStoppedReason reason) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;

  raw_ptr<Profile> profile_;
  base::ScopedObservation<Profile, ProfileObserver> profile_obs_{this};
  base::ScopedObservation<ProfileBrowserCollection, BrowserCollectionObserver>
      collection_obs_{this};
  base::flat_set<raw_ptr<TabStripModel>> observed_models_;
  base::flat_set<raw_ptr<BrowserWindowInterface>> closing_browsers_;
  base::flat_set<raw_ptr<TabStripModel>> close_all_models_;
  base::flat_map<raw_ptr<content::WebContents>, std::unique_ptr<TabObserver>>
      tab_observers_;
  PrefChangeRegistrar pref_registrar_;
  base::OneShotTimer title_debounce_timer_;

  bool shut_down_ = false;
  bool restoring_ = false;
  bool capturing_ = false;
  bool startup_reconciled_ = false;
  std::optional<StartupRestorePrompt> pending_prompt_;
};

void AssSessionSnapshotTracker::TabObserver::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (!navigation_handle || !navigation_handle->IsInPrimaryMainFrame() ||
      !navigation_handle->HasCommitted()) {
    return;
  }
  if (!navigation_handle->IsErrorPage() && owner_->profile_ &&
      !owner_->profile_->IsOffTheRecord()) {
    if (PrefService* prefs = owner_->profile_->GetPrefs()) {
      const GURL& url = navigation_handle->GetURL();
      if (url.is_valid() && (url.SchemeIsHTTPOrHTTPS() || url.SchemeIsFile())) {
        const std::string fallback_space =
            NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
        const std::string tab_space =
            GetOrAssignTabSpace(web_contents(), fallback_space);
        const std::string profile_id =
            NormalizeProfileId(ResolveSpaceProfileLabel(prefs, tab_space));
        RecordProfileHistoryVisit(prefs, profile_id, url);
      }
    }
  }
  owner_->CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
}

void AssSessionSnapshotTracker::TabObserver::DidStopLoading() {
  if (owner_ && owner_->profile_ && !owner_->profile_->IsOffTheRecord() &&
      web_contents() && !web_contents()->WasDiscarded()) {
    ScheduleBackgroundSleepSweep(owner_->profile_, /*fast=*/false);
  }
}

void AssSessionSnapshotTracker::TabObserver::TitleWasSet(
    content::NavigationEntry* /*entry*/) {
  owner_->ScheduleTitleFlush();
}

void AssSessionSnapshotTracker::TabObserver::WebContentsDestroyed() {
  content::WebContents* wc = web_contents();
  Observe(nullptr);
  owner_->RemoveTabObserver(wc);
}

AssSessionSnapshotTracker::AssSessionSnapshotTracker(Profile* profile)
    : profile_(profile) {
  LiveTrackers().push_back(this);
  profile_obs_.Observe(profile_);

  if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
    collection_obs_.Observe(collection);
  }
  if (PrefService* prefs = profile_->GetPrefs()) {
    pref_registrar_.Init(prefs);
    if (prefs->FindPreference(kPrefActiveSpace)) {
      pref_registrar_.Add(
          kPrefActiveSpace,
          base::BindRepeating(&AssSessionSnapshotTracker::OnPrefChanged,
                              base::Unretained(this)));
    }
    if (prefs->FindPreference(kPrefSpacesJson)) {
      pref_registrar_.Add(
          kPrefSpacesJson,
          base::BindRepeating(&AssSessionSnapshotTracker::OnPrefChanged,
                              base::Unretained(this)));
    }
    if (prefs->FindPreference(kPrefPinnedItems)) {
      pref_registrar_.Add(
          kPrefPinnedItems,
          base::BindRepeating(&AssSessionSnapshotTracker::OnPrefChanged,
                              base::Unretained(this)));
    }
  }
  AttachToExistingBrowsers();
}

AssSessionSnapshotTracker::~AssSessionSnapshotTracker() {
  Shutdown();
}

void AssSessionSnapshotTracker::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  FlushOnTerminate();
  Shutdown();
}

void AssSessionSnapshotTracker::Shutdown() {
  if (shut_down_) {
    return;
  }
  shut_down_ = true;
  title_debounce_timer_.Stop();
  pref_registrar_.RemoveAll();
  collection_obs_.Reset();
  TabStripModelObserver::StopObservingAll(this);
  observed_models_.clear();
  profile_obs_.Reset();
  closing_browsers_.clear();
  close_all_models_.clear();
  tab_observers_.clear();
  std::erase(LiveTrackers(), this);
  profile_ = nullptr;
}

void AssSessionSnapshotTracker::AttachToExistingBrowsers() {
  if (shut_down_ || !profile_) {
    return;
  }
  auto* collection = ProfileBrowserCollection::GetForProfile(profile_);
  if (!collection) {
    return;
  }
  collection->ForEach([&](BrowserWindowInterface* b) {
    ObserveBrowser(b);
    return true;
  });
}

void AssSessionSnapshotTracker::ObserveBrowser(BrowserWindowInterface* b) {
  if (shut_down_ || !b ||
      b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
      !b->GetTabStripModel()) {
    return;
  }
  TabStripModel* model = b->GetTabStripModel();
  if (!observed_models_.contains(model)) {
    observed_models_.insert(model);
    model->AddObserver(this);
  }
  for (int i = 0; i < model->count(); ++i) {
    EnsureTabObserver(model->GetWebContentsAt(i));
  }
}

void AssSessionSnapshotTracker::UnobserveBrowser(BrowserWindowInterface* b) {
  if (!b) {
    return;
  }
  if (TabStripModel* model = b->GetTabStripModel()) {
    if (observed_models_.contains(model)) {
      model->RemoveObserver(this);
      observed_models_.erase(model);
    }
    close_all_models_.erase(model);
  }
  closing_browsers_.erase(b);
}

void AssSessionSnapshotTracker::EnsureTabObserver(content::WebContents* wc) {
  if (shut_down_ || !wc || tab_observers_.contains(wc)) {
    return;
  }
  tab_observers_.emplace(wc, std::make_unique<TabObserver>(this, wc));
}

void AssSessionSnapshotTracker::RemoveTabObserver(content::WebContents* wc) {
  tab_observers_.erase(wc);
}

void AssSessionSnapshotTracker::ScheduleTitleFlush() {
  if (shut_down_ || restoring_ || pending_prompt_.has_value()) {
    return;
  }
  title_debounce_timer_.Start(
      FROM_HERE, base::Milliseconds(150),
      base::BindOnce(&AssSessionSnapshotTracker::CaptureAndFlush,
                     base::Unretained(this), false, false));
}

void AssSessionSnapshotTracker::OnPrefChanged() {
  if (shut_down_ || restoring_ || pending_prompt_.has_value()) {
    return;
  }
  CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
}

std::optional<base::DictValue>
AssSessionSnapshotTracker::BuildSnapshotDictFromLiveState(
    bool include_closing_browsers) const {
  PrefService* prefs = profile_->GetPrefs();
  const base::ListValue spaces = LoadSpacesList(prefs);
  std::string active_space = "personal";
  if (prefs && prefs->FindPreference(kPrefActiveSpace)) {
    active_space = ValidateSpaceId(spaces, prefs->GetString(kPrefActiveSpace));
  }

  auto* collection = ProfileBrowserCollection::GetForProfile(profile_);
  if (!collection) {
    return std::nullopt;
  }

  BrowserWindowInterface* primary_browser =
      collection->FindTabbedBrowser(/*match_original_profiles=*/false);
  base::ListValue tabs_list;
  int active_tab_index = -1;
  int fallback_space_tab_index = -1;

  auto collect_browser = [&](BrowserWindowInterface* b) {
    if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
        !b->GetTabStripModel()) {
      return;
    }
    if (!include_closing_browsers && closing_browsers_.contains(b)) {
      return;
    }
    TabStripModel* model = b->GetTabStripModel();
    const bool is_primary = (primary_browser == nullptr || b == primary_browser);
    if (!primary_browser) {
      primary_browser = b;
    }
    const int model_active_idx = model->active_index();
    for (int i = 0; i < model->count(); ++i) {
      if (tabs_list.size() >= kMaxSavedTabs) {
        break;
      }
      content::WebContents* wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      GURL url = CanonicalizeUrlForStorage(wc->GetVisibleURL(), profile_);
      if (!url.is_valid()) {
        url = CanonicalizeUrlForStorage(wc->GetLastCommittedURL(), profile_);
      }
      if (!url.is_valid()) {
        continue;
      }
      std::string space_id = GetOrAssignTabSpace(wc, active_space);
      space_id = ValidateSpaceId(spaces, space_id);

      const int out_idx = static_cast<int>(tabs_list.size());
      if (is_primary && i == model_active_idx) {
        active_tab_index = out_idx;
      }
      if (fallback_space_tab_index < 0 && space_id == active_space) {
        fallback_space_tab_index = out_idx;
      }

      base::DictValue entry;
      entry.Set("url", url.spec());
      entry.Set("title",
                SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 200));
      entry.Set("space_id", space_id);
      entry.Set("pinned", model->IsTabPinned(i));
      std::string split_group;
      if (std::optional<split_tabs::SplitTabId> sid = model->GetSplitForTab(i)) {
        split_group = sid->ToString();
      }
      entry.Set("split_group", split_group);
      const base::Time last_active = GetTabLastActiveTime(wc);
      if (!last_active.is_null()) {
        entry.Set("last_active_ms", last_active.InMillisecondsFSinceUnixEpoch());
      }
      tabs_list.Append(std::move(entry));
    }
  };

  if (primary_browser) {
    collect_browser(primary_browser);
  }
  collection->ForEach([&](BrowserWindowInterface* b) {
    if (b != primary_browser) {
      collect_browser(b);
    }
    return true;
  });

  if (tabs_list.empty()) {
    return std::nullopt;
  }

  if (active_tab_index < 0) {
    active_tab_index =
        fallback_space_tab_index >= 0 ? fallback_space_tab_index : 0;
  }

  base::DictValue snapshot;
  snapshot.Set("version", kSnapshotVersion);
  snapshot.Set("updated_at",
               base::Time::Now().InSecondsFSinceUnixEpoch());
  snapshot.Set("active_space_id", active_space);
  snapshot.Set("active_tab_index", active_tab_index);
  snapshot.Set("tabs", std::move(tabs_list));
  return snapshot;
}

bool AssSessionSnapshotTracker::WriteSnapshotDict(const base::DictValue& dict,
                                                  bool sync_disk,
                                                  bool commit_prefs) {
  if (PrefService* prefs = profile_->GetPrefs();
      prefs && prefs->FindPreference(kPrefSessionSnapshot)) {
    prefs->SetDict(kPrefSessionSnapshot, dict.Clone());
    if (commit_prefs) {
      prefs->CommitPendingWrite();
    }
  }
  return WriteJsonAtomicallyInProfileDir(
      profile_->GetPath(), kSnapshotFilename, kSnapshotTempPrefix,
      base::Value(dict.Clone()), sync_disk);
}

base::DictValue AssSessionSnapshotTracker::LoadBestSnapshotDict() const {
  PrefService* prefs = profile_->GetPrefs();
  const base::ListValue spaces = LoadSpacesList(prefs);

  std::optional<base::DictValue> disk_dict =
      ReadDictAtomicallyFromProfileDir(profile_->GetPath(), kSnapshotFilename);
  const base::DictValue* pref_dict =
      (prefs && prefs->FindPreference(kPrefSessionSnapshot))
          ? &prefs->GetDict(kPrefSessionSnapshot)
          : nullptr;

  bool disk_valid = false;
  double disk_ts = -1.0;
  if (disk_dict) {
    ParsedSnapshot p = ParseSnapshotDict(*disk_dict, profile_, spaces);
    if (!p.tabs.empty()) {
      disk_valid = true;
      disk_ts = p.updated_at;
    }
  }

  bool pref_valid = false;
  double pref_ts = -1.0;
  if (pref_dict && !pref_dict->empty()) {
    ParsedSnapshot p = ParseSnapshotDict(*pref_dict, profile_, spaces);
    if (!p.tabs.empty()) {
      pref_valid = true;
      pref_ts = p.updated_at;
    }
  }

  if (disk_valid && (!pref_valid || disk_ts >= pref_ts)) {
    return std::move(*disk_dict);
  }
  if (pref_valid && pref_dict) {
    return pref_dict->Clone();
  }
  return base::DictValue();
}

bool AssSessionSnapshotTracker::HasNonEmptySavedSnapshot() const {
  return !LoadBestSnapshotDict().empty();
}

void AssSessionSnapshotTracker::CaptureAndFlush(bool sync_disk,
                                                bool commit_prefs) {
  if (shut_down_ || !profile_ || restoring_ || capturing_ ||
      pending_prompt_.has_value()) {
    return;
  }
  base::AutoReset<bool> capturing_guard(&capturing_, true);
  title_debounce_timer_.Stop();
  std::optional<base::DictValue> live =
      BuildSnapshotDictFromLiveState(/*include_closing_browsers=*/false);
  if (!live) {
    // Preserve last non-empty snapshot when macOS Red-X / Cmd+W leaves zero
    // live non-blank tabs right before Cmd+Q.
    if (sync_disk || commit_prefs) {
      base::DictValue existing = LoadBestSnapshotDict();
      if (!existing.empty()) {
        WriteSnapshotDict(existing, sync_disk, commit_prefs);
      }
    }
    return;
  }
  WriteSnapshotDict(*live, sync_disk, commit_prefs);
}

void AssSessionSnapshotTracker::NotifyBrowserClosing(
    BrowserWindowInterface* browser,
    bool is_quitting) {
  if (shut_down_ || !profile_ || !browser ||
      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL) {
    return;
  }
  title_debounce_timer_.Stop();

  if (!pending_prompt_.has_value() && !capturing_) {
    base::AutoReset<bool> capturing_guard(&capturing_, true);
    // Capture synchronously BEFORE CloseAllTabs() empties |browser|'s tabs!
    // During app-wide Quit (is_quitting == true), include other closing
    // normal browsers too so multi-window Cmd+Q doesn't shrink the snapshot.
    std::optional<base::DictValue> live =
        BuildSnapshotDictFromLiveState(/*include_closing_browsers=*/is_quitting);
    if (live) {
      WriteSnapshotDict(*live, /*sync_disk=*/true, /*commit_prefs=*/true);
    } else if (HasNonEmptySavedSnapshot()) {
      base::DictValue existing = LoadBestSnapshotDict();
      WriteSnapshotDict(existing, /*sync_disk=*/true, /*commit_prefs=*/true);
    }
  } else if (PrefService* prefs = profile_->GetPrefs()) {
    prefs->CommitPendingWrite();
  }

  closing_browsers_.insert(browser);
  if (!is_quitting) {
    ClearCrashGuardIfHealthy();
  }
}

void AssSessionSnapshotTracker::FlushOnTerminate() {
  if (shut_down_ || !profile_) {
    return;
  }
  title_debounce_timer_.Stop();
  if (!pending_prompt_.has_value() && !capturing_) {
    base::AutoReset<bool> capturing_guard(&capturing_, true);
    std::optional<base::DictValue> live =
        BuildSnapshotDictFromLiveState(/*include_closing_browsers=*/true);
    if (live) {
      WriteSnapshotDict(*live, /*sync_disk=*/true, /*commit_prefs=*/true);
    } else {
      base::DictValue existing = LoadBestSnapshotDict();
      if (!existing.empty()) {
        WriteSnapshotDict(existing, /*sync_disk=*/true, /*commit_prefs=*/true);
      }
    }
  } else if (PrefService* prefs = profile_->GetPrefs()) {
    prefs->CommitPendingWrite();
  }
  ClearCrashGuardIfHealthy();
}

void AssSessionSnapshotTracker::NotifyTabSpaceChanged(content::WebContents* wc) {
  if (shut_down_ || !profile_ || !wc || restoring_ ||
      pending_prompt_.has_value()) {
    return;
  }
  CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
}

std::vector<double> AssSessionSnapshotTracker::LoadCrashTimestamps() const {
  const double now = base::Time::Now().InSecondsFSinceUnixEpoch();
  std::vector<double> result;

  auto extract = [&](const base::ListValue& list) {
    for (const base::Value& v : list) {
      std::optional<double> ts = v.GetIfDouble();
      if (!ts || !std::isfinite(*ts)) {
        continue;
      }
      const double age = now - *ts;
      if (age >= -5.0 && age <= kCrashLoopWindowSeconds) {
        result.push_back(*ts);
      }
    }
  };

  if (std::optional<base::DictValue> disk = ReadDictAtomicallyFromProfileDir(
          profile_->GetPath(), kCrashGuardFilename)) {
    if (const base::ListValue* list = disk->FindList("timestamps")) {
      extract(*list);
      return result;
    }
  }

  if (PrefService* prefs = profile_->GetPrefs();
      prefs && prefs->FindPreference(kPrefSessionCrashTimestamps)) {
    extract(prefs->GetList(kPrefSessionCrashTimestamps));
  }
  return result;
}

void AssSessionSnapshotTracker::SaveCrashTimestamps(
    const std::vector<double>& timestamps,
    bool sync_disk) {
  base::ListValue list;
  for (double ts : timestamps) {
    list.Append(ts);
  }
  if (PrefService* prefs = profile_->GetPrefs();
      prefs && prefs->FindPreference(kPrefSessionCrashTimestamps)) {
    prefs->SetList(kPrefSessionCrashTimestamps, list.Clone());
    if (sync_disk) {
      prefs->CommitPendingWrite();
    }
  }
  base::DictValue guard;
  guard.Set("timestamps", std::move(list));
  WriteJsonAtomicallyInProfileDir(profile_->GetPath(), kCrashGuardFilename,
                                  kCrashGuardTempPrefix,
                                  base::Value(std::move(guard)), sync_disk);
}

void AssSessionSnapshotTracker::ClearCrashGuardIfHealthy() {
  if (!pending_prompt_.has_value()) {
    SaveCrashTimestamps({}, /*sync_disk=*/true);
  }
}

bool AssSessionSnapshotTracker::RestoreSnapshotIntoBrowser(
    BrowserWindowInterface* browser,
    const ParsedSnapshot& snap,
    const base::ListValue& spaces) {
  if (!browser || !browser->GetTabStripModel() || snap.tabs.empty() ||
      !g_add_restored_tab_fn) {
    return false;
  }

  base::AutoReset<bool> restoring_guard(&restoring_, true);
  TabStripModel* model = browser->GetTabStripModel();

  std::vector<content::WebContents*> placeholders;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && IsAssBlankStartUrl(wc->GetVisibleURL())) {
      placeholders.push_back(wc);
    }
  }

  std::vector<content::WebContents*> restored_wcs(snap.tabs.size(), nullptr);
  // Insert pinned tabs first, then unpinned tabs, preserving relative order
  // and TabStripModel's pinned-before-unpinned invariant.
  for (int pass = 0; pass < 2; ++pass) {
    const bool want_pinned = (pass == 0);
    for (size_t i = 0; i < snap.tabs.size(); ++i) {
      if (snap.tabs[i].pinned != want_pinned) {
        continue;
      }
      const std::string space_id = ValidateSpaceId(spaces, snap.tabs[i].space_id);
      content::WebContents* wc = g_add_restored_tab_fn(
          browser, snap.tabs[i].url, snap.tabs[i].title, space_id,
          snap.tabs[i].pinned, /*select=*/false);
      if (wc) {
        SetTabSpace(wc, space_id);
        if (snap.tabs[i].last_active_ms > 0.0) {
          SetTabLastActiveTime(
              wc, base::Time::FromMillisecondsSinceUnixEpoch(
                      snap.tabs[i].last_active_ms));
        }
        EnsureTabObserver(wc);
        restored_wcs[i] = wc;
      }
    }
  }

  for (content::WebContents* ph : placeholders) {
    if (model->count() <= 1) {
      break;
    }
    const int idx = model->GetIndexOfWebContents(ph);
    if (idx != TabStripModel::kNoTab) {
      RemoveTabObserver(ph);
      model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_NONE);
    }
  }

  ApplySplitGroups(model, snap.tabs, restored_wcs);

  const std::string target_space =
      ValidateSpaceId(spaces, snap.active_space_id);
  content::WebContents* preferred_active = nullptr;
  if (snap.active_tab_index >= 0 &&
      snap.active_tab_index < static_cast<int>(restored_wcs.size())) {
    content::WebContents* candidate = restored_wcs[snap.active_tab_index];
    if (candidate) {
      const int idx = model->GetIndexOfWebContents(candidate);
      if (idx != TabStripModel::kNoTab &&
          (model->IsTabPinned(idx) ||
           ValidateSpaceId(spaces, snap.tabs[snap.active_tab_index].space_id) ==
               target_space)) {
        preferred_active = candidate;
      }
    }
  }
  if (!preferred_active) {
    for (size_t i = 0; i < snap.tabs.size(); ++i) {
      if (restored_wcs[i] &&
          ValidateSpaceId(spaces, snap.tabs[i].space_id) == target_space) {
        preferred_active = restored_wcs[i];
        break;
      }
    }
  }

  SwitchBrowserToSpace(browser, target_space, preferred_active);
  return true;
}

void AssSessionSnapshotTracker::ReconcileStartup(BrowserWindowInterface* browser,
                                                 bool is_process_startup,
                                                 bool is_post_crash_launch) {
  if (!is_process_startup || startup_reconciled_) {
    return;
  }
  startup_reconciled_ = true;

  PrefService* prefs = profile_->GetPrefs();
  if (!prefs) {
    return;
  }
  const std::string startup_mode =
      prefs->FindPreference(kPrefGeneralStartup)
          ? prefs->GetString(kPrefGeneralStartup)
          : std::string("restore");
  if (startup_mode != "restore") {
    if (is_post_crash_launch && g_ack_crash_fn) {
      g_ack_crash_fn(profile_);
    }
    ClearCrashGuardIfHealthy();
    return;
  }

  if (is_post_crash_launch) {
    std::vector<double> crashes = LoadCrashTimestamps();
    crashes.push_back(base::Time::Now().InSecondsFSinceUnixEpoch());
    SaveCrashTimestamps(crashes, /*sync_disk=*/true);

    if (crashes.size() >= kCrashLoopThreshold) {
      const base::DictValue snap_dict = LoadBestSnapshotDict();
      const base::ListValue spaces = LoadSpacesList(prefs);
      ParsedSnapshot snap = ParseSnapshotDict(snap_dict, profile_, spaces);
      if (!snap.tabs.empty()) {
        StartupRestorePrompt prompt;
        prompt.tab_count = static_cast<int>(snap.tabs.size());
        prompt.space_count = std::max(1, CountDistinctSpaces(snap));
        pending_prompt_ = prompt;
      }
      if (g_ack_crash_fn) {
        g_ack_crash_fn(profile_);
      }
      return;
    }
  } else {
    SaveCrashTimestamps({}, /*sync_disk=*/false);
  }

  const base::DictValue snap_dict = LoadBestSnapshotDict();
  if (snap_dict.empty()) {
    if (is_post_crash_launch && g_ack_crash_fn) {
      g_ack_crash_fn(profile_);
    }
    return;
  }

  const base::ListValue spaces = LoadSpacesList(prefs);
  ParsedSnapshot snap = ParseSnapshotDict(snap_dict, profile_, spaces);
  if (snap.tabs.empty()) {
    if (is_post_crash_launch && g_ack_crash_fn) {
      g_ack_crash_fn(profile_);
    }
    return;
  }

  if (!browser) {
    if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
      browser = collection->FindTabbedBrowser(/*match_original_profiles=*/false);
    }
  }
  if (!browser || !browser->GetTabStripModel()) {
    return;
  }
  ObserveBrowser(browser);
  TabStripModel* model = browser->GetTabStripModel();

  int live_non_blank_count = 0;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && CanonicalizeUrlForStorage(wc->GetVisibleURL(), profile_).is_valid()) {
      ++live_non_blank_count;
    }
  }

  if (live_non_blank_count == 0) {
    // Chromium skipped SYNCHRONOUS_RESTORE (post-crash launch, or empty
    // session after macOS Red-X / Cmd+W before Quit).
    RestoreSnapshotIntoBrowser(browser, snap, spaces);
    if (is_post_crash_launch && g_ack_crash_fn) {
      g_ack_crash_fn(profile_);
    }
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/true);
    return;
  }

  // Chromium ran SYNCHRONOUS_RESTORE, so reconcile any dropped tabs (<2.5s
  // CommandStorageManager lag), missing Space assignments, split groups, and
  // active Space/tab.
  {
    base::AutoReset<bool> restoring_guard(&restoring_, true);
    std::vector<content::WebContents*> matched_wcs(snap.tabs.size(), nullptr);
    std::vector<bool> open_used(static_cast<size_t>(model->count()), false);

    for (size_t s = 0; s < snap.tabs.size(); ++s) {
      const std::string want_url = NormalizeUrlForMatch(snap.tabs[s].url);
      for (int i = 0; i < model->count(); ++i) {
        if (open_used[i]) {
          continue;
        }
        content::WebContents* wc = model->GetWebContentsAt(i);
        if (!wc) {
          continue;
        }
        GURL live_url = wc->GetVisibleURL();
        AssWebUIController::HandleAssURLRewrite(&live_url, profile_);
        if (NormalizeUrlForMatch(live_url) == want_url) {
          open_used[i] = true;
          matched_wcs[s] = wc;
          const std::string valid_sp = ValidateSpaceId(spaces, snap.tabs[s].space_id);
          SetTabSpace(wc, valid_sp);
          EnsureTabObserver(wc);
          if (model->IsTabPinned(i) != snap.tabs[s].pinned) {
            model->SetTabPinned(i, snap.tabs[s].pinned);
          }
          break;
        }
      }
    }

    if (g_add_restored_tab_fn) {
      for (int pass = 0; pass < 2; ++pass) {
        const bool want_pinned = (pass == 0);
        for (size_t s = 0; s < snap.tabs.size(); ++s) {
          if (matched_wcs[s] || snap.tabs[s].pinned != want_pinned) {
            continue;
          }
          const std::string valid_sp =
              ValidateSpaceId(spaces, snap.tabs[s].space_id);
          content::WebContents* wc = g_add_restored_tab_fn(
              browser, snap.tabs[s].url, snap.tabs[s].title, valid_sp,
              snap.tabs[s].pinned, /*select=*/false);
          if (wc) {
            SetTabSpace(wc, valid_sp);
            EnsureTabObserver(wc);
            matched_wcs[s] = wc;
          }
        }
      }
    }

    int target_pinned_pos = 0;
    int target_unpinned_pos = model->IndexOfFirstNonPinnedTab();
    for (size_t s = 0; s < matched_wcs.size(); ++s) {
      if (!matched_wcs[s]) {
        continue;
      }
      const int cur_idx = model->GetIndexOfWebContents(matched_wcs[s]);
      if (cur_idx == TabStripModel::kNoTab) {
        continue;
      }
      if (model->IsTabPinned(cur_idx)) {
        if (cur_idx != target_pinned_pos &&
            target_pinned_pos < model->IndexOfFirstNonPinnedTab()) {
          model->MoveWebContentsAt(cur_idx, target_pinned_pos,
                                   /*select_after_move=*/false);
        }
        ++target_pinned_pos;
      } else {
        target_unpinned_pos =
            std::max(target_unpinned_pos, model->IndexOfFirstNonPinnedTab());
        if (cur_idx != target_unpinned_pos &&
            target_unpinned_pos < model->count()) {
          model->MoveWebContentsAt(cur_idx, target_unpinned_pos,
                                   /*select_after_move=*/false);
        }
        ++target_unpinned_pos;
      }
    }

    ApplySplitGroups(model, snap.tabs, matched_wcs);

    const std::string target_space =
        ValidateSpaceId(spaces, snap.active_space_id);
    content::WebContents* preferred_active = nullptr;
    if (snap.active_tab_index >= 0 &&
        snap.active_tab_index < static_cast<int>(matched_wcs.size())) {
      content::WebContents* candidate = matched_wcs[snap.active_tab_index];
      if (candidate) {
        const int idx = model->GetIndexOfWebContents(candidate);
        if (idx != TabStripModel::kNoTab &&
            (model->IsTabPinned(idx) ||
             ValidateSpaceId(spaces, snap.tabs[snap.active_tab_index].space_id) ==
                 target_space)) {
          preferred_active = candidate;
        }
      }
    }
    SwitchBrowserToSpace(browser, target_space, preferred_active);
  }

  if (is_post_crash_launch && g_ack_crash_fn) {
    g_ack_crash_fn(profile_);
  }
  CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/true);
}

void AssSessionSnapshotTracker::ReconcileOnReopen(
    BrowserWindowInterface* browser) {
  if (shut_down_ || !profile_ || restoring_ || pending_prompt_.has_value() ||
      !browser ||
      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
      !browser->GetTabStripModel()) {
    return;
  }

  PrefService* prefs = profile_->GetPrefs();
  if (!prefs) {
    return;
  }
  const std::string startup_mode =
      prefs->FindPreference(kPrefGeneralStartup)
          ? prefs->GetString(kPrefGeneralStartup)
          : std::string("restore");
  if (startup_mode != "restore") {
    return;
  }

  // Only auto-restore when |browser| is the sole normal window for this
  // profile (e.g. reopened via macOS Dock click or Cmd+N after Red-X closed
  // the last window while the app remained running).
  int other_normal_windows = 0;
  if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
    collection->ForEach([&](BrowserWindowInterface* b) {
      if (b && b != browser &&
          b->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
          !closing_browsers_.contains(b)) {
        ++other_normal_windows;
      }
      return true;
    });
  }
  if (other_normal_windows > 0) {
    return;
  }

  ObserveBrowser(browser);
  TabStripModel* model = browser->GetTabStripModel();
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc &&
        CanonicalizeUrlForStorage(wc->GetVisibleURL(), profile_).is_valid()) {
      return;
    }
  }

  const base::DictValue snap_dict = LoadBestSnapshotDict();
  if (snap_dict.empty()) {
    return;
  }
  const base::ListValue spaces = LoadSpacesList(prefs);
  ParsedSnapshot snap = ParseSnapshotDict(snap_dict, profile_, spaces);
  if (snap.tabs.empty()) {
    return;
  }

  if (RestoreSnapshotIntoBrowser(browser, snap, spaces)) {
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/true);
  }
}

std::optional<StartupRestorePrompt>
AssSessionSnapshotTracker::GetPendingPrompt() const {
  return pending_prompt_;
}

bool AssSessionSnapshotTracker::RestorePreviousForBrowser(
    BrowserWindowInterface* browser) {
  if (!browser) {
    if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
      browser = collection->FindTabbedBrowser(/*match_original_profiles=*/false);
    }
  }
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  PrefService* prefs = profile_->GetPrefs();
  const base::ListValue spaces = LoadSpacesList(prefs);
  const base::DictValue snap_dict = LoadBestSnapshotDict();
  ParsedSnapshot snap = ParseSnapshotDict(snap_dict, profile_, spaces);

  pending_prompt_.reset();
  SaveCrashTimestamps({}, /*sync_disk=*/true);

  if (snap.tabs.empty()) {
    return false;
  }
  ObserveBrowser(browser);
  const bool ok = RestoreSnapshotIntoBrowser(browser, snap, spaces);
  if (ok) {
    CaptureAndFlush(/*sync_disk=*/true, /*commit_prefs=*/true);
  }
  return ok;
}

void AssSessionSnapshotTracker::DismissPrompt() {
  pending_prompt_.reset();
  SaveCrashTimestamps({}, /*sync_disk=*/true);
}

void AssSessionSnapshotTracker::OnBrowserCreated(
    BrowserWindowInterface* browser) {
  ObserveBrowser(browser);
}

void AssSessionSnapshotTracker::OnBrowserClosed(
    BrowserWindowInterface* browser) {
  UnobserveBrowser(browser);
}

void AssSessionSnapshotTracker::OnBrowserActivated(
    BrowserWindowInterface* /*browser*/) {
  if (!restoring_ && !pending_prompt_.has_value()) {
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
  }
}

void AssSessionSnapshotTracker::OnTabStripModelChanged(
    TabStripModel* tab_strip_model,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  switch (change.type()) {
    case TabStripModelChange::kInserted:
      if (const auto* ins = change.GetInsert()) {
        for (const auto& c : ins->contents) {
          EnsureTabObserver(c.contents);
        }
      }
      break;
    case TabStripModelChange::kRemoved:
      if (const auto* rem = change.GetRemove()) {
        for (const auto& c : rem->contents) {
          RemoveTabObserver(c.contents);
        }
      }
      break;
    case TabStripModelChange::kReplaced:
      if (const auto* rep = change.GetReplace()) {
        TransferAssTabMetadata(rep->old_contents, rep->new_contents);
        RemoveTabObserver(rep->old_contents);
        EnsureTabObserver(rep->new_contents);
      }
      break;
    case TabStripModelChange::kMoved:
    case TabStripModelChange::kSelectionOnly:
      break;
  }

  if (!restoring_ && !IsSpaceSwitchBatchActive() &&
      (change.type() == TabStripModelChange::kInserted ||
       selection.active_tab_changed())) {
    ScheduleBackgroundSleepSweep(profile_);
  }

  if (restoring_ || pending_prompt_.has_value() ||
      close_all_models_.contains(tab_strip_model)) {
    return;
  }

  const bool structural =
      change.type() != TabStripModelChange::kSelectionOnly ||
      selection.active_tab_changed();
  if (structural) {
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
  }
}

void AssSessionSnapshotTracker::OnTabPinnedStateChanged(
    tabs::TabInterface* /*tab*/,
    int /*index*/) {
  if (!restoring_ && !pending_prompt_.has_value()) {
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
  }
}

void AssSessionSnapshotTracker::OnSplitTabChanged(
    const SplitTabChange& /*change*/) {
  if (!restoring_ && !pending_prompt_.has_value()) {
    CaptureAndFlush(/*sync_disk=*/false, /*commit_prefs=*/false);
  }
}

void AssSessionSnapshotTracker::WillCloseAllTabs(
    TabStripModel* tab_strip_model) {
  close_all_models_.insert(tab_strip_model);
}

void AssSessionSnapshotTracker::CloseAllTabsStopped(
    TabStripModel* tab_strip_model,
    CloseAllStoppedReason reason) {
  close_all_models_.erase(tab_strip_model);
  if (reason == kCloseAllCanceled) {
    for (BrowserWindowInterface* b : closing_browsers_) {
      if (b && b->GetTabStripModel() == tab_strip_model) {
        closing_browsers_.erase(b);
        break;
      }
    }
  }
}

void AssSessionSnapshotTracker::OnTabStripModelDestroyed(
    TabStripModel* tab_strip_model) {
  if (tab_strip_model) {
    if (observed_models_.contains(tab_strip_model)) {
      tab_strip_model->RemoveObserver(this);
      observed_models_.erase(tab_strip_model);
    }
  }
  close_all_models_.erase(tab_strip_model);
}

AssSessionSnapshotTracker* GetOrCreateTracker(Profile* profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->IsRegularProfile()) {
    return nullptr;
  }
  if (auto* existing = static_cast<AssSessionSnapshotTracker*>(
          profile->GetUserData(kSessionSnapshotTrackerKey))) {
    return existing->is_shut_down() ? nullptr : existing;
  }
  auto tracker = std::make_unique<AssSessionSnapshotTracker>(profile);
  AssSessionSnapshotTracker* raw = tracker.get();
  profile->SetUserData(kSessionSnapshotTrackerKey, std::move(tracker));
  return raw;
}

AssSessionSnapshotTracker* GetTrackerIfExists(Profile* profile) {
  if (!profile || profile->IsOffTheRecord()) {
    return nullptr;
  }
  auto* existing = static_cast<AssSessionSnapshotTracker*>(
      profile->GetUserData(kSessionSnapshotTrackerKey));
  return (existing && !existing->is_shut_down()) ? existing : nullptr;
}

}  // namespace

void SetSessionSnapshotHooks(AddRestoredTabFn add_restored_tab_fn,
                             AckCrashFn ack_crash_fn) {
  g_add_restored_tab_fn = add_restored_tab_fn;
  g_ack_crash_fn = ack_crash_fn;
}

void EnsureSessionSnapshotTracker(Profile* profile) {
  GetOrCreateTracker(profile);
}

void NotifyBrowserClosingForSnapshot(BrowserWindowInterface* browser,
                                     bool is_quitting) {
  if (!browser) {
    return;
  }
  if (auto* tracker = GetOrCreateTracker(browser->GetProfile())) {
    tracker->NotifyBrowserClosing(browser, is_quitting);
  }
}

void FlushAllSessionSnapshotsOnTerminate() {
  std::vector<AssSessionSnapshotTracker*> snapshot_ptrs = LiveTrackers();
  for (AssSessionSnapshotTracker* tracker : snapshot_ptrs) {
    if (tracker) {
      tracker->FlushOnTerminate();
    }
  }
}

void NotifyTabSpaceChangedForSnapshot(content::WebContents* wc) {
  if (!wc) {
    return;
  }
  Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
  if (auto* tracker = GetTrackerIfExists(profile)) {
    tracker->NotifyTabSpaceChanged(wc);
  }
}

void ReconcileStartupSession(Profile* profile,
                             BrowserWindowInterface* browser,
                             bool is_process_startup,
                             bool is_post_crash_launch) {
  if (auto* tracker = GetOrCreateTracker(profile)) {
    tracker->ReconcileStartup(browser, is_process_startup, is_post_crash_launch);
  }
}

void ReconcileSessionOnReopen(Profile* profile,
                              BrowserWindowInterface* browser) {
  if (auto* tracker = GetOrCreateTracker(profile)) {
    tracker->ReconcileOnReopen(browser);
  }
}

std::optional<StartupRestorePrompt> GetPendingRestorePrompt(Profile* profile) {
  if (auto* tracker = GetTrackerIfExists(profile)) {
    return tracker->GetPendingPrompt();
  }
  return std::nullopt;
}

bool RestorePreviousSessionForBrowser(BrowserWindowInterface* browser) {
  if (!browser) {
    return false;
  }
  if (auto* tracker = GetOrCreateTracker(browser->GetProfile())) {
    return tracker->RestorePreviousForBrowser(browser);
  }
  return false;
}

void DismissRestorePrompt(Profile* profile) {
  if (auto* tracker = GetTrackerIfExists(profile)) {
    tracker->DismissPrompt();
  }
}

base::DictValue LoadSessionSnapshotDict(Profile* profile) {
  if (auto* tracker = GetOrCreateTracker(profile)) {
    return tracker->LoadBestSnapshotDict();
  }
  return base::DictValue();
}

}  // namespace ass_webui
