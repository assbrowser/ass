// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_COMMON_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_COMMON_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/supports_user_data.h"
#include "base/values.h"
#include "third_party/skia/include/core/SkColor.h"

class BrowserWindowInterface;
class GURL;
class PrefService;
class Profile;

namespace content {
class WebContents;
}

namespace download {
class DownloadItem;
}

namespace history {
class QueryResults;
}

namespace extensions {
class Extension;
}

namespace ass_webui {

inline constexpr char kPrefSidebarCollapsed[] = "ass.sidebar.collapsed";
inline constexpr char kPrefThemeSpaceGlass[] = "ass.theme.space_glass";

extern const void *const kChromeBindingUserDataKey;

struct ChromeBindingUserData : public base::SupportsUserData::Data {
  explicit ChromeBindingUserData(BrowserWindowInterface *b);
  ~ChromeBindingUserData() override;

  raw_ptr<BrowserWindowInterface> browser = nullptr;
  base::RepeatingClosure push_state_cb;
  base::RepeatingClosure close_cmdk_cb;
  base::RepeatingClosure close_modal_cb;
  base::RepeatingClosure close_popover_cb;
  base::RepeatingCallback<void(int, int)> resize_popover_cb;
  base::RepeatingCallback<void(const std::string &, bool)> open_cmdk_cb;
  base::RepeatingCallback<void(const std::string &)> toast_cb;
  base::RepeatingCallback<void(std::optional<SkColor>)> chrome_blend_cb;
  base::RepeatingCallback<void(const std::string &, double, double)>
      library_swipe_cb;
  base::RepeatingCallback<void(const std::string &)> library_mode_cb;
  base::RepeatingCallback<void(const base::DictValue &)> wheel_phase_cb;
  base::RepeatingCallback<void(const std::string &)> library_show_cb;
  base::RepeatingCallback<void(int, int, double, double, int, int, double,
                               bool *)>
      test_wheel_cb;
  base::RepeatingCallback<void(bool)> mru_step_cb;
  base::RepeatingClosure mru_commit_cb;
  std::string chrome_mode_override;
};

using OpenModalCallback =
    base::RepeatingCallback<void(const std::string &, const std::string &)>;
using OpenPopoverCallback = base::RepeatingCallback<void(
    const std::string &, const std::string &, int, int)>;
using OpenPeekCallback = base::RepeatingCallback<void(const GURL &)>;
using OpenMruCallback = base::RepeatingCallback<void(bool)>;
using OpenExtensionCallback =
    base::RepeatingCallback<void(const std::string &, int, int)>;
using OpenExtensionMenuCallback =
    base::RepeatingCallback<void(const std::string &, int, int)>;
using CloseExtensionMenusCallback = base::RepeatingClosure;

std::unordered_map<BrowserWindowInterface *, OpenModalCallback> &
ModalCallbacks();
std::unordered_map<BrowserWindowInterface *, OpenPopoverCallback> &
PopoverCallbacks();
std::unordered_map<BrowserWindowInterface *, OpenPeekCallback> &PeekCallbacks();
std::unordered_map<BrowserWindowInterface *, OpenMruCallback> &MruCallbacks();
std::unordered_map<BrowserWindowInterface *, OpenExtensionCallback> &
OpenExtensionCallbacks();
std::unordered_map<BrowserWindowInterface *, OpenExtensionMenuCallback> &
OpenExtensionMenuCallbacks();
std::unordered_map<BrowserWindowInterface *, CloseExtensionMenusCallback> &
CloseExtensionMenusCallbacks();

// Picks an icon size actually declared in `ext`'s manifest (preferring the
// smallest size >= `target_size`, else the largest available) so
// `chrome://extension-icon/` never falls back to Chromium's blue puzzle piece.
std::string BestExtensionIconUrl(const extensions::Extension *ext,
                                 int target_size);

bool IsSupportedStartupBehavior(std::string_view s);
bool IsSupportedReaderFont(std::string_view f);
bool IsSupportedTabLayout(std::string_view l);
bool IsSupportedAutoArchive(std::string_view a);
bool IsSupportedShieldLevel(std::string_view s);
bool IsSupportedSecureDnsMode(std::string_view m);
bool IsSupportedSleepPolicy(std::string_view p);
bool IsSupportedAgentScope(std::string_view scope);
bool IsSupportedSearchEngine(std::string_view e);
bool IsSupportedImportSource(std::string_view s);
bool IsSupportedArtStyle(std::string_view s);
bool IsSupportedArtMotion(std::string_view s);
bool IsSupportedSidebarSide(std::string_view s);
bool IsSupportedPeekTrigger(std::string_view t);
bool IsSupportedHistoryMode(std::string_view m);
std::optional<int> PermissionContentSettingsTypeForKey(std::string_view key);
std::string PermissionSettingToString(int content_setting);
std::optional<int> StringToPermissionSetting(std::string_view s);
base::ListValue BuildDefaultCustomSearchEngines();
base::ListValue SanitizeCustomSearchEngines(const base::ListValue &raw);

bool ValidateSyncServerUrl(std::string_view raw, std::string *canonical_out);
std::string_view StripQueryAndFragment(std::string_view path);
std::string SanitizeChromeText(std::string_view raw, size_t max_chars);
std::string SanitizeSpaceLabel(std::string_view raw, size_t max_chars);
std::string FormatTimestampMsIso8601(double ts_ms);

bool IsAssBlankStartUrl(const GURL &url);
bool IsLockedAssUiUrl(const GURL &url);
GURL ResolveNavigationUrl(std::string_view raw, Profile *profile);
std::string CleanTrackingUrl(const GURL &url);

struct AssSearchCandidate {
  std::string id;
  std::string kind;
  std::string title;
  std::string url;
  std::string host;
  std::string space_id;
  int tab_index = -1;
  bool pinned = false;
  bool active = false;
  std::optional<uint64_t> age_secs;
  uint32_t visit_count = 0;
};

struct AssRankedSearchItem {
  AssSearchCandidate candidate;
  double score = 0.0;
  std::vector<std::pair<int, int>> match_ranges;
};

std::vector<AssRankedSearchItem>
RankSearchCandidatesWithRust(std::string_view query,
                             const std::vector<AssSearchCandidate> &candidates,
                             std::string_view active_space, size_t limit);
std::optional<std::string> ResolveBangWithRust(std::string_view query);

// Collects open tabs (optionally across all Spaces), dormant pins, Spaces, and
// BookmarkModel nodes (up to 2500) as Rust search candidates.
void GatherSearchCandidatesFromBrowser(
    BrowserWindowInterface *browser, Profile *profile, bool include_all_spaces,
    std::string_view active_space,
    std::vector<AssSearchCandidate> *out_candidates);

class ProfileHistoryFilter;

// Appends history QueryResults, runs `RankSearchCandidatesWithRust`, and builds
// ranked `bookmarks`, `history`, `openTabs`, `results`, and optional `bang`.
base::DictValue
BuildRankedQueryPayload(std::string_view query, std::string_view active_space,
                        std::vector<AssSearchCandidate> candidates,
                        const history::QueryResults *history_results,
                        size_t max_bookmarks, size_t max_history,
                        size_t max_tabs,
                        const ProfileHistoryFilter *history_filter = nullptr);

// Encodes the highest-resolution representation (2x / 32px+ when available)
// from the tab's active favicon as a PNG data URI for crisp Retina display.
std::string EncodeFaviconDataUrl(content::WebContents *wc,
                                 bool *out_hi_res = nullptr);

// Returns a `chrome://favicon2/?size=32&scaleFactor=2x&pageUrl=...` URL for
// standard profiles, or empty string for internal/off-the-record URLs.
std::string BuildFavicon2Url(const Profile *profile, const GURL &page_url);

BrowserWindowInterface *
ResolveOwningBrowserForWebContents(Profile *profile, content::WebContents *wc);
void DismissModalIfBound(content::WebContents *wc);

// Shared snapshot & system helpers used across Pages and Welcome/Settings.
base::ListValue ReadAgentAuditTail(const Profile *profile);
base::DictValue DetectInstalledBrowsers();
base::DictValue BuildSettingsSnapshot(Profile *profile);

using StartBlendCallback =
    base::RepeatingCallback<void(const base::DictValue &)>;

// A Space's own start page picture is kept twice inside its "startArt":
// "imageGrid", its dots, and "imageDataUrl", the photo itself. The photo is a
// WebP, JPEG or PNG data: URL of at most kMaxStartPhotoDataUrlChars
// characters; webui/apply.js holds the same limit.
inline constexpr size_t kMaxStartPhotoDataUrlChars = 750000;
bool IsValidStartPhotoDataUrl(std::string_view url);
std::optional<base::DictValue>
SanitizeImageGridDict(const base::DictValue &raw);
base::DictValue SanitizeStartArtDict(const base::DictValue &raw);
void RegisterLiveWebUIListener(
    void *token, Profile *profile, StartBlendCallback blend_cb,
    base::RepeatingClosure start_prefs_cb,
    base::RepeatingClosure spaces_changed_cb,
    base::RepeatingClosure theme_changed_cb = base::RepeatingClosure());
void UnregisterLiveWebUIListener(void *token);
void NotifyStartBlend(Profile *profile, const base::DictValue &blend);
void NotifyStartPrefsChanged(Profile *profile);
void NotifySpacesChanged(Profile *profile);
void NotifyAssThemeChanged(Profile *profile);
SkColor ResolveActiveSpacePageBackground(Profile *profile);
void SetMacSpacesMenuRefreshCallback(base::RepeatingClosure cb);
void NotifyMacSpacesMenuChanged();

using LittleAssCallback =
    base::RepeatingCallback<void(Profile *, const GURL &)>;
void SetLittleAssCallback(LittleAssCallback cb);
void OpenLittleAssForProfile(Profile *profile, const GURL &url);

// Toggles per-tab audio mute using TabMutedReason::kAudioIndicator (never
// writing persistent site-wide CONTENT_SETTING_BLOCK) and clears any legacy
// site-wide SOUND block on unmute so unmuting always sticks across navigations
// and Spaces.
void ToggleTabAudioMuted(content::WebContents *wc);

// Persistent sidebar recent-download dismissal helpers (`ass.downloads.dismissed_ids`)
// and validated Air Traffic Control fallback target normalization.
std::string DownloadDismissKey(const download::DownloadItem *item);
bool IsDownloadDismissed(const PrefService *prefs,
                         const download::DownloadItem *item);
void MarkDownloadDismissed(PrefService *prefs,
                           const download::DownloadItem *item);
void MarkDownloadDismissKey(PrefService *prefs, std::string_view key);
std::string NormalizeAirTrafficDefaultTarget(const PrefService *prefs,
                                             std::string_view raw);

} // namespace ass_webui

#endif // CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_COMMON_H_
