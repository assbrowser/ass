// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pages_handler.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/i18n/time_formatting.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/rand_util.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_webui/ass_importer.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ass_webui/ass_drag_mac.h"
#include "chrome/browser/ass_webui/ass_menu_mac.h"
#endif
#include "chrome/browser/ass_webui/ass_pq_throttle.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_pq_updater.h"
#include "chrome/browser/ass_webui/ass_sync_service.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/browsing_data/chrome_browsing_data_remover_constants.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/password_manager/factories/profile_password_store_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/shell_integration.h"
#include "chrome/common/pref_names.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "components/autofill/core/common/autofill_prefs.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/bookmarks/browser/bookmark_utils.h"
#include "components/bookmarks/common/bookmark_metrics.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/download/public/common/download_interrupt_reasons.h"
#include "components/download/public/common/download_item.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/common/pref_names.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/language/core/browser/pref_names.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/password_manager/core/common/password_manager_pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/spellcheck/browser/pref_names.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/browsing_data_filter_builder.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/host_zoom_map.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/url_constants.h"
#include "extensions/browser/disable_reason.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registrar.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/manifest_v2_handler.h"
#include "extensions/browser/uninstall_reason.h"
#include "extensions/common/extension.h"
#include "extensions/common/manifest.h"
#include "extensions/common/manifest_handlers/manifest_url_handlers.h"
#include "net/dns/public/dns_over_https_config.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/shell_dialogs/select_file_policy.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

const base::DictValue *FindPagesPinTreeNodeById(const base::ListValue &nodes,
                                                std::string_view id) {
  for (const base::Value &v : nodes) {
    const base::DictValue *d = v.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *nid = d->FindString("id");
    if (nid && *nid == id) {
      return d;
    }
    if (const base::ListValue *children = d->FindList("children")) {
      if (const base::DictValue *hit =
              FindPagesPinTreeNodeById(*children, id)) {
        return hit;
      }
    }
  }
  return nullptr;
}

void ReconcileCustomEngineBang(Profile *profile,
                               std::string_view raw_query,
                               base::DictValue *out) {
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!out || !prefs || !prefs->FindPreference(kPrefSearchCustomEngines) ||
      prefs->GetList(kPrefSearchCustomEngines).empty() ||
      ResolveBangWithRust(raw_query).has_value()) {
    return;
  }
  std::string_view trimmed =
      base::TrimWhitespaceASCII(raw_query, base::TRIM_ALL);
  if (!trimmed.starts_with('@')) {
    return;
  }
  const size_t ws = trimmed.find_first_of(" \t\r\n");
  if (ws == std::string_view::npos || ws < 2 ||
      base::TrimWhitespaceASCII(trimmed.substr(ws + 1), base::TRIM_ALL)
          .empty()) {
    out->Remove("bang");
    return;
  }
  const std::string_view token = trimmed.substr(0, ws);
  for (const base::Value &entry : prefs->GetList(kPrefSearchCustomEngines)) {
    const base::DictValue *d = entry.GetIfDict();
    const std::string *kw_raw = d ? d->FindString("keyword") : nullptr;
    const std::string *url_raw = d ? d->FindString("url") : nullptr;
    if (!d || !d->FindBool("enabled").value_or(true) || !kw_raw || !url_raw ||
        url_raw->find("%s") == std::string::npos) {
      continue;
    }
    std::string kw(base::TrimWhitespaceASCII(*kw_raw, base::TRIM_ALL));
    if (!kw.empty() && !kw.starts_with('@')) {
      kw.insert(kw.begin(), '@');
    }
    if (kw.empty() || !base::EqualsCaseInsensitiveASCII(token, kw)) {
      continue;
    }
    GURL tmpl_url(base::TrimWhitespaceASCII(*url_raw, base::TRIM_ALL));
    if (!tmpl_url.is_valid() || !tmpl_url.SchemeIsHTTPOrHTTPS() ||
        !tmpl_url.has_host() || tmpl_url.has_username() ||
        tmpl_url.has_password()) {
      continue;
    }
    GURL resolved = ResolveNavigationUrl(trimmed, profile);
    if (resolved.is_valid() && resolved.SchemeIsHTTPOrHTTPS() &&
        resolved.host() == tmpl_url.host() &&
        resolved.EffectiveIntPort() == tmpl_url.EffectiveIntPort()) {
      base::DictValue bang;
      bang.Set("url", resolved.spec());
      bang.Set("query", std::string(trimmed));
      out->Set("bang", std::move(bang));
      return;
    }
  }
  out->Remove("bang");
}

// A Space's start page art as ass.getStartPrefs, ass.setArtPrefs and
// 'ass-start-prefs-changed' carry it. The photo is up to 750,000 characters,
// so it goes out only while it is the art, or when the page asked for it;
// `has_photo` says one is kept.
void SetStartArtFields(const base::DictValue &art, bool with_photo,
                       base::DictValue *out) {
  const std::string *st = art.FindString("style");
  out->Set("art_style", st ? *st : "mark");
  const std::string *mo = art.FindString("motion");
  out->Set("art_motion", mo ? *mo : "gentle");
  if (const base::DictValue *ig = art.FindDict("imageGrid")) {
    out->Set("image_grid", ig->Clone());
  }
  const std::string *photo = art.FindString("imageDataUrl");
  out->Set("has_photo", photo != nullptr);
  if (photo && (with_photo || (st && *st == "custom-photo"))) {
    out->Set("image_data_url", *photo);
  }
}

// The Spaces as a list of names shows them: without their start page photos.
base::ListValue LoadSpacesListWithoutPhotos(const PrefService *prefs) {
  base::ListValue spaces = LoadSpacesList(prefs);
  for (base::Value &item : spaces) {
    if (base::DictValue *sp = item.GetIfDict()) {
      if (base::DictValue *art = sp->FindDict("startArt")) {
        art->Remove("imageDataUrl");
      }
    }
  }
  return spaces;
}

// Keeps a Space's start page photo, or drops it when `url` is null. The
// caller has checked `url` with IsValidStartPhotoDataUrl.
bool StoreSpaceStartPhoto(PrefService *prefs, const std::string &space_id,
                          const std::string *url) {
  base::DictValue art = ResolveSpaceStartArt(prefs, space_id);
  if (url) {
    art.Set("imageDataUrl", *url);
  } else {
    art.Remove("imageDataUrl");
  }
  if (space_id == kDraftSpaceId && HasDraftSpace(prefs)) {
    return UpdateDraftSpaceStartArt(prefs, art);
  }
  base::ListValue spaces = LoadSpacesList(prefs);
  for (base::Value &item : spaces) {
    base::DictValue *sp = item.GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (sid && *sid == space_id) {
      sp->Set("startArt", SanitizeStartArtDict(art));
      SaveSpacesList(prefs, spaces);
      return true;
    }
  }
  return false;
}

// The Library's new Space form names the art by style and motion alone. The
// picture the draft already keeps, its dots and its photo, stays unless the
// form sends that field itself; a null there still removes it.
void KeepDraftPicture(const PrefService *prefs, base::DictValue *patch) {
  base::DictValue *art = patch->FindDict("startArt");
  if (!art || !HasDraftSpace(prefs)) {
    return;
  }
  const base::DictValue kept = ResolveSpaceStartArt(prefs, kDraftSpaceId);
  if (!art->Find("imageGrid")) {
    if (const base::DictValue *grid = kept.FindDict("imageGrid")) {
      art->Set("imageGrid", grid->Clone());
    }
  }
  if (!art->Find("imageDataUrl")) {
    if (const std::string *photo = kept.FindString("imageDataUrl")) {
      art->Set("imageDataUrl", *photo);
    }
  }
}

} // namespace

class AssWebUIMessageHandler::ClearDataObserver final
    : public content::BrowsingDataRemover::Observer {
public:
  ClearDataObserver(
      content::BrowsingDataRemover *remover, std::string callback_id,
      base::OnceCallback<void(ClearDataObserver *, std::string, uint64_t)>
          on_done)
      : callback_id_(std::move(callback_id)), on_done_(std::move(on_done)) {
    observation_.Observe(remover);
  }
  ~ClearDataObserver() override = default;

  void OnBrowsingDataRemoverDone(uint64_t failed_data_types) override {
    observation_.Reset();
    if (on_done_) {
      std::move(on_done_).Run(this, std::move(callback_id_), failed_data_types);
    }
  }

private:
  std::string callback_id_;
  base::OnceCallback<void(ClearDataObserver *, std::string, uint64_t)> on_done_;
  base::ScopedObservation<content::BrowsingDataRemover,
                          content::BrowsingDataRemover::Observer>
      observation_{this};
};

AssWebUIMessageHandler::AssWebUIMessageHandler(
    bool allow_theme_writes, bool allow_settings_writes,
    bool allow_agent_writes, bool allow_welcome_writes, bool welcome_gated,
    bool allow_extensions_writes, bool allow_history_writes,
    bool allow_downloads_writes, bool allow_library_writes,
    bool allow_about_access, bool allow_start_writes)
    : allow_theme_writes_(allow_theme_writes),
      allow_settings_writes_(allow_settings_writes),
      allow_agent_writes_(allow_agent_writes),
      allow_welcome_writes_(allow_welcome_writes),
      welcome_gated_(welcome_gated),
      allow_extensions_writes_(allow_extensions_writes || allow_library_writes),
      allow_history_writes_(allow_history_writes || allow_library_writes),
      allow_downloads_writes_(allow_downloads_writes || allow_library_writes),
      allow_library_writes_(allow_library_writes),
      allow_about_access_(allow_about_access),
      allow_start_writes_(allow_start_writes) {}

AssWebUIMessageHandler::~AssWebUIMessageHandler() {
  if (select_file_dialog_) {
    select_file_dialog_->ListenerDestroyed();
    select_file_dialog_.reset();
  }
  UnregisterLiveWebUIListener(this);
}

void AssWebUIMessageHandler::RegisterMessages() {
  web_ui()->RegisterMessageCallback(
      "ass.getTheme",
      base::BindRepeating(&AssWebUIMessageHandler::HandleGetTheme,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "ass.openCommandBar",
      base::BindRepeating(&AssWebUIMessageHandler::HandleOpenCommandBar,
                          base::Unretained(this)));
  web_ui()->RegisterMessageCallback(
      "ass.closeSelf",
      base::BindRepeating(&AssWebUIMessageHandler::HandleCloseSelf,
                          base::Unretained(this)));
  if (allow_start_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.start.navigate",
        base::BindRepeating(&AssWebUIMessageHandler::HandleStartNavigate,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.start.query",
        base::BindRepeating(&AssWebUIMessageHandler::HandleStartQuery,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.start.activateTab",
        base::BindRepeating(&AssWebUIMessageHandler::HandleStartActivateTab,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.start.selectSpace",
        base::BindRepeating(&AssWebUIMessageHandler::HandleStartSelectSpace,
                            base::Unretained(this)));
  }
  if (allow_start_writes_ || allow_settings_writes_ || allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.start.openPage",
        base::BindRepeating(&AssWebUIMessageHandler::HandleStartOpenPage,
                            base::Unretained(this)));
  }
  if (allow_start_writes_ || allow_settings_writes_ || allow_theme_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.getStartPrefs",
        base::BindRepeating(&AssWebUIMessageHandler::HandleGetStartPrefs,
                            base::Unretained(this)));
  }
  if (allow_theme_writes_ || welcome_gated_) {
    web_ui()->RegisterMessageCallback(
        "ass.setArtPrefs",
        base::BindRepeating(&AssWebUIMessageHandler::HandleSetArtPrefs,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.setTheme",
        base::BindRepeating(&AssWebUIMessageHandler::HandleSetTheme,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.resetTheme",
        base::BindRepeating(&AssWebUIMessageHandler::HandleResetTheme,
                            base::Unretained(this)));
  }
  if (allow_settings_writes_ || allow_agent_writes_ || welcome_gated_) {
    web_ui()->RegisterMessageCallback(
        "ass.getSettings",
        base::BindRepeating(&AssWebUIMessageHandler::HandleGetSettings,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.setSettings",
        base::BindRepeating(&AssWebUIMessageHandler::HandleSetSettings,
                            base::Unretained(this)));
    if (allow_settings_writes_ && !welcome_gated_) {
      web_ui()->RegisterMessageCallback(
          "ass.sync.now",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncNow,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.sync.createLocalPair",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncCreateLocalPair,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.sync.importLocalPair",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncImportLocalPair,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.sync.pqPairStart",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncPqPairStart,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.sync.pqPairRespond",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncPqPairRespond,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.sync.pqPairFinish",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSyncPqPairFinish,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.check",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterCheck,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.stage",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterStage,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.apply",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterApply,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.setFeedUrl",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterSetFeedUrl,
                              base::Unretained(this)));
    }
    if (allow_agent_writes_) {
      web_ui()->RegisterMessageCallback(
          "ass.stopAllAgents",
          base::BindRepeating(&AssWebUIMessageHandler::HandleStopAllAgents,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.setAgentCapabilities",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleSetAgentCapabilities,
              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.setAgentPaused",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSetAgentPaused,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.setAllAgentsPaused",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSetAllAgentsPaused,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.setSpaceAllowAgents",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleSetSpaceAllowAgents,
              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.openAgentSpace",
          base::BindRepeating(&AssWebUIMessageHandler::HandleOpenAgentSpace,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.getAgentAuditLog",
          base::BindRepeating(&AssWebUIMessageHandler::HandleGetAgentAuditLog,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.listAgentReplays",
          base::BindRepeating(&AssWebUIMessageHandler::HandleListAgentReplays,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.saveAgentReplay",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSaveAgentReplay,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.deleteAgentReplay",
          base::BindRepeating(&AssWebUIMessageHandler::HandleDeleteAgentReplay,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.runAgentReplay",
          base::BindRepeating(&AssWebUIMessageHandler::HandleRunAgentReplay,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.getAgentCliStatus",
          base::BindRepeating(&AssWebUIMessageHandler::HandleGetAgentCliStatus,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.installAgentCli",
          base::BindRepeating(&AssWebUIMessageHandler::HandleInstallAgentCli,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.configureAgentClient",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleConfigureAgentClient,
              base::Unretained(this)));
    }
  }
  if (allow_settings_writes_ || welcome_gated_) {
    web_ui()->RegisterMessageCallback(
        "ass.importBrowser",
        base::BindRepeating(&AssWebUIMessageHandler::HandleImportBrowser,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.import.listProfiles",
        base::BindRepeating(&AssWebUIMessageHandler::HandleImportListProfiles,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.getInstalledBrowsers",
        base::BindRepeating(&AssWebUIMessageHandler::HandleGetInstalledBrowsers,
                            base::Unretained(this)));
  }
  if (allow_settings_writes_) {
    if (!welcome_gated_) {
      web_ui()->RegisterMessageCallback(
          "ass.exportBundle",
          base::BindRepeating(&AssWebUIMessageHandler::HandleExportBundle,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.clearBrowsingData",
          base::BindRepeating(&AssWebUIMessageHandler::HandleClearBrowsingData,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.setDefaultBrowser",
          base::BindRepeating(&AssWebUIMessageHandler::HandleSetDefaultBrowser,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.chooseDownloadDir",
          base::BindRepeating(&AssWebUIMessageHandler::HandleChooseDownloadDir,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.getStorageUsage",
          base::BindRepeating(&AssWebUIMessageHandler::HandleGetStorageUsage,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.clearSiteDataForHost",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleClearSiteDataForHost,
              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.getPermissionExceptions",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleGetPermissionExceptions,
              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.removePermissionException",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleRemovePermissionException,
              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.openNativePage",
          base::BindRepeating(&AssWebUIMessageHandler::HandleOpenNativePage,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.passwords.list",
          base::BindRepeating(&AssWebUIMessageHandler::HandlePasswordsList,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.passwords.reveal",
          base::BindRepeating(&AssWebUIMessageHandler::HandlePasswordsReveal,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.passwords.add",
          base::BindRepeating(&AssWebUIMessageHandler::HandlePasswordsAdd,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.passwords.remove",
          base::BindRepeating(&AssWebUIMessageHandler::HandlePasswordsRemove,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.profiles.openNewWindow",
          base::BindRepeating(
              &AssWebUIMessageHandler::HandleOpenNewProfileWindow,
              base::Unretained(this)));
    }
  }
  if (allow_welcome_writes_ || welcome_gated_) {
    web_ui()->RegisterMessageCallback(
        "ass.finishWelcome",
        base::BindRepeating(&AssWebUIMessageHandler::HandleFinishWelcome,
                            base::Unretained(this)));
  }
  if (allow_extensions_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.extensions.list",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionsList,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.extensions.setEnabled",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionSetEnabled,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.extensions.setPinned",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionSetPinned,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.extensions.uninstall",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionUninstall,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.extensions.openStore",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionOpenStore,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.extensions.setAllowMv2",
        base::BindRepeating(&AssWebUIMessageHandler::HandleExtensionSetAllowMv2,
                            base::Unretained(this)));
  }
  if (allow_history_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.history.query",
        base::BindRepeating(&AssWebUIMessageHandler::HandleHistoryQuery,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.history.open",
        base::BindRepeating(&AssWebUIMessageHandler::HandleHistoryOpen,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.history.deleteItem",
        base::BindRepeating(&AssWebUIMessageHandler::HandleHistoryDeleteItem,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.history.clearAll",
        base::BindRepeating(&AssWebUIMessageHandler::HandleHistoryClearAll,
                            base::Unretained(this)));
  }
  if (allow_downloads_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.downloads.list",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsList,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.open",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsOpen,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.reveal",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsReveal,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.pause",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsPause,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.resume",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsResume,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.cancel",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsCancel,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.remove",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsRemove,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.clearCompleted",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleDownloadsClearCompleted,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.startDrag",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsStartDrag,
                            base::Unretained(this)));
  }
  if (allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.library.listSpaces",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryListSpaces,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.switchSpace",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibrarySwitchSpace,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.activateTab",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryActivateTab,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.activatePin",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryActivatePin,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.createProfile",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryCreateProfile,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.reorderSpaces",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryReorderSpaces,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.beginDraftSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryBeginDraftSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.updateDraftSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryUpdateDraftSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.commitDraftSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryCommitDraftSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.cancelDraftSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryCancelDraftSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.moveTabToSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryMoveTabToSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.closeTab",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryCloseTab,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.peekUrl",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryPeekUrl,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.openUrlInSpace",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryOpenUrlInSpace,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.close",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryClose,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.setLayoutMode",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibrarySetLayoutMode,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.swipe",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibrarySwipe,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.restoreArchivedTab",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryRestoreArchivedTab,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.restoreAllArchivedTabs",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryRestoreAllArchivedTabs,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.clearArchivedTabs",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryClearArchivedTabs,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.dismissArchivedTab",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryDismissArchivedTab,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.createPinFolder",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryCreatePinFolder,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.renamePinFolder",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryRenamePinFolder,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.deletePinFolder",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryDeletePinFolder,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.togglePinFolder",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleLibraryTogglePinFolder,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.library.movePinNode",
        base::BindRepeating(&AssWebUIMessageHandler::HandleLibraryMovePinNode,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.bookmarks.list",
        base::BindRepeating(&AssWebUIMessageHandler::HandleBookmarksList,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.bookmarks.open",
        base::BindRepeating(&AssWebUIMessageHandler::HandleBookmarksOpen,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.bookmarks.remove",
        base::BindRepeating(&AssWebUIMessageHandler::HandleBookmarksRemove,
                            base::Unretained(this)));
  }
  web_ui()->RegisterMessageCallback(
      "ass.getAboutInfo",
      base::BindRepeating(&AssWebUIMessageHandler::HandleGetAboutInfo,
                          base::Unretained(this)));
  if (allow_about_access_) {
    web_ui()->RegisterMessageCallback(
        "ass.about.openSettings",
        base::BindRepeating(&AssWebUIMessageHandler::HandleAboutOpenSettings,
                            base::Unretained(this)));
    if (!welcome_gated_) {
      web_ui()->RegisterMessageCallback(
          "ass.updater.check",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterCheck,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.stage",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterStage,
                              base::Unretained(this)));
      web_ui()->RegisterMessageCallback(
          "ass.updater.apply",
          base::BindRepeating(&AssWebUIMessageHandler::HandleUpdaterApply,
                              base::Unretained(this)));
    }
  }
}

void AssWebUIMessageHandler::OnJavascriptAllowed() {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile) {
    return;
  }
  if (ThemeService *theme_service =
          ThemeServiceFactory::GetForProfile(profile)) {
    theme_observation_.Observe(theme_service);
  }
  if (auto *agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent_observation_.Observe(agent);
  }
  if (allow_history_writes_ && !profile->IsOffTheRecord()) {
    if (history::HistoryService *hs = HistoryServiceFactory::GetForProfile(
            profile, ServiceAccessType::EXPLICIT_ACCESS)) {
      history_observation_.Observe(hs);
    }
  }
  if (allow_downloads_writes_) {
    if (content::DownloadManager *dm = profile->GetDownloadManager()) {
      download_notifier_ =
          std::make_unique<download::AllDownloadItemNotifier>(dm, this);
    }
  }
  if (allow_library_writes_) {
    if (content::WebContents *wc =
            web_ui() ? web_ui()->GetWebContents() : nullptr) {
      if (auto *binding = static_cast<ChromeBindingUserData *>(
              wc->GetUserData(kChromeBindingUserDataKey))) {
        binding->wheel_phase_cb =
            base::BindRepeating(&AssWebUIMessageHandler::FireWheelPhase,
                                weak_factory_.GetWeakPtr());
        binding->library_show_cb =
            base::BindRepeating(&AssWebUIMessageHandler::FireLibraryShow,
                                weak_factory_.GetWeakPtr());
      }
    }
  }
  if (PrefService *prefs = profile->GetPrefs()) {
    pref_registrar_.Init(prefs);
    base::RepeatingClosure on_theme = base::BindRepeating(
        [](base::WeakPtr<AssWebUIMessageHandler> self) {
          if (!self) {
            return;
          }
          self->PushThemeUpdate();
          if (self->allow_library_writes_) {
            self->PushSpacesChanged();
          }
        },
        weak_factory_.GetWeakPtr());
    for (const char *key :
         {kPrefThemeInk, kPrefThemeGround, kPrefThemeArtInk, kPrefThemeButton,
          kPrefPrivateThemeInk, kPrefPrivateThemeGround,
          kPrefPrivateThemeArtInk, kPrefPrivateThemeButton, kPrefThemePattern,
          kPrefThemeShape, kPrefThemeDensity, kPrefThemeRadius}) {
      if (prefs->FindPreference(key)) {
        pref_registrar_.Add(key, on_theme);
      }
    }
    base::RepeatingClosure on_start_pref =
        base::BindRepeating(&AssWebUIMessageHandler::PushStartPrefsUpdate,
                            weak_factory_.GetWeakPtr());
    for (const char *key : {kPrefStartShowClock, kPrefStartShowShortcuts}) {
      if (prefs->FindPreference(key)) {
        pref_registrar_.Add(key, on_start_pref);
      }
    }
    base::RepeatingClosure on_space_change = base::BindRepeating(
        [](base::WeakPtr<AssWebUIMessageHandler> self) {
          if (self) {
            self->PushThemeUpdate();
            self->PushStartPrefsUpdate();
            self->PushSpacesChanged();
            self->PushHistoryChanged();
          }
        },
        weak_factory_.GetWeakPtr());
    for (const char *key : {kPrefActiveSpace, kPrefSpacesJson}) {
      if (prefs->FindPreference(key)) {
        pref_registrar_.Add(key, on_space_change);
      }
    }
    RegisterLiveWebUIListener(
        this, profile,
        base::BindRepeating(&AssWebUIMessageHandler::PushStartBlend,
                            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&AssWebUIMessageHandler::PushStartPrefsUpdate,
                            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&AssWebUIMessageHandler::PushSpacesChanged,
                            weak_factory_.GetWeakPtr()),
        base::BindRepeating(&AssWebUIMessageHandler::PushThemeUpdate,
                            weak_factory_.GetWeakPtr()));
    if (allow_settings_writes_) {
      base::RepeatingClosure on_settings =
          base::BindRepeating(&AssWebUIMessageHandler::PushSettingsUpdate,
                              weak_factory_.GetWeakPtr());
      for (const char *key : {kPrefGeneralStartup,
                              kPrefGeneralCopyCleanUrl,
                              kPrefGeneralCopyMarkdown,
                              kPrefGeneralReaderFont,
                              kPrefGeneralReaderAutoClean,
                              kPrefGeneralDownloadDragAutoclear,
                              kPrefTabsLayout,
                              kPrefTabsCompactHover,
                              kPrefTabsSidebarWidth,
                              kPrefTabsSidebarSide,
                              kPrefTabsAutoArchive,
                              kPrefTabsSplitEdgeDrag,
                              kPrefTabsDuplicateShield,
                              kPrefTabsSwipeSensitivity,
                              kPrefPrivacyShieldLevel,
                              kPrefPrivacyStripTracking,
                              kPrefPrivacyPrivateStrict,
                              kPrefPerfSleepPolicy,
                              kPrefPerfRamInspector,
                              kPrefAgentScope,
                              kPrefSyncServerUrl,
                              kPrefSyncDeviceName,
                              kPrefSearchEngine,
                              kPrefShortcutSidebar,
                              kPrefShortcutCommandBar,
                              kPrefPeekEnabled}) {
        if (prefs->FindPreference(key)) {
          pref_registrar_.Add(key, on_settings);
        }
      }
    }
  }
}

void AssWebUIMessageHandler::OnJavascriptDisallowed() {
  UnregisterLiveWebUIListener(this);
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey))) {
      binding->wheel_phase_cb.Reset();
      binding->library_show_cb.Reset();
    }
  }
  history_query_tracker_.TryCancelAll();
  clear_data_observers_.clear();
  pref_registrar_.RemoveAll();
  theme_observation_.Reset();
  agent_observation_.Reset();
  history_observation_.Reset();
  download_notifier_.reset();
}

void AssWebUIMessageHandler::OnThemeChanged() { PushThemeUpdate(); }
void AssWebUIMessageHandler::OnAgentAccessChanged(bool enabled) {
  PushSettingsUpdate();
}
void AssWebUIMessageHandler::OnAgentTabsChanged() { PushSettingsUpdate(); }
void AssWebUIMessageHandler::OnPendingApprovalChanged() {
  PushSettingsUpdate();
}

void AssWebUIMessageHandler::OnAgentAuditEvent(const base::DictValue &entry) {
  if (!IsJavascriptAllowed() ||
      !(allow_agent_writes_ || allow_settings_writes_)) {
    return;
  }
  FireWebUIListener("ass-agent-activity", entry);
}

void AssWebUIMessageHandler::OnAgentReplayProgress(
    const base::DictValue &progress) {
  if (!IsJavascriptAllowed() || !allow_agent_writes_) {
    return;
  }
  FireWebUIListener("ass-agent-replay-progress", progress);
}

void AssWebUIMessageHandler::OnURLVisited(
    history::HistoryService *history_service,
    const history::VisitedURLInfo &visited_url_info) {
  PushHistoryChanged();
}

void AssWebUIMessageHandler::OnHistoryDeletions(
    history::HistoryService *history_service,
    const history::DeletionInfo &deletion_info) {
  PushHistoryChanged();
}

void AssWebUIMessageHandler::HistoryServiceBeingDeleted(
    history::HistoryService *history_service) {
  history_observation_.Reset();
}

void AssWebUIMessageHandler::OnManagerGoingDown(
    content::DownloadManager *manager) {
  download_notifier_.reset();
}
void AssWebUIMessageHandler::OnDownloadCreated(content::DownloadManager *,
                                               download::DownloadItem *) {
  PushDownloadsUpdate();
}
void AssWebUIMessageHandler::OnDownloadUpdated(content::DownloadManager *,
                                               download::DownloadItem *) {
  PushDownloadsUpdate();
}
void AssWebUIMessageHandler::OnDownloadOpened(content::DownloadManager *,
                                              download::DownloadItem *) {
  PushDownloadsUpdate();
}
void AssWebUIMessageHandler::OnDownloadRemoved(content::DownloadManager *,
                                               download::DownloadItem *) {
  PushDownloadsUpdate();
}

bool AssWebUIMessageHandler::IsWelcomeLocked(Profile *profile) const {
  return welcome_gated_ && profile && profile->GetPrefs() &&
         profile->GetPrefs()->GetBoolean(kPrefWelcomeCompleted);
}

BrowserWindowInterface *AssWebUIMessageHandler::ResolveOwningBrowser() {
  return ResolveOwningBrowserForWebContents(
      Profile::FromWebUI(web_ui()),
      web_ui() ? web_ui()->GetWebContents() : nullptr);
}

void AssWebUIMessageHandler::DismissIfModal() {
  DismissModalIfBound(web_ui() ? web_ui()->GetWebContents() : nullptr);
}

void AssWebUIMessageHandler::OpenUrlInOwningBrowser(const GURL &target,
                                                    bool new_tab) {
  content::WebContents *modal_wc =
      web_ui() ? web_ui()->GetWebContents() : nullptr;
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!profile || !b) {
    return;
  }
  const bool is_private = profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";

  if (!is_private && new_tab && ActivateExistingSpaceTab(b, target)) {
    DismissModalIfBound(modal_wc);
    return;
  }

  TabStripModel *model = b->GetTabStripModel();
  if (!is_private && model && !new_tab) {
    if (content::WebContents *active = model->GetActiveWebContents();
        active && IsAssBlankStartUrl(active->GetVisibleURL())) {
      MoveOrAssignTabToSpace(b, model->active_index(), active_space, &target,
                             /*switch_space=*/false);
      DismissModalIfBound(modal_wc);
      return;
    }
  }

  bool reuse_blank = false;
  if (!is_private && model && new_tab) {
    if (content::WebContents *active = model->GetActiveWebContents();
        active && IsAssBlankStartUrl(active->GetVisibleURL())) {
      MoveOrAssignTabToSpace(b, model->active_index(), active_space, &target,
                             /*switch_space=*/false);
      DismissModalIfBound(modal_wc);
      return;
    }
  } else if (is_private && model) {
    if (content::WebContents *active = model->GetActiveWebContents();
        active && IsAssBlankStartUrl(active->GetVisibleURL())) {
      reuse_blank = true;
    }
  }

  NavigateParams params(b, target, ui::PAGE_TRANSITION_AUTO_BOOKMARK);
  params.disposition = (new_tab && !reuse_blank)
                           ? WindowOpenDisposition::kNewForegroundTab
                           : WindowOpenDisposition::kCurrentTab;
  Navigate(&params);
  if (!is_private && model) {
    if (content::WebContents *cur = model->GetActiveWebContents()) {
      SetTabSpace(cur, active_space);
    }
  }
  DismissModalIfBound(modal_wc);
}

void AssWebUIMessageHandler::HandleCloseSelf(const base::ListValue &args) {
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  Profile *profile = Profile::FromWebUI(web_ui());
  if (wc && profile) {
    if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
      if (BrowserWindowInterface *b = collection->FindBrowserWithTab(wc)) {
        if (TabStripModel *model = b->GetTabStripModel()) {
          int idx = model->GetIndexOfWebContents(wc);
          if (idx != TabStripModel::kNoTab) {
            if (model->count() <= 1) {
              if (IsAssBlankStartUrl(wc->GetVisibleURL()) &&
                  !wc->GetController().CanGoBack()) {
                return;
              }
              const std::string space_id = GetOrAssignTabSpace(wc, "personal");
              NavigateParams params(b, GURL("chrome://newtab/"),
                                    ui::PAGE_TRANSITION_TYPED);
              params.disposition = WindowOpenDisposition::kNewForegroundTab;
              Navigate(&params);
              if (!profile->IsOffTheRecord()) {
                if (content::WebContents *created =
                        model->GetActiveWebContents()) {
                  SetTabSpace(created, space_id);
                }
              }
              idx = model->GetIndexOfWebContents(wc);
              if (idx == TabStripModel::kNoTab) {
                return;
              }
            }
            model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_USER_GESTURE);
            return;
          }
        }
      }
    }
  }
  DismissModalIfBound(wc);
}

void AssWebUIMessageHandler::HandleStartNavigate(const base::ListValue &args) {
  if (!allow_start_writes_ || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw = args[0].GetDict().FindString("input");
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(false);
  if (!raw) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  GURL target = ResolveNavigationUrl(*raw, profile);
  if (!target.is_valid()) {
    return;
  }
  // Never let a regular tab navigate into internal native chrome widget hosts.
  if (target.SchemeIs(content::kChromeUIScheme) &&
      (target.host() == kChromeChromeHost || target.host() == kChromeCmdkHost ||
       target.host() == kChromePopoverHost)) {
    return;
  }
  if (target.SchemeIs(kAssScheme) &&
      (target.host() == "chrome" || target.host() == "cmdk" ||
       target.host() == "popover")) {
    return;
  }
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!b) {
    return;
  }
  const bool is_private = profile && profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && profile && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";

  if (!new_tab && wc && b->GetTabStripModel()) {
    const int idx = b->GetTabStripModel()->GetIndexOfWebContents(wc);
    if (idx != TabStripModel::kNoTab && !is_private) {
      MoveOrAssignTabToSpace(b, idx, active_space, &target,
                             /*switch_space=*/false);
      return;
    }
  }
  NavigateParams params(b, target, ui::PAGE_TRANSITION_TYPED);
  params.source_contents = wc;
  params.disposition = new_tab ? WindowOpenDisposition::kNewForegroundTab
                               : WindowOpenDisposition::kCurrentTab;
  Navigate(&params);
}

void AssWebUIMessageHandler::HandleStartOpenPage(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *page = args[0].GetDict().FindString("page");
  if (!page) {
    return;
  }
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!b) {
    return;
  }
  if (*page == "settings" || *page == "theme" || *page == "agents" ||
      *page == "welcome" || *page == "extensions" || *page == "history" ||
      *page == "downloads" || *page == "library" || *page == "about") {
    OpenOrFocusAssPage(b, *page);
  }
}

void AssWebUIMessageHandler::HandleStartActivateTab(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0) {
    return;
  }
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (b && b->GetTabStripModel() && *idx < b->GetTabStripModel()->count()) {
    b->GetTabStripModel()->ActivateTabAt(*idx);
  }
}

void AssWebUIMessageHandler::HandleStartSelectSpace(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id) {
    return;
  }
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    SwitchBrowserToSpace(b, *id);
  }
}

void AssWebUIMessageHandler::HandleStartQuery(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  std::string raw_query;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *q = args[1].GetDict().FindString("query")) {
      raw_query = std::string(base::TrimWhitespaceASCII(*q, base::TRIM_ALL));
    }
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const bool is_private = profile && profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && prefs)
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";

  std::vector<AssSearchCandidate> candidates;
  GatherSearchCandidatesFromBrowser(ResolveOwningBrowser(), profile,
                                    /*include_all_spaces=*/false, active_space,
                                    &candidates);

  std::string engine = prefs ? prefs->GetString(kPrefSearchEngine) : "google";
  if (!IsSupportedSearchEngine(engine)) {
    engine = "google";
  }

  const bool allow_history =
      !prefs || !prefs->FindPreference(kPrefOmniboxHistory) ||
      prefs->GetBoolean(kPrefOmniboxHistory);
  history::HistoryService *hs =
      (profile && !is_private && allow_history)
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;
  if (!hs) {
    base::DictValue out = BuildRankedQueryPayload(
        raw_query, active_space, std::move(candidates), nullptr, 6, 8, 4);
    ReconcileCustomEngineBang(profile, raw_query, &out);
    if (const base::ListValue *tabs = out.FindList("openTabs")) {
      out.Set("tabs", tabs->Clone());
    }
    out.Set("engine", engine);
    out.Set("searchEngine", engine);
    out.Set("spaces", is_private ? base::ListValue()
                                 : LoadSpacesListWithoutPhotos(prefs));
    out.Set("activeSpaceId", active_space);
    out.Set("isPrivate", is_private);
    ResolveJavascriptCallback(base::Value(callback_id),
                              base::Value(std::move(out)));
    return;
  }

  history_query_tracker_.TryCancelAll();
  history::QueryOptions opts;
  opts.max_count = raw_query.empty() ? 48 : 160;
  opts.duplicate_policy = history::QueryOptions::REMOVE_ALL_DUPLICATES;
  hs->QueryHistory(
      base::UTF8ToUTF16(raw_query), opts,
      base::BindOnce(&AssWebUIMessageHandler::OnStartQueryHistoryDone,
                     weak_factory_.GetWeakPtr(), callback_id, raw_query,
                     active_space, engine, std::move(candidates)),
      &history_query_tracker_);
}

void AssWebUIMessageHandler::OnStartQueryHistoryDone(
    std::string callback_id, std::string raw_query, std::string active_space,
    std::string engine, std::vector<AssSearchCandidate> candidates,
    history::QueryResults results) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const bool allow_history =
      !prefs || !prefs->FindPreference(kPrefOmniboxHistory) ||
      prefs->GetBoolean(kPrefOmniboxHistory);
  const std::string active_profile_id =
      (profile && !profile->IsOffTheRecord() && prefs)
          ? ResolveActiveSpaceProfileId(prefs)
          : "personal";
  ProfileHistoryFilter history_filter =
      ProfileHistoryFilter::Build(prefs, active_profile_id);
  base::DictValue out = BuildRankedQueryPayload(
      raw_query, active_space, std::move(candidates),
      allow_history ? &results : nullptr, 6, 8, 4, &history_filter);
  ReconcileCustomEngineBang(profile, raw_query, &out);
  if (const base::ListValue *tabs = out.FindList("openTabs")) {
    out.Set("tabs", tabs->Clone());
  }
  out.Set("engine", engine);
  out.Set("searchEngine", engine);
  out.Set("spaces", LoadSpacesListWithoutPhotos(prefs));
  out.Set("activeSpaceId", active_space);
  out.Set("isPrivate", profile && profile->IsOffTheRecord());
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleGetStartPrefs(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const std::string active_space =
      (prefs && profile && !profile->IsOffTheRecord())
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  // { photo: true } asks for the kept photo whatever the art is: the Theme
  // page makes the dots from it.
  const bool with_photo =
      args.size() > 1 && args[1].is_dict() &&
      args[1].GetDict().FindBool("photo").value_or(false);
  base::DictValue art = ResolveSpaceStartArt(prefs, active_space);
  base::DictValue out;
  out.Set("space_id", active_space);
  SetStartArtFields(art, with_photo, &out);
  out.Set("show_clock", prefs ? prefs->GetBoolean(kPrefStartShowClock) : false);
  out.Set("show_shortcuts",
          prefs ? prefs->GetBoolean(kPrefStartShowShortcuts) : true);
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleSetArtPrefs(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs() || !allow_theme_writes_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  const base::DictValue &d = args[1].GetDict();
  const std::string *target_sp = d.FindString("spaceId");
  std::string space_id =
      (target_sp && !target_sp->empty())
          ? NormalizeSpaceId(*target_sp)
          : NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));

  // The photo goes in first: UpdateSpaceStartArt does not carry it, and a
  // style that needs a photo is refused while none is kept.
  if (const base::Value *photo = d.Find("image_data_url")) {
    if (photo->is_none()) {
      StoreSpaceStartPhoto(prefs, space_id, nullptr);
    } else if (photo->is_string() &&
               IsValidStartPhotoDataUrl(photo->GetString())) {
      StoreSpaceStartPhoto(prefs, space_id, &photo->GetString());
    } else {
      RejectJavascriptCallback(args[0], base::Value("invalid image"));
      return;
    }
  }
  UpdateSpaceStartArt(prefs, space_id, d);
  if (std::optional<bool> c = d.FindBool("show_clock")) {
    prefs->SetBoolean(kPrefStartShowClock, *c);
  }
  if (std::optional<bool> sc = d.FindBool("show_shortcuts")) {
    prefs->SetBoolean(kPrefStartShowShortcuts, *sc);
  }
  NotifyStartPrefsChanged(profile);
  NotifySpacesChanged(profile);

  base::DictValue art = ResolveSpaceStartArt(prefs, space_id);
  base::DictValue out;
  out.Set("space_id", space_id);
  SetStartArtFields(art, false, &out);
  out.Set("show_clock", prefs->GetBoolean(kPrefStartShowClock));
  out.Set("show_shortcuts", prefs->GetBoolean(kPrefStartShowShortcuts));
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleGetTheme(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  base::DictValue dict = AssThemeConfig::FromProfile(profile).ToDict();
  dict.Set("isPrivate", profile && profile->IsOffTheRecord());
  ResolveJavascriptCallback(args[0], base::Value(std::move(dict)));
}

void AssWebUIMessageHandler::HandleSetTheme(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_theme_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  std::optional<AssThemeConfig> parsed =
      AssThemeConfig::FromDict(args[1].GetDict());
  if (!parsed) {
    RejectJavascriptCallback(
        args[0], base::Value("the theme was refused; nothing was changed"));
    return;
  }
  if (profile && profile->IsOffTheRecord()) {
    PrefService *write_prefs = profile->GetOriginalProfile()
                                   ? profile->GetOriginalProfile()->GetPrefs()
                                   : profile->GetPrefs();
    if (write_prefs) {
      write_prefs->SetString(kPrefPrivateThemeInk,
                             parsed->ink_hex.value_or(std::string()));
      write_prefs->SetString(kPrefPrivateThemeGround,
                             parsed->ground_hex.value_or(std::string()));
      write_prefs->SetString(kPrefPrivateThemeArtInk,
                             parsed->art_ink_hex.value_or(std::string()));
      write_prefs->SetString(kPrefPrivateThemeButton,
                             parsed->button_hex.value_or(std::string()));
      write_prefs->SetString(kPrefThemePattern, parsed->pattern);
      write_prefs->SetString(kPrefThemeShape, parsed->shape);
      write_prefs->SetInteger(kPrefThemeDensity, parsed->density);
      write_prefs->SetInteger(kPrefThemeRadius, parsed->radius);
    }
    const AssThemeConfig synced = AssThemeConfig::FromProfile(profile);
    AssWebUIController::SyncThemeService(profile, synced);
    base::DictValue out = synced.ToDict();
    out.Set("isPrivate", true);
    ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
    return;
  }
  if (PrefService *prefs = profile ? profile->GetPrefs() : nullptr) {
    UpdateActiveSpaceThemeColors(prefs, parsed->ink_hex, parsed->ground_hex,
                                 parsed->art_ink_hex, parsed->button_hex);
    prefs->SetString(kPrefThemePattern, parsed->pattern);
    prefs->SetString(kPrefThemeShape, parsed->shape);
    prefs->SetInteger(kPrefThemeDensity, parsed->density);
    prefs->SetInteger(kPrefThemeRadius, parsed->radius);
  }
  AssWebUIController::SyncThemeService(profile, *parsed);
  NotifySpacesChanged(profile);
  base::DictValue out = parsed->ToDict();
  out.Set("isPrivate", false);
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleResetTheme(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_theme_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  if (profile && profile->IsOffTheRecord()) {
    PrefService *write_prefs = profile->GetOriginalProfile()
                                   ? profile->GetOriginalProfile()->GetPrefs()
                                   : profile->GetPrefs();
    if (write_prefs) {
      write_prefs->SetString(kPrefPrivateThemeInk, std::string());
      write_prefs->SetString(kPrefPrivateThemeGround, std::string());
      write_prefs->SetString(kPrefPrivateThemeArtInk, std::string());
      write_prefs->SetString(kPrefPrivateThemeButton, std::string());
    }
    const AssThemeConfig synced = AssThemeConfig::FromProfile(profile);
    AssWebUIController::SyncThemeService(profile, synced);
    base::DictValue out = synced.ToDict();
    out.Set("isPrivate", true);
    ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
    return;
  }
  AssThemeConfig def = AssThemeConfig::Default();
  if (PrefService *prefs = profile ? profile->GetPrefs() : nullptr) {
    UpdateActiveSpaceThemeColors(prefs, std::nullopt, std::nullopt);
    prefs->SetString(kPrefThemeInk, std::string());
    prefs->SetString(kPrefThemeGround, std::string());
    prefs->SetString(kPrefThemeArtInk, std::string());
    prefs->SetString(kPrefThemeButton, std::string());
    prefs->SetString(kPrefThemePattern, def.pattern);
    prefs->SetString(kPrefThemeShape, def.shape);
    prefs->SetInteger(kPrefThemeDensity, def.density);
    prefs->SetInteger(kPrefThemeRadius, def.radius);
  }
  const AssThemeConfig synced = AssThemeConfig::FromProfile(profile);
  AssWebUIController::SyncThemeService(profile, synced);
  NotifySpacesChanged(profile);
  base::DictValue out = synced.ToDict();
  out.Set("isPrivate", false);
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleGetSettings(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSetSettings(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs) {
    RejectJavascriptCallback(args[0], base::Value("profile unavailable"));
    return;
  }
  if (!(allow_settings_writes_ || allow_agent_writes_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }

  const base::DictValue &patch = args[1].GetDict();
  if (allow_agent_writes_) {
    if (std::optional<bool> enabled = patch.FindBool("agent_enabled")) {
      if (auto *agent_service =
              ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
        agent_service->SetEnabled(*enabled);
      }
    }
    if (const std::string *scope = patch.FindString("agent_scope")) {
      if (!IsSupportedAgentScope(*scope)) {
        RejectJavascriptCallback(args[0], base::Value("invalid agent scope"));
        return;
      }
      prefs->SetString(kPrefAgentScope, *scope);
    }
  }
  if (allow_settings_writes_) {
    if (const std::string *startup = patch.FindString("startup_behavior")) {
      if (!IsSupportedStartupBehavior(*startup)) {
        RejectJavascriptCallback(args[0],
                                 base::Value("invalid startup behavior"));
        return;
      }
      prefs->SetString(kPrefGeneralStartup, *startup);
      AssWebUIController::SyncStartupBehaviorPref(prefs);
    }
    if (std::optional<bool> v = patch.FindBool("copy_clean_url")) {
      prefs->SetBoolean(kPrefGeneralCopyCleanUrl, *v);
    }
    if (std::optional<bool> v = patch.FindBool("copy_markdown")) {
      prefs->SetBoolean(kPrefGeneralCopyMarkdown, *v);
    }
    if (const std::string *font = patch.FindString("reader_font")) {
      if (!IsSupportedReaderFont(*font)) {
        RejectJavascriptCallback(args[0], base::Value("invalid reader font"));
        return;
      }
      prefs->SetString(kPrefGeneralReaderFont, *font);
    }
    if (std::optional<bool> v = patch.FindBool("reader_auto_clean")) {
      prefs->SetBoolean(kPrefGeneralReaderAutoClean, *v);
    }
    if (std::optional<bool> v = patch.FindBool("download_drag_autoclear")) {
      prefs->SetBoolean(kPrefGeneralDownloadDragAutoclear, *v);
    }
    if (const std::string *layout = patch.FindString("tab_layout")) {
      if (!IsSupportedTabLayout(*layout)) {
        RejectJavascriptCallback(args[0], base::Value("invalid tab layout"));
        return;
      }
      prefs->SetString(kPrefTabsLayout, *layout);
    }
    if (std::optional<bool> v = patch.FindBool("compact_hover")) {
      prefs->SetBoolean(kPrefTabsCompactHover, *v);
    }
    if (std::optional<int> w = patch.FindInt("sidebar_width")) {
      prefs->SetInteger(kPrefTabsSidebarWidth, std::clamp(*w, 200, 400));
    }
    if (const std::string *side = patch.FindString("sidebar_side")) {
      if (!IsSupportedSidebarSide(*side)) {
        RejectJavascriptCallback(args[0], base::Value("invalid sidebar side"));
        return;
      }
      prefs->SetString(kPrefTabsSidebarSide, *side);
    }
    if (patch.FindString("art_style") || patch.FindString("art_motion")) {
      const std::string active_sp =
          NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
      UpdateSpaceStartArt(prefs, active_sp, patch);
      NotifyStartPrefsChanged(profile);
      NotifySpacesChanged(profile);
    }
    if (std::optional<bool> v = patch.FindBool("start_show_clock")) {
      prefs->SetBoolean(kPrefStartShowClock, *v);
    }
    if (std::optional<bool> v = patch.FindBool("start_show_shortcuts")) {
      prefs->SetBoolean(kPrefStartShowShortcuts, *v);
    }
    if (const std::string *archive = patch.FindString("auto_archive")) {
      if (!IsSupportedAutoArchive(*archive)) {
        RejectJavascriptCallback(args[0], base::Value("invalid auto archive"));
        return;
      }
      prefs->SetString(kPrefTabsAutoArchive,
                       *archive == "never" ? "off" : *archive);
      EnsureAutoArchiveScheduler(profile);
    }
    if (const base::ListValue *atc_rules = patch.FindList("air_traffic_rules")) {
      SaveAirTrafficRules(prefs, *atc_rules);
    }
    if (std::optional<bool> v = patch.FindBool("allow_mv2_extensions")) {
      prefs->SetBoolean(kPrefExtensionsAllowMv2, *v);
      extensions::ManifestV2Handler::SyncMv2StateForContext(profile);
      if (allow_extensions_writes_) {
        FireWebUIListener("ass-extensions-changed",
                          base::Value(BuildExtensionsSnapshot(profile)));
      }
    }
    if (std::optional<bool> v = patch.FindBool("split_edge_drag")) {
      prefs->SetBoolean(kPrefTabsSplitEdgeDrag, *v);
    }
    if (std::optional<bool> v = patch.FindBool("duplicate_shield")) {
      prefs->SetBoolean(kPrefTabsDuplicateShield, *v);
    }
    if (std::optional<double> s = patch.FindDouble("swipe_sensitivity")) {
      prefs->SetDouble(kPrefTabsSwipeSensitivity, std::clamp(*s, 0.45, 1.50));
    }
    if (const std::string *shield = patch.FindString("shield_level")) {
      if (!IsSupportedShieldLevel(*shield)) {
        RejectJavascriptCallback(args[0], base::Value("invalid shield level"));
        return;
      }
      prefs->SetString(kPrefPrivacyShieldLevel, *shield);
    }
    if (std::optional<bool> v = patch.FindBool("strip_tracking_params")) {
      prefs->SetBoolean(kPrefPrivacyStripTracking, *v);
    }
    if (std::optional<bool> v = patch.FindBool("private_strict_shield")) {
      prefs->SetBoolean(kPrefPrivacyPrivateStrict, *v);
    }
    if (std::optional<bool> v = patch.FindBool("strict_pq_mode")) {
      prefs->SetBoolean(kPrefPrivacyStrictPqMode, *v);
    }
    if (const std::string *host = patch.FindString("strict_pq_allowlist_remove")) {
      RemoveHostFromStrictPqAllowlist(prefs, *host);
    }
    if (std::optional<bool> v = patch.FindBool("strict_pq_allowlist_clear");
        v && *v) {
      prefs->SetList(kPrefPrivacyStrictPqAllowlist, base::ListValue());
    }
    if (std::optional<bool> v = patch.FindBool("pq_cnsa2_enabled")) {
      prefs->SetBoolean(kPrefPrivacyCnsa2Enabled, *v);
      prefs->SetString(prefs::kPreferSlowKexAlgorithms, *v ? "cnsa2" : "");
      prefs->SetString(prefs::kPreferSlowCiphers, *v ? "cnsa" : "");
    }
    if (const std::string *dns_mode = patch.FindString("secure_dns_mode")) {
      if (!IsSupportedSecureDnsMode(*dns_mode)) {
        RejectJavascriptCallback(args[0], base::Value("invalid secure DNS mode"));
        return;
      }
      if (PrefService *local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr) {
        if (*dns_mode == "secure") {
          const std::string *tpl_patch =
              patch.FindString("secure_dns_templates");
          std::string effective_tpl =
              tpl_patch
                  ? std::string(
                        base::TrimWhitespaceASCII(*tpl_patch, base::TRIM_ALL))
                  : local_state->GetString(prefs::kDnsOverHttpsTemplates);
          if (effective_tpl.empty()) {
            effective_tpl = "https://cloudflare-dns.com/dns-query";
            local_state->SetString(prefs::kDnsOverHttpsTemplates,
                                   effective_tpl);
          } else if (!net::DnsOverHttpsConfig::FromString(effective_tpl)
                          .has_value()) {
            RejectJavascriptCallback(args[0],
                                     base::Value("invalid DoH template URL"));
            return;
          }
        }
        local_state->SetString(prefs::kDnsOverHttpsMode, *dns_mode);
      }
    }
    if (const std::string *dns_tpl = patch.FindString("secure_dns_templates")) {
      std::string trimmed(base::TrimWhitespaceASCII(*dns_tpl, base::TRIM_ALL));
      if (!trimmed.empty() &&
          !net::DnsOverHttpsConfig::FromString(trimmed).has_value()) {
        RejectJavascriptCallback(args[0],
                                 base::Value("invalid DoH template URL"));
        return;
      }
      if (PrefService *local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr) {
        local_state->SetString(prefs::kDnsOverHttpsTemplates, trimmed);
      }
    }
    if (std::optional<bool> v = patch.FindBool("ech_enabled")) {
      if (PrefService *local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr) {
        if (local_state->FindPreference(prefs::kEncryptedClientHelloEnabled)) {
          local_state->SetBoolean(prefs::kEncryptedClientHelloEnabled, *v);
        }
      }
    }
    if (const std::string *policy = patch.FindString("sleep_policy")) {
      if (!IsSupportedSleepPolicy(*policy)) {
        RejectJavascriptCallback(args[0], base::Value("invalid sleep policy"));
        return;
      }
      prefs->SetString(kPrefPerfSleepPolicy, *policy);
      ScheduleBackgroundSleepSweep(profile, /*fast=*/true);
    }
    if (std::optional<bool> v = patch.FindBool("ram_inspector")) {
      prefs->SetBoolean(kPrefPerfRamInspector, *v);
    }
    if (const std::string *server_url = patch.FindString("sync_server_url")) {
      std::string canonical_url;
      if (!server_url->empty() &&
          !ValidateSyncServerUrl(*server_url, &canonical_url)) {
        RejectJavascriptCallback(
            args[0], base::Value("invalid sync server URL (use https:// or "
                                 "loopback http://)"));
        return;
      }
      prefs->SetString(kPrefSyncServerUrl, canonical_url);
    }
    if (const std::string *device = patch.FindString("sync_device_name")) {
      std::string trimmed(base::TrimWhitespaceASCII(*device, base::TRIM_ALL));
      if (!trimmed.empty() && trimmed.size() <= 64) {
        prefs->SetString(kPrefSyncDeviceName, trimmed);
      }
    }
    if (const std::string *engine = patch.FindString("search_engine")) {
      if (!IsSupportedSearchEngine(*engine)) {
        RejectJavascriptCallback(args[0], base::Value("invalid search engine"));
        return;
      }
      prefs->SetString(kPrefSearchEngine, *engine);
    }
    if (std::optional<bool> v = patch.FindBool("shortcut_sidebar")) {
      prefs->SetBoolean(kPrefShortcutSidebar, *v);
    }
    if (std::optional<bool> v = patch.FindBool("shortcut_command_bar")) {
      prefs->SetBoolean(kPrefShortcutCommandBar, *v);
    }
    if (std::optional<bool> v = patch.FindBool("peek_enabled")) {
      prefs->SetBoolean(kPrefPeekEnabled, *v);
    }
    if (const std::string *pt = patch.FindString("peek_trigger")) {
      if (!IsSupportedPeekTrigger(*pt)) {
        RejectJavascriptCallback(args[0], base::Value("invalid peek trigger"));
        return;
      }
      prefs->SetString(kPrefPeekTrigger, *pt);
    }
    if (std::optional<bool> v = patch.FindBool("confirm_before_quit")) {
      if (PrefService *local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr) {
        if (local_state->FindPreference(prefs::kConfirmToQuitEnabled)) {
          local_state->SetBoolean(prefs::kConfirmToQuitEnabled, *v);
        }
      }
    }
    if (std::optional<bool> v = patch.FindBool("hardware_acceleration")) {
      if (PrefService *local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr) {
        if (local_state->FindPreference(
                prefs::kHardwareAccelerationModeEnabled)) {
          local_state->SetBoolean(prefs::kHardwareAccelerationModeEnabled, *v);
        }
      }
    }
    if (std::optional<bool> v = patch.FindBool("tab_close_mru")) {
      prefs->SetBoolean(kPrefTabsCloseMru, *v);
    }
    if (std::optional<bool> v = patch.FindBool("ctrl_tab_mru")) {
      prefs->SetBoolean(kPrefTabsCtrlTabMru, *v);
    }
    if (std::optional<bool> v = patch.FindBool("pinned_reset_on_close")) {
      prefs->SetBoolean(kPrefTabsPinnedResetOnClose, *v);
    }
    if (std::optional<bool> v = patch.FindBool("open_links_next_to_active")) {
      prefs->SetBoolean(kPrefTabsOpenNextToActive, *v);
    }
    if (std::optional<bool> v = patch.FindBool("pip_auto")) {
      prefs->SetBoolean(kPrefBrowsingPipAuto, *v);
    }
    if (std::optional<bool> v = patch.FindBool("smooth_scroll")) {
      prefs->SetBoolean(kPrefBrowsingSmoothScroll, *v);
    }
    if (std::optional<bool> v = patch.FindBool("search_suggestions")) {
      prefs->SetBoolean(kPrefSearchSuggestions, *v);
      if (prefs->FindPreference(prefs::kSearchSuggestEnabled)) {
        prefs->SetBoolean(prefs::kSearchSuggestEnabled, *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("search_suggestions_private")) {
      prefs->SetBoolean(kPrefSearchSuggestionsPrivate, *v);
    }
    if (std::optional<bool> v = patch.FindBool("omnibox_history")) {
      prefs->SetBoolean(kPrefOmniboxHistory, *v);
    }
    if (std::optional<bool> v = patch.FindBool("omnibox_bookmarks")) {
      prefs->SetBoolean(kPrefOmniboxBookmarks, *v);
    }
    if (std::optional<bool> v = patch.FindBool("omnibox_open_tabs")) {
      prefs->SetBoolean(kPrefOmniboxOpenTabs, *v);
    }
    if (std::optional<bool> v = patch.FindBool("omnibox_clipboard")) {
      prefs->SetBoolean(kPrefOmniboxClipboard, *v);
    }
    if (const base::ListValue *engs = patch.FindList("custom_search_engines")) {
      prefs->SetList(kPrefSearchCustomEngines,
                     SanitizeCustomSearchEngines(*engs));
    }
    if (std::optional<bool> v = patch.FindBool("download_ask_where")) {
      if (prefs->FindPreference(prefs::kPromptForDownload)) {
        prefs->SetBoolean(prefs::kPromptForDownload, *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("download_delete_private")) {
      prefs->SetBoolean(kPrefDownloadsDeletePrivate, *v);
    }
    if (std::optional<bool> v = patch.FindBool("pdf_open_in_browser")) {
      if (prefs->FindPreference("plugins.always_open_pdf_externally")) {
        prefs->SetBoolean("plugins.always_open_pdf_externally", !*v);
      }
    }
    if (const std::string *hm = patch.FindString("history_mode")) {
      if (!IsSupportedHistoryMode(*hm)) {
        RejectJavascriptCallback(args[0], base::Value("invalid history mode"));
        return;
      }
      prefs->SetString(kPrefPrivacyHistoryMode, *hm);
      if (prefs->FindPreference(prefs::kSavingBrowserHistoryDisabled)) {
        prefs->SetBoolean(prefs::kSavingBrowserHistoryDisabled, *hm == "never");
      }
    }
    if (std::optional<bool> v = patch.FindBool("gpc_enabled")) {
      prefs->SetBoolean(kPrefPrivacyGpc, *v);
    }
    if (std::optional<bool> v = patch.FindBool("clear_cookies_on_close")) {
      if (HostContentSettingsMap *hcsm =
              HostContentSettingsMapFactory::GetForProfile(profile)) {
        hcsm->SetDefaultContentSetting(
            ContentSettingsType::COOKIES,
            *v ? CONTENT_SETTING_SESSION_ONLY : CONTENT_SETTING_ALLOW);
      }
    }
    if (const base::DictValue *perms_patch = patch.FindDict("permissions_patch")) {
      if (HostContentSettingsMap *hcsm =
              HostContentSettingsMapFactory::GetForProfile(profile)) {
        for (const auto [k, v] : *perms_patch) {
          if (!v.is_string()) continue;
          auto ct = PermissionContentSettingsTypeForKey(k);
          auto cs = StringToPermissionSetting(v.GetString());
          if (ct && cs) {
            hcsm->SetDefaultContentSetting(
                static_cast<ContentSettingsType>(*ct),
                static_cast<ContentSetting>(*cs));
          }
        }
      }
    }
    if (std::optional<bool> v = patch.FindBool("pw_ask_save")) {
      if (prefs->FindPreference(
              password_manager::prefs::kCredentialsEnableService)) {
        prefs->SetBoolean(password_manager::prefs::kCredentialsEnableService,
                          *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("pw_auto_signin")) {
      if (prefs->FindPreference(
              password_manager::prefs::kCredentialsEnableAutosignin)) {
        prefs->SetBoolean(
            password_manager::prefs::kCredentialsEnableAutosignin, *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("pw_leak_detection")) {
      if (prefs->FindPreference(
              password_manager::prefs::kPasswordLeakDetectionEnabled)) {
        prefs->SetBoolean(
            password_manager::prefs::kPasswordLeakDetectionEnabled, *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("autofill_payments")) {
      if (prefs->FindPreference(autofill::prefs::kAutofillCreditCardEnabled)) {
        prefs->SetBoolean(autofill::prefs::kAutofillCreditCardEnabled, *v);
      }
    }
    if (std::optional<bool> v = patch.FindBool("autofill_addresses")) {
      if (prefs->FindPreference(autofill::prefs::kAutofillProfileEnabled)) {
        prefs->SetBoolean(autofill::prefs::kAutofillProfileEnabled, *v);
      }
    }
    if (std::optional<int> z = patch.FindInt("default_zoom")) {
      const int pct = std::clamp(*z, 50, 200);
      if (content::HostZoomMap *zm =
              content::HostZoomMap::GetDefaultForBrowserContext(profile)) {
        zm->SetDefaultZoomLevel(
            blink::ZoomFactorToZoomLevel(static_cast<double>(pct) / 100.0));
      }
    }
    if (std::optional<int> fs = patch.FindInt("font_size")) {
      if (prefs->FindPreference(prefs::kWebKitDefaultFontSize)) {
        prefs->SetInteger(prefs::kWebKitDefaultFontSize,
                          std::clamp(*fs, 10, 28));
      }
    }
    if (const std::string *f = patch.FindString("font_standard")) {
      const std::string clean = SanitizeChromeText(*f, 64);
      if (!clean.empty() &&
          prefs->FindPreference(prefs::kWebKitStandardFontFamily)) {
        prefs->SetString(prefs::kWebKitStandardFontFamily, clean);
      }
    }
    if (const std::string *f = patch.FindString("font_serif")) {
      const std::string clean = SanitizeChromeText(*f, 64);
      if (!clean.empty() &&
          prefs->FindPreference(prefs::kWebKitSerifFontFamily)) {
        prefs->SetString(prefs::kWebKitSerifFontFamily, clean);
      }
    }
    if (const std::string *f = patch.FindString("font_sans")) {
      const std::string clean = SanitizeChromeText(*f, 64);
      if (!clean.empty() &&
          prefs->FindPreference(prefs::kWebKitSansSerifFontFamily)) {
        prefs->SetString(prefs::kWebKitSansSerifFontFamily, clean);
      }
    }
    if (const std::string *f = patch.FindString("font_mono")) {
      const std::string clean = SanitizeChromeText(*f, 64);
      if (!clean.empty() &&
          prefs->FindPreference(prefs::kWebKitFixedFontFamily)) {
        prefs->SetString(prefs::kWebKitFixedFontFamily, clean);
      }
    }
    if (std::optional<bool> v = patch.FindBool("caret_browsing")) {
      if (prefs->FindPreference(prefs::kCaretBrowsingEnabled)) {
        prefs->SetBoolean(prefs::kCaretBrowsingEnabled, *v);
      }
    }
    auto sanitize_lang_tag = [](std::string_view raw) -> std::string {
      std::string_view trimmed =
          base::TrimWhitespaceASCII(raw, base::TRIM_ALL);
      if (trimmed.empty() || trimmed.size() > 32) {
        return std::string();
      }
      for (char ch : trimmed) {
        if (!base::IsAsciiAlpha(ch) && !base::IsAsciiDigit(ch) &&
            ch != '-' && ch != '_') {
          return std::string();
        }
      }
      if (!base::IsAsciiAlpha(trimmed.front()) &&
          !base::IsAsciiDigit(trimmed.front())) {
        return std::string();
      }
      return std::string(trimmed);
    };
    std::vector<std::string> clean_langs;
    std::set<std::string> seen_langs;
    bool has_langs_patch = false;
    auto push_lang = [&](std::string_view raw) {
      std::string tag = sanitize_lang_tag(raw);
      if (!tag.empty() && seen_langs.insert(tag).second &&
          clean_langs.size() < 32) {
        clean_langs.push_back(std::move(tag));
      }
    };
    if (const base::ListValue *langs_list =
            patch.FindList("accept_languages")) {
      has_langs_patch = true;
      for (const base::Value &entry : *langs_list) {
        if (entry.is_string()) {
          push_lang(entry.GetString());
        }
      }
    } else if (const std::string *langs =
                   patch.FindString("accept_languages")) {
      has_langs_patch = true;
      for (const std::string &part :
           base::SplitString(*langs, ",", base::TRIM_WHITESPACE,
                             base::SPLIT_WANT_NONEMPTY)) {
        push_lang(part);
      }
    }
    if (has_langs_patch && !clean_langs.empty()) {
      const std::string joined = base::JoinString(clean_langs, ",");
      if (prefs->FindPreference(language::prefs::kAcceptLanguages)) {
        prefs->SetString(language::prefs::kAcceptLanguages, joined);
      }
      if (prefs->FindPreference(language::prefs::kSelectedLanguages)) {
        prefs->SetString(language::prefs::kSelectedLanguages, joined);
      }
    }
    if (std::optional<bool> v = patch.FindBool("spellcheck_enabled")) {
      if (prefs->FindPreference(spellcheck::prefs::kSpellCheckEnable)) {
        prefs->SetBoolean(spellcheck::prefs::kSpellCheckEnable, *v);
      }
    }
    if (const base::DictValue *sc = patch.FindDict("custom_shortcuts")) {
      base::DictValue clean;
      for (const auto [k, v] : *sc) {
        if (k.size() <= 40 && v.is_string() && !v.GetString().empty() &&
            v.GetString().size() <= 32) {
          clean.Set(k, SanitizeChromeText(v.GetString(), 32));
        }
      }
      prefs->SetDict(kPrefShortcutsOverrides, std::move(clean));
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSyncNow(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("sync not permitted"));
    return;
  }
  std::string passphrase;
  std::string bearer_token;
  if (args.size() >= 2 && args[1].is_dict()) {
    const base::DictValue &req = args[1].GetDict();
    if (const std::string *pw = req.FindString("passphrase")) {
      passphrase = *pw;
    }
    if (const std::string *tok = req.FindString("bearer_token")) {
      bearer_token = *tok;
    }
  }
  RunBrowserSyncNow(
      profile, std::move(passphrase), std::move(bearer_token),
      base::BindOnce(&AssWebUIMessageHandler::OnSyncNowDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnSyncNowDone(std::string callback_id,
                                           base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (result.FindBool("ok").value_or(false)) {
    ResolveJavascriptCallback(base::Value(callback_id),
                              base::Value(std::move(result)));
  } else {
    const std::string *err = result.FindString("error");
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value(err ? *err : "sync failed"));
  }
}

void AssWebUIMessageHandler::HandleSyncCreateLocalPair(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("pairing not permitted"));
    return;
  }
  std::string token;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *t = args[1].GetDict().FindString("bearer_token")) {
      token = *t;
    }
  }
  base::DictValue res = CreateLocalSyncPairing(profile, token);
  if (res.FindBool("ok").value_or(false)) {
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  } else {
    const std::string *err = res.FindString("error");
    RejectJavascriptCallback(args[0],
                             base::Value(err ? *err : "pairing failed"));
  }
}

void AssWebUIMessageHandler::HandleSyncImportLocalPair(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("pairing not permitted"));
    return;
  }
  const std::string *uri = args[1].GetDict().FindString("uri");
  if (!uri || uri->empty()) {
    RejectJavascriptCallback(args[0], base::Value("enter a pairing URI"));
    return;
  }
  base::DictValue res = ImportLocalSyncPairing(profile, *uri);
  if (res.FindBool("ok").value_or(false)) {
    res.Set("settings", BuildSettingsSnapshot(profile));
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  } else {
    const std::string *err = res.FindString("error");
    RejectJavascriptCallback(args[0],
                             base::Value(err ? *err : "pairing import failed"));
  }
}

void AssWebUIMessageHandler::HandleSyncPqPairStart(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("pairing not permitted"));
    return;
  }
  base::DictValue res = StartRemotePqSyncPairing(profile);
  if (res.FindBool("ok").value_or(false)) {
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  } else {
    const std::string *err = res.FindString("error");
    RejectJavascriptCallback(args[0],
                             base::Value(err ? *err : "PQ pairing start failed"));
  }
}

void AssWebUIMessageHandler::HandleSyncPqPairRespond(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("pairing not permitted"));
    return;
  }
  const base::DictValue &req = args[1].GetDict();
  const std::string *req_b64 = req.FindString("request_b64");
  const std::string *pin = req.FindString("pin");
  const std::string *tok = req.FindString("bearer_token");
  base::DictValue res = RespondRemotePqSyncPairing(
      profile, req_b64 ? *req_b64 : "", pin ? *pin : "", tok ? *tok : "");
  if (res.FindBool("ok").value_or(false)) {
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  } else {
    const std::string *err = res.FindString("error");
    RejectJavascriptCallback(
        args[0], base::Value(err ? *err : "PQ pairing response failed"));
  }
}

void AssWebUIMessageHandler::HandleSyncPqPairFinish(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_settings_writes_ || welcome_gated_ ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("pairing not permitted"));
    return;
  }
  const base::DictValue &req = args[1].GetDict();
  const std::string *resp_b64 = req.FindString("response_b64");
  const std::string *pin = req.FindString("pin");
  base::DictValue res = FinishRemotePqSyncPairing(
      profile, resp_b64 ? *resp_b64 : "", pin ? *pin : "");
  if (res.FindBool("ok").value_or(false)) {
    res.Set("settings", BuildSettingsSnapshot(profile));
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  } else {
    const std::string *err = res.FindString("error");
    RejectJavascriptCallback(
        args[0], base::Value(err ? *err : "PQ pairing finish failed"));
  }
}

void AssWebUIMessageHandler::HandleUpdaterCheck(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const bool permitted = allow_settings_writes_ || allow_about_access_;
  if (!profile || profile->IsOffTheRecord() || !permitted ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0],
                             base::Value("update check not permitted"));
    return;
  }
  CheckForDualPqUpdates(
      profile,
      base::BindOnce(&AssWebUIMessageHandler::OnUpdaterCheckDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleUpdaterStage(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const bool permitted = allow_settings_writes_ || allow_about_access_;
  if (!profile || profile->IsOffTheRecord() || !permitted ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0],
                             base::Value("update staging not permitted"));
    return;
  }
  StageDualPqUpdate(
      profile,
      base::BindOnce(&AssWebUIMessageHandler::OnUpdaterCheckDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleUpdaterApply(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const bool permitted = allow_settings_writes_ || allow_about_access_;
  if (!profile || profile->IsOffTheRecord() || !permitted ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0],
                             base::Value("update install not permitted"));
    return;
  }
  bool relaunch = true;
  if (args.size() >= 2 && args[1].is_dict()) {
    relaunch = args[1].GetDict().FindBool("relaunch").value_or(true);
  }
  ApplyStagedUpdateAndRelaunch(
      profile, relaunch,
      base::BindOnce(&AssWebUIMessageHandler::OnUpdaterCheckDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleUpdaterSetFeedUrl(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !allow_settings_writes_ ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0],
                             base::Value("update endpoint change not permitted"));
    return;
  }
  const std::string *raw_url = args[1].GetDict().FindString("url");
  std::string canonical;
  if (!raw_url || !ValidateCustomUpdateFeedUrl(*raw_url, &canonical)) {
    RejectJavascriptCallback(
        args[0],
        base::Value("invalid update feed URL (must be https:// or blank for default)"));
    return;
  }
  Profile *orig = profile->GetOriginalProfile();
  if (PrefService *prefs = orig ? orig->GetPrefs() : profile->GetPrefs()) {
    prefs->SetString(kPrefUpdaterFeedUrl, canonical);
  }
  base::DictValue res;
  res.Set("ok", true);
  res.Set("settings", BuildSettingsSnapshot(profile));
  ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
}

void AssWebUIMessageHandler::OnUpdaterCheckDone(std::string callback_id,
                                                base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (profile) {
    result.Set("settings", BuildSettingsSnapshot(profile));
  }
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(result)));
}

void AssWebUIMessageHandler::HandleStopAllAgents(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (auto *agent_service =
          ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent_service->StopAllAgents();
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSetAgentCapabilities(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_agent_writes_) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  const std::string *id_str = d.FindString("agent_id");
  uint64_t agent_id = 0;
  if (!id_str || !base::StringToUint64(*id_str, &agent_id) || agent_id == 0) {
    RejectJavascriptCallback(args[0], base::Value("invalid agent_id"));
    return;
  }
  if (auto *agent_service =
          ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    ass_agent::AgentCapabilities caps;
    for (const auto &conn : agent_service->ListConnections()) {
      if (conn.agent_id == agent_id) {
        caps = conn.capabilities;
        break;
      }
    }
    if (std::optional<bool> v = d.FindBool("spaces")) {
      caps.spaces = *v;
    }
    if (std::optional<bool> v = d.FindBool("knowledge")) {
      caps.knowledge = *v;
    }
    if (std::optional<bool> v = d.FindBool("handoff")) {
      caps.handoff = *v;
    }
    if (const std::string *allow = d.FindString("domain_allowlist")) {
      caps.domain_allowlist = SanitizeChromeText(*allow, 2048);
    }
    agent_service->SetAgentCapabilities(agent_id, caps);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSetAgentPaused(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_agent_writes_) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  const std::string *id_str = d.FindString("agent_id");
  std::optional<bool> paused = d.FindBool("paused");
  uint64_t agent_id = 0;
  if (!id_str || !paused || !base::StringToUint64(*id_str, &agent_id) ||
      agent_id == 0) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  if (auto *agent_service =
          ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent_service->SetAgentPaused(agent_id, *paused);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSetAllAgentsPaused(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_agent_writes_) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  std::optional<bool> paused = args[1].GetDict().FindBool("paused");
  if (!paused) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  if (auto *agent_service =
          ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    if (*paused) {
      agent_service->PauseAllAgents();
    } else {
      agent_service->ResumeAllAgents();
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleSetSpaceAllowAgents(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !allow_agent_writes_ || !profile->GetPrefs()) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  const std::string *space_id = d.FindString("space_id");
  std::optional<bool> allow = d.FindBool("allow_agents");
  if (!space_id || space_id->empty() || !allow) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  base::ListValue spaces = LoadSpacesList(prefs);
  bool updated = false;
  bool revoked_agents = false;
  for (base::Value &item : spaces) {
    if (!item.is_dict()) {
      continue;
    }
    base::DictValue &entry = item.GetDict();
    const std::string *id = entry.FindString("id");
    if (id && *id == *space_id) {
      const bool is_agent =
          *id == kAgentSpaceId || entry.FindBool("isAgentSpace").value_or(false);
      const bool next_allow = is_agent ? true : *allow;
      if (!next_allow && entry.FindBool("allowAgents").value_or(false)) {
        revoked_agents = true;
      }
      entry.Set("allowAgents", next_allow);
      updated = true;
      break;
    }
  }
  if (!updated) {
    RejectJavascriptCallback(args[0], base::Value("space not found"));
    return;
  }
  SaveSpacesList(prefs, spaces);
  if (revoked_agents) {
    if (auto *agent_service =
            ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
      agent_service->RevokeTabsInSpace(*space_id);
    }
  }
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleOpenAgentSpace(
    const base::ListValue &args) {
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile) {
    return;
  }
  const std::string agent_space_id = EnsureAgentSpace(profile);
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    SwitchBrowserToSpace(b, agent_space_id);
  }
  DismissIfModal();
}

void AssWebUIMessageHandler::HandleGetAgentAuditLog(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  ResolveJavascriptCallback(args[0], base::Value(ReadAgentAuditTail(profile)));
}

void AssWebUIMessageHandler::OnAgentReplayResult(std::string callback_id,
                                                 base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(result)));
}

void AssWebUIMessageHandler::HandleListAgentReplays(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !allow_agent_writes_ ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("replay access not permitted"));
    return;
  }
  auto *agent_service =
      ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (!agent_service) {
    base::DictValue empty;
    empty.Set("ok", true);
    empty.Set("replays", base::ListValue());
    empty.Set("recordedTabs", base::ListValue());
    ResolveJavascriptCallback(args[0], base::Value(std::move(empty)));
    return;
  }
  agent_service->ListAgentReplays(
      base::BindOnce(&AssWebUIMessageHandler::OnAgentReplayResult,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleSaveAgentReplay(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !allow_agent_writes_ ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("replay write not permitted"));
    return;
  }
  auto *agent_service =
      ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (!agent_service) {
    RejectJavascriptCallback(args[0], base::Value("agent service unavailable"));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  auto cb = base::BindOnce(&AssWebUIMessageHandler::OnAgentReplayResult,
                           weak_factory_.GetWeakPtr(), args[0].GetString());
  if (std::optional<int> tab_id = d.FindInt("tabId"); tab_id && *tab_id > 0) {
    const std::string *title = d.FindString("title");
    agent_service->SaveRecordedTabAsReplay(
        static_cast<uint32_t>(*tab_id), title ? *title : std::string(),
        std::move(cb));
    return;
  }
  const std::string *raw_json = d.FindString("rawJson");
  if (!raw_json || raw_json->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing recipe JSON"));
    return;
  }
  const std::string *pref_id = d.FindString("id");
  agent_service->SaveAgentReplay(pref_id ? *pref_id : std::string(), *raw_json,
                                 std::move(cb));
}

void AssWebUIMessageHandler::HandleDeleteAgentReplay(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !allow_agent_writes_ ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("replay delete not permitted"));
    return;
  }
  const std::string *replay_id = args[1].GetDict().FindString("id");
  if (!replay_id || replay_id->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing replay id"));
    return;
  }
  auto *agent_service =
      ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (!agent_service) {
    RejectJavascriptCallback(args[0], base::Value("agent service unavailable"));
    return;
  }
  agent_service->DeleteAgentReplay(
      *replay_id,
      base::BindOnce(
          [](base::WeakPtr<AssWebUIMessageHandler> self, std::string cb_id,
             bool deleted) {
            if (!self || !self->IsJavascriptAllowed()) {
              return;
            }
            base::DictValue res;
            res.Set("ok", deleted);
            self->ResolveJavascriptCallback(base::Value(cb_id),
                                            base::Value(std::move(res)));
          },
          weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleRunAgentReplay(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !allow_agent_writes_ ||
      welcome_gated_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("replay run not permitted"));
    return;
  }
  const std::string *replay_id = args[1].GetDict().FindString("id");
  if (!replay_id || replay_id->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing replay id"));
    return;
  }
  auto *agent_service =
      ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (!agent_service) {
    RejectJavascriptCallback(args[0], base::Value("agent service unavailable"));
    return;
  }
  agent_service->StartAgentReplay(
      *replay_id,
      base::BindOnce(&AssWebUIMessageHandler::OnAgentReplayResult,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

namespace {

base::FilePath ResolveBundledAgentCliPath() {
  base::FilePath exe_path;
  if (!base::PathService::Get(base::FILE_EXE, &exe_path) || exe_path.empty()) {
    return base::FilePath();
  }
  // Inside Ass.app/Contents/MacOS/ass -> Ass.app/Contents/Helpers/ass
  base::FilePath bundled =
      exe_path.DirName().DirName().AppendASCII("Helpers").AppendASCII("ass");
  if (base::PathExists(bundled)) {
    return bundled;
  }
  return base::FilePath();
}

bool PathEnvContains(const std::string &path_env, const std::string &dir) {
  if (path_env.empty() || dir.empty()) {
    return false;
  }
  size_t start = 0;
  while (start <= path_env.size()) {
    size_t colon = path_env.find(':', start);
    std::string_view part =
        colon == std::string::npos
            ? std::string_view(path_env).substr(start)
            : std::string_view(path_env).substr(start, colon - start);
    if (part == dir) {
      return true;
    }
    if (colon == std::string::npos) {
      break;
    }
    start = colon + 1;
  }
  return false;
}

std::optional<base::FilePath> ResolveUserHomeDir() {
  auto env = base::Environment::Create();
  std::optional<std::string> home = env->GetVar("CFFIXED_USER_HOME");
  if (!home || home->empty()) {
    home = env->GetVar("HOME");
  }
  if (!home || home->empty() || (*home)[0] != '/') {
    return std::nullopt;
  }
  return base::FilePath(*home);
}

base::DictValue InspectAgentCliOnPool() {
  base::DictValue out;
  auto env = base::Environment::Create();
  std::optional<base::FilePath> home_dir = ResolveUserHomeDir();
  base::FilePath bundled = ResolveBundledAgentCliPath();
  out.Set("bundled", !bundled.empty());
  out.Set("bundled_path", bundled.AsUTF8Unsafe());

  base::FilePath link_dir;
  base::FilePath link_path;
  if (home_dir.has_value()) {
    link_dir = home_dir->AppendASCII(".local").AppendASCII("bin");
    link_path = link_dir.AppendASCII("ass");
  }
  out.Set("link_path", link_path.AsUTF8Unsafe());
  const std::string path_env = env->GetVar("PATH").value_or("");
  out.Set("in_path", PathEnvContains(path_env, link_dir.AsUTF8Unsafe()));

  bool installed = false;
  std::string current_target;
  if (!link_path.empty()) {
    base::FilePath resolved;
    if (base::ReadSymbolicLink(link_path, &resolved)) {
      current_target = resolved.AsUTF8Unsafe();
      installed = base::PathExists(resolved) &&
                  (bundled.empty() || resolved == bundled);
    }
  }
  out.Set("installed", installed);
  out.Set("target", current_target);
  return out;
}

base::DictValue InstallAgentCliOnPool() {
  base::DictValue out = InspectAgentCliOnPool();
  const std::string *bundled_str = out.FindString("bundled_path");
  const std::string *link_str = out.FindString("link_path");
  if (!bundled_str || bundled_str->empty()) {
    out.Set("ok", false);
    out.Set("error", "Bundled ass CLI not found inside Ass.app/Contents/Helpers/ass.");
    return out;
  }
  if (!link_str || link_str->empty()) {
    out.Set("ok", false);
    out.Set("error", "HOME directory is unavailable.");
    return out;
  }

  if (bundled_str->find("/AppTranslocation/") != std::string::npos) {
    out.Set("ok", false);
    out.Set("error",
            "Ass.app is running from macOS App Translocation; move it to "
            "/Applications before installing the CLI.");
    return out;
  }

  base::FilePath link_path(*link_str);
  base::FilePath link_dir = link_path.DirName();
  if (!base::CreateDirectory(link_dir)) {
    out.Set("ok", false);
    out.Set("error", "Could not create ~/.local/bin.");
    return out;
  }

  int dirfd = open(link_dir.value().c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dirfd < 0) {
    out.Set("ok", false);
    out.Set("error", "Could not safely open ~/.local/bin (symlink refused).");
    return out;
  }
  base::ScopedFD scoped_dir(dirfd);
  struct stat dir_st {};
  if (fstat(scoped_dir.get(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode) ||
      dir_st.st_uid != geteuid()) {
    out.Set("ok", false);
    out.Set("error", "Refusing to install CLI into untrusted directory.");
    return out;
  }

  // Never clobber a user's non-symlink regular file or directory at ~/.local/bin/ass.
  struct stat st {};
  if (fstatat(scoped_dir.get(), "ass", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
      !S_ISLNK(st.st_mode)) {
    out.Set("ok", false);
    out.Set("error", "A non-symlink file already exists at ~/.local/bin/ass.");
    return out;
  }

  const std::string tmp_name =
      ".ass-cli-" + base::NumberToString(base::RandUint64()) + ".tmp";
  if (symlinkat(bundled_str->c_str(), scoped_dir.get(), tmp_name.c_str()) != 0 ||
      renameat(scoped_dir.get(), tmp_name.c_str(), scoped_dir.get(), "ass") !=
          0) {
    unlinkat(scoped_dir.get(), tmp_name.c_str(), 0);
    out.Set("ok", false);
    out.Set("error", "Failed to create symlink at ~/.local/bin/ass.");
    return out;
  }

  out = InspectAgentCliOnPool();
  out.Set("ok", true);
  return out;
}

std::string UpsertCodexMcpToml(const std::string &existing,
                               const std::string &quoted_cmd) {
  std::vector<std::string> lines;
  size_t pos = 0;
  while (pos <= existing.size()) {
    size_t nl = existing.find('\n', pos);
    if (nl == std::string::npos) {
      lines.push_back(existing.substr(pos));
      break;
    }
    lines.push_back(existing.substr(pos, nl - pos));
    pos = nl + 1;
  }
  // Remove trailing empty line produced by trailing '\n' so we can rejoin cleanly.
  if (!lines.empty() && lines.back().empty() && !existing.empty() &&
      existing.back() == '\n') {
    lines.pop_back();
  }

  const std::string block =
      "[mcp_servers.ass]\ncommand = " + quoted_cmd + "\nargs = [\"mcp\"]\n";

  // Scan line-by-line tracking triple-quoted TOML multiline strings and
  // ignoring comments so `[mcp_servers.ass]` inside comments/strings is untouched.
  std::string multiline_delim;
  std::optional<size_t> sec_start;
  size_t sec_end = lines.size();
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string &line = lines[i];
    if (multiline_delim.empty()) {
      std::string_view trimmed = base::TrimWhitespaceASCII(line, base::TRIM_ALL);
      if (!trimmed.empty() && trimmed[0] == '[') {
        size_t close = trimmed.find(']');
        std::string_view header =
            close == std::string_view::npos ? trimmed : trimmed.substr(0, close + 1);
        if (sec_start.has_value()) {
          sec_end = i;
          break;
        }
        if (header == "[mcp_servers.ass]") {
          sec_start = i;
        }
      }
    }
    // Track triple-quoted string toggles outside comments.
    bool in_single = false;
    bool in_double = false;
    for (size_t j = 0; j < line.size(); ++j) {
      if (!multiline_delim.empty()) {
        if (line.compare(j, 3, multiline_delim) == 0) {
          multiline_delim.clear();
          j += 2;
        }
        continue;
      }
      char c = line[j];
      if (!in_single && !in_double && c == '#') {
        break;
      }
      if (!in_single && c == '"' && j + 2 < line.size() &&
          line.compare(j, 3, "\"\"\"") == 0) {
        multiline_delim = "\"\"\"";
        j += 2;
      } else if (!in_double && c == '\'' && j + 2 < line.size() &&
                 line.compare(j, 3, "'''") == 0) {
        multiline_delim = "'''";
        j += 2;
      } else if (!in_single && c == '"') {
        in_double = !in_double;
      } else if (!in_double && c == '\'') {
        in_single = !in_single;
      } else if (in_double && c == '\\' && j + 1 < line.size()) {
        ++j;
      }
    }
  }

  std::string out;
  if (sec_start.has_value()) {
    for (size_t i = 0; i < *sec_start; ++i) {
      out += lines[i];
      out.push_back('\n');
    }
    out += block;
    for (size_t i = sec_end; i < lines.size(); ++i) {
      out += lines[i];
      out.push_back('\n');
    }
  } else {
    out = existing;
    if (!out.empty() && out.back() != '\n') {
      out.push_back('\n');
    }
    if (!out.empty()) {
      out.push_back('\n');
    }
    out += block;
  }
  return out;
}

base::DictValue ConfigureAgentClientOnPool(std::string client_id) {
  base::DictValue out;
  out.Set("ok", false);
  out.Set("client", client_id);
  std::optional<base::FilePath> home_dir_opt = ResolveUserHomeDir();
  if (!home_dir_opt.has_value()) {
    out.Set("error", "HOME directory is not set");
    return out;
  }
  const base::FilePath home_dir = *home_dir_opt;
  base::FilePath target_path;
  bool is_toml = false;
  if (client_id == "claude-desktop") {
    target_path = home_dir.AppendASCII("Library")
                      .AppendASCII("Application Support")
                      .AppendASCII("Claude")
                      .AppendASCII("claude_desktop_config.json");
  } else if (client_id == "cursor") {
    target_path = home_dir.AppendASCII(".cursor").AppendASCII("mcp.json");
  } else if (client_id == "gemini") {
    target_path = home_dir.AppendASCII(".gemini").AppendASCII("settings.json");
  } else if (client_id == "antigravity") {
    target_path = home_dir.AppendASCII(".gemini")
                      .AppendASCII("antigravity")
                      .AppendASCII("mcp_config.json");
  } else if (client_id == "codex") {
    target_path = home_dir.AppendASCII(".codex").AppendASCII("config.toml");
    is_toml = true;
  } else {
    out.Set("error", "1-click file write is not supported for this client");
    return out;
  }
  out.Set("path", target_path.value());

  // Pin the MCP command strictly in the browser process (never trust a path
  // supplied by WebUI JS): prefer installed ~/.local/bin/ass, else bundled CLI.
  base::DictValue cli_info = InspectAgentCliOnPool();
  std::string cli_cmd;
  if (cli_info.FindBool("installed").value_or(false)) {
    if (const std::string *lp = cli_info.FindString("link_path");
        lp && !lp->empty()) {
      cli_cmd = *lp;
    }
  }
  if (cli_cmd.empty()) {
    if (const std::string *bp = cli_info.FindString("bundled_path");
        bp && !bp->empty()) {
      cli_cmd = *bp;
    }
  }
  if (cli_cmd.empty()) {
    out.Set("error", "bundled ass CLI was not found; install CLI first");
    return out;
  }

  const base::FilePath target_dir = target_path.DirName();
  const std::string file_name = target_path.BaseName().value();
  if (!base::CreateDirectory(target_dir)) {
    out.Set("error", "could not create config directory");
    return out;
  }
  int dirfd = open(target_dir.value().c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dirfd < 0) {
    out.Set("error", "config directory is a symlink or inaccessible");
    return out;
  }
  base::ScopedFD scoped_dir(dirfd);
  struct stat dir_st {};
  if (fstat(scoped_dir.get(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode) ||
      dir_st.st_uid != geteuid()) {
    out.Set("error", "config directory is not owned by current user");
    return out;
  }

  std::string existing;
  struct stat existing_st {};
  const bool had_existing =
      (fstatat(scoped_dir.get(), file_name.c_str(), &existing_st,
               AT_SYMLINK_NOFOLLOW) == 0);
  if (had_existing) {
    if (S_ISLNK(existing_st.st_mode) || !S_ISREG(existing_st.st_mode) ||
        existing_st.st_uid != geteuid() ||
        existing_st.st_size > 2 * 1024 * 1024) {
      out.Set("error", "existing config is a symlink, oversized, or untrusted");
      return out;
    }
    int rfd = openat(scoped_dir.get(), file_name.c_str(),
                     O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (rfd < 0) {
      out.Set("error", "existing config could not be read safely");
      return out;
    }
    base::ScopedFD scoped_read(rfd);
    constexpr size_t kMaxConfigBytes = 2 * 1024 * 1024;
    char buf[8192];
    while (existing.size() < kMaxConfigBytes) {
      const size_t want =
          std::min(sizeof(buf), kMaxConfigBytes - existing.size());
      ssize_t n = read(scoped_read.get(), buf, want);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        break;
      }
      existing.append(buf, static_cast<size_t>(n));
    }
    const std::string bak_name = file_name + ".ass-bak";
    int bfd = openat(scoped_dir.get(), bak_name.c_str(),
                     O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (bfd >= 0) {
      base::ScopedFD scoped_bak(bfd);
      base::WriteFileDescriptor(scoped_bak.get(), existing);
      fsync(scoped_bak.get());
    }
    out.Set("backup_path", target_dir.AppendASCII(bak_name).value());
  }

  std::string updated;
  if (is_toml) {
    std::string quoted_cmd;
    base::JSONWriter::Write(base::Value(cli_cmd), &quoted_cmd);
    updated = UpsertCodexMcpToml(existing, quoted_cmd);
  } else {
    base::DictValue root;
    if (!existing.empty()) {
      auto parsed = base::JSONReader::Read(existing, base::JSON_PARSE_RFC);
      if (!parsed || !parsed->is_dict()) {
        out.Set("error",
                "existing JSON config is not a valid JSON object; backup preserved");
        return out;
      }
      root = std::move(*parsed).TakeDict();
    }
    base::DictValue *servers = root.EnsureDict("mcpServers");
    base::DictValue ass_entry;
    ass_entry.Set("command", cli_cmd);
    base::ListValue args_list;
    args_list.Append("mcp");
    ass_entry.Set("args", std::move(args_list));
    servers->Set("ass", std::move(ass_entry));
    if (!base::JSONWriter::WriteWithOptions(
            root, base::JSONWriter::OPTIONS_PRETTY_PRINT, &updated)) {
      out.Set("error", "could not serialize merged JSON config");
      return out;
    }
    updated.push_back('\n');
  }

  // Atomic O_CREAT|O_EXCL|O_NOFOLLOW temp + fsync + renameat on verified dirfd.
  const std::string tmp_name =
      "." + file_name + ".ass-tmp." + base::NumberToString(base::RandUint64());
  int tfd = openat(scoped_dir.get(), tmp_name.c_str(),
                   O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (tfd < 0) {
    out.Set("error", "could not create temporary config file");
    return out;
  }
  base::ScopedFD scoped_tmp(tfd);
  if (!base::WriteFileDescriptor(scoped_tmp.get(), updated) ||
      fsync(scoped_tmp.get()) != 0) {
    scoped_tmp.reset();
    unlinkat(scoped_dir.get(), tmp_name.c_str(), 0);
    out.Set("error", "could not write temporary config file");
    return out;
  }
  scoped_tmp.reset();
  if (renameat(scoped_dir.get(), tmp_name.c_str(), scoped_dir.get(),
               file_name.c_str()) != 0) {
    unlinkat(scoped_dir.get(), tmp_name.c_str(), 0);
    out.Set("error", "could not atomically replace config file");
    return out;
  }
  out.Set("ok", true);
  return out;
}

}  // namespace

void AssWebUIMessageHandler::HandleGetAgentCliStatus(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&InspectAgentCliOnPool),
      base::BindOnce(&AssWebUIMessageHandler::OnAgentCliTaskDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleInstallAgentCli(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  if (!allow_agent_writes_) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&InstallAgentCliOnPool),
      base::BindOnce(&AssWebUIMessageHandler::OnAgentCliTaskDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandleConfigureAgentClient(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  if (!allow_agent_writes_) {
    RejectJavascriptCallback(args[0], base::Value("not permitted"));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  const std::string *client = d.FindString("client");
  if (!client || client->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing client id"));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ConfigureAgentClientOnPool, *client),
      base::BindOnce(&AssWebUIMessageHandler::OnAgentCliTaskDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnAgentCliTaskDone(std::string callback_id,
                                                base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  ResolveJavascriptCallback(base::Value(std::move(callback_id)),
                            base::Value(std::move(result)));
}

void AssWebUIMessageHandler::HandleExportBundle(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || welcome_gated_ || IsWelcomeLocked(profile) ||
      !profile) {
    RejectJavascriptCallback(args[0], base::Value("export not permitted"));
    return;
  }

  base::DictValue bundle;
  bundle.Set("format", 1);
  bundle.Set(
      "exported_ms",
      static_cast<double>(base::Time::Now().InMillisecondsSinceUnixEpoch()));

  base::ListValue bm_list;
  if (bookmarks::BookmarkModel *bm =
          BookmarkModelFactory::GetForBrowserContext(profile);
      bm && bm->loaded()) {
    auto collect_bm = [&](auto &self, const bookmarks::BookmarkNode *node,
                          const std::string &folder) -> void {
      if (!node)
        return;
      if (node->is_url() && node->url().SchemeIsHTTPOrHTTPS()) {
        base::DictValue item;
        item.Set("url", node->url().spec());
        item.Set("title", base::UTF16ToUTF8(node->GetTitle()));
        item.Set("folder", folder);
        bm_list.Append(std::move(item));
        return;
      }
      std::string next_folder =
          (!bm->is_permanent_node(node) && !node->GetTitle().empty())
              ? base::UTF16ToUTF8(node->GetTitle())
              : folder;
      for (const auto &ch : node->children()) {
        self(self, ch.get(), next_folder);
      }
    };
    collect_bm(collect_bm, bm->bookmark_bar_node(), "Bookmarks Bar");
    collect_bm(collect_bm, bm->other_node(), "Bookmarks");
  }
  const int bm_count = static_cast<int>(bm_list.size());
  bundle.Set("bookmarks", std::move(bm_list));

  base::ListValue spaces = profile->GetPrefs()
                               ? LoadSpacesList(profile->GetPrefs())
                               : DefaultSpacesList();
  const int sp_count = static_cast<int>(spaces.size());
  bundle.Set("spaces", std::move(spaces));
  bundle.Set("theme", AssThemeConfig::FromProfile(profile).ToDict());

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&WriteExportBundleOnWorker, std::move(bundle)),
      base::BindOnce(&AssWebUIMessageHandler::OnExportBundleDone,
                     weak_factory_.GetWeakPtr(), args[0].GetString(), bm_count,
                     sp_count));
}

void AssWebUIMessageHandler::OnExportBundleDone(std::string callback_id,
                                                int bookmark_count,
                                                int space_count,
                                                ExportBundleResult result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (!result.ok) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value(result.error));
    return;
  }
  base::DictValue res;
  res.Set("ok", true);
  res.Set("path", result.path);
  res.Set("message",
          base::StringPrintf("Exported %d bookmarks and %d spaces to "
                             "Downloads/ass-handover-bundle.json.",
                             bookmark_count, space_count));
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleImportListProfiles(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  const std::string *source = args[1].GetDict().FindString("source");
  if (!source || !IsSupportedImportSource(*source)) {
    RejectJavascriptCallback(args[0], base::Value("unsupported source"));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ListExternalBrowserProfilesOnWorker, *source),
      base::BindOnce(&AssWebUIMessageHandler::OnImportListProfilesReady,
                     weak_factory_.GetWeakPtr(), args[0].GetString(), *source));
}

void AssWebUIMessageHandler::OnImportListProfilesReady(
    std::string callback_id, std::string source,
    std::vector<SourceBrowserProfileInfo> profiles) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  base::ListValue list;
  for (const SourceBrowserProfileInfo &p : profiles) {
    base::DictValue item;
    item.Set("dirName", p.dir_name);
    item.Set("displayName", p.display_name);
    item.Set("hasBookmarks", p.has_bookmarks);
    item.Set("hasHistory", p.has_history);
    list.Append(std::move(item));
  }
  base::DictValue res;
  res.Set("source", std::move(source));
  res.Set("profiles", std::move(list));
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleImportBrowser(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  const std::string *source = args[1].GetDict().FindString("source");
  if (!source || !IsSupportedImportSource(*source)) {
    RejectJavascriptCallback(args[0], base::Value("unsupported source"));
    return;
  }
  std::vector<std::string> selected_profiles;
  if (const base::ListValue *prof_list =
          args[1].GetDict().FindList("profiles")) {
    for (const base::Value &v : *prof_list) {
      if (v.is_string() && IsSafeChromiumProfileDirName(v.GetString())) {
        selected_profiles.push_back(v.GetString());
      }
    }
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ReadExternalBrowserDataOnWorker, *source,
                     std::move(selected_profiles)),
      base::BindOnce(&AssWebUIMessageHandler::OnImportBrowserDataReady,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnImportBrowserDataReady(std::string callback_id,
                                                      BrowserImportData data) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (!data.ok) {
    RejectJavascriptCallback(base::Value(callback_id), base::Value(data.error));
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("profile unavailable"));
    return;
  }

  PrefService *prefs = !profile->IsOffTheRecord() ? profile->GetPrefs() : nullptr;
  bookmarks::BookmarkModel *bm =
      BookmarkModelFactory::GetForBrowserContext(profile);
  history::HistoryService *hs =
      !profile->IsOffTheRecord()
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;

  history::VisitSource vs = history::SOURCE_SYNCED;
  if (data.source == "zen")
    vs = history::SOURCE_FIREFOX_IMPORTED;
  else if (data.source == "safari")
    vs = history::SOURCE_SAFARI_IMPORTED;

  auto import_bookmarks_for_profile =
      [&](const std::vector<ImportedBookmarkItem> &items,
          const std::string &root_folder_title,
          const std::string &target_profile_id) -> int {
    int imported = 0;
    if (items.empty() || !bm || !bm->loaded()) {
      return 0;
    }
    std::set<std::string> existing_urls;
    auto gather = [&](auto &self,
                      const bookmarks::BookmarkNode *node) -> void {
      if (!node)
        return;
      if (node->is_url()) {
        if (IsBookmarkVisibleInProfile(node, target_profile_id)) {
          existing_urls.insert(node->url().spec());
        }
        return;
      }
      for (const auto &ch : node->children()) {
        self(self, ch.get());
      }
    };
    gather(gather, bm->root_node());

    const std::u16string root_title = base::UTF8ToUTF16(root_folder_title);
    const bookmarks::BookmarkNode *import_root = nullptr;
    for (const auto &ch : bm->other_node()->children()) {
      if (ch->is_folder() && ch->GetTitle() == root_title &&
          IsBookmarkVisibleInProfile(ch.get(), target_profile_id)) {
        import_root = ch.get();
        break;
      }
    }
    if (!import_root) {
      import_root = bm->AddFolder(
          bm->other_node(), bm->other_node()->children().size(), root_title);
      SetBookmarkNodeProfileId(bm, import_root, target_profile_id);
    }

    std::unordered_map<std::string, const bookmarks::BookmarkNode *> folders;
    for (const auto &item : items) {
      GURL gurl(item.url);
      if (!gurl.is_valid() || !existing_urls.insert(gurl.spec()).second) {
        continue;
      }
      const bookmarks::BookmarkNode *target_parent = import_root;
      if (!item.folder.empty() && item.folder != data.display_name) {
        auto it = folders.find(item.folder);
        if (it == folders.end()) {
          const std::u16string f16 = base::UTF8ToUTF16(item.folder);
          const bookmarks::BookmarkNode *found = nullptr;
          for (const auto &ch : import_root->children()) {
            if (ch->is_folder() && ch->GetTitle() == f16) {
              found = ch.get();
              break;
            }
          }
          if (!found) {
            found = bm->AddFolder(import_root, import_root->children().size(),
                                  f16);
            SetBookmarkNodeProfileId(bm, found, target_profile_id);
          }
          folders[item.folder] = found;
          target_parent = found;
        } else {
          target_parent = it->second;
        }
      }
      const bookmarks::BookmarkNode *added =
          bm->AddURL(target_parent, target_parent->children().size(),
                     base::UTF8ToUTF16(item.title), gurl);
      SetBookmarkNodeProfileId(bm, added, target_profile_id);
      ++imported;
    }
    return imported;
  };

  auto import_history_for_profile =
      [&](const std::vector<ImportedHistoryItem> &items,
          const std::string &target_profile_id) -> int {
    int imported = 0;
    if (items.empty() || !hs) {
      return 0;
    }
    for (const auto &h : items) {
      GURL gurl(h.url);
      if (!gurl.is_valid() || !gurl.SchemeIsHTTPOrHTTPS()) {
        continue;
      }
      hs->AddPage(gurl, h.visit_time, vs);
      if (!h.title.empty()) {
        hs->SetPageTitle(gurl, base::UTF8ToUTF16(h.title));
      }
      if (prefs) {
        RecordProfileHistoryVisit(prefs, target_profile_id, gurl);
      }
      ++imported;
    }
    return imported;
  };

  int bookmarks_imported = 0;
  int history_imported = 0;
  int spaces_imported = 0;
  int profiles_imported = 0;
  base::ListValue imported_profiles_summary;

  if (!data.profiles.empty()) {
    base::ListValue existing_spaces =
        prefs ? LoadSpacesList(prefs) : DefaultSpacesList();
    bool spaces_dirty = false;
    auto has_space_for_profile_id = [&](std::string_view pid) {
      for (const base::Value &entry : existing_spaces) {
        if (const base::DictValue *sp = entry.GetIfDict()) {
          if (const std::string *pl = sp->FindString("profileLabel");
              pl && NormalizeProfileId(*pl) == pid) {
            return true;
          }
        }
      }
      return false;
    };

    for (const ImportedProfileBucket &bucket : data.profiles) {
      std::string label = SanitizeSpaceLabel(bucket.display_name, 24);
      const bool is_default_generic =
          bucket.dir_name == "Default" &&
          (label.empty() || base::EqualsCaseInsensitiveASCII(label, "Default") ||
           base::EqualsCaseInsensitiveASCII(label, "Person 1") ||
           base::EqualsCaseInsensitiveASCII(label, "Your Chrome") ||
           base::EqualsCaseInsensitiveASCII(label, "Profile 1"));
      if (is_default_generic) {
        label = "Personal";
      } else if (label.empty()) {
        label = SanitizeSpaceLabel(bucket.dir_name, 24);
      }
      if (label.empty()) {
        label = "Personal";
      }
      if (prefs) {
        std::string canonical = AddProfileLabel(prefs, label);
        if (!canonical.empty()) {
          label = std::move(canonical);
        }
      }
      const std::string target_profile_id = NormalizeProfileId(label);

      if (prefs && !has_space_for_profile_id(target_profile_id) &&
          existing_spaces.size() < 12) {
        std::string base_id = NormalizeSpaceId(label);
        if (base_id == kDraftSpaceId) {
          base_id = "profile";
        }
        std::string norm_id = base_id;
        int suffix = 2;
        while ((HasSpaceId(existing_spaces, norm_id) ||
                norm_id == kDraftSpaceId) &&
               suffix < 100) {
          norm_id =
              base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
        }
        if (!HasSpaceId(existing_spaces, norm_id) && norm_id != kDraftSpaceId) {
          base::DictValue sp;
          sp.Set("id", norm_id);
          sp.Set("name", label);
          sp.Set("icon", target_profile_id == "work" ? "briefcase" : "layers");
          sp.Set("profileLabel", label);
          sp.Set("themeId", "inherit");
          sp.Set("allowAgents", false);
          existing_spaces.Append(std::move(sp));
          spaces_dirty = true;
          ++spaces_imported;
        }
      }

      const std::string root_folder =
          data.profiles.size() > 1
              ? ("Imported from " + data.display_name + " (" + label + ")")
              : ("Imported from " + data.display_name);
      const int bm_cnt = import_bookmarks_for_profile(
          bucket.bookmarks, root_folder, target_profile_id);
      const int hist_cnt =
          import_history_for_profile(bucket.history, target_profile_id);
      bookmarks_imported += bm_cnt;
      history_imported += hist_cnt;
      ++profiles_imported;

      base::DictValue p_sum;
      p_sum.Set("dirName", bucket.dir_name);
      p_sum.Set("profileLabel", label);
      p_sum.Set("profileId", target_profile_id);
      p_sum.Set("bookmarks", bm_cnt);
      p_sum.Set("history", hist_cnt);
      imported_profiles_summary.Append(std::move(p_sum));
    }

    if (spaces_dirty && prefs) {
      SaveSpacesList(prefs, existing_spaces);
      PushSpacesChanged();
    }
  }

  // Also import any flat/top-level bookmarks & history (Safari, Zen, HTML,
  // Arc sidebar, or legacy single-dir fallback) into the active Ass Profile.
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  bookmarks_imported += import_bookmarks_for_profile(
      data.bookmarks, "Imported from " + data.display_name, active_profile_id);
  history_imported +=
      import_history_for_profile(data.history, active_profile_id);

  if (!data.spaces.empty() && profile->GetPrefs() &&
      !profile->IsOffTheRecord()) {
    base::ListValue existing_spaces = LoadSpacesList(profile->GetPrefs());
    int extra_spaces_imported = 0;
    for (const base::Value &entry : data.spaces) {
      if (existing_spaces.size() >= 12) {
        break;
      }
      const base::DictValue *sp = entry.GetIfDict();
      const std::string *raw_name = sp ? sp->FindString("name") : nullptr;
      std::string clean_name =
          raw_name ? SanitizeSpaceLabel(*raw_name, 24) : std::string();
      if (clean_name.empty()) {
        continue;
      }
      std::string base_id = NormalizeSpaceId(clean_name);
      if (base_id == kDraftSpaceId) {
        base_id = "space";
      }
      std::string norm_id = base_id;
      int suffix = 2;
      while (
          (HasSpaceId(existing_spaces, norm_id) || norm_id == kDraftSpaceId) &&
          suffix < 100) {
        norm_id = base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
      }
      if (HasSpaceId(existing_spaces, norm_id) || norm_id == kDraftSpaceId) {
        continue;
      }
      base::DictValue added;
      added.Set("id", norm_id);
      added.Set("name", clean_name);
      const std::string *icon = sp->FindString("icon");
      added.Set("icon", icon && !icon->empty() ? SanitizeChromeText(*icon, 20)
                                               : "circle");
      const std::string *prof = sp->FindString("profileLabel");
      std::string prof_label =
          prof ? SanitizeSpaceLabel(*prof, 24) : std::string();
      if (prof_label.empty()) {
        prof_label = "Personal";
      }
      added.Set("profileLabel", prof_label);
      AddProfileLabel(profile->GetPrefs(), prof_label);
      added.Set("themeId", "inherit");
      existing_spaces.Append(std::move(added));
      ++extra_spaces_imported;
      ++spaces_imported;
    }
    if (extra_spaces_imported > 0) {
      SaveSpacesList(profile->GetPrefs(), existing_spaces);
      PushSpacesChanged();
    }
  }

  if (!data.theme_config.empty() && !profile->IsOffTheRecord()) {
    if (std::optional<AssThemeConfig> parsed_theme =
            AssThemeConfig::FromDict(data.theme_config)) {
      if (PrefService *tp = profile->GetPrefs()) {
        UpdateActiveSpaceThemeColors(tp, parsed_theme->ink_hex,
                                     parsed_theme->ground_hex);
        tp->SetString(kPrefThemePattern, parsed_theme->pattern);
        tp->SetString(kPrefThemeShape, parsed_theme->shape);
        tp->SetInteger(kPrefThemeDensity, parsed_theme->density);
        tp->SetInteger(kPrefThemeRadius, parsed_theme->radius);
      }
      AssWebUIController::SyncThemeService(
          profile, AssThemeConfig::FromProfile(profile));
      PushSpacesChanged();
      PushThemeUpdate();
    }
  }

  std::string message;
  if (bookmarks_imported == 0 && history_imported == 0 &&
      spaces_imported == 0) {
    message = "Checked " + data.display_name +
              ": all items already exist or none were found.";
  } else if (profiles_imported > 1) {
    message = base::StringPrintf(
        "Imported %d profiles (%d bookmarks, %d history items, %d spaces) "
        "from %s.",
        profiles_imported, bookmarks_imported, history_imported,
        spaces_imported, data.display_name.c_str());
  } else {
    message = base::StringPrintf(
        "Imported %d bookmarks, %d history items, and %d spaces from %s.",
        bookmarks_imported, history_imported, spaces_imported,
        data.display_name.c_str());
  }

  base::DictValue res;
  res.Set("ok", true);
  res.Set("source", data.source);
  res.Set("bookmarksImported", bookmarks_imported);
  res.Set("historyImported", history_imported);
  res.Set("spacesImported", spaces_imported);
  res.Set("profilesImported", profiles_imported);
  res.Set("importedProfiles", std::move(imported_profiles_summary));
  res.Set("message", message);
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleGetAboutInfo(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  base::DictValue info;
  info.Set("appVersion", CurrentAssAppVersion());
  info.Set("buildChannel", "Official");
  info.Set("chromiumVersion", std::string(version_info::GetVersionNumber()));
  info.Set("platform", "macOS");
#if defined(ARCH_CPU_ARM64)
  info.Set("arch", "Apple Silicon");
#elif defined(ARCH_CPU_X86_64)
  info.Set("arch", "Intel x86_64");
#else
  info.Set("arch", "macOS");
#endif
  info.Set("license", "BSD-3-Clause");
  info.Set("updaterPolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
  info.Set("mtc", GetMtcTrustStatusDict());
  info.Set("updater", GetUpdaterStatusDict(Profile::FromWebUI(web_ui())));
  ResolveJavascriptCallback(args[0], base::Value(std::move(info)));
}

void AssWebUIMessageHandler::HandleAboutOpenSettings(
    const base::ListValue &args) {
  AllowJavascript();
  BrowserWindowInterface *b = ResolveOwningBrowser();
  // Resolve BEFORE opening Settings: OpenOrFocusAssPage destroys the active
  // About AssModalWidget synchronously and frees `this`.
  if (!args.empty() && args[0].is_string()) {
    ResolveJavascriptCallback(args[0], base::Value(true));
  }
  if (b) {
    OpenOrFocusAssPage(b, "settings");
  }
}

void AssWebUIMessageHandler::HandleGetInstalledBrowsers(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  ResolveJavascriptCallback(args[0], base::Value(DetectInstalledBrowsers()));
}

void AssWebUIMessageHandler::HandleOpenNewProfileWindow(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!b) {
    RejectJavascriptCallback(args[0], base::Value("browser window unavailable"));
    return;
  }
  chrome::ExecuteCommand(b, IDC_ASS_NEW_PROFILE_WINDOW);
  base::DictValue res;
  res.Set("ok", true);
  ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleClearBrowsingData(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  const base::DictValue &opts = args[1].GetDict();
  uint64_t remove_mask = 0;
  if (opts.FindBool("cache").value_or(false)) {
    remove_mask |= content::BrowsingDataRemover::DATA_TYPE_CACHE;
  }
  if (opts.FindBool("cookies").value_or(false)) {
    remove_mask |= content::BrowsingDataRemover::DATA_TYPE_COOKIES |
                   content::BrowsingDataRemover::DATA_TYPE_DOM_STORAGE;
  }
  if (opts.FindBool("history").value_or(false)) {
    remove_mask |= chrome_browsing_data_remover::DATA_TYPE_HISTORY;
  }
  if (remove_mask == 0) {
    RejectJavascriptCallback(args[0],
                             base::Value("Select at least one data type."));
    return;
  }
  content::BrowsingDataRemover *remover =
      profile ? profile->GetBrowsingDataRemover() : nullptr;
  if (!remover) {
    RejectJavascriptCallback(args[0],
                             base::Value("Browsing data remover unavailable."));
    return;
  }
  auto obs = std::make_unique<ClearDataObserver>(
      remover, args[0].GetString(),
      base::BindOnce(&AssWebUIMessageHandler::OnClearBrowsingDataDone,
                     weak_factory_.GetWeakPtr()));
  ClearDataObserver *obs_ptr = obs.get();
  clear_data_observers_.push_back(std::move(obs));
  remover->RemoveAndReply(base::Time(), base::Time::Max(), remove_mask,
                          chrome_browsing_data_remover::ALL_ORIGIN_TYPES,
                          obs_ptr);
}

void AssWebUIMessageHandler::OnClearBrowsingDataDone(
    ClearDataObserver *done_obs, std::string callback_id,
    uint64_t failed_data_types) {
  std::erase_if(clear_data_observers_,
                [done_obs](const std::unique_ptr<ClearDataObserver> &item) {
                  return item.get() == done_obs;
                });
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (failed_data_types != 0) {
    RejectJavascriptCallback(
        base::Value(callback_id),
        base::Value("Some browsing data could not be cleared."));
    return;
  }
  base::DictValue res;
  res.Set("ok", true);
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleSetDefaultBrowser(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  std::string callback_id = args[0].GetString();
  auto worker = base::MakeRefCounted<shell_integration::DefaultBrowserWorker>();
  worker->StartSetAsDefault(base::BindOnce(
      [](base::WeakPtr<AssWebUIMessageHandler> self, std::string cb_id,
         shell_integration::DefaultWebClientState state) {
        if (!self || !self->IsJavascriptAllowed()) return;
        std::string s = "unknown";
        if (state == shell_integration::IS_DEFAULT) {
          s = "default";
        } else if (state == shell_integration::NOT_DEFAULT ||
                   state == shell_integration::OTHER_MODE_IS_DEFAULT) {
          s = "not_default";
        }
        base::DictValue res;
        res.Set("state", s);
        self->ResolveJavascriptCallback(base::Value(cb_id),
                                        base::Value(std::move(res)));
      },
      weak_factory_.GetWeakPtr(), std::move(callback_id)));
}

void AssWebUIMessageHandler::HandleChooseDownloadDir(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  if (select_file_dialog_) {
    select_file_dialog_->ListenerDestroyed();
    select_file_dialog_.reset();
  }
  pending_download_dir_callback_ = args[0].GetString();
  select_file_dialog_ = ui::SelectFileDialog::Create(this, nullptr);
  base::FilePath default_path;
  if (PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
      prefs && prefs->FindPreference(prefs::kDownloadDefaultDirectory)) {
    default_path = prefs->GetFilePath(prefs::kDownloadDefaultDirectory);
  }
  gfx::NativeWindow owning_window =
      web_ui()->GetWebContents()
          ? web_ui()->GetWebContents()->GetTopLevelNativeWindow()
          : gfx::NativeWindow();
  select_file_dialog_->SelectFile(
      ui::SelectFileDialog::SELECT_FOLDER, std::u16string(), default_path,
      nullptr, 0, base::FilePath::StringType(), owning_window);
}

void AssWebUIMessageHandler::FileSelected(const ui::SelectedFileInfo &file,
                                          int /*index*/) {
  select_file_dialog_.reset();
  std::string cb_id = std::move(pending_download_dir_callback_);
  pending_download_dir_callback_.clear();
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (prefs && prefs->FindPreference(prefs::kDownloadDefaultDirectory)) {
    prefs->SetFilePath(prefs::kDownloadDefaultDirectory, file.path());
  }
  if (!cb_id.empty() && IsJavascriptAllowed()) {
    std::string display = file.path().AsUTF8Unsafe();
    if (const char *home = std::getenv("HOME"); home && home[0] != '\0') {
      const std::string home_str(home);
      if (display == home_str) {
        display = "~";
      } else if (base::StartsWith(display, home_str + "/")) {
        display = "~" + display.substr(home_str.size());
      }
    }
    base::DictValue res;
    res.Set("download_dir", display);
    ResolveJavascriptCallback(base::Value(cb_id), base::Value(std::move(res)));
  }
}

void AssWebUIMessageHandler::FileSelectionCanceled() {
  select_file_dialog_.reset();
  std::string cb_id = std::move(pending_download_dir_callback_);
  pending_download_dir_callback_.clear();
  if (!cb_id.empty() && IsJavascriptAllowed()) {
    RejectJavascriptCallback(base::Value(cb_id), base::Value("cancelled"));
  }
}

namespace {

int64_t ComputeDirSizeBounded(const base::FilePath &dir, int *files_seen) {
  int64_t total = 0;
  if (!base::DirectoryExists(dir)) return 0;
  base::FileEnumerator e(dir, true, base::FileEnumerator::FILES);
  for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
    if (++(*files_seen) > 12000) break;
    total += e.GetInfo().GetSize();
  }
  return total;
}

int64_t SafeFileSize(const base::FilePath &p) {
  std::optional<int64_t> sz = base::GetFileSize(p);
  return sz.value_or(0);
}

base::DictValue ComputeProfileStorageUsage(base::FilePath profile_dir) {
  int files_seen = 0;
  int64_t cache_bytes = 0;
  for (const char *sub : {"Cache", "Code Cache", "GPUCache", "DawnWebGPUCache",
                          "GrShaderCache"}) {
    cache_bytes += ComputeDirSizeBounded(profile_dir.AppendASCII(sub),
                                         &files_seen);
  }
  int64_t site_data_bytes = 0;
  for (const char *sub : {"Local Storage", "Session Storage", "IndexedDB",
                          "Service Worker", "File System", "Storage",
                          "WebStorage"}) {
    site_data_bytes += ComputeDirSizeBounded(profile_dir.AppendASCII(sub),
                                             &files_seen);
  }
  site_data_bytes += SafeFileSize(profile_dir.AppendASCII("Cookies"));
  site_data_bytes += SafeFileSize(profile_dir.AppendASCII("Cookies-journal"));
  site_data_bytes +=
      SafeFileSize(profile_dir.AppendASCII("Network").AppendASCII("Cookies"));

  int64_t history_bytes = 0;
  for (const char *f : {"History", "History-journal", "Favicons",
                        "Favicons-journal", "Top Sites", "Visited Links"}) {
    history_bytes += SafeFileSize(profile_dir.AppendASCII(f));
  }

  std::vector<std::pair<int64_t, std::string>> site_sizes;
  base::FilePath idb_dir = profile_dir.AppendASCII("IndexedDB");
  if (base::DirectoryExists(idb_dir)) {
    base::FileEnumerator e(idb_dir, false, base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
      std::string name = p.BaseName().AsUTF8Unsafe();
      std::string host = name;
      if (base::StartsWith(host, "https_")) host = host.substr(6);
      else if (base::StartsWith(host, "http_")) host = host.substr(5);
      size_t cut = host.find('_');
      if (cut != std::string::npos) host = host.substr(0, cut);
      if (host.empty() || host.find('.') == std::string::npos) continue;
      int local_seen = 0;
      int64_t sz = ComputeDirSizeBounded(p, &local_seen);
      if (sz > 0) site_sizes.emplace_back(sz, std::move(host));
    }
  }
  std::sort(site_sizes.begin(), site_sizes.end(),
            [](const auto &a, const auto &b) { return a.first > b.first; });
  base::ListValue sites;
  for (size_t i = 0; i < std::min<size_t>(site_sizes.size(), 12); ++i) {
    base::DictValue item;
    item.Set("host", site_sizes[i].second);
    item.Set("bytes", static_cast<double>(site_sizes[i].first));
    sites.Append(std::move(item));
  }

  base::DictValue out;
  out.Set("cache_bytes", static_cast<double>(cache_bytes));
  out.Set("site_data_bytes", static_cast<double>(site_data_bytes));
  out.Set("history_bytes", static_cast<double>(history_bytes));
  out.Set("total_bytes",
          static_cast<double>(cache_bytes + site_data_bytes + history_bytes));
  out.Set("sites", std::move(sites));
  return out;
}

}  // namespace

void AssWebUIMessageHandler::HandleGetStorageUsage(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile) {
    RejectJavascriptCallback(args[0], base::Value("profile unavailable"));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ComputeProfileStorageUsage, profile->GetPath()),
      base::BindOnce(&AssWebUIMessageHandler::OnStorageUsageComputed,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnStorageUsageComputed(std::string callback_id,
                                                    base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(result)));
}

void AssWebUIMessageHandler::HandleClearSiteDataForHost(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile) || !profile) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  const std::string host = SanitizeChromeText(args[1].GetString(), 253);
  if (host.empty()) {
    RejectJavascriptCallback(args[0], base::Value("invalid host"));
    return;
  }
  content::BrowsingDataRemover *remover = profile->GetBrowsingDataRemover();
  if (!remover) {
    RejectJavascriptCallback(args[0], base::Value("remover unavailable"));
    return;
  }
  auto filter = content::BrowsingDataFilterBuilder::Create(
      content::BrowsingDataFilterBuilder::Mode::kDelete);
  filter->AddRegisterableDomain(host);
  auto obs = std::make_unique<ClearDataObserver>(
      remover, args[0].GetString(),
      base::BindOnce(&AssWebUIMessageHandler::OnClearBrowsingDataDone,
                     weak_factory_.GetWeakPtr()));
  ClearDataObserver *obs_ptr = obs.get();
  clear_data_observers_.push_back(std::move(obs));
  remover->RemoveWithFilterAndReply(
      base::Time(), base::Time::Max(),
      content::BrowsingDataRemover::DATA_TYPE_COOKIES |
          content::BrowsingDataRemover::DATA_TYPE_DOM_STORAGE |
          content::BrowsingDataRemover::DATA_TYPE_CACHE,
      chrome_browsing_data_remover::ALL_ORIGIN_TYPES, std::move(filter),
      obs_ptr);
}

void AssWebUIMessageHandler::HandleGetPermissionExceptions(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  HostContentSettingsMap *hcsm =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  auto ct = PermissionContentSettingsTypeForKey(args[1].GetString());
  if (!hcsm || !ct) {
    ResolveJavascriptCallback(args[0], base::Value(base::ListValue()));
    return;
  }
  ContentSettingsForOneType entries =
      hcsm->GetSettingsForOneType(static_cast<ContentSettingsType>(*ct));
  base::ListValue out;
  for (const auto &entry : entries) {
    if (entry.primary_pattern == ContentSettingsPattern::Wildcard() &&
        entry.secondary_pattern == ContentSettingsPattern::Wildcard()) {
      continue;
    }
    if (entry.source != content_settings::ProviderType::kPrefProvider) {
      continue;
    }
    base::DictValue item;
    item.Set("origin", entry.primary_pattern.ToString());
    item.Set("setting", PermissionSettingToString(
                            static_cast<int>(entry.GetContentSetting())));
    out.Append(std::move(item));
    if (out.size() >= 64) break;
  }
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleRemovePermissionException(
    const base::ListValue &args) {
  if (args.size() < 3 || !args[0].is_string() || !args[1].is_string() ||
      !args[2].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  HostContentSettingsMap *hcsm =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  auto ct = PermissionContentSettingsTypeForKey(args[1].GetString());
  if (!hcsm || !ct) {
    RejectJavascriptCallback(args[0], base::Value("invalid permission"));
    return;
  }
  ContentSettingsPattern primary =
      ContentSettingsPattern::FromString(args[2].GetString());
  if (!primary.IsValid()) {
    RejectJavascriptCallback(args[0], base::Value("invalid origin"));
    return;
  }
  hcsm->SetContentSettingCustomScope(
      primary, ContentSettingsPattern::Wildcard(),
      static_cast<ContentSettingsType>(*ct), CONTENT_SETTING_DEFAULT);
  base::DictValue ok;
  ok.Set("ok", true);
  ResolveJavascriptCallback(args[0], base::Value(std::move(ok)));
}

void AssWebUIMessageHandler::HandleOpenNativePage(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  std::string page;
  std::string hash;
  if (args[1].is_string()) {
    page = args[1].GetString();
  } else if (args[1].is_dict()) {
    if (const std::string *p = args[1].GetDict().FindString("page")) {
      page = *p;
    }
    if (const std::string *h = args[1].GetDict().FindString("hash");
        h && h->starts_with("#") && h->size() <= 64) {
      hash = *h;
    }
  } else {
    return;
  }
  if (page == "theme" || page == "extensions") {
    BrowserWindowInterface *b = ResolveOwningBrowser();
    base::DictValue ok;
    ok.Set("ok", true);
    ResolveJavascriptCallback(base::Value(args[0].GetString()),
                              base::Value(std::move(ok)));
    if (b) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](BrowserWindowInterface *browser, std::string host,
                 std::string query) {
                if (ModalCallbacks().contains(browser)) {
                  OpenOrFocusAssPage(browser, host, query);
                }
              },
              b, page, hash));
    }
    return;
  }
  GURL target;
  if (page == "history") {
    target = GURL("chrome://ass-history/");
  } else if (page == "downloads") {
    target = GURL("chrome://ass-downloads/");
  } else if (page == "passwords") {
    target = GURL("chrome://ass-settings/#passwords");
  } else {
    RejectJavascriptCallback(args[0], base::Value("unknown page"));
    return;
  }
  OpenUrlInOwningBrowser(target, /*new_tab=*/true);
  DismissIfModal();
  base::DictValue ok;
  ok.Set("ok", true);
  ResolveJavascriptCallback(base::Value(args[0].GetString()),
                            base::Value(std::move(ok)));
}

void AssWebUIMessageHandler::RequestPasswordsRefresh(std::string callback_id) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  scoped_refptr<password_manager::PasswordStoreInterface> store =
      profile ? ProfilePasswordStoreFactory::GetForProfile(
                    profile, ServiceAccessType::EXPLICIT_ACCESS)
              : nullptr;
  if (!store) {
    pending_password_callbacks_.push_back(std::move(callback_id));
    auto cbs = std::move(pending_password_callbacks_);
    pending_password_callbacks_.clear();
    for (const std::string &cb : cbs) {
      base::DictValue out;
      out.Set("logins", base::ListValue());
      ResolveJavascriptCallback(base::Value(cb), base::Value(std::move(out)));
    }
    return;
  }
  pending_password_callbacks_.push_back(std::move(callback_id));
  store->GetAllLogins(weak_factory_.GetWeakPtr());
}

void AssWebUIMessageHandler::HandlePasswordsList(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  RequestPasswordsRefresh(args[0].GetString());
}

void AssWebUIMessageHandler::HandlePasswordsReveal(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile) || !profile) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  if (pending_password_removal_.has_value()) {
    RejectJavascriptCallback(args[0],
                             base::Value("password update already in progress"));
    return;
  }
  const base::DictValue &req = args[1].GetDict();
  const std::string *realm = req.FindString("signon_realm");
  const std::string *user = req.FindString("username");
  const bool blocked = req.FindBool("blocked_by_user").value_or(false);
  if (!realm || realm->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing signon_realm"));
    return;
  }
#if BUILDFLAG(IS_MAC)
  RequestMacOsPasswordAuth(
      "reveal a saved password in Ass",
      base::BindOnce(&AssWebUIMessageHandler::OnPasswordRevealAuthed,
                     weak_factory_.GetWeakPtr(), args[0].GetString(), *realm,
                     user ? *user : std::string(), blocked));
#else
  RejectJavascriptCallback(args[0],
                           base::Value("OS authentication unavailable"));
#endif
}

void AssWebUIMessageHandler::OnPasswordRevealAuthed(std::string callback_id,
                                                    std::string signon_realm,
                                                    std::string username,
                                                    bool blocked_by_user,
                                                    bool authenticated) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (!authenticated) {
    RejectJavascriptCallback(
        base::Value(callback_id),
        base::Value("macOS authentication cancelled or failed"));
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile) || !profile) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("permission denied"));
    return;
  }
  scoped_refptr<password_manager::PasswordStoreInterface> store =
      ProfilePasswordStoreFactory::GetForProfile(
          profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!store) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("password store unavailable"));
    return;
  }
  PendingPasswordReveal rev;
  rev.callback_id = std::move(callback_id);
  rev.signon_realm = std::move(signon_realm);
  rev.username = std::move(username);
  rev.blocked_by_user = blocked_by_user;
  pending_password_reveals_.push_back(std::move(rev));
  store->GetAllLogins(weak_factory_.GetWeakPtr());
}

void AssWebUIMessageHandler::HandlePasswordsAdd(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile) || !profile) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  if (pending_password_removal_.has_value()) {
    RejectJavascriptCallback(args[0],
                             base::Value("password update already in progress"));
    return;
  }
  const base::DictValue &req = args[1].GetDict();
  const std::string *raw_origin = req.FindString("origin");
  const std::string *raw_user = req.FindString("username");
  const std::string *raw_pass = req.FindString("password");
  if (!raw_origin || !raw_pass || raw_pass->empty()) {
    RejectJavascriptCallback(args[0], base::Value("website and password required"));
    return;
  }
  std::string url_str(base::TrimWhitespaceASCII(*raw_origin, base::TRIM_ALL));
  if (!url_str.contains("://")) {
    url_str = "https://" + url_str;
  }
  GURL parsed(url_str);
  if (!parsed.is_valid() ||
      (!parsed.SchemeIs("https") && !parsed.SchemeIs("http"))) {
    RejectJavascriptCallback(args[0], base::Value("invalid website URL"));
    return;
  }
  scoped_refptr<password_manager::PasswordStoreInterface> store =
      ProfilePasswordStoreFactory::GetForProfile(
          profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!store) {
    RejectJavascriptCallback(args[0], base::Value("password store unavailable"));
    return;
  }
  password_manager::StoredCredential cred;
  cred.scheme = password_manager::PasswordForm::Scheme::kHtml;
  cred.url = parsed.DeprecatedGetOriginAsURL();
  cred.signon_realm = cred.url.spec();
  cred.username_value =
      base::UTF8ToUTF16(raw_user ? *raw_user : std::string());
  cred.password_value =
      password_manager::PasswordString(base::UTF8ToUTF16(*raw_pass));
  cred.date_created = base::Time::Now();
  cred.date_password_modified = cred.date_created;
  cred.in_store = password_manager::PasswordForm::Store::kProfileStore;
  cred.blocked_by_user = false;
  if (!profile->IsOffTheRecord() && profile->GetPrefs()) {
    const std::string active_profile_id =
        ResolveActiveSpaceProfileId(profile->GetPrefs());
    SetPasswordProfileId(profile->GetPrefs(), cred.signon_realm,
                         raw_user ? *raw_user : std::string(),
                         active_profile_id);
  }
  store->AddLogin(
      std::move(cred),
      base::BindOnce(&AssWebUIMessageHandler::RequestPasswordsRefresh,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::HandlePasswordsRemove(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_settings_writes_ || IsWelcomeLocked(profile) || !profile) {
    RejectJavascriptCallback(args[0], base::Value("permission denied"));
    return;
  }
  if (pending_password_removal_.has_value()) {
    RejectJavascriptCallback(args[0],
                             base::Value("password update already in progress"));
    return;
  }
  const base::DictValue &req = args[1].GetDict();
  const std::string *realm = req.FindString("signon_realm");
  const std::string *user = req.FindString("username");
  if (!realm || realm->empty()) {
    RejectJavascriptCallback(args[0], base::Value("missing signon_realm"));
    return;
  }
  scoped_refptr<password_manager::PasswordStoreInterface> store =
      ProfilePasswordStoreFactory::GetForProfile(
          profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!store) {
    RejectJavascriptCallback(args[0], base::Value("password store unavailable"));
    return;
  }
  PendingPasswordRemoval rem;
  rem.callback_id = args[0].GetString();
  rem.signon_realm = *realm;
  rem.username = user ? *user : std::string();
  rem.blocked_by_user = req.FindBool("blocked_by_user").value_or(false);
  pending_password_removal_ = std::move(rem);
  store->GetAllLogins(weak_factory_.GetWeakPtr());
}

void AssWebUIMessageHandler::OnGetPasswordStoreResultsOrErrorFrom(
    password_manager::PasswordStoreInterface *store,
    base::expected<std::vector<password_manager::StoredCredential>,
                   password_manager::PasswordStoreBackendError>
        results_or_error) {
  if (!IsJavascriptAllowed()) {
    pending_password_callbacks_.clear();
    pending_password_removal_.reset();
    pending_password_reveals_.clear();
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  const std::string active_profile_label =
      ResolveActiveSpaceProfileLabel(prefs);

  if (!pending_password_reveals_.empty()) {
    auto reveals = std::move(pending_password_reveals_);
    pending_password_reveals_.clear();
    for (const PendingPasswordReveal &rev : reveals) {
      bool found = false;
      std::string secret;
      if (results_or_error.has_value()) {
        for (const auto &cred : *results_or_error) {
          const std::string user_utf8 = base::UTF16ToUTF8(cred.username_value);
          if (cred.signon_realm == rev.signon_realm &&
              user_utf8 == rev.username &&
              cred.blocked_by_user == rev.blocked_by_user &&
              GetPasswordProfileId(prefs, cred.signon_realm, user_utf8) ==
                  active_profile_id) {
            secret = base::UTF16ToUTF8(cred.password_value.value());
            found = true;
            break;
          }
        }
      }
      if (found) {
        base::DictValue res;
        res.Set("password", secret);
        ResolveJavascriptCallback(base::Value(rev.callback_id),
                                  base::Value(std::move(res)));
      } else {
        RejectJavascriptCallback(base::Value(rev.callback_id),
                                 base::Value("saved credential not found"));
      }
    }
    if (!pending_password_removal_.has_value() &&
        pending_password_callbacks_.empty()) {
      return;
    }
  }
  if (pending_password_removal_.has_value()) {
    PendingPasswordRemoval rem = std::move(*pending_password_removal_);
    pending_password_removal_.reset();
    if (results_or_error.has_value() && store) {
      for (const auto &cred : *results_or_error) {
        const std::string user_utf8 = base::UTF16ToUTF8(cred.username_value);
        if (cred.signon_realm == rem.signon_realm &&
            user_utf8 == rem.username &&
            cred.blocked_by_user == rem.blocked_by_user &&
            GetPasswordProfileId(prefs, cred.signon_realm, user_utf8) ==
                active_profile_id) {
          store->RemoveLogin(FROM_HERE, cred);
          RemovePasswordProfileId(prefs, cred.signon_realm, user_utf8);
        }
      }
    }
    RequestPasswordsRefresh(std::move(rem.callback_id));
    return;
  }

  base::ListValue logins;
  if (results_or_error.has_value()) {
    auto &vec = *results_or_error;
    std::sort(vec.begin(), vec.end(),
              [](const password_manager::StoredCredential &a,
                 const password_manager::StoredCredential &b) {
                return a.signon_realm < b.signon_realm;
              });
    size_t idx = 0;
    for (const auto &cred : vec) {
      const std::string user_utf8 = base::UTF16ToUTF8(cred.username_value);
      if (GetPasswordProfileId(prefs, cred.signon_realm, user_utf8) !=
          active_profile_id) {
        continue;
      }
      base::DictValue item;
      item.Set("id", "pw-" + base::NumberToString(idx++));
      std::string origin = cred.url.is_valid() ? cred.url.DeprecatedGetOriginAsURL().spec()
                                               : cred.signon_realm;
      item.Set("origin", origin);
      item.Set("signon_realm", cred.signon_realm);
      item.Set("username", user_utf8);
      // Never push bulk plaintext passwords to WebUI; reveal single entries
      // only after macOS LocalAuthentication via `ass.passwords.reveal`.
      item.Set("has_password", !cred.password_value.value().empty());
      item.Set("blocked_by_user", cred.blocked_by_user);
      item.Set("date_created_ms",
               cred.date_created.InMillisecondsFSinceUnixEpoch());
      logins.Append(std::move(item));
      if (logins.size() >= 500) break;
    }
  }
  auto cbs = std::move(pending_password_callbacks_);
  pending_password_callbacks_.clear();
  for (const std::string &cb_id : cbs) {
    base::DictValue out;
    out.Set("logins", logins.Clone());
    out.Set("activeProfileId", active_profile_id);
    out.Set("activeProfileLabel", active_profile_label);
    ResolveJavascriptCallback(base::Value(cb_id), base::Value(std::move(out)));
  }
}

void AssWebUIMessageHandler::HandleFinishWelcome(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!allow_welcome_writes_ || IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  if (profile && profile->GetPrefs()) {
    profile->GetPrefs()->SetBoolean(kPrefWelcomeCompleted, true);
  }
  bool open_agents = false;
  if (args.size() >= 2 && args[1].is_dict()) {
    open_agents = args[1].GetDict().FindBool("open_agents").value_or(false);
  }
  base::DictValue res;
  res.Set("ok", true);
  res.Set("completed", true);
  res.Set("redirect",
          open_agents ? "chrome://ass-agents" : "chrome://ass-start");
  ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  BrowserWindowInterface *b = ResolveOwningBrowser();
  DismissIfModal();
  if (open_agents && b) {
    OpenOrFocusAssPage(b, "agents");
  }
}

void AssWebUIMessageHandler::HandleOpenCommandBar(const base::ListValue &) {
  if (BrowserWindowInterface *browser = ResolveOwningBrowser()) {
    chrome::ExecuteCommand(browser, IDC_FOCUS_LOCATION);
  }
}

void AssWebUIMessageHandler::PushThemeUpdate() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  base::DictValue dict = AssThemeConfig::FromProfile(profile).ToDict();
  dict.Set("isPrivate", profile && profile->IsOffTheRecord());
  FireWebUIListener("ass-theme-changed", base::Value(std::move(dict)));
}

void AssWebUIMessageHandler::PushStartBlend(const base::DictValue &blend) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  FireWebUIListener("ass-theme-blend", base::Value(blend.Clone()));
}

void AssWebUIMessageHandler::PushStartPrefsUpdate() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const std::string active_space =
      (prefs && profile && !profile->IsOffTheRecord())
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  base::DictValue art = ResolveSpaceStartArt(prefs, active_space);
  base::DictValue out;
  out.Set("space_id", active_space);
  SetStartArtFields(art, false, &out);
  out.Set("show_clock", prefs ? prefs->GetBoolean(kPrefStartShowClock) : false);
  out.Set("show_shortcuts",
          prefs ? prefs->GetBoolean(kPrefStartShowShortcuts) : true);
  FireWebUIListener("ass-start-prefs-changed", base::Value(std::move(out)));
  if (allow_settings_writes_) {
    PushSettingsUpdate();
  }
}

void AssWebUIMessageHandler::PushSettingsUpdate() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  FireWebUIListener("ass-settings-changed",
                    base::Value(BuildSettingsSnapshot(profile)));
}

void AssWebUIMessageHandler::PushHistoryChanged() {
  if (IsJavascriptAllowed() && allow_history_writes_) {
    FireWebUIListener("ass-history-changed", base::Value(true));
  }
}

void AssWebUIMessageHandler::PushSpacesChanged() {
  if (IsJavascriptAllowed() && allow_library_writes_) {
    Profile *profile = Profile::FromWebUI(web_ui());
    FireWebUIListener("ass-spaces-changed",
                      base::Value(BuildLibrarySpacesSnapshot(profile)));
  }
}

void AssWebUIMessageHandler::PushDownloadsUpdate() {
  if (!IsJavascriptAllowed() || !allow_downloads_writes_) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  FireWebUIListener("ass-downloads-changed",
                    base::Value(BuildDownloadsSnapshot(profile)));
}

// ---- Extensions ------------------------------------------------------------

base::DictValue
AssWebUIMessageHandler::BuildExtensionsSnapshot(Profile *profile) {
  base::DictValue out;
  base::ListValue list;
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    EnsureProfileExtensionsMigrated(profile);
    const std::string active_profile_id =
        ResolveActiveSpaceProfileId(profile->GetPrefs());
    const std::set<std::string> owned_ids =
        GetProfileExtensionIds(profile, active_profile_id);
    const std::set<std::string> disabled_ids =
        GetProfileDisabledExtensionIds(profile, active_profile_id);
    const std::vector<std::string> pinned_ids =
        GetProfilePinnedExtensionIds(profile, active_profile_id);
    std::set<std::string> pinned(pinned_ids.begin(), pinned_ids.end());
    auto *reg = extensions::ExtensionRegistry::Get(profile);
    if (reg) {
      const extensions::ExtensionSet installed =
          reg->GenerateInstalledExtensionsSet();
      for (const auto &ext : installed) {
        if (!ext ||
            extensions::Manifest::IsComponentLocation(ext->location()) ||
            !owned_ids.contains(ext->id())) {
          continue;
        }
        const bool is_enabled =
            !disabled_ids.contains(ext->id()) &&
            !reg->blocklisted_extensions().Contains(ext->id()) &&
            !reg->blocked_extensions().Contains(ext->id());
        base::DictValue item;
        item.Set("id", ext->id());
        item.Set("name", SanitizeChromeText(ext->name(), 80));
        std::string sn =
            ext->short_name().empty() ? ext->name() : ext->short_name();
        item.Set("shortName", SanitizeChromeText(sn, 24));
        item.Set("version", SanitizeChromeText(ext->VersionString(), 32));
        const std::string *desc =
            ext->manifest() ? ext->manifest()->FindStringPath("description")
                            : nullptr;
        item.Set("description",
                 desc ? SanitizeChromeText(*desc, 200) : std::string());
        item.Set("enabled", is_enabled);
        item.Set("pinned", pinned.contains(ext->id()));
        item.Set("iconUrl", BestExtensionIconUrl(ext.get(), 48));
        GURL home = extensions::ManifestURL::GetHomepageURL(ext.get());
        item.Set("homepageUrl", home.is_valid() ? home.spec() : "");
        item.Set("mayDisable",
                 !extensions::Manifest::IsPolicyLocation(ext->location()));
        list.Append(std::move(item));
      }
    }
  }
  out.Set("extensions", std::move(list));
  out.Set("storeUrl", "https://chromewebstore.google.com/");
  out.Set("allowMv2", profile && !profile->IsOffTheRecord() &&
                          profile->GetPrefs() &&
                          profile->GetPrefs()->GetBoolean(
                              kPrefExtensionsAllowMv2));
  return out;
}

void AssWebUIMessageHandler::HandleExtensionsList(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  ResolveJavascriptCallback(args[0], base::Value(BuildExtensionsSnapshot(
                                         Profile::FromWebUI(web_ui()))));
}

void AssWebUIMessageHandler::HandleExtensionSetEnabled(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  std::optional<bool> enabled = args[1].GetDict().FindBool("enabled");
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() || !id ||
      !enabled) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  SetProfileExtensionEnabled(profile, active_profile_id, *id, *enabled);
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildExtensionsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleExtensionSetPinned(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  std::optional<bool> pin = args[1].GetDict().FindBool("pinned");
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() || !id ||
      !pin) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  SetProfileExtensionPinned(profile, active_profile_id, *id, *pin);
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildExtensionsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleExtensionUninstall(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() || !id) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  bool still_owned_elsewhere = false;
  RemoveExtensionFromProfile(profile, active_profile_id, *id,
                             &still_owned_elsewhere);
  if (still_owned_elsewhere) {
    SyncExtensionsForActiveProfile(profile);
  } else if (auto *registrar = extensions::ExtensionRegistrar::Get(profile)) {
    registrar->UninstallExtension(
        *id, extensions::UNINSTALL_REASON_USER_INITIATED, nullptr);
  }
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildExtensionsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleExtensionOpenStore(const base::ListValue &) {
  // Resolves owning browser whether `ass://extensions` or `ass://library` is
  // hosted inside AssModalWidget or inside a tab, opens Chrome Web Store in a
  // real tab in the active Space, and dismisses the modal immediately.
  OpenUrlInOwningBrowser(GURL("https://chromewebstore.google.com/"),
                         /*new_tab=*/true);
}

// ---- History ---------------------------------------------------------------

void AssWebUIMessageHandler::HandleHistoryQuery(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  std::string raw_query;
  int max_count = 200;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *q = args[1].GetDict().FindString("query")) {
      raw_query = std::string(base::TrimWhitespaceASCII(*q, base::TRIM_ALL));
    }
    if (std::optional<int> lim = args[1].GetDict().FindInt("maxCount")) {
      max_count = std::clamp(*lim, 1, 500);
    }
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const bool is_private = profile && profile->IsOffTheRecord();
  history::HistoryService *hs =
      (profile && !is_private)
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;
  if (!hs) {
    base::DictValue out;
    out.Set("entries", base::ListValue());
    out.Set("isPrivate", is_private);
    out.Set("hasMore", false);
    ResolveJavascriptCallback(base::Value(callback_id),
                              base::Value(std::move(out)));
    return;
  }
  history_query_tracker_.TryCancelAll();
  history::QueryOptions opts;
  opts.max_count = std::min(max_count * 4, 1000);
  opts.duplicate_policy = history::QueryOptions::REMOVE_DUPLICATES_PER_DAY;
  hs->QueryHistory(base::UTF8ToUTF16(raw_query), opts,
                   base::BindOnce(&AssWebUIMessageHandler::OnHistoryQueryDone,
                                  weak_factory_.GetWeakPtr(), callback_id,
                                  max_count),
                   &history_query_tracker_);
}

void AssWebUIMessageHandler::OnHistoryQueryDone(std::string callback_id,
                                                int max_count,
                                                history::QueryResults results) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  const std::string active_profile_label =
      ResolveActiveSpaceProfileLabel(prefs);
  ProfileHistoryFilter history_filter =
      ProfileHistoryFilter::Build(prefs, active_profile_id);
  const base::Time today_midnight = base::Time::Now().LocalMidnight();
  const base::Time yesterday_midnight = today_midnight - base::Days(1);
  base::ListValue entries;
  bool has_more = false;
  for (const auto &row : results) {
    const GURL &u = row.url();
    if (!u.is_valid() ||
        (u.SchemeIs("chrome") &&
         (u.host() == kChromeChromeHost || u.host() == kChromeCmdkHost ||
          u.host() == kChromePopoverHost))) {
      continue;
    }
    if (!history_filter.Allows(u)) {
      continue;
    }
    if (entries.size() >= static_cast<size_t>(max_count)) {
      has_more = true;
      break;
    }
    const base::Time vt = row.visit_time();
    std::string group = "earlier";
    std::string group_label = "Earlier";
    std::string date_label;
    if (vt >= today_midnight) {
      group = "today";
      group_label = "Today";
      date_label = "Today";
    } else if (vt >= yesterday_midnight) {
      group = "yesterday";
      group_label = "Yesterday";
      date_label = "Yesterday";
    } else if (!vt.is_null()) {
      date_label = SanitizeChromeText(
          base::UTF16ToUTF8(base::TimeFormatShortDate(vt)), 48);
    }
    base::Time::Exploded ex{};
    vt.LocalExplode(&ex);
    std::string date_key = ex.HasValidValues()
                               ? base::StringPrintf("%04d-%02d-%02d", ex.year,
                                                    ex.month, ex.day_of_month)
                               : std::string();
    std::string time_label =
        vt.is_null()
            ? std::string()
            : SanitizeChromeText(
                  base::UTF16ToUTF8(base::TimeFormatTimeOfDay(vt)), 32);

    base::DictValue item;
    item.Set("url", u.spec());
    item.Set("title", SanitizeChromeText(base::UTF16ToUTF8(row.title()), 160));
    item.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96)
                                  : (u.SchemeIsFile() ? "Local file" : ""));
    item.Set("visitTimeMs", vt.InMillisecondsFSinceUnixEpoch());
    item.Set("dateKey", date_key);
    item.Set("group", group);
    item.Set("groupLabel", group_label);
    item.Set("dateLabel", date_label);
    item.Set("timeLabel", time_label);
    item.Set("visitCount", row.visit_count());
    const std::string fav2 = BuildFavicon2Url(profile, u);
    if (!fav2.empty()) {
      item.Set("favicon2Url", fav2);
    }
    entries.Append(std::move(item));
  }
  base::DictValue out;
  out.Set("entries", std::move(entries));
  out.Set("isPrivate", false);
  out.Set("hasMore", has_more);
  out.Set("activeProfileId", active_profile_id);
  out.Set("activeProfileLabel", active_profile_label);
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleHistoryOpen(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw_url = args[0].GetDict().FindString("url");
  if (!raw_url || raw_url->empty()) {
    return;
  }
  GURL target(*raw_url);
  const bool allowed_scheme =
      target.is_valid() &&
      (target.SchemeIsHTTPOrHTTPS() || target.SchemeIsFile() ||
       target.SchemeIs(kAssScheme) ||
       (target.SchemeIs("chrome") && target.host() != kChromeChromeHost &&
        target.host() != kChromeCmdkHost &&
        target.host() != kChromePopoverHost));
  if (!allowed_scheme) {
    return;
  }
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(false);
  OpenUrlInOwningBrowser(target, new_tab);
}

void AssWebUIMessageHandler::HandleHistoryDeleteItem(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *raw_url = args[1].GetDict().FindString("url");
  GURL target = raw_url ? GURL(*raw_url) : GURL();
  history::HistoryService *hs =
      (profile && !profile->IsOffTheRecord())
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;
  if (!hs || !target.is_valid()) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("invalid history entry"));
    return;
  }
  bool owned_elsewhere = false;
  if (PrefService *prefs = profile->GetPrefs()) {
    const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
    RemoveHistoryUrlFromProfile(prefs, active_profile_id, target,
                                &owned_elsewhere);
  }
  if (owned_elsewhere) {
    PushHistoryChanged();
    OnHistoryMutationDone(callback_id);
    return;
  }
  std::optional<double> visit_ms = args[1].GetDict().FindDouble("visitTimeMs");
  auto done_cb = base::BindOnce(&AssWebUIMessageHandler::OnHistoryMutationDone,
                                weak_factory_.GetWeakPtr(), callback_id);
  if (visit_ms && std::isfinite(*visit_ms) && *visit_ms > 0.0) {
    base::Time vt = base::Time::FromMillisecondsSinceUnixEpoch(
        static_cast<int64_t>(*visit_ms));
    history::ExpireHistoryArgs exp;
    exp.urls.insert(target);
    exp.SetTimeRangeForOneDay(vt);
    hs->ExpireHistory({exp}, std::move(done_cb), &history_query_tracker_);
  } else {
    hs->ExpireHistoryBetween({target}, std::nullopt, base::Time(),
                             base::Time::Max(), /*user_initiated=*/true,
                             std::move(done_cb), &history_query_tracker_);
  }
}

void AssWebUIMessageHandler::OnHistoryMutationDone(std::string callback_id) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  base::DictValue res;
  res.Set("ok", true);
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(res)));
}


void AssWebUIMessageHandler::HandleHistoryClearAll(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord()) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("history unavailable"));
    return;
  }
  const std::string *range_ptr = args[1].GetDict().FindString("range");
  const std::string range = range_ptr ? *range_ptr : "all";
  base::Time begin_time;
  const base::Time now = base::Time::Now();
  if (range == "hour") {
    begin_time = now - base::Hours(1);
  } else if (range == "day") {
    begin_time = now - base::Days(1);
  } else if (range == "week") {
    begin_time = now - base::Days(7);
  } else if (range == "all") {
    begin_time = base::Time();
  } else {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("invalid range"));
    return;
  }
  if (range == "all" && profile->GetPrefs()) {
    const std::string active_profile_id =
        ResolveActiveSpaceProfileId(profile->GetPrefs());
    std::vector<GURL> exclusive_urls =
        ClearProfileHistoryIndex(profile->GetPrefs(), active_profile_id);
    if (active_profile_id != "personal") {
      history::HistoryService *hs = HistoryServiceFactory::GetForProfile(
          profile, ServiceAccessType::EXPLICIT_ACCESS);
      if (hs && !exclusive_urls.empty()) {
        std::set<GURL> to_expire(exclusive_urls.begin(), exclusive_urls.end());
        hs->ExpireHistoryBetween(
            to_expire, std::nullopt, base::Time(), base::Time::Max(),
            /*user_initiated=*/true,
            base::BindOnce(&AssWebUIMessageHandler::OnHistoryMutationDone,
                           weak_factory_.GetWeakPtr(), callback_id),
            &history_query_tracker_);
        return;
      }
      PushHistoryChanged();
      OnHistoryMutationDone(callback_id);
      return;
    }
  }
  content::BrowsingDataRemover *remover = profile->GetBrowsingDataRemover();
  if (!remover) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("browsing data remover unavailable"));
    return;
  }
  auto obs = std::make_unique<ClearDataObserver>(
      remover, callback_id,
      base::BindOnce(&AssWebUIMessageHandler::OnClearBrowsingDataDone,
                     weak_factory_.GetWeakPtr()));
  ClearDataObserver *obs_ptr = obs.get();
  clear_data_observers_.push_back(std::move(obs));
  remover->RemoveAndReply(begin_time, base::Time::Max(),
                          chrome_browsing_data_remover::DATA_TYPE_HISTORY,
                          chrome_browsing_data_remover::ALL_ORIGIN_TYPES,
                          obs_ptr);
}

// ---- Downloads -------------------------------------------------------------

base::DictValue
AssWebUIMessageHandler::BuildDownloadsSnapshot(Profile *profile) {
  base::DictValue out;
  base::ListValue list;
  if (content::DownloadManager *dm =
          profile ? profile->GetDownloadManager() : nullptr) {
    content::DownloadManager::DownloadVector items;
    dm->GetAllDownloads(&items);
    std::vector<download::DownloadItem *> sorted;
    sorted.reserve(items.size());
    for (download::DownloadItem *item : items) {
      if (item && !item->IsTransient()) {
        sorted.push_back(item);
      }
    }
    std::sort(
        sorted.begin(), sorted.end(),
        [](const download::DownloadItem *a, const download::DownloadItem *b) {
          if (a->GetStartTime() != b->GetStartTime()) {
            return a->GetStartTime() > b->GetStartTime();
          }
          return a->GetId() > b->GetId();
        });

    const base::Time today_midnight = base::Time::Now().LocalMidnight();
    const base::Time yesterday_midnight = today_midnight - base::Days(1);

    for (download::DownloadItem *item : sorted) {
      const auto st = item->GetState();
      std::string state_str = "interrupted";
      if (st == download::DownloadItem::IN_PROGRESS) {
        state_str = item->IsPaused() ? "paused" : "in_progress";
      } else if (st == download::DownloadItem::COMPLETE) {
        state_str = "complete";
      } else if (st == download::DownloadItem::CANCELLED) {
        state_str = "cancelled";
      }

      base::FilePath fn = item->GetFileNameToReportUser().BaseName();
      if (fn.empty()) {
        fn = item->GetTargetFilePath().BaseName();
      }
      std::string filename = SanitizeChromeText(fn.AsUTF8Unsafe(), 140);
      if (filename.empty()) {
        filename = "Download";
      }

      const GURL &u = item->GetURL();
      const bool show_url =
          u.is_valid() && !item->IsUrlTruncated() && u.spec().size() <= 512;
      const base::Time start = item->GetStartTime();
      std::string time_label =
          start.is_null()
              ? std::string()
              : SanitizeChromeText(
                    base::UTF16ToUTF8(base::TimeFormatTimeOfDay(start)), 32);
      std::string date_label;
      if (!start.is_null()) {
        if (start >= today_midnight) {
          date_label = "Today";
        } else if (start >= yesterday_midnight) {
          date_label = "Yesterday";
        } else {
          date_label = SanitizeChromeText(
              base::UTF16ToUTF8(base::TimeFormatShortDate(start)), 48);
        }
      }

      const bool is_dangerous = item->IsDangerous();
      const bool is_insecure = item->IsInsecure();
      const bool removed = item->GetFileExternallyRemoved();
      std::string danger_label;
      if (is_dangerous) {
        danger_label = "Dangerous file blocked";
      } else if (is_insecure) {
        danger_label = "Insecure download blocked";
      }
      std::string interrupt_reason;
      if (st == download::DownloadItem::INTERRUPTED) {
        interrupt_reason = SanitizeChromeText(
            download::DownloadInterruptReasonToString(item->GetLastReason()),
            80);
      }

      base::DictValue d;
      d.Set("id", static_cast<int>(item->GetId()));
      d.Set("guid", item->GetGuid());
      d.Set("filename", filename);
      d.Set("url", show_url ? SanitizeChromeText(u.spec(), 512) : "");
      d.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96) : "");
      d.Set("mimeType", SanitizeChromeText(item->GetMimeType(), 64));
      d.Set("state", state_str);
      d.Set("receivedBytes", static_cast<double>(item->GetReceivedBytes()));
      d.Set("totalBytes", static_cast<double>(item->GetTotalBytes()));
      d.Set("percent", item->PercentComplete());
      d.Set("speedBytesPerSec", static_cast<double>(item->CurrentSpeed()));
      d.Set("startTimeMs", start.InMillisecondsFSinceUnixEpoch());
      d.Set("timeLabel", time_label);
      d.Set("dateLabel", date_label);
      d.Set("fileExternallyRemoved", removed);
      d.Set("isDangerous", is_dangerous);
      d.Set("isInsecure", is_insecure);
      d.Set("dangerLabel", danger_label);
      d.Set("interruptReason", interrupt_reason);
      d.Set("canOpen", st == download::DownloadItem::COMPLETE &&
                           !is_dangerous && !is_insecure && !removed &&
                           item->CanOpenDownload());
      d.Set("canShowInFolder", st == download::DownloadItem::COMPLETE &&
                                   !is_dangerous && !removed &&
                                   item->CanShowInFolder());
      d.Set("canResume", item->CanResume());
      list.Append(std::move(d));
    }
  }
  out.Set("items", std::move(list));
  return out;
}

download::DownloadItem *
AssWebUIMessageHandler::FindDownloadFromArgs(Profile *profile,
                                             const base::ListValue &args) {
  if (!profile || args.size() < 2 || !args[1].is_dict()) {
    return nullptr;
  }
  std::optional<int> id = args[1].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return nullptr;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  return dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
}

void AssWebUIMessageHandler::HandleDownloadsList(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  ResolveJavascriptCallback(args[0], base::Value(BuildDownloadsSnapshot(
                                         Profile::FromWebUI(web_ui()))));
}

void AssWebUIMessageHandler::HandleDownloadsOpen(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->GetState() == download::DownloadItem::COMPLETE &&
      !item->IsDangerous() && !item->IsInsecure() &&
      !item->GetFileExternallyRemoved() && item->CanOpenDownload()) {
    item->OpenDownload();
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsReveal(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->GetState() == download::DownloadItem::COMPLETE &&
      !item->IsDangerous() && !item->GetFileExternallyRemoved() &&
      item->CanShowInFolder()) {
    item->ShowDownloadInShell();
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsPause(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->GetState() == download::DownloadItem::IN_PROGRESS &&
      !item->IsPaused()) {
    item->Pause();
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsResume(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->CanResume()) {
    item->Resume(/*user_resume=*/true);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsCancel(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->GetState() == download::DownloadItem::IN_PROGRESS ||
      item->GetState() == download::DownloadItem::INTERRUPTED) {
    item->Cancel(/*user_cancel=*/true);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsRemove(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(args[0], base::Value("download not found"));
    return;
  }
  if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
    item->Cancel(/*user_cancel=*/true);
  }
  item->Remove();
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsClearCompleted(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (content::DownloadManager *dm =
          profile ? profile->GetDownloadManager() : nullptr) {
    content::DownloadManager::DownloadVector items;
    dm->GetAllDownloads(&items);
    std::vector<download::DownloadItem *> to_remove;
    for (download::DownloadItem *item : items) {
      if (item && !item->IsTransient() &&
          item->GetState() != download::DownloadItem::IN_PROGRESS) {
        to_remove.push_back(item);
      }
    }
    for (download::DownloadItem *item : to_remove) {
      item->Remove();
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

// ---- Library (Spaces Overview + Bookmarks) ---------------------------------

base::DictValue
AssWebUIMessageHandler::BuildLibrarySpacesSnapshot(Profile *profile) {
  base::DictValue out;
  const bool is_private = profile && profile->IsOffTheRecord();
  out.Set("isPrivate", is_private);
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;

  if (is_private) {
    out.Set("activeSpaceId", "private");
    base::ListValue spaces_list;
    base::DictValue priv;
    priv.Set("id", "private");
    priv.Set("name", "Private Session");
    priv.Set("icon", "shield");
    priv.Set("profileLabel", "Private");
    priv.Set("active", true);
    base::ListValue tabs_arr;
    if (BrowserWindowInterface *b = ResolveOwningBrowser();
        b && b->GetTabStripModel()) {
      TabStripModel *model = b->GetTabStripModel();
      const int active_index = model->active_index();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents *wc = model->GetWebContentsAt(i);
        if (!wc || IsAssBlankStartUrl(wc->GetVisibleURL())) {
          continue;
        }
        base::DictValue tab;
        const GURL &u = wc->GetVisibleURL();
        tab.Set("index", i);
        std::string title =
            SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
        tab.Set("title", title.empty() ? u.host() : title);
        tab.Set("url", u.is_valid() ? SanitizeChromeText(u.spec(), 256) : "");
        tab.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96) : "");
        tab.Set("active", i == active_index);
        tab.Set("pinned", model->IsTabPinned(i));
        std::string fav = EncodeFaviconDataUrl(wc);
        if (!fav.empty()) {
          tab.Set("favicon", fav);
        }
        tabs_arr.Append(std::move(tab));
      }
    }
    priv.Set("tabs", std::move(tabs_arr));
    spaces_list.Append(std::move(priv));
    out.Set("spaces", std::move(spaces_list));
    return out;
  }

  std::string active_space =
      prefs ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) : "personal";
  base::ListValue spaces = LoadSpacesListWithDraft(prefs);
  if (!HasSpaceId(spaces, active_space)) {
    active_space = "personal";
  }

  std::unordered_map<std::string, base::ListValue> tabs_by_space;
  std::set<std::string> awake_pin_ids;
  if (BrowserWindowInterface *b = ResolveOwningBrowser();
      b && b->GetTabStripModel()) {
    TabStripModel *model = b->GetTabStripModel();
    const int active_index = model->active_index();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const bool is_pinned = model->IsTabPinned(i);
      const GURL &u = wc->GetVisibleURL();
      if (!is_pinned && IsAssBlankStartUrl(u)) {
        continue;
      }
      const std::string sp_id = GetOrAssignTabSpace(wc, active_space);
      base::DictValue tab;
      tab.Set("index", i);
      const std::string pin_id = is_pinned ? GetTabPinId(wc) : std::string();
      if (!pin_id.empty()) {
        awake_pin_ids.insert(pin_id);
        tab.Set("pinId", pin_id);
      }
      tab.Set("dormant", false);
      std::string title =
          SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
      tab.Set("title",
              title.empty() ? (u.has_host() ? u.host() : "Tab") : title);
      tab.Set("url", u.is_valid() ? SanitizeChromeText(u.spec(), 256) : "");
      tab.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96) : "");
      tab.Set("pinned", is_pinned);
      tab.Set("active", i == active_index);
      std::string fav = EncodeFaviconDataUrl(wc);
      if (!fav.empty()) {
        tab.Set("favicon", fav);
      }
      const std::string fav2 = BuildFavicon2Url(profile, u);
      if (!fav2.empty()) {
        tab.Set("favicon2Url", fav2);
      }
      tabs_by_space[sp_id].Append(std::move(tab));
    }
  }

  for (const base::Value &pv : LoadPinnedItems(prefs)) {
    const base::DictValue *p = pv.GetIfDict();
    if (!p) {
      continue;
    }
    const std::string *pin_id = p->FindString("id");
    const std::string *raw_url = p->FindString("url");
    if (!pin_id || pin_id->empty() || !raw_url || raw_url->empty() ||
        awake_pin_ids.contains(*pin_id)) {
      continue;
    }
    const std::string *raw_sp = p->FindString("spaceId");
    std::string sp_id = NormalizeSpaceId(raw_sp ? *raw_sp : active_space);
    if (!HasSpaceId(spaces, sp_id)) {
      sp_id = "personal";
    }
    const std::string *raw_title = p->FindString("title");
    const std::string *fav = p->FindString("favicon");
    GURL u(*raw_url);
    base::DictValue pin_tab;
    pin_tab.Set("index", -1);
    pin_tab.Set("pinId", *pin_id);
    pin_tab.Set("dormant", true);
    pin_tab.Set("pinned", true);
    pin_tab.Set("active", false);
    std::string title =
        raw_title ? SanitizeChromeText(*raw_title, 120) : std::string();
    pin_tab.Set("title",
                title.empty() ? (u.has_host() ? u.host() : "Pinned") : title);
    pin_tab.Set("url", SanitizeChromeText(*raw_url, 256));
    pin_tab.Set("host", u.is_valid() && u.has_host()
                            ? SanitizeChromeText(u.host(), 96)
                            : "");
    if (fav && !fav->empty()) {
      pin_tab.Set("favicon", *fav);
    }
    const std::string fav2 = BuildFavicon2Url(profile, u);
    if (!fav2.empty()) {
      pin_tab.Set("favicon2Url", fav2);
    }
    tabs_by_space[sp_id].Append(std::move(pin_tab));
  }

  base::ListValue enriched;
  for (base::Value &item : spaces) {
    base::DictValue *sp = item.GetIfDict();
    if (!sp) {
      continue;
    }
    base::DictValue card = sp->Clone();
    if (base::DictValue *card_art = card.FindDict("startArt")) {
      card_art->Remove("imageDataUrl");
    }
    const std::string *sid = card.FindString("id");
    const std::string key = sid ? *sid : "personal";
    card.Set("active", key == active_space);
    std::string sp_ink;
    std::string sp_ground;
    std::string sp_art_ink;
    std::string sp_button;
    if (ResolveThemeColorsForSpace(prefs, key, &sp_ink, &sp_ground,
                                   is_private, &sp_art_ink, &sp_button)) {
      card.Set("ink", sp_ink);
      card.Set("ground", sp_ground);
      if (!sp_art_ink.empty()) {
        card.Set("artInk", sp_art_ink);
      }
      if (!sp_button.empty()) {
        card.Set("button", sp_button);
      }
    }
    if (!card.FindDict("startArt")) {
      card.Set("startArt", ResolveSpaceStartArt(prefs, key));
    }
    auto it = tabs_by_space.find(key);
    card.Set("tabs", it != tabs_by_space.end() ? std::move(it->second)
                                               : base::ListValue());
    enriched.Append(std::move(card));
  }

  out.Set("activeSpaceId", active_space);
  out.Set("spaces", std::move(enriched));
  out.Set("pinTree",
          (!is_private && prefs) ? LoadPinnedTree(prefs) : base::ListValue());
  out.Set("archivedTabs",
          (!is_private && prefs) ? LoadArchivedTabs(prefs)
                                 : base::ListValue());
  const double lib_swipe_sens =
      prefs && prefs->FindPreference(kPrefTabsSwipeSensitivity)
          ? std::clamp(prefs->GetDouble(kPrefTabsSwipeSensitivity), 0.45, 1.50)
          : 0.72;
  out.Set("swipeSensitivity", lib_swipe_sens);
  out.Set("profiles", LoadProfilesList(prefs));
  return out;
}

void AssWebUIMessageHandler::HandleLibraryListSpaces(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  ResolveJavascriptCallback(args[0], base::Value(BuildLibrarySpacesSnapshot(
                                         Profile::FromWebUI(web_ui()))));
}

void AssWebUIMessageHandler::HandleLibrarySwitchSpace(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  if (!id) {
    RejectJavascriptCallback(args[0], base::Value("missing space id"));
    return;
  }
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    SwitchBrowserToSpace(b, *id);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
  DismissIfModal();
}

void AssWebUIMessageHandler::HandleLibraryActivateTab(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  std::optional<int> idx = args[1].GetDict().FindInt("index");
  if (BrowserWindowInterface *b = ResolveOwningBrowser();
      b && b->GetTabStripModel() && idx && *idx >= 0 &&
      *idx < b->GetTabStripModel()->count()) {
    content::WebContents *wc = b->GetTabStripModel()->GetWebContentsAt(*idx);
    if (profile && !profile->IsOffTheRecord() && wc) {
      const std::string sp = GetOrAssignTabSpace(wc, "personal");
      SwitchBrowserToSpace(b, sp, wc);
    } else {
      b->GetTabStripModel()->ActivateTabAt(*idx);
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
  DismissIfModal();
}

void AssWebUIMessageHandler::HandleLibraryActivatePin(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *pin_id = args[1].GetDict().FindString("pinId");
  if (!pin_id) {
    pin_id = args[1].GetDict().FindString("id");
  }
  if (BrowserWindowInterface *b = ResolveOwningBrowser();
      b && pin_id && !pin_id->empty()) {
    ActivateOrOpenPinnedItem(b, *pin_id);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
  DismissIfModal();
}

void AssWebUIMessageHandler::HandleLibraryCreateProfile(
    const base::ListValue &args) {
  if (!allow_library_writes_) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  if (const std::string *raw_name = args[0].GetDict().FindString("name")) {
    AddProfileLabel(profile->GetPrefs(), *raw_name);
    NotifySpacesChanged(profile);
  }
}

void AssWebUIMessageHandler::HandleLibraryReorderSpaces(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs() || profile->IsOffTheRecord()) {
    RejectJavascriptCallback(args[0], base::Value("unavailable"));
    return;
  }
  const base::ListValue *ids_list = args[1].GetDict().FindList("ids");
  if (!ids_list) {
    RejectJavascriptCallback(args[0], base::Value("missing ids"));
    return;
  }
  std::vector<std::string> ids;
  ids.reserve(ids_list->size());
  for (const base::Value &v : *ids_list) {
    if (v.is_string() && !v.GetString().empty()) {
      ids.push_back(v.GetString());
    }
  }
  ReorderSpaces(profile->GetPrefs(), ids);
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryBeginDraftSpace(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    BeginDraftSpace(b);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryUpdateDraftSpace(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  base::DictValue patch = args[1].GetDict().Clone();
  KeepDraftPicture(profile ? profile->GetPrefs() : nullptr, &patch);
  UpdateDraftSpace(profile, patch);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryCommitDraftSpace(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  base::DictValue patch;
  if (args.size() >= 2 && args[1].is_dict()) {
    patch = args[1].GetDict().Clone();
  }
  KeepDraftPicture(profile ? profile->GetPrefs() : nullptr, &patch);
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    std::string created_id;
    CommitDraftSpace(b, patch, &created_id);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryCancelDraftSpace(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (BrowserWindowInterface *b = ResolveOwningBrowser()) {
    CancelDraftSpace(b);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryMoveTabToSpace(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!profile || !profile->GetPrefs() || profile->IsOffTheRecord() || !b ||
      !b->GetTabStripModel()) {
    RejectJavascriptCallback(args[0], base::Value("unavailable"));
    return;
  }
  std::optional<int> idx = args[1].GetDict().FindInt("index");
  const std::string *pin_id = args[1].GetDict().FindString("pinId");
  const std::string *space_id = args[1].GetDict().FindString("spaceId");
  TabStripModel *model = b->GetTabStripModel();
  if (!space_id) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  std::string target_space = NormalizeSpaceId(*space_id);
  if (!HasSpaceId(LoadSpacesList(profile->GetPrefs()), target_space)) {
    RejectJavascriptCallback(args[0], base::Value("unknown space"));
    return;
  }
  if (pin_id && !pin_id->empty() && (!idx || *idx < 0)) {
    base::ListValue items = LoadPinnedItems(profile->GetPrefs());
    bool moved = false;
    for (base::Value &pv : items) {
      base::DictValue *d = pv.GetIfDict();
      const std::string *id = d ? d->FindString("id") : nullptr;
      if (id && *id == *pin_id) {
        d->Set("spaceId", target_space);
        moved = true;
        break;
      }
    }
    if (moved) {
      SavePinnedItems(profile->GetPrefs(), items);
      NotifySpacesChanged(profile);
    }
    ResolveJavascriptCallback(args[0],
                              base::Value(BuildLibrarySpacesSnapshot(profile)));
    return;
  }
  if (!idx || *idx < 0 || *idx >= model->count()) {
    RejectJavascriptCallback(args[0], base::Value("invalid arguments"));
    return;
  }
  if (content::WebContents *wc = model->GetWebContentsAt(*idx)) {
    const std::string pid = GetTabPinId(wc);
    if (!pid.empty()) {
      RemovePinnedItem(profile->GetPrefs(), pid);
      SetTabPinId(wc, "");
    }
    if (model->IsTabPinned(*idx)) {
      model->SetTabPinned(*idx, false);
      const int updated = model->GetIndexOfWebContents(wc);
      if (updated == TabStripModel::kNoTab) {
        RejectJavascriptCallback(args[0], base::Value("tab closed"));
        return;
      }
      idx = updated;
    }
  }
  MoveOrAssignTabToSpace(b, *idx, target_space,
                         /*override_navigate_url=*/nullptr,
                         /*switch_space=*/false);
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryCloseTab(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  std::optional<int> idx = args[1].GetDict().FindInt("index");
  const std::string *pin_id = args[1].GetDict().FindString("pinId");
  const bool unpin = args[1].GetDict().FindBool("unpin").value_or(false);
  if (pin_id && !pin_id->empty() && (!idx || *idx < 0)) {
    if (unpin && profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
      RemovePinnedItem(profile->GetPrefs(), *pin_id);
      NotifySpacesChanged(profile);
    }
    ResolveJavascriptCallback(args[0],
                              base::Value(BuildLibrarySpacesSnapshot(profile)));
    return;
  }
  if (b && b->GetTabStripModel() && idx && *idx >= 0 &&
      *idx < b->GetTabStripModel()->count()) {
    TabStripModel *model = b->GetTabStripModel();
    content::WebContents *closing_wc = model->GetWebContentsAt(*idx);
    int current_idx = *idx;
    if (model->IsTabPinned(current_idx) && profile &&
        !profile->IsOffTheRecord() && profile->GetPrefs()) {
      if (unpin) {
        std::string resolved_pin_id =
            pin_id && !pin_id->empty()
                ? *pin_id
                : (closing_wc ? GetTabPinId(closing_wc) : std::string());
        if (closing_wc) {
          SetTabPinId(closing_wc, "");
        }
        model->SetTabPinned(current_idx, false);
        if (closing_wc) {
          const int relocated = model->GetIndexOfWebContents(closing_wc);
          if (relocated != TabStripModel::kNoTab) {
            current_idx = relocated;
          }
        }
        if (!resolved_pin_id.empty()) {
          RemovePinnedItem(profile->GetPrefs(), resolved_pin_id);
        }
      } else {
        const std::string active_space =
            NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace));
        if (closing_wc) {
          const std::string sp = GetOrAssignTabSpace(closing_wc, active_space);
          if (GetTabPinId(closing_wc).empty()) {
            UpsertPinnedItemForWebContents(profile->GetPrefs(), closing_wc, sp,
                                           EncodeFaviconDataUrl(closing_wc));
          } else if (!profile->GetPrefs()->GetBoolean(
                         kPrefTabsPinnedResetOnClose)) {
            SyncPinnedItemMetadata(profile->GetPrefs(), closing_wc, sp,
                                   EncodeFaviconDataUrl(closing_wc));
          }
        }
      }
    }
    // Never let closing the last non-blank tab from Library close the window
    // or silently jump into another Space: ensure a Start tab in this Space.
    if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() &&
        closing_wc) {
      const std::string active_space =
          NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace));
      const std::string tab_space =
          GetOrAssignTabSpace(closing_wc, active_space);
      int remaining_in_space = 0;
      for (int i = 0; i < model->count(); ++i) {
        if (i == current_idx || model->IsTabPinned(i)) {
          continue;
        }
        content::WebContents *wc = model->GetWebContentsAt(i);
        if (wc && GetOrAssignTabSpace(wc, active_space) == tab_space) {
          ++remaining_in_space;
        }
      }
      if (remaining_in_space == 0 &&
          IsAssBlankStartUrl(closing_wc->GetVisibleURL()) &&
          !closing_wc->GetController().CanGoBack()) {
        ResolveJavascriptCallback(
            args[0], base::Value(BuildLibrarySpacesSnapshot(profile)));
        return;
      }
      if (remaining_in_space == 0 && !model->IsTabPinned(current_idx)) {
        const int shared_start = FindSharedStartTab(model);
        if (shared_start >= 0 && shared_start != current_idx) {
          SetTabSpace(model->GetWebContentsAt(shared_start), tab_space);
        } else {
          NavigateParams np(b, GURL("chrome://newtab/"),
                            ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
          np.disposition = WindowOpenDisposition::kNewBackgroundTab;
          Navigate(&np);
          if (content::WebContents *created =
                  np.navigated_or_inserted_contents) {
            SetTabSpace(created, tab_space);
          }
        }
      }
    } else if (model->count() <= 1) {
      NavigateParams np(b, GURL("chrome://newtab/"),
                        ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
      np.disposition = WindowOpenDisposition::kNewBackgroundTab;
      Navigate(&np);
    }
    const int close_idx =
        closing_wc ? model->GetIndexOfWebContents(closing_wc) : current_idx;
    if (close_idx != TabStripModel::kNoTab && close_idx < model->count()) {
      model->CloseWebContentsAt(close_idx, TabCloseTypes::CLOSE_USER_GESTURE);
    }
  }
  NotifySpacesChanged(profile);
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryPeekUrl(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw_url = args[0].GetDict().FindString("url");
  if (!raw_url || raw_url->empty()) {
    return;
  }
  GURL target(*raw_url);
  if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (!b) {
    return;
  }
  if (const std::string *sp = args[0].GetDict().FindString("spaceId");
      sp && profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    std::string normalized = NormalizeSpaceId(*sp);
    if (HasSpaceId(LoadSpacesList(profile->GetPrefs()), normalized)) {
      SwitchBrowserToSpace(b, normalized);
    }
  }
  DismissIfModal();
  if (auto it = PeekCallbacks().find(b);
      it != PeekCallbacks().end() && it->second) {
    it->second.Run(target);
  }
}

void AssWebUIMessageHandler::HandleLibraryOpenUrlInSpace(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw_url = args[0].GetDict().FindString("url");
  if (!raw_url || raw_url->empty()) {
    return;
  }
  GURL target(*raw_url);
  if (!target.is_valid() ||
      (!target.SchemeIsHTTPOrHTTPS() && !target.SchemeIsFile())) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (b && profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    if (const std::string *sp = args[0].GetDict().FindString("spaceId")) {
      std::string normalized = NormalizeSpaceId(*sp);
      if (HasSpaceId(LoadSpacesList(profile->GetPrefs()), normalized)) {
        SwitchBrowserToSpace(b, normalized);
      }
    }
  }
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(true);
  OpenUrlInOwningBrowser(target, new_tab);
}

void AssWebUIMessageHandler::HandleLibraryClose(const base::ListValue &) {
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  BrowserWindowInterface *b = ResolveOwningBrowser();
  if (b && b->GetTabStripModel() && wc) {
    TabStripModel *model = b->GetTabStripModel();
    const int idx = model->GetIndexOfWebContents(wc);
    if (idx != TabStripModel::kNoTab) {
      if (model->count() > 1) {
        model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_USER_GESTURE);
      } else {
        wc->GetController().LoadURL(GURL("ass://start"), content::Referrer(),
                                    ui::PAGE_TRANSITION_AUTO_TOPLEVEL,
                                    std::string());
      }
      return;
    }
  }
  DismissIfModal();
}

void AssWebUIMessageHandler::HandleLibrarySetLayoutMode(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *mode = args[0].GetDict().FindString("mode");
  if (!mode || (*mode != "drawer" && *mode != "full")) {
    return;
  }
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  auto *binding = wc ? static_cast<ChromeBindingUserData *>(
                           wc->GetUserData(kChromeBindingUserDataKey))
                     : nullptr;
  if (binding && binding->library_mode_cb) {
    binding->library_mode_cb.Run(*mode);
  }
}

void AssWebUIMessageHandler::HandleLibrarySwipe(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  const std::string *action = d.FindString("action");
  if (!action || action->empty()) {
    return;
  }
  const double progress = d.FindDouble("progress").value_or(0.0);
  const double velocity = d.FindDouble("velocity").value_or(0.0);
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  auto *binding = wc ? static_cast<ChromeBindingUserData *>(
                           wc->GetUserData(kChromeBindingUserDataKey))
                     : nullptr;
  if (binding && binding->library_swipe_cb) {
    binding->library_swipe_cb.Run(*action, progress, velocity);
  }
}

void AssWebUIMessageHandler::FireWheelPhase(const base::DictValue &dict) {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("ass-wheel-phase", dict);
  }
}

void AssWebUIMessageHandler::FireLibraryShow(const std::string &tab) {
  if (IsJavascriptAllowed()) {
    base::DictValue d;
    d.Set("tab", tab);
    FireWebUIListener("ass-library-show", d);
  }
}

base::DictValue
AssWebUIMessageHandler::BuildBookmarksSnapshot(Profile *profile,
                                               std::string_view query) {
  base::DictValue out;
  base::ListValue list;
  const PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  const std::string active_profile_label =
      ResolveActiveSpaceProfileLabel(prefs);
  if (profile) {
    if (bookmarks::BookmarkModel *bm =
            BookmarkModelFactory::GetForBrowserContext(profile);
        bm && bm->loaded()) {
      std::vector<const bookmarks::BookmarkNode *> nodes;
      std::string trimmed(base::TrimWhitespaceASCII(query, base::TRIM_ALL));
      if (trimmed.empty()) {
        bookmarks::GetMostRecentlyAddedEntries(bm, 500, &nodes);
      } else {
        bookmarks::QueryFields qf;
        qf.word_phrase_query =
            std::make_unique<std::u16string>(base::UTF8ToUTF16(trimmed));
        nodes = bookmarks::GetBookmarksMatchingProperties(bm, qf, 500);
      }
      for (const bookmarks::BookmarkNode *node : nodes) {
        if (list.size() >= 120) {
          break;
        }
        if (!node || !node->is_url() || !node->url().is_valid()) {
          continue;
        }
        if (!profile->IsOffTheRecord() &&
            !IsBookmarkVisibleInProfile(node, active_profile_id)) {
          continue;
        }
        base::DictValue item;
        item.Set("id", base::NumberToString(node->id()));
        std::string title =
            SanitizeChromeText(base::UTF16ToUTF8(node->GetTitle()), 140);
        item.Set("title", title.empty() ? node->url().host() : title);
        item.Set("url", node->url().spec());
        item.Set("host", node->url().host());
        std::string folder =
            node->parent()
                ? SanitizeChromeText(
                      base::UTF16ToUTF8(node->parent()->GetTitle()), 48)
                : std::string();
        item.Set("folder", folder);
        const std::string fav2 = BuildFavicon2Url(profile, node->url());
        if (!fav2.empty()) {
          item.Set("favicon2Url", fav2);
        }
        list.Append(std::move(item));
      }
    }
  }
  out.Set("items", std::move(list));
  out.Set("activeProfileId", active_profile_id);
  out.Set("activeProfileLabel", active_profile_label);
  return out;
}

void AssWebUIMessageHandler::HandleBookmarksList(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  std::string q;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *raw = args[1].GetDict().FindString("query")) {
      q = *raw;
    }
  }
  ResolveJavascriptCallback(args[0], base::Value(BuildBookmarksSnapshot(
                                         Profile::FromWebUI(web_ui()), q)));
}

void AssWebUIMessageHandler::HandleBookmarksOpen(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw_url = args[0].GetDict().FindString("url");
  if (!raw_url || raw_url->empty()) {
    return;
  }
  GURL target(*raw_url);
  if (!target.is_valid() ||
      (!target.SchemeIsHTTPOrHTTPS() && !target.SchemeIsFile())) {
    return;
  }
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(true);
  OpenUrlInOwningBrowser(target, new_tab);
}

void AssWebUIMessageHandler::HandleBookmarksRemove(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id_str = args[1].GetDict().FindString("id");
  int64_t bm_id = 0;
  if (!profile || !id_str || !base::StringToInt64(*id_str, &bm_id)) {
    RejectJavascriptCallback(args[0], base::Value("invalid bookmark id"));
    return;
  }
  if (bookmarks::BookmarkModel *bm =
          BookmarkModelFactory::GetForBrowserContext(profile);
      bm && bm->loaded()) {
    const std::string active_profile_id =
        (!profile->IsOffTheRecord() && profile->GetPrefs())
            ? ResolveActiveSpaceProfileId(profile->GetPrefs())
            : "personal";
    if (const bookmarks::BookmarkNode *node =
            bookmarks::GetBookmarkNodeByID(bm, bm_id)) {
      if (!node->is_root() && !bm->is_permanent_node(node) &&
          (profile->IsOffTheRecord() ||
           IsBookmarkVisibleInProfile(node, active_profile_id))) {
        bm->Remove(node, bookmarks::metrics::BookmarkEditSource::kUser,
                   FROM_HERE);
      }
    }
  }
  std::string q;
  if (const std::string *raw = args[1].GetDict().FindString("query")) {
    q = *raw;
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildBookmarksSnapshot(profile, q)));
}

void AssWebUIMessageHandler::HandleExtensionSetAllowMv2(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    RejectJavascriptCallback(args[0], base::Value("unavailable"));
    return;
  }
  std::optional<bool> allow = args[1].GetDict().FindBool("allowMv2");
  if (!allow.has_value()) {
    RejectJavascriptCallback(args[0], base::Value("missing allowMv2"));
    return;
  }
  profile->GetPrefs()->SetBoolean(kPrefExtensionsAllowMv2, *allow);
  extensions::ManifestV2Handler::SyncMv2StateForContext(profile);
  PushSettingsUpdate();
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildExtensionsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsStartDrag(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item || item->GetState() != download::DownloadItem::COMPLETE) {
    ResolveJavascriptCallback(args[0], base::Value(false));
    return;
  }
#if BUILDFLAG(IS_MAC)
  const std::string cb_id = args[0].GetString();
  StartNativeDownloadDrag(
      web_ui()->GetWebContents(), item->GetTargetFilePath(),
      item->GetFileNameToReportUser().BaseName().AsUTF8Unsafe(),
      base::BindOnce(
          [](base::WeakPtr<AssWebUIMessageHandler> self, std::string id,
             bool accepted) {
            if (self && self->IsJavascriptAllowed()) {
              self->ResolveJavascriptCallback(base::Value(id),
                                              base::Value(accepted));
            }
          },
          weak_factory_.GetWeakPtr(), cb_id));
#else
  ResolveJavascriptCallback(args[0], base::Value(false));
#endif
}

void AssWebUIMessageHandler::HandleLibraryRestoreArchivedTab(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  const std::string *id = args[1].GetDict().FindString("id");
  if (b && id && !id->empty()) {
    RestoreArchivedTab(b, *id);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryRestoreAllArchivedTabs(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  std::string space_filter;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *sp = args[1].GetDict().FindString("spaceId")) {
      space_filter = *sp;
    }
  }
  if (b) {
    RestoreAllArchivedTabs(b, space_filter);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryClearArchivedTabs(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  std::string space_filter;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *sp = args[1].GetDict().FindString("spaceId")) {
      space_filter = *sp;
    }
  }
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    ClearArchivedTabs(profile->GetPrefs(), space_filter);
    NotifySpacesChanged(profile);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryDismissArchivedTab(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && id &&
      !id->empty()) {
    DismissArchivedTab(profile->GetPrefs(), *id);
    NotifySpacesChanged(profile);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryCreatePinFolder(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    const std::string *title = args[1].GetDict().FindString("title");
    const std::string *space_id = args[1].GetDict().FindString("spaceId");
    const std::string *parent_id = args[1].GetDict().FindString("parentId");
    const std::string effective_space =
        space_id && !space_id->empty()
            ? NormalizeSpaceId(*space_id)
            : NormalizeSpaceId(
                  profile->GetPrefs()->GetString(kPrefActiveSpace));
    CreatePinnedFolder(profile->GetPrefs(), title ? *title : "New Folder",
                       effective_space, parent_id ? *parent_id : "");
    NotifySpacesChanged(profile);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryRenamePinFolder(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  const std::string *title = args[1].GetDict().FindString("title");
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && id &&
      !id->empty() && title) {
    if (RenamePinnedFolder(profile->GetPrefs(), *id, *title)) {
      NotifySpacesChanged(profile);
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryDeletePinFolder(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  const std::string *id = args[1].GetDict().FindString("id");
  const bool unpin_children =
      args[1].GetDict().FindBool("unpinChildren").value_or(false);
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && id &&
      !id->empty()) {
    std::vector<std::string> removed_ids;
    if (DeletePinnedFolder(profile->GetPrefs(), *id, unpin_children,
                           &removed_ids)) {
      if (b && b->GetTabStripModel()) {
        TabStripModel *model = b->GetTabStripModel();
        for (const std::string &pid : removed_ids) {
          if (content::WebContents *wc = FindWebContentsForPinId(model, pid)) {
            SetTabPinId(wc, "");
            const int live_idx = model->GetIndexOfWebContents(wc);
            if (live_idx != TabStripModel::kNoTab) {
              model->SetTabPinned(live_idx, false);
            }
          }
        }
      }
      NotifySpacesChanged(profile);
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryTogglePinFolder(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && id &&
      !id->empty()) {
    std::optional<bool> expanded = args[1].GetDict().FindBool("expanded");
    if (!expanded.has_value()) {
      const base::ListValue tree = LoadPinnedTree(profile->GetPrefs());
      if (const base::DictValue *node = FindPagesPinTreeNodeById(tree, *id)) {
        expanded = !node->FindBool("expanded").value_or(true);
      } else {
        expanded = true;
      }
    }
    SetPinnedFolderExpanded(profile->GetPrefs(), *id, *expanded);
    NotifySpacesChanged(profile);
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleLibraryMovePinNode(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const std::string *id = args[1].GetDict().FindString("id");
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && id &&
      !id->empty()) {
    const std::string *parent_id = args[1].GetDict().FindString("parentId");
    const int to_index = args[1].GetDict().FindInt("toIndex").value_or(-1);
    const std::string *space_id = args[1].GetDict().FindString("spaceId");
    if (MovePinnedNode(profile->GetPrefs(), *id, parent_id ? *parent_id : "",
                       to_index, space_id ? *space_id : "")) {
      NotifySpacesChanged(profile);
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildLibrarySpacesSnapshot(profile)));
}

} // namespace ass_webui
