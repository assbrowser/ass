// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_CHROME_HANDLER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_CHROME_HANDLER_H_

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_webui/ass_shield_throttle.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_observer.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "components/download/content/public/all_download_item_notifier.h"
#include "components/history/core/browser/history_types.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_registry_observer.h"

class BrowserWindowInterface;
class TabStripModel;

namespace content {
class WebContents;
}

namespace download {
class DownloadItem;
}

namespace ass_webui {

// Trusted message handler exclusively for the native chrome WebUI
// (`chrome://ass-chrome/`), Command Bar (`chrome://ass-cmdk/`), and popovers
// (`chrome://ass-popover/`). Drives live tabs, Spaces, Split View, Peek,
// context menus, and Agent approval with a C++ 500 ms dead-time gate.
class AssChromeMessageHandler : public content::WebUIMessageHandler,
                                public TabStripModelObserver,
                                public ThemeServiceObserver,
                                public ass_agent::AssAgentService::Observer,
                                public AssShieldProfileStats::Observer,
                                public extensions::ExtensionRegistryObserver,
                                public download::AllDownloadItemNotifier::Observer {
public:
  AssChromeMessageHandler();
  ~AssChromeMessageHandler() override;

  AssChromeMessageHandler(const AssChromeMessageHandler &) = delete;
  AssChromeMessageHandler &operator=(const AssChromeMessageHandler &) = delete;

  // content::WebUIMessageHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  // TabStripModelObserver:
  void
  OnTabStripModelChanged(TabStripModel *tab_strip_model,
                         const TabStripModelChange &change,
                         const TabStripSelectionChange &selection) override;
  void OnTabChangedAt(tabs::TabInterface *tab,
                      TabChangeType change_type) override;
  void OnTabPinnedStateChanged(tabs::TabInterface *tab, int index) override;
  void OnSplitTabChanged(const SplitTabChange &change) override;
  void OnTabStripModelDestroyed(TabStripModel *tab_strip_model) override;

  // ThemeServiceObserver:
  void OnThemeChanged() override;

  // ass_agent::AssAgentService::Observer:
  void OnAgentAccessChanged(bool enabled) override;
  void OnAgentTabsChanged() override;
  void OnPendingApprovalChanged() override;

  // AssShieldProfileStats::Observer:
  void OnShieldBlockedChanged() override;

  // extensions::ExtensionRegistryObserver:
  void OnExtensionInstalled(content::BrowserContext *browser_context,
                            const extensions::Extension *extension,
                            bool is_update) override;
  void OnExtensionUninstalled(content::BrowserContext *browser_context,
                              const extensions::Extension *extension,
                              extensions::UninstallReason reason) override;

  // download::AllDownloadItemNotifier::Observer:
  void OnManagerGoingDown(content::DownloadManager *manager) override;
  void OnDownloadCreated(content::DownloadManager *manager,
                         download::DownloadItem *item) override;
  void OnDownloadUpdated(content::DownloadManager *manager,
                         download::DownloadItem *item) override;
  void OnDownloadOpened(content::DownloadManager *manager,
                        download::DownloadItem *item) override;
  void OnDownloadRemoved(content::DownloadManager *manager,
                         download::DownloadItem *item) override;

private:
  static constexpr base::TimeDelta kApprovalDeadTime = base::Milliseconds(500);
  static constexpr base::TimeDelta kCoalescedPushDelay = base::Milliseconds(40);
  static constexpr base::TimeDelta kRssCacheTtl = base::Seconds(4);

  BrowserWindowInterface *ResolveBrowser();
  void AttachObservers();
  void DetachObservers();
  bool IsApprovalSurfaceVisible();
  void OnBrowserActivationChanged(BrowserWindowInterface *browser);
  void RefreshApprovalArming();
  void ScheduleCoalescedStatePush();
  void ScheduleDeferredSpaceSwitchPush();
  void FlushDeferredSpaceSwitchPush();
  void SyncActiveTabSecurityObserver();
  void OnActiveTabSecurityChanged();
  void ScheduleRecentDownloadFileAudit(Profile *profile);
  int LookupProcessRssMb(content::WebContents *wc, bool force_refresh);

  base::DictValue BuildChromeState();
  void PushThemeUpdate();
  void PushStateUpdate();
  void PushSpaceThemeAndState();
  void FireToast(const std::string &msg);
  void FireWheelPhase(const base::DictValue &dict);

  // Handlers
  void HandleGetTheme(const base::ListValue &args);
  void HandleGetState(const base::ListValue &args);
  void HandleGetMainMenu(const base::ListValue &args);
  void HandleNavigate(const base::ListValue &args);
  void HandleNav(const base::ListValue &args);
  void HandleActivateTab(const base::ListValue &args);
  void HandleCloseTab(const base::ListValue &args);
  void HandleTogglePin(const base::ListValue &args);
  void HandleNewTab(const base::ListValue &args);
  void HandleToggleSidebar(const base::ListValue &args);
  void HandleSetLayout(const base::ListValue &args);
  void HandleOpenPage(const base::ListValue &args);
  void HandleSelectSpace(const base::ListValue &args);
  void HandleTakeOverTab(const base::ListValue &args);
  void HandleShareTabWithAgent(const base::ListValue &args);
  void HandleSetAgentPaused(const base::ListValue &args);
  void HandleStopAgent(const base::ListValue &args);
  void HandleDecideApproval(const base::ListValue &args);
  void HandleOpenPopover(const base::ListValue &args);
  void HandlePopoverClose(const base::ListValue &args);
  void HandlePopoverResize(const base::ListValue &args);
  void HandlePopoverOpenSiteMenu(const base::ListValue &args);
  void HandleCreateProfile(const base::ListValue &args);
  void HandleToggleMuteTab(const base::ListValue &args);
  void HandleMoveTab(const base::ListValue &args);
  void HandleCreateSpace(const base::ListValue &args);
  void HandleUpdateSpace(const base::ListValue &args);
  void HandleDeleteSpace(const base::ListValue &args);
  void HandleReorderSpaces(const base::ListValue &args);
  void HandleBeginDraftSpace(const base::ListValue &args);
  void HandleUpdateDraftSpace(const base::ListValue &args);
  void HandleCommitDraftSpace(const base::ListValue &args);
  void HandleCancelDraftSpace(const base::ListValue &args);
  void HandleCopyCleanUrl(const base::ListValue &args);
  void HandleCopyForAi(const base::ListValue &args);
  void HandleFindInPage(const base::ListValue &args);
  void HandleSetShieldLevel(const base::ListValue &args);
  void HandleClearSpaceTabs(const base::ListValue &args);
  void HandleBookmarkPage(const base::ListValue &args);
  void HandleOpenExtensions(const base::ListValue &args);
  void HandleOpenWebStore(const base::ListValue &args);
  void HandleOpenExtension(const base::ListValue &args);
  void HandleOpenExtensionMenu(const base::ListValue &args);
  void HandleSetExtensionPinned(const base::ListValue &args);
  void HandleReorderPinnedExtensions(const base::ListValue &args);
  void HandleSetSitePermission(const base::ListValue &args);
  void HandleClearSiteData(const base::ListValue &args);
  void HandleOpenDownload(const base::ListValue &args);
  void HandleDismissDownload(const base::ListValue &args);
  void HandleStartDownloadDrag(const base::ListValue &args);
  void HandleOpenDownloadSource(const base::ListValue &args);
  void HandleCopyDownloadLink(const base::ListValue &args);
  void HandleDeleteDownloadFile(const base::ListValue &args);
  void HandleRemoveDownloadFromHistory(const base::ListValue &args);
  void HandleToggleReader(const base::ListValue &args);
  void HandleOpenCommandBar(const base::ListValue &args);
  void HandleOpenLittleWindow(const base::ListValue &args);
  void HandleMoveTabToSpace(const base::ListValue &args);
  void HandleSetTabPinned(const base::ListValue &args);
  void HandleActivatePin(const base::ListValue &args);
  void HandleUnloadPin(const base::ListValue &args);
  void HandleUnpinPin(const base::ListValue &args);
  void HandleReorderPin(const base::ListValue &args);
  void HandleCreatePinFolder(const base::ListValue &args);
  void HandleRenamePinFolder(const base::ListValue &args);
  void HandleDeletePinFolder(const base::ListValue &args);
  void HandleTogglePinFolder(const base::ListValue &args);
  void HandleMovePinNode(const base::ListValue &args);
  void HandleArchiveTab(const base::ListValue &args);
  void HandleRunAutoArchiveSweep(const base::ListValue &args);
  void HandleRestoreArchivedTab(const base::ListValue &args);
  void HandleRestoreAllArchivedTabs(const base::ListValue &args);
  void HandleDismissArchivedTab(const base::ListValue &args);
  void HandleClearArchivedTabs(const base::ListValue &args);
  void HandleDuplicateTab(const base::ListValue &args);
  void HandleCloseOtherTabs(const base::ListValue &args);
  void HandlePeekTab(const base::ListValue &args);
  void HandleSplitTabs(const base::ListValue &args);
  void HandleUnsplitTab(const base::ListValue &args);
  void HandleSwapSplit(const base::ListValue &args);
  void HandleSetDraggingTab(const base::ListValue &args);
  void HandlePreviewChromeBlend(const base::ListValue &args);
  void HandleLibrarySwipe(const base::ListValue &args);
  void HandleTestWheelEvent(const base::ListValue &args);
  void HandleRunCommand(const base::ListValue &args);
  void HandleRestorePreviousSession(const base::ListValue &args);
  void HandleDismissRestorePrompt(const base::ListValue &args);

  void HandleCmdkClose(const base::ListValue& args);
  void HandleCmdkNavigate(const base::ListValue& args);
  void HandleCmdkRunAction(const base::ListValue& args);
  void HandleCmdkQuery(const base::ListValue& args);
  void HandleCmdkCommitMru(const base::ListValue& args);
  void HandleBookmarkGetState(const base::ListValue& args);
  void HandleBookmarkSave(const base::ListValue& args);
  void HandleBookmarkRemove(const base::ListValue& args);
  void OnHistoryQueryComplete(std::string callback_id,
                              std::string raw_query,
                              std::string active_space,
                              std::vector<AssSearchCandidate> candidates,
                              history::QueryResults results);

  class ActiveTabSecurityObserver;

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<TabStripModel> observed_tab_strip_ = nullptr;
  std::unique_ptr<ActiveTabSecurityObserver> active_tab_observer_;
  uint64_t pending_agent_id_ = 0;
  uint64_t pending_handoff_id_ = 0;
  uint64_t pending_action_id_ = 0;
  uint32_t dismissed_download_id_ = 0;
  base::TimeTicks approval_armed_at_;
  base::TimeTicks handoff_armed_at_;
  base::TimeTicks action_armed_at_;
  base::OneShotTimer coalesced_push_timer_;
  bool space_switch_push_pending_ = false;
  base::TimeTicks rss_cache_time_;
  std::unordered_map<int, int> rss_cache_mb_;
  base::CancelableTaskTracker query_tracker_;
  PrefChangeRegistrar pref_registrar_;
  base::CallbackListSubscription did_become_active_sub_;
  base::CallbackListSubscription did_become_inactive_sub_;
  base::ScopedObservation<ThemeService, ThemeServiceObserver>
      theme_observation_{this};
  base::ScopedObservation<ass_agent::AssAgentService,
                          ass_agent::AssAgentService::Observer>
      agent_observation_{this};
  base::ScopedObservation<AssShieldProfileStats,
                          AssShieldProfileStats::Observer>
      shield_stats_observation_{this};
  base::ScopedObservation<extensions::ExtensionRegistry,
                          extensions::ExtensionRegistryObserver>
      ext_registry_observation_{this};
  std::unique_ptr<download::AllDownloadItemNotifier> download_notifier_;
  std::set<std::string> audited_download_keys_;
  std::set<std::string> missing_download_keys_;
  base::WeakPtrFactory<AssChromeMessageHandler> weak_factory_{this};
};

// Registers a handler on a Site popover's WebContents so clicking the `...`
// button opens a floating menu anchored at WebContents-local `(rel_x, rel_y)`
// outside the Site popover card. Pass a null callback to unregister.
using PopoverSiteMenuCallback = base::RepeatingCallback<void(
    int rel_x, int rel_y, bool can_clear_data, bool focus_first)>;
void SetPopoverSiteMenuCallback(content::WebContents *web_contents,
                                PopoverSiteMenuCallback cb);
void SetPopoverDismissAllCallback(content::WebContents *web_contents,
                                  base::RepeatingClosure cb);

} // namespace ass_webui

#endif // CHROME_BROWSER_ASS_WEBUI_ASS_CHROME_HANDLER_H_
