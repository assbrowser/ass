// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_PAGES_HANDLER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_PAGES_HANDLER_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_webui/ass_importer.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_observer.h"
#include "components/download/content/public/all_download_item_notifier.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_service_observer.h"
#include "components/password_manager/core/browser/password_store/password_store_consumer.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/browsing_data_remover.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "ui/shell_dialogs/select_file_dialog.h"
#include "ui/shell_dialogs/selected_file_info.h"

class BrowserWindowInterface;
class Profile;

namespace download {
class DownloadItem;
}

namespace ass_webui {

struct CsvPasswordEntry {
  std::string origin;
  std::string username;
  std::string password;
};

struct CsvPasswordImportBatch {
  CsvPasswordImportBatch();
  CsvPasswordImportBatch(CsvPasswordImportBatch&&);
  CsvPasswordImportBatch& operator=(CsvPasswordImportBatch&&);
  ~CsvPasswordImportBatch();

  bool ok = false;
  std::string error;
  std::vector<CsvPasswordEntry> entries;
  int invalid_rows = 0;
};

// Handles bidirectional WebUI messaging for `ass://start`, `ass://theme`,
// `ass://settings`, `ass://agents`, `ass://extensions`, `ass://history`,
// `ass://downloads`, `ass://library`, and `ass://welcome`, enforcing
// least-privilege writes per host.
class AssWebUIMessageHandler
    : public content::WebUIMessageHandler,
      public ThemeServiceObserver,
      public ass_agent::AssAgentService::Observer,
      public history::HistoryServiceObserver,
      public download::AllDownloadItemNotifier::Observer,
      public ui::SelectFileDialog::Listener,
      public password_manager::PasswordStoreConsumer {
 public:
  AssWebUIMessageHandler(bool allow_theme_writes,
                         bool allow_settings_writes,
                         bool allow_agent_writes,
                         bool allow_welcome_writes = false,
                         bool welcome_gated = false,
                         bool allow_extensions_writes = false,
                         bool allow_history_writes = false,
                         bool allow_downloads_writes = false,
                         bool allow_library_writes = false,
                         bool allow_about_access = false,
                         bool allow_start_writes = false);
  ~AssWebUIMessageHandler() override;

  AssWebUIMessageHandler(const AssWebUIMessageHandler&) = delete;
  AssWebUIMessageHandler& operator=(const AssWebUIMessageHandler&) = delete;

  // content::WebUIMessageHandler:
  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  // ThemeServiceObserver:
  void OnThemeChanged() override;

  // ass_agent::AssAgentService::Observer:
  void OnAgentAccessChanged(bool enabled) override;
  void OnAgentTabsChanged() override;
  void OnPendingApprovalChanged() override;
  void OnAgentAuditEvent(const base::DictValue& entry) override;
  void OnAgentReplayProgress(const base::DictValue& progress) override;

  // history::HistoryServiceObserver:
  void OnURLVisited(history::HistoryService* history_service,
                    const history::VisitedURLInfo& visited_url_info) override;
  void OnHistoryDeletions(history::HistoryService* history_service,
                          const history::DeletionInfo& deletion_info) override;
  void HistoryServiceBeingDeleted(
      history::HistoryService* history_service) override;

  // download::AllDownloadItemNotifier::Observer:
  void OnManagerGoingDown(content::DownloadManager* manager) override;
  void OnDownloadCreated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void OnDownloadUpdated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void OnDownloadOpened(content::DownloadManager* manager,
                        download::DownloadItem* item) override;
  void OnDownloadRemoved(content::DownloadManager* manager,
                         download::DownloadItem* item) override;

  // ui::SelectFileDialog::Listener:
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void FileSelectionCanceled() override;

  // password_manager::PasswordStoreConsumer:
  void OnGetPasswordStoreResultsOrErrorFrom(
      password_manager::PasswordStoreInterface* store,
      base::expected<std::vector<password_manager::StoredCredential>,
                     password_manager::PasswordStoreBackendError>
          results_or_error) override;

 private:
  class ClearDataObserver;

  bool IsWelcomeLocked(Profile* profile) const;
  BrowserWindowInterface* ResolveOwningBrowser();
  void DismissIfModal();
  void OpenUrlInOwningBrowser(const GURL& target, bool new_tab);

  void HandleCloseSelf(const base::ListValue& args);
  void HandleStartNavigate(const base::ListValue& args);
  void HandleStartOpenPage(const base::ListValue& args);
  void HandleStartActivateTab(const base::ListValue& args);
  void HandleStartSelectSpace(const base::ListValue& args);
  void HandleStartQuery(const base::ListValue& args);
  void OnStartQueryHistoryDone(std::string callback_id,
                               std::string raw_query,
                               std::string active_space,
                               std::string engine,
                               std::vector<AssSearchCandidate> candidates,
                               history::QueryResults results);
  void HandleGetStartPrefs(const base::ListValue& args);
  void HandleSetArtPrefs(const base::ListValue& args);
  void HandleGetTheme(const base::ListValue& args);
  void HandleSetTheme(const base::ListValue& args);
  void HandleResetTheme(const base::ListValue& args);
  void HandleGetSettings(const base::ListValue& args);
  void HandleSetSettings(const base::ListValue& args);
  void HandleSyncNow(const base::ListValue& args);
  void OnSyncNowDone(std::string callback_id, base::DictValue result);
  void HandleSyncCreateLocalPair(const base::ListValue& args);
  void HandleSyncImportLocalPair(const base::ListValue& args);
  void HandleSyncPqPairStart(const base::ListValue& args);
  void HandleSyncPqPairRespond(const base::ListValue& args);
  void HandleSyncPqPairFinish(const base::ListValue& args);
  void HandleUpdaterCheck(const base::ListValue& args);
  void HandleUpdaterStage(const base::ListValue& args);
  void HandleUpdaterApply(const base::ListValue& args);
  void HandleUpdaterSetFeedUrl(const base::ListValue& args);
  void OnUpdaterCheckDone(std::string callback_id, base::DictValue result);
  void HandleStopAllAgents(const base::ListValue& args);
  void HandleSetAgentCapabilities(const base::ListValue& args);
  void HandleSetAgentPaused(const base::ListValue& args);
  void HandleSetAllAgentsPaused(const base::ListValue& args);
  void HandleSetSpaceAllowAgents(const base::ListValue& args);
  void HandleOpenAgentSpace(const base::ListValue& args);
  void HandleGetAgentAuditLog(const base::ListValue& args);
  void HandleListAgentReplays(const base::ListValue& args);
  void HandleSaveAgentReplay(const base::ListValue& args);
  void HandleDeleteAgentReplay(const base::ListValue& args);
  void HandleRunAgentReplay(const base::ListValue& args);
  void OnAgentReplayResult(std::string callback_id, base::DictValue result);
  void HandleGetAgentCliStatus(const base::ListValue& args);
  void HandleInstallAgentCli(const base::ListValue& args);
  void HandleConfigureAgentClient(const base::ListValue& args);
  void OnAgentCliTaskDone(std::string callback_id, base::DictValue result);
  void HandleExportBundle(const base::ListValue& args);
  void OnExportBundleDone(std::string callback_id,
                          int bookmark_count,
                          int space_count,
                          ExportBundleResult result);
  void HandleImportBrowser(const base::ListValue& args);
  void OnImportBrowserDataReady(std::string callback_id,
                                BrowserImportData data);
  void OnRichImportDataReady(
      std::string callback_id,
      std::pair<BrowserImportData, base::DictValue> result);
  void HandleImportListProfiles(const base::ListValue& args);
  void OnImportListProfilesReady(
      std::string callback_id,
      std::string source,
      std::vector<SourceBrowserProfileInfo> profiles);
  void HandleImportScan(const base::ListValue& args);
  void OnImportScanReady(std::string callback_id, base::DictValue result);
  void HandleImportOpenSafariPrivacy(const base::ListValue& args);
  void HandleImportPickHtml(const base::ListValue& args);
  void HandleImportPickPasswordsCsv(const base::ListValue& args);
  void OnPasswordsCsvParsed(std::string callback_id,
                            CsvPasswordImportBatch batch);
  void HandleGetInstalledBrowsers(const base::ListValue& args);
  void HandleOpenNewProfileWindow(const base::ListValue& args);
  void HandleGetAboutInfo(const base::ListValue& args);
  void HandleAboutOpenSettings(const base::ListValue& args);
  void HandleClearBrowsingData(const base::ListValue& args);
  void OnClearBrowsingDataDone(ClearDataObserver* done_obs,
                               std::string callback_id,
                               uint64_t failed_data_types);
  void HandleSetDefaultBrowser(const base::ListValue& args);
  void HandleChooseDownloadDir(const base::ListValue& args);
  void HandleGetStorageUsage(const base::ListValue& args);
  void OnStorageUsageComputed(std::string callback_id, base::DictValue result);
  void HandleClearSiteDataForHost(const base::ListValue& args);
  void HandleGetPermissionExceptions(const base::ListValue& args);
  void HandleRemovePermissionException(const base::ListValue& args);
  void HandleOpenNativePage(const base::ListValue& args);
  void HandlePasswordsList(const base::ListValue& args);
  void HandlePasswordsReveal(const base::ListValue& args);
  void OnPasswordRevealAuthed(std::string callback_id,
                              std::string signon_realm,
                              std::string username,
                              bool blocked_by_user,
                              bool authenticated);
  void HandlePasswordsAdd(const base::ListValue& args);
  void HandlePasswordsRemove(const base::ListValue& args);
  void RequestPasswordsRefresh(std::string callback_id);
  void HandleFinishWelcome(const base::ListValue& args);
  void HandleOpenCommandBar(const base::ListValue& args);

  void PushThemeUpdate();
  void PushStartPrefsUpdate();
  void PushStartBlend(const base::DictValue& blend);
  void PushSettingsUpdate();
  void PushHistoryChanged();
  void PushSpacesChanged();
  void PushDownloadsUpdate();

  // Extensions handlers
  base::DictValue BuildExtensionsSnapshot(Profile* profile);
  void HandleExtensionsList(const base::ListValue& args);
  void HandleExtensionSetEnabled(const base::ListValue& args);
  void HandleExtensionSetPinned(const base::ListValue& args);
  void HandleExtensionUninstall(const base::ListValue& args);
  void HandleExtensionOpenStore(const base::ListValue& args);
  void HandleExtensionSetAllowMv2(const base::ListValue& args);

  // History handlers
  void HandleHistoryQuery(const base::ListValue& args);
  void OnHistoryQueryDone(std::string callback_id,
                          int max_count,
                          history::QueryResults results);
  void HandleHistoryOpen(const base::ListValue& args);
  void HandleHistoryDeleteItem(const base::ListValue& args);
  void OnHistoryMutationDone(std::string callback_id);
  void HandleHistoryClearAll(const base::ListValue& args);
  void HandleHistoryClosedTabs(const base::ListValue& args);
  void HandleHistoryReopenClosedTab(const base::ListValue& args);

  // Routing / Air Traffic Control autocomplete & save handlers
  void HandleRoutingSuggest(const base::ListValue& args);
  void OnRoutingSuggestHistoryDone(
      std::string callback_id,
      std::string raw_query,
      int limit,
      std::vector<AssSearchCandidate> browser_candidates,
      history::QueryResults results);
  void HandleRoutingSave(const base::ListValue& args);

  // Downloads handlers
  base::DictValue BuildDownloadsSnapshot(Profile* profile);
  download::DownloadItem* FindDownloadFromArgs(Profile* profile,
                                               const base::ListValue& args);
  void HandleDownloadsList(const base::ListValue& args);
  void HandleDownloadsOpen(const base::ListValue& args);
  void HandleDownloadsReveal(const base::ListValue& args);
  void HandleDownloadsPause(const base::ListValue& args);
  void HandleDownloadsResume(const base::ListValue& args);
  void HandleDownloadsCancel(const base::ListValue& args);
  void HandleDownloadsRemove(const base::ListValue& args);
  void HandleDownloadsClearCompleted(const base::ListValue& args);
  void HandleDownloadsDeleteFile(const base::ListValue& args);
  void HandleDownloadsRemoveMissing(const base::ListValue& args);
  void HandleDownloadsStartDrag(const base::ListValue& args);
  void HandleDownloadsContextMenu(const base::ListValue& args);

  // Library handlers (Spaces overview + Bookmarks)
  base::DictValue BuildLibrarySpacesSnapshot(Profile* profile);
  void HandleLibraryListSpaces(const base::ListValue& args);
  void HandleLibrarySwitchSpace(const base::ListValue& args);
  void HandleLibraryActivateTab(const base::ListValue& args);
  void HandleLibraryActivatePin(const base::ListValue& args);
  void HandleLibraryCreateProfile(const base::ListValue& args);
  void HandleLibraryReorderSpaces(const base::ListValue& args);
  void HandleLibraryBeginDraftSpace(const base::ListValue& args);
  void HandleLibraryUpdateDraftSpace(const base::ListValue& args);
  void HandleLibraryCommitDraftSpace(const base::ListValue& args);
  void HandleLibraryCancelDraftSpace(const base::ListValue& args);
  void HandleLibraryMoveTabToSpace(const base::ListValue& args);
  void HandleLibraryCloseTab(const base::ListValue& args);
  void HandleLibraryPeekUrl(const base::ListValue& args);
  void HandleLibraryOpenUrlInSpace(const base::ListValue& args);
  void HandleLibraryClose(const base::ListValue& args);
  void HandleLibrarySetLayoutMode(const base::ListValue& args);
  void HandleLibrarySwipe(const base::ListValue& args);
  void HandleLibraryRestoreArchivedTab(const base::ListValue& args);
  void HandleLibraryRestoreAllArchivedTabs(const base::ListValue& args);
  void HandleLibraryClearArchivedTabs(const base::ListValue& args);
  void HandleLibraryDismissArchivedTab(const base::ListValue& args);
  void HandleLibraryCreatePinFolder(const base::ListValue& args);
  void HandleLibraryRenamePinFolder(const base::ListValue& args);
  void HandleLibraryDeletePinFolder(const base::ListValue& args);
  void HandleLibraryTogglePinFolder(const base::ListValue& args);
  void HandleLibraryMovePinNode(const base::ListValue& args);
  void FireWheelPhase(const base::DictValue& dict);
  void FireLibraryShow(const std::string& tab);
  base::DictValue BuildBookmarksSnapshot(Profile* profile,
                                         std::string_view query);
  void HandleBookmarksList(const base::ListValue& args);
  void HandleBookmarksOpen(const base::ListValue& args);
  void HandleBookmarksRemove(const base::ListValue& args);

  const bool allow_theme_writes_;
  const bool allow_settings_writes_;
  const bool allow_agent_writes_;
  const bool allow_welcome_writes_;
  const bool welcome_gated_;
  const bool allow_extensions_writes_;
  const bool allow_history_writes_;
  const bool allow_downloads_writes_;
  const bool allow_library_writes_;
  const bool allow_about_access_;
  const bool allow_start_writes_;

  base::CancelableTaskTracker history_query_tracker_;
  base::CancelableTaskTracker routing_query_tracker_;
  PrefChangeRegistrar pref_registrar_;
  base::ScopedObservation<ThemeService, ThemeServiceObserver>
      theme_observation_{this};
  base::ScopedObservation<ass_agent::AssAgentService,
                          ass_agent::AssAgentService::Observer>
      agent_observation_{this};
  base::ScopedObservation<history::HistoryService,
                          history::HistoryServiceObserver>
      history_observation_{this};
  std::unique_ptr<download::AllDownloadItemNotifier> download_notifier_;
  std::vector<std::unique_ptr<ClearDataObserver>> clear_data_observers_;
  enum class SelectFileKind {
    kNone,
    kDownloadDir,
    kImportHtml,
    kImportPasswordsCsv,
  };
  scoped_refptr<ui::SelectFileDialog> select_file_dialog_;
  SelectFileKind select_file_kind_ = SelectFileKind::kNone;
  std::string pending_download_dir_callback_;
  std::string pending_import_html_callback_;
  std::string pending_import_csv_callback_;
  struct PendingCsvPasswordImport {
    PendingCsvPasswordImport();
    PendingCsvPasswordImport(PendingCsvPasswordImport&&);
    PendingCsvPasswordImport& operator=(PendingCsvPasswordImport&&);
    ~PendingCsvPasswordImport();
    std::string callback_id;
    std::vector<CsvPasswordEntry> entries;
    int invalid_rows = 0;
  };
  std::optional<PendingCsvPasswordImport> pending_csv_password_import_;
  std::vector<std::string> pending_password_callbacks_;
  struct PendingPasswordRemoval {
    std::string callback_id;
    std::string signon_realm;
    std::string username;
    bool blocked_by_user = false;
  };
  std::optional<PendingPasswordRemoval> pending_password_removal_;
  struct PendingPasswordReveal {
    std::string callback_id;
    std::string signon_realm;
    std::string username;
    bool blocked_by_user = false;
  };
  std::vector<PendingPasswordReveal> pending_password_reveals_;
  base::WeakPtrFactory<AssWebUIMessageHandler> weak_factory_{this};
};

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_PAGES_HANDLER_H_
