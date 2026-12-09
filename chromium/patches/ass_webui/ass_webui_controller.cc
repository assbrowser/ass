// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_webui_controller.h"

#include <memory>
#include <string>
#include <string_view>

#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/supports_user_data.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_webui/ass_chrome_handler.h"
#include "chrome/browser/ass_webui/ass_data_sources.h"
#include "chrome/browser/ass_webui/ass_pages_handler.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/pref_names.h"
#include "components/pref_registry/pref_registry_syncable.h"
#include "components/prefs/pref_service.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "content/public/browser/web_ui.h"
#include "content/public/common/url_constants.h"
#include "extensions/browser/manifest_v2_handler.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

// Keeps zoom locked at 100% (ZOOM_MODE_DISABLED) ONLY on Ass WebUI surfaces
// (`ass://*`, `chrome://ass-*`, `chrome://newtab`) and automatically restores
// `ZOOM_MODE_DEFAULT` when a Start/WebUI tab navigates in-place to a real web
// page so Cmd+ / Cmd- / Cmd0 / View menu zoom work normally on websites.
class AssZoomGuard : public content::WebContentsUserData<AssZoomGuard>,
                     public content::WebContentsObserver {
public:
  explicit AssZoomGuard(content::WebContents *web_contents)
      : content::WebContentsUserData<AssZoomGuard>(*web_contents),
        content::WebContentsObserver(web_contents) {
    SyncZoomModeForUrl(web_contents->GetVisibleURL());
  }
  ~AssZoomGuard() override = default;

  void DidFinishNavigation(content::NavigationHandle *handle) override {
    if (!handle || !handle->HasCommitted() || !handle->IsInPrimaryMainFrame()) {
      return;
    }
    SyncZoomModeForUrl(handle->GetURL());
  }

private:
  friend class content::WebContentsUserData<AssZoomGuard>;

  void SyncZoomModeForUrl(const GURL &url) {
    content::WebContents *wc = web_contents();
    if (!wc) {
      return;
    }
    zoom::ZoomController::CreateForWebContents(wc);
    auto *zc = zoom::ZoomController::FromWebContents(wc);
    if (!zc) {
      return;
    }
    if (IsLockedAssUiUrl(url)) {
      if (zc->zoom_mode() != zoom::ZoomController::ZOOM_MODE_DISABLED) {
        zc->SetZoomMode(zoom::ZoomController::ZOOM_MODE_DISABLED);
      }
      zc->SetZoomLevel(0.0);
    } else if (zc->zoom_mode() == zoom::ZoomController::ZOOM_MODE_DISABLED) {
      zc->SetZoomMode(zoom::ZoomController::ZOOM_MODE_DEFAULT);
    }
  }

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(AssZoomGuard);

ChromeBindingUserData *EnsureChromeBinding(content::WebContents *wc,
                                           BrowserWindowInterface *browser) {
  if (!wc) {
    return nullptr;
  }
  auto *binding = static_cast<ChromeBindingUserData *>(
      wc->GetUserData(kChromeBindingUserDataKey));
  if (!binding) {
    auto created = std::make_unique<ChromeBindingUserData>(browser);
    binding = created.get();
    wc->SetUserData(kChromeBindingUserDataKey, std::move(created));
  } else if (browser) {
    binding->browser = browser;
  }
  return binding;
}

std::optional<std::string_view>
AssHostForInternalChromeHost(std::string_view chrome_host) {
  if (chrome_host == kChromeStartHost)
    return kStartHost;
  if (chrome_host == kChromeThemeHost)
    return kThemeHost;
  if (chrome_host == kChromeSettingsHost)
    return kSettingsHost;
  if (chrome_host == kChromeAgentsHost)
    return kAgentsHost;
  if (chrome_host == kChromeExtensionsHost)
    return kExtensionsHost;
  if (chrome_host == kChromeHistoryHost)
    return kHistoryHost;
  if (chrome_host == kChromeDownloadsHost)
    return kDownloadsHost;
  if (chrome_host == kChromeLibraryHost)
    return kLibraryHost;
  if (chrome_host == kChromeAboutHost)
    return kAboutHost;
  if (chrome_host == kChromeWelcomeHost)
    return kWelcomeHost;
  if (chrome_host == kChromeResourcesHost)
    return kResourcesHost;
  return std::nullopt;
}

std::optional<std::string_view>
InternalChromeHostForAssHost(std::string_view ass_host) {
  if (ass_host == kStartHost)
    return kChromeStartHost;
  if (ass_host == kThemeHost)
    return kChromeThemeHost;
  if (ass_host == kSettingsHost)
    return kChromeSettingsHost;
  if (ass_host == kAgentsHost)
    return kChromeAgentsHost;
  if (ass_host == kExtensionsHost)
    return kChromeExtensionsHost;
  if (ass_host == kHistoryHost)
    return kChromeHistoryHost;
  if (ass_host == kDownloadsHost)
    return kChromeDownloadsHost;
  if (ass_host == kLibraryHost)
    return kChromeLibraryHost;
  if (ass_host == kAboutHost)
    return kChromeAboutHost;
  if (ass_host == kWelcomeHost)
    return kChromeWelcomeHost;
  if (ass_host == kResourcesHost)
    return kChromeResourcesHost;
  return std::nullopt;
}

bool IsHandledAssChromeHost(std::string_view host) {
  return host == kChromeChromeHost || host == kChromeCmdkHost ||
         host == kChromePopoverHost || host == kChromeAgentOverlayHost ||
         host == kChromeStartHost || host == kChromeThemeHost ||
         host == kChromeSettingsHost || host == kChromeAgentsHost ||
         host == kChromeExtensionsHost || host == kChromeHistoryHost ||
         host == kChromeDownloadsHost || host == kChromeLibraryHost ||
         host == kChromeAboutHost || host == kChromeWelcomeHost ||
         host == kChromeResourcesHost;
}

bool ShouldUseDefaultPartitionForSession(const GURL &url) {
  if (!url.is_valid()) {
    return true;
  }
  return url.SchemeIs("chrome") || url.SchemeIs(kAssScheme) ||
         url.SchemeIs("chrome-extension") || url.SchemeIs("devtools");
}

} // namespace

void AttachBrowserToChromeWebContents(content::WebContents *web_contents,
                                      BrowserWindowInterface *browser) {
  EnsureChromeBinding(web_contents, browser);
}

void NotifyChromeStateChanged(content::WebContents *web_contents) {
  if (!web_contents) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->push_state_cb) {
    binding->push_state_cb.Run();
  }
}

void SetChromeModeOverride(content::WebContents *web_contents,
                           std::string_view mode) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->chrome_mode_override = std::string(mode);
  }
}

void SetCommandBarCloseCallback(content::WebContents *web_contents,
                                base::RepeatingClosure close_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->close_cmdk_cb = std::move(close_cb);
  }
}

void NotifyMruStep(content::WebContents *web_contents, bool backward) {
  if (!web_contents) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->mru_step_cb) {
    binding->mru_step_cb.Run(backward);
  }
}

void NotifyMruCommit(content::WebContents *web_contents) {
  if (!web_contents) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->mru_commit_cb) {
    binding->mru_commit_cb.Run();
  }
}

void SetModalCloseCallback(content::WebContents *web_contents,
                           base::RepeatingClosure close_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->close_modal_cb = std::move(close_cb);
  }
}

void SetPopoverCloseCallback(content::WebContents *web_contents,
                             base::RepeatingClosure close_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->close_popover_cb = std::move(close_cb);
  }
}

void SetPopoverResizeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(int, int)> resize_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->resize_popover_cb = std::move(resize_cb);
  }
}

void SetOpenCommandBarCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &, bool)> open_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->open_cmdk_cb = std::move(open_cb);
  }
}

void SetChromeBlendCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(std::optional<SkColor>)> blend_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->chrome_blend_cb = std::move(blend_cb);
  }
}

void SetLibrarySwipeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &, double, double)>
        swipe_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->library_swipe_cb = std::move(swipe_cb);
  }
}

void SetLibraryLayoutModeCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<void(const std::string &)> mode_cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->library_mode_cb = std::move(mode_cb);
  }
}

void NotifyWheelPhase(content::WebContents *web_contents,
                      const base::DictValue &phase_dict) {
  if (!web_contents) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->wheel_phase_cb) {
    binding->wheel_phase_cb.Run(phase_dict);
  }
}

void NotifyLibraryShow(content::WebContents *web_contents,
                       std::string_view tab) {
  if (!web_contents) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->library_show_cb) {
    binding->library_show_cb.Run(std::string(tab));
  }
}

void SetTestWheelCallback(
    content::WebContents *web_contents,
    base::RepeatingCallback<
        void(int, int, double, double, int, int, double, bool *)> cb) {
  if (auto *binding = EnsureChromeBinding(web_contents, nullptr)) {
    binding->test_wheel_cb = std::move(cb);
  }
}

void RegisterOpenModalCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, const std::string &)>
        cb) {
  if (browser) {
    ModalCallbacks()[browser] = std::move(cb);
  }
}

void RegisterOpenPopoverCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, const std::string &, int,
                                 int)>
        cb) {
  if (browser) {
    PopoverCallbacks()[browser] = std::move(cb);
  }
}

namespace {
std::unordered_map<
    BrowserWindowInterface *,
    base::RepeatingCallback<void(const std::string &, int, int)>> &
ScreenMenuCallbacks() {
  static base::NoDestructor<std::unordered_map<
      BrowserWindowInterface *,
      base::RepeatingCallback<void(const std::string &, int, int)>>>
      callbacks;
  return *callbacks;
}
}  // namespace

void RegisterOpenScreenMenuCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb) {
  if (browser) {
    ScreenMenuCallbacks()[browser] = std::move(cb);
  }
}

void OpenScreenMenuForBrowser(BrowserWindowInterface *browser,
                              const std::string &spec_json, int screen_x,
                              int screen_y) {
  if (!browser) {
    return;
  }
  auto &map = ScreenMenuCallbacks();
  if (auto it = map.find(browser); it != map.end() && it->second) {
    it->second.Run(spec_json, screen_x, screen_y);
  }
}

void RegisterOpenPeekCallback(BrowserWindowInterface *browser,
                              base::RepeatingCallback<void(const GURL &)> cb) {
  if (browser) {
    PeekCallbacks()[browser] = std::move(cb);
  }
}

void RegisterOpenMruCallback(BrowserWindowInterface *browser,
                             base::RepeatingCallback<void(bool)> cb) {
  if (browser) {
    MruCallbacks()[browser] = std::move(cb);
  }
}

void OpenMruSwitcherForBrowser(BrowserWindowInterface *browser,
                               bool backward) {
  if (!browser) {
    return;
  }
  auto &map = MruCallbacks();
  if (auto it = map.find(browser); it != map.end() && it->second) {
    it->second.Run(backward);
  }
}

void RegisterOpenExtensionCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb) {
  if (browser) {
    OpenExtensionCallbacks()[browser] = std::move(cb);
  }
}

void RegisterOpenExtensionMenuCallback(
    BrowserWindowInterface *browser,
    base::RepeatingCallback<void(const std::string &, int, int)> cb) {
  if (browser) {
    OpenExtensionMenuCallbacks()[browser] = std::move(cb);
  }
}

void RegisterCloseExtensionMenusCallback(BrowserWindowInterface *browser,
                                         base::RepeatingClosure cb) {
  if (browser) {
    CloseExtensionMenusCallbacks()[browser] = std::move(cb);
  }
}

void UnregisterBrowserChromeCallbacks(BrowserWindowInterface *browser) {
  if (!browser) {
    return;
  }
  ModalCallbacks().erase(browser);
  PopoverCallbacks().erase(browser);
  ScreenMenuCallbacks().erase(browser);
  PeekCallbacks().erase(browser);
  MruCallbacks().erase(browser);
  OpenExtensionCallbacks().erase(browser);
  OpenExtensionMenuCallbacks().erase(browser);
  auto &close_map = CloseExtensionMenusCallbacks();
  if (auto it = close_map.find(browser); it != close_map.end()) {
    auto cb = std::move(it->second);
    close_map.erase(it);
    if (cb) {
      cb.Run();
    }
  }
}

void OpenOrFocusAssPage(BrowserWindowInterface *browser,
                        std::string_view ass_host, std::string_view query) {
  if (!browser) {
    return;
  }
  if (ass_host != kStartHost) {
    auto &map = ModalCallbacks();
    if (auto it = map.find(browser); it != map.end() && it->second) {
      it->second.Run(std::string(ass_host), std::string(query));
      return;
    }
  }
  const bool is_private =
      browser->GetProfile() && browser->GetProfile()->IsOffTheRecord();
  std::string active_space = "personal";
  if (!is_private && browser->GetProfile() &&
      browser->GetProfile()->GetPrefs()) {
    active_space = NormalizeSpaceId(
        browser->GetProfile()->GetPrefs()->GetString(kPrefActiveSpace));
  }
  const std::string chrome_host = "ass-" + std::string(ass_host);
  if (TabStripModel *model = browser->GetTabStripModel()) {
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const GURL &u = wc->GetVisibleURL();
      if ((u.SchemeIs("chrome") && u.host() == chrome_host) ||
          (u.SchemeIs(kAssScheme) && u.host() == ass_host)) {
        if (!is_private) {
          SetTabSpace(wc, active_space);
        }
        model->ActivateTabAt(i);
        return;
      }
    }
  }
  std::string url_str = "chrome://" + chrome_host + "/";
  if (!query.empty()) {
    if (query.starts_with("#") || query.starts_with("?")) {
      url_str += std::string(query);
    } else {
      url_str += "?" + std::string(query);
    }
  }
  NavigateParams params(browser, GURL(url_str),
                        ui::PAGE_TRANSITION_AUTO_BOOKMARK);
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
}

bool CopyActiveTabCleanUrl(BrowserWindowInterface *browser) {
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  content::WebContents *active =
      browser->GetTabStripModel()->GetActiveWebContents();
  if (!active || !active->GetVisibleURL().is_valid() ||
      active->GetVisibleURL().is_empty() ||
      IsAssBlankStartUrl(active->GetVisibleURL())) {
    return false;
  }
  ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
  writer.WriteText(
      base::UTF8ToUTF16(CleanTrackingUrl(active->GetVisibleURL())));
  return true;
}

bool CopyActiveTabForAi(BrowserWindowInterface *browser) {
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  content::WebContents *active =
      browser->GetTabStripModel()->GetActiveWebContents();
  if (!active || !active->GetVisibleURL().is_valid() ||
      active->GetVisibleURL().is_empty() ||
      IsAssBlankStartUrl(active->GetVisibleURL())) {
    return false;
  }
  const std::string title =
      SanitizeChromeText(base::UTF16ToUTF8(active->GetTitle()), 160);
  const std::string clean = CleanTrackingUrl(active->GetVisibleURL());
  const std::string payload =
      title.empty() ? clean : ("[" + title + "](" + clean + ")");
  ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
  writer.WriteText(base::UTF8ToUTF16(payload));
  return true;
}

void NotifyChromeToast(content::WebContents *web_contents,
                       std::string_view message) {
  if (!web_contents || message.empty()) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          web_contents->GetUserData(kChromeBindingUserDataKey));
      binding && binding->toast_cb) {
    binding->toast_cb.Run(std::string(message));
  }
}

std::string GetAssTabSpaceForSession(content::WebContents *web_contents) {
  if (!web_contents) {
    return std::string();
  }
  Profile *profile =
      Profile::FromBrowserContext(web_contents->GetBrowserContext());
  if (!profile || profile->IsOffTheRecord()) {
    return std::string();
  }
  std::string fallback = "personal";
  if (PrefService *prefs = profile->GetPrefs();
      prefs && prefs->FindPreference(kPrefActiveSpace)) {
    const std::string active =
        NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
    if (active != kDraftSpaceId) {
      fallback = active;
    }
  }
  const std::string space_id = GetOrAssignTabSpace(web_contents, fallback);
  return space_id == kDraftSpaceId ? fallback : space_id;
}

scoped_refptr<content::SiteInstance>
ResolveAssRestoredTabSiteInstance(Profile *profile,
                                  const std::string &space_id,
                                  const GURL &target_url) {
  if (!profile || profile->IsOffTheRecord() || space_id.empty() ||
      ShouldUseDefaultPartitionForSession(target_url)) {
    return nullptr;
  }
  std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, space_id);
  if (!cfg.has_value()) {
    return nullptr;
  }
  return content::SiteInstance::CreateForFixedStoragePartition(
      profile, target_url, *cfg);
}

void SetAssRestoredTabSpace(content::WebContents *web_contents,
                            const std::string &space_id) {
  if (!web_contents || space_id.empty()) {
    return;
  }
  Profile *profile =
      Profile::FromBrowserContext(web_contents->GetBrowserContext());
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  std::string normalized = NormalizeSpaceId(space_id);
  if (normalized == kDraftSpaceId) {
    normalized = "personal";
  } else if (PrefService *prefs = profile->GetPrefs()) {
    if (!HasSpaceId(LoadSpacesList(prefs), normalized)) {
      normalized = "personal";
    }
  }
  SetTabSpace(web_contents, normalized);
}

content::StoragePartition *
ResolveAssSpaceStoragePartition(Profile *profile, const std::string &space_id,
                                const GURL &target_url) {
  if (!profile || profile->IsOffTheRecord() || space_id.empty() ||
      ShouldUseDefaultPartitionForSession(target_url)) {
    return nullptr;
  }
  std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, space_id);
  if (!cfg.has_value()) {
    return nullptr;
  }
  return profile->GetStoragePartition(*cfg);
}

// static
void AssWebUIController::SyncStartupBehaviorPref(PrefService *prefs) {
  if (!prefs || !prefs->FindPreference(prefs::kRestoreOnStartup) ||
      !prefs->FindPreference(kPrefGeneralStartup) ||
      prefs->IsManagedPreference(prefs::kRestoreOnStartup)) {
    return;
  }
  const std::string startup = prefs->GetString(kPrefGeneralStartup);
  const int target = (startup == "start")
                         ? SessionStartupPref::kPrefValueNewTab
                         : SessionStartupPref::kPrefValueLast;
  if (prefs->GetInteger(prefs::kRestoreOnStartup) != target) {
    prefs->SetInteger(prefs::kRestoreOnStartup, target);
  }
}

// static
void AssWebUIController::RegisterProfilePrefs(
    user_prefs::PrefRegistrySyncable *registry) {
  registry->RegisterStringPref(kPrefThemeInk, std::string());
  registry->RegisterStringPref(kPrefThemeGround, std::string());
  registry->RegisterStringPref(kPrefThemeArtInk, std::string());
  registry->RegisterStringPref(kPrefThemeButton, std::string());
  registry->RegisterStringPref(kPrefPrivateThemeInk, std::string());
  registry->RegisterStringPref(kPrefPrivateThemeGround, std::string());
  registry->RegisterStringPref(kPrefPrivateThemeArtInk, std::string());
  registry->RegisterStringPref(kPrefPrivateThemeButton, std::string());
  registry->RegisterStringPref(kPrefThemePattern, "honeycomb");
  registry->RegisterStringPref(kPrefThemeShape, "round");
  registry->RegisterIntegerPref(kPrefThemeDensity, 12);
  registry->RegisterIntegerPref(kPrefThemeRadius, 10);
  registry->RegisterBooleanPref(kPrefStartShowClock, false);
  registry->RegisterBooleanPref(kPrefStartShowShortcuts, true);
  registry->RegisterStringPref(kPrefTabsSidebarSide, "left");

  registry->RegisterStringPref(kPrefGeneralStartup, "restore");
  registry->RegisterBooleanPref(kPrefGeneralCopyCleanUrl, true);
  registry->RegisterBooleanPref(kPrefGeneralCopyMarkdown, true);
  registry->RegisterStringPref(kPrefGeneralReaderFont, "serif");
  registry->RegisterBooleanPref(kPrefGeneralReaderAutoClean, false);
  registry->RegisterBooleanPref(kPrefGeneralDownloadDragAutoclear, true);

  registry->RegisterStringPref(kPrefTabsLayout, "sidebar");
  registry->RegisterBooleanPref(kPrefTabsCompactHover, false);
  registry->RegisterIntegerPref(kPrefTabsSidebarWidth, 260);
  registry->RegisterStringPref(kPrefTabsAutoArchive, "24h");
  registry->RegisterBooleanPref(kPrefTabsSplitEdgeDrag, true);
  registry->RegisterBooleanPref(kPrefTabsDuplicateShield, true);
  registry->RegisterDoublePref(kPrefTabsSwipeSensitivity, 0.72);

  registry->RegisterStringPref(kPrefPrivacyShieldLevel, "standard");
  registry->RegisterBooleanPref(kPrefPrivacyStripTracking, true);
  registry->RegisterBooleanPref(kPrefPrivacyPrivateStrict, true);
  registry->RegisterListPref(kPrefPrivacyShieldAllowlist);
  registry->RegisterBooleanPref(kPrefPrivacyStrictPqMode, false);
  registry->RegisterListPref(kPrefPrivacyStrictPqAllowlist);
  registry->RegisterBooleanPref(kPrefPrivacyCnsa2Enabled, false);

  registry->RegisterStringPref(kPrefPerfSleepPolicy, "balanced");
  registry->RegisterBooleanPref(kPrefPerfRamInspector, true);
  registry->RegisterStringPref(kPrefAgentScope, "this_tab");
  RegisterAgentSpaceHooks();
  registry->RegisterStringPref(kPrefSyncServerUrl, std::string());
  registry->RegisterStringPref(kPrefSyncDeviceName, "macbook-pro");
  registry->RegisterIntegerPref(kPrefSyncLastRevision, 0);
  registry->RegisterIntegerPref(kPrefUpdaterLastEpoch, 0);
  registry->RegisterStringPref(kPrefUpdaterLastAppVersion, std::string());
  registry->RegisterInt64Pref(kPrefUpdaterLastCheckedUnix, 0);
  registry->RegisterStringPref(kPrefUpdaterLastTls, std::string());
  registry->RegisterStringPref(kPrefUpdaterFeedUrl, std::string());
  registry->RegisterStringPref(kPrefUpdaterAvailableVersion, std::string());
  registry->RegisterStringPref(kPrefUpdaterAvailableSha256, std::string());
  registry->RegisterInt64Pref(kPrefUpdaterAvailableSizeBytes, 0);
  registry->RegisterStringPref(kPrefUpdaterStagedVersion, std::string());
  registry->RegisterStringPref(kPrefUpdaterStagedStatus, std::string());
  registry->RegisterStringPref(kPrefUpdaterRollbackReason, std::string());
  registry->RegisterStringPref(kPrefSearchEngine, "google");
  registry->RegisterBooleanPref(kPrefShortcutSidebar, true);
  registry->RegisterBooleanPref(kPrefShortcutCommandBar, true);
  registry->RegisterBooleanPref(kPrefPeekEnabled, true);
  registry->RegisterStringPref(kPrefPeekTrigger, "alt_click");
  registry->RegisterBooleanPref(kPrefTabsCloseMru, true);
  registry->RegisterBooleanPref(kPrefTabsCtrlTabMru, true);
  registry->RegisterBooleanPref(kPrefTabsPinnedResetOnClose, false);
  registry->RegisterBooleanPref(kPrefTabsOpenNextToActive, true);
  registry->RegisterBooleanPref(kPrefBrowsingPipAuto, true);
  registry->RegisterBooleanPref(kPrefBrowsingSmoothScroll, true);
  registry->RegisterBooleanPref(kPrefSearchSuggestions, false);
  registry->RegisterBooleanPref(kPrefSearchSuggestionsPrivate, false);
  registry->RegisterBooleanPref(kPrefOmniboxHistory, true);
  registry->RegisterBooleanPref(kPrefOmniboxBookmarks, true);
  registry->RegisterBooleanPref(kPrefOmniboxOpenTabs, true);
  registry->RegisterBooleanPref(kPrefOmniboxClipboard, true);
  registry->RegisterListPref(kPrefSearchCustomEngines);
  registry->RegisterBooleanPref(kPrefDownloadsDeletePrivate, true);
  registry->RegisterStringPref(kPrefPrivacyHistoryMode, "remember");
  registry->RegisterBooleanPref(kPrefPrivacyGpc, true);
  registry->RegisterDictionaryPref(kPrefShortcutsOverrides);
  registry->RegisterBooleanPref(kPrefWelcomeCompleted, false);
  registry->RegisterStringPref(kPrefActiveSpace, "personal");
  registry->RegisterStringPref(kPrefSpacesJson, std::string());
  registry->RegisterStringPref(kPrefProfilesJson, std::string());
  registry->RegisterStringPref(kPrefProfileExtensionsJson, "{}");
  registry->RegisterStringPref(kPrefProfileHistoryUrls, "{}");
  registry->RegisterStringPref(kPrefProfilePasswordsJson, "{}");
  registry->RegisterListPref(kPrefPinnedItems);
  registry->RegisterListPref(kPrefArchivedTabs);
  registry->RegisterListPref(kPrefAirTrafficRules);
  registry->RegisterStringPref(kPrefAirTrafficDefaultTarget, "little_ass");
  registry->RegisterListPref(kPrefDismissedDownloads);
  registry->RegisterDictionaryPref(kPrefLittleAssBounds);
  registry->RegisterBooleanPref(kPrefExtensionsAllowMv2, false);
  extensions::ManifestV2Handler::SetAssAllowMv2ForContextFn(
      [](content::BrowserContext *context) -> bool {
        if (!context) {
          return false;
        }
        Profile *profile = Profile::FromBrowserContext(context);
        if (!profile) {
          return false;
        }
        if (profile->IsOffTheRecord() && profile->GetOriginalProfile()) {
          profile = profile->GetOriginalProfile();
        }
        const PrefService *prefs = profile->GetPrefs();
        return prefs && prefs->FindPreference(kPrefExtensionsAllowMv2) &&
               prefs->GetBoolean(kPrefExtensionsAllowMv2);
      });
  registry->RegisterDictionaryPref(kPrefSessionSnapshot);
  registry->RegisterListPref(kPrefSessionCrashTimestamps);
}

AssWebUIController::AssWebUIController(content::WebUI *web_ui, const GURL &url)
    : content::WebUIController(web_ui) {
  if (content::WebContents *wc = web_ui->GetWebContents()) {
    AssZoomGuard::CreateForWebContents(wc);
  }
  content::BrowserContext *context =
      web_ui->GetWebContents()->GetBrowserContext();
  const std::string host(url.host());
  EnsureAssSourcesRegisteredForHost(context, host);

  if (host == kChromeChromeHost || host == kChromeCmdkHost ||
      host == kChromePopoverHost) {
    // Only attach privileged chrome handler to native widget-bound WebContents
    // (never to normal user/agent tabs navigated to chrome://ass-chrome).
    content::WebContents *wc = web_ui->GetWebContents();
    if (wc && wc->GetUserData(kChromeBindingUserDataKey) != nullptr) {
      web_ui->AddMessageHandler(std::make_unique<AssChromeMessageHandler>());
    }
    return;
  }

  if (host == kChromeResourcesHost || host == kChromeAgentOverlayHost) {
    return;
  }

  Profile *profile = Profile::FromBrowserContext(context);
  if (host == kChromeStartHost || host == kChromeExtensionsHost ||
      host == kChromeHistoryHost || host == kChromeDownloadsHost ||
      host == kChromeThemeHost || host == kChromeSettingsHost ||
      host == kChromeAboutHost || host == kChromeAgentsHost) {
    if (content::WebContents *wc = web_ui->GetWebContents()) {
      const SkColor page_bg = ResolveActiveSpacePageBackground(profile);
      wc->SetPageBaseBackgroundColor(page_bg);
      if (content::RenderWidgetHostView *rwhv = wc->GetRenderWidgetHostView()) {
        rwhv->SetBackgroundColor(page_bg);
      }
      if (content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame()) {
        if (content::RenderWidgetHostView *rwhv = rfh->GetView()) {
          rwhv->SetBackgroundColor(page_bg);
        }
      }
    }
  }
  const bool welcome_completed =
      profile && profile->GetPrefs() &&
      profile->GetPrefs()->GetBoolean(kPrefWelcomeCompleted);
  const bool is_welcome_writable =
      (host == kChromeWelcomeHost && !welcome_completed);
  const bool allow_theme = (host == kChromeThemeHost ||
                            host == kChromeSettingsHost || is_welcome_writable);
  const bool allow_settings =
      (host == kChromeSettingsHost || is_welcome_writable);
  const bool allow_agent =
      (host == kChromeAgentsHost || host == kChromeSettingsHost);
  const bool allow_welcome = is_welcome_writable;
  const bool welcome_gated = (host == kChromeWelcomeHost);
  const bool allow_extensions = (host == kChromeExtensionsHost);
  const bool allow_history = (host == kChromeHistoryHost);
  const bool allow_downloads = (host == kChromeDownloadsHost);
  const bool allow_library = (host == kChromeLibraryHost);
  const bool allow_about = (host == kChromeAboutHost);
  const bool allow_start = (host == kChromeStartHost);

  web_ui->AddMessageHandler(std::make_unique<AssWebUIMessageHandler>(
      allow_theme, allow_settings, allow_agent, allow_welcome, welcome_gated,
      allow_extensions, allow_history, allow_downloads, allow_library,
      allow_about, allow_start));
}

AssWebUIController::~AssWebUIController() = default;

// static
bool AssWebUIController::HandleAssURLRewrite(GURL *url,
                                             content::BrowserContext *) {
  if (!url) {
    return false;
  }
  if (url->SchemeIs(content::kChromeUIScheme)) {
    std::string_view host = url->host();
    std::string_view path = url->path();
    auto rewrite_to = [&](std::string_view target_host,
                          std::string_view new_query = "",
                          std::string_view new_ref = "") -> bool {
      GURL::Replacements rep;
      rep.SetHostStr(target_host);
      rep.SetPathStr("/");
      if (!new_query.empty()) {
        rep.SetQueryStr(new_query);
      } else {
        rep.ClearQuery();
      }
      if (!new_ref.empty()) {
        rep.SetRefStr(new_ref);
      } else {
        rep.ClearRef();
      }
      *url = url->ReplaceComponents(rep);
      return true;
    };
    if (host == "newtab" || host == "new-tab-page") {
      return rewrite_to(kChromeStartHost);
    }
    if (host == "bookmarks") {
      return rewrite_to(kChromeLibraryHost, "tab=bookmarks");
    }
    if (host == "history") {
      return rewrite_to(kChromeHistoryHost);
    }
    if (host == "downloads") {
      return rewrite_to(kChromeDownloadsHost);
    }
    if (host == "extensions") {
      return rewrite_to(kChromeExtensionsHost);
    }
    if (host == "password-manager") {
      return rewrite_to(kChromeSettingsHost, "", "passwords");
    }
    if (host == "settings") {
      if (path.starts_with("/passwords")) {
        return rewrite_to(kChromeSettingsHost, "", "passwords");
      }
      if (path.starts_with("/help")) {
        return rewrite_to(kChromeAboutHost);
      }
      if (path.starts_with("/clearBrowserData")) {
        return rewrite_to(kChromeSettingsHost, "", "privacy");
      }
      if (path.starts_with("/importData")) {
        return rewrite_to(kChromeSettingsHost, "", "import");
      }
      if (path.starts_with("/manageProfile") || path.starts_with("/people") ||
          path.starts_with("/syncSetup")) {
        return rewrite_to(kChromeSettingsHost, "", "profiles");
      }
      if (path.starts_with("/appearance") || path.starts_with("/fonts")) {
        return rewrite_to(kChromeSettingsHost, "", "appearance");
      }
      if (path.starts_with("/performance")) {
        return rewrite_to(kChromeSettingsHost, "", "tabs");
      }
      if (path.starts_with("/privacy") || path.starts_with("/security") ||
          path.starts_with("/cookies") || path.starts_with("/siteData") ||
          path.starts_with("/content")) {
        return rewrite_to(kChromeSettingsHost, "", "privacy");
      }
      return rewrite_to(kChromeSettingsHost);
    }
    return false;
  }
  if (!url->SchemeIs(kAssScheme)) {
    return false;
  }
  std::optional<std::string_view> chrome_host =
      InternalChromeHostForAssHost(url->host());
  if (!chrome_host) {
    return false;
  }
  GURL::Replacements rep;
  rep.SetSchemeStr(content::kChromeUIScheme);
  rep.SetHostStr(*chrome_host);
  *url = url->ReplaceComponents(rep);
  return true;
}

// static
bool AssWebUIController::HandleAssURLReverse(GURL *url,
                                             content::BrowserContext *) {
  if (!url || !url->SchemeIs(content::kChromeUIScheme)) {
    return false;
  }
  std::optional<std::string_view> ass_host =
      AssHostForInternalChromeHost(url->host());
  if (!ass_host) {
    return false;
  }
  GURL::Replacements rep;
  rep.SetSchemeStr(kAssScheme);
  rep.SetHostStr(*ass_host);
  *url = url->ReplaceComponents(rep);
  return true;
}

// static
AssWebUIControllerFactory *AssWebUIControllerFactory::GetInstance() {
  static base::NoDestructor<AssWebUIControllerFactory> instance;
  return instance.get();
}

AssWebUIControllerFactory::AssWebUIControllerFactory() = default;
AssWebUIControllerFactory::~AssWebUIControllerFactory() = default;

content::WebUI::TypeID
AssWebUIControllerFactory::GetWebUIType(content::BrowserContext *,
                                        const GURL &url) {
  if (url.SchemeIs(content::kChromeUIScheme) &&
      IsHandledAssChromeHost(url.host())) {
    return const_cast<AssWebUIControllerFactory *>(this);
  }
  return content::WebUI::kNoWebUI;
}

bool AssWebUIControllerFactory::UseWebUIForURL(content::BrowserContext *ctx,
                                               const GURL &url) {
  return GetWebUIType(ctx, url) != content::WebUI::kNoWebUI;
}

std::unique_ptr<content::WebUIController>
AssWebUIControllerFactory::CreateWebUIControllerForURL(content::WebUI *web_ui,
                                                       const GURL &url) {
  if (!UseWebUIForURL(web_ui->GetWebContents()->GetBrowserContext(), url)) {
    return nullptr;
  }
  return std::make_unique<AssWebUIController>(web_ui, url);
}

} // namespace ass_webui
