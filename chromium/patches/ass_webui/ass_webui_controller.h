// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_CONTROLLER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_CONTROLLER_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/values.h"
#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/web_ui_controller_factory.h"
#include "third_party/skia/include/core/SkColor.h"

class BrowserWindowInterface;
class GURL;
class PrefService;
class Profile;

namespace content {
class BrowserContext;
class SiteInstance;
class StoragePartition;
class StoragePartitionConfig;
class WebContents;
class WebUI;
} // namespace content

namespace user_prefs {
class PrefRegistrySyncable;
} // namespace user_prefs

namespace ass_webui {

inline constexpr char kAssScheme[] = "ass";
inline constexpr char kStartHost[] = "start";
inline constexpr char kThemeHost[] = "theme";
inline constexpr char kSettingsHost[] = "settings";
inline constexpr char kAgentsHost[] = "agents";
inline constexpr char kExtensionsHost[] = "extensions";
inline constexpr char kHistoryHost[] = "history";
inline constexpr char kDownloadsHost[] = "downloads";
inline constexpr char kLibraryHost[] = "library";
inline constexpr char kAboutHost[] = "about";
inline constexpr char kWelcomeHost[] = "welcome";
inline constexpr char kResourcesHost[] = "resources";

inline constexpr char kChromeStartHost[] = "ass-start";
inline constexpr char kChromeThemeHost[] = "ass-theme";
inline constexpr char kChromeSettingsHost[] = "ass-settings";
inline constexpr char kChromeAgentsHost[] = "ass-agents";
inline constexpr char kChromeExtensionsHost[] = "ass-extensions";
inline constexpr char kChromeHistoryHost[] = "ass-history";
inline constexpr char kChromeDownloadsHost[] = "ass-downloads";
inline constexpr char kChromeLibraryHost[] = "ass-library";
inline constexpr char kChromeAboutHost[] = "ass-about";
inline constexpr char kChromeWelcomeHost[] = "ass-welcome";
inline constexpr char kChromeResourcesHost[] = "ass-resources";
inline constexpr char kChromeChromeHost[] = "ass-chrome";
inline constexpr char kChromeCmdkHost[] = "ass-cmdk";
inline constexpr char kChromePopoverHost[] = "ass-popover";
inline constexpr char kChromeAgentOverlayHost[] = "ass-agent-overlay";

inline constexpr char kTokensPath[] = "tokens.css";
inline constexpr char kBorderBeamCssPath[] = "border-beam.css";
inline constexpr char kDotArtPath[] = "dot-art.js";
inline constexpr char kThinkingOrbJsPath[] = "thinking-orb.js";
inline constexpr char kApplyPath[] = "apply.js";
inline constexpr char kColorPickerCssPath[] = "color-picker.css";
inline constexpr char kColorPickerJsPath[] = "color-picker.js";
inline constexpr char kKubaiIconsCssPath[] = "kubai-icons.css";
inline constexpr char kKubaiIconsJsPath[] = "kubai-icons.js";
inline constexpr char kMotionCssPath[] = "motion.css";
inline constexpr char kMotionJsPath[] = "motion.js";
inline constexpr char kIconChromePath[] = "icons/chrome.svg";
inline constexpr char kIconSafariPath[] = "icons/safari.svg";
inline constexpr char kIconDiaPath[] = "icons/dia.svg";
inline constexpr char kIconArcPath[] = "icons/arc.svg";
inline constexpr char kIconZenPath[] = "icons/zen.svg";
inline constexpr char kIconClaudePath[] = "icons/claude.svg";
inline constexpr char kIconCursorPath[] = "icons/cursor.svg";
inline constexpr char kIconOpenaiPath[] = "icons/openai.svg";
inline constexpr char kIconGeminiPath[] = "icons/gemini.svg";
inline constexpr char kIconAntigravityPath[] = "icons/antigravity.svg";
inline constexpr char kIconMcpPath[] = "icons/mcp.svg";

inline constexpr char kPrefThemeInk[] = "ass.theme.ink";
inline constexpr char kPrefThemeGround[] = "ass.theme.ground";
inline constexpr char kPrefThemeArtInk[] = "ass.theme.art_ink";
inline constexpr char kPrefThemeButton[] = "ass.theme.button";
inline constexpr char kPrefPrivateThemeInk[] = "ass.theme.private_ink";
inline constexpr char kPrefPrivateThemeGround[] = "ass.theme.private_ground";
inline constexpr char kPrefPrivateThemeArtInk[] = "ass.theme.private_art_ink";
inline constexpr char kPrefPrivateThemeButton[] = "ass.theme.private_button";
inline constexpr char kPrefThemePattern[] = "ass.theme.pattern";
inline constexpr char kPrefThemeShape[] = "ass.theme.shape";
inline constexpr char kPrefThemeDensity[] = "ass.theme.density";
inline constexpr char kPrefThemeRadius[] = "ass.theme.radius";
inline constexpr char kPrefStartShowClock[] = "ass.start.show_clock";
inline constexpr char kPrefStartShowShortcuts[] = "ass.start.show_shortcuts";
inline constexpr char kPrefTabsSidebarSide[] = "ass.tabs.sidebar_side";

inline constexpr char kPrefGeneralStartup[] = "ass.general.startup";
inline constexpr char kPrefGeneralCopyCleanUrl[] = "ass.general.copy_clean_url";
inline constexpr char kPrefGeneralCopyMarkdown[] = "ass.general.copy_markdown";
inline constexpr char kPrefGeneralReaderFont[] = "ass.general.reader_font";
inline constexpr char kPrefGeneralReaderAutoClean[] =
    "ass.general.reader_auto_clean";
inline constexpr char kPrefGeneralDownloadDragAutoclear[] =
    "ass.general.download_drag_autoclear";

inline constexpr char kPrefTabsLayout[] = "ass.tabs.layout";
inline constexpr char kPrefTabsCompactHover[] = "ass.tabs.compact_hover";
inline constexpr char kPrefTabsSidebarWidth[] = "ass.tabs.sidebar_width";
inline constexpr char kPrefTabsAutoArchive[] = "ass.tabs.auto_archive";
inline constexpr char kPrefTabsSplitEdgeDrag[] = "ass.tabs.split_edge_drag";
inline constexpr char kPrefTabsDuplicateShield[] = "ass.tabs.duplicate_shield";
inline constexpr char kPrefTabsSwipeSensitivity[] = "ass.tabs.swipe_sensitivity";

inline constexpr char kPrefPrivacyShieldLevel[] = "ass.privacy.shield_level";
inline constexpr char kPrefPrivacyStripTracking[] =
    "ass.privacy.strip_tracking_params";
inline constexpr char kPrefPrivacyPrivateStrict[] =
    "ass.privacy.private_strict_shield";
inline constexpr char kPrefPrivacyShieldAllowlist[] =
    "ass.privacy.shield_allowlist";
inline constexpr char kPrefPrivacyStrictPqMode[] = "ass.privacy.strict_pq_mode";
inline constexpr char kPrefPrivacyStrictPqAllowlist[] =
    "ass.privacy.strict_pq_allowlist";
inline constexpr char kPrefPrivacyCnsa2Enabled[] =
    "ass.privacy.pq_cnsa2_enabled";

inline constexpr char kPrefPerfSleepPolicy[] = "ass.perf.sleep_policy";
inline constexpr char kPrefPerfRamInspector[] = "ass.perf.ram_inspector";
inline constexpr char kPrefAgentScope[] = "ass.agent.scope";
inline constexpr char kPrefSyncServerUrl[] = "ass.sync.server_url";
inline constexpr char kPrefSyncDeviceName[] = "ass.sync.device_name";
inline constexpr char kPrefSyncLastRevision[] = "ass.sync.last_revision";
inline constexpr char kPrefUpdaterLastEpoch[] = "ass.updater.last_epoch";
inline constexpr char kPrefUpdaterLastAppVersion[] =
    "ass.updater.last_app_version";
inline constexpr char kPrefUpdaterLastCheckedUnix[] =
    "ass.updater.last_checked_unix";
inline constexpr char kPrefUpdaterLastTls[] = "ass.updater.last_tls";
inline constexpr char kPrefUpdaterFeedUrl[] = "ass.updater.feed_url";
inline constexpr char kPrefUpdaterAvailableVersion[] =
    "ass.updater.available_version";
inline constexpr char kPrefUpdaterAvailableSha256[] =
    "ass.updater.available_sha256";
inline constexpr char kPrefUpdaterAvailableSizeBytes[] =
    "ass.updater.available_size_bytes";
inline constexpr char kPrefUpdaterStagedVersion[] =
    "ass.updater.staged_version";
inline constexpr char kPrefUpdaterStagedStatus[] = "ass.updater.staged_status";
inline constexpr char kPrefUpdaterRollbackReason[] =
    "ass.updater.rollback_reason";
inline constexpr char kPrefSearchEngine[] = "ass.search.engine";
inline constexpr char kPrefShortcutSidebar[] = "ass.shortcuts.sidebar_toggle";
inline constexpr char kPrefShortcutCommandBar[] = "ass.shortcuts.command_bar";
inline constexpr char kPrefPeekEnabled[] = "ass.peek.enabled";
inline constexpr char kPrefPeekTrigger[] = "ass.peek.trigger";
inline constexpr char kPrefTabsCloseMru[] = "ass.tabs.close_mru";
inline constexpr char kPrefTabsCtrlTabMru[] = "ass.tabs.ctrl_tab_mru";
inline constexpr char kPrefTabsPinnedResetOnClose[] =
    "ass.tabs.pinned_reset_on_close";
inline constexpr char kPrefTabsOpenNextToActive[] =
    "ass.tabs.open_next_to_active";
inline constexpr char kPrefBrowsingPipAuto[] = "ass.browsing.pip_auto";
inline constexpr char kPrefBrowsingSmoothScroll[] =
    "ass.browsing.smooth_scroll";
inline constexpr char kPrefSearchSuggestions[] = "ass.search.suggestions";
inline constexpr char kPrefSearchSuggestionsPrivate[] =
    "ass.search.suggestions_private";
inline constexpr char kPrefOmniboxHistory[] = "ass.omnibox.history";
inline constexpr char kPrefOmniboxBookmarks[] = "ass.omnibox.bookmarks";
inline constexpr char kPrefOmniboxOpenTabs[] = "ass.omnibox.open_tabs";
inline constexpr char kPrefOmniboxClipboard[] = "ass.omnibox.clipboard";
inline constexpr char kPrefSearchCustomEngines[] = "ass.search.custom_engines";
inline constexpr char kPrefDownloadsDeletePrivate[] =
    "ass.downloads.delete_private";
inline constexpr char kPrefPrivacyHistoryMode[] = "ass.privacy.history_mode";
inline constexpr char kPrefPrivacyGpc[] = "ass.privacy.gpc";
inline constexpr char kPrefShortcutsOverrides[] = "ass.shortcuts.overrides";
inline constexpr char kPrefWelcomeCompleted[] = "ass.welcome.completed";
inline constexpr char kPrefActiveSpace[] = "ass.spaces.active";
inline constexpr char kPrefSpacesJson[] = "ass.spaces.list";
inline constexpr char kPrefProfilesJson[] = "ass.profiles.list";
inline constexpr char kPrefProfileExtensionsJson[] =
    "ass.profile.extensions_json";
inline constexpr char kPrefProfileHistoryUrls[] = "ass.profile.history_urls";
inline constexpr char kPrefProfilePasswordsJson[] =
    "ass.profile.passwords_json";
inline constexpr char kPrefPinnedItems[] = "ass.tabs.pinned";
inline constexpr char kPrefArchivedTabs[] = "ass.tabs.archived";
inline constexpr char kPrefAirTrafficRules[] = "ass.spaces.air_traffic_rules";
inline constexpr char kPrefAirTrafficDefaultTarget[] =
    "ass.spaces.air_traffic_default_target";
inline constexpr char kPrefDismissedDownloads[] =
    "ass.downloads.dismissed_ids";
inline constexpr char kPrefLittleAssBounds[] = "ass.peek.little_bounds";
inline constexpr char kPrefExtensionsAllowMv2[] = "ass.extensions.allow_mv2";
inline constexpr char kPrefSessionSnapshot[] = "ass.session.snapshot";
inline constexpr char kPrefSessionCrashTimestamps[] =
    "ass.session.crash_timestamps";

// Resolves a specific Space's 2-color pair (`ink`, `ground`) and optional
// accent overrides (`art_ink`, `button`), falling back to profile defaults
// when the Space inherits theme.
bool ResolveEffectiveThemeColorsForSpace(const PrefService *prefs,
                                         std::string_view space_id,
                                         std::string *ink_out,
                                         std::string *ground_out,
                                         bool is_off_the_record = false,
                                         std::string *art_ink_out = nullptr,
                                         std::string *button_out = nullptr);

// Resolves the effective active Space's 2-color pair (`ink`, `ground`) and
// optional accent overrides (`art_ink`, `button`), falling back to base
// profile prefs when the active Space inherits theme.
bool ResolveEffectiveThemeColors(const PrefService *prefs, std::string *ink_out,
                                 std::string *ground_out,
                                 bool is_off_the_record = false,
                                 std::string *art_ink_out = nullptr,
                                 std::string *button_out = nullptr);

// Binds a sidebar WebView's WebContents to its owning BrowserWindowInterface so
// `chrome://ass-chrome/` reflects and controls that window's live tab strip.
void AttachBrowserToChromeWebContents(content::WebContents *web_contents,
                                      BrowserWindowInterface *browser);

// Pushes a fresh `ass-chrome-state` snapshot to `chrome://ass-chrome/`
// (e.g. after entering or exiting macOS fullscreen).
void NotifyChromeStateChanged(content::WebContents *web_contents);

// Overrides the chromeMode ("sidebar", "collapsed", "top") reported to
// `chrome://ass-chrome/` so Compact Hover stays in exact lockstep with
// AssSidebarView::GetChromeMode().
void SetChromeModeOverride(content::WebContents *web_contents,
                           std::string_view mode);

// Binds the close callback on floating widgets (`cmdk`, `modal`, `popover`).
void SetCommandBarCloseCallback(content::WebContents *web_contents,
                                base::RepeatingClosure close_cb);
void NotifyMruStep(content::WebContents *web_contents, bool backward);
void NotifyMruCommit(content::WebContents *web_contents);
void SetModalCloseCallback(content::WebContents *web_contents,
                           base::RepeatingClosure close_cb);
void SetPopoverCloseCallback(content::WebContents *web_contents,
                             base::RepeatingClosure close_cb);
void SetPopoverResizeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(int, int)> resize_cb);

// Binds the open-command-bar callback on a `chrome://ass-chrome/` sidebar so
// clicking the URL pill or "+ New tab" pops up the floating Command Bar.
void SetOpenCommandBarCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &, bool)> open_cb);

// Live Space-swipe color blend bridge, bidirectional Library swipe, Library
// drawer/full layout mode, native macOS wheel phase dispatch, and pre-mounted
// Library show refresh.
void SetChromeBlendCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(std::optional<SkColor>)> blend_cb);
void SetLibrarySwipeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &, double, double)>
        swipe_cb);
void SetLibraryLayoutModeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &)> mode_cb);
void NotifyWheelPhase(content::WebContents *web_contents,
                      const base::DictValue &phase_dict);
void NotifyLibraryShow(content::WebContents *web_contents,
                       std::string_view tab);
void SetTestWheelCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(int, int, double, double, int, int, double,
                                 bool *)>
        cb);

// Registers browser-scoped callbacks so system sheets open as real native
// floating modals (`AssModalWidget`), sidebar controls open as real floating
// popovers (`AssPopoverWidget`), and tab menu Peek triggers `AssPeekWidget`.
void RegisterOpenModalCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, const std::string &)> cb);
void RegisterOpenPopoverCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, const std::string &, int,
                                 int)>
        cb);
void RegisterOpenScreenMenuCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb);
void OpenScreenMenuForBrowser(BrowserWindowInterface *browser,
                              const std::string &spec_json, int screen_x,
                              int screen_y);
void RegisterOpenPeekCallback(BrowserWindowInterface *browser,
                              base::RepeatingCallback<void(const GURL &)> cb);
void RegisterOpenMruCallback(BrowserWindowInterface *browser,
                             base::RepeatingCallback<void(bool)> cb);
void OpenMruSwitcherForBrowser(BrowserWindowInterface *browser,
                               bool backward = false);
void RegisterOpenExtensionCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb);
void RegisterOpenExtensionMenuCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb);
void RegisterCloseExtensionMenusCallback(BrowserWindowInterface *browser,
                                         base::RepeatingClosure cb);
void UnregisterBrowserChromeCallbacks(BrowserWindowInterface *browser);

// Opens `ass_host` ("settings", "theme", "agents", "history", "downloads",
// "extensions", "library", "welcome") as a real native floating modal.
void OpenOrFocusAssPage(BrowserWindowInterface *browser,
                        std::string_view ass_host, std::string_view query = "");

// Resolves a `fixed SiteInstance` for `browser`'s currently active Space
// Profile (returns nullptr when using the default partition, when navigating to
// internal `chrome://`/`ass://` WebUI URLs, or in Off-The-Record Private windows).
scoped_refptr<content::SiteInstance>
ResolveSiteInstanceForAssNavigation(BrowserWindowInterface *browser,
                                    content::WebContents *source_contents,
                                    const GURL &target_url);

// Session restore / tab-restore hooks for preserving tab Space assignments and
// Space-scoped StoragePartitions across relaunches.
std::string GetAssTabSpaceForSession(content::WebContents *web_contents);
scoped_refptr<content::SiteInstance>
ResolveAssRestoredTabSiteInstance(Profile *profile,
                                  const std::string &space_id,
                                  const GURL &target_url);
void SetAssRestoredTabSpace(content::WebContents *web_contents,
                            const std::string &space_id);
content::StoragePartition *
ResolveAssSpaceStoragePartition(Profile *profile, const std::string &space_id,
                                const GURL &target_url);

// Ensures the tab at `tab_index` uses the `StoragePartition` of `space_id` when
// navigating to a web URL; recreates the WebContents at the same index when
// moving across different Ass Profiles.
content::WebContents *
MoveOrAssignTabToSpace(BrowserWindowInterface *browser, int tab_index,
                       std::string_view target_space_id,
                       const GURL *override_navigate_url = nullptr,
                       bool switch_space = true);

// Keyboard shortcut helpers callable from AssSidebarView accelerators.
bool CopyActiveTabCleanUrl(BrowserWindowInterface *browser);
bool CopyActiveTabForAi(BrowserWindowInterface *browser);
bool SelectSpaceByIndex(BrowserWindowInterface *browser, int zero_based_index);
bool SelectAdjacentSpace(BrowserWindowInterface *browser, bool forward);
bool SelectSpaceTabBySlot(BrowserWindowInterface *browser, int slot, bool last);
bool SelectAdjacentSpaceTab(BrowserWindowInterface *browser, bool forward);
bool ToggleTabPinnedAt(BrowserWindowInterface *browser, int tab_index);
bool CanCloseOtherTabsInSpace(const BrowserWindowInterface *browser,
                              int keep_index = -1);
bool CloseOtherTabsInSpace(BrowserWindowInterface *browser,
                           int keep_index = -1);
void PrepareCloseActiveTabInSpace(BrowserWindowInterface *browser);
void NotifyChromeToast(content::WebContents *web_contents,
                       std::string_view message);

inline constexpr double kContrastFloor = 7.5;
inline constexpr double kMutedFloor = 4.5;

// Validated monochrome-first theme payload (`docs/DESIGN.md`) with optional
// per-Space dot-art and primary-button accents.
struct AssThemeConfig {
  std::optional<std::string> ink_hex;
  std::optional<std::string> ground_hex;
  std::optional<std::string> art_ink_hex;
  std::optional<std::string> button_hex;
  std::string pattern = "honeycomb";
  std::string shape = "round";
  int density = 12;
  int radius = 10;
  int muted_share = 60;

  static AssThemeConfig Default();
  static std::optional<AssThemeConfig> FromDict(const base::DictValue &dict);
  static AssThemeConfig FromProfile(const Profile *profile);

  base::DictValue ToDict() const;
};

// Native Chromium WebUI controller serving Ass WebUI pages and chrome UI.
class AssWebUIController : public content::WebUIController {
public:
  AssWebUIController(content::WebUI *web_ui, const GURL &url);
  ~AssWebUIController() override;

  AssWebUIController(const AssWebUIController &) = delete;
  AssWebUIController &operator=(const AssWebUIController &) = delete;

  static void RegisterProfilePrefs(user_prefs::PrefRegistrySyncable *registry);
  static bool HandleAssURLRewrite(GURL *url,
                                  content::BrowserContext *browser_context);
  static bool HandleAssURLReverse(GURL *url,
                                  content::BrowserContext *browser_context);
  static void SyncThemeService(Profile *profile, const AssThemeConfig &config);
  static void SyncStartupBehaviorPref(PrefService *prefs);
  static std::optional<SkColor> ParseHexColor(std::string_view hex);
  static double ContrastRatio(SkColor a, SkColor b);
  static int ComputeMutedShare(SkColor ink, SkColor ground);
};

// Registers `ass://*` / `chrome://ass-*` WebUIs.
class AssWebUIControllerFactory : public content::WebUIControllerFactory {
public:
  static AssWebUIControllerFactory *GetInstance();

  AssWebUIControllerFactory(const AssWebUIControllerFactory &) = delete;
  AssWebUIControllerFactory &
  operator=(const AssWebUIControllerFactory &) = delete;

  // content::WebUIControllerFactory:
  content::WebUI::TypeID GetWebUIType(content::BrowserContext *browser_context,
                                      const GURL &url) override;
  bool UseWebUIForURL(content::BrowserContext *browser_context,
                      const GURL &url) override;
  std::unique_ptr<content::WebUIController>
  CreateWebUIControllerForURL(content::WebUI *web_ui, const GURL &url) override;

private:
  friend class base::NoDestructor<AssWebUIControllerFactory>;
  AssWebUIControllerFactory();
  ~AssWebUIControllerFactory() override;
};

} // namespace ass_webui

#endif // CHROME_BROWSER_ASS_WEBUI_ASS_WEBUI_CONTROLLER_H_
