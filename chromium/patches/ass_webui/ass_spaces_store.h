// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_STORE_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_STORE_H_

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/time/time.h"
#include "base/values.h"

class BrowserWindowInterface;
class GURL;
class PrefService;
class Profile;
class TabStripModel;

namespace bookmarks {
class BookmarkModel;
class BookmarkNode;
}  // namespace bookmarks

namespace content {
class StoragePartitionConfig;
class WebContents;
}  // namespace content

namespace ass_webui {

std::string NormalizeSpaceId(std::string_view id);
std::string NormalizeProfileId(std::string_view label);

base::ListValue DefaultSpacesList();
inline constexpr char kDraftSpaceId[] = "__draft__";
inline constexpr char kAgentSpaceId[] = "agent";

base::ListValue LoadSpacesList(const PrefService* prefs);
base::ListValue LoadSpacesListWithDraft(const PrefService* prefs);
void SaveSpacesList(PrefService* prefs, const base::ListValue& spaces);
bool ReorderSpaces(PrefService* prefs,
                   const std::vector<std::string>& ordered_ids);
std::optional<base::DictValue> GetDraftSpace(const PrefService* prefs);
bool HasDraftSpace(const PrefService* prefs);
bool BeginDraftSpace(BrowserWindowInterface* browser);
bool UpdateDraftSpace(Profile* profile, const base::DictValue& patch);
bool UpdateDraftSpaceThemeColors(PrefService* prefs,
                                 const base::DictValue& patch);
bool UpdateDraftSpaceStartArt(PrefService* prefs,
                              const base::DictValue& start_art);
bool CommitDraftSpace(BrowserWindowInterface* browser,
                      const base::DictValue& final_patch,
                      std::string* created_id_out = nullptr);
bool CancelDraftSpace(BrowserWindowInterface* browser);

bool HasSpaceId(const base::ListValue& spaces, std::string_view id);
void UpdateActiveSpaceThemeColors(
    PrefService* prefs,
    const std::optional<std::string>& ink_hex,
    const std::optional<std::string>& ground_hex,
    const std::optional<std::string>& art_ink_hex = std::nullopt,
    const std::optional<std::string>& button_hex = std::nullopt);

// Per-Ass-Profile extension ownership, pin order, and enable/disable sync.
std::string ResolveActiveSpaceProfileId(const PrefService* prefs);
std::string ResolveActiveSpaceProfileLabel(const PrefService* prefs);

// Per-Ass-Profile History, Bookmark, and Password scoping.
inline constexpr char kBookmarkProfileMetaKey[] = "ass_profile";

class ProfileHistoryFilter {
 public:
  ProfileHistoryFilter();
  ProfileHistoryFilter(ProfileHistoryFilter&&);
  ProfileHistoryFilter& operator=(ProfileHistoryFilter&&);
  ~ProfileHistoryFilter();

  static ProfileHistoryFilter Build(const PrefService* prefs,
                                    std::string_view profile_id);
  bool Allows(const GURL& url) const;

 private:
  std::string profile_id_;
  std::set<std::string> own_urls_;
  std::set<std::string> other_urls_;
};

void RecordProfileHistoryVisit(PrefService* prefs,
                               std::string_view profile_id,
                               const GURL& url);
void RecordProfileHistoryVisitsBatch(
    PrefService* prefs,
    std::string_view profile_id,
    const std::vector<GURL>& urls_oldest_to_newest);
void RemoveHistoryUrlFromProfile(PrefService* prefs,
                                 std::string_view profile_id,
                                 const GURL& url,
                                 bool* owned_elsewhere_out = nullptr);
std::vector<GURL> ClearProfileHistoryIndex(PrefService* prefs,
                                           std::string_view profile_id);

std::string GetBookmarkNodeProfileId(const bookmarks::BookmarkNode* node);
bool IsBookmarkVisibleInProfile(const bookmarks::BookmarkNode* node,
                                std::string_view profile_id);
void SetBookmarkNodeProfileId(bookmarks::BookmarkModel* bm,
                              const bookmarks::BookmarkNode* node,
                              std::string_view profile_id);
const bookmarks::BookmarkNode* FindBookmarkNodeForUrlInProfile(
    bookmarks::BookmarkModel* bm,
    const GURL& url,
    std::string_view profile_id);

std::string GetPasswordProfileId(const PrefService* prefs,
                                 std::string_view signon_realm,
                                 std::string_view username);
void SetPasswordProfileId(PrefService* prefs,
                          std::string_view signon_realm,
                          std::string_view username,
                          std::string_view profile_id);
void RemovePasswordProfileId(PrefService* prefs,
                             std::string_view signon_realm,
                             std::string_view username);
void EnsureProfileExtensionsMigrated(Profile* profile);
std::set<std::string> GetProfileExtensionIds(Profile* profile,
                                             std::string_view profile_id);
std::set<std::string> GetProfileDisabledExtensionIds(
    Profile* profile,
    std::string_view profile_id);
std::vector<std::string> GetProfilePinnedExtensionIds(
    Profile* profile,
    std::string_view profile_id);
void BindExtensionToProfile(Profile* profile,
                            std::string_view profile_id,
                            std::string_view ext_id);
void SetProfileExtensionEnabled(Profile* profile,
                                std::string_view profile_id,
                                std::string_view ext_id,
                                bool enabled);
void SetProfileExtensionPinned(Profile* profile,
                               std::string_view profile_id,
                               std::string_view ext_id,
                               bool pinned);
void ReorderProfilePinnedExtensions(
    Profile* profile,
    std::string_view profile_id,
    const std::vector<std::string>& ordered_ids);
void RemoveExtensionFromProfile(Profile* profile,
                                std::string_view profile_id,
                                std::string_view ext_id,
                                bool* still_owned_elsewhere_out);
void PurgeUninstalledExtensionFromAllProfiles(Profile* profile,
                                              std::string_view ext_id);
void SyncExtensionsForActiveProfile(Profile* profile);
void ScheduleSyncExtensionsForActiveProfile(Profile* profile);
void FlushPendingExtensionSync(Profile* profile);
bool IsSpaceSwitchBatchActive();

base::ListValue LoadProfilesList(const PrefService* prefs);
void SaveProfilesList(PrefService* prefs, const base::ListValue& profiles);
std::string AddProfileLabel(PrefService* prefs, std::string_view raw_label);

std::string ResolveSpaceProfileLabel(const PrefService* prefs,
                                     std::string_view space_id);
std::optional<content::StoragePartitionConfig> PartitionConfigForProfileLabel(
    Profile* profile,
    std::string_view profile_label);
std::optional<content::StoragePartitionConfig> PartitionConfigForSpace(
    Profile* profile,
    std::string_view space_id);

int FindSharedStartTab(TabStripModel* model);
std::string GetOrAssignTabSpace(content::WebContents* wc,
                                std::string_view default_space);
void SetTabSpace(content::WebContents* wc, std::string_view space_id);
using TabSpaceSessionSyncFn = void (*)(content::WebContents*, std::string_view);
void SetTabSpaceSessionSyncFn(TabSpaceSessionSyncFn fn);
void TouchTabSpaceActivity(content::WebContents* wc);
void SetTabLastActiveTime(content::WebContents* wc, base::Time last_active);
base::Time GetTabLastActiveTime(content::WebContents* wc);
void SetTabAtcLastRoutedUrl(content::WebContents* wc, std::string_view url);
std::string GetTabAtcLastRoutedUrl(content::WebContents* wc);

// Dormant-capable hierarchical pinned folders & items (`ass.tabs.pinned`).
void SetTabPinId(content::WebContents* wc, std::string_view pin_id);
std::string GetTabPinId(content::WebContents* wc);
base::ListValue LoadPinnedTree(const PrefService* prefs);
void SavePinnedTree(PrefService* prefs, const base::ListValue& tree);
base::ListValue LoadPinnedItems(const PrefService* prefs);
void SavePinnedItems(PrefService* prefs, const base::ListValue& items);
std::string CreatePinnedFolder(PrefService* prefs,
                               std::string_view title,
                               std::string_view space_id,
                               std::string_view parent_id = "");
bool RenamePinnedFolder(PrefService* prefs,
                        std::string_view folder_id,
                        std::string_view title);
bool SetPinnedFolderExpanded(PrefService* prefs,
                             std::string_view folder_id,
                             bool expanded);
bool DeletePinnedFolder(PrefService* prefs,
                        std::string_view folder_id,
                        bool unpin_children = false,
                        std::vector<std::string>* removed_tab_ids = nullptr);
bool MovePinnedNode(PrefService* prefs,
                    std::string_view node_id,
                    std::string_view target_parent_id,
                    int to_index,
                    std::string_view space_id_hint = "");
std::string UpsertPinnedItemForWebContents(PrefService* prefs,
                                           content::WebContents* wc,
                                           std::string_view space_id,
                                           std::string_view favicon_data_url);
void SyncPinnedItemMetadata(PrefService* prefs,
                            content::WebContents* wc,
                            std::string_view space_id,
                            std::string_view favicon_data_url);
bool RemovePinnedItem(PrefService* prefs, std::string_view pin_id);
bool ReorderPinnedItem(PrefService* prefs,
                       std::string_view pin_id,
                       int to_index);
content::WebContents* FindWebContentsForPinId(TabStripModel* model,
                                              std::string_view pin_id);
content::WebContents* ActivateOrOpenPinnedItem(BrowserWindowInterface* browser,
                                               std::string_view pin_id);

// Auto-Archive Today tabs (`ass.tabs.auto_archive` / `ass.tabs.archived`).
base::ListValue LoadArchivedTabs(const PrefService* prefs);
int RunAutoArchiveSweep(Profile* profile,
                        std::optional<base::TimeDelta> override_age = std::nullopt);
bool ArchiveTabByIndex(BrowserWindowInterface* browser, int tab_index);
content::WebContents* RestoreArchivedTab(BrowserWindowInterface* browser,
                                         std::string_view archived_id);
int RestoreAllArchivedTabs(BrowserWindowInterface* browser,
                           std::string_view space_id_filter = "");
bool DismissArchivedTab(PrefService* prefs, std::string_view archived_id);
void ClearArchivedTabs(PrefService* prefs,
                       std::string_view space_id_filter = "");
void EnsureAutoArchiveScheduler(Profile* profile);

// Air Traffic Control (`ass.spaces.air_traffic_rules`) & Ctrl+Tab MRU list.
struct ExternalLinkRoute {
  enum class Kind { kLittleAss, kActiveSpace, kSpace };
  Kind kind = Kind::kLittleAss;
  std::string space_id;
};

base::ListValue LoadAirTrafficRules(const PrefService* prefs);
void SaveAirTrafficRules(PrefService* prefs, const base::ListValue& rules);
std::optional<std::string> ResolveAirTrafficSpace(Profile* profile,
                                                  const GURL& url);
ExternalLinkRoute ResolveExternalLinkRoute(Profile* profile, const GURL& url);
bool OpenExternalUrlInTargetSpace(Profile* profile,
                                  const GURL& url,
                                  std::string_view space_id);
void RouteNavigationForAirTrafficControl(BrowserWindowInterface* browser,
                                         content::WebContents** io_contents,
                                         const GURL& target_url);
base::ListValue BuildMruTabsForBrowser(BrowserWindowInterface* browser);

bool ActivateExistingSpaceTab(BrowserWindowInterface* b, const GURL& target);
void SwitchBrowserToSpace(
    BrowserWindowInterface* b,
    std::string_view space_id,
    content::WebContents* preferred_active = nullptr);

// Preserves Ass Space / Pin / Air Traffic metadata across tab discards
// (`TabStripModelChange::kReplaced`) and drives background freeze & sleep.
void TransferAssTabMetadata(content::WebContents* old_wc,
                            content::WebContents* new_wc);
void ScheduleBackgroundSleepSweep(Profile* profile, bool fast = false);
int RunBackgroundTabSleepSweep(Profile* profile, int pressure_override = -1);

// Dedicated isolated Agent Space and per-Space agent authorization.
std::string EnsureAgentSpace(Profile* profile);
bool IsSpaceAllowedForAgents(const PrefService* prefs,
                             std::string_view space_id);
content::WebContents* OpenBackgroundTabInSpace(
    BrowserWindowInterface* browser,
    const GURL& url,
    std::string_view space_id,
    base::OnceCallback<void(content::WebContents*)> before_load =
        base::NullCallback());
void RegisterAgentSpaceHooks();

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_STORE_H_
