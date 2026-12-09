// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pages_handler.h"

#include <cerrno>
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

#include "base/barrier_closure.h"
#include "base/command_line.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/i18n/time_formatting.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/rand_util.h"
#include "base/scoped_observation.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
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
#include "chrome/browser/sessions/tab_restore_service_factory.h"
#include "chrome/browser/shell_integration.h"
#include "chrome/common/pref_names.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "components/autofill/core/common/autofill_prefs.h"
#include "components/bookmarks/browser/base_bookmark_model_observer.h"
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
#include "components/sessions/core/session_id.h"
#include "components/sessions/core/tab_restore_service.h"
#include "components/sessions/core/tab_restore_types.h"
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
#include "sql/database.h"
#include "sql/statement.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/vector2d.h"
#include "ui/shell_dialogs/select_file_policy.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

// Shared pref contract with ass_webui_common (`ass.theme.space_glass`).
inline constexpr char kPrefThemeSpaceGlassKey[] = "ass.theme.space_glass";

base::DictValue BuildSettingsSnapshotWithSpaceGlass(Profile *profile) {
  base::DictValue out = BuildSettingsSnapshot(profile);
  if (!out.FindBool("spaceGlass")) {
    const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
    const bool space_glass =
        prefs && prefs->FindPreference(kPrefThemeSpaceGlassKey)
            ? prefs->GetBoolean(kPrefThemeSpaceGlassKey)
            : false;
    out.Set("spaceGlass", space_glass);
  }
  return out;
}

base::DictValue BuildThemeSnapshotWithExtras(Profile *profile,
                                            base::DictValue dict) {
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const bool space_glass =
      prefs && prefs->FindPreference(kPrefThemeSpaceGlassKey)
          ? prefs->GetBoolean(kPrefThemeSpaceGlassKey)
          : false;
  dict.Set("spaceGlass", space_glass);
  const std::string active_space =
      (prefs && profile && !profile->IsOffTheRecord())
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  const base::DictValue space_art = ResolveSpaceStartArt(prefs, active_space);
  const std::string *art_style = space_art.FindString("style");
  dict.Set("art",
           (art_style && IsSupportedArtStyle(*art_style)) ? *art_style : "mark");
  dict.Set("isPrivate", profile && profile->IsOffTheRecord());
  return dict;
}

std::string NormalizeCleanAirTrafficPattern(std::string_view raw) {
  std::string pat =
      base::ToLowerASCII(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
  if (pat.empty()) {
    return pat;
  }
  for (std::string_view prefix : {"*://", "https://", "http://"}) {
    if (base::StartsWith(pat, prefix, base::CompareCase::SENSITIVE)) {
      pat.erase(0, prefix.size());
      break;
    }
  }
  if (base::EndsWith(pat, "/*", base::CompareCase::SENSITIVE)) {
    const std::string_view head(pat.data(), pat.size() - 2);
    if (head.find('/') == std::string_view::npos) {
      pat.resize(head.size());
    }
  } else if (base::EndsWith(pat, "/", base::CompareCase::SENSITIVE)) {
    const std::string_view head(pat.data(), pat.size() - 1);
    if (head.find('/') == std::string_view::npos) {
      pat.resize(head.size());
    }
  }
  return pat;
}

base::ListValue NormalizeCleanAirTrafficRulesList(
    const base::ListValue &rules) {
  base::ListValue out;
  for (const base::Value &entry : rules) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    base::DictValue copy = d->Clone();
    if (const std::string *raw_pat = copy.FindString("pattern")) {
      std::string clean = NormalizeCleanAirTrafficPattern(*raw_pat);
      if (!clean.empty()) {
        copy.Set("pattern", std::move(clean));
      }
    }
    out.Append(std::move(copy));
  }
  return out;
}

std::string CleanRoutingQueryNeedle(std::string_view raw) {
  std::string q =
      base::ToLowerASCII(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
  for (std::string_view prefix : {"*://", "https://", "http://"}) {
    if (base::StartsWith(q, prefix, base::CompareCase::SENSITIVE)) {
      q.erase(0, prefix.size());
      break;
    }
  }
  if (base::StartsWith(q, "*.", base::CompareCase::SENSITIVE)) {
    q.erase(0, 2);
  }
  if (base::EndsWith(q, "/*", base::CompareCase::SENSITIVE)) {
    q.resize(q.size() - 2);
  }
  while (!q.empty() && (q.back() == '*' || q.back() == '/')) {
    q.pop_back();
  }
  return q;
}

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
  if (allow_start_writes_ || allow_settings_writes_ || allow_theme_writes_ ||
      welcome_gated_) {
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
        "ass.import.scan",
        base::BindRepeating(&AssWebUIMessageHandler::HandleImportScan,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.import.openSafariPrivacy",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleImportOpenSafariPrivacy,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.import.pickHtml",
        base::BindRepeating(&AssWebUIMessageHandler::HandleImportPickHtml,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.import.pickPasswordsCsv",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleImportPickPasswordsCsv,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.getInstalledBrowsers",
        base::BindRepeating(&AssWebUIMessageHandler::HandleGetInstalledBrowsers,
                            base::Unretained(this)));
  }
  if (allow_settings_writes_ || allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.routing.suggest",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSuggest,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.routing.save",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSave,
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
    web_ui()->RegisterMessageCallback(
        "ass.history.closedTabs",
        base::BindRepeating(&AssWebUIMessageHandler::HandleHistoryClosedTabs,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.history.reopenClosedTab",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleHistoryReopenClosedTab,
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
        "ass.downloads.deleteFile",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsDeleteFile,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.removeMissing",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleDownloadsRemoveMissing,
            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.startDrag",
        base::BindRepeating(&AssWebUIMessageHandler::HandleDownloadsStartDrag,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.downloads.contextMenu",
        base::BindRepeating(
            &AssWebUIMessageHandler::HandleDownloadsContextMenu,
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
          kPrefThemeShape, kPrefThemeDensity, kPrefThemeRadius,
          kPrefThemeSpaceGlassKey}) {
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
    if (allow_settings_writes_ || allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.routing.suggest",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSuggest,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.routing.save",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSave,
                            base::Unretained(this)));
  }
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
                              kPrefPeekEnabled,
                              kPrefAirTrafficRules,
                              kPrefAirTrafficDefaultTarget,
                              kPrefThemeSpaceGlassKey}) {
        if (prefs->FindPreference(key)) {
          pref_registrar_.Add(key, on_settings);
        }
      }
    }
    if (allow_library_writes_) {
      base::RepeatingClosure on_routing =
          base::BindRepeating(&AssWebUIMessageHandler::PushSpacesChanged,
                              weak_factory_.GetWeakPtr());
      for (const char *key :
           {kPrefAirTrafficRules, kPrefAirTrafficDefaultTarget}) {
        if (prefs->FindPreference(key)) {
          pref_registrar_.Add(key, on_routing);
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
  routing_query_tracker_.TryCancelAll();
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
  const std::string *art_style = out.FindString("art_style");
  out.Set("art",
          (art_style && IsSupportedArtStyle(*art_style)) ? *art_style : "mark");
  out.Set("pattern", prefs ? prefs->GetString(kPrefThemePattern) : "honeycomb");
  const bool space_glass =
      prefs && prefs->FindPreference(kPrefThemeSpaceGlassKey)
          ? prefs->GetBoolean(kPrefThemeSpaceGlassKey)
          : false;
  out.Set("spaceGlass", space_glass);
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
    RejectJavascriptCallback(
        args[0], base::Value(welcome_gated_ ? "welcome already completed"
                                            : "not permitted"));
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
  base::DictValue art_patch = d.Clone();
  if (!art_patch.FindString("art_style") && !art_patch.FindString("style")) {
    if (const std::string *art_alias = d.FindString("art");
        art_alias && IsSupportedArtStyle(*art_alias)) {
      art_patch.Set("art_style", *art_alias);
    }
  }
  bool pattern_updated = false;
  if (const std::string *pat = d.FindString("pattern")) {
    if (*pat == "honeycomb" || *pat == "matrix" || *pat == "spiral") {
      prefs->SetString(kPrefThemePattern, *pat);
      pattern_updated = true;
    } else if (!art_patch.FindString("art_style") &&
               !art_patch.FindString("style") && IsSupportedArtStyle(*pat)) {
      art_patch.Set("art_style", *pat);
    }
  }
  UpdateSpaceStartArt(prefs, space_id, art_patch);
  if (pattern_updated) {
    AssWebUIController::SyncThemeService(profile,
                                         AssThemeConfig::FromProfile(profile));
    PushThemeUpdate();
  }
  if (std::optional<bool> c = d.FindBool("show_clock")) {
    prefs->SetBoolean(kPrefStartShowClock, *c);
  } else if (std::optional<bool> c2 = d.FindBool("showClock")) {
    prefs->SetBoolean(kPrefStartShowClock, *c2);
  }
  if (std::optional<bool> sc = d.FindBool("show_shortcuts")) {
    prefs->SetBoolean(kPrefStartShowShortcuts, *sc);
  } else if (std::optional<bool> sc2 = d.FindBool("showShortcuts")) {
    prefs->SetBoolean(kPrefStartShowShortcuts, *sc2);
  }
  NotifyStartPrefsChanged(profile);
  NotifySpacesChanged(profile);

  base::DictValue art = ResolveSpaceStartArt(prefs, space_id);
  base::DictValue out;
  out.Set("space_id", space_id);
  SetStartArtFields(art, false, &out);
  const std::string *art_style = out.FindString("art_style");
  out.Set("art",
          (art_style && IsSupportedArtStyle(*art_style)) ? *art_style : "mark");
  out.Set("pattern", prefs->GetString(kPrefThemePattern));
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
  base::DictValue dict = BuildThemeSnapshotWithExtras(
      profile, AssThemeConfig::FromProfile(profile).ToDict());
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
    base::DictValue out = BuildThemeSnapshotWithExtras(profile, synced.ToDict());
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
  base::DictValue out = BuildThemeSnapshotWithExtras(profile, parsed->ToDict());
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
    base::DictValue out = BuildThemeSnapshotWithExtras(profile, synced.ToDict());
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
  base::DictValue out = BuildThemeSnapshotWithExtras(profile, synced.ToDict());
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
  ResolveJavascriptCallback(
      args[0], base::Value(BuildSettingsSnapshotWithSpaceGlass(profile)));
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
  if (allow_settings_writes_ || allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.routing.suggest",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSuggest,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.routing.save",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSave,
                            base::Unretained(this)));
  }
  if (allow_settings_writes_) {
    std::optional<bool> space_glass = patch.FindBool("spaceGlass");
    if (!space_glass) {
      space_glass = patch.FindBool("space_glass");
    }
    if (!space_glass) {
      space_glass = patch.FindBoolByDottedPath("theme.spaceGlass");
    }
    if (space_glass) {
      if (prefs->FindPreference(kPrefThemeSpaceGlassKey)) {
        prefs->SetBoolean(kPrefThemeSpaceGlassKey, *space_glass);
      }
      NotifyAssThemeChanged(profile);
      NotifySpacesChanged(profile);
      PushThemeUpdate();
    }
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
    bool atc_changed = false;
    if (const base::ListValue *atc_rules = patch.FindList("air_traffic_rules")) {
      SaveAirTrafficRules(prefs, NormalizeCleanAirTrafficRulesList(*atc_rules));
      atc_changed = true;
    }
    if (const std::string *atc_default =
            patch.FindString("air_traffic_default_target")) {
      prefs->SetString(kPrefAirTrafficDefaultTarget,
                       NormalizeAirTrafficDefaultTarget(prefs, *atc_default));
      atc_changed = true;
    }
    if (atc_changed) {
      NotifySpacesChanged(profile);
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
  ResolveJavascriptCallback(
      args[0], base::Value(BuildSettingsSnapshotWithSpaceGlass(profile)));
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

namespace {

inline constexpr sql::Database::Tag kRichImporterDbTag{"FirefoxImporter"};
constexpr size_t kRichMaxImportBytes = 24 * 1024 * 1024;
constexpr size_t kRichMaxBookmarks = 5000;
constexpr size_t kRichMaxHistory = 5000;
constexpr double kSafariCoreDataEpochOffsetSeconds = 978307200.0;

struct RichProfileScan {
  std::string dir_name;
  std::string display_name;
  std::string email;
  bool is_primary = false;
  int bookmarks_count = 0;
  int history_count = 0;
  int extensions_count = 0;
  int passwords_count = 0;
  int spaces_count = 0;
};

struct RichImportCategories {
  bool bookmarks = true;
  bool history = true;
  bool spaces = true;
  bool extensions = true;
  bool passwords = false;
};

base::FilePath ResolveRichHomeDir() {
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

bool IsSafeImportFilesystemTarget(const base::FilePath &path) {
  base::FilePath normalized;
  if (!base::NormalizeFilePath(path, &normalized)) {
    return true;  // Non-symlink or unresolvable target checked by stat() below.
  }
  const std::string &v = normalized.value();
  return !base::StartsWith(v, "/System/", base::CompareCase::SENSITIVE) &&
         !base::StartsWith(v, "/etc/", base::CompareCase::SENSITIVE) &&
         !base::StartsWith(v, "/private/etc/", base::CompareCase::SENSITIVE) &&
         !base::StartsWith(v, "/var/root/", base::CompareCase::SENSITIVE) &&
         !base::StartsWith(v, "/dev/", base::CompareCase::SENSITIVE);
}

bool IsRichRegularNonSymlink(const base::FilePath &path) {
  struct stat st {};
  return stat(path.value().c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
         IsSafeImportFilesystemTarget(path);
}

bool IsRichDirNonSymlink(const base::FilePath &path) {
  struct stat st {};
  return stat(path.value().c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
         IsSafeImportFilesystemTarget(path);
}

bool IsRichImportableHttpUrl(const GURL &url) {
  return url.is_valid() && url.SchemeIsHTTPOrHTTPS() &&
         url.spec().size() <= 2048;
}

bool IsSafeImportRelPath(std::string_view rel) {
  if (rel.empty() || rel.size() > 160 || rel[0] == '/') {
    return false;
  }
  if (rel.find('\\') != std::string_view::npos ||
      rel.find('\0') != std::string_view::npos) {
    return false;
  }
  for (const std::string_view part :
       base::SplitStringPiece(rel, "/", base::KEEP_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (part == "." || part == "..") {
      return false;
    }
  }
  return true;
}

bool IsSafeGeckoRelPath(std::string_view rel) {
  return IsSafeImportRelPath(rel);
}

base::FilePath AppendSafeRelSegments(const base::FilePath &base_dir,
                                     std::string_view rel) {
  if (base_dir.empty() || rel.empty() || !IsSafeImportRelPath(rel)) {
    return base::FilePath();
  }
  base::FilePath out = base_dir;
  for (const std::string_view seg :
       base::SplitStringPiece(rel, "/", base::KEEP_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    out = out.AppendASCII(seg);
  }
  return out;
}

bool CopyAndOpenTempSqlite(const base::FilePath &src_db,
                           const char *temp_name,
                           base::ScopedTempDir *temp_dir,
                           std::unique_ptr<sql::Database> *db_out) {
  if (!IsRichRegularNonSymlink(src_db) || !temp_dir->CreateUniqueTempDir()) {
    return false;
  }
  const base::FilePath dst_db = temp_dir->GetPath().AppendASCII(temp_name);
  if (!base::CopyFile(src_db, dst_db)) {
    return false;
  }
  bool copied_wal = false;
  // Never copy `*-shm` from a live browser process: copying an active WAL-index
  // mmap snapshot into a temp directory causes stale frame checksum mismatches
  // and silent open failures. Copying only `-wal` + `-journal` lets SQLite
  // rebuild `-shm` cleanly from `-wal` on open.
  for (const char *suffix : {"-wal", "-journal"}) {
    base::FilePath sidecar(src_db.value() + suffix);
    if (IsRichRegularNonSymlink(sidecar)) {
      base::FilePath side_dst(dst_db.value() + suffix);
      if (base::CopyFile(sidecar, side_dst)) {
        chmod(side_dst.value().c_str(), 0600);
        if (std::string_view(suffix) == "-wal") {
          copied_wal = true;
        }
      }
    }
  }
  chmod(dst_db.value().c_str(), 0600);

  sql::DatabaseOptions wal_opts;
  wal_opts.set_exclusive_locking(false);
  wal_opts.set_wal_mode(true);
  auto wal_db = std::make_unique<sql::Database>(wal_opts, kRichImporterDbTag);
  if (wal_db->Open(dst_db)) {
    *db_out = std::move(wal_db);
    return true;
  }

  auto default_db =
      std::make_unique<sql::Database>(sql::DatabaseOptions(), kRichImporterDbTag);
  if (default_db->Open(dst_db)) {
    *db_out = std::move(default_db);
    return true;
  }

  if (copied_wal) {
    base::DeleteFile(base::FilePath(dst_db.value() + "-wal"));
    base::DeleteFile(base::FilePath(dst_db.value() + "-shm"));
    auto clean_db =
        std::make_unique<sql::Database>(sql::DatabaseOptions(), kRichImporterDbTag);
    if (clean_db->Open(dst_db)) {
      *db_out = std::move(clean_db);
      return true;
    }
  }
  return false;
}

bool ApplyRichRustImportJson(std::string_view rust_json,
                             BrowserImportData *data,
                             std::set<std::string> *seen_urls) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(rust_json, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return false;
  }
  const base::DictValue &dict = parsed->GetDict();
  if (const base::ListValue *bm = dict.FindList("bookmarks")) {
    for (const base::Value &entry : *bm) {
      if (data->bookmarks.size() >= kRichMaxBookmarks) {
        break;
      }
      const base::DictValue *item = entry.GetIfDict();
      const std::string *url = item ? item->FindString("url") : nullptr;
      const std::string *title = item ? item->FindString("title") : nullptr;
      const std::string *folder = item ? item->FindString("folder") : nullptr;
      if (!url) {
        continue;
      }
      GURL gurl(*url);
      if (!IsRichImportableHttpUrl(gurl) ||
          !seen_urls->insert(gurl.spec()).second) {
        continue;
      }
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
  if (const base::ListValue *sp = dict.FindList("spaces")) {
    for (const base::Value &entry : *sp) {
      if (data->spaces.size() >= 12) {
        break;
      }
      if (const base::DictValue *sd = entry.GetIfDict()) {
        data->spaces.Append(sd->Clone());
      }
    }
  }
  if (const base::DictValue *theme = dict.FindDict("theme")) {
    data->theme_config = theme->Clone();
  }
  return true;
}

bool ParseRichJsonWithRust(std::string_view browser,
                           std::string_view raw_json,
                           BrowserImportData *data,
                           std::set<std::string> *seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_json(
      browser.data(), browser.size(), raw_json.data(), raw_json.size(),
      out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRichRustImportJson(out_json.as_string_view(), data, seen_urls);
}

bool ParseRichHtmlWithRust(std::string_view raw_html,
                           BrowserImportData *data,
                           std::set<std::string> *seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_html(
      raw_html.data(), raw_html.size(), out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRichRustImportJson(out_json.as_string_view(), data, seen_urls);
}

bool ParseRichSafariXmlWithRust(std::string_view raw_xml,
                                BrowserImportData *data,
                                std::set<std::string> *seen_urls) {
  ass_perf::ScopedRustBytes out_json;
  const int32_t rc = ass_perf_import_parse_safari_xml(
      raw_xml.data(), raw_xml.size(), out_json.out_ptr(), out_json.out_len());
  if (rc != 0 || out_json.empty()) {
    return false;
  }
  return ApplyRichRustImportJson(out_json.as_string_view(), data, seen_urls);
}

void WalkChromiumBookmarksNode(const base::DictValue &node,
                               const std::string &folder_name,
                               int depth,
                               std::vector<ImportedBookmarkItem> *out,
                               std::set<std::string> *seen_urls,
                               int *count_only) {
  if (depth > 64) {
    return;
  }
  const std::string *type = node.FindString("type");
  if (type && *type == "url") {
    const std::string *url = node.FindString("url");
    if (!url) {
      return;
    }
    GURL gurl(*url);
    if (!IsRichImportableHttpUrl(gurl) ||
        !seen_urls->insert(gurl.spec()).second) {
      return;
    }
    if (count_only) {
      ++(*count_only);
    }
    if (out && out->size() < kRichMaxBookmarks) {
      const std::string *t = node.FindString("name");
      std::string title = t ? SanitizeChromeText(*t, 140) : std::string();
      out->push_back(ImportedBookmarkItem{
          gurl.spec(),
          title.empty() ? std::string(gurl.host()) : title,
          folder_name.empty() ? "Bookmarks" : folder_name,
      });
    }
    return;
  }
  const base::ListValue *children = node.FindList("children");
  if (!children) {
    return;
  }
  const std::string *raw_name = node.FindString("name");
  std::string next_folder =
      raw_name ? SanitizeChromeText(*raw_name, 48) : folder_name;
  if (next_folder.empty()) {
    next_folder = folder_name;
  }
  for (const base::Value &child : *children) {
    if (const base::DictValue *cd = child.GetIfDict()) {
      WalkChromiumBookmarksNode(*cd, next_folder, depth + 1, out, seen_urls,
                                count_only);
      if (out && out->size() >= kRichMaxBookmarks) {
        break;
      }
    }
  }
}

void ReadOrCountChromiumBookmarks(const base::FilePath &bookmarks_file,
                                  std::vector<ImportedBookmarkItem> *out,
                                  int *count_only) {
  std::string raw;
  if (!IsRichRegularNonSymlink(bookmarks_file) ||
      !base::ReadFileToStringWithMaxSize(bookmarks_file, &raw,
                                        kRichMaxImportBytes)) {
    return;
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return;
  }
  const base::DictValue *roots = parsed->GetDict().FindDict("roots");
  if (!roots) {
    return;
  }
  std::set<std::string> seen_urls;
  for (const auto [root_key, root_val] : *roots) {
    if (const base::DictValue *rd = root_val.GetIfDict()) {
      std::string label = "Bookmarks";
      if (root_key == "bookmark_bar" || root_key == "account_bookmark_bar") {
        label = "Bookmarks Bar";
      } else if (root_key == "synced" || root_key == "account_synced") {
        label = "Mobile Bookmarks";
      } else if (root_key == "other" || root_key == "account_other") {
        label = "Other Bookmarks";
      }
      WalkChromiumBookmarksNode(*rd, label, 0, out, &seen_urls, count_only);
    }
  }
}

bool IsSafeChromiumExtId(std::string_view id) {
  if (id.size() != 32) {
    return false;
  }
  for (char c : id) {
    if (c < 'a' || c > 'p') {
      return false;
    }
  }
  return true;
}

bool IsBuiltInChromeComponentId(std::string_view id) {
  return id == "pkedcjkdefgpdelpbcmbmeomcjbeemfm" ||
         id == "nmmhkkegccagdldgiimedpiccmgmieda" ||
         id == "mhjfbmdgcfjbbpaeojofohoefgiehjai" ||
         id == "neajdppkdcdipfabeoofebfddakdcjhd" ||
         id == "fcoeoabgfenejglbffodgkkbkcdhcgfn" ||
         id == "ahfgeienlihckogmohjhadlkjgocpleb";
}

std::string ResolveChromiumExtLocaleMessage(const base::FilePath &prof_dir,
                                            std::string_view ext_id,
                                            std::string_view rel_path,
                                            std::string_view default_locale,
                                            std::string_view msg_placeholder) {
  if (!base::StartsWith(msg_placeholder, "__MSG_") ||
      !base::EndsWith(msg_placeholder, "__") || msg_placeholder.size() <= 8) {
    return std::string(msg_placeholder);
  }
  const std::string_view key =
      msg_placeholder.substr(6, msg_placeholder.size() - 8);
  base::FilePath ext_root = prof_dir.AppendASCII("Extensions");
  base::FilePath ext_dir = ext_root.AppendASCII(ext_id);
  if (!IsSafeGeckoRelPath(rel_path)) {
    return std::string();
  }
  base::FilePath ver_dir = ext_root.AppendASCII(rel_path);
  if (!IsRichDirNonSymlink(ver_dir)) {
    ver_dir = ext_dir.AppendASCII(rel_path);
  }
  if (!IsRichDirNonSymlink(ver_dir)) {
    return std::string();
  }
  std::vector<std::string> candidates;
  if (!default_locale.empty() && IsSafeGeckoRelPath(default_locale)) {
    candidates.emplace_back(default_locale);
  }
  candidates.emplace_back("en");
  candidates.emplace_back("en_US");
  for (const std::string &loc : candidates) {
    base::FilePath msg_file = ver_dir.AppendASCII("_locales")
                                  .AppendASCII(loc)
                                  .AppendASCII("messages.json");
    std::string raw;
    if (!IsRichRegularNonSymlink(msg_file) ||
        !base::ReadFileToStringWithMaxSize(msg_file, &raw, 256 * 1024)) {
      continue;
    }
    std::optional<base::Value> parsed =
        base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
    const base::DictValue *dict = parsed ? parsed->GetIfDict() : nullptr;
    if (!dict) {
      continue;
    }
    for (const auto [mk, mv] : *dict) {
      if (base::EqualsCaseInsensitiveASCII(mk, key)) {
        if (const base::DictValue *md = mv.GetIfDict()) {
          if (const std::string *msg = md->FindString("message")) {
            return SanitizeChromeText(*msg, 80);
          }
        }
      }
    }
  }
  return std::string();
}

void ReadChromiumExtensions(const base::FilePath &prof_dir,
                            int *out_count,
                            base::ListValue *out_list) {
  base::FilePath prefs_path = prof_dir.AppendASCII("Preferences");
  std::string raw;
  if (!IsRichRegularNonSymlink(prefs_path) ||
      !base::ReadFileToStringWithMaxSize(prefs_path, &raw,
                                        kRichMaxImportBytes)) {
    return;
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  const base::DictValue *root = parsed ? parsed->GetIfDict() : nullptr;
  const base::DictValue *ext = root ? root->FindDict("extensions") : nullptr;
  const base::DictValue *settings = ext ? ext->FindDict("settings") : nullptr;
  if (!settings) {
    return;
  }
  std::set<std::string> seen_ids;
  for (const auto [ext_id, val] : *settings) {
    if (!IsSafeChromiumExtId(ext_id) ||
        IsBuiltInChromeComponentId(ext_id) || !seen_ids.insert(ext_id).second) {
      continue;
    }
    const base::DictValue *ed = val.GetIfDict();
    if (!ed) {
      continue;
    }
    const int state = ed->FindInt("state").value_or(1);
    if (state != 1) {
      continue;
    }
    const int loc = ed->FindInt("location").value_or(1);
    // Skip unpacked local dev extensions (4), component (5), external
    // component (10), and invalid locations (0).
    if (loc == 0 || loc == 4 || loc == 5 || loc == 10) {
      continue;
    }
    const base::DictValue *manifest = ed->FindDict("manifest");
    if (!manifest || manifest->FindDict("theme")) {
      continue;
    }
    const bool from_webstore = ed->FindBool("from_webstore").value_or(false);
    const std::string *m_update = manifest->FindString("update_url");
    const std::string *e_update = ed->FindString("update_url");
    auto is_cws_url = [](const std::string *u) {
      return u && (u->contains("clients2.google.com") ||
                   u->contains("chrome.google.com/webstore") ||
                   u->contains("chromewebstore.google.com"));
    };
    if (!from_webstore && !is_cws_url(m_update) && !is_cws_url(e_update)) {
      continue;
    }
    const std::string *raw_name = manifest->FindString("name");
    if (!raw_name || raw_name->empty()) {
      continue;
    }
    std::string name;
    if (base::StartsWith(*raw_name, "__MSG_")) {
      const std::string *rel = ed->FindString("path");
      const std::string *def_loc = manifest->FindString("default_locale");
      name = ResolveChromiumExtLocaleMessage(
          prof_dir, ext_id, rel ? *rel : std::string_view(),
          def_loc ? *def_loc : std::string_view(), *raw_name);
      if (name.empty()) {
        const std::string *short_name = manifest->FindString("short_name");
        if (short_name && !base::StartsWith(*short_name, "__MSG_")) {
          name = SanitizeChromeText(*short_name, 80);
        }
      }
    } else {
      name = SanitizeChromeText(*raw_name, 80);
    }
    if (name.empty()) {
      name = "Extension (" + ext_id.substr(0, 8) + ")";
    }
    if (out_count) {
      ++(*out_count);
    }
    if (out_list && out_list->size() < 40) {
      base::DictValue item;
      item.Set("id", ext_id);
      item.Set("name", name);
      item.Set("storeUrl",
               "https://chromewebstore.google.com/detail/" + ext_id);
      out_list->Append(std::move(item));
    }
  }
}

int CountChromiumHistoryRows(const base::FilePath &history_db) {
  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (!CopyAndOpenTempSqlite(history_db, "History", &temp_dir, &db) ||
      !db->DoesTableExist("urls")) {
    return 0;
  }
  sql::Statement stmt(db->GetUniqueStatement(
      "SELECT COUNT(*) FROM urls WHERE hidden = 0 AND last_visit_time > 0"));
  if (stmt.is_valid() && stmt.Step()) {
    return std::max(0, stmt.ColumnInt(0));
  }
  return 0;
}

int CountChromiumPasswordRows(const base::FilePath &login_db) {
  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (!CopyAndOpenTempSqlite(login_db, "LoginData", &temp_dir, &db) ||
      !db->DoesTableExist("logins")) {
    return 0;
  }
  sql::Statement stmt(db->GetUniqueStatement(
      "SELECT COUNT(*) FROM logins WHERE blacklisted_by_user = 0"));
  if (stmt.is_valid() && stmt.Step()) {
    return std::max(0, stmt.ColumnInt(0));
  }
  return 0;
}

void ReadChromiumHistoryDb(const base::FilePath &history_db,
                           std::vector<ImportedHistoryItem> *out) {
  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (!CopyAndOpenTempSqlite(history_db, "History", &temp_dir, &db) ||
      !db->DoesTableExist("urls")) {
    return;
  }
  sql::Statement stmt(db->GetUniqueStatement(
      "SELECT url, title, last_visit_time FROM urls "
      "WHERE hidden = 0 AND last_visit_time > 0 "
      "ORDER BY last_visit_time DESC LIMIT 5000"));
  if (!stmt.is_valid()) {
    return;
  }
  std::set<std::string> seen;
  while (stmt.Step() && out->size() < kRichMaxHistory) {
    GURL gurl(stmt.ColumnStringView(0));
    if (!IsRichImportableHttpUrl(gurl) || !seen.insert(gurl.spec()).second) {
      continue;
    }
    std::string title = SanitizeChromeText(stmt.ColumnString(1), 140);
    int64_t raw_ts = stmt.ColumnInt64(2);
    base::Time visit_time =
        raw_ts > 0 ? base::Time::FromDeltaSinceWindowsEpoch(
                         base::Microseconds(raw_ts))
                   : base::Time::Now();
    out->push_back(ImportedHistoryItem{
        gurl.spec(),
        title.empty() ? std::string(gurl.host()) : title,
        visit_time,
    });
  }
}

base::FilePath ResolveRichSpecBaseDir(const base::FilePath &home,
                                      const base::FilePath &app_sup,
                                      const MacBrowserSpec &spec) {
  if (spec.browser_id == "safari") {
    return home.empty() ? base::FilePath()
                        : home.AppendASCII("Library").AppendASCII("Safari");
  }
  if (spec.browser_id == "safari_tp") {
    return home.empty()
               ? base::FilePath()
               : home.AppendASCII("Library")
                     .AppendASCII("SafariTechnologyPreview");
  }
  if (spec.browser_id == "duckduckgo" && !home.empty()) {
    base::FilePath ddg_container =
        home.AppendASCII("Library")
            .AppendASCII("Containers")
            .AppendASCII("com.duckduckgo.macos.browser")
            .AppendASCII("Data")
            .AppendASCII("Library")
            .AppendASCII("Application Support");
    if (IsRichDirNonSymlink(ddg_container)) {
      return ddg_container;
    }
  }
  return AppendSafeRelSegments(app_sup, spec.app_support_rel);
}

base::FilePath ResolveRichChromiumUserDataDir(const base::FilePath &home,
                                               const base::FilePath &app_sup,
                                               const MacBrowserSpec &spec) {
  base::FilePath base_dir = ResolveRichSpecBaseDir(home, app_sup, spec);
  if (base_dir.empty()) {
    return base::FilePath();
  }
  base::FilePath ud = base_dir.AppendASCII("User Data");
  if (IsRichDirNonSymlink(ud) &&
      (IsRichRegularNonSymlink(ud.AppendASCII("Local State")) ||
       IsRichDirNonSymlink(ud.AppendASCII("Default")) ||
       IsRichRegularNonSymlink(ud.AppendASCII("Bookmarks")) ||
       IsRichRegularNonSymlink(ud.AppendASCII("History")))) {
    return ud;
  }
  return base_dir;
}

std::vector<RichProfileScan> ScanChromiumProfiles(
    const base::FilePath &user_data_dir,
    std::string_view source,
    const base::FilePath &app_sup,
    bool check_arc_sidebar = false) {
  std::vector<RichProfileScan> out;

  int arc_sidebar_spaces = 0;
  int arc_sidebar_bookmarks = 0;
  const bool scan_sidebar =
      (source == "arc" || source == "byearc" || check_arc_sidebar);
  if (scan_sidebar && !user_data_dir.empty()) {
    base::FilePath sb_root =
        user_data_dir.BaseName().AsUTF8Unsafe() == "User Data"
            ? user_data_dir.DirName()
            : user_data_dir;
    base::FilePath sb = sb_root.AppendASCII("StorableSidebar.json");
    if (!IsRichRegularNonSymlink(sb) && source == "arc" && !app_sup.empty()) {
      sb = app_sup.AppendASCII("Arc").AppendASCII("StorableSidebar.json");
    }
    std::string raw;
    if (IsRichRegularNonSymlink(sb) &&
        base::ReadFileToStringWithMaxSize(sb, &raw, kRichMaxImportBytes)) {
      BrowserImportData arc_tmp;
      std::set<std::string> seen;
      ParseRichJsonWithRust("arc_sidebar", raw, &arc_tmp, &seen);
      arc_sidebar_spaces = static_cast<int>(arc_tmp.spaces.size());
      arc_sidebar_bookmarks = static_cast<int>(arc_tmp.bookmarks.size());
    }
  }

  if (user_data_dir.empty() || !IsRichDirNonSymlink(user_data_dir)) {
    if (scan_sidebar &&
        (arc_sidebar_spaces > 0 || arc_sidebar_bookmarks > 0)) {
      RichProfileScan scan;
      scan.dir_name = "Default";
      scan.display_name = "Personal";
      scan.is_primary = true;
      scan.bookmarks_count = arc_sidebar_bookmarks;
      scan.spaces_count = arc_sidebar_spaces;
      out.push_back(std::move(scan));
    }
    return out;
  }

  struct LocalStateMeta {
    std::string name;
    std::string email;
  };
  std::unordered_map<std::string, LocalStateMeta> meta_by_dir;
  std::string last_used_dir;

  base::FilePath ls_path = user_data_dir.AppendASCII("Local State");
  std::string ls_raw;
  if (IsRichRegularNonSymlink(ls_path) &&
      base::ReadFileToStringWithMaxSize(ls_path, &ls_raw,
                                        kRichMaxImportBytes)) {
    if (auto parsed = base::JSONReader::Read(ls_raw, base::JSON_PARSE_RFC);
        parsed && parsed->is_dict()) {
      if (const base::DictValue *prof = parsed->GetDict().FindDict("profile")) {
        if (const std::string *lu = prof->FindString("last_used")) {
          if (IsSafeChromiumProfileDirName(*lu)) {
            last_used_dir = *lu;
          }
        }
        if (last_used_dir.empty()) {
          if (const base::ListValue *active =
                  prof->FindList("last_active_profiles")) {
            if (!active->empty() && (*active)[0].is_string() &&
                IsSafeChromiumProfileDirName((*active)[0].GetString())) {
              last_used_dir = (*active)[0].GetString();
            }
          }
        }
        if (const base::DictValue *cache = prof->FindDict("info_cache")) {
          for (const auto [dir_key, val] : *cache) {
            if (!IsSafeChromiumProfileDirName(dir_key)) {
              continue;
            }
            const base::DictValue *info = val.GetIfDict();
            if (!info) {
              continue;
            }
            LocalStateMeta meta;
            for (const char *field : {"name", "shortcut_name", "gaia_name"}) {
              if (const std::string *s = info->FindString(field)) {
                std::string clean = SanitizeSpaceLabel(*s, 32);
                if (!clean.empty()) {
                  meta.name = std::move(clean);
                  break;
                }
              }
            }
            if (const std::string *email = info->FindString("user_name")) {
              meta.email = SanitizeChromeText(*email, 96);
            }
            if (meta.name.empty()) {
              meta.name = dir_key;
            }
            meta_by_dir[dir_key] = std::move(meta);
          }
        }
      }
    }
  }

  std::set<std::string> dir_names;
  for (const auto &[dir_key, _] : meta_by_dir) {
    if (IsRichDirNonSymlink(user_data_dir.AppendASCII(dir_key))) {
      dir_names.insert(dir_key);
    }
  }
  if (IsRichDirNonSymlink(user_data_dir.AppendASCII("Default"))) {
    dir_names.insert("Default");
  }
  base::FileEnumerator prof_enum(
      user_data_dir, false, base::FileEnumerator::DIRECTORIES, "Profile *");
  for (base::FilePath p = prof_enum.Next(); !p.empty(); p = prof_enum.Next()) {
    std::string base_name = p.BaseName().AsUTF8Unsafe();
    if (IsSafeChromiumProfileDirName(base_name) && IsRichDirNonSymlink(p)) {
      dir_names.insert(std::move(base_name));
    }
  }

  std::vector<std::string> ordered(dir_names.begin(), dir_names.end());
  auto sort_key = [](const std::string &name) -> std::pair<int, int> {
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
            [&](const std::string &a, const std::string &b) {
              return sort_key(a) < sort_key(b);
            });

  for (const std::string &dir_name : ordered) {
    if (out.size() >= 12) {
      break;
    }
    base::FilePath prof_dir = user_data_dir.AppendASCII(dir_name);
    RichProfileScan scan;
    scan.dir_name = dir_name;
    auto it = meta_by_dir.find(dir_name);
    scan.display_name = (it != meta_by_dir.end() && !it->second.name.empty())
                            ? it->second.name
                            : dir_name;
    if (scan.dir_name == "Default" &&
        (scan.display_name == "Default" || scan.display_name == "Person 1")) {
      scan.display_name = "Personal";
    }
    scan.email = (it != meta_by_dir.end()) ? it->second.email : std::string();
    scan.is_primary = !last_used_dir.empty()
                          ? (dir_name == last_used_dir)
                          : out.empty();
    ReadOrCountChromiumBookmarks(prof_dir.AppendASCII("Bookmarks"), nullptr,
                                 &scan.bookmarks_count);
    scan.history_count =
        CountChromiumHistoryRows(prof_dir.AppendASCII("History"));
    ReadChromiumExtensions(prof_dir, &scan.extensions_count, nullptr);
    scan.passwords_count =
        CountChromiumPasswordRows(prof_dir.AppendASCII("Login Data"));
    if (scan_sidebar && out.empty()) {
      scan.spaces_count = arc_sidebar_spaces;
      scan.bookmarks_count += arc_sidebar_bookmarks;
    }
    out.push_back(std::move(scan));
  }

  // Fallback for root-level User Data / Opera / single-dir Chromium forks.
  if (out.empty()) {
    int direct_bm = 0;
    ReadOrCountChromiumBookmarks(user_data_dir.AppendASCII("Bookmarks"),
                                 nullptr, &direct_bm);
    const int direct_hist =
        CountChromiumHistoryRows(user_data_dir.AppendASCII("History"));
    int direct_ext = 0;
    ReadChromiumExtensions(user_data_dir, &direct_ext, nullptr);
    const int direct_pw =
        CountChromiumPasswordRows(user_data_dir.AppendASCII("Login Data"));
    if (direct_bm > 0 || direct_hist > 0 || direct_ext > 0 || direct_pw > 0 ||
        arc_sidebar_spaces > 0 || arc_sidebar_bookmarks > 0) {
      RichProfileScan scan;
      scan.dir_name = "Default";
      scan.display_name = "Personal";
      scan.is_primary = true;
      scan.bookmarks_count = direct_bm + arc_sidebar_bookmarks;
      scan.history_count = direct_hist;
      scan.extensions_count = direct_ext;
      scan.passwords_count = direct_pw;
      scan.spaces_count = arc_sidebar_spaces;
      out.push_back(std::move(scan));
    }
  } else if (!std::any_of(out.begin(), out.end(),
                          [](const RichProfileScan &s) { return s.is_primary; })) {
    out.front().is_primary = true;
  }
  return out;
}

struct GeckoProfileEntry {
  std::string dir_name;
  std::string display_name;
  base::FilePath path;
  bool is_primary = false;
};

std::vector<GeckoProfileEntry> EnumerateGeckoProfiles(
    const base::FilePath &root_dir) {
  std::vector<GeckoProfileEntry> out;
  if (root_dir.empty() || !IsRichDirNonSymlink(root_dir)) {
    return out;
  }

  std::set<std::string> seen_paths;
  std::string install_default_rel;
  base::FilePath ini_path = root_dir.AppendASCII("profiles.ini");
  std::string ini_raw;
  if (IsRichRegularNonSymlink(ini_path) &&
      base::ReadFileToStringWithMaxSize(ini_path, &ini_raw, 512 * 1024)) {
    std::string section;
    std::string name;
    std::string path_val;
    bool is_relative = true;
    bool is_default = false;
    auto flush_section = [&]() {
      if (!base::StartsWith(section, "Profile") || path_val.empty()) {
        name.clear();
        path_val.clear();
        is_relative = true;
        is_default = false;
        return;
      }
      base::FilePath resolved;
      std::string rel_key = path_val;
      if (is_relative) {
        if (!IsSafeGeckoRelPath(path_val)) {
          name.clear();
          path_val.clear();
          is_relative = true;
          is_default = false;
          return;
        }
        resolved = root_dir.AppendASCII(path_val);
      } else {
        base::FilePath abs = base::FilePath::FromUTF8Unsafe(path_val);
        if (!root_dir.IsParent(abs)) {
          name.clear();
          path_val.clear();
          is_relative = true;
          is_default = false;
          return;
        }
        resolved = abs;
        rel_key = abs.BaseName().AsUTF8Unsafe();
      }
      if (IsRichDirNonSymlink(resolved) &&
          seen_paths.insert(resolved.value()).second) {
        std::string clean_name = SanitizeSpaceLabel(name, 32);
        if (clean_name.empty() ||
            base::EqualsCaseInsensitiveASCII(clean_name, "default-release") ||
            base::EqualsCaseInsensitiveASCII(clean_name, "default") ||
            base::StartsWith(clean_name, "Default (",
                             base::CompareCase::INSENSITIVE_ASCII)) {
          clean_name = "Personal";
        }
        out.push_back(GeckoProfileEntry{
            rel_key,
            clean_name,
            resolved,
            is_default,
        });
      }
      name.clear();
      path_val.clear();
      is_relative = true;
      is_default = false;
    };

    for (const std::string_view raw_line :
         base::SplitStringPiece(ini_raw, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (raw_line.starts_with('#') || raw_line.starts_with(';')) {
        continue;
      }
      if (raw_line.starts_with('[') && raw_line.ends_with(']') &&
          raw_line.size() > 2) {
        flush_section();
        section = std::string(raw_line.substr(1, raw_line.size() - 2));
        continue;
      }
      size_t eq = raw_line.find('=');
      if (eq == std::string_view::npos) {
        continue;
      }
      const std::string_view k =
          base::TrimWhitespaceASCII(raw_line.substr(0, eq), base::TRIM_ALL);
      const std::string_view v =
          base::TrimWhitespaceASCII(raw_line.substr(eq + 1), base::TRIM_ALL);
      if (base::StartsWith(section, "Install")) {
        if (k == "Default" && IsSafeGeckoRelPath(v)) {
          install_default_rel = std::string(v);
        }
        continue;
      }
      if (k == "Name") {
        name = std::string(v);
      } else if (k == "Path") {
        path_val = std::string(v);
      } else if (k == "IsRelative") {
        is_relative = (v == "1");
      } else if (k == "Default") {
        is_default = (v == "1");
      }
    }
    flush_section();
  }

  base::FilePath profiles_dir = root_dir.AppendASCII("Profiles");
  if (IsRichDirNonSymlink(profiles_dir)) {
    base::FileEnumerator e(profiles_dir, false,
                           base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
      if (out.size() >= 12) {
        break;
      }
      if (!IsRichDirNonSymlink(p) || !seen_paths.insert(p.value()).second) {
        continue;
      }
      const std::string base_name = p.BaseName().AsUTF8Unsafe();
      if (!IsSafeGeckoRelPath(base_name)) {
        continue;
      }
      if (!IsRichRegularNonSymlink(p.AppendASCII("places.sqlite")) &&
          !IsRichDirNonSymlink(p.AppendASCII("bookmarkbackups"))) {
        continue;
      }
      std::string label = SanitizeSpaceLabel(base_name, 32);
      if (base_name.find(".default") != std::string::npos || label.empty()) {
        label = "Personal";
      }
      out.push_back(GeckoProfileEntry{
          "Profiles/" + base_name,
          label,
          p,
          false,
      });
    }
  }

  if (!install_default_rel.empty()) {
    for (auto &entry : out) {
      if (entry.dir_name == install_default_rel) {
        entry.is_primary = true;
      }
    }
  }
  if (!out.empty() && !std::any_of(out.begin(), out.end(),
                                   [](const GeckoProfileEntry &e) {
                                     return e.is_primary;
                                   })) {
    out.front().is_primary = true;
  }
  return out;
}

void ReadGeckoExtensions(const base::FilePath &prof_dir,
                         int *out_count,
                         base::ListValue *out_list) {
  base::FilePath ext_file = prof_dir.AppendASCII("extensions.json");
  std::string raw;
  if (!IsRichRegularNonSymlink(ext_file) ||
      !base::ReadFileToStringWithMaxSize(ext_file, &raw,
                                        kRichMaxImportBytes)) {
    return;
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  const base::DictValue *root = parsed ? parsed->GetIfDict() : nullptr;
  const base::ListValue *addons = root ? root->FindList("addons") : nullptr;
  if (!addons) {
    return;
  }
  std::set<std::string> seen_ids;
  for (const base::Value &v : *addons) {
    const base::DictValue *ad = v.GetIfDict();
    if (!ad) {
      continue;
    }
    const std::string *type = ad->FindString("type");
    if (type && *type != "extension") {
      continue;
    }
    const std::string *loc = ad->FindString("location");
    if (loc && (*loc == "app-builtin" || *loc == "app-system-defaults" ||
                *loc == "app-builtin-addons")) {
      continue;
    }
    const std::string *id = ad->FindString("id");
    if (!id || id->empty() || !seen_ids.insert(*id).second) {
      continue;
    }
    std::string name;
    std::string hp;
    if (const base::DictValue *dl = ad->FindDict("defaultLocale")) {
      if (const std::string *n = dl->FindString("name")) {
        name = SanitizeChromeText(*n, 80);
      }
      if (const std::string *h = dl->FindString("homepageURL")) {
        GURL u(*h);
        if (u.is_valid() && u.SchemeIsHTTPOrHTTPS()) {
          hp = u.spec();
        }
      }
    }
    if (name.empty()) {
      continue;
    }
    if (out_count) {
      ++(*out_count);
    }
    if (out_list && out_list->size() < 40) {
      base::DictValue item;
      item.Set("id", SanitizeChromeText(*id, 80));
      item.Set("name", name);
      if (!hp.empty()) {
        item.Set("storeUrl", hp);
      } else {
        item.Set("storeUrl",
                 "https://addons.mozilla.org/firefox/search/?q=" +
                     base::EscapeQueryParamValue(name, /*use_plus=*/false));
      }
      out_list->Append(std::move(item));
    }
  }
}

int CountGeckoPasswords(const base::FilePath &prof_dir) {
  base::FilePath logins = prof_dir.AppendASCII("logins.json");
  std::string raw;
  if (!IsRichRegularNonSymlink(logins) ||
      !base::ReadFileToStringWithMaxSize(logins, &raw, kRichMaxImportBytes)) {
    return 0;
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  const base::DictValue *root = parsed ? parsed->GetIfDict() : nullptr;
  const base::ListValue *arr = root ? root->FindList("logins") : nullptr;
  return arr ? static_cast<int>(arr->size()) : 0;
}

void ScanGeckoPlaces(const base::FilePath &prof_dir,
                     std::string_view source,
                     RichProfileScan *scan) {
  base::FilePath places = prof_dir.AppendASCII("places.sqlite");
  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (CopyAndOpenTempSqlite(places, "places.sqlite", &temp_dir, &db)) {
    if (db->DoesTableExist("moz_bookmarks") &&
        db->DoesTableExist("moz_places")) {
      sql::Statement b_stmt(db->GetUniqueStatement(
          "SELECT COUNT(DISTINCT p.url) FROM moz_bookmarks b "
          "JOIN moz_places p ON b.fk = p.id "
          "WHERE b.type = 1 AND p.url LIKE 'http%'"));
      if (b_stmt.is_valid() && b_stmt.Step()) {
        scan->bookmarks_count = std::max(0, b_stmt.ColumnInt(0));
      }
      sql::Statement h_stmt(db->GetUniqueStatement(
          "SELECT COUNT(*) FROM moz_places "
          "WHERE hidden = 0 AND last_visit_date > 0 AND url LIKE 'http%'"));
      if (h_stmt.is_valid() && h_stmt.Step()) {
        scan->history_count = std::max(0, h_stmt.ColumnInt(0));
      }
    }
    if ((source == "zen" || source == "zen_twilight" ||
         source == "zen_nightly") &&
        db->DoesTableExist("zen_workspaces")) {
      sql::Statement z_stmt(
          db->GetUniqueStatement("SELECT COUNT(*) FROM zen_workspaces"));
      if (z_stmt.is_valid() && z_stmt.Step()) {
        scan->spaces_count = std::max(0, z_stmt.ColumnInt(0));
      }
    }
  }
  if (scan->bookmarks_count == 0) {
    BrowserImportData fallback_bm;
    std::set<std::string> seen;
    base::FilePath html = prof_dir.AppendASCII("bookmarks.html");
    std::string raw;
    if (IsRichRegularNonSymlink(html) &&
        base::ReadFileToStringWithMaxSize(html, &raw, kRichMaxImportBytes)) {
      ParseRichHtmlWithRust(raw, &fallback_bm, &seen);
    }
    base::FilePath backups = prof_dir.AppendASCII("bookmarkbackups");
    if (IsRichDirNonSymlink(backups)) {
      base::FileEnumerator e(backups, false, base::FileEnumerator::FILES,
                             "*.json");
      for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
        if (base::ReadFileToStringWithMaxSize(p, &raw, kRichMaxImportBytes)) {
          ParseRichJsonWithRust("zen", raw, &fallback_bm, &seen);
        }
      }
    }
    scan->bookmarks_count = static_cast<int>(fallback_bm.bookmarks.size());
  }
}

void ReadGeckoPlacesData(const base::FilePath &prof_dir,
                         std::string_view source,
                         bool want_bookmarks,
                         bool want_history,
                         bool want_spaces,
                         std::vector<ImportedBookmarkItem> *out_bm,
                         std::vector<ImportedHistoryItem> *out_hist,
                         base::ListValue *out_spaces) {
  std::set<std::string> seen_urls;
  std::set<std::string> seen_hist;
  const std::string default_folder =
      source == "firefox" ? "Firefox Bookmarks" : "Zen Bookmarks";

  base::FilePath places = prof_dir.AppendASCII("places.sqlite");
  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (CopyAndOpenTempSqlite(places, "places.sqlite", &temp_dir, &db)) {
    if (want_bookmarks && db->DoesTableExist("moz_bookmarks") &&
        db->DoesTableExist("moz_places")) {
      sql::Statement b_stmt(db->GetUniqueStatement(
          "SELECT p.url, COALESCE(NULLIF(b.title, ''), p.title), "
          "COALESCE(parent.title, '') "
          "FROM moz_bookmarks b "
          "JOIN moz_places p ON b.fk = p.id "
          "LEFT JOIN moz_bookmarks parent ON b.parent = parent.id "
          "WHERE b.type = 1 AND p.url LIKE 'http%' "
          "ORDER BY b.dateAdded DESC LIMIT 5000"));
      if (b_stmt.is_valid()) {
        while (b_stmt.Step() && out_bm->size() < kRichMaxBookmarks) {
          GURL gurl(b_stmt.ColumnStringView(0));
          if (!IsRichImportableHttpUrl(gurl) ||
              !seen_urls.insert(gurl.spec()).second) {
            continue;
          }
          std::string title = SanitizeChromeText(b_stmt.ColumnString(1), 140);
          std::string folder = SanitizeChromeText(b_stmt.ColumnString(2), 48);
          out_bm->push_back(ImportedBookmarkItem{
              gurl.spec(),
              title.empty() ? std::string(gurl.host()) : title,
              folder.empty() ? default_folder : folder,
          });
        }
      }
    }
    if (want_history && db->DoesTableExist("moz_places")) {
      sql::Statement h_stmt(db->GetUniqueStatement(
          "SELECT url, title, last_visit_date FROM moz_places "
          "WHERE hidden = 0 AND last_visit_date > 0 AND url LIKE 'http%' "
          "ORDER BY last_visit_date DESC LIMIT 5000"));
      if (h_stmt.is_valid()) {
        while (h_stmt.Step() && out_hist->size() < kRichMaxHistory) {
          GURL gurl(h_stmt.ColumnStringView(0));
          if (!IsRichImportableHttpUrl(gurl) ||
              !seen_hist.insert(gurl.spec()).second) {
            continue;
          }
          std::string title = SanitizeChromeText(h_stmt.ColumnString(1), 140);
          int64_t pr_us = h_stmt.ColumnInt64(2);
          base::Time vt =
              pr_us > 0 ? base::Time::FromSecondsSinceUnixEpoch(
                              static_cast<double>(pr_us) / 1000000.0)
                        : base::Time::Now();
          out_hist->push_back(ImportedHistoryItem{
              gurl.spec(),
              title.empty() ? std::string(gurl.host()) : title,
              vt,
          });
        }
      }
    }
    if (want_spaces &&
        (source == "zen" || source == "zen_twilight" ||
         source == "zen_nightly") &&
        out_spaces && db->DoesTableExist("zen_workspaces")) {
      sql::Statement z_stmt(
          db->GetUniqueStatement("SELECT name, icon FROM zen_workspaces"));
      if (z_stmt.is_valid()) {
        while (z_stmt.Step() && out_spaces->size() < 12) {
          std::string name = SanitizeSpaceLabel(z_stmt.ColumnString(0), 24);
          if (name.empty()) {
            continue;
          }
          base::DictValue sp;
          sp.Set("name", name);
          std::string icon = SanitizeChromeText(z_stmt.ColumnString(1), 20);
          sp.Set("icon", icon.empty() ? "circle" : icon);
          out_spaces->Append(std::move(sp));
        }
      }
    }
  }

  if (want_bookmarks && out_bm->empty()) {
    BrowserImportData fallback;
    base::FilePath html = prof_dir.AppendASCII("bookmarks.html");
    std::string raw;
    if (IsRichRegularNonSymlink(html) &&
        base::ReadFileToStringWithMaxSize(html, &raw, kRichMaxImportBytes)) {
      ParseRichHtmlWithRust(raw, &fallback, &seen_urls);
    }
    base::FilePath backups = prof_dir.AppendASCII("bookmarkbackups");
    if (IsRichDirNonSymlink(backups)) {
      base::FileEnumerator e(backups, false, base::FileEnumerator::FILES,
                             "*.json");
      for (base::FilePath p = e.Next(); !p.empty(); p = e.Next()) {
        if (base::ReadFileToStringWithMaxSize(p, &raw, kRichMaxImportBytes)) {
          ParseRichJsonWithRust("zen", raw, &fallback, &seen_urls);
        }
      }
    }
    for (auto &b : fallback.bookmarks) {
      if (out_bm->size() >= kRichMaxBookmarks) {
        break;
      }
      out_bm->push_back(std::move(b));
    }
  }
}

bool ProbeTccBlockedPath(const base::FilePath &path) {
  base::ScopedFD fd(open(path.value().c_str(), O_RDONLY));
  if (!fd.is_valid()) {
    return errno == EPERM || errno == EACCES;
  }
  return false;
}

void ScanSafariLikeDir(const base::FilePath &safari_dir,
                       const base::FilePath &app_fallback_dir,
                       bool check_system_safari,
                       bool *installed,
                       bool *tcc_blocked,
                       RichProfileScan *scan) {
  const bool app_exists =
      check_system_safari &&
      (base::DirectoryExists(base::FilePath("/Applications/Safari.app")) ||
       base::DirectoryExists(
           base::FilePath("/System/Applications/Safari.app")));
  const bool dir_exists = !safari_dir.empty() && IsRichDirNonSymlink(safari_dir);
  *installed = app_exists || dir_exists ||
               (!app_fallback_dir.empty() &&
                base::DirectoryExists(app_fallback_dir));
  if (!dir_exists) {
    return;
  }
  base::FilePath plist_path = safari_dir.AppendASCII("Bookmarks.plist");
  if (!IsRichRegularNonSymlink(plist_path) &&
      IsRichRegularNonSymlink(
          safari_dir.AppendASCII("Defaults").AppendASCII("favourites.plist"))) {
    plist_path =
        safari_dir.AppendASCII("Defaults").AppendASCII("favourites.plist");
  }
  base::FilePath hist_path = safari_dir.AppendASCII("History.db");
  if (!IsRichRegularNonSymlink(hist_path) &&
      IsRichRegularNonSymlink(safari_dir.AppendASCII("history.db"))) {
    hist_path = safari_dir.AppendASCII("history.db");
  }
  if (ProbeTccBlockedPath(plist_path) || ProbeTccBlockedPath(hist_path)) {
    *tcc_blocked = true;
    return;
  }

  BrowserImportData tmp;
  std::set<std::string> seen;
  std::string xml_raw;
  if (IsRichRegularNonSymlink(plist_path)) {
    if (base::ReadFileToStringWithMaxSize(plist_path, &xml_raw,
                                          kRichMaxImportBytes) &&
        base::TrimWhitespaceASCII(xml_raw, base::TRIM_LEADING)
            .starts_with("<")) {
      ParseRichSafariXmlWithRust(xml_raw, &tmp, &seen);
    } else {
      bool plist_tcc = false;
      std::string err;
      ReadSafariBookmarksPlistMac(plist_path, &tmp.bookmarks, &plist_tcc, &err);
      if (plist_tcc) {
        *tcc_blocked = true;
        return;
      }
    }
  }
  scan->bookmarks_count = static_cast<int>(tmp.bookmarks.size());

  base::ScopedTempDir temp_dir;
  std::unique_ptr<sql::Database> db;
  if (CopyAndOpenTempSqlite(hist_path, "History.db", &temp_dir, &db) &&
      db->DoesTableExist("history_items") &&
      db->DoesTableExist("history_visits")) {
    sql::Statement stmt(db->GetUniqueStatement(
        "SELECT COUNT(DISTINCT hi.id) FROM history_items hi "
        "JOIN history_visits hv ON hv.history_item = hi.id "
        "WHERE hi.url LIKE 'http%'"));
    if (stmt.is_valid() && stmt.Step()) {
      scan->history_count = std::max(0, stmt.ColumnInt(0));
    }
  }
}

void ReadSafariLikeData(const base::FilePath &safari_dir,
                        bool want_bookmarks,
                        bool want_history,
                        BrowserImportData *data,
                        bool *out_tcc_blocked) {
  base::FilePath plist_path = safari_dir.AppendASCII("Bookmarks.plist");
  if (!IsRichRegularNonSymlink(plist_path) &&
      IsRichRegularNonSymlink(
          safari_dir.AppendASCII("Defaults").AppendASCII("favourites.plist"))) {
    plist_path =
        safari_dir.AppendASCII("Defaults").AppendASCII("favourites.plist");
  }
  base::FilePath hist_path = safari_dir.AppendASCII("History.db");
  if (!IsRichRegularNonSymlink(hist_path) &&
      IsRichRegularNonSymlink(safari_dir.AppendASCII("history.db"))) {
    hist_path = safari_dir.AppendASCII("history.db");
  }

  if (ProbeTccBlockedPath(plist_path) || ProbeTccBlockedPath(hist_path)) {
    *out_tcc_blocked = true;
    data->ok = false;
    data->error =
        "macOS Privacy protects Safari bookmarks and history. Grant Full Disk "
        "Access to Ass in System Settings, or import Safari Bookmarks HTML.";
    return;
  }

  std::set<std::string> seen_urls;
  if (want_bookmarks && IsRichRegularNonSymlink(plist_path)) {
    std::string xml_raw;
    if (base::ReadFileToStringWithMaxSize(plist_path, &xml_raw,
                                          kRichMaxImportBytes) &&
        base::TrimWhitespaceASCII(xml_raw, base::TRIM_LEADING)
            .starts_with("<")) {
      ParseRichSafariXmlWithRust(xml_raw, data, &seen_urls);
    } else {
      bool plist_tcc = false;
      std::string err;
      ReadSafariBookmarksPlistMac(plist_path, &data->bookmarks, &plist_tcc,
                                  &err);
      if (plist_tcc) {
        *out_tcc_blocked = true;
        data->ok = false;
        data->error =
            "macOS Privacy protects Safari bookmarks and history. Grant Full "
            "Disk Access to Ass in System Settings, or import Safari "
            "Bookmarks HTML.";
        return;
      }
    }
  }

  if (want_history) {
    base::ScopedTempDir temp_dir;
    std::unique_ptr<sql::Database> db;
    if (CopyAndOpenTempSqlite(hist_path, "History.db", &temp_dir, &db) &&
        db->DoesTableExist("history_items") &&
        db->DoesTableExist("history_visits")) {
      sql::Statement stmt(db->GetUniqueStatement(
          "SELECT hi.url, hv.title, hv.visit_time "
          "FROM history_items hi "
          "JOIN history_visits hv ON hv.history_item = hi.id "
          "WHERE hi.url LIKE 'http%' "
          "ORDER BY hv.visit_time DESC LIMIT 5000"));
      if (stmt.is_valid()) {
        std::set<std::string> seen_hist;
        while (stmt.Step() && data->history.size() < kRichMaxHistory) {
          GURL gurl(stmt.ColumnStringView(0));
          if (!IsRichImportableHttpUrl(gurl) ||
              !seen_hist.insert(gurl.spec()).second) {
            continue;
          }
          std::string title = SanitizeChromeText(stmt.ColumnString(1), 140);
          double cf_sec = stmt.ColumnDouble(2);
          base::Time vt =
              cf_sec > 0.0
                  ? base::Time::FromSecondsSinceUnixEpoch(
                        cf_sec + kSafariCoreDataEpochOffsetSeconds)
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
  data->ok = true;
}

bool IsRichSupportedImportSource(std::string_view src) {
  if (src == "html" || src == "safari_html" || src == "ass_bundle") {
    return true;
  }
  return FindMacBrowserSpec(src).has_value();
}

base::DictValue BuildRichProfileDict(const RichProfileScan &p) {
  base::DictValue item;
  item.Set("dirName", p.dir_name);
  item.Set("displayName", p.display_name);
  item.Set("profileName", p.display_name);
  item.Set("email", p.email);
  item.Set("isPrimary", p.is_primary);
  item.Set("bookmarksCount", p.bookmarks_count);
  item.Set("historyCount", p.history_count);
  item.Set("extensionsCount", p.extensions_count);
  item.Set("passwordsCount", p.passwords_count);
  item.Set("spacesCount", p.spaces_count);
  item.Set("hasBookmarks", p.bookmarks_count > 0);
  item.Set("hasHistory", p.history_count > 0);
  item.Set("hasExtensions", p.extensions_count > 0);
  item.Set("hasPasswords", p.passwords_count > 0);
  return item;
}

std::string ResolveIconForSpec(const MacBrowserSpec &spec) {
  std::string url = GetMacBrowserIconDataUrl(spec.bundle_id, spec.app_name,
                                             spec.explicit_app_path);
  if (url.empty() &&
      (!spec.alt_bundle_id.empty() || !spec.alt_app_name.empty())) {
    url = GetMacBrowserIconDataUrl(spec.alt_bundle_id, spec.alt_app_name,
                                   spec.explicit_app_path);
  }
  return url;
}

bool HasSpecAppInstalled(const MacBrowserSpec &spec) {
  if (!spec.explicit_app_path.empty() &&
      base::DirectoryExists(base::FilePath(spec.explicit_app_path))) {
    return true;
  }
  if (HasMacBrowserAppInstalled(spec.bundle_id, spec.app_name)) {
    return true;
  }
  if (!spec.alt_bundle_id.empty() || !spec.alt_app_name.empty()) {
    return HasMacBrowserAppInstalled(spec.alt_bundle_id, spec.alt_app_name);
  }
  return false;
}

base::DictValue ScanInstalledBrowsersOnWorker() {
  const base::FilePath home = ResolveRichHomeDir();
  const base::FilePath app_sup =
      home.empty()
          ? base::FilePath()
          : home.AppendASCII("Library").AppendASCII("Application Support");

  base::ListValue browsers_list;
  bool safari_tcc_blocked = false;
  std::vector<MacBrowserSpec> all_specs = DiscoverAllMacBrowsers();

  for (const MacBrowserSpec &spec : all_specs) {
    bool installed = false;
    bool tcc_blocked = false;
    std::vector<RichProfileScan> profiles;
    const bool app_installed = HasSpecAppInstalled(spec);

    if (!home.empty()) {
      if (spec.engine == BrowserEngineKind::kChromium) {
        base::FilePath ud = ResolveRichChromiumUserDataDir(home, app_sup, spec);
        base::FilePath raw_dir = ResolveRichSpecBaseDir(home, app_sup, spec);
        const bool has_dir =
            (!ud.empty() && IsRichDirNonSymlink(ud)) ||
            (!raw_dir.empty() && IsRichDirNonSymlink(raw_dir));
        installed = has_dir || app_installed;
        if (has_dir) {
          profiles = ScanChromiumProfiles(ud, spec.browser_id, app_sup,
                                          spec.has_arc_sidebar);
        }
      } else if (spec.engine == BrowserEngineKind::kGecko) {
        base::FilePath root = ResolveRichSpecBaseDir(home, app_sup, spec);
        const bool has_dir = !root.empty() && IsRichDirNonSymlink(root);
        installed = has_dir || app_installed;
        if (has_dir) {
          for (const auto &gp : EnumerateGeckoProfiles(root)) {
            if (profiles.size() >= 12) {
              break;
            }
            RichProfileScan scan;
            scan.dir_name = gp.dir_name;
            scan.display_name = gp.display_name;
            scan.is_primary = gp.is_primary;
            ScanGeckoPlaces(gp.path, spec.browser_id, &scan);
            ReadGeckoExtensions(gp.path, &scan.extensions_count, nullptr);
            scan.passwords_count = CountGeckoPasswords(gp.path);
            profiles.push_back(std::move(scan));
          }
        }
      } else if (spec.engine == BrowserEngineKind::kWebKitSafari ||
                 spec.engine == BrowserEngineKind::kOrion) {
        RichProfileScan s_scan;
        s_scan.dir_name = spec.browser_id == "safari" ? "Safari" : "Default";
        s_scan.display_name = "Personal";
        s_scan.is_primary = true;
        base::FilePath dir = ResolveRichSpecBaseDir(home, app_sup, spec);
        ScanSafariLikeDir(
            dir,
            spec.explicit_app_path.empty()
                ? base::FilePath()
                : base::FilePath(spec.explicit_app_path),
            spec.browser_id == "safari", &installed, &tcc_blocked, &s_scan);
        if (!installed) {
          installed = app_installed;
        }
        if (spec.browser_id == "safari" && tcc_blocked) {
          safari_tcc_blocked = true;
        }
        if (installed && !tcc_blocked &&
            (s_scan.bookmarks_count > 0 || s_scan.history_count > 0)) {
          profiles.push_back(std::move(s_scan));
        }
      }
    } else {
      installed = app_installed;
    }

    if (!installed) {
      continue;
    }

    int total_bm = 0;
    int total_hist = 0;
    int total_ext = 0;
    int total_pw = 0;
    int total_spaces = 0;
    base::ListValue prof_arr;
    for (const auto &p : profiles) {
      total_bm += p.bookmarks_count;
      total_hist += p.history_count;
      total_ext += p.extensions_count;
      total_pw += p.passwords_count;
      total_spaces += p.spaces_count;
      prof_arr.Append(BuildRichProfileDict(p));
    }
    const bool has_data = total_bm > 0 || total_hist > 0 || total_spaces > 0 ||
                          total_ext > 0 || total_pw > 0 || tcc_blocked;

    base::DictValue entry;
    entry.Set("browserId", spec.browser_id);
    entry.Set("displayName", spec.display_name);
    entry.Set("installed", true);
    entry.Set("hasData", has_data);
    entry.Set("tccBlocked", tcc_blocked);
    entry.Set("bookmarksCount", total_bm);
    entry.Set("historyCount", total_hist);
    entry.Set("extensionsCount", total_ext);
    entry.Set("passwordsCount", total_pw);
    entry.Set("hasPasswords", total_pw > 0);
    entry.Set("spacesCount", total_spaces);
    entry.Set("profiles", std::move(prof_arr));
    std::string icon_url = ResolveIconForSpec(spec);
    if (!icon_url.empty()) {
      entry.Set("iconDataUrl", std::move(icon_url));
    }
    browsers_list.Append(std::move(entry));
  }

  base::DictValue out;
  out.Set("browsers", std::move(browsers_list));
  out.Set("safariTccBlocked", safari_tcc_blocked);
  return out;
}

std::pair<std::vector<RichProfileScan>, bool> ListRichProfilesOnWorker(
    const std::string &source) {
  const base::FilePath home = ResolveRichHomeDir();
  if (home.empty()) {
    return {{}, false};
  }
  const base::FilePath app_sup =
      home.AppendASCII("Library").AppendASCII("Application Support");
  std::optional<MacBrowserSpec> spec = FindMacBrowserSpec(source);
  if (!spec) {
    return {{}, false};
  }
  if (spec->engine == BrowserEngineKind::kChromium) {
    return {ScanChromiumProfiles(
                ResolveRichChromiumUserDataDir(home, app_sup, *spec),
                spec->browser_id, app_sup, spec->has_arc_sidebar),
            false};
  }
  if (spec->engine == BrowserEngineKind::kGecko) {
    std::vector<RichProfileScan> out;
    for (const auto &gp :
         EnumerateGeckoProfiles(ResolveRichSpecBaseDir(home, app_sup, *spec))) {
      RichProfileScan scan;
      scan.dir_name = gp.dir_name;
      scan.display_name = gp.display_name;
      scan.is_primary = gp.is_primary;
      ScanGeckoPlaces(gp.path, spec->browser_id, &scan);
      ReadGeckoExtensions(gp.path, &scan.extensions_count, nullptr);
      scan.passwords_count = CountGeckoPasswords(gp.path);
      out.push_back(std::move(scan));
    }
    return {std::move(out), false};
  }
  bool installed = false;
  bool tcc_blocked = false;
  RichProfileScan scan;
  scan.dir_name = spec->browser_id == "safari" ? "Safari" : "Default";
  scan.display_name = "Personal";
  scan.is_primary = true;
  ScanSafariLikeDir(ResolveRichSpecBaseDir(home, app_sup, *spec),
                    base::FilePath(), spec->browser_id == "safari", &installed,
                    &tcc_blocked, &scan);
  if (!installed || tcc_blocked) {
    return {{}, tcc_blocked};
  }
  return {{std::move(scan)}, false};
}

std::pair<BrowserImportData, base::DictValue> ReadRichBrowserImportOnWorker(
    const std::string &source,
    std::vector<std::string> selected_profiles,
    RichImportCategories cats) {
  base::DictValue extras;
  extras.Set("importBookmarks", cats.bookmarks);
  extras.Set("importHistory", cats.history);
  extras.Set("importSpaces", cats.spaces);
  extras.Set("importExtensions", cats.extensions);
  extras.Set("importPasswords", cats.passwords);

  if (source == "html" || source == "safari_html" || source == "ass_bundle") {
    BrowserImportData legacy =
        ReadExternalBrowserDataOnWorker(source, std::move(selected_profiles));
    return {std::move(legacy), std::move(extras)};
  }

  BrowserImportData out;
  out.source = source;
  std::optional<MacBrowserSpec> spec = FindMacBrowserSpec(source);
  if (!spec) {
    out.display_name = source;
    out.error = "Unsupported import source.";
    return {std::move(out), std::move(extras)};
  }
  out.display_name = spec->display_name;

  const base::FilePath home = ResolveRichHomeDir();
  if (home.empty()) {
    out.error = "Unable to resolve user home directory.";
    return {std::move(out), std::move(extras)};
  }
  const base::FilePath app_sup =
      home.AppendASCII("Library").AppendASCII("Application Support");

  base::ListValue detected_extensions;
  int extensions_count = 0;
  int passwords_count = 0;

  if (spec->engine == BrowserEngineKind::kChromium) {
    base::FilePath ud = ResolveRichChromiumUserDataDir(home, app_sup, *spec);
    base::FilePath raw_dir = ResolveRichSpecBaseDir(home, app_sup, *spec);
    base::FilePath sb_root =
        ud.BaseName().AsUTF8Unsafe() == "User Data" ? ud.DirName() : ud;
    base::FilePath sb = sb_root.AppendASCII("StorableSidebar.json");
    if (!IsRichRegularNonSymlink(sb) && spec->browser_id == "arc") {
      sb = app_sup.AppendASCII("Arc").AppendASCII("StorableSidebar.json");
    }
    const bool has_sidebar =
        spec->has_arc_sidebar && IsRichRegularNonSymlink(sb);
    const bool has_ud = !ud.empty() && IsRichDirNonSymlink(ud);
    const bool has_raw = !raw_dir.empty() && IsRichDirNonSymlink(raw_dir);
    if (!has_ud && !has_raw && !has_sidebar) {
      out.error = out.display_name + " data was not found on this Mac.";
      return {std::move(out), std::move(extras)};
    }
    std::vector<RichProfileScan> discovered =
        ScanChromiumProfiles(ud, spec->browser_id, app_sup, spec->has_arc_sidebar);
    std::set<std::string> filter(selected_profiles.begin(),
                                 selected_profiles.end());
    for (const RichProfileScan &ps : discovered) {
      if (!filter.empty() && !filter.contains(ps.dir_name)) {
        continue;
      }
      base::FilePath prof_dir = ud.AppendASCII(ps.dir_name);
      if (!IsRichDirNonSymlink(prof_dir)) {
        continue;
      }
      ImportedProfileBucket bucket;
      bucket.dir_name = ps.dir_name;
      bucket.display_name = ps.display_name;
      if (cats.bookmarks) {
        ReadOrCountChromiumBookmarks(prof_dir.AppendASCII("Bookmarks"),
                                     &bucket.bookmarks, nullptr);
      }
      if (cats.history) {
        ReadChromiumHistoryDb(prof_dir.AppendASCII("History"), &bucket.history);
      }
      if (cats.extensions) {
        ReadChromiumExtensions(prof_dir, &extensions_count,
                               &detected_extensions);
      }
      passwords_count += ps.passwords_count;
      out.profiles.push_back(std::move(bucket));
    }
    if (out.profiles.empty() && has_ud) {
      if (cats.bookmarks) {
        ReadOrCountChromiumBookmarks(ud.AppendASCII("Bookmarks"),
                                     &out.bookmarks, nullptr);
      }
      if (cats.history) {
        ReadChromiumHistoryDb(ud.AppendASCII("History"), &out.history);
      }
      if (cats.extensions) {
        ReadChromiumExtensions(ud, &extensions_count, &detected_extensions);
      }
    }
    if (has_sidebar && (cats.bookmarks || cats.spaces)) {
      std::string raw;
      if (base::ReadFileToStringWithMaxSize(sb, &raw, kRichMaxImportBytes)) {
        BrowserImportData arc_sb_data;
        std::set<std::string> seen;
        ParseRichJsonWithRust("arc_sidebar", raw, &arc_sb_data, &seen);
        if (cats.bookmarks) {
          for (auto &bm : arc_sb_data.bookmarks) {
            if (out.bookmarks.size() >= kRichMaxBookmarks) break;
            out.bookmarks.push_back(std::move(bm));
          }
        }
        if (cats.spaces) {
          out.spaces = std::move(arc_sb_data.spaces);
        }
      }
    }
    out.ok = true;
  } else if (spec->engine == BrowserEngineKind::kGecko) {
    base::FilePath root = ResolveRichSpecBaseDir(home, app_sup, *spec);
    if (root.empty() || !IsRichDirNonSymlink(root)) {
      out.error = out.display_name + " data was not found on this Mac.";
      return {std::move(out), std::move(extras)};
    }
    std::vector<GeckoProfileEntry> discovered = EnumerateGeckoProfiles(root);
    std::set<std::string> filter(selected_profiles.begin(),
                                 selected_profiles.end());
    for (const auto &gp : discovered) {
      if (!filter.empty() && !filter.contains(gp.dir_name) &&
          !filter.contains(gp.path.BaseName().AsUTF8Unsafe())) {
        continue;
      }
      ImportedProfileBucket bucket;
      bucket.dir_name = gp.dir_name;
      bucket.display_name = gp.display_name;
      ReadGeckoPlacesData(gp.path, spec->browser_id, cats.bookmarks,
                          cats.history, cats.spaces, &bucket.bookmarks,
                          &bucket.history, &out.spaces);
      if (cats.extensions) {
        ReadGeckoExtensions(gp.path, &extensions_count, &detected_extensions);
      }
      passwords_count += CountGeckoPasswords(gp.path);
      out.profiles.push_back(std::move(bucket));
    }
    out.ok = true;
  } else {
    bool tcc_blocked = false;
    RichProfileScan s_scan;
    bool installed = false;
    base::FilePath dir = ResolveRichSpecBaseDir(home, app_sup, *spec);
    ScanSafariLikeDir(dir, base::FilePath(), spec->browser_id == "safari",
                      &installed, &tcc_blocked, &s_scan);
    if (!tcc_blocked) {
      ReadSafariLikeData(dir, cats.bookmarks, cats.history, &out, &tcc_blocked);
    } else {
      out.error =
          "macOS Privacy protects Safari bookmarks and history. Grant Full "
          "Disk Access to Ass in System Settings, or import Safari Bookmarks "
          "HTML.";
    }
    extras.Set("tccBlocked", tcc_blocked);
  }

  extras.Set("extensionsCount", extensions_count);
  extras.Set("passwordsCount", passwords_count);
  extras.Set("extensionsDetected", std::move(detected_extensions));
  return {std::move(out), std::move(extras)};
}

BrowserImportData ParseHtmlFileOnWorker(const base::FilePath &html_path) {
  BrowserImportData out;
  out.source = "html";
  out.display_name = "HTML Bookmarks";
  std::string raw;
  if (!IsRichRegularNonSymlink(html_path) ||
      !base::ReadFileToStringWithMaxSize(html_path, &raw,
                                        kRichMaxImportBytes)) {
    out.error = "Could not read the selected HTML file.";
    return out;
  }
  std::set<std::string> seen;
  if (!ParseRichHtmlWithRust(raw, &out, &seen) || out.bookmarks.empty()) {
    out.error = "No importable bookmarks were found in that HTML file.";
    return out;
  }
  out.ok = true;
  return out;
}

std::vector<std::vector<std::string>> ParseRfc4180Csv(std::string_view input) {
  std::vector<std::vector<std::string>> rows;
  if (input.starts_with("\xEF\xBB\xBF")) {
    input.remove_prefix(3);
  }
  std::vector<std::string> row;
  std::string field;
  bool in_quotes = false;
  for (size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    if (in_quotes) {
      if (c == '"') {
        if (i + 1 < input.size() && input[i + 1] == '"') {
          field.push_back('"');
          ++i;
        } else {
          in_quotes = false;
        }
      } else {
        field.push_back(c);
      }
      continue;
    }
    if (c == '"' && field.empty()) {
      in_quotes = true;
    } else if (c == ',') {
      row.push_back(std::move(field));
      field.clear();
    } else if (c == '\r' || c == '\n') {
      if (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n') {
        ++i;
      }
      row.push_back(std::move(field));
      field.clear();
      if (!(row.size() == 1 && row[0].empty())) {
        rows.push_back(std::move(row));
      }
      row.clear();
    } else {
      field.push_back(c);
    }
  }
  if (!field.empty() || !row.empty()) {
    row.push_back(std::move(field));
    if (!(row.size() == 1 && row[0].empty())) {
      rows.push_back(std::move(row));
    }
  }
  return rows;
}

CsvPasswordImportBatch ParsePasswordsCsvOnWorker(const base::FilePath &csv_path) {
  CsvPasswordImportBatch out;
  std::string raw;
  constexpr size_t kMaxCsvBytes = 8 * 1024 * 1024;
  if (!IsRichRegularNonSymlink(csv_path) ||
      !base::ReadFileToStringWithMaxSize(csv_path, &raw, kMaxCsvBytes)) {
    out.error = "Could not read the selected passwords CSV file.";
    return out;
  }
  std::vector<std::vector<std::string>> rows = ParseRfc4180Csv(raw);
  if (rows.empty()) {
    out.error = "The selected CSV file is empty.";
    return out;
  }

  int url_col = -1;
  int user_col = -1;
  int pass_col = -1;
  size_t start_row = 0;

  const auto &hdr = rows[0];
  for (size_t c = 0; c < hdr.size(); ++c) {
    std::string k = base::ToLowerASCII(
        base::TrimWhitespaceASCII(hdr[c], base::TRIM_ALL));
    if (url_col < 0 && (k == "url" || k == "website" || k == "login_uri" ||
                        k == "origin" || k == "uri")) {
      url_col = static_cast<int>(c);
    } else if (user_col < 0 &&
               (k == "username" || k == "login_username" || k == "user" ||
                k == "email")) {
      user_col = static_cast<int>(c);
    } else if (pass_col < 0 &&
               (k == "password" || k == "login_password" || k == "pass")) {
      pass_col = static_cast<int>(c);
    }
  }

  if (url_col >= 0 && pass_col >= 0) {
    start_row = 1;
  } else if (hdr.size() >= 4 && hdr[1].contains('.')) {
    url_col = 1;
    user_col = 2;
    pass_col = 3;
  } else if (hdr.size() >= 3 && hdr[0].contains('.')) {
    url_col = 0;
    user_col = 1;
    pass_col = 2;
  } else {
    out.error =
        "Unrecognized CSV format. Expected Chrome/Safari/Arc columns "
        "(name,url,username,password).";
    return out;
  }

  for (size_t r = start_row; r < rows.size(); ++r) {
    if (out.entries.size() >= 5000) {
      break;
    }
    const auto &cols = rows[r];
    const size_t max_needed =
        static_cast<size_t>(std::max({url_col, user_col, pass_col}));
    if (cols.size() <= max_needed) {
      ++out.invalid_rows;
      continue;
    }
    std::string raw_url(
        base::TrimWhitespaceASCII(cols[url_col], base::TRIM_ALL));
    if (raw_url.empty()) {
      ++out.invalid_rows;
      continue;
    }
    if (!raw_url.contains("://") && !raw_url.contains(' ')) {
      raw_url = "https://" + raw_url;
    }
    GURL parsed(raw_url);
    if (!parsed.is_valid() ||
        (!parsed.SchemeIs("https") && !parsed.SchemeIs("http")) ||
        !parsed.has_host()) {
      ++out.invalid_rows;
      continue;
    }
    std::string pass = cols[pass_col];
    if (pass.empty() || pass.size() > 2048) {
      ++out.invalid_rows;
      continue;
    }
    std::string user =
        user_col >= 0 ? std::string(base::TrimWhitespaceASCII(
                            cols[user_col], base::TRIM_ALL))
                      : std::string();
    if (user.size() > 512) {
      user.resize(512);
    }
    out.entries.push_back(CsvPasswordEntry{
        parsed.DeprecatedGetOriginAsURL().spec(),
        std::move(user),
        std::move(pass),
    });
  }

  if (out.entries.empty()) {
    out.error = "No valid logins were found in that CSV file.";
    return out;
  }
  out.ok = true;
  return out;
}

class OneShotBookmarkImportObserver
    : public bookmarks::BaseBookmarkModelObserver {
 public:
  OneShotBookmarkImportObserver(bookmarks::BookmarkModel *bm,
                                base::OnceClosure on_loaded)
      : on_loaded_(std::move(on_loaded)) {
    observation_.Observe(bm);
  }
  ~OneShotBookmarkImportObserver() override = default;

  void BookmarkModelChanged() override {}

  void BookmarkModelLoaded(bool /*ids_reassigned*/) override {
    observation_.Reset();
    if (on_loaded_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, std::move(on_loaded_));
    }
    delete this;
  }

  void BookmarkModelBeingDeleted() override {
    observation_.Reset();
    delete this;
  }

 private:
  base::OnceClosure on_loaded_;
  base::ScopedObservation<bookmarks::BookmarkModel,
                          bookmarks::BookmarkModelObserver>
      observation_{this};
};

bool IsUntouchedDefaultProfilesList(const PrefService *prefs) {
  if (!prefs) {
    return true;
  }
  const std::string raw = prefs->GetString(kPrefProfilesJson);
  if (raw.empty()) {
    return true;
  }
  auto parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_list() || parsed->GetList().empty()) {
    return true;
  }
  const base::ListValue &list = parsed->GetList();
  return list.size() == 1 && list[0].is_string() &&
         base::EqualsCaseInsensitiveASCII(list[0].GetString(), "Personal");
}

bool IsUntouchedSingleDefaultSpace(Profile *profile,
                                   PrefService *prefs,
                                   bookmarks::BookmarkModel *bm,
                                   const base::ListValue &spaces) {
  if (!profile || !prefs || profile->IsOffTheRecord() || spaces.size() != 1) {
    return false;
  }
  const base::DictValue *sp = spaces[0].GetIfDict();
  if (!sp) {
    return false;
  }
  const std::string *sid = sp->FindString("id");
  const std::string *sname = sp->FindString("name");
  if (!sid || *sid != "personal" || !sname || *sname != "Personal") {
    return false;
  }
  if (!LoadPinnedItems(prefs).empty() || !LoadPinnedTree(prefs).empty()) {
    return false;
  }
  const std::string pw_raw = prefs->GetString(kPrefProfilePasswordsJson);
  if (pw_raw.size() > 2) {
    if (auto parsed = base::JSONReader::Read(pw_raw, base::JSON_PARSE_RFC);
        parsed && parsed->is_dict() && !parsed->GetDict().empty()) {
      return false;
    }
  }
  if (bm && bm->loaded()) {
    if (!bm->bookmark_bar_node()->children().empty() ||
        !bm->other_node()->children().empty() ||
        !bm->mobile_node()->children().empty()) {
      return false;
    }
  }
  bool has_user_tab = false;
  if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
    collection->ForEach([&](BrowserWindowInterface *b) {
      if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
          !b->GetTabStripModel()) {
        return true;
      }
      TabStripModel *model = b->GetTabStripModel();
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents *wc = model->GetWebContentsAt(i);
        if (!wc) continue;
        const GURL &url = wc->GetVisibleURL();
        if (url.is_valid() && !url.is_empty() &&
            !url.SchemeIs(content::kChromeUIScheme) &&
            !url.SchemeIs(kAssScheme) && url != GURL("about:blank") &&
            !IsAssBlankStartUrl(url)) {
          has_user_tab = true;
          return false;
        }
      }
      return true;
    });
  }
  return !has_user_tab;
}

void MigratePersonalTabsToSpace(Profile *profile,
                                const std::string &target_space_id) {
  if (!profile || profile->IsOffTheRecord() || target_space_id.empty() ||
      target_space_id == "personal") {
    return;
  }
  auto *collection = ProfileBrowserCollection::GetForProfile(profile);
  if (!collection) {
    return;
  }
  collection->ForEach([&](BrowserWindowInterface *b) {
    if (!b || !b->GetTabStripModel()) {
      return true;
    }
    TabStripModel *model = b->GetTabStripModel();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (wc && GetOrAssignTabSpace(wc, "personal") == "personal") {
        SetTabSpace(wc, target_space_id);
      }
    }
    return true;
  });
}

}  // namespace

CsvPasswordImportBatch::CsvPasswordImportBatch() = default;
CsvPasswordImportBatch::CsvPasswordImportBatch(CsvPasswordImportBatch &&) =
    default;
CsvPasswordImportBatch &CsvPasswordImportBatch::operator=(
    CsvPasswordImportBatch &&) = default;
CsvPasswordImportBatch::~CsvPasswordImportBatch() = default;

AssWebUIMessageHandler::PendingCsvPasswordImport::PendingCsvPasswordImport() =
    default;
AssWebUIMessageHandler::PendingCsvPasswordImport::PendingCsvPasswordImport(
    PendingCsvPasswordImport &&) = default;
AssWebUIMessageHandler::PendingCsvPasswordImport &
AssWebUIMessageHandler::PendingCsvPasswordImport::operator=(
    PendingCsvPasswordImport &&) = default;
AssWebUIMessageHandler::PendingCsvPasswordImport::
    ~PendingCsvPasswordImport() = default;

void AssWebUIMessageHandler::HandleImportScan(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ScanInstalledBrowsersOnWorker),
      base::BindOnce(&AssWebUIMessageHandler::OnImportScanReady,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnImportScanReady(std::string callback_id,
                                               base::DictValue result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(result)));
}

void AssWebUIMessageHandler::HandleImportOpenSafariPrivacy(
    const base::ListValue &args) {
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    if (!args.empty() && args[0].is_string()) {
      RejectJavascriptCallback(args[0],
                               base::Value("welcome already completed"));
    }
    return;
  }
#if BUILDFLAG(IS_MAC)
  base::CommandLine open_cl(base::FilePath("/usr/bin/open"));
  open_cl.AppendArg(
      "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles");
  base::LaunchProcess(open_cl, base::LaunchOptions());
#endif
  if (!args.empty() && args[0].is_string()) {
    base::DictValue res;
    res.Set("opened", true);
    ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
  }
}

void AssWebUIMessageHandler::HandleImportPickHtml(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  if (select_file_dialog_) {
    select_file_dialog_->ListenerDestroyed();
    select_file_dialog_.reset();
  }
  select_file_kind_ = SelectFileKind::kImportHtml;
  pending_import_html_callback_ = args[0].GetString();
  select_file_dialog_ = ui::SelectFileDialog::Create(this, nullptr);
  const base::FilePath home = ResolveRichHomeDir();
  base::FilePath default_path =
      home.empty() ? base::FilePath() : home.AppendASCII("Downloads");
  gfx::NativeWindow owning_window =
      web_ui()->GetWebContents()
          ? web_ui()->GetWebContents()->GetTopLevelNativeWindow()
          : gfx::NativeWindow();
  select_file_dialog_->SelectFile(
      ui::SelectFileDialog::SELECT_OPEN_FILE, std::u16string(), default_path,
      nullptr, 0, base::FilePath::StringType(), owning_window);
}

void AssWebUIMessageHandler::HandleImportPickPasswordsCsv(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }
  if (!profile) {
    RejectJavascriptCallback(args[0], base::Value("profile unavailable"));
    return;
  }
  if (pending_csv_password_import_.has_value()) {
    RejectJavascriptCallback(args[0],
                             base::Value("password import already in progress"));
    return;
  }
  if (select_file_dialog_) {
    select_file_dialog_->ListenerDestroyed();
    select_file_dialog_.reset();
  }
  select_file_kind_ = SelectFileKind::kImportPasswordsCsv;
  pending_import_csv_callback_ = args[0].GetString();
  select_file_dialog_ = ui::SelectFileDialog::Create(this, nullptr);
  const base::FilePath home = ResolveRichHomeDir();
  base::FilePath default_path =
      home.empty() ? base::FilePath() : home.AppendASCII("Downloads");
  gfx::NativeWindow owning_window =
      web_ui()->GetWebContents()
          ? web_ui()->GetWebContents()->GetTopLevelNativeWindow()
          : gfx::NativeWindow();
  select_file_dialog_->SelectFile(
      ui::SelectFileDialog::SELECT_OPEN_FILE, std::u16string(), default_path,
      nullptr, 0, base::FilePath::StringType(), owning_window);
}

void AssWebUIMessageHandler::OnPasswordsCsvParsed(
    std::string callback_id, CsvPasswordImportBatch batch) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (!batch.ok) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value(batch.error));
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("welcome already completed"));
    return;
  }
  scoped_refptr<password_manager::PasswordStoreInterface> store =
      profile ? ProfilePasswordStoreFactory::GetForProfile(
                    profile, ServiceAccessType::EXPLICIT_ACCESS)
              : nullptr;
  if (!store) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("password store unavailable"));
    return;
  }
  if (pending_csv_password_import_.has_value()) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("password import already in progress"));
    return;
  }
  PendingCsvPasswordImport pending;
  pending.callback_id = std::move(callback_id);
  pending.entries = std::move(batch.entries);
  pending.invalid_rows = batch.invalid_rows;
  pending_csv_password_import_ = std::move(pending);
  store->GetAllLogins(weak_factory_.GetWeakPtr());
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
  if (!source || !IsRichSupportedImportSource(*source)) {
    RejectJavascriptCallback(args[0], base::Value("unsupported source"));
    return;
  }
  const std::string src = *source;
  const std::string cb_id = args[0].GetString();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ListRichProfilesOnWorker, src),
      base::BindOnce(
          [](base::WeakPtr<AssWebUIMessageHandler> self, std::string cb,
             std::string source_id,
             std::pair<std::vector<RichProfileScan>, bool> result) {
            if (!self || !self->IsJavascriptAllowed()) {
              return;
            }
            base::ListValue list;
            for (const RichProfileScan &p : result.first) {
              list.Append(BuildRichProfileDict(p));
            }
            base::DictValue res;
            res.Set("source", std::move(source_id));
            res.Set("tccBlocked", result.second);
            res.Set("profiles", std::move(list));
            self->ResolveJavascriptCallback(base::Value(cb),
                                            base::Value(std::move(res)));
          },
          weak_factory_.GetWeakPtr(), cb_id, src));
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
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  if ((!allow_settings_writes_ && !welcome_gated_) ||
      IsWelcomeLocked(profile)) {
    RejectJavascriptCallback(args[0], base::Value("welcome already completed"));
    return;
  }

  std::string source;
  std::vector<std::string> selected_profiles;
  RichImportCategories cats;

  if (args[1].is_string()) {
    source = args[1].GetString();
  } else if (args[1].is_dict()) {
    const base::DictValue &dict = args[1].GetDict();
    if (const std::string *s = dict.FindString("source")) {
      source = *s;
    }
    if (const base::ListValue *prof_list = dict.FindList("profiles")) {
      for (const base::Value &v : *prof_list) {
        if (v.is_string() && (IsSafeChromiumProfileDirName(v.GetString()) ||
                              IsSafeGeckoRelPath(v.GetString()))) {
          selected_profiles.push_back(v.GetString());
        }
      }
    }
    if (const base::DictValue *c = dict.FindDict("categories")) {
      cats.bookmarks = c->FindBool("bookmarks").value_or(true);
      cats.history = c->FindBool("history").value_or(true);
      cats.spaces = c->FindBool("spaces").value_or(true);
      cats.extensions = c->FindBool("extensions").value_or(true);
      cats.passwords = c->FindBool("passwords").value_or(false);
    }
  }

  if (source.empty() || !IsRichSupportedImportSource(source)) {
    RejectJavascriptCallback(args[0], base::Value("unsupported source"));
    return;
  }

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ReadRichBrowserImportOnWorker, source,
                     std::move(selected_profiles), cats),
      base::BindOnce(&AssWebUIMessageHandler::OnRichImportDataReady,
                     weak_factory_.GetWeakPtr(), args[0].GetString()));
}

void AssWebUIMessageHandler::OnImportBrowserDataReady(std::string callback_id,
                                                      BrowserImportData data) {
  base::DictValue extras;
  extras.Set("importBookmarks", true);
  extras.Set("importHistory", true);
  extras.Set("importSpaces", true);
  OnRichImportDataReady(std::move(callback_id),
                        {std::move(data), std::move(extras)});
}

void AssWebUIMessageHandler::OnRichImportDataReady(
    std::string callback_id,
    std::pair<BrowserImportData, base::DictValue> result) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  BrowserImportData data = std::move(result.first);
  base::DictValue extras = std::move(result.second);
  const bool import_bookmarks = extras.FindBool("importBookmarks").value_or(true);
  const bool import_history = extras.FindBool("importHistory").value_or(true);
  const bool import_spaces = extras.FindBool("importSpaces").value_or(true);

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
  if (import_bookmarks && bm && !bm->loaded()) {
    new OneShotBookmarkImportObserver(
        bm,
        base::BindOnce(&AssWebUIMessageHandler::OnRichImportDataReady,
                       weak_factory_.GetWeakPtr(), std::move(callback_id),
                       std::make_pair(std::move(data), std::move(extras))));
    return;
  }
  history::HistoryService *hs =
      !profile->IsOffTheRecord()
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;

  history::VisitSource vs = history::SOURCE_SYNCED;
  if (data.source == "zen" || data.source == "firefox" ||
      data.source == "zen_twilight" || data.source == "zen_nightly" ||
      data.source == "floorp" || data.source == "librewolf" ||
      data.source == "waterfox") {
    vs = history::SOURCE_FIREFOX_IMPORTED;
  } else if (data.source == "safari" || data.source == "safari_tp") {
    vs = history::SOURCE_SAFARI_IMPORTED;
  }

  auto import_bookmarks_for_profile =
      [&](const std::vector<ImportedBookmarkItem> &items,
          const std::string &root_folder_title,
          const std::string &target_profile_id) -> int {
    int imported = 0;
    if (!import_bookmarks || items.empty() || !bm || !bm->loaded()) {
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

    std::vector<ImportedBookmarkItem> pending;
    pending.reserve(items.size());
    for (const auto &item : items) {
      GURL gurl(item.url);
      if (!gurl.is_valid() || !existing_urls.insert(gurl.spec()).second) {
        continue;
      }
      pending.push_back(item);
    }
    if (pending.empty()) {
      return 0;
    }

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
    for (const auto &item : pending) {
      GURL gurl(item.url);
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
    if (!import_history || items.empty() || !hs) {
      return 0;
    }
    std::vector<GURL> urls_newest_first;
    urls_newest_first.reserve(items.size());
    for (const auto &h : items) {
      GURL gurl(h.url);
      if (!gurl.is_valid() || !gurl.SchemeIsHTTPOrHTTPS()) {
        continue;
      }
      hs->AddPage(gurl, h.visit_time, vs);
      if (!h.title.empty()) {
        hs->SetPageTitle(gurl, base::UTF8ToUTF16(h.title));
      }
      urls_newest_first.push_back(std::move(gurl));
      ++imported;
    }
    if (prefs && !urls_newest_first.empty()) {
      std::reverse(urls_newest_first.begin(), urls_newest_first.end());
      RecordProfileHistoryVisitsBatch(prefs, target_profile_id,
                                      urls_newest_first);
    }
    return imported;
  };

  auto has_space_with_name_ci = [&](const base::ListValue &spaces_list,
                                    std::string_view name) {
    for (const base::Value &entry : spaces_list) {
      if (const base::DictValue *sp = entry.GetIfDict()) {
        if (const std::string *sn = sp->FindString("name");
            sn && base::EqualsCaseInsensitiveASCII(*sn, name)) {
          return true;
        }
      }
    }
    return false;
  };

  auto resolve_bucket_label = [](const ImportedProfileBucket &bucket) {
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
    return label.empty() ? std::string("Personal") : label;
  };

  bool has_explicit_spaces = false;
  for (const base::Value &entry : data.spaces) {
    if (const base::DictValue *sp = entry.GetIfDict()) {
      if (const std::string *raw_name = sp->FindString("name");
          raw_name && !SanitizeSpaceLabel(*raw_name, 24).empty()) {
        has_explicit_spaces = true;
        break;
      }
    }
  }

  std::vector<std::string> resolved_bucket_labels;
  resolved_bucket_labels.reserve(data.profiles.size());
  bool has_named_profile_spaces = data.profiles.size() > 1;
  for (const ImportedProfileBucket &bucket : data.profiles) {
    std::string label = resolve_bucket_label(bucket);
    if (!base::EqualsCaseInsensitiveASCII(label, "Personal")) {
      has_named_profile_spaces = true;
    }
    resolved_bucket_labels.push_back(std::move(label));
  }

  base::ListValue working_spaces =
      prefs ? LoadSpacesList(prefs) : DefaultSpacesList();
  const bool untouched_default =
      import_spaces && prefs && !profile->IsOffTheRecord() &&
      IsUntouchedSingleDefaultSpace(profile, prefs, bm, working_spaces);
  const bool replace_default_on_import =
      untouched_default && (has_explicit_spaces || has_named_profile_spaces);
  const bool replace_default_profiles =
      replace_default_on_import && IsUntouchedDefaultProfilesList(prefs);

  if (replace_default_on_import) {
    working_spaces.clear();
  }

  bool spaces_dirty = false;
  bool spaces_updated = false;
  std::string first_imported_space_id;
  std::vector<std::string> replaced_profiles_list;
  auto push_unique_profile_label = [&](std::string_view raw) {
    std::string clean = SanitizeSpaceLabel(raw, 24);
    if (clean.empty()) {
      return;
    }
    for (const std::string &existing : replaced_profiles_list) {
      if (base::EqualsCaseInsensitiveASCII(existing, clean)) {
        return;
      }
    }
    if (replaced_profiles_list.size() < 12) {
      replaced_profiles_list.push_back(std::move(clean));
    }
  };

  int bookmarks_imported = 0;
  int history_imported = 0;
  int spaces_imported = 0;
  int profiles_imported = 0;
  base::ListValue imported_profiles_summary;

  if (!data.profiles.empty()) {
    auto has_space_for_profile_id = [&](std::string_view pid) {
      for (const base::Value &entry : working_spaces) {
        if (const base::DictValue *sp = entry.GetIfDict()) {
          if (const std::string *pl = sp->FindString("profileLabel");
              pl && NormalizeProfileId(*pl) == pid) {
            return true;
          }
        }
      }
      return false;
    };

    const bool defer_generic_profile_space =
        replace_default_on_import && has_explicit_spaces &&
        !has_named_profile_spaces;

    for (size_t i = 0; i < data.profiles.size(); ++i) {
      const ImportedProfileBucket &bucket = data.profiles[i];
      std::string label = resolved_bucket_labels[i];
      if (import_spaces && prefs && !defer_generic_profile_space) {
        if (replace_default_profiles) {
          push_unique_profile_label(label);
        } else {
          std::string canonical = AddProfileLabel(prefs, label);
          if (!canonical.empty()) {
            label = std::move(canonical);
          }
        }
      }
      const std::string target_profile_id =
          import_spaces ? NormalizeProfileId(label)
                        : ResolveActiveSpaceProfileId(prefs);

      if (import_spaces && prefs && !defer_generic_profile_space &&
          !has_space_for_profile_id(target_profile_id) &&
          !has_space_with_name_ci(working_spaces, label) &&
          working_spaces.size() < 12) {
        std::string base_id = NormalizeSpaceId(label);
        if (base_id == kDraftSpaceId) {
          base_id = "profile";
        }
        std::string norm_id = base_id;
        int suffix = 2;
        while ((HasSpaceId(working_spaces, norm_id) ||
                norm_id == kDraftSpaceId) &&
               suffix < 100) {
          norm_id =
              base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
        }
        if (!HasSpaceId(working_spaces, norm_id) && norm_id != kDraftSpaceId) {
          base::DictValue sp;
          sp.Set("id", norm_id);
          sp.Set("name", label);
          sp.Set("icon", target_profile_id == "work" ? "briefcase" : "layers");
          sp.Set("profileLabel", label);
          sp.Set("themeId", "inherit");
          sp.Set("allowAgents", false);
          working_spaces.Append(std::move(sp));
          if (first_imported_space_id.empty()) {
            first_imported_space_id = norm_id;
          }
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
  }

  if (import_spaces && has_explicit_spaces && prefs &&
      !profile->IsOffTheRecord()) {
    auto apply_imported_space_theme = [&](base::DictValue &target,
                                          const base::DictValue &src) {
      std::string next_tid = "inherit";
      if (const std::string *raw_tid = src.FindString("themeId")) {
        std::string clean_tid =
            base::ToLowerASCII(SanitizeChromeText(*raw_tid, 20));
        if (!clean_tid.empty()) {
          next_tid = std::move(clean_tid);
        }
      } else if (src.FindString("customInk") ||
                 src.FindString("customGround")) {
        next_tid = "custom";
      }
      target.Set("themeId", next_tid);
      if (next_tid == "custom") {
        for (const char *color_key :
             {"customInk", "customGround", "customArtInk", "customButton"}) {
          if (const std::string *hex = src.FindString(color_key);
              hex && AssWebUIController::ParseHexColor(*hex)) {
            target.Set(color_key, base::ToLowerASCII(*hex));
          } else {
            target.Remove(color_key);
          }
        }
      } else {
        for (const char *color_key :
             {"customInk", "customGround", "customArtInk", "customButton"}) {
          target.Remove(color_key);
        }
      }
    };

    for (const base::Value &entry : data.spaces) {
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

      if (data.source == "ass_bundle") {
        const std::string *raw_id = sp->FindString("id");
        std::string src_id =
            raw_id ? NormalizeSpaceId(*raw_id) : std::string();
        base::DictValue *existing_match = nullptr;
        for (base::Value &cur_entry : working_spaces) {
          base::DictValue *cur = cur_entry.GetIfDict();
          if (!cur) continue;
          const std::string *cur_id = cur->FindString("id");
          const std::string *cur_name = cur->FindString("name");
          if ((!src_id.empty() && cur_id && *cur_id == src_id) ||
              (cur_name &&
               base::EqualsCaseInsensitiveASCII(*cur_name, clean_name))) {
            existing_match = cur;
            break;
          }
        }
        if (existing_match) {
          apply_imported_space_theme(*existing_match, *sp);
          spaces_updated = true;
          continue;
        }
      }

      if (working_spaces.size() >= 12) {
        break;
      }
      std::string norm_id = base_id;
      int suffix = 2;
      while ((HasSpaceId(working_spaces, norm_id) || norm_id == kDraftSpaceId) &&
             suffix < 100) {
        norm_id = base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
      }
      if (HasSpaceId(working_spaces, norm_id) ||
          has_space_with_name_ci(working_spaces, clean_name) ||
          norm_id == kDraftSpaceId) {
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
      if (replace_default_profiles) {
        push_unique_profile_label(prof_label);
      } else {
        AddProfileLabel(prefs, prof_label);
      }
      apply_imported_space_theme(added, *sp);
      // Security boundary (ass_agent): imported external bundles must never
      // auto-enable AI agent access (`allowAgents` stays opt-in false).
      added.Set("allowAgents", false);
      working_spaces.Append(std::move(added));
      if (first_imported_space_id.empty()) {
        first_imported_space_id = norm_id;
      }
      spaces_dirty = true;
      ++spaces_imported;
    }
  }

  if (prefs && replace_default_on_import && working_spaces.empty()) {
    // Edge case guard: if imported spaces failed validation, restore default.
    working_spaces = DefaultSpacesList();
  }

  if (prefs && (spaces_dirty || spaces_updated)) {
    if (replace_default_profiles && !replaced_profiles_list.empty()) {
      base::ListValue clean_profs;
      for (const std::string &lbl : replaced_profiles_list) {
        clean_profs.Append(lbl);
      }
      SaveProfilesList(prefs, clean_profs);
    }
    SaveSpacesList(prefs, working_spaces);
    if (replace_default_on_import && !first_imported_space_id.empty()) {
      prefs->SetString(kPrefActiveSpace, first_imported_space_id);
      MigratePersonalTabsToSpace(profile, first_imported_space_id);
    }
    PushSpacesChanged();
    NotifySpacesChanged(profile);
    NotifyMacSpacesMenuChanged();
    if (spaces_updated || replace_default_on_import) {
      AssWebUIController::SyncThemeService(
          profile, AssThemeConfig::FromProfile(profile));
      PushThemeUpdate();
    }
  }

  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  bookmarks_imported += import_bookmarks_for_profile(
      data.bookmarks, "Imported from " + data.display_name, active_profile_id);
  history_imported +=
      import_history_for_profile(data.history, active_profile_id);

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

  const int extensions_count = extras.FindInt("extensionsCount").value_or(0);
  const int passwords_count = extras.FindInt("passwordsCount").value_or(0);

  std::string message;
  if (bookmarks_imported == 0 && history_imported == 0 &&
      spaces_imported == 0) {
    message = extensions_count > 0
                  ? base::StringPrintf(
                        "Found %d extensions from %s (bookmarks and history "
                        "already up to date).",
                        extensions_count, data.display_name.c_str())
                  : "Checked " + data.display_name +
                        ": all items already exist or none were found.";
  } else {
    std::vector<std::string> parts;
    if (bookmarks_imported > 0) {
      parts.push_back(base::StringPrintf("%d bookmarks", bookmarks_imported));
    }
    if (history_imported > 0) {
      parts.push_back(base::StringPrintf("%d history items", history_imported));
    }
    if (spaces_imported > 0) {
      parts.push_back(base::StringPrintf("%d Spaces", spaces_imported));
    }
    std::string summary = base::JoinString(parts, ", ");
    message = "Imported " + summary + " from " + data.display_name + ".";
  }

  base::DictValue res;
  res.Set("ok", true);
  res.Set("source", data.source);
  res.Set("displayName", data.display_name);
  res.Set("bookmarksImported", bookmarks_imported);
  res.Set("historyImported", history_imported);
  res.Set("spacesImported", spaces_imported);
  res.Set("profilesImported", profiles_imported);
  res.Set("importedProfiles", std::move(imported_profiles_summary));
  res.Set("extensionsCount", extensions_count);
  res.Set("passwordsCount", passwords_count);
  if (const base::ListValue *ext_list = extras.FindList("extensionsDetected")) {
    res.Set("extensionsDetected", ext_list->Clone());
    res.Set("extensionsNeedingStore", ext_list->Clone());
  }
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
  base::DictValue res = DetectInstalledBrowsers();
  const base::FilePath home = ResolveRichHomeDir();
  if (!home.empty()) {
    const base::FilePath app_sup =
        home.AppendASCII("Library").AppendASCII("Application Support");
    for (const MacBrowserSpec &spec : GetMacBrowserRegistry()) {
      base::FilePath dir = ResolveRichSpecBaseDir(home, app_sup, spec);
      if (!dir.empty() && IsRichDirNonSymlink(dir)) {
        res.Set(spec.browser_id, true);
      }
    }
    base::FilePath safari_dir = home.AppendASCII("Library").AppendASCII("Safari");
    const bool tcc =
        ProbeTccBlockedPath(safari_dir.AppendASCII("Bookmarks.plist")) ||
        ProbeTccBlockedPath(safari_dir.AppendASCII("History.db"));
    res.Set("safariTccBlocked", tcc);
  }
  ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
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
  select_file_kind_ = SelectFileKind::kDownloadDir;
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
  const SelectFileKind kind = select_file_kind_;
  select_file_kind_ = SelectFileKind::kNone;

  if (kind == SelectFileKind::kImportHtml) {
    std::string cb_id = std::move(pending_import_html_callback_);
    pending_import_html_callback_.clear();
    if (cb_id.empty()) {
      return;
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&ParseHtmlFileOnWorker, file.path()),
        base::BindOnce(&AssWebUIMessageHandler::OnImportBrowserDataReady,
                       weak_factory_.GetWeakPtr(), std::move(cb_id)));
    return;
  }

  if (kind == SelectFileKind::kImportPasswordsCsv) {
    std::string cb_id = std::move(pending_import_csv_callback_);
    pending_import_csv_callback_.clear();
    if (cb_id.empty()) {
      return;
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&ParsePasswordsCsvOnWorker, file.path()),
        base::BindOnce(&AssWebUIMessageHandler::OnPasswordsCsvParsed,
                       weak_factory_.GetWeakPtr(), std::move(cb_id)));
    return;
  }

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
  const SelectFileKind kind = select_file_kind_;
  select_file_kind_ = SelectFileKind::kNone;
  std::string cb_id;
  if (kind == SelectFileKind::kImportHtml) {
    cb_id = std::move(pending_import_html_callback_);
  } else if (kind == SelectFileKind::kImportPasswordsCsv) {
    cb_id = std::move(pending_import_csv_callback_);
  } else {
    cb_id = std::move(pending_download_dir_callback_);
  }
  pending_import_html_callback_.clear();
  pending_import_csv_callback_.clear();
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
    pending_csv_password_import_.reset();
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  const std::string active_profile_label =
      ResolveActiveSpaceProfileLabel(prefs);

  if (pending_csv_password_import_.has_value()) {
    PendingCsvPasswordImport imp = std::move(*pending_csv_password_import_);
    pending_csv_password_import_.reset();
    std::set<std::pair<std::string, std::string>> existing;
    if (results_or_error.has_value()) {
      for (const auto &cred : *results_or_error) {
        const std::string user_utf8 = base::UTF16ToUTF8(cred.username_value);
        if (GetPasswordProfileId(prefs, cred.signon_realm, user_utf8) ==
            active_profile_id) {
          existing.emplace(cred.signon_realm, user_utf8);
        }
      }
    }
    int skipped = 0;
    std::vector<password_manager::StoredCredential> to_add;
    std::vector<std::pair<std::string, std::string>> profile_map_keys;
    const base::Time now = base::Time::Now();
    for (const CsvPasswordEntry &entry : imp.entries) {
      if (!existing.emplace(entry.origin, entry.username).second) {
        ++skipped;
        continue;
      }
      password_manager::StoredCredential cred;
      cred.scheme = password_manager::PasswordForm::Scheme::kHtml;
      cred.url = GURL(entry.origin);
      cred.signon_realm = entry.origin;
      cred.username_value = base::UTF8ToUTF16(entry.username);
      cred.password_value =
          password_manager::PasswordString(base::UTF8ToUTF16(entry.password));
      cred.date_created = now;
      cred.date_password_modified = now;
      cred.in_store = password_manager::PasswordForm::Store::kProfileStore;
      cred.blocked_by_user = false;
      profile_map_keys.emplace_back(cred.signon_realm, entry.username);
      to_add.push_back(std::move(cred));
    }

    if (to_add.empty() || !store) {
      base::DictValue res;
      res.Set("ok", to_add.empty() && skipped > 0);
      res.Set("imported", 0);
      res.Set("skipped", skipped);
      res.Set("errors", imp.invalid_rows);
      res.Set("message",
              skipped > 0
                  ? base::StringPrintf(
                        "All %d logins in that CSV already exist.", skipped)
                  : "No new logins were imported from that CSV.");
      ResolveJavascriptCallback(base::Value(imp.callback_id),
                                base::Value(std::move(res)));
    } else {
      if (prefs) {
        for (const auto &[realm, user] : profile_map_keys) {
          SetPasswordProfileId(prefs, realm, user, active_profile_id);
        }
      }
      const int added_count = static_cast<int>(to_add.size());
      base::RepeatingClosure barrier = base::BarrierClosure(
          added_count,
          base::BindOnce(
              [](base::WeakPtr<AssWebUIMessageHandler> self, std::string cb_id,
                 int imported, int dup_skipped, int invalid_rows) {
                if (!self || !self->IsJavascriptAllowed()) {
                  return;
                }
                base::DictValue res;
                res.Set("ok", true);
                res.Set("imported", imported);
                res.Set("skipped", dup_skipped);
                res.Set("errors", invalid_rows);
                std::string msg =
                    dup_skipped > 0
                        ? base::StringPrintf(
                              "Imported %d passwords (%d duplicates skipped).",
                              imported, dup_skipped)
                        : base::StringPrintf(
                              "Imported %d passwords into Ass.", imported);
                res.Set("message", msg);
                self->ResolveJavascriptCallback(base::Value(cb_id),
                                                base::Value(std::move(res)));
              },
              weak_factory_.GetWeakPtr(), imp.callback_id, added_count, skipped,
              imp.invalid_rows));
      for (auto &cred : to_add) {
        store->AddLogin(std::move(cred), barrier);
      }
    }
    if (pending_password_reveals_.empty() &&
        !pending_password_removal_.has_value() &&
        pending_password_callbacks_.empty()) {
      return;
    }
  }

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
        !pending_csv_password_import_.has_value() &&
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
  base::DictValue dict = BuildThemeSnapshotWithExtras(
      profile, AssThemeConfig::FromProfile(profile).ToDict());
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
  if (allow_settings_writes_ || allow_library_writes_) {
    web_ui()->RegisterMessageCallback(
        "ass.routing.suggest",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSuggest,
                            base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "ass.routing.save",
        base::BindRepeating(&AssWebUIMessageHandler::HandleRoutingSave,
                            base::Unretained(this)));
  }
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
                    base::Value(BuildSettingsSnapshotWithSpaceGlass(profile)));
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
      const GURL &tab_url = item->GetTabUrl();
      const GURL &ref_url = item->GetReferrerUrl();
      std::string source_url;
      if (tab_url.is_valid() && tab_url.SchemeIsHTTPOrHTTPS() &&
          tab_url.spec().size() <= 512) {
        source_url = SanitizeChromeText(tab_url.spec(), 512);
      } else if (ref_url.is_valid() && ref_url.SchemeIsHTTPOrHTTPS() &&
                 ref_url.spec().size() <= 512) {
        source_url = SanitizeChromeText(ref_url.spec(), 512);
      } else if (show_url && u.SchemeIsHTTPOrHTTPS()) {
        source_url = SanitizeChromeText(u.spec(), 512);
      }
      d.Set("sourceUrl", source_url);
      std::string ext = fn.Extension();
      if (!ext.empty() && ext[0] == '.') {
        ext.erase(0, 1);
      }
      d.Set("ext", base::ToLowerASCII(SanitizeChromeText(ext, 16)));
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
  MarkDownloadDismissed(profile ? profile->GetPrefs() : nullptr, item);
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
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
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
      MarkDownloadDismissed(prefs, item);
      item->Remove();
    }
  }
  ResolveJavascriptCallback(args[0],
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsDeleteFile(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  Profile *profile = Profile::FromWebUI(web_ui());
  download::DownloadItem *item = FindDownloadFromArgs(profile, args);
  if (!item) {
    RejectJavascriptCallback(base::Value(callback_id),
                             base::Value("download not found"));
    return;
  }
  MarkDownloadDismissed(profile ? profile->GetPrefs() : nullptr, item);
  const uint32_t dl_id = item->GetId();
  if (item->GetState() == download::DownloadItem::COMPLETE &&
      !item->GetFileExternallyRemoved()) {
    item->DeleteFile(base::BindOnce(
        [](base::WeakPtr<AssWebUIMessageHandler> self,
           base::WeakPtr<Profile> prof_weak, uint32_t target_id,
           std::string cb_id, bool) {
          if (prof_weak) {
            if (content::DownloadManager *mgr =
                    prof_weak->GetDownloadManager()) {
              if (download::DownloadItem *dl = mgr->GetDownload(target_id)) {
                dl->Remove();
              }
            }
          }
          if (self && self->IsJavascriptAllowed()) {
            self->ResolveJavascriptCallback(
                base::Value(cb_id),
                base::Value(self->BuildDownloadsSnapshot(prof_weak.get())));
          }
        },
        weak_factory_.GetWeakPtr(), profile->GetWeakPtr(), dl_id, callback_id));
    return;
  }
  if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
    item->Cancel(/*user_cancel=*/true);
  }
  item->Remove();
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(BuildDownloadsSnapshot(profile)));
}

void AssWebUIMessageHandler::HandleDownloadsRemoveMissing(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (content::DownloadManager *dm =
          profile ? profile->GetDownloadManager() : nullptr) {
    content::DownloadManager::DownloadVector items;
    dm->GetAllDownloads(&items);
    std::vector<download::DownloadItem *> to_remove;
    for (download::DownloadItem *item : items) {
      if (item && !item->IsTransient() &&
          item->GetState() != download::DownloadItem::IN_PROGRESS &&
          item->GetFileExternallyRemoved()) {
        to_remove.push_back(item);
      }
    }
    for (download::DownloadItem *item : to_remove) {
      MarkDownloadDismissed(prefs, item);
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
    out.Set("routingRules", base::ListValue());
    out.Set("routingDefaultTarget", "little_ass");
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
  out.Set("routingRules", (!is_private && prefs) ? LoadAirTrafficRules(prefs)
                                                 : base::ListValue());
  out.Set("routingDefaultTarget",
          (!is_private && prefs)
              ? NormalizeAirTrafficDefaultTarget(
                    prefs, prefs->GetString(kPrefAirTrafficDefaultTarget))
              : "little_ass");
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

void AssWebUIMessageHandler::HandleDownloadsContextMenu(
    const base::ListValue &args) {
  if (!allow_downloads_writes_ || args.empty()) {
    return;
  }
  const base::DictValue *dict = nullptr;
  std::string cb_id;
  if (args[0].is_dict()) {
    dict = &args[0].GetDict();
  } else if (args.size() >= 2 && args[0].is_string() && args[1].is_dict()) {
    AllowJavascript();
    cb_id = args[0].GetString();
    dict = &args[1].GetDict();
  }
  if (!dict) {
    return;
  }
  std::optional<int> id = dict->FindInt("id");
  if (!id || *id < 0) {
    if (!cb_id.empty()) {
      RejectJavascriptCallback(base::Value(cb_id), base::Value("invalid id"));
    }
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  content::DownloadManager *dm =
      profile ? profile->GetDownloadManager() : nullptr;
  download::DownloadItem *item =
      dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
  if (!item) {
    if (!cb_id.empty()) {
      RejectJavascriptCallback(base::Value(cb_id),
                               base::Value("download not found"));
    }
    return;
  }

  BrowserWindowInterface *browser = ResolveOwningBrowser();
  if (!browser) {
    if (!cb_id.empty()) {
      ResolveJavascriptCallback(base::Value(cb_id), base::Value(false));
    }
    return;
  }

  const bool complete = item->GetState() == download::DownloadItem::COMPLETE;
  const bool file_missing = item->GetFileExternallyRemoved();
  const bool has_source_url =
      item->GetTabUrl().is_valid() || item->GetReferrerUrl().is_valid() ||
      (item->GetURL().is_valid() && item->GetURL().SchemeIsHTTPOrHTTPS());
  const bool has_url =
      item->GetURL().is_valid() && !item->GetURL().is_empty();
  const bool can_open = complete && !item->IsDangerous() &&
                        !item->IsInsecure() && !file_missing &&
                        item->CanOpenDownload();
  const bool can_reveal =
      !file_missing && item->CanShowInFolder() &&
      (complete || !item->GetFullPath().empty());
  const bool can_delete =
      !file_missing && item->GetState() != download::DownloadItem::IN_PROGRESS;

  base::ListValue items;
  auto add_item = [&](const char *label, const char *method, bool disabled,
                      base::DictValue payload) {
    base::DictValue entry;
    entry.Set("type", "item");
    entry.Set("label", label);
    entry.Set("method", method);
    if (disabled) {
      entry.Set("disabled", true);
    }
    entry.Set("payload", std::move(payload));
    items.Append(std::move(entry));
  };
  auto make_id_payload = [&](std::optional<bool> reveal = std::nullopt) {
    base::DictValue p;
    p.Set("id", *id);
    if (reveal.has_value()) {
      p.Set("reveal", *reveal);
    }
    return p;
  };

  add_item("Open", "ass.chrome.openDownload", !can_open,
           make_id_payload(false));
  add_item("Show in Finder", "ass.chrome.openDownload", !can_reveal,
           make_id_payload(true));
  add_item("Go to Download Page", "ass.chrome.openDownloadSource",
           !has_source_url, make_id_payload());
  add_item("Copy Download Link", "ass.chrome.copyDownloadLink", !has_url,
           make_id_payload());

  base::DictValue sep;
  sep.Set("type", "sep");
  items.Append(std::move(sep));

  add_item("Delete", "ass.chrome.deleteDownloadFile", !can_delete,
           make_id_payload());
  add_item("Remove from History", "ass.chrome.removeDownloadFromHistory", false,
           make_id_payload());

  const bool keyboard = dict->FindBool("keyboard").value_or(false);
  base::DictValue spec;
  spec.Set("items", std::move(items));
  if (keyboard) {
    spec.Set("focusFirst", true);
  }
  std::string spec_json;
  if (!base::JSONWriter::Write(spec, &spec_json)) {
    return;
  }

  gfx::Point screen_pt;
  std::optional<double> x = dict->FindDouble("x");
  std::optional<double> y = dict->FindDouble("y");
  if (keyboard && x && y && *x >= 0.0 && *y >= 0.0 && web_ui() &&
      web_ui()->GetWebContents()) {
    screen_pt = web_ui()->GetWebContents()->GetContainerBounds().origin() +
                gfx::Vector2d(static_cast<int>(std::lround(*x)),
                              static_cast<int>(std::lround(*y)));
  } else if (display::Screen *screen = display::Screen::Get()) {
    screen_pt = screen->GetCursorScreenPoint();
  }

  ass_webui::OpenScreenMenuForBrowser(browser, spec_json, screen_pt.x(),
                                      screen_pt.y());
  if (!cb_id.empty()) {
    ResolveJavascriptCallback(base::Value(cb_id), base::Value(true));
  }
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

void AssWebUIMessageHandler::HandleHistoryClosedTabs(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  const bool is_private = !profile || profile->IsOffTheRecord();
  base::ListValue entries;
  if (!is_private) {
    if (sessions::TabRestoreService *service =
            TabRestoreServiceFactory::GetForProfile(profile)) {
      const PrefService *prefs = profile->GetPrefs();
      const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
      ProfileHistoryFilter history_filter =
          ProfileHistoryFilter::Build(prefs, active_profile_id);
      const base::Time today_midnight = base::Time::Now().LocalMidnight();
      const base::Time yesterday_midnight = today_midnight - base::Days(1);
      auto push_tab = [&](const sessions::tab_restore::Tab &tab) {
        if (entries.size() >= 60 || tab.navigations.empty()) {
          return;
        }
        const auto &nav = tab.navigations.at(tab.normalized_navigation_index());
        const GURL &u = nav.virtual_url();
        if (!u.is_valid() ||
            (u.SchemeIs("chrome") &&
             (u.host() == kChromeChromeHost || u.host() == kChromeCmdkHost ||
              u.host() == kChromePopoverHost))) {
          return;
        }
        if (!history_filter.Allows(u)) {
          return;
        }
        const base::Time ts =
            !tab.timestamp.is_null() ? tab.timestamp : nav.timestamp();
        std::string group = "earlier";
        std::string group_label = "Earlier";
        if (!ts.is_null()) {
          if (ts >= today_midnight) {
            group = "today";
            group_label = "Today";
          } else if (ts >= yesterday_midnight) {
            group = "yesterday";
            group_label = "Yesterday";
          }
        }
        base::DictValue item;
        item.Set("sessionId", tab.id.id());
        item.Set("url", u.spec());
        item.Set("title",
                 SanitizeChromeText(base::UTF16ToUTF8(nav.title()), 160));
        item.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96)
                                      : (u.SchemeIsFile() ? "Local file" : ""));
        item.Set("timestampMs", ts.InMillisecondsFSinceUnixEpoch());
        item.Set("group", group);
        item.Set("groupLabel", group_label);
        item.Set("timeLabel",
                 ts.is_null()
                     ? std::string()
                     : SanitizeChromeText(
                           base::UTF16ToUTF8(base::TimeFormatTimeOfDay(ts)),
                           32));
        const std::string fav2 = BuildFavicon2Url(profile, u);
        if (!fav2.empty()) {
          item.Set("favicon2Url", fav2);
        }
        entries.Append(std::move(item));
      };
      for (const auto &entry : service->entries()) {
        if (entries.size() >= 60) {
          break;
        }
        if (entry->type == sessions::tab_restore::Type::TAB) {
          push_tab(static_cast<const sessions::tab_restore::Tab &>(*entry));
        } else if (entry->type == sessions::tab_restore::Type::WINDOW) {
          const auto &win =
              static_cast<const sessions::tab_restore::Window &>(*entry);
          for (const auto &t : win.tabs) {
            if (t) {
              push_tab(*t);
            }
          }
        } else if (entry->type == sessions::tab_restore::Type::GROUP) {
          const auto &grp =
              static_cast<const sessions::tab_restore::Group &>(*entry);
          for (const auto &t : grp.tabs) {
            if (t) {
              push_tab(*t);
            }
          }
        }
      }
    }
  }
  base::DictValue out;
  out.Set("entries", std::move(entries));
  out.Set("isPrivate", is_private);
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleHistoryReopenClosedTab(
    const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  BrowserWindowInterface *b = ResolveOwningBrowser();
  const std::optional<int> sid = args[1].GetDict().FindInt("sessionId");
  bool restored = false;
  if (profile && !profile->IsOffTheRecord() && b && sid && *sid > 0) {
    if (sessions::TabRestoreService *service =
            TabRestoreServiceFactory::GetForProfile(profile)) {
      if (sessions::LiveTabContext *ctx = BrowserLiveTabContext::From(b)) {
        auto live_tabs = service->RestoreEntryById(
            ctx, SessionID::FromSerializedValue(*sid),
            WindowOpenDisposition::kNewForegroundTab);
        restored = live_tabs.has_value() && !live_tabs->empty();
        if (restored && profile->GetPrefs() && b->GetTabStripModel()) {
          const std::string active_space =
              NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace));
          if (content::WebContents *wc =
                  b->GetTabStripModel()->GetActiveWebContents()) {
            SetTabSpace(wc, active_space);
          }
        }
      }
    }
  }
  base::DictValue res;
  res.Set("ok", restored);
  ResolveJavascriptCallback(args[0], base::Value(std::move(res)));
}

void AssWebUIMessageHandler::HandleRoutingSuggest(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  std::string raw_query;
  int limit = 12;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *q = args[1].GetDict().FindString("query")) {
      raw_query = std::string(base::TrimWhitespaceASCII(*q, base::TRIM_ALL));
    }
    if (std::optional<int> lim = args[1].GetDict().FindInt("limit")) {
      limit = std::clamp(*lim, 1, 20);
    }
  }
  const std::string needle = CleanRoutingQueryNeedle(raw_query);
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_space =
      prefs ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) : "personal";
  std::vector<AssSearchCandidate> candidates;
  if (profile && !profile->IsOffTheRecord()) {
    GatherSearchCandidatesFromBrowser(ResolveOwningBrowser(), profile,
                                      /*include_all_spaces=*/true, active_space,
                                      &candidates);
  }
  history::HistoryService *hs =
      (profile && !profile->IsOffTheRecord())
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;
  if (!hs) {
    OnRoutingSuggestHistoryDone(callback_id, needle, limit,
                                std::move(candidates), history::QueryResults());
    return;
  }
  routing_query_tracker_.TryCancelAll();
  history::QueryOptions opts;
  opts.max_count = 600;
  opts.duplicate_policy = history::QueryOptions::REMOVE_DUPLICATES_PER_DAY;
  // Short queries or strings with wildcard/path symbols scan recent history
  // directly so host/title substring matching works without tokenization misses.
  const bool use_text_query =
      needle.size() >= 2 && needle.find('/') == std::string::npos &&
      needle.find('*') == std::string::npos;
  hs->QueryHistory(
      use_text_query ? base::UTF8ToUTF16(needle) : std::u16string(), opts,
      base::BindOnce(&AssWebUIMessageHandler::OnRoutingSuggestHistoryDone,
                     weak_factory_.GetWeakPtr(), callback_id, needle, limit,
                     std::move(candidates)),
      &routing_query_tracker_);
}

void AssWebUIMessageHandler::OnRoutingSuggestHistoryDone(
    std::string callback_id,
    std::string raw_query,
    int limit,
    std::vector<AssSearchCandidate> browser_candidates,
    history::QueryResults results) {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  const PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  const std::string active_profile_id = ResolveActiveSpaceProfileId(prefs);
  ProfileHistoryFilter history_filter =
      ProfileHistoryFilter::Build(prefs, active_profile_id);

  struct DomainSuggestion {
    std::string host;
    std::string pattern;
    std::string url;
    std::string title;
    std::string source;
    std::string favicon2_url;
    std::string routed_space_id;
    int visit_count = 0;
    double score = 0.0;
  };

  std::unordered_map<std::string, DomainSuggestion> by_host;
  const std::string needle = base::ToLowerASCII(raw_query);
  const bool allow_loopback =
      needle.find("127") != std::string::npos ||
      needle.find("local") != std::string::npos;

  auto record_candidate = [&](const GURL &u, const std::string &title,
                              const std::string &source, int visits,
                              double source_weight) {
    if (!u.is_valid() || !u.SchemeIsHTTPOrHTTPS() || !u.has_host()) {
      return;
    }
    const std::string host = base::ToLowerASCII(u.host());
    if (host.empty()) {
      return;
    }
    if ((host == "localhost" || host == "127.0.0.1") && !allow_loopback) {
      return;
    }
    const std::string bare_host =
        base::StartsWith(host, "www.", base::CompareCase::SENSITIVE)
            ? host.substr(4)
            : host;
    const std::string title_l = base::ToLowerASCII(title);
    const std::string url_l = base::ToLowerASCII(u.spec());
    double match_score = 0.0;
    if (needle.empty()) {
      match_score = 10.0;
    } else if (host == needle || bare_host == needle) {
      match_score = 200.0;
    } else if (base::StartsWith(host, needle, base::CompareCase::SENSITIVE) ||
               base::StartsWith(bare_host, needle,
                                base::CompareCase::SENSITIVE)) {
      match_score = 140.0;
    } else if (host.find(needle) != std::string::npos) {
      match_score = 95.0;
    } else if (title_l.find(needle) != std::string::npos ||
               url_l.find(needle) != std::string::npos) {
      match_score = 60.0;
    } else {
      return;
    }

    const double total_score =
        match_score + source_weight +
        std::min(40.0, static_cast<double>(visits) * 1.5);
    auto it = by_host.find(host);
    if (it == by_host.end()) {
      DomainSuggestion item;
      item.host = SanitizeChromeText(host, 96);
      item.pattern = item.host;
      item.url = SanitizeChromeText(u.spec(), 256);
      item.title = SanitizeChromeText(title.empty() ? item.host : title, 120);
      item.source = source;
      item.favicon2_url = BuildFavicon2Url(profile, u);
      if (std::optional<std::string> routed =
              ResolveAirTrafficSpace(profile, u)) {
        item.routed_space_id = *routed;
      }
      item.visit_count = std::max(1, visits);
      item.score = total_score;
      by_host.emplace(host, std::move(item));
    } else {
      it->second.visit_count += std::max(0, visits);
      it->second.score = std::max(it->second.score, total_score) + 2.0;
      if (it->second.title == it->second.host && !title.empty()) {
        it->second.title = SanitizeChromeText(title, 120);
      }
    }
  };

  for (const AssSearchCandidate &c : browser_candidates) {
    if (c.kind != "tab" && c.kind != "pin" && c.kind != "dormant_pin" &&
        c.kind != "bookmark") {
      continue;
    }
    const bool is_pinned = c.pinned || c.kind == "pin" || c.kind == "dormant_pin";
    const std::string src_label =
        is_pinned ? "pinned" : (c.kind == "tab" ? "open" : "bookmark");
    const double weight =
        is_pinned ? 50.0 : (c.kind == "tab" ? 45.0 : 25.0);
    record_candidate(GURL(c.url), c.title, src_label,
                     std::max(1u, c.visit_count), weight);
  }
  for (const auto &row : results) {
    if (!history_filter.Allows(row.url())) {
      continue;
    }
    record_candidate(row.url(), base::UTF16ToUTF8(row.title()), "history",
                     std::max(1, row.visit_count()), 20.0);
  }

  std::vector<DomainSuggestion> sorted;
  sorted.reserve(by_host.size());
  for (auto &kv : by_host) {
    sorted.push_back(std::move(kv.second));
  }
  std::sort(sorted.begin(), sorted.end(),
            [](const DomainSuggestion &a, const DomainSuggestion &b) {
              if (a.score != b.score) {
                return a.score > b.score;
              }
              return a.visit_count > b.visit_count;
            });

  auto to_dict = [](const DomainSuggestion &d) {
    base::DictValue v;
    v.Set("host", d.host);
    v.Set("pattern", d.pattern);
    v.Set("url", d.url);
    v.Set("title", d.title);
    v.Set("source", d.source);
    v.Set("favicon2Url", d.favicon2_url);
    v.Set("routedSpaceId", d.routed_space_id);
    v.Set("isRouted", !d.routed_space_id.empty());
    v.Set("visitCount", d.visit_count);
    return v;
  };

  base::ListValue suggestions;
  for (size_t i = 0; i < sorted.size() && static_cast<int>(i) < limit; ++i) {
    suggestions.Append(to_dict(sorted[i]));
  }
  base::ListValue top_domains;
  for (const DomainSuggestion &d : sorted) {
    if (d.routed_space_id.empty() && top_domains.size() < 8) {
      top_domains.Append(to_dict(d));
    }
  }
  base::DictValue out;
  out.Set("suggestions", std::move(suggestions));
  out.Set("topDomains", std::move(top_domains));
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(out)));
}

void AssWebUIMessageHandler::HandleRoutingSave(const base::ListValue &args) {
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  AllowJavascript();
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs =
      (profile && !profile->IsOffTheRecord()) ? profile->GetPrefs() : nullptr;
  if (!prefs) {
    RejectJavascriptCallback(args[0], base::Value("routing unavailable"));
    return;
  }
  const base::DictValue &patch = args[1].GetDict();
  if (const base::ListValue *rules = patch.FindList("rules")) {
    SaveAirTrafficRules(prefs, NormalizeCleanAirTrafficRulesList(*rules));
  }
  if (const std::string *dt = patch.FindString("defaultTarget")) {
    prefs->SetString(kPrefAirTrafficDefaultTarget,
                     NormalizeAirTrafficDefaultTarget(prefs, *dt));
  }
  NotifySpacesChanged(profile);
  base::DictValue out;
  out.Set("rules", LoadAirTrafficRules(prefs));
  out.Set("defaultTarget",
          NormalizeAirTrafficDefaultTarget(
              prefs, prefs->GetString(kPrefAirTrafficDefaultTarget)));
  ResolveJavascriptCallback(args[0], base::Value(std::move(out)));
}

} // namespace ass_webui
