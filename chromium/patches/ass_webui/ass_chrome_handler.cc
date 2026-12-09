// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_chrome_handler.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ass_webui/ass_drag_mac.h"
#include "chrome/browser/ass_webui/ass_menu_mac.h"
#include <libproc.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/supports_user_data.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ass_agent/ass_agent_bridge.h"
#include "chrome/browser/ass_agent/ass_agent_ffi.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
#include "chrome/browser/ass_webui/ass_session_snapshot.h"
#include "chrome/browser/ass_webui/ass_shield_throttle.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browsing_data/chrome_browsing_data_remover_constants.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/bookmarks/browser/bookmark_utils.h"
#include "components/bookmarks/common/bookmark_metrics.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/download/public/common/download_item.h"
#include "components/history/core/browser/history_service.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/tabs/public/split_tab_data.h"
#include "components/tabs/public/tab_interface.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/browsing_data_filter_builder.h"
#include "content/public/browser/browsing_data_remover.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/ssl_status.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/pref_names.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_set.h"
#include "extensions/common/manifest.h"
#include "extensions/common/manifest_handlers/options_page_info.h"
#include "net/cert/cert_status_flags.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "net/ssl/ssl_connection_status_flags.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
#include "ui/base/base_window.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/native_theme/native_theme.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace ass_webui {

namespace {

const void *const kPopoverSiteMenuUserDataKey = &kPopoverSiteMenuUserDataKey;
const void *const kPopoverDismissAllUserDataKey = &kPopoverDismissAllUserDataKey;

struct PopoverSiteMenuUserData : public base::SupportsUserData::Data {
  explicit PopoverSiteMenuUserData(PopoverSiteMenuCallback callback)
      : cb(std::move(callback)) {}
  PopoverSiteMenuCallback cb;
};

struct PopoverDismissAllUserData : public base::SupportsUserData::Data {
  explicit PopoverDismissAllUserData(base::RepeatingClosure callback)
      : cb(std::move(callback)) {}
  base::RepeatingClosure cb;
};

const base::DictValue *FindPinTreeNodeById(const base::ListValue &nodes,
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
      if (const base::DictValue *hit = FindPinTreeNodeById(*children, id)) {
        return hit;
      }
    }
  }
  return nullptr;
}

bool MigratePinnedTreeSpaceToPersonal(base::ListValue &nodes,
                                      std::string_view deleted_space_id) {
  bool changed = false;
  for (base::Value &v : nodes) {
    base::DictValue *d = v.GetIfDict();
    if (!d) {
      continue;
    }
    if (const std::string *sp = d->FindString("spaceId");
        sp && NormalizeSpaceId(*sp) == deleted_space_id) {
      d->Set("spaceId", "personal");
      changed = true;
    }
    if (base::ListValue *children = d->FindList("children")) {
      if (MigratePinnedTreeSpaceToPersonal(*children, deleted_space_id)) {
        changed = true;
      }
    }
  }
  return changed;
}

void SyncLivePinnedSubtreeSpace(BrowserWindowInterface *b,
                                const base::DictValue &node) {
  if (!b || !b->GetTabStripModel()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  const std::string *type = node.FindString("type");
  const std::string *space = node.FindString("spaceId");
  const std::string dest_space = NormalizeSpaceId(space ? *space : "personal");
  if (type && *type == "folder") {
    if (const base::ListValue *children = node.FindList("children")) {
      for (const base::Value &child : *children) {
        if (const base::DictValue *cd = child.GetIfDict()) {
          SyncLivePinnedSubtreeSpace(b, *cd);
        }
      }
    }
    return;
  }
  const std::string *pin_id = node.FindString("id");
  if (!pin_id || pin_id->empty()) {
    return;
  }
  if (content::WebContents *wc = FindWebContentsForPinId(model, *pin_id)) {
    if (GetOrAssignTabSpace(wc, "personal") != dest_space) {
      const int idx = model->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab) {
        MoveOrAssignTabToSpace(b, idx, dest_space, nullptr,
                               /*switch_space=*/false);
      } else {
        SetTabSpace(wc, dest_space);
      }
    }
  }
}

std::string FormatCipherName(const char *cipher_str, const char *mac_str,
                             bool is_aead) {
  if (!cipher_str || std::string_view(cipher_str) == "???") {
    return std::string();
  }
  std::string_view c(cipher_str);
  std::string out;
  if (c == "AES_128_GCM") {
    out = "AES-128-GCM";
  } else if (c == "AES_256_GCM") {
    out = "AES-256-GCM";
  } else if (c == "CHACHA20_POLY1305") {
    out = "ChaCha20-Poly1305";
  } else if (c == "AES_128_CBC") {
    out = "AES-128-CBC";
  } else if (c == "AES_256_CBC") {
    out = "AES-256-CBC";
  } else if (c == "3DES_EDE_CBC") {
    out = "3DES-EDE-CBC";
  } else {
    out.assign(c);
    std::replace(out.begin(), out.end(), '_', '-');
  }
  if (!is_aead && mac_str && std::string_view(mac_str) != "???") {
    out += " · ";
    out += mac_str;
  }
  return out;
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

void InspectHttpsSslState(content::NavigationEntry *entry,
                          bool *is_insecure_out, base::DictValue *tls_out) {
  tls_out->Set("scheme", "https");
  const bool is_error_page =
      entry && entry->GetPageType() == content::PAGE_TYPE_ERROR;
  if (!entry || entry->IsInitialEntry() || !entry->GetSSL().initialized) {
    *is_insecure_out = false;
    tls_out->Set("state", is_error_page ? "unknown" : "pending");
    tls_out->Set("summary", is_error_page ? "Unavailable" : "Connecting");
    tls_out->Set("keyExchange", is_error_page ? "None" : "Negotiating…");
    tls_out->Set("keyExchangeTier", is_error_page ? "none" : "pending");
    tls_out->Set("identity", is_error_page ? "Unavailable" : "Verifying…");
    tls_out->Set("identityTier", is_error_page ? "none" : "pending");
    tls_out->Set("protocol", "");
    tls_out->Set("cipher", "");
    return;
  }

  const content::SSLStatus &ssl = entry->GetSSL();
  const bool has_cert = ssl.certificate != nullptr;
  const bool cert_error = net::IsCertStatusError(ssl.cert_status);
  const bool sha1_cert =
      has_cert &&
      (ssl.cert_status & net::CERT_STATUS_SHA1_SIGNATURE_PRESENT) != 0;
  const bool ran_mixed =
      (ssl.content_status &
       (content::SSLStatus::RAN_INSECURE_CONTENT |
        content::SSLStatus::RAN_CONTENT_WITH_CERT_ERRORS)) != 0;
  const bool displayed_mixed =
      (ssl.content_status &
       (content::SSLStatus::DISPLAYED_INSECURE_CONTENT |
        content::SSLStatus::DISPLAYED_CONTENT_WITH_CERT_ERRORS |
        content::SSLStatus::DISPLAYED_FORM_WITH_INSECURE_ACTION)) != 0;

  const uint16_t cipher_suite =
      net::SSLConnectionStatusToCipherSuite(ssl.connection_status);
  const int ssl_version =
      net::SSLConnectionStatusToVersion(ssl.connection_status);
  const bool obsolete_tls =
      cipher_suite != 0 &&
      net::ObsoleteSSLStatus(ssl.connection_status,
                             ssl.peer_signature_algorithm) !=
          net::OBSOLETE_SSL_NONE;
  const bool missing_cert = !has_cert && !is_error_page;

  const bool insecure = cert_error || sha1_cert || ran_mixed ||
                        displayed_mixed || obsolete_tls || missing_cert;
  *is_insecure_out = insecure;

  std::string reason;
  if (cert_error) {
    reason = "Certificate error";
  } else if (ran_mixed) {
    reason = "Insecure active content";
  } else if (displayed_mixed) {
    reason = "Mixed content";
  } else if (obsolete_tls || sha1_cert) {
    reason = "Weak TLS or signature";
  } else if (missing_cert) {
    reason = "Missing certificate";
  }

  std::string protocol;
  if (ssl_version == net::SSL_CONNECTION_VERSION_QUIC) {
    protocol = "QUIC (TLS 1.3)";
  } else if (ssl_version > net::SSL_CONNECTION_VERSION_UNKNOWN &&
             ssl_version < net::SSL_CONNECTION_VERSION_MAX) {
    const char *ver_str = nullptr;
    net::SSLVersionToString(&ver_str, ssl_version);
    if (ver_str && std::string_view(ver_str) != "???") {
      protocol = ver_str;
    }
  }

  const char *kx_str = nullptr;
  const char *cipher_str = nullptr;
  const char *mac_str = nullptr;
  bool is_aead = false;
  bool is_tls13 = false;
  std::string cipher;
  if (cipher_suite != 0) {
    net::SSLCipherSuiteToStrings(&kx_str, &cipher_str, &mac_str, &is_aead,
                                 &is_tls13, cipher_suite);
    cipher = FormatCipherName(cipher_str, mac_str, is_aead);
  }

  const uint16_t group_id = ssl.key_exchange_group;
  const char *raw_group =
      group_id != 0 ? SSL_get_group_name(group_id) : nullptr;
  std::string kex_label;
  std::string kex_tier;
  if (group_id == SSL_GROUP_X25519_MLKEM768) {
    kex_label = "Post-Quantum Hybrid (X25519MLKEM768)";
    kex_tier = "pq-hybrid";
  } else if (group_id == SSL_GROUP_MLKEM1024) {
    kex_label = "Post-Quantum (ML-KEM-1024)";
    kex_tier = "pq";
  } else if (raw_group) {
    std::string_view g(raw_group);
    if (g.find("MLKEM") != std::string_view::npos) {
      kex_label = "Post-Quantum (" + std::string(g) + ")";
      kex_tier = "pq-hybrid";
    } else {
      kex_label = "Classical (" + std::string(g) + ")";
      kex_tier = "classical";
    }
  } else if (!is_tls13 && kx_str && std::string_view(kx_str) != "???") {
    std::string_view kx(kx_str);
    if (kx == "RSA") {
      kex_label = "Classical (RSA — no forward secrecy)";
      kex_tier = "warn";
    } else {
      kex_label = "Classical (" + std::string(kx) + ")";
      kex_tier = "classical";
    }
  } else if (cipher_suite == 0 && !has_cert) {
    kex_label = "None";
    kex_tier = "none";
  } else {
    kex_label = "Unknown";
    kex_tier = "unknown";
  }

  const uint16_t sigalg = ssl.peer_signature_algorithm;
  std::string sig_label;
  bool sig_is_pq = false;
  bool sig_is_weak = sha1_cert;
  switch (sigalg) {
    case SSL_SIGN_ML_DSA_44:
      sig_label = "ML-DSA-44";
      sig_is_pq = true;
      break;
    case SSL_SIGN_ML_DSA_65:
      sig_label = "ML-DSA-65";
      sig_is_pq = true;
      break;
    case SSL_SIGN_ML_DSA_87:
      sig_label = "ML-DSA-87";
      sig_is_pq = true;
      break;
    case SSL_SIGN_ECDSA_SECP256R1_SHA256:
      sig_label = "ECDSA P-256";
      break;
    case SSL_SIGN_ECDSA_SECP384R1_SHA384:
      sig_label = "ECDSA P-384";
      break;
    case SSL_SIGN_ECDSA_SECP521R1_SHA512:
      sig_label = "ECDSA P-521";
      break;
    case SSL_SIGN_ECDSA_SHA1:
      sig_label = "ECDSA SHA-1";
      sig_is_weak = true;
      break;
    case SSL_SIGN_ED25519:
      sig_label = "Ed25519";
      break;
    case SSL_SIGN_RSA_PSS_RSAE_SHA256:
    case SSL_SIGN_RSA_PSS_RSAE_SHA384:
    case SSL_SIGN_RSA_PSS_RSAE_SHA512:
      sig_label = "RSA-PSS";
      break;
    case SSL_SIGN_RSA_PKCS1_SHA256:
    case SSL_SIGN_RSA_PKCS1_SHA384:
    case SSL_SIGN_RSA_PKCS1_SHA512:
    case SSL_SIGN_RSA_PKCS1_SHA256_LEGACY:
      sig_label = "RSA";
      break;
    case SSL_SIGN_RSA_PKCS1_SHA1:
    case SSL_SIGN_RSA_PKCS1_MD5_SHA1:
      sig_label = "RSA SHA-1";
      sig_is_weak = true;
      break;
    default:
      if (sigalg != 0) {
        if (const char *raw_sig = SSL_get_signature_algorithm_name(
                sigalg, /*include_curve=*/1)) {
          std::string_view sv(raw_sig);
          if (sv.starts_with("mldsa")) {
            sig_is_pq = true;
          }
          sig_label.assign(sv);
        }
      }
      break;
  }

  std::string id_label;
  std::string id_tier;
  if (!has_cert) {
    id_label = "No certificate";
    id_tier = "none";
  } else if (cert_error) {
    id_label = sig_label.empty() ? "Certificate error"
                                 : ("Certificate error (" + sig_label + ")");
    id_tier = "warn";
  } else if (sig_is_weak) {
    id_label = sig_label.empty() ? "Weak certificate (SHA-1)"
                                 : ("Weak (" + sig_label + ")");
    id_tier = "warn";
  } else if (sig_is_pq) {
    id_label = "Post-Quantum (" + sig_label + ")";
    id_tier = "pq";
  } else if (!sig_label.empty()) {
    id_label = "Classical (" + sig_label + ")";
    id_tier = "classical";
  } else {
    id_label = "Classical certificate";
    id_tier = "classical";
  }

  tls_out->Set("state", insecure ? "insecure" : "secure");
  tls_out->Set("summary", insecure ? "Not secure" : "Secure");
  if (!reason.empty()) {
    tls_out->Set("reason", reason);
  }
  tls_out->Set("protocol", protocol);
  tls_out->Set("cipher", cipher);
  tls_out->Set("keyExchange", kex_label);
  tls_out->Set("keyExchangeTier", kex_tier);
  tls_out->Set("keyExchangeGroup", static_cast<int>(group_id));
  if (raw_group) {
    tls_out->Set("keyExchangeGroupName", raw_group);
  }
  tls_out->Set("identity", id_label);
  tls_out->Set("identityTier", id_tier);
  tls_out->Set("peerSignatureAlgorithm", static_cast<int>(sigalg));
  tls_out->Set("certStatus", static_cast<int>(ssl.cert_status));
  tls_out->Set("contentStatus", ssl.content_status);
}

}  // namespace

class AssChromeMessageHandler::ActiveTabSecurityObserver
    : public content::WebContentsObserver {
public:
  explicit ActiveTabSecurityObserver(AssChromeMessageHandler *owner)
      : owner_(owner) {}

  void Watch(content::WebContents *wc) { Observe(wc); }

  void DidChangeVisibleSecurityState() override {
    owner_->OnActiveTabSecurityChanged();
  }

  void DidFinishNavigation(content::NavigationHandle *handle) override {
    if (handle && handle->HasCommitted() && handle->IsInPrimaryMainFrame()) {
      owner_->OnActiveTabSecurityChanged();
    }
  }

private:
  raw_ptr<AssChromeMessageHandler> owner_;
};

AssChromeMessageHandler::AssChromeMessageHandler() = default;
AssChromeMessageHandler::~AssChromeMessageHandler() { DetachObservers(); }

void AssChromeMessageHandler::RegisterMessages() {
  struct Binding {
    const char *name;
    void (AssChromeMessageHandler::*fn)(const base::ListValue &);
  };
  static constexpr Binding kBindings[] = {
      {"ass.getTheme", &AssChromeMessageHandler::HandleGetTheme},
      {"ass.chrome.getState", &AssChromeMessageHandler::HandleGetState},
      {"ass.chrome.getMainMenu", &AssChromeMessageHandler::HandleGetMainMenu},
      {"ass.chrome.navigate", &AssChromeMessageHandler::HandleNavigate},
      {"ass.chrome.nav", &AssChromeMessageHandler::HandleNav},
      {"ass.chrome.activateTab", &AssChromeMessageHandler::HandleActivateTab},
      {"ass.chrome.closeTab", &AssChromeMessageHandler::HandleCloseTab},
      {"ass.chrome.togglePin", &AssChromeMessageHandler::HandleTogglePin},
      {"ass.chrome.newTab", &AssChromeMessageHandler::HandleNewTab},
      {"ass.chrome.toggleSidebar",
       &AssChromeMessageHandler::HandleToggleSidebar},
      {"ass.chrome.setLayout", &AssChromeMessageHandler::HandleSetLayout},
      {"ass.chrome.openPage", &AssChromeMessageHandler::HandleOpenPage},
      {"ass.chrome.selectSpace", &AssChromeMessageHandler::HandleSelectSpace},
      {"ass.chrome.takeOverTab", &AssChromeMessageHandler::HandleTakeOverTab},
      {"ass.chrome.shareTabWithAgent",
       &AssChromeMessageHandler::HandleShareTabWithAgent},
      {"ass.chrome.setAgentPaused",
       &AssChromeMessageHandler::HandleSetAgentPaused},
      {"ass.chrome.stopAgent",
       &AssChromeMessageHandler::HandleStopAgent},
      {"ass.chrome.decideApproval",
       &AssChromeMessageHandler::HandleDecideApproval},
      {"ass.chrome.openPopover", &AssChromeMessageHandler::HandleOpenPopover},
      {"ass.popover.close", &AssChromeMessageHandler::HandlePopoverClose},
      {"ass.popover.resize", &AssChromeMessageHandler::HandlePopoverResize},
      {"ass.popover.openSiteMenu",
       &AssChromeMessageHandler::HandlePopoverOpenSiteMenu},
      {"ass.bookmark.getState",
       &AssChromeMessageHandler::HandleBookmarkGetState},
      {"ass.bookmark.save", &AssChromeMessageHandler::HandleBookmarkSave},
      {"ass.bookmark.remove", &AssChromeMessageHandler::HandleBookmarkRemove},
      {"ass.chrome.createProfile",
       &AssChromeMessageHandler::HandleCreateProfile},
      {"ass.chrome.toggleMuteTab",
       &AssChromeMessageHandler::HandleToggleMuteTab},
      {"ass.chrome.moveTab", &AssChromeMessageHandler::HandleMoveTab},
      {"ass.chrome.createSpace", &AssChromeMessageHandler::HandleCreateSpace},
      {"ass.chrome.updateSpace", &AssChromeMessageHandler::HandleUpdateSpace},
      {"ass.chrome.deleteSpace", &AssChromeMessageHandler::HandleDeleteSpace},
      {"ass.chrome.reorderSpaces",
       &AssChromeMessageHandler::HandleReorderSpaces},
      {"ass.chrome.beginDraftSpace",
       &AssChromeMessageHandler::HandleBeginDraftSpace},
      {"ass.chrome.updateDraftSpace",
       &AssChromeMessageHandler::HandleUpdateDraftSpace},
      {"ass.chrome.commitDraftSpace",
       &AssChromeMessageHandler::HandleCommitDraftSpace},
      {"ass.chrome.cancelDraftSpace",
       &AssChromeMessageHandler::HandleCancelDraftSpace},
      {"ass.chrome.copyCleanUrl", &AssChromeMessageHandler::HandleCopyCleanUrl},
      {"ass.chrome.copyForAi", &AssChromeMessageHandler::HandleCopyForAi},
      {"ass.chrome.findInPage", &AssChromeMessageHandler::HandleFindInPage},
      {"ass.chrome.setShieldLevel",
       &AssChromeMessageHandler::HandleSetShieldLevel},
      {"ass.chrome.clearSpaceTabs",
       &AssChromeMessageHandler::HandleClearSpaceTabs},
      {"ass.chrome.bookmarkPage", &AssChromeMessageHandler::HandleBookmarkPage},
      {"ass.chrome.openExtensions",
       &AssChromeMessageHandler::HandleOpenExtensions},
      {"ass.chrome.openWebStore", &AssChromeMessageHandler::HandleOpenWebStore},
      {"ass.chrome.openExtension",
       &AssChromeMessageHandler::HandleOpenExtension},
      {"ass.chrome.openExtensionMenu",
       &AssChromeMessageHandler::HandleOpenExtensionMenu},
      {"ass.chrome.setExtensionPinned",
       &AssChromeMessageHandler::HandleSetExtensionPinned},
      {"ass.chrome.reorderPinnedExtensions",
       &AssChromeMessageHandler::HandleReorderPinnedExtensions},
      {"ass.chrome.setSitePermission",
       &AssChromeMessageHandler::HandleSetSitePermission},
      {"ass.chrome.clearSiteData",
       &AssChromeMessageHandler::HandleClearSiteData},
      {"ass.chrome.openDownload", &AssChromeMessageHandler::HandleOpenDownload},
      {"ass.chrome.dismissDownload",
       &AssChromeMessageHandler::HandleDismissDownload},
      {"ass.chrome.startDownloadDrag",
       &AssChromeMessageHandler::HandleStartDownloadDrag},
      {"ass.chrome.openDownloadSource",
       &AssChromeMessageHandler::HandleOpenDownloadSource},
      {"ass.chrome.copyDownloadLink",
       &AssChromeMessageHandler::HandleCopyDownloadLink},
      {"ass.chrome.deleteDownloadFile",
       &AssChromeMessageHandler::HandleDeleteDownloadFile},
      {"ass.chrome.removeDownloadFromHistory",
       &AssChromeMessageHandler::HandleRemoveDownloadFromHistory},
      {"ass.chrome.toggleReader", &AssChromeMessageHandler::HandleToggleReader},
      {"ass.chrome.openCommandBar",
       &AssChromeMessageHandler::HandleOpenCommandBar},
      {"ass.chrome.openLittleWindow",
       &AssChromeMessageHandler::HandleOpenLittleWindow},
      {"ass.chrome.moveTabToSpace",
       &AssChromeMessageHandler::HandleMoveTabToSpace},
      {"ass.chrome.setTabPinned", &AssChromeMessageHandler::HandleSetTabPinned},
      {"ass.chrome.activatePin", &AssChromeMessageHandler::HandleActivatePin},
      {"ass.chrome.unloadPin", &AssChromeMessageHandler::HandleUnloadPin},
      {"ass.chrome.unpinPin", &AssChromeMessageHandler::HandleUnpinPin},
      {"ass.chrome.reorderPin", &AssChromeMessageHandler::HandleReorderPin},
      {"ass.chrome.createPinFolder",
       &AssChromeMessageHandler::HandleCreatePinFolder},
      {"ass.chrome.renamePinFolder",
       &AssChromeMessageHandler::HandleRenamePinFolder},
      {"ass.chrome.deletePinFolder",
       &AssChromeMessageHandler::HandleDeletePinFolder},
      {"ass.chrome.togglePinFolder",
       &AssChromeMessageHandler::HandleTogglePinFolder},
      {"ass.chrome.movePinNode", &AssChromeMessageHandler::HandleMovePinNode},
      {"ass.chrome.archiveTab", &AssChromeMessageHandler::HandleArchiveTab},
      {"ass.chrome.runAutoArchiveSweep",
       &AssChromeMessageHandler::HandleRunAutoArchiveSweep},
      {"ass.chrome.restoreArchivedTab",
       &AssChromeMessageHandler::HandleRestoreArchivedTab},
      {"ass.chrome.restoreAllArchivedTabs",
       &AssChromeMessageHandler::HandleRestoreAllArchivedTabs},
      {"ass.chrome.dismissArchivedTab",
       &AssChromeMessageHandler::HandleDismissArchivedTab},
      {"ass.chrome.clearArchivedTabs",
       &AssChromeMessageHandler::HandleClearArchivedTabs},
      {"ass.chrome.duplicateTab", &AssChromeMessageHandler::HandleDuplicateTab},
      {"ass.chrome.closeOtherTabs",
       &AssChromeMessageHandler::HandleCloseOtherTabs},
      {"ass.chrome.peekTab", &AssChromeMessageHandler::HandlePeekTab},
      {"ass.chrome.splitTabs", &AssChromeMessageHandler::HandleSplitTabs},
      {"ass.chrome.unsplitTab", &AssChromeMessageHandler::HandleUnsplitTab},
      {"ass.chrome.swapSplit", &AssChromeMessageHandler::HandleSwapSplit},
      {"ass.chrome.setDraggingTab",
       &AssChromeMessageHandler::HandleSetDraggingTab},
      {"ass.chrome.previewChromeBlend",
       &AssChromeMessageHandler::HandlePreviewChromeBlend},
      {"ass.chrome.librarySwipe", &AssChromeMessageHandler::HandleLibrarySwipe},
      {"ass.chrome.testWheelEvent",
       &AssChromeMessageHandler::HandleTestWheelEvent},
      {"ass.chrome.runCommand", &AssChromeMessageHandler::HandleRunCommand},
      {"ass.chrome.restorePreviousSession",
       &AssChromeMessageHandler::HandleRestorePreviousSession},
      {"ass.chrome.dismissRestorePrompt",
       &AssChromeMessageHandler::HandleDismissRestorePrompt},
      {"ass.cmdk.close", &AssChromeMessageHandler::HandleCmdkClose},
      {"ass.cmdk.navigate", &AssChromeMessageHandler::HandleCmdkNavigate},
      {"ass.cmdk.runAction", &AssChromeMessageHandler::HandleCmdkRunAction},
      {"ass.cmdk.query", &AssChromeMessageHandler::HandleCmdkQuery},
      {"ass.chrome.cmdkCommitMru",
       &AssChromeMessageHandler::HandleCmdkCommitMru},
  };
  for (const auto &b : kBindings) {
    web_ui()->RegisterMessageCallback(
        b.name, base::BindRepeating(b.fn, base::Unretained(this)));
  }
}

void AssChromeMessageHandler::OnJavascriptAllowed() { AttachObservers(); }
void AssChromeMessageHandler::OnJavascriptDisallowed() { DetachObservers(); }

void AssChromeMessageHandler::OnTabStripModelChanged(
    TabStripModel *model, const TabStripModelChange &,
    const TabStripSelectionChange &selection) {
  if (selection.active_tab_changed() && selection.new_contents && model) {
    const int ni = model->GetIndexOfWebContents(selection.new_contents);
    if (ni != TabStripModel::kNoTab && !model->IsTabPinned(ni)) {
      TouchTabSpaceActivity(selection.new_contents);
    }
  }
  SyncActiveTabSecurityObserver();
  if (IsSpaceSwitchBatchActive()) {
    ScheduleDeferredSpaceSwitchPush();
    return;
  }
  if (selection.active_tab_changed()) {
    PushStateUpdate();
  } else {
    ScheduleCoalescedStatePush();
  }
}

void AssChromeMessageHandler::OnTabChangedAt(tabs::TabInterface *,
                                             TabChangeType change_type) {
  if (change_type == TabChangeType::kLoadingOnly) {
    ScheduleCoalescedStatePush();
    return;
  }
  ScheduleCoalescedStatePush();
}

void AssChromeMessageHandler::OnTabPinnedStateChanged(tabs::TabInterface *,
                                                      int) {
  PushStateUpdate();
}

void AssChromeMessageHandler::OnSplitTabChanged(const SplitTabChange &change) {
  if (change.type == SplitTabChange::Type::kAdded && browser_ &&
      browser_->GetTabStripModel() && browser_->GetProfile() &&
      !browser_->GetProfile()->IsOffTheRecord()) {
    if (const auto *added = change.GetAddedChange()) {
      TabStripModel *model = browser_->GetTabStripModel();
      content::WebContents *active_wc = model->GetActiveWebContents();
      PrefService *prefs = browser_->GetProfile()->GetPrefs();
      std::string target_space =
          prefs ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
                : "personal";
      if (active_wc) {
        target_space = GetOrAssignTabSpace(active_wc, target_space);
      }
      for (const auto &[tab_iface, _idx] : added->tabs()) {
        if (tab_iface && tab_iface->GetContents()) {
          SetTabSpace(tab_iface->GetContents(), target_space);
        }
      }
    }
  }
  PushStateUpdate();
}

void AssChromeMessageHandler::OnTabStripModelDestroyed(
    TabStripModel *tab_strip_model) {
  if (observed_tab_strip_ == tab_strip_model) {
    observed_tab_strip_->RemoveObserver(this);
    observed_tab_strip_ = nullptr;
  }
  active_tab_observer_.reset();
  browser_ = nullptr;
}

void AssChromeMessageHandler::OnThemeChanged() { PushThemeUpdate(); }
void AssChromeMessageHandler::OnAgentAccessChanged(bool) { PushStateUpdate(); }
void AssChromeMessageHandler::OnAgentTabsChanged() { PushStateUpdate(); }
void AssChromeMessageHandler::OnPendingApprovalChanged() {
  RefreshApprovalArming();
  PushStateUpdate();
}

void AssChromeMessageHandler::OnShieldBlockedChanged() {
  ScheduleCoalescedStatePush();
}

void AssChromeMessageHandler::OnManagerGoingDown(
    content::DownloadManager *manager) {
  download_notifier_.reset();
}

void AssChromeMessageHandler::OnDownloadCreated(content::DownloadManager *,
                                                download::DownloadItem *) {
  PushStateUpdate();
}

void AssChromeMessageHandler::OnDownloadUpdated(content::DownloadManager *,
                                                download::DownloadItem *item) {
  if (item && item->GetState() != download::DownloadItem::IN_PROGRESS) {
    PushStateUpdate();
  } else {
    ScheduleCoalescedStatePush();
  }
}

void AssChromeMessageHandler::OnDownloadOpened(content::DownloadManager *,
                                               download::DownloadItem *) {
  ScheduleCoalescedStatePush();
}

void AssChromeMessageHandler::OnDownloadRemoved(content::DownloadManager *,
                                                download::DownloadItem *) {
  PushStateUpdate();
}

void AssChromeMessageHandler::ScheduleRecentDownloadFileAudit(
    Profile *profile) {
  if (!profile) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  if (!dm) {
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  const base::Time now = base::Time::Now();
  const base::Time cutoff = std::max(now.LocalMidnight(), now - base::Hours(24));
  content::DownloadManager::DownloadVector items;
  dm->GetAllDownloads(&items);
  for (download::DownloadItem *item : items) {
    if (!item || item->IsTransient() || item->GetFileExternallyRemoved() ||
        item->GetState() != download::DownloadItem::COMPLETE) {
      continue;
    }
    const base::Time ts =
        !item->GetEndTime().is_null() ? item->GetEndTime() : item->GetStartTime();
    if (!ts.is_null() && ts < cutoff) {
      continue;
    }
    if (IsDownloadDismissed(prefs, item)) {
      continue;
    }
    const base::FilePath path = item->GetTargetFilePath();
    if (path.empty()) {
      continue;
    }
    const std::string key = DownloadDismissKey(item);
    if (key.empty() || audited_download_keys_.contains(key)) {
      continue;
    }
    audited_download_keys_.insert(key);
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
        base::BindOnce([](base::FilePath p) { return !base::PathExists(p); },
                       path),
        base::BindOnce(
            [](base::WeakPtr<AssChromeMessageHandler> self,
               base::WeakPtr<Profile> prof_weak, std::string dl_key,
               bool missing) {
              if (!self || !missing) {
                return;
              }
              self->missing_download_keys_.insert(dl_key);
              if (prof_weak && prof_weak->GetPrefs()) {
                MarkDownloadDismissKey(prof_weak->GetPrefs(), dl_key);
              }
              self->PushStateUpdate();
            },
            weak_factory_.GetWeakPtr(), profile->GetWeakPtr(), key));
  }
}

BrowserWindowInterface *AssChromeMessageHandler::ResolveBrowser() {
  if (browser_) {
    return browser_;
  }
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  if (!wc) {
    return nullptr;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          wc->GetUserData(kChromeBindingUserDataKey));
      binding && binding->browser) {
    browser_ = binding->browser;
    return browser_;
  }
  return nullptr;
}

void AssChromeMessageHandler::AttachObservers() {
  DetachObservers();
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey))) {
      binding->push_state_cb =
          base::BindRepeating(&AssChromeMessageHandler::PushStateUpdate,
                              weak_factory_.GetWeakPtr());
      binding->toast_cb = base::BindRepeating(
          &AssChromeMessageHandler::FireToast, weak_factory_.GetWeakPtr());
      binding->wheel_phase_cb = base::BindRepeating(
          &AssChromeMessageHandler::FireWheelPhase, weak_factory_.GetWeakPtr());
      binding->mru_step_cb = base::BindRepeating(
          [](base::WeakPtr<AssChromeMessageHandler> self, bool backward) {
            if (self && self->IsJavascriptAllowed()) {
              self->FireWebUIListener(
                  "ass-mru-step", base::Value(backward ? "prev" : "next"));
            }
          },
          weak_factory_.GetWeakPtr());
      binding->mru_commit_cb = base::BindRepeating(
          [](base::WeakPtr<AssChromeMessageHandler> self) {
            if (self && self->IsJavascriptAllowed()) {
              self->FireWebUIListener("ass-mru-commit", base::Value(true));
            }
          },
          weak_factory_.GetWeakPtr());
    }
  }
  if (BrowserWindowInterface *b = ResolveBrowser()) {
    if (TabStripModel *model = b->GetTabStripModel()) {
      observed_tab_strip_ = model;
      observed_tab_strip_->AddObserver(this);
    }
    did_become_active_sub_ = b->RegisterDidBecomeActive(base::BindRepeating(
        &AssChromeMessageHandler::OnBrowserActivationChanged,
        weak_factory_.GetWeakPtr()));
    did_become_inactive_sub_ = b->RegisterDidBecomeInactive(base::BindRepeating(
        &AssChromeMessageHandler::OnBrowserActivationChanged,
        weak_factory_.GetWeakPtr()));
  }
  active_tab_observer_ = std::make_unique<ActiveTabSecurityObserver>(this);
  SyncActiveTabSecurityObserver();
  if (Profile *profile = Profile::FromWebUI(web_ui())) {
    if (ThemeService *ts = ThemeServiceFactory::GetForProfile(profile)) {
      theme_observation_.Observe(ts);
    }
    if (auto *agent =
            ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
      agent_observation_.Observe(agent);
    }
    if (AssShieldProfileStats *shield_stats =
            AssShieldProfileStats::GetOrCreateForProfile(profile)) {
      shield_stats_observation_.Observe(shield_stats);
    }
    if (content::DownloadManager *dm = profile->GetDownloadManager()) {
      download_notifier_ =
          std::make_unique<download::AllDownloadItemNotifier>(dm, this);
      ScheduleRecentDownloadFileAudit(profile);
    }
    if (!profile->IsOffTheRecord()) {
      SyncExtensionsForActiveProfile(profile);
      EnsureAutoArchiveScheduler(profile);
      if (auto *ext_reg = extensions::ExtensionRegistry::Get(profile)) {
        ext_registry_observation_.Observe(ext_reg);
      }
    }
    if (PrefService *prefs = profile->GetPrefs()) {
      pref_registrar_.Init(prefs);
      auto push_theme =
          base::BindRepeating(&AssChromeMessageHandler::PushThemeUpdate,
                              weak_factory_.GetWeakPtr());
      for (const char *key :
           {kPrefThemeInk, kPrefThemeGround, kPrefThemeArtInk, kPrefThemeButton,
            kPrefPrivateThemeInk, kPrefPrivateThemeGround,
            kPrefPrivateThemeArtInk, kPrefPrivateThemeButton, kPrefThemePattern,
            kPrefThemeShape, kPrefThemeDensity, kPrefThemeRadius}) {
        pref_registrar_.Add(key, push_theme);
      }
      auto push_space_and_theme =
          base::BindRepeating(&AssChromeMessageHandler::PushSpaceThemeAndState,
                              weak_factory_.GetWeakPtr());
      pref_registrar_.Add(kPrefActiveSpace, push_space_and_theme);
      pref_registrar_.Add(kPrefSpacesJson, push_space_and_theme);
      StartBlendCallback chrome_blend_cb;
      if (web_ui() && web_ui()->GetWebContents() &&
          web_ui()->GetWebContents()->GetVisibleURL().query().find("overlay=1") ==
              std::string::npos) {
        chrome_blend_cb = base::BindRepeating(
            [](base::WeakPtr<AssChromeMessageHandler> self,
               const base::DictValue &blend) {
              if (self && self->IsJavascriptAllowed()) {
                self->FireWebUIListener("ass-theme-blend",
                                        base::Value(blend.Clone()));
              }
            },
            weak_factory_.GetWeakPtr());
      }
      RegisterLiveWebUIListener(
          this, profile, std::move(chrome_blend_cb), base::RepeatingClosure(),
          base::BindRepeating(&AssChromeMessageHandler::PushStateUpdate,
                              weak_factory_.GetWeakPtr()),
          base::BindRepeating(&AssChromeMessageHandler::PushThemeUpdate,
                              weak_factory_.GetWeakPtr()));
      auto push_state =
          base::BindRepeating(&AssChromeMessageHandler::PushStateUpdate,
                              weak_factory_.GetWeakPtr());
      auto push_state_and_arm = base::BindRepeating(
          [](base::WeakPtr<AssChromeMessageHandler> self) {
            if (!self) {
              return;
            }
            self->RefreshApprovalArming();
            self->PushStateUpdate();
          },
          weak_factory_.GetWeakPtr());
      pref_registrar_.Add(kPrefProfilesJson, push_state);
      pref_registrar_.Add(kPrefProfileExtensionsJson, push_state);
      pref_registrar_.Add(kPrefSidebarCollapsed, push_state_and_arm);
      pref_registrar_.Add(kPrefTabsLayout, push_state_and_arm);
      pref_registrar_.Add(kPrefTabsCompactHover, push_state);
      pref_registrar_.Add(kPrefTabsSidebarSide, push_state);
      pref_registrar_.Add(kPrefTabsSwipeSensitivity, push_state);
      pref_registrar_.Add(kPrefPrivacyShieldLevel, push_state);
      pref_registrar_.Add(kPrefPrivacyStripTracking, push_state);
      pref_registrar_.Add(kPrefPrivacyShieldAllowlist, push_state);
      if (prefs->FindPreference(kPrefThemeSpaceGlass)) {
        pref_registrar_.Add(kPrefThemeSpaceGlass, push_state);
      }
      pref_registrar_.Add(kPrefPerfRamInspector, push_state);
      pref_registrar_.Add(kPrefArchivedTabs, push_state);
      pref_registrar_.Add(kPrefAirTrafficRules, push_state);
      pref_registrar_.Add(kPrefTabsAutoArchive, push_state);
      pref_registrar_.Add(kPrefTabsCtrlTabMru, push_state);
      pref_registrar_.Add(kPrefBrowsingPipAuto, push_state);
      pref_registrar_.Add(kPrefGeneralDownloadDragAutoclear, push_state);
      pref_registrar_.Add(kPrefDismissedDownloads, push_state);
      pref_registrar_.Add(kPrefAirTrafficDefaultTarget, push_state);
      pref_registrar_.Add(kPrefExtensionsAllowMv2, push_state);
      if (prefs->FindPreference(extensions::pref_names::kPinnedExtensions)) {
        pref_registrar_.Add(extensions::pref_names::kPinnedExtensions,
                            push_state);
      }
    }
  }
  RefreshApprovalArming();
}

void AssChromeMessageHandler::DetachObservers() {
  UnregisterLiveWebUIListener(this);
  coalesced_push_timer_.Stop();
  space_switch_push_pending_ = false;
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey))) {
      binding->push_state_cb.Reset();
      binding->toast_cb.Reset();
      binding->wheel_phase_cb.Reset();
      binding->mru_step_cb.Reset();
      binding->mru_commit_cb.Reset();
    }
  }
  query_tracker_.TryCancelAll();
  active_tab_observer_.reset();
  if (observed_tab_strip_) {
    observed_tab_strip_->RemoveObserver(this);
    observed_tab_strip_ = nullptr;
  }
  theme_observation_.Reset();
  agent_observation_.Reset();
  shield_stats_observation_.Reset();
  ext_registry_observation_.Reset();
  download_notifier_.reset();
  audited_download_keys_.clear();
  missing_download_keys_.clear();
  did_become_active_sub_ = base::CallbackListSubscription();
  did_become_inactive_sub_ = base::CallbackListSubscription();
  pref_registrar_.RemoveAll();
  browser_ = nullptr;
}

bool AssChromeMessageHandler::IsApprovalSurfaceVisible() {
  if (!browser_ || !browser_->IsActive()) {
    return false;
  }
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  if (!wc || wc->GetVisibility() != content::Visibility::VISIBLE) {
    return false;
  }
  if (Profile *profile = Profile::FromWebUI(web_ui());
      profile && profile->GetPrefs()) {
    PrefService *prefs = profile->GetPrefs();
    const std::string layout = prefs->GetString(kPrefTabsLayout);
    const bool sidebar_collapsed = prefs->GetBoolean(kPrefSidebarCollapsed);
    // In sidebar mode (default), approval card is hidden while sidebar is collapsed.
    if ((layout.empty() || layout == "sidebar") && sidebar_collapsed) {
      return false;
    }
  }
  return true;
}

void AssChromeMessageHandler::OnBrowserActivationChanged(
    BrowserWindowInterface *) {
  RefreshApprovalArming();
}

void AssChromeMessageHandler::FireWheelPhase(const base::DictValue &dict) {
  if (IsJavascriptAllowed()) {
    FireWebUIListener("ass-wheel-phase", dict);
  }
}

void AssChromeMessageHandler::RefreshApprovalArming() {
  Profile *profile = Profile::FromWebUI(web_ui());
  auto *agent = profile
                    ? ass_agent::AssAgentServiceFactory::GetForProfile(profile)
                    : nullptr;
  uint64_t next_id = 0;
  uint64_t next_handoff_id = 0;
  uint64_t next_action_id = 0;
  if (agent) {
    for (const auto &conn : agent->ListConnections()) {
      if (conn.pending_approval) {
        next_id = conn.agent_id;
        break;
      }
    }
    if (auto handoff = agent->GetPendingHandoff()) {
      next_handoff_id = handoff->handoff_id;
    }
    if (auto action = agent->GetPendingAction()) {
      next_action_id = action->action_id;
    }
  }
  const bool surface_visible = IsApprovalSurfaceVisible();
  if (next_id == 0) {
    pending_agent_id_ = 0;
    approval_armed_at_ = base::TimeTicks();
  } else if (!surface_visible) {
    pending_agent_id_ = next_id;
    approval_armed_at_ = base::TimeTicks();
  } else if (next_id != pending_agent_id_ || approval_armed_at_.is_null()) {
    pending_agent_id_ = next_id;
    approval_armed_at_ = base::TimeTicks::Now();
  }
  // Only arm the handoff dead-time once the handoff card is actually visible
  // on an active window (never while masked, inactive, or collapsed).
  if (next_id != 0 || next_handoff_id == 0) {
    pending_handoff_id_ = 0;
    handoff_armed_at_ = base::TimeTicks();
  } else if (!surface_visible) {
    pending_handoff_id_ = next_handoff_id;
    handoff_armed_at_ = base::TimeTicks();
  } else if (next_handoff_id != pending_handoff_id_ ||
             handoff_armed_at_.is_null()) {
    pending_handoff_id_ = next_handoff_id;
    handoff_armed_at_ = base::TimeTicks::Now();
  }
  // Only arm the consequential action dead-time once it is actually visible.
  if (next_id != 0 || next_handoff_id != 0 || next_action_id == 0) {
    pending_action_id_ = 0;
    action_armed_at_ = base::TimeTicks();
  } else if (!surface_visible) {
    pending_action_id_ = next_action_id;
    action_armed_at_ = base::TimeTicks();
  } else if (next_action_id != pending_action_id_ ||
             action_armed_at_.is_null()) {
    pending_action_id_ = next_action_id;
    action_armed_at_ = base::TimeTicks::Now();
  }
}

void AssChromeMessageHandler::ScheduleCoalescedStatePush() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  if (!coalesced_push_timer_.IsRunning()) {
    coalesced_push_timer_.Start(
        FROM_HERE, kCoalescedPushDelay,
        base::BindOnce(&AssChromeMessageHandler::PushStateUpdate,
                       weak_factory_.GetWeakPtr()));
  }
}

void AssChromeMessageHandler::ScheduleDeferredSpaceSwitchPush() {
  if (!IsJavascriptAllowed() || space_switch_push_pending_) {
    return;
  }
  space_switch_push_pending_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssChromeMessageHandler::FlushDeferredSpaceSwitchPush,
                     weak_factory_.GetWeakPtr()));
}

void AssChromeMessageHandler::FlushDeferredSpaceSwitchPush() {
  if (!space_switch_push_pending_) {
    return;
  }
  space_switch_push_pending_ = false;
  PushStateUpdate();
}

void AssChromeMessageHandler::SyncActiveTabSecurityObserver() {
  if (!active_tab_observer_) {
    return;
  }
  content::WebContents *active =
      observed_tab_strip_ ? observed_tab_strip_->GetActiveWebContents()
                          : nullptr;
  active_tab_observer_->Watch(active);
}

void AssChromeMessageHandler::OnActiveTabSecurityChanged() {
  ScheduleCoalescedStatePush();
}

int AssChromeMessageHandler::LookupProcessRssMb(content::WebContents *wc,
                                                bool force_refresh) {
#if BUILDFLAG(IS_MAC)
  if (!wc || wc->WasDiscarded()) {
    return 0;
  }
  content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame();
  content::RenderProcessHost *rph = rfh ? rfh->GetProcess() : nullptr;
  base::ProcessHandle ph = rph ? rph->GetProcess().Handle() : 0;
  if (ph <= 0) {
    return 0;
  }
  const int pid = static_cast<int>(ph);
  const base::TimeTicks now = base::TimeTicks::Now();
  const bool cache_fresh =
      !rss_cache_time_.is_null() && (now - rss_cache_time_) < kRssCacheTtl;
  if (!force_refresh && cache_fresh) {
    auto it = rss_cache_mb_.find(pid);
    if (it != rss_cache_mb_.end()) {
      return it->second;
    }
  }
  if (!cache_fresh) {
    rss_cache_mb_.clear();
    rss_cache_time_ = now;
  }
  struct proc_taskinfo ti{};
  int mb = 0;
  if (proc_pidinfo(ph, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) ==
      static_cast<int>(sizeof(ti))) {
    mb = static_cast<int>(ti.pti_resident_size / (1024 * 1024));
  }
  rss_cache_mb_[pid] = mb;
  return mb;
#else
  return 0;
#endif
}

base::DictValue AssChromeMessageHandler::BuildChromeState() {
  coalesced_push_timer_.Stop();
  space_switch_push_pending_ = false;
  base::DictValue state;
  Profile *profile = Profile::FromWebUI(web_ui());
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  BrowserWindowInterface *b = ResolveBrowser();
  TabStripModel *model = b ? b->GetTabStripModel() : nullptr;
  const bool is_private = profile && profile->IsOffTheRecord();
  const bool ram_inspector =
      prefs ? prefs->GetBoolean(kPrefPerfRamInspector) : true;

  state.Set("isPrivate", is_private);
  state.Set("isFullscreen",
            b && b->GetWindow() && b->GetWindow()->IsFullscreen());
  state.Set("ramInspector", ram_inspector);
  state.Set("spaceGlass",
            prefs && prefs->FindPreference(kPrefThemeSpaceGlass) &&
                prefs->GetBoolean(kPrefThemeSpaceGlass));
  state.Set("isCompactHover",
            prefs ? prefs->GetBoolean(kPrefTabsCompactHover) : false);
  std::string tab_layout =
      prefs ? prefs->GetString(kPrefTabsLayout) : "sidebar";
  const bool collapsed = prefs && prefs->GetBoolean(kPrefSidebarCollapsed);
  std::string chrome_mode =
      tab_layout == "top" ? "top" : (collapsed ? "collapsed" : "sidebar");
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && !binding->chrome_mode_override.empty()) {
      chrome_mode = binding->chrome_mode_override;
    }
  }
  state.Set("chromeMode", chrome_mode);
  std::string sidebar_side =
      prefs ? prefs->GetString(kPrefTabsSidebarSide) : "left";
  state.Set("sidebarSide", sidebar_side == "right" ? "right" : "left");
  const double swipe_sens =
      prefs && prefs->FindPreference(kPrefTabsSwipeSensitivity)
          ? std::clamp(prefs->GetDouble(kPrefTabsSwipeSensitivity), 0.45, 1.50)
          : 0.72;
  state.Set("swipeSensitivity", swipe_sens);

  bool can_back = false;
  bool can_forward = false;
  bool is_loading = false;
  bool is_insecure = false;
  base::DictValue tls_info;
  std::string addr_display;
  std::string addr_edit;
  std::string active_ass_host;

  if (model) {
    if (content::WebContents *active = model->GetActiveWebContents()) {
      can_back = active->GetController().CanGoBack();
      can_forward = active->GetController().CanGoForward();
      is_loading = active->IsLoading();

      GURL url = active->GetVisibleURL();
      const bool is_start =
          (url.SchemeIs("chrome") &&
           (url.host() == "newtab" || url.host() == kChromeStartHost)) ||
          (url.SchemeIs(kAssScheme) && url.host() == kStartHost);
      auto matches_host = [&](const char *chrome_h, const char *ass_h) {
        return (url.SchemeIs("chrome") && url.host() == chrome_h) ||
               (url.SchemeIs(kAssScheme) && url.host() == ass_h);
      };

      if (is_start) {
        active_ass_host = "start";
      } else if (matches_host(kChromeWelcomeHost, kWelcomeHost)) {
        active_ass_host = "welcome";
        addr_display = "ass://welcome";
        addr_edit = "ass://welcome";
      } else if (matches_host(kChromeAboutHost, kAboutHost)) {
        active_ass_host = "about";
        addr_display = "ass://about";
        addr_edit = "ass://about";
      } else if (matches_host(kChromeSettingsHost, kSettingsHost)) {
        active_ass_host = "settings";
        addr_display = "ass://settings";
        addr_edit = "ass://settings";
      } else if (matches_host(kChromeThemeHost, kThemeHost)) {
        active_ass_host = "theme";
        addr_display = "ass://theme";
        addr_edit = "ass://theme";
      } else if (matches_host(kChromeAgentsHost, kAgentsHost)) {
        active_ass_host = "agents";
        addr_display = "ass://agents";
        addr_edit = "ass://agents";
      } else if (matches_host(kChromeExtensionsHost, kExtensionsHost)) {
        active_ass_host = "extensions";
        addr_display = "ass://extensions";
        addr_edit = "ass://extensions";
      } else if (matches_host(kChromeLibraryHost, kLibraryHost)) {
        active_ass_host = "library";
        addr_display = "ass://library";
        addr_edit = "ass://library";
      } else if (url.is_valid() && !url.is_empty()) {
        addr_edit = url.spec();
        if (url.SchemeIs("http")) {
          is_insecure = true;
          addr_display =
              "Not secure · " +
              base::UTF16ToUTF8(url_formatter::FormatUrlForSecurityDisplay(
                  url, url_formatter::SchemeDisplay::OMIT_HTTP_AND_HTTPS));
          tls_info.Set("scheme", "http");
          tls_info.Set("state", "insecure");
          tls_info.Set("summary", "Not secure");
          tls_info.Set("reason", "Unencrypted HTTP");
          tls_info.Set("protocol", "HTTP");
          tls_info.Set("cipher", "");
          tls_info.Set("keyExchange", "None (unencrypted HTTP)");
          tls_info.Set("keyExchangeTier", "none");
          tls_info.Set("identity", "Unverified");
          tls_info.Set("identityTier", "none");
        } else if (url.SchemeIsCryptographic()) {
          content::NavigationEntry *entry =
              active->GetController().GetVisibleEntry();
          InspectHttpsSslState(entry, &is_insecure, &tls_info);
          const std::string formatted =
              base::UTF16ToUTF8(url_formatter::FormatUrlForSecurityDisplay(
                  url, url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC));
          addr_display = is_insecure ? ("Not secure · " + formatted) : formatted;
        } else {
          if (url.SchemeIs("data")) {
            is_insecure = true;
          }
          tls_info.Set("scheme", url.scheme());
          addr_display =
              base::UTF16ToUTF8(url_formatter::FormatUrlForSecurityDisplay(
                  url, url_formatter::SchemeDisplay::SHOW));
        }
      }
    }
  }

  state.Set("canGoBack", can_back);
  state.Set("canGoForward", can_forward);
  state.Set("isLoading", is_loading);
  state.Set("isInsecure", is_insecure);
  state.Set("tls", std::move(tls_info));
  state.Set("addressDisplay", addr_display);
  state.Set("addressEdit", addr_edit);
  state.Set("activeAssHost", active_ass_host);

  std::string active_space = "private";
  std::string active_profile_id = "personal";
  if (is_private) {
    // Private windows are completely decoupled from Spaces & Profiles.
    state.Set("spaces", base::ListValue());
    state.Set("profiles", base::ListValue());
    state.Set("activeSpaceId", "private");
  } else {
    base::ListValue spaces = LoadSpacesListWithDraft(prefs);
    const bool sys_dark =
        ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
        ui::NativeTheme::PreferredColorScheme::kDark;
    const bool include_start_photos =
        web_ui() && web_ui()->GetWebContents() &&
        web_ui()->GetWebContents()->GetVisibleURL().host() ==
            kChromePopoverHost;
    std::string base_ink = sys_dark ? "#ffffff" : "#000000";
    std::string base_ground = sys_dark ? "#000000" : "#ffffff";
    if (prefs && prefs->FindPreference(kPrefThemeInk) &&
        prefs->FindPreference(kPrefThemeGround)) {
      const std::string ink_str = prefs->GetString(kPrefThemeInk);
      const std::string ground_str = prefs->GetString(kPrefThemeGround);
      auto ink = AssWebUIController::ParseHexColor(ink_str);
      auto ground = AssWebUIController::ParseHexColor(ground_str);
      if (ink && ground &&
          AssWebUIController::ContrastRatio(*ink, *ground) >= kContrastFloor) {
        base_ink = base::ToLowerASCII(ink_str);
        base_ground = base::ToLowerASCII(ground_str);
      }
    }
    active_space = prefs ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
                         : "personal";
    if (!HasSpaceId(spaces, active_space)) {
      active_space = "personal";
    }
    auto *ext_reg = (profile && !is_private)
                        ? extensions::ExtensionRegistry::Get(profile)
                        : nullptr;
    const extensions::ExtensionSet installed_exts =
        ext_reg ? ext_reg->GenerateInstalledExtensionsSet()
                : extensions::ExtensionSet();
    if (profile && !is_private && prefs) {
      EnsureProfileExtensionsMigrated(profile);
    }
    std::map<std::string, base::ListValue> pinned_exts_by_profile;
    auto build_pinned_for_profile =
        [&](const std::string &pid) -> const base::ListValue & {
      auto it = pinned_exts_by_profile.find(pid);
      if (it != pinned_exts_by_profile.end()) {
        return it->second;
      }
      base::ListValue list;
      if (profile && !is_private && prefs && ext_reg) {
        const std::set<std::string> owned_ids =
            GetProfileExtensionIds(profile, pid);
        const std::set<std::string> disabled_ids =
            GetProfileDisabledExtensionIds(profile, pid);
        const std::vector<std::string> pinned_ids =
            GetProfilePinnedExtensionIds(profile, pid);
        for (const auto &ext_id : pinned_ids) {
          if (!owned_ids.contains(ext_id) || disabled_ids.contains(ext_id)) {
            continue;
          }
          const extensions::Extension *ext = installed_exts.GetByID(ext_id);
          if (!ext ||
              extensions::Manifest::IsComponentLocation(ext->location())) {
            continue;
          }
          base::DictValue ext_item;
          ext_item.Set("id", ext->id());
          ext_item.Set("name", SanitizeChromeText(ext->name(), 48));
          std::string sn =
              ext->short_name().empty() ? ext->name() : ext->short_name();
          ext_item.Set("shortName", SanitizeChromeText(sn, 20));
          ext_item.Set("iconUrl", BestExtensionIconUrl(ext, 32));
          list.Append(std::move(ext_item));
          if (list.size() >= 8) {
            break;
          }
        }
      }
      return pinned_exts_by_profile.emplace(pid, std::move(list)).first->second;
    };
    for (base::Value &item : spaces) {
      base::DictValue *sp = item.GetIfDict();
      const std::string *sid = sp ? sp->FindString("id") : nullptr;
      if (!sp || !sid) {
        continue;
      }
      std::string sp_profile_id = "personal";
      if (const std::string *prof = sp->FindString("profileLabel");
          prof && !prof->empty()) {
        std::string pid = NormalizeProfileId(*prof);
        if (!pid.empty()) {
          sp_profile_id = std::move(pid);
        }
      }
      if (*sid == active_space) {
        active_profile_id = sp_profile_id;
      }
      sp->Set("pinnedExtensions",
              build_pinned_for_profile(sp_profile_id).Clone());
      std::string sp_ink = base_ink;
      std::string sp_ground = base_ground;
      std::string sp_art_ink;
      std::string sp_button;
      if (prefs &&
          ResolveThemeColorsForSpace(prefs, *sid, &sp_ink, &sp_ground,
                                     /*is_off_the_record=*/false, &sp_art_ink,
                                     &sp_button)) {
        // Resolved via shared Space/Global theme resolver.
      }
      sp->Set("ink", sp_ink);
      sp->Set("ground", sp_ground);
      if (!sp_art_ink.empty()) {
        sp->Set("artInk", sp_art_ink);
      }
      if (!sp_button.empty()) {
        sp->Set("button", sp_button);
      }
      base::DictValue *art = sp->FindDict("startArt");
      if (!art) {
        base::DictValue def_art;
        def_art.Set("style", "mark");
        def_art.Set("motion", "gentle");
        sp->Set("startArt", std::move(def_art));
        art = sp->FindDict("startArt");
      }
      if (art) {
        const bool has_photo = art->FindString("imageDataUrl") != nullptr;
        art->Set("hasPhoto", has_photo);
        if (!include_start_photos) {
          art->Remove("imageDataUrl");
        }
      }
    }
    state.Set("spaces", std::move(spaces));
    state.Set("profiles", LoadProfilesList(prefs));
    state.Set("activeSpaceId", active_space);
  }
  state.Set("shieldLevel",
            prefs ? prefs->GetString(kPrefPrivacyShieldLevel) : "standard");
  state.Set("shieldRuleCount", static_cast<int>(ass_perf_shield_rule_count()));
  const AssShieldProfileStats *shield_stats =
      AssShieldProfileStats::FromProfile(profile);
  state.Set("shieldTotalBlockedCount",
            shield_stats ? shield_stats->total_blocked() : 0);
  content::WebContents *active_shield_wc =
      (b && b->GetTabStripModel())
          ? b->GetTabStripModel()->GetActiveWebContents()
          : nullptr;
  state.Set("shieldBlockedCount",
            AssShieldTabStats::GetBlockedCount(active_shield_wc));

  auto *agent_service =
      profile ? ass_agent::AssAgentServiceFactory::GetForProfile(profile)
              : nullptr;

  base::ListValue tabs_list;
  int total_ram_mb = 0;
  std::set<int> counted_pids;
  std::unordered_map<std::string, base::DictValue> awake_pins_by_id;
  if (model) {
    const int active_index = model->active_index();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const bool is_pinned = model->IsTabPinned(i);
      const std::string tab_space =
          is_private ? "private" : GetOrAssignTabSpace(wc, active_space);
      base::DictValue tab;
      tab.Set("index", i);
      tab.Set("spaceId", tab_space);
      const GURL &u = wc->GetVisibleURL();
      const bool is_blank_start = !is_pinned && IsAssBlankStartUrl(u);
      std::string title =
          SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
      if (title.empty()) {
        title = u.has_host() ? SanitizeChromeText(u.host(), 120) : "New tab";
      }
      tab.Set("title", title);
      tab.Set("url", u.is_valid() ? SanitizeChromeText(u.spec(), 256) : "");
      tab.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96) : "");
      tab.Set("pinned", is_pinned);
      tab.Set("isBlankStart", is_blank_start);
      tab.Set("active", i == active_index);
      tab.Set("isLoading", wc->IsLoading());
      tab.Set("isAudible", wc->IsCurrentlyAudible());
      tab.Set("isMuted", wc->IsAudioMuted());
      tab.Set("isDiscarded", wc->WasDiscarded());
      tab.Set("shieldBlockedCount", AssShieldTabStats::GetBlockedCount(wc));

      int tab_ram_mb = 0;
      if (ram_inspector && !wc->WasDiscarded()) {
        tab_ram_mb = LookupProcessRssMb(wc, /*force_refresh=*/false);
        if (tab_ram_mb > 0 && !is_blank_start) {
          if (content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame()) {
            if (content::RenderProcessHost *rph = rfh->GetProcess()) {
              int pid = static_cast<int>(rph->GetProcess().Handle());
              if (counted_pids.insert(pid).second) {
                total_ram_mb += tab_ram_mb;
              }
            }
          }
        }
      }
      tab.Set("ramMb", tab_ram_mb);

      bool fav_hi_res = false;
      std::string fav = EncodeFaviconDataUrl(wc, &fav_hi_res);
      const std::string fav2 = BuildFavicon2Url(profile, u);
      if (!fav.empty()) {
        if (fav_hi_res || fav2.empty()) {
          tab.Set("favicon", fav);
        } else {
          // Only 1x (16px) was realized on the live driver; let
          // chrome://favicon2 serve the crisp 32px@2x icon first and keep the
          // 1x bitmap as fallback.
          tab.Set("faviconFallback", fav);
        }
      }
      if (!fav2.empty()) {
        tab.Set("favicon2", fav2);
      }

      if (std::optional<split_tabs::SplitTabId> split_id =
              model->GetSplitForTab(i)) {
        tab.Set("splitId", split_id->ToString());
        if (split_tabs::SplitTabData *sdata = model->GetSplitData(*split_id)) {
          tabs::TabInterface *tab_iface = model->GetTabAtIndex(i);
          auto split_tabs = sdata->ListTabs();
          int pos = 0;
          for (size_t k = 0; k < split_tabs.size(); ++k) {
            if (split_tabs[k] == tab_iface) {
              pos = static_cast<int>(k);
              break;
            }
          }
          tab.Set("splitIndex", pos);
          tab.Set("splitRatio", sdata->visual_data()->split_ratio());
          tab.Set("splitLayout", sdata->visual_data()->split_layout() ==
                                         split_tabs::SplitTabLayout::kStacked
                                     ? "stacked"
                                     : "side_by_side");
        }
      }

      const bool is_agent = ass_agent::AssAgentService::IsAgentTab(wc);
      const bool is_shared = ass_agent::AssAgentService::IsSharedTab(wc);
      if (is_agent || is_shared) {
        if (auto agent_tab_id = ass_agent::AssAgentService::GetTabId(wc)) {
          tab.Set("agentTabId", static_cast<int>(*agent_tab_id));
        }
      }
      tab.Set("isAgent", is_agent);
      tab.Set("isShared", is_shared);

      if (!is_private && is_pinned && prefs) {
        std::string pin_id = GetTabPinId(wc);
        if (pin_id.empty()) {
          pin_id = UpsertPinnedItemForWebContents(prefs, wc, tab_space, fav);
        } else if (!(prefs->FindPreference(kPrefTabsPinnedResetOnClose) &&
                     prefs->GetBoolean(kPrefTabsPinnedResetOnClose))) {
          SyncPinnedItemMetadata(prefs, wc, tab_space, fav);
        }
        tab.Set("pinId", pin_id);
        tab.Set("dormant", false);
        awake_pins_by_id.emplace(pin_id, std::move(tab));
        continue;
      }

      tabs_list.Append(std::move(tab));
    }
  }
  if (!is_private && prefs) {
    for (const base::Value &entry : LoadPinnedItems(prefs)) {
      const base::DictValue *d = entry.GetIfDict();
      const std::string *pin_id = d ? d->FindString("id") : nullptr;
      if (!pin_id || pin_id->empty()) {
        continue;
      }
      if (auto it = awake_pins_by_id.find(*pin_id);
          it != awake_pins_by_id.end()) {
        tabs_list.Append(std::move(it->second));
        awake_pins_by_id.erase(it);
        continue;
      }
      const std::string *raw_url = d->FindString("url");
      const std::string *raw_title = d->FindString("title");
      const std::string *raw_space = d->FindString("spaceId");
      GURL parsed_url = raw_url ? GURL(*raw_url) : GURL();
      base::DictValue dormant;
      dormant.Set("index", -1);
      dormant.Set("pinId", *pin_id);
      dormant.Set("dormant", true);
      dormant.Set("pinned", true);
      dormant.Set("active", false);
      dormant.Set("isBlankStart", false);
      dormant.Set("isLoading", false);
      dormant.Set("isAudible", false);
      dormant.Set("isMuted", false);
      dormant.Set("isDiscarded", true);
      dormant.Set("ramMb", 0);
      dormant.Set("isAgent", false);
      dormant.Set("isShared", false);
      dormant.Set("spaceId",
                  NormalizeSpaceId(raw_space ? *raw_space : "personal"));
      dormant.Set("url", raw_url ? *raw_url : "");
      dormant.Set("host", parsed_url.has_host()
                              ? SanitizeChromeText(parsed_url.host(), 96)
                              : "");
      dormant.Set("title", raw_title && !raw_title->empty()
                               ? *raw_title
                               : (parsed_url.has_host() ? parsed_url.host()
                                                        : "Pinned tab"));
      if (const std::string *fav = d->FindString("favicon");
          fav && !fav->empty()) {
        dormant.Set("favicon", *fav);
      }
      const std::string fav2 = BuildFavicon2Url(profile, parsed_url);
      if (!fav2.empty()) {
        dormant.Set("favicon2", fav2);
      }
      tabs_list.Append(std::move(dormant));
    }
    for (auto &[pid, orphan_pin] : awake_pins_by_id) {
      tabs_list.Append(std::move(orphan_pin));
    }
  }
  const bool hide_cmdk_tabs =
      web_ui() && web_ui()->GetWebContents() &&
      web_ui()->GetWebContents()->GetVisibleURL().host() == kChromeCmdkHost &&
      prefs && prefs->FindPreference(kPrefOmniboxOpenTabs) &&
      !prefs->GetBoolean(kPrefOmniboxOpenTabs);
  state.Set("tabs", hide_cmdk_tabs ? base::ListValue() : std::move(tabs_list));
  state.Set("totalRamMb", total_ram_mb);
  state.Set("pinTree",
            (!is_private && prefs) ? LoadPinnedTree(prefs) : base::ListValue());
  state.Set("archivedTabs",
            (!is_private && prefs) ? LoadArchivedTabs(prefs)
                                   : base::ListValue());
  state.Set("mruTabs", BuildMruTabsForBrowser(b));
  state.Set("allowMv2Extensions",
            !is_private && prefs && prefs->GetBoolean(kPrefExtensionsAllowMv2));

  base::ListValue pinned_exts;
  base::ListValue all_exts;
  if (profile && !is_private && profile->GetPrefs()) {
    EnsureProfileExtensionsMigrated(profile);
    const std::set<std::string> owned_ids =
        GetProfileExtensionIds(profile, active_profile_id);
    const std::set<std::string> disabled_ids =
        GetProfileDisabledExtensionIds(profile, active_profile_id);
    const std::vector<std::string> pinned_ids =
        GetProfilePinnedExtensionIds(profile, active_profile_id);
    auto *ext_reg = extensions::ExtensionRegistry::Get(profile);
    std::set<std::string> pinned_set(pinned_ids.begin(), pinned_ids.end());
    if (ext_reg) {
      const extensions::ExtensionSet installed =
          ext_reg->GenerateInstalledExtensionsSet();
      for (const auto &ext_id : pinned_ids) {
        if (!owned_ids.contains(ext_id) || disabled_ids.contains(ext_id)) {
          continue;
        }
        const extensions::Extension *ext = installed.GetByID(ext_id);
        if (!ext ||
            extensions::Manifest::IsComponentLocation(ext->location())) {
          continue;
        }
        base::DictValue item;
        item.Set("id", ext->id());
        item.Set("name", SanitizeChromeText(ext->name(), 48));
        std::string sn =
            ext->short_name().empty() ? ext->name() : ext->short_name();
        item.Set("shortName", SanitizeChromeText(sn, 20));
        item.Set("iconUrl", BestExtensionIconUrl(ext, 32));
        pinned_exts.Append(std::move(item));
        if (pinned_exts.size() >= 8) {
          break;
        }
      }
      for (const auto &ext_id : owned_ids) {
        if (disabled_ids.contains(ext_id)) {
          continue;
        }
        const extensions::Extension *ext = installed.GetByID(ext_id);
        if (!ext ||
            extensions::Manifest::IsComponentLocation(ext->location())) {
          continue;
        }
        base::DictValue item;
        item.Set("id", ext->id());
        item.Set("name", SanitizeChromeText(ext->name(), 48));
        std::string sn =
            ext->short_name().empty() ? ext->name() : ext->short_name();
        item.Set("shortName", SanitizeChromeText(sn, 20));
        item.Set("pinned", pinned_set.contains(ext->id()));
        item.Set("iconUrl", BestExtensionIconUrl(ext, 32));
        all_exts.Append(std::move(item));
        if (all_exts.size() >= 16) {
          break;
        }
      }
    }
  }
  state.Set("pinnedExtensions", std::move(pinned_exts));
  state.Set("extensions", std::move(all_exts));

  base::DictValue site_perms;
  if (profile && b && b->GetTabStripModel()) {
    if (content::WebContents *active_wc =
            b->GetTabStripModel()->GetActiveWebContents()) {
      const GURL active_u = active_wc->GetVisibleURL();
      if (active_u.is_valid() && active_u.SchemeIsHTTPOrHTTPS()) {
        site_perms.Set("host", SanitizeChromeText(active_u.host(), 96));
        site_perms.Set("origin", url::Origin::Create(active_u).Serialize());
        if (HostContentSettingsMap *hcsm =
                HostContentSettingsMapFactory::GetForProfile(profile)) {
          auto fmt_perm = [&](ContentSettingsType type) -> std::string {
            const ContentSetting s =
                hcsm->GetContentSetting(active_u, active_u, type);
            if (s == CONTENT_SETTING_ALLOW)
              return "allow";
            if (s == CONTENT_SETTING_BLOCK)
              return "block";
            return "ask";
          };
          site_perms.Set("camera",
                         fmt_perm(ContentSettingsType::MEDIASTREAM_CAMERA));
          site_perms.Set("mic", fmt_perm(ContentSettingsType::MEDIASTREAM_MIC));
          site_perms.Set("location",
                         fmt_perm(ContentSettingsType::GEOLOCATION));
          site_perms.Set("notifications",
                         fmt_perm(ContentSettingsType::NOTIFICATIONS));
          site_perms.Set("popups", fmt_perm(ContentSettingsType::POPUPS));
        }
        bool site_allowlisted = false;
        if (prefs) {
          std::string allow_lines;
          for (const base::Value &entry :
               prefs->GetList(kPrefPrivacyShieldAllowlist)) {
            if (const std::string *h = entry.GetIfString(); h && !h->empty()) {
              if (!allow_lines.empty()) {
                allow_lines.push_back('\n');
              }
              allow_lines.append(*h);
            }
          }
          const std::string active_host(active_u.host());
          if (!allow_lines.empty() && !active_host.empty()) {
            site_allowlisted = ass_perf_shield_is_allowlisted(
                active_host.data(), active_host.size(), allow_lines.data(),
                allow_lines.size());
          }
        }
        site_perms.Set("shieldAllowlisted", site_allowlisted);
      }
    }
  }
  state.Set("sitePermissions", std::move(site_perms));

  base::Value dl_val;
  if (profile) {
    if (content::DownloadManager *dm = profile->GetDownloadManager()) {
      const base::Time now = base::Time::Now();
      const base::Time cutoff =
          std::max(now.LocalMidnight(), now - base::Hours(24));
      content::DownloadManager::DownloadVector items;
      dm->GetAllDownloads(&items);
      download::DownloadItem *latest = nullptr;
      for (download::DownloadItem *item : items) {
        if (!item || item->IsTransient() ||
            item->GetFileExternallyRemoved()) {
          continue;
        }
        if (item->GetId() == dismissed_download_id_ ||
            IsDownloadDismissed(prefs, item) ||
            missing_download_keys_.contains(DownloadDismissKey(item))) {
          continue;
        }
        const auto st = item->GetState();
        if (st != download::DownloadItem::COMPLETE &&
            st != download::DownloadItem::IN_PROGRESS) {
          continue;
        }
        if (st == download::DownloadItem::COMPLETE) {
          const base::Time ts = !item->GetEndTime().is_null()
                                    ? item->GetEndTime()
                                    : item->GetStartTime();
          if (!ts.is_null() && ts < cutoff) {
            continue;
          }
        }
        if (!latest || item->GetStartTime() > latest->GetStartTime()) {
          latest = item;
        }
      }
      if (latest) {
        const double recv = static_cast<double>(latest->GetReceivedBytes());
        const double total = static_cast<double>(latest->GetTotalBytes());
        base::DictValue dl;
        dl.Set("id", static_cast<int>(latest->GetId()));
        dl.Set("guid", latest->GetGuid());
        dl.Set("filename",
               SanitizeChromeText(
                   latest->GetFileNameToReportUser().BaseName().AsUTF8Unsafe(),
                   80));
        dl.Set("bytes", total > 0 ? total : recv);
        dl.Set("receivedBytes", recv);
        dl.Set("totalBytes", total);
        dl.Set("inProgress",
               latest->GetState() == download::DownloadItem::IN_PROGRESS);
        dl.Set("url", latest->GetURL().is_valid()
                          ? SanitizeChromeText(latest->GetURL().spec(), 320)
                          : std::string());
        dl.Set("referrer",
               latest->GetReferrerUrl().is_valid()
                   ? SanitizeChromeText(latest->GetReferrerUrl().spec(), 320)
                   : std::string());
        dl.Set("canShowInFolder", latest->CanShowInFolder());
        dl.Set("fileExternallyRemoved", latest->GetFileExternallyRemoved());
        dl.Set("mimeType", SanitizeChromeText(latest->GetMimeType(), 64));
        dl_val = base::Value(std::move(dl));
      }
    }
  }
  state.Set("recentDownload", std::move(dl_val));

  // Expose `agentEnabled` so tab context menus ("Share Tab with Agent") know
  // whether local agent access is turned on.
  state.Set("agentEnabled", agent_service && agent_service->IsEnabled());

  // Monochrome Whisper Bar metadata when viewing an agent tab OR while an
  // approved agent is actively working in background tabs.
  base::Value active_agent_tab;
  content::WebContents *banner_wc =
      (b && b->GetTabStripModel())
          ? b->GetTabStripModel()->GetActiveWebContents()
          : nullptr;
  if (agent_service) {
    if (auto banner = agent_service->GetActiveAgentBannerInfo(banner_wc)) {
      base::DictValue ab;
      ab.Set("agentId", base::NumberToString(banner->agent_id));
      ab.Set("tabId", static_cast<int>(banner->tab_id));
      ab.Set("clientName", SanitizeChromeText(banner->client_name, 48));
      ab.Set("liveAction", SanitizeChromeText(banner->live_action, 72));
      ab.Set("paused", banner->paused);
      ab.Set("isBackground", banner->is_background);
      ab.Set("activeTabCount", static_cast<int>(banner->active_tab_count));
      active_agent_tab = base::Value(std::move(ab));
    }
  }
  state.Set("activeAgentTab", std::move(active_agent_tab));

  bool has_pending = false;
  if (agent_service) {
    for (const auto &pending : agent_service->ListConnections()) {
      if (!pending.pending_approval) {
        continue;
      }
      base::DictValue p;
      p.Set("kind", "connection");
      p.Set("agentId", base::NumberToString(pending.agent_id));
      p.Set("clientName", SanitizeChromeText(pending.client_name, 64));
      std::string peer = SanitizeChromeText(pending.peer_program, 64);
      if (pending.peer_pid > 0) {
        peer += " · PID " + base::NumberToString(pending.peer_pid);
      }
      p.Set("peerSummary", peer);
      state.Set("pendingApproval", std::move(p));
      has_pending = true;
      break;
    }
    if (!has_pending) {
      if (auto handoff = agent_service->GetPendingHandoff()) {
        base::DictValue p;
        p.Set("kind", "handoff");
        p.Set("handoffId", base::NumberToString(handoff->handoff_id));
        p.Set("agentId", base::NumberToString(handoff->agent_id));
        p.Set("clientName", SanitizeChromeText(handoff->client_name, 64));
        p.Set("fromSpace", SanitizeChromeText(handoff->from_space, 24));
        p.Set("toSpace", SanitizeChromeText(handoff->to_space, 24));
        p.Set("fromPrivateSpace", handoff->from_private_space);
        std::string origins_summary =
            handoff->from_space + " → " + handoff->to_space;
        base::ListValue origins_list;
        for (const std::string &o : handoff->origins) {
          origins_list.Append(o);
          origins_summary += "\n" + o;
        }
        p.Set("origins", std::move(origins_list));
        // Never truncate handoff origins — all 1..4 origins are displayed in full.
        p.Set("peerSummary", origins_summary);
        state.Set("pendingApproval", std::move(p));
        has_pending = true;
      }
    }
    if (!has_pending) {
      if (auto action = agent_service->GetPendingAction()) {
        base::DictValue p;
        p.Set("kind", "action");
        p.Set("actionId", base::NumberToString(action->action_id));
        p.Set("agentId", base::NumberToString(action->agent_id));
        p.Set("clientName", SanitizeChromeText(action->client_name, 64));
        p.Set("reason", SanitizeChromeText(action->reason, 64));
        // Place host FIRST so it can never be ellipsised on long action labels.
        std::string peer_line =
            action->host.empty()
                ? action->summary
                : (action->host + " · " + action->summary);
        p.Set("peerSummary", SanitizeChromeText(peer_line, 160));
        state.Set("pendingApproval", std::move(p));
        has_pending = true;
      }
    }
  }
  if (!has_pending) {
    state.Set("pendingApproval", base::Value());
  }
  if (!is_private && profile) {
    if (std::optional<StartupRestorePrompt> prompt =
            GetPendingRestorePrompt(profile)) {
      base::DictValue rp;
      rp.Set("tabCount", prompt->tab_count);
      rp.Set("spaceCount", prompt->space_count);
      state.Set("restorePrompt", std::move(rp));
    } else {
      state.Set("restorePrompt", base::Value());
    }
  } else {
    state.Set("restorePrompt", base::Value());
  }
  return state;
}

void AssChromeMessageHandler::PushThemeUpdate() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  FireWebUIListener("ass-theme-changed",
                    base::Value(AssThemeConfig::FromProfile(profile).ToDict()));
}

void AssChromeMessageHandler::PushStateUpdate() {
  if (!IsJavascriptAllowed()) {
    return;
  }
  FireWebUIListener("ass-chrome-state", base::Value(BuildChromeState()));
}

void AssChromeMessageHandler::PushSpaceThemeAndState() {
  if (Profile *profile = Profile::FromWebUI(web_ui())) {
    AssWebUIController::SyncThemeService(profile,
                                         AssThemeConfig::FromProfile(profile));
  } else {
    PushThemeUpdate();
  }
  if (IsSpaceSwitchBatchActive()) {
    ScheduleDeferredSpaceSwitchPush();
    return;
  }
  PushStateUpdate();
}

void AssChromeMessageHandler::FireToast(const std::string &msg) {
  (void)msg;
}

void AssChromeMessageHandler::HandleGetTheme(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  ResolveJavascriptCallback(
      args[0],
      base::Value(
          AssThemeConfig::FromProfile(Profile::FromWebUI(web_ui())).ToDict()));
}

void AssChromeMessageHandler::HandleGetState(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  ResolveJavascriptCallback(args[0], base::Value(BuildChromeState()));
}

void AssChromeMessageHandler::HandleGetMainMenu(const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
#if BUILDFLAG(IS_MAC)
  BrowserWindowInterface *b = ResolveBrowser();
  gfx::NativeWindow win = b && b->GetWindow()
                              ? b->GetWindow()->GetNativeWindow()
                              : gfx::NativeWindow();
  ResolveJavascriptCallback(args[0], base::Value(SnapshotMacMainMenu(win)));
#else
  ResolveJavascriptCallback(args[0], base::Value(base::ListValue()));
#endif
}

void AssChromeMessageHandler::HandleNavigate(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw = args[0].GetDict().FindString("input");
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(false);
  if (!raw) {
    return;
  }
  Profile *profile = b->GetProfile();
  GURL target = ResolveNavigationUrl(*raw, profile);
  if (!target.is_valid()) {
    return;
  }
  const bool is_private = profile && profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && profile && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";
  std::string target_space = active_space;
  TabStripModel *model = b->GetTabStripModel();
  content::WebContents *cur_wc =
      (!is_private && !new_tab && model && model->active_index() >= 0)
          ? model->GetActiveWebContents()
          : nullptr;
  if (!is_private && target.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ResolveAirTrafficSpace(profile, target);
        atc_space && !atc_space->empty() && *atc_space != active_space &&
        (!cur_wc || GetTabAtcLastRoutedUrl(cur_wc) != target.spec())) {
      target_space = *atc_space;
    }
  }
  const bool switch_space = target_space != active_space;
  if (!is_private && !new_tab && model && model->active_index() >= 0) {
    content::WebContents *moved = MoveOrAssignTabToSpace(
        b, model->active_index(), target_space, &target, switch_space);
    if (moved && switch_space) {
      SetTabAtcLastRoutedUrl(moved, target.spec());
    }
    return;
  }

  NavigateParams params(b, target, ui::PAGE_TRANSITION_TYPED);
  params.disposition = new_tab ? WindowOpenDisposition::kNewForegroundTab
                               : WindowOpenDisposition::kCurrentTab;
  Navigate(&params);
  if (!is_private && model && model->GetActiveWebContents()) {
    if (switch_space) {
      if (content::WebContents *moved = MoveOrAssignTabToSpace(
              b, model->active_index(), target_space, nullptr,
              /*switch_space=*/true)) {
        SetTabAtcLastRoutedUrl(moved, target.spec());
      }
    } else {
      SetTabSpace(model->GetActiveWebContents(), active_space);
    }
  }
}

void AssChromeMessageHandler::HandleNav(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *action = args[0].GetDict().FindString("action");
  if (!action) {
    return;
  }
  if (*action == "back") {
    chrome::ExecuteCommand(b, IDC_BACK);
  } else if (*action == "forward") {
    chrome::ExecuteCommand(b, IDC_FORWARD);
  } else if (*action == "reload") {
    content::WebContents *active =
        b->GetTabStripModel() ? b->GetTabStripModel()->GetActiveWebContents()
                              : nullptr;
    if (active && active->IsLoading()) {
      chrome::ExecuteCommand(b, IDC_STOP);
    } else {
      chrome::ExecuteCommand(b, IDC_RELOAD);
    }
  }
}

void AssChromeMessageHandler::HandleActivateTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0 || *idx >= b->GetTabStripModel()->count()) {
    return;
  }
  if (content::WebContents *wc = b->GetTabStripModel()->GetWebContentsAt(*idx);
      wc && b->GetProfile() && !b->GetProfile()->IsOffTheRecord()) {
    const std::string tab_space = GetOrAssignTabSpace(wc, "personal");
    if (b->GetProfile()->GetPrefs() &&
        NormalizeSpaceId(b->GetProfile()->GetPrefs()->GetString(
            kPrefActiveSpace)) != tab_space) {
      b->GetProfile()->GetPrefs()->SetString(kPrefActiveSpace, tab_space);
    }
  }
  b->GetTabStripModel()->ActivateTabAt(*idx);
}

void AssChromeMessageHandler::HandleCloseTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return;
  }
  Profile *profile = b->GetProfile();
  const bool is_private = profile && profile->IsOffTheRecord();
  if (is_private) {
    content::WebContents *closing_wc = model->GetWebContentsAt(*idx);
    if (model->count() <= 1 && closing_wc) {
      if (IsAssBlankStartUrl(closing_wc->GetVisibleURL()) &&
          !closing_wc->GetController().CanGoBack()) {
        return;
      }
      NavigateParams params(b, GURL("chrome://newtab/"),
                            ui::PAGE_TRANSITION_TYPED);
      params.disposition = WindowOpenDisposition::kNewForegroundTab;
      Navigate(&params);
      const int updated_idx = model->GetIndexOfWebContents(closing_wc);
      if (updated_idx != TabStripModel::kNoTab) {
        model->CloseWebContentsAt(updated_idx,
                                  TabCloseTypes::CLOSE_USER_GESTURE);
      }
      return;
    }
    model->CloseWebContentsAt(*idx, TabCloseTypes::CLOSE_USER_GESTURE);
    return;
  }

  content::WebContents *closing_wc = model->GetWebContentsAt(*idx);
  const std::string active_space =
      (profile && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";
  int remaining_in_space = 0;
  for (int i = 0; i < model->count(); ++i) {
    if (i == *idx || model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (wc && !IsAssBlankStartUrl(wc->GetVisibleURL()) &&
        GetOrAssignTabSpace(wc, active_space) == active_space) {
      ++remaining_in_space;
    }
  }
  if (model->IsTabPinned(*idx)) {
    // Unloading or closing a pinned tab closes its WebContents only, keeping it
    // dormant in `.pinned-grid` (`ass.tabs.pinned`) with zero renderer process.
    if (profile && profile->GetPrefs() && closing_wc) {
      const std::string sp = GetOrAssignTabSpace(closing_wc, active_space);
      if (GetTabPinId(closing_wc).empty()) {
        UpsertPinnedItemForWebContents(profile->GetPrefs(), closing_wc, sp,
                                       EncodeFaviconDataUrl(closing_wc));
      } else if (!(profile->GetPrefs()->FindPreference(
                       kPrefTabsPinnedResetOnClose) &&
                   profile->GetPrefs()->GetBoolean(
                       kPrefTabsPinnedResetOnClose))) {
        SyncPinnedItemMetadata(profile->GetPrefs(), closing_wc, sp,
                               EncodeFaviconDataUrl(closing_wc));
      }
    }
    if (model->count() <= 1 || remaining_in_space == 0) {
      int shared_start = FindSharedStartTab(model);
      if (shared_start >= 0 && shared_start != *idx) {
        SetTabSpace(model->GetWebContentsAt(shared_start), active_space);
        model->ActivateTabAt(shared_start);
      } else {
        NavigateParams params(b, GURL("chrome://newtab/"),
                              ui::PAGE_TRANSITION_TYPED);
        params.disposition = WindowOpenDisposition::kNewForegroundTab;
        Navigate(&params);
        if (content::WebContents *created = model->GetActiveWebContents()) {
          SetTabSpace(created, active_space);
        }
      }
      const int updated_idx = model->GetIndexOfWebContents(closing_wc);
      if (updated_idx != TabStripModel::kNoTab) {
        model->CloseWebContentsAt(updated_idx,
                                  TabCloseTypes::CLOSE_USER_GESTURE);
      }
      return;
    }
    model->CloseWebContentsAt(*idx, TabCloseTypes::CLOSE_USER_GESTURE);
    return;
  }

  if (remaining_in_space == 0 && !model->IsTabPinned(*idx) && closing_wc) {
    if (IsAssBlankStartUrl(closing_wc->GetVisibleURL()) &&
        !closing_wc->GetController().CanGoBack()) {
      return;
    }
    int shared_start = FindSharedStartTab(model);
    if (shared_start >= 0 && shared_start != *idx) {
      SetTabSpace(model->GetWebContentsAt(shared_start), active_space);
      model->ActivateTabAt(shared_start);
    } else {
      NavigateParams params(b, GURL("chrome://newtab/"),
                            ui::PAGE_TRANSITION_TYPED);
      params.disposition = WindowOpenDisposition::kNewForegroundTab;
      Navigate(&params);
      if (content::WebContents *created = model->GetActiveWebContents()) {
        SetTabSpace(created, active_space);
      }
    }
    const int updated_idx = model->GetIndexOfWebContents(closing_wc);
    if (updated_idx != TabStripModel::kNoTab) {
      model->CloseWebContentsAt(updated_idx, TabCloseTypes::CLOSE_USER_GESTURE);
    }
    return;
  }
  model->CloseWebContentsAt(*idx, TabCloseTypes::CLOSE_USER_GESTURE);
}

void AssChromeMessageHandler::HandleTogglePin(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  Profile *profile = b->GetProfile();
  const std::string *pin_id_arg = args[0].GetDict().FindString("id");
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (pin_id_arg && !pin_id_arg->empty() && profile &&
      !profile->IsOffTheRecord() && profile->GetPrefs()) {
    RemovePinnedItem(profile->GetPrefs(), *pin_id_arg);
    if (content::WebContents *wc =
            FindWebContentsForPinId(model, *pin_id_arg)) {
      SetTabPinId(wc, "");
      const int live_idx = model->GetIndexOfWebContents(wc);
      if (live_idx != TabStripModel::kNoTab && model->IsTabPinned(live_idx)) {
        model->SetTabPinned(live_idx, false);
      }
    }
    PushStateUpdate();
    return;
  }
  if (idx && ToggleTabPinnedAt(b, *idx)) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleNewTab(const base::ListValue &) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  const bool is_private = b->GetProfile() && b->GetProfile()->IsOffTheRecord();
  if (is_private) {
    NavigateParams params(b, GURL("chrome://newtab/"),
                          ui::PAGE_TRANSITION_TYPED);
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
    return;
  }
  const std::string active_space =
      (b->GetProfile() && b->GetProfile()->GetPrefs())
          ? NormalizeSpaceId(
                b->GetProfile()->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";
  if (TabStripModel *model = b->GetTabStripModel()) {
    int shared_start = FindSharedStartTab(model);
    if (shared_start >= 0) {
      SetTabSpace(model->GetWebContentsAt(shared_start), active_space);
      model->ActivateTabAt(shared_start);
      return;
    }
  }
  NavigateParams params(b, GURL("chrome://newtab/"), ui::PAGE_TRANSITION_TYPED);
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
  if (TabStripModel *model = b->GetTabStripModel()) {
    if (content::WebContents *created = model->GetActiveWebContents()) {
      SetTabSpace(created, active_space);
    }
  }
}

void AssChromeMessageHandler::HandleToggleSidebar(const base::ListValue &) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs()) {
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  if (prefs->GetString(kPrefTabsLayout) == "top") {
    prefs->SetString(kPrefTabsLayout, "sidebar");
    prefs->SetBoolean(kPrefSidebarCollapsed, false);
    return;
  }
  if (prefs->GetBoolean(kPrefTabsCompactHover)) {
    prefs->SetBoolean(kPrefTabsCompactHover, false);
    prefs->SetBoolean(kPrefSidebarCollapsed, false);
    return;
  }
  prefs->SetBoolean(kPrefSidebarCollapsed,
                    !prefs->GetBoolean(kPrefSidebarCollapsed));
}

void AssChromeMessageHandler::HandleSetLayout(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs() || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *layout = args[0].GetDict().FindString("layout");
  if (!layout || (*layout != "sidebar" && *layout != "top")) {
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  prefs->SetBoolean(kPrefTabsCompactHover, false);
  prefs->SetString(kPrefTabsLayout, *layout);
  if (*layout == "sidebar") {
    prefs->SetBoolean(kPrefSidebarCollapsed, false);
  }
}

void AssChromeMessageHandler::HandleOpenPage(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *page = args[0].GetDict().FindString("page");
  if (!page) {
    return;
  }
  std::string query;
  if (const std::string *q = args[0].GetDict().FindString("query")) {
    query = *q;
  }
  if (*page == "settings" || *page == "theme" || *page == "agents" ||
      *page == "extensions" || *page == "history" || *page == "downloads" ||
      *page == "library" || *page == "welcome" || *page == "about") {
    OpenOrFocusAssPage(b, *page, query);
  }
}

void AssChromeMessageHandler::HandleSelectSpace(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  BrowserWindowInterface *b = ResolveBrowser();
  if (b && id && b->GetProfile() && !b->GetProfile()->IsOffTheRecord()) {
    SwitchBrowserToSpace(b, *id);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleTakeOverTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> tab_id = args[0].GetDict().FindInt("tabId");
  if (tab_id && *tab_id > 0) {
    ass_agent::ChromiumAgentBridge bridge(b);
    bridge.TakeOverTab(static_cast<uint32_t>(*tab_id));
  }
}

void AssChromeMessageHandler::HandleShareTabWithAgent(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !b->GetTabStripModel() || !profile || profile->IsOffTheRecord()) {
    return;
  }
  auto *service = ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (!service || !service->IsEnabled()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  content::WebContents *wc = nullptr;
  uint64_t target_agent_id = 0;
  bool shared = true;
  if (!args.empty() && args[0].is_dict()) {
    const base::DictValue &d = args[0].GetDict();
    if (std::optional<int> idx = d.FindInt("index");
        idx && *idx >= 0 && *idx < model->count()) {
      wc = model->GetWebContentsAt(*idx);
    }
    if (std::optional<bool> sh = d.FindBool("shared")) {
      shared = *sh;
    }
    if (const std::string *aid_str = d.FindString("agentId")) {
      uint64_t parsed = 0;
      if (base::StringToUint64(*aid_str, &parsed)) {
        target_agent_id = parsed;
      }
    } else if (std::optional<int> aid_int = d.FindInt("agentId");
               aid_int && *aid_int > 0) {
      target_agent_id = static_cast<uint64_t>(*aid_int);
    }
  }
  if (!wc) {
    wc = model->GetActiveWebContents();
  }
  if (!wc) {
    return;
  }
  if (!shared) {
    service->UnshareTabWithAgent(wc);
    PushStateUpdate();
    return;
  }
  if (target_agent_id == 0) {
    // Prefer a sole active approved connection when present; otherwise allow
    // sharing across approved transient CLI / future MCP connections (`0`).
    uint64_t sole_approved = 0;
    size_t approved_count = 0;
    for (const auto &conn : service->ListConnections()) {
      if (conn.approved) {
        sole_approved = conn.agent_id;
        ++approved_count;
      }
    }
    if (approved_count == 1) {
      target_agent_id = sole_approved;
    }
  }
  if (service->ShareTabWithAgent(wc, target_agent_id) != 0) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleSetAgentPaused(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id_str = args[0].GetDict().FindString("agentId");
  std::optional<bool> paused = args[0].GetDict().FindBool("paused");
  uint64_t agent_id = 0;
  if (!id_str || !paused || !base::StringToUint64(*id_str, &agent_id) ||
      agent_id == 0) {
    return;
  }
  if (auto *agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent->SetAgentPaused(agent_id, *paused);
  }
}

void AssChromeMessageHandler::HandleStopAgent(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id_str = args[0].GetDict().FindString("agentId");
  uint64_t agent_id = 0;
  if (!id_str || !base::StringToUint64(*id_str, &agent_id) || agent_id == 0) {
    return;
  }
  if (auto *agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent->StopAgent(agent_id);
  }
}

void AssChromeMessageHandler::HandleDecideApproval(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  std::optional<bool> approve = d.FindBool("approve");
  if (!approve) {
    return;
  }
  const std::string *kind = d.FindString("kind");
  if (kind && *kind == "action") {
    const std::string *aid_str = d.FindString("actionId");
    uint64_t action_id = 0;
    if (!aid_str || !base::StringToUint64(*aid_str, &action_id) ||
        action_id == 0 || action_id != pending_action_id_) {
      return;
    }
    if (action_armed_at_.is_null() ||
        base::TimeTicks::Now() - action_armed_at_ < kApprovalDeadTime ||
        !b->IsActive()) {
      return;
    }
    if (auto *agent =
            ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
      if (*approve) {
        agent->ApproveAction(action_id);
      } else {
        agent->DenyAction(action_id);
      }
    }
    return;
  }
  if (kind && *kind == "handoff") {
    const std::string *hid_str = d.FindString("handoffId");
    uint64_t handoff_id = 0;
    if (!hid_str || !base::StringToUint64(*hid_str, &handoff_id) ||
        handoff_id == 0 || handoff_id != pending_handoff_id_) {
      return;
    }
    if (handoff_armed_at_.is_null() ||
        base::TimeTicks::Now() - handoff_armed_at_ < kApprovalDeadTime ||
        !b->IsActive()) {
      return;
    }
    if (auto *agent =
            ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
      if (*approve) {
        agent->ApproveHandoff(handoff_id);
      } else {
        agent->DenyHandoff(handoff_id);
      }
    }
    return;
  }
  const std::string *id_str = d.FindString("agentId");
  if (!id_str) {
    return;
  }
  uint64_t agent_id = 0;
  if (!base::StringToUint64(*id_str, &agent_id) || agent_id == 0 ||
      agent_id != pending_agent_id_) {
    return;
  }
  if (approval_armed_at_.is_null() ||
      base::TimeTicks::Now() - approval_armed_at_ < kApprovalDeadTime ||
      !b->IsActive()) {
    return;
  }
  if (auto *agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    if (*approve) {
      agent->ApproveConnection(agent_id);
    } else {
      agent->DenyConnection(agent_id);
    }
  }
}

void AssChromeMessageHandler::HandleOpenPopover(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  const std::string *kind = d.FindString("kind");
  if (!kind || kind->empty()) {
    return;
  }
  if (b->GetProfile() && b->GetProfile()->IsOffTheRecord() &&
      (*kind == "edit-space" || *kind == "new-space" || *kind == "space-edit" ||
       *kind == "space-new")) {
    return;
  }
  const std::string *param = d.FindString("param");
  const int anchor_x = d.FindInt("anchorX").value_or(240);
  const int anchor_y = d.FindInt("anchorY").value_or(120);
  if (auto it = PopoverCallbacks().find(b);
      it != PopoverCallbacks().end() && it->second) {
    it->second.Run(*kind, param ? *param : std::string(), anchor_x, anchor_y);
  }
}

void AssChromeMessageHandler::HandlePopoverClose(const base::ListValue &args) {
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  if (!wc) {
    return;
  }
  const bool dismiss_parent =
      !args.empty() && args[0].is_dict() &&
      args[0].GetDict().FindBool("dismissParent").value_or(false);
  if (dismiss_parent) {
    if (auto *dismiss_all = static_cast<PopoverDismissAllUserData *>(
            wc->GetUserData(kPopoverDismissAllUserDataKey));
        dismiss_all && dismiss_all->cb) {
      dismiss_all->cb.Run();
      return;
    }
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          wc->GetUserData(kChromeBindingUserDataKey));
      binding && binding->close_popover_cb) {
    binding->close_popover_cb.Run();
  }
}

void AssChromeMessageHandler::HandlePopoverResize(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  if (!wc) {
    return;
  }
  const int w =
      std::clamp(args[0].GetDict().FindInt("width").value_or(224), 160, 480);
  const int h =
      std::clamp(args[0].GetDict().FindInt("height").value_or(280), 48, 720);
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          wc->GetUserData(kChromeBindingUserDataKey));
      binding && binding->resize_popover_cb) {
    binding->resize_popover_cb.Run(w, h);
  }
}

void AssChromeMessageHandler::HandlePopoverOpenSiteMenu(
    const base::ListValue &args) {
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  if (!wc) {
    return;
  }
  auto *site_menu = static_cast<PopoverSiteMenuUserData *>(
      wc->GetUserData(kPopoverSiteMenuUserDataKey));
  if (!site_menu || !site_menu->cb) {
    return;
  }
  int rel_x = -1;
  int rel_y = -1;
  bool focus_first = false;
  if (!args.empty() && args[0].is_dict()) {
    const base::DictValue &d = args[0].GetDict();
    rel_x = d.FindInt("x").value_or(-1);
    rel_y = d.FindInt("y").value_or(-1);
    focus_first = d.FindBool("focusFirst").value_or(false);
  }
  bool can_clear_data = false;
  if (BrowserWindowInterface *b = ResolveBrowser();
      b && b->GetTabStripModel()) {
    if (content::WebContents *active =
            b->GetTabStripModel()->GetActiveWebContents()) {
      const GURL u = active->GetVisibleURL();
      can_clear_data = u.is_valid() && u.SchemeIsHTTPOrHTTPS() && u.has_host();
    }
  }
  site_menu->cb.Run(rel_x, rel_y, can_clear_data, focus_first);
}

void AssChromeMessageHandler::HandleCreateProfile(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  if (const std::string *raw_name = args[0].GetDict().FindString("name")) {
    AddProfileLabel(profile->GetPrefs(), *raw_name);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleToggleMuteTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0 || *idx >= b->GetTabStripModel()->count()) {
    return;
  }
  if (content::WebContents *wc =
          b->GetTabStripModel()->GetWebContentsAt(*idx)) {
    ToggleTabAudioMuted(wc);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleMoveTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> from = args[0].GetDict().FindInt("fromIndex");
  std::optional<int> to = args[0].GetDict().FindInt("toIndex");
  TabStripModel *model = b->GetTabStripModel();
  if (!from || !to || *from < 0 || *from >= model->count() || *to < 0 ||
      *to >= model->count() || *from == *to) {
    return;
  }
  if (model->IsTabPinned(*from) != model->IsTabPinned(*to)) {
    return;
  }
  model->MoveWebContentsAt(*from, *to, /*select_after_move=*/false);
}

void AssChromeMessageHandler::HandleCreateSpace(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  const std::string *raw_name = d.FindString("name");
  if (!raw_name) {
    return;
  }
  std::string name = SanitizeSpaceLabel(*raw_name, 24);
  if (name.empty()) {
    return;
  }
  base::ListValue spaces = LoadSpacesList(profile->GetPrefs());
  if (spaces.size() >= 12) {
    return;
  }
  std::string base_id = NormalizeSpaceId(name);
  if (base_id == kDraftSpaceId) {
    base_id = "space";
  }
  std::string id = base_id;
  int suffix = 2;
  while ((HasSpaceId(spaces, id) || id == kDraftSpaceId) && suffix < 100) {
    id = base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
  }
  if (HasSpaceId(spaces, id) || id == kDraftSpaceId) {
    return;
  }
  base::DictValue sp;
  sp.Set("id", id);
  sp.Set("name", name);
  const std::string *icon = d.FindString("icon");
  sp.Set("icon",
         icon && !icon->empty() ? SanitizeChromeText(*icon, 20) : "circle");
  const std::string *prof = d.FindString("profileLabel");
  std::string prof_label = prof ? SanitizeSpaceLabel(*prof, 24) : std::string();
  if (prof_label.empty()) {
    prof_label = "Personal";
  }
  sp.Set("profileLabel", prof_label);
  AddProfileLabel(profile->GetPrefs(), prof_label);
  const std::string *theme_id = d.FindString("themeId");
  const std::string tid = theme_id && !theme_id->empty()
                              ? SanitizeChromeText(*theme_id, 20)
                              : "inherit";
  sp.Set("themeId", tid);
  if (tid == "custom") {
    const std::string *ci = d.FindString("customInk");
    const std::string *cg = d.FindString("customGround");
    if (ci && cg) {
      auto ink = AssWebUIController::ParseHexColor(*ci);
      auto ground = AssWebUIController::ParseHexColor(*cg);
      if (ink && ground &&
          AssWebUIController::ContrastRatio(*ink, *ground) >= kContrastFloor) {
        sp.Set("customInk", base::ToLowerASCII(*ci));
        sp.Set("customGround", base::ToLowerASCII(*cg));
        if (const std::string *ca = d.FindString("customArtInk");
            ca && AssWebUIController::ParseHexColor(*ca)) {
          sp.Set("customArtInk", base::ToLowerASCII(*ca));
        }
        if (const std::string *cb = d.FindString("customButton");
            cb && AssWebUIController::ParseHexColor(*cb)) {
          sp.Set("customButton", base::ToLowerASCII(*cb));
        }
      }
    }
  }
  if (const base::DictValue *art = d.FindDict("startArt")) {
    sp.Set("startArt", SanitizeStartArtDict(*art));
  }
  sp.Set("allowAgents", d.FindBool("allowAgents").value_or(false));
  spaces.Append(std::move(sp));
  SaveSpacesList(profile->GetPrefs(), spaces);

  base::ListValue sel_args;
  base::DictValue sel;
  sel.Set("id", id);
  sel_args.Append(std::move(sel));
  HandleSelectSpace(sel_args);
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
}

void AssChromeMessageHandler::HandleUpdateSpace(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  const std::string *raw_id = d.FindString("id");
  const std::string *raw_name = d.FindString("name");
  if (!raw_id || !raw_name) {
    return;
  }
  std::string id = NormalizeSpaceId(*raw_id);
  if (id == kDraftSpaceId) {
    return;
  }
  std::string name = SanitizeSpaceLabel(*raw_name, 24);
  if (name.empty()) {
    return;
  }
  base::ListValue spaces = LoadSpacesList(profile->GetPrefs());
  std::string prev_prof;
  std::string next_prof;
  bool revoked_agents = false;
  bool updated = false;
  for (base::Value &v : spaces) {
    if (base::DictValue *sp = v.GetIfDict()) {
      if (const std::string *sid = sp->FindString("id"); sid && *sid == id) {
        const bool is_agent_space =
            (id == kAgentSpaceId) ||
            sp->FindBool("isAgentSpace").value_or(false);
        const bool is_agent_created =
            sp->FindBool("agentCreated").value_or(false);
        if (const std::string *p = sp->FindString("profileLabel")) {
          prev_prof = *p;
        }
        sp->Set("name", name);
        if (const std::string *icon = d.FindString("icon");
            icon && !icon->empty()) {
          sp->Set("icon", SanitizeChromeText(*icon, 20));
        }
        // Agent-created and system Agent Spaces stay strictly bound to their
        // isolated `ass-agent` StoragePartitions (never rebindable to user profiles).
        if (!is_agent_space && !is_agent_created) {
          if (const std::string *prof = d.FindString("profileLabel")) {
            std::string clean_prof = SanitizeSpaceLabel(*prof, 24);
            if (!clean_prof.empty()) {
              next_prof = clean_prof;
              sp->Set("profileLabel", next_prof);
              AddProfileLabel(profile->GetPrefs(), next_prof);
            }
          }
        }
        if (const std::string *tid = d.FindString("themeId");
            tid && !tid->empty()) {
          std::string clean_tid = SanitizeChromeText(*tid, 20);
          sp->Set("themeId", clean_tid);
          if (clean_tid == "custom") {
            const std::string *ci = d.FindString("customInk");
            const std::string *cg = d.FindString("customGround");
            if (ci && cg) {
              auto ink = AssWebUIController::ParseHexColor(*ci);
              auto ground = AssWebUIController::ParseHexColor(*cg);
              if (ink && ground &&
                  AssWebUIController::ContrastRatio(*ink, *ground) >=
                      kContrastFloor) {
                sp->Set("customInk", base::ToLowerASCII(*ci));
                sp->Set("customGround", base::ToLowerASCII(*cg));
                if (const std::string *ca = d.FindString("customArtInk");
                    ca && AssWebUIController::ParseHexColor(*ca)) {
                  sp->Set("customArtInk", base::ToLowerASCII(*ca));
                } else {
                  sp->Remove("customArtInk");
                }
                if (const std::string *cb = d.FindString("customButton");
                    cb && AssWebUIController::ParseHexColor(*cb)) {
                  sp->Set("customButton", base::ToLowerASCII(*cb));
                } else {
                  sp->Remove("customButton");
                }
              }
            }
          } else {
            sp->Remove("customInk");
            sp->Remove("customGround");
            sp->Remove("customArtInk");
            sp->Remove("customButton");
          }
        }
        if (const base::DictValue *art = d.FindDict("startArt")) {
          base::DictValue merged = art->Clone();
          if (!merged.Find("imageDataUrl")) {
            if (const base::DictValue *prev_art = sp->FindDict("startArt")) {
              if (const std::string *prev_photo =
                      prev_art->FindString("imageDataUrl")) {
                merged.Set("imageDataUrl", *prev_photo);
              }
            }
          }
          sp->Set("startArt", SanitizeStartArtDict(merged));
        }
        if (std::optional<bool> allow_agents = d.FindBool("allowAgents")) {
          const bool next_allow = is_agent_space ? true : *allow_agents;
          if (!next_allow && sp->FindBool("allowAgents").value_or(false)) {
            revoked_agents = true;
          }
          sp->Set("allowAgents", next_allow);
        }
        updated = true;
        break;
      }
    }
  }
  if (updated) {
    SaveSpacesList(profile->GetPrefs(), spaces);
    if (revoked_agents) {
      if (auto *agent_service =
              ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
        agent_service->RevokeTabsInSpace(id);
      }
    }
    if (!next_prof.empty() &&
        NormalizeProfileId(prev_prof) != NormalizeProfileId(next_prof)) {
      if (NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace)) ==
          id) {
        SyncExtensionsForActiveProfile(profile);
      }
      if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
        collection->ForEach([&](BrowserWindowInterface *b) {
          if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
              !b->GetTabStripModel()) {
            return true;
          }
          TabStripModel *model = b->GetTabStripModel();
          std::vector<content::WebContents *> space_wcs;
          for (int i = 0; i < model->count(); ++i) {
            content::WebContents *wc = model->GetWebContentsAt(i);
            if (wc && GetOrAssignTabSpace(wc, "personal") == id &&
                !IsAssBlankStartUrl(wc->GetVisibleURL())) {
              space_wcs.push_back(wc);
            }
          }
          for (content::WebContents *wc : space_wcs) {
            int idx = model->GetIndexOfWebContents(wc);
            if (idx != TabStripModel::kNoTab) {
              MoveOrAssignTabToSpace(b, idx, id, nullptr,
                                     /*switch_space=*/false);
            }
          }
          return true;
        });
      }
    }
    AssWebUIController::SyncThemeService(profile,
                                         AssThemeConfig::FromProfile(profile));
    NotifyStartPrefsChanged(profile);
    NotifySpacesChanged(profile);
    NotifyMacSpacesMenuChanged();
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleDeleteSpace(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *raw_id = args[0].GetDict().FindString("id");
  if (!raw_id) {
    return;
  }
  const std::string id = NormalizeSpaceId(*raw_id);
  if (id == "personal" || id == kDraftSpaceId) {
    return;
  }
  base::ListValue spaces = LoadSpacesList(profile->GetPrefs());
  base::ListValue kept;
  bool removed = false;
  for (base::Value &v : spaces) {
    if (base::DictValue *sp = v.GetIfDict()) {
      if (const std::string *sid = sp->FindString("id"); sid && *sid == id) {
        removed = true;
        continue;
      }
    }
    kept.Append(std::move(v));
  }
  if (!removed || kept.empty()) {
    return;
  }
  if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
    collection->ForEach([&](BrowserWindowInterface *b) {
      if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
          !b->GetTabStripModel()) {
        return true;
      }
      TabStripModel *model = b->GetTabStripModel();
      std::vector<content::WebContents *> space_wcs;
      for (int i = 0; i < model->count(); ++i) {
        content::WebContents *wc = model->GetWebContentsAt(i);
        if (wc && GetOrAssignTabSpace(wc, "personal") == id) {
          space_wcs.push_back(wc);
        }
      }
      for (content::WebContents *wc : space_wcs) {
        int idx = model->GetIndexOfWebContents(wc);
        if (idx != TabStripModel::kNoTab) {
          MoveOrAssignTabToSpace(b, idx, "personal", nullptr,
                                 /*switch_space=*/false);
        }
      }
      return true;
    });
  }
  {
    base::ListValue pin_tree = LoadPinnedTree(profile->GetPrefs());
    if (MigratePinnedTreeSpaceToPersonal(pin_tree, id)) {
      SavePinnedTree(profile->GetPrefs(), pin_tree);
    }
  }
  SaveSpacesList(profile->GetPrefs(), kept);
  if (NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace)) ==
      id) {
    profile->GetPrefs()->SetString(kPrefActiveSpace, "personal");
    if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
      collection->ForEach([&](BrowserWindowInterface *b) {
        if (b && b->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
          SwitchBrowserToSpace(b, "personal");
        }
        return true;
      });
    }
  }
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleCopyCleanUrl(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  content::WebContents *target = nullptr;
  if (!args.empty() && args[0].is_dict()) {
    if (std::optional<int> idx = args[0].GetDict().FindInt("index");
        idx && *idx >= 0 && *idx < model->count()) {
      target = model->GetWebContentsAt(*idx);
    }
  }
  if (!target) {
    target = model->GetActiveWebContents();
  }
  if (!target || !target->GetVisibleURL().is_valid() ||
      target->GetVisibleURL().is_empty()) {
    return;
  }
  ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
  writer.WriteText(
      base::UTF8ToUTF16(CleanTrackingUrl(target->GetVisibleURL())));
}

void AssChromeMessageHandler::HandleCopyForAi(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  content::WebContents *target = nullptr;
  if (!args.empty() && args[0].is_dict()) {
    if (std::optional<int> idx = args[0].GetDict().FindInt("index");
        idx && *idx >= 0 && *idx < model->count()) {
      target = model->GetWebContentsAt(*idx);
    }
  }
  if (!target) {
    target = model->GetActiveWebContents();
  }
  content::RenderFrameHost *rfh = target ? target->GetPrimaryMainFrame() : nullptr;
  const GURL committed = rfh ? rfh->GetLastCommittedURL() : GURL();
  if (!target || !committed.is_valid() || committed.is_empty()) {
    return;
  }
  const std::string title =
      SanitizeChromeText(base::UTF16ToUTF8(target->GetTitle()), 160);
  const std::string clean = CleanTrackingUrl(committed);
  const std::string header =
      (title.empty() ? "" : ("# " + title + "\n")) + "Source: " + clean;
  if (!rfh || !committed.SchemeIsHTTPOrHTTPS()) {
    const std::string fallback =
        title.empty() ? clean : ("[" + title + "](" + clean + ")");
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(base::UTF8ToUTF16(fallback));
    return;
  }
  // Distill visible page content into clean Markdown inside Chrome's isolated
  // world (skipping scripts, styles, and hidden DOM nodes even inside <code>/<pre>).
  static constexpr char16_t kDistillMarkdownJs[] =
      u"(() => {"
      u" const root = document.querySelector('main, article, [role=\"main\"]') || document.body;"
      u" if (!root) return '';"
      u" const skip = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','TEMPLATE','IFRAME','OBJECT','EMBED','NAV','ASIDE']);"
      u" const out = []; let len = 0; const cap = 48000;"
      u" const push = (s) => { if (!s || len >= cap) return; out.push(s); len += s.length; };"
      u" const isHidden = (el) => {"
      u"   if (skip.has(el.tagName) || el.hidden || el.getAttribute('aria-hidden') === 'true') return true;"
      u"   const cs = window.getComputedStyle ? window.getComputedStyle(el) : null;"
      u"   return Boolean(cs && (cs.display === 'none' || cs.visibility === 'hidden' || parseFloat(cs.opacity || '1') === 0));"
      u" };"
      u" const visibleText = (el, preserveWs) => {"
      u"   const parts = []; let nlen = 0;"
      u"   const rec = (node) => {"
      u"     if (!node || nlen >= cap) return;"
      u"     if (node.nodeType === 3) { const s = preserveWs ? node.nodeValue : node.nodeValue.replace(/\\s+/g,' '); if (s) { parts.push(s); nlen += s.length; } return; }"
      u"     if (node.nodeType !== 1 || isHidden(node)) return;"
      u"     for (const c of node.childNodes) rec(c);"
      u"   };"
      u"   for (const c of el.childNodes) rec(c);"
      u"   return parts.join('').trim();"
      u" };"
      u" const walk = (n) => {"
      u"   if (!n || len >= cap) return;"
      u"   if (n.nodeType === 3) { const t = n.nodeValue.replace(/\\s+/g,' '); if (t.trim()) push(t); return; }"
      u"   if (n.nodeType !== 1 || isHidden(n)) return;"
      u"   const tag = n.tagName;"
      u"   if (/^H[1-6]$/.test(tag)) { push('\\n' + '#'.repeat(Number(tag[1])) + ' '); for (const c of n.childNodes) walk(c); push('\\n\\n'); return; }"
      u"   if (tag === 'PRE') { const code = visibleText(n, true); if (code) push('\\n```\\n' + code + '\\n```\\n\\n'); return; }"
      u"   if (tag === 'CODE') { const t = visibleText(n, false); if (t) push('`' + t + '`'); return; }"
      u"   if (tag === 'LI') { push('\\n- '); for (const c of n.childNodes) walk(c); return; }"
      u"   if (tag === 'BLOCKQUOTE') { push('\\n> '); for (const c of n.childNodes) walk(c); push('\\n\\n'); return; }"
      u"   if (tag === 'A' && n.href && /^https?:/i.test(n.href)) { const l = visibleText(n, false); if (l) { push('[' + l + '](' + n.href + ')'); return; } }"
      u"   const block = /^(P|DIV|SECTION|ARTICLE|HEADER|FOOTER|UL|OL|TR|TABLE)$/.test(tag);"
      u"   if (block) push('\\n');"
      u"   for (const c of n.childNodes) walk(c);"
      u"   if (block) push('\\n');"
      u" };"
      u" walk(root);"
      u" return out.join('').replace(/[ \\t]+\\n/g,'\\n').replace(/\\n{3,}/g,'\\n\\n').trim();"
      u"})()";
  rfh->ExecuteJavaScriptInIsolatedWorld(
      kDistillMarkdownJs,
      base::BindOnce(
          [](base::WeakPtr<AssChromeMessageHandler> self, std::string hdr,
             base::Value result) {
            std::string body = result.is_string() ? result.GetString() : "";
            std::string payload = body.empty() ? hdr : (hdr + "\n\n" + body);
            // Strip zero-width, bidi-override, and Unicode Tag prompt-injection chars.
            uint8_t *clean_ptr = nullptr;
            size_t clean_len = 0;
            if (ass_agent_strip_invisible(payload.data(), payload.size(),
                                          &clean_ptr, &clean_len) == 0 &&
                clean_ptr) {
              payload.assign(reinterpret_cast<const char *>(clean_ptr),
                             clean_len);
              ass_agent_bytes_free(clean_ptr, clean_len);
            }
            ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
            writer.WriteText(base::UTF8ToUTF16(payload));
            (void)self;
          },
          weak_factory_.GetWeakPtr(), header),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void AssChromeMessageHandler::HandleFindInPage(const base::ListValue &) {
  if (BrowserWindowInterface *b = ResolveBrowser()) {
    chrome::ExecuteCommand(b, IDC_FIND);
  }
}

void AssChromeMessageHandler::HandleSetShieldLevel(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs() || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *level = args[0].GetDict().FindString("level");
  if (level && IsSupportedShieldLevel(*level)) {
    profile->GetPrefs()->SetString(kPrefPrivacyShieldLevel, *level);
  }
}

void AssChromeMessageHandler::HandleClearSpaceTabs(const base::ListValue &) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !b->GetTabStripModel() || !profile) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  const bool is_private = profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "private";
  const int active_index = model->active_index();
  for (int i = model->count() - 1; i >= 0; --i) {
    if (i == active_index || model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (!wc || IsAssBlankStartUrl(wc->GetVisibleURL())) {
      continue;
    }
    if (is_private || GetOrAssignTabSpace(wc, active_space) == active_space) {
      model->CloseWebContentsAt(i, TabCloseTypes::CLOSE_USER_GESTURE);
    }
  }
}

void AssChromeMessageHandler::HandleBookmarkPage(const base::ListValue &) {
  if (BrowserWindowInterface *b = ResolveBrowser()) {
    chrome::ExecuteCommand(b, IDC_BOOKMARK_THIS_TAB);
  }
}

void AssChromeMessageHandler::HandleOpenExtensions(const base::ListValue &) {
  if (BrowserWindowInterface *b = ResolveBrowser()) {
    FlushPendingExtensionSync(b->GetProfile());
    OpenOrFocusAssPage(b, "extensions");
  }
}

void AssChromeMessageHandler::HandleOpenWebStore(const base::ListValue &) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  NavigateParams params(b, GURL("https://chromewebstore.google.com/"),
                        ui::PAGE_TRANSITION_LINK);
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
}

void AssChromeMessageHandler::HandleOpenExtension(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *ext_id = args[0].GetDict().FindString("id");
  if (!ext_id || ext_id->empty()) {
    return;
  }
  FlushPendingExtensionSync(b->GetProfile() ? b->GetProfile() : profile);
  const int rel_x = args[0].GetDict().FindInt("x").value_or(-1);
  const int rel_y = args[0].GetDict().FindInt("y").value_or(-1);
  // Dismiss Site Controls popover cleanly before opening the extension popup.
  if (auto *wc = web_ui()->GetWebContents()) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && binding->close_popover_cb) {
      binding->close_popover_cb.Run();
    }
  }
  if (auto it = OpenExtensionCallbacks().find(b);
      it != OpenExtensionCallbacks().end() && it->second) {
    it->second.Run(*ext_id, rel_x, rel_y);
    return;
  }
  auto *reg = extensions::ExtensionRegistry::Get(profile);
  const extensions::Extension *ext =
      reg ? reg->enabled_extensions().GetByID(*ext_id) : nullptr;
  if (ext) {
    const GURL &opts = extensions::OptionsPageInfo::GetOptionsPage(ext);
    if (opts.is_valid()) {
      NavigateParams params(b, opts, ui::PAGE_TRANSITION_LINK);
      params.disposition = WindowOpenDisposition::kNewForegroundTab;
      Navigate(&params);
      return;
    }
  }
  OpenOrFocusAssPage(b, "extensions");
}

void AssChromeMessageHandler::HandleOpenExtensionMenu(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *ext_id = args[0].GetDict().FindString("id");
  if (!ext_id || ext_id->empty()) {
    return;
  }
  if (Profile *profile =
          b->GetProfile() ? b->GetProfile() : Profile::FromWebUI(web_ui())) {
    FlushPendingExtensionSync(profile);
  }
  const int rel_x = args[0].GetDict().FindInt("x").value_or(-1);
  const int rel_y = args[0].GetDict().FindInt("y").value_or(-1);
  if (auto *wc = web_ui()->GetWebContents()) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && binding->close_popover_cb) {
      binding->close_popover_cb.Run();
    }
  }
  if (auto it = OpenExtensionMenuCallbacks().find(b);
      it != OpenExtensionMenuCallbacks().end() && it->second) {
    it->second.Run(*ext_id, rel_x, rel_y);
  }
}

void AssChromeMessageHandler::HandleSetExtensionPinned(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *ext_id = args[0].GetDict().FindString("id");
  std::optional<bool> pinned = args[0].GetDict().FindBool("pinned");
  if (!ext_id || ext_id->empty() || !pinned.has_value()) {
    return;
  }
  auto *reg = extensions::ExtensionRegistry::Get(profile);
  if (!reg || !reg->GenerateInstalledExtensionsSet().GetByID(*ext_id)) {
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  SetProfileExtensionPinned(profile, active_profile_id, *ext_id, *pinned);
  PushStateUpdate();
  NotifySpacesChanged(profile);
}

void AssChromeMessageHandler::HandleReorderPinnedExtensions(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::ListValue *ids = args[0].GetDict().FindList("ids");
  if (!ids) {
    return;
  }
  std::vector<std::string> ordered;
  for (const base::Value &v : *ids) {
    if (v.is_string() && !v.GetString().empty()) {
      ordered.push_back(v.GetString());
    }
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  ReorderProfilePinnedExtensions(profile, active_profile_id, ordered);
  PushStateUpdate();
  NotifySpacesChanged(profile);
}

void AssChromeMessageHandler::OnExtensionInstalled(
    content::BrowserContext *browser_context,
    const extensions::Extension *extension, bool is_update) {
  if (!extension || is_update ||
      extensions::Manifest::IsComponentLocation(extension->location())) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  const std::set<std::string> owned =
      GetProfileExtensionIds(profile, active_profile_id);
  if (!owned.contains(extension->id())) {
    BindExtensionToProfile(profile, active_profile_id, extension->id());
    SyncExtensionsForActiveProfile(profile);
  }
  PushStateUpdate();
  NotifySpacesChanged(profile);
}

void AssChromeMessageHandler::OnExtensionUninstalled(
    content::BrowserContext *browser_context,
    const extensions::Extension *extension,
    extensions::UninstallReason reason) {
  if (!extension) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  PurgeUninstalledExtensionFromAllProfiles(profile, extension->id());
  PushStateUpdate();
  NotifySpacesChanged(profile);
}

void AssChromeMessageHandler::HandleSetSitePermission(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || !b->GetTabStripModel() || args.empty() ||
      !args[0].is_dict()) {
    return;
  }
  content::WebContents *wc = b->GetTabStripModel()->GetActiveWebContents();
  const GURL u = wc ? wc->GetVisibleURL() : GURL();
  if (!u.is_valid() || !u.SchemeIsHTTPOrHTTPS()) {
    return;
  }
  const std::string *perm = args[0].GetDict().FindString("permission");
  const std::string *setting_str = args[0].GetDict().FindString("setting");
  if (!perm || !setting_str) {
    return;
  }
  std::optional<ContentSettingsType> ctype;
  if (*perm == "camera")
    ctype = ContentSettingsType::MEDIASTREAM_CAMERA;
  else if (*perm == "mic")
    ctype = ContentSettingsType::MEDIASTREAM_MIC;
  else if (*perm == "location")
    ctype = ContentSettingsType::GEOLOCATION;
  else if (*perm == "notifications")
    ctype = ContentSettingsType::NOTIFICATIONS;
  else if (*perm == "popups")
    ctype = ContentSettingsType::POPUPS;
  if (!ctype.has_value()) {
    return;
  }
  ContentSetting val = CONTENT_SETTING_DEFAULT;
  if (*setting_str == "allow")
    val = CONTENT_SETTING_ALLOW;
  else if (*setting_str == "block")
    val = CONTENT_SETTING_BLOCK;
  else if (*setting_str == "ask")
    val = CONTENT_SETTING_ASK;

  if (HostContentSettingsMap *hcsm =
          HostContentSettingsMapFactory::GetForProfile(profile)) {
    hcsm->SetContentSettingDefaultScope(u, u, *ctype, val);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleClearSiteData(const base::ListValue &) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || !b->GetTabStripModel()) {
    return;
  }
  content::WebContents *wc = b->GetTabStripModel()->GetActiveWebContents();
  const GURL u = wc ? wc->GetVisibleURL() : GURL();
  if (!u.is_valid() || !u.SchemeIsHTTPOrHTTPS() || !u.has_host()) {
    return;
  }
  if (content::BrowsingDataRemover *remover =
          profile->GetBrowsingDataRemover()) {
    auto filter = content::BrowsingDataFilterBuilder::Create(
        content::BrowsingDataFilterBuilder::Mode::kDelete);
    filter->AddOrigin(url::Origin::Create(u));
    filter->AddRegisterableDomain(std::string(u.host()));
    remover->RemoveWithFilter(
        base::Time(), base::Time::Max(),
        content::BrowsingDataRemover::DATA_TYPE_COOKIES |
            content::BrowsingDataRemover::DATA_TYPE_DOM_STORAGE |
            content::BrowsingDataRemover::DATA_TYPE_CACHE,
        chrome_browsing_data_remover::ALL_ORIGIN_TYPES, std::move(filter));
  }
}

void AssChromeMessageHandler::HandleOpenDownload(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  const bool reveal = args[0].GetDict().FindBool("reveal").value_or(true);
  if (content::DownloadManager *dm = profile->GetDownloadManager()) {
    if (download::DownloadItem *item =
            dm->GetDownload(static_cast<uint32_t>(*id))) {
      if (reveal) {
        item->ShowDownloadInShell();
      } else {
        item->OpenDownload();
      }
    }
  }
}

void AssChromeMessageHandler::HandleDismissDownload(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  if (std::optional<int> id = args[0].GetDict().FindInt("id"); id && *id >= 0) {
    dismissed_download_id_ = static_cast<uint32_t>(*id);
    if (profile) {
      if (content::DownloadManager *dm = profile->GetDownloadManager()) {
        if (download::DownloadItem *item =
                dm->GetDownload(dismissed_download_id_)) {
          MarkDownloadDismissed(profile->GetPrefs(), item);
        }
      }
    }
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleOpenDownloadSource(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  download::DownloadItem *item =
      dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
  if (!item) {
    return;
  }
  GURL target = item->GetReferrerUrl().is_valid() &&
                        !item->GetReferrerUrl().is_empty()
                    ? item->GetReferrerUrl()
                    : item->GetURL();
  if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS()) {
    return;
  }
  BrowserWindowInterface *b = ResolveOwningBrowserForWebContents(
      profile, web_ui() ? web_ui()->GetWebContents() : nullptr);
  if (!b) {
    return;
  }
  const std::string active_space =
      (!profile->IsOffTheRecord() && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "personal";
  NavigateParams params(b, target, ui::PAGE_TRANSITION_LINK);
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
  if (!profile->IsOffTheRecord()) {
    if (TabStripModel *model = b->GetTabStripModel()) {
      if (content::WebContents *cur = model->GetActiveWebContents()) {
        SetTabSpace(cur, active_space);
      }
    }
  }
}

void AssChromeMessageHandler::HandleCopyDownloadLink(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  download::DownloadItem *item =
      dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
  if (!item || !item->GetURL().is_valid() || item->GetURL().is_empty()) {
    return;
  }
  ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
  writer.WriteText(base::UTF8ToUTF16(item->GetURL().spec()));
}

void AssChromeMessageHandler::HandleDeleteDownloadFile(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  download::DownloadItem *item =
      dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
  if (!item) {
    return;
  }
  const uint32_t dl_id = item->GetId();
  dismissed_download_id_ = dl_id;
  MarkDownloadDismissed(profile->GetPrefs(), item);
  if (item->GetState() == download::DownloadItem::COMPLETE &&
      !item->GetFileExternallyRemoved()) {
    item->DeleteFile(base::BindOnce(
        [](base::WeakPtr<Profile> prof_weak, uint32_t target_id, bool) {
          if (!prof_weak) {
            return;
          }
          if (content::DownloadManager *mgr = prof_weak->GetDownloadManager()) {
            if (download::DownloadItem *dl = mgr->GetDownload(target_id)) {
              dl->Remove();
            }
          }
        },
        profile->GetWeakPtr(), dl_id));
  } else {
    if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
      item->Cancel(/*user_cancel=*/true);
    }
    item->Remove();
  }
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleRemoveDownloadFromHistory(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  download::DownloadItem *item =
      dm ? dm->GetDownload(static_cast<uint32_t>(*id)) : nullptr;
  if (!item) {
    return;
  }
  dismissed_download_id_ = item->GetId();
  MarkDownloadDismissed(profile->GetPrefs(), item);
  if (item->GetState() == download::DownloadItem::IN_PROGRESS) {
    item->Cancel(/*user_cancel=*/true);
  }
  item->Remove();
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleToggleReader(const base::ListValue &) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs()) {
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  prefs->SetBoolean(kPrefGeneralReaderAutoClean,
                    !prefs->GetBoolean(kPrefGeneralReaderAutoClean));
}

void AssChromeMessageHandler::HandleOpenCommandBar(
    const base::ListValue &args) {
  std::string mode = "navigate";
  bool prefill = false;
  if (!args.empty() && args[0].is_dict()) {
    if (const std::string *m = args[0].GetDict().FindString("mode")) {
      if (*m == "new_tab" || *m == "navigate" || *m == "mru" ||
          *m == "mru_next" || *m == "mru_prev") {
        mode = *m;
      }
    }
    if (mode != "new_tab") {
      prefill = args[0].GetDict().FindBool("prefillUrl").value_or(false);
    }
  }
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && binding->open_cmdk_cb) {
      binding->open_cmdk_cb.Run(mode, prefill);
    }
  }
}

void AssChromeMessageHandler::HandleMoveTabToSpace(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !b->GetTabStripModel() || !profile || profile->IsOffTheRecord() ||
      !profile->GetPrefs() || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *pin_id = args[0].GetDict().FindString("pinId");
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  const std::string *space_id = args[0].GetDict().FindString("spaceId");
  std::optional<int> to_index = args[0].GetDict().FindInt("toIndex");
  const bool pin_after_move =
      args[0].GetDict().FindBool("pin").value_or(false);
  std::optional<int> pin_to_idx = args[0].GetDict().FindInt("pinToIndex");
  TabStripModel *model = b->GetTabStripModel();
  if (!space_id) {
    return;
  }
  std::string target_space = NormalizeSpaceId(*space_id);
  if (!HasSpaceId(LoadSpacesList(profile->GetPrefs()), target_space)) {
    return;
  }
  // Unpinning & moving a dormant pin opens it in the target Space cleanly.
  if (pin_id && !pin_id->empty() && (!idx || *idx < 0)) {
    content::WebContents *existing = FindWebContentsForPinId(model, *pin_id);
    if (!existing) {
      base::ListValue items = LoadPinnedItems(profile->GetPrefs());
      GURL target_url("chrome://newtab/");
      for (const base::Value &entry : items) {
        const base::DictValue *d = entry.GetIfDict();
        const std::string *eid = d ? d->FindString("id") : nullptr;
        if (eid && *eid == *pin_id) {
          if (const std::string *raw = d->FindString("url");
              raw && !raw->empty()) {
            GURL g(*raw);
            if (g.is_valid()) {
              target_url = g;
            }
          }
          break;
        }
      }
      RemovePinnedItem(profile->GetPrefs(), *pin_id);
      AssWebUIController::HandleAssURLRewrite(&target_url, profile);
      SwitchBrowserToSpace(b, target_space);
      NavigateParams params(b, target_url, ui::PAGE_TRANSITION_AUTO_BOOKMARK);
      params.disposition = WindowOpenDisposition::kNewForegroundTab;
      Navigate(&params);
      if (content::WebContents *created = model->GetActiveWebContents()) {
        SetTabSpace(created, target_space);
        if (pin_after_move) {
          const std::string new_pid = UpsertPinnedItemForWebContents(
              profile->GetPrefs(), created, target_space,
              EncodeFaviconDataUrl(created));
          if (pin_to_idx && *pin_to_idx >= 0 && !new_pid.empty()) {
            ReorderPinnedItem(profile->GetPrefs(), new_pid, *pin_to_idx);
          }
          const int cur = model->GetIndexOfWebContents(created);
          if (cur != TabStripModel::kNoTab) {
            model->SetTabPinned(cur, true);
          }
        }
      }
      PushStateUpdate();
      NotifySpacesChanged(profile);
      return;
    }
    idx = model->GetIndexOfWebContents(existing);
  }
  if (!idx || *idx < 0 || *idx >= model->count()) {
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
        return;
      }
      idx = updated;
    }
  }
  // Switches to target_space AND switches StoragePartition if target Space
  // uses a different Ass Profile!
  content::WebContents *moved = MoveOrAssignTabToSpace(
      b, *idx, target_space, /*override_navigate_url=*/nullptr,
      /*switch_space=*/true);
  if (moved) {
    const int cur = model->GetIndexOfWebContents(moved);
    if (cur != TabStripModel::kNoTab) {
      if (pin_after_move) {
        const std::string new_pid = UpsertPinnedItemForWebContents(
            profile->GetPrefs(), moved, target_space,
            EncodeFaviconDataUrl(moved));
        if (pin_to_idx && *pin_to_idx >= 0 && !new_pid.empty()) {
          ReorderPinnedItem(profile->GetPrefs(), new_pid, *pin_to_idx);
        }
        model->SetTabPinned(cur, true);
        NotifySpacesChanged(profile);
      } else if (to_index) {
        const int first_unpinned = model->IndexOfFirstNonPinnedTab();
        const int last_unpinned = std::max(first_unpinned, model->count() - 1);
        const int dest = std::clamp(*to_index, first_unpinned, last_unpinned);
        if (cur >= first_unpinned && dest != cur) {
          model->MoveWebContentsAt(cur, dest, /*select_after_move=*/false);
        }
      }
    }
  }
  PushStateUpdate();
}

namespace {

bool UnpinPinToNormalTab(BrowserWindowInterface *b, Profile *profile,
                         TabStripModel *model, std::string pin_id,
                         std::optional<int> idx, std::optional<int> to_idx) {
  if (!b || !model) {
    return false;
  }
  content::WebContents *wc = nullptr;
  if (!pin_id.empty()) {
    wc = FindWebContentsForPinId(model, pin_id);
  }
  if (!wc && idx && *idx >= 0 && *idx < model->count()) {
    wc = model->GetWebContentsAt(*idx);
  }
  const bool can_persist =
      profile && !profile->IsOffTheRecord() && profile->GetPrefs();
  if (!wc && !pin_id.empty() && can_persist) {
    // Materialize dormant pin in its Space + StoragePartition BEFORE removing
    // the pin record so dragging an unloaded/inactive pin never deletes it.
    wc = ActivateOrOpenPinnedItem(b, pin_id);
  }
  if (!wc) {
    return false;
  }
  if (pin_id.empty()) {
    pin_id = GetTabPinId(wc);
  }
  if (can_persist && !pin_id.empty()) {
    base::ListValue items = LoadPinnedItems(profile->GetPrefs());
    for (const base::Value &v : items) {
      const base::DictValue *d = v.GetIfDict();
      const std::string *id = d ? d->FindString("id") : nullptr;
      if (id && *id == pin_id) {
        if (const std::string *sp = d->FindString("spaceId");
            sp && !sp->empty()) {
          SetTabSpace(wc, NormalizeSpaceId(*sp));
        }
        break;
      }
    }
    RemovePinnedItem(profile->GetPrefs(), pin_id);
  }
  SetTabPinId(wc, "");
  const int live_idx = model->GetIndexOfWebContents(wc);
  if (live_idx != TabStripModel::kNoTab) {
    if (model->IsTabPinned(live_idx)) {
      model->SetTabPinned(live_idx, false);
    }
    if (to_idx) {
      const int cur = model->GetIndexOfWebContents(wc);
      const int first_unpinned = model->IndexOfFirstNonPinnedTab();
      const int last_unpinned = std::max(first_unpinned, model->count() - 1);
      if (cur != TabStripModel::kNoTab && cur >= first_unpinned) {
        const int dest = std::clamp(*to_idx, first_unpinned, last_unpinned);
        if (dest != cur) {
          model->MoveWebContentsAt(cur, dest, /*select_after_move=*/false);
        }
      }
    }
  }
  return true;
}

}  // namespace

void AssChromeMessageHandler::HandleSetTabPinned(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  Profile *profile = b->GetProfile();
  const std::string *pin_id = args[0].GetDict().FindString("id");
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  std::optional<bool> pinned = args[0].GetDict().FindBool("pinned");
  std::optional<int> to_idx = args[0].GetDict().FindInt("toIndex");
  if (!pinned) {
    return;
  }
  if (!*pinned) {
    if (UnpinPinToNormalTab(b, profile, model, pin_id ? *pin_id : "", idx,
                            to_idx)) {
      PushStateUpdate();
      NotifySpacesChanged(profile);
    }
    return;
  }
  if (idx && *idx >= 0 && *idx < model->count()) {
    content::WebContents *wc = model->GetWebContentsAt(*idx);
    if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() && wc) {
      const std::string sp = GetOrAssignTabSpace(wc, "personal");
      const std::string new_pid = UpsertPinnedItemForWebContents(
          profile->GetPrefs(), wc, sp, EncodeFaviconDataUrl(wc));
      const std::string *parent_id =
          args[0].GetDict().FindString("parentId");
      if (!new_pid.empty() && ((parent_id && !parent_id->empty()) ||
                               (to_idx && *to_idx >= 0))) {
        if (parent_id && !parent_id->empty()) {
          MovePinnedNode(profile->GetPrefs(), new_pid, *parent_id,
                         to_idx ? *to_idx : -1, sp);
        } else {
          ReorderPinnedItem(profile->GetPrefs(), new_pid, *to_idx);
        }
      }
    }
    model->SetTabPinned(*idx, true);
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleActivatePin(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  ActivateOrOpenPinnedItem(b, *id);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleUnloadPin(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  const std::string *id = args[0].GetDict().FindString("id");
  int idx = args[0].GetDict().FindInt("index").value_or(-1);
  if ((idx < 0 || idx >= model->count()) && id && !id->empty()) {
    if (content::WebContents *wc = FindWebContentsForPinId(model, *id)) {
      idx = model->GetIndexOfWebContents(wc);
    }
  }
  if (idx < 0 || idx >= model->count()) {
    return;
  }
  base::ListValue close_args;
  base::DictValue d;
  d.Set("index", idx);
  close_args.Append(std::move(d));
  HandleCloseTab(close_args);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleUnpinPin(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  std::optional<int> to_idx = args[0].GetDict().FindInt("toIndex");
  if (UnpinPinToNormalTab(b, profile, b->GetTabStripModel(),
                          id ? *id : std::string(), idx, to_idx)) {
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleReorderPin(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  std::optional<int> to_idx = args[0].GetDict().FindInt("toIndex");
  if (!id || id->empty() || !to_idx) {
    return;
  }
  if (ReorderPinnedItem(profile->GetPrefs(), *id, *to_idx)) {
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleDuplicateTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  TabStripModel *model = b->GetTabStripModel();
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return;
  }
  content::WebContents *wc = model->GetWebContentsAt(*idx);
  if (!wc || !wc->GetVisibleURL().is_valid()) {
    return;
  }
  const bool is_private = b->GetProfile() && b->GetProfile()->IsOffTheRecord();
  const std::string sp =
      is_private ? "private" : GetOrAssignTabSpace(wc, "personal");
  NavigateParams params(b, wc->GetVisibleURL(), ui::PAGE_TRANSITION_LINK);
  params.source_contents = wc;
  params.disposition = WindowOpenDisposition::kNewForegroundTab;
  Navigate(&params);
  if (!is_private && model->GetActiveWebContents()) {
    SetTabSpace(model->GetActiveWebContents(), sp);
  }
}

void AssChromeMessageHandler::HandleCloseOtherTabs(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> keep = args[0].GetDict().FindInt("index");
  if (!keep || *keep < 0) {
    return;
  }
  CloseOtherTabsInSpace(b, *keep);
}

void AssChromeMessageHandler::HandlePeekTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  TabStripModel *model = b->GetTabStripModel();
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return;
  }
  content::WebContents *wc = model->GetWebContentsAt(*idx);
  if (!wc || !wc->GetVisibleURL().is_valid()) {
    return;
  }
  if (auto it = PeekCallbacks().find(b);
      it != PeekCallbacks().end() && it->second) {
    it->second.Run(wc->GetVisibleURL());
  }
}

void AssChromeMessageHandler::HandleSplitTabs(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  std::optional<int> idx_a = args[0].GetDict().FindInt("indexA");
  std::optional<int> idx_b = args[0].GetDict().FindInt("indexB");
  if (!idx_a || !idx_b || *idx_a == *idx_b || *idx_a < 0 || *idx_b < 0 ||
      *idx_a >= model->count() || *idx_b >= model->count()) {
    return;
  }

  content::WebContents *wc_a = model->GetWebContentsAt(*idx_a);
  content::WebContents *wc_b = model->GetWebContentsAt(*idx_b);
  if (!wc_a || !wc_b) {
    return;
  }

  if (std::optional<split_tabs::SplitTabId> existing_a =
          model->GetSplitForTab(*idx_a)) {
    model->RemoveSplit(*existing_a);
  }
  int cur_b = model->GetIndexOfWebContents(wc_b);
  if (cur_b != TabStripModel::kNoTab) {
    if (std::optional<split_tabs::SplitTabId> existing_b =
            model->GetSplitForTab(cur_b)) {
      model->RemoveSplit(*existing_b);
    }
  }

  int cur_a = model->GetIndexOfWebContents(wc_a);
  cur_b = model->GetIndexOfWebContents(wc_b);
  if (cur_a == TabStripModel::kNoTab || cur_b == TabStripModel::kNoTab ||
      cur_a == cur_b) {
    return;
  }

  const bool is_private = b->GetProfile() && b->GetProfile()->IsOffTheRecord();
  if (!is_private) {
    const std::string sp_a = GetOrAssignTabSpace(wc_a, "personal");
    if (GetOrAssignTabSpace(wc_b, sp_a) != sp_a) {
      wc_b = MoveOrAssignTabToSpace(b, cur_b, sp_a, nullptr,
                                    /*switch_space=*/false);
      if (!wc_b) {
        return;
      }
      cur_a = model->GetIndexOfWebContents(wc_a);
      cur_b = model->GetIndexOfWebContents(wc_b);
    }
  }

  if (cur_a == TabStripModel::kNoTab || cur_b == TabStripModel::kNoTab ||
      cur_a == cur_b) {
    return;
  }
  if (model->IsTabPinned(cur_a) != model->IsTabPinned(cur_b)) {
    if (model->IsTabPinned(cur_b)) {
      model->SetTabPinned(cur_b, false);
    } else {
      model->SetTabPinned(cur_a, false);
    }
    cur_a = model->GetIndexOfWebContents(wc_a);
    cur_b = model->GetIndexOfWebContents(wc_b);
  }

  split_tabs::SplitTabLayout layout = split_tabs::SplitTabLayout::kSideBySide;
  if (const std::string *l = args[0].GetDict().FindString("layout");
      l && *l == "stacked") {
    layout = split_tabs::SplitTabLayout::kStacked;
  }
  model->AddToNewSplit({cur_a, cur_b}, split_tabs::SplitTabVisualData(layout),
                       split_tabs::SplitTabCreatedSource::kDragAndDropTab);
  int act = model->GetIndexOfWebContents(wc_b);
  if (act != TabStripModel::kNoTab) {
    model->ActivateTabAt(act);
  }
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleUnsplitTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  int target_idx = idx.value_or(model->active_index());
  if (target_idx < 0 || target_idx >= model->count()) {
    return;
  }
  if (std::optional<split_tabs::SplitTabId> split_id =
          model->GetSplitForTab(target_idx)) {
    model->RemoveSplit(*split_id);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleSwapSplit(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  int target_idx = idx.value_or(model->active_index());
  if (target_idx < 0 || target_idx >= model->count()) {
    return;
  }
  if (std::optional<split_tabs::SplitTabId> split_id =
          model->GetSplitForTab(target_idx)) {
    model->ReverseTabsInSplit(*split_id);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleSetDraggingTab(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0 || *idx >= model->count()) {
    model->set_ass_dragging_tab_index(-1);
    return;
  }
  model->set_ass_dragging_tab_index(*idx);
}

void AssChromeMessageHandler::HandlePreviewChromeBlend(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  auto *binding = wc ? static_cast<ChromeBindingUserData *>(
                           wc->GetUserData(kChromeBindingUserDataKey))
                     : nullptr;
  const base::DictValue *dict =
      (!args.empty() && args[0].is_dict()) ? &args[0].GetDict() : nullptr;
  if (!dict || dict->FindBool("clear").value_or(false)) {
    if (binding && binding->chrome_blend_cb) {
      binding->chrome_blend_cb.Run(std::nullopt);
    }
    base::DictValue clear_msg;
    clear_msg.Set("clear", true);
    NotifyStartBlend(profile, clear_msg);
    return;
  }
  const std::string *chrome_hex = dict->FindString("chrome");
  if (binding && binding->chrome_blend_cb) {
    if (chrome_hex) {
      binding->chrome_blend_cb.Run(
          AssWebUIController::ParseHexColor(*chrome_hex));
    } else {
      binding->chrome_blend_cb.Run(std::nullopt);
    }
  }
  const std::string *ink_hex = dict->FindString("ink");
  const std::string *ground_hex = dict->FindString("ground");
  if (ink_hex && ground_hex && AssWebUIController::ParseHexColor(*ink_hex) &&
      AssWebUIController::ParseHexColor(*ground_hex)) {
    base::DictValue blend;
    blend.Set("ink", base::ToLowerASCII(*ink_hex));
    blend.Set("ground", base::ToLowerASCII(*ground_hex));
    for (const char *field : {"artInk", "chrome", "page", "raised", "muted"}) {
      if (const std::string *val = dict->FindString(field);
          val && AssWebUIController::ParseHexColor(*val)) {
        blend.Set(field, base::ToLowerASCII(*val));
      }
    }
    if (std::optional<bool> dark = dict->FindBool("dark")) {
      blend.Set("dark", *dark);
    }
    NotifyStartBlend(profile, blend);
  }
}

void AssChromeMessageHandler::HandleReorderSpaces(const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const base::ListValue *ids_list = args[0].GetDict().FindList("ids");
  if (!ids_list) {
    return;
  }
  std::vector<std::string> ids;
  ids.reserve(ids_list->size());
  for (const base::Value &v : *ids_list) {
    if (v.is_string() && !v.GetString().empty()) {
      ids.push_back(v.GetString());
    }
  }
  if (ReorderSpaces(profile->GetPrefs(), ids)) {
    NotifySpacesChanged(profile);
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleBeginDraftSpace(const base::ListValue &) {
  if (BrowserWindowInterface *b = ResolveBrowser()) {
    if (BeginDraftSpace(b)) {
      PushStateUpdate();
    }
  }
}

void AssChromeMessageHandler::HandleUpdateDraftSpace(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  if (UpdateDraftSpace(profile, args[0].GetDict())) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleCommitDraftSpace(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  base::DictValue patch;
  std::string callback_id;
  if (args.size() >= 2 && args[0].is_string() && args[1].is_dict()) {
    callback_id = args[0].GetString();
    patch = args[1].GetDict().Clone();
  } else if (!args.empty() && args[0].is_dict()) {
    patch = args[0].GetDict().Clone();
  }
  std::string created_id;
  const bool ok = CommitDraftSpace(b, patch, &created_id);
  PushStateUpdate();
  if (!callback_id.empty()) {
    AllowJavascript();
    base::DictValue res;
    res.Set("ok", ok);
    res.Set("id", created_id);
    ResolveJavascriptCallback(base::Value(callback_id),
                              base::Value(std::move(res)));
  }
}

void AssChromeMessageHandler::HandleCancelDraftSpace(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  const bool ok = CancelDraftSpace(b);
  PushStateUpdate();
  if (!args.empty() && args[0].is_string()) {
    AllowJavascript();
    ResolveJavascriptCallback(args[0], base::Value(ok));
  }
}

void AssChromeMessageHandler::HandleLibrarySwipe(const base::ListValue &args) {
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  auto *binding = wc ? static_cast<ChromeBindingUserData *>(
                           wc->GetUserData(kChromeBindingUserDataKey))
                     : nullptr;
  if (!binding || !binding->library_swipe_cb || args.empty() ||
      !args[0].is_dict()) {
    return;
  }
  const base::DictValue &d = args[0].GetDict();
  const std::string *action = d.FindString("action");
  if (!action || action->empty()) {
    return;
  }
  const double progress = d.FindDouble("progress").value_or(0.0);
  const double velocity = d.FindDouble("velocity").value_or(0.0);
  binding->library_swipe_cb.Run(*action, progress, velocity);
}

void AssChromeMessageHandler::HandleTestWheelEvent(
    const base::ListValue &args) {
  const char *allow = std::getenv("ASS_ALLOW_REMOTE_DEBUG");
  if (!allow || std::string_view(allow) != "1") {
    return;
  }
  AllowJavascript();
  if (args.size() < 2 || !args[0].is_string() || !args[1].is_dict()) {
    return;
  }
  const std::string callback_id = args[0].GetString();
  content::WebContents *wc = web_ui() ? web_ui()->GetWebContents() : nullptr;
  auto *binding = wc ? static_cast<ChromeBindingUserData *>(
                           wc->GetUserData(kChromeBindingUserDataKey))
                     : nullptr;
  if (!binding || !binding->test_wheel_cb) {
    ResolveJavascriptCallback(base::Value(callback_id), base::Value(false));
    return;
  }
  const base::DictValue &d = args[1].GetDict();
  const int phase = d.FindInt("phase").value_or(0);
  const int mphase = d.FindInt("momentumPhase").value_or(0);
  const double dx = d.FindDouble("scrollingDeltaX").value_or(0.0);
  const double dy = d.FindDouble("scrollingDeltaY").value_or(0.0);
  const int wx = d.FindInt("x").value_or(120);
  const int wy = d.FindInt("y").value_or(240);
  const double ts = d.FindDouble("ts").value_or(0.0);
  bool consumed = false;
  binding->test_wheel_cb.Run(phase, mphase, dx, dy, wx, wy, ts, &consumed);
  ResolveJavascriptCallback(base::Value(callback_id), base::Value(consumed));
}

void AssChromeMessageHandler::HandleRunCommand(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *cmd = args[0].GetDict().FindString("command");
  if (!cmd) {
    return;
  }
  const std::string *arg = args[0].GetDict().FindString("arg");
  PrefService *prefs = profile->GetPrefs();

  if (*cmd == "new_tab") {
    HandleNewTab(base::ListValue());
  } else if (*cmd == "reopen_closed_tab") {
    chrome::RestoreTab(b);
  } else if (*cmd == "layout_top" && prefs) {
    prefs->SetBoolean(kPrefTabsCompactHover, false);
    prefs->SetString(kPrefTabsLayout, "top");
  } else if (*cmd == "layout_sidebar" && prefs) {
    prefs->SetBoolean(kPrefTabsCompactHover, false);
    prefs->SetString(kPrefTabsLayout, "sidebar");
    prefs->SetBoolean(kPrefSidebarCollapsed, false);
  } else if (*cmd == "flip_sidebar_side" && prefs) {
    const std::string cur = prefs->GetString(kPrefTabsSidebarSide);
    prefs->SetString(kPrefTabsSidebarSide, cur == "right" ? "left" : "right");
  } else if (*cmd == "toggle_compact" && prefs) {
    const bool next_compact = !prefs->GetBoolean(kPrefTabsCompactHover);
    prefs->SetBoolean(kPrefTabsCompactHover, next_compact);
    if (next_compact) {
      prefs->SetBoolean(kPrefSidebarCollapsed, false);
    }
  } else if (*cmd == "toggle_collapse" && prefs) {
    if (prefs->GetBoolean(kPrefTabsCompactHover)) {
      prefs->SetBoolean(kPrefTabsCompactHover, false);
      prefs->SetBoolean(kPrefSidebarCollapsed, false);
    } else {
      prefs->SetBoolean(kPrefSidebarCollapsed,
                        !prefs->GetBoolean(kPrefSidebarCollapsed));
    }
  } else if (*cmd == "open_theme") {
    OpenOrFocusAssPage(b, "theme");
  } else if (*cmd == "open_space_edit") {
    const std::string sp = (arg && !arg->empty())
                               ? *arg
                               : (prefs ? NormalizeSpaceId(prefs->GetString(
                                              kPrefActiveSpace))
                                        : "personal");
    if (auto it = PopoverCallbacks().find(b);
        it != PopoverCallbacks().end() && it->second) {
      it->second.Run("space-edit", sp, 240, 120);
    }
  } else if (*cmd == "open_settings") {
    OpenOrFocusAssPage(b, "settings");
  } else if (*cmd == "open_library") {
    OpenOrFocusAssPage(b, "library", arg ? ("tab=" + *arg) : "");
  } else if (*cmd == "open_bookmarks") {
    OpenOrFocusAssPage(b, "library", "tab=bookmarks");
  } else if (*cmd == "open_extensions") {
    OpenOrFocusAssPage(b, "extensions");
  } else if (*cmd == "open_history") {
    OpenOrFocusAssPage(b, "history");
  } else if (*cmd == "open_downloads") {
    OpenOrFocusAssPage(b, "downloads");
  } else if (*cmd == "open_little_window") {
    OpenLittleAssForProfile(profile, GURL("chrome://newtab/"));
  } else if (*cmd == "open_mru") {
    OpenMruSwitcherForBrowser(b, false);
  } else if (*cmd == "archive_sweep") {
    RunAutoArchiveSweep(profile);
    PushStateUpdate();
  } else if (*cmd == "new_private_window") {
    chrome::ExecuteCommand(b, IDC_NEW_INCOGNITO_WINDOW);
  } else if (*cmd == "toggle_fullscreen") {
    chrome::ExecuteCommand(b, IDC_FULLSCREEN);
  } else if (*cmd == "zoom_in") {
    chrome::ExecuteCommand(b, IDC_ZOOM_PLUS);
  } else if (*cmd == "zoom_out") {
    chrome::ExecuteCommand(b, IDC_ZOOM_MINUS);
  } else if (*cmd == "zoom_reset") {
    chrome::ExecuteCommand(b, IDC_ZOOM_NORMAL);
  } else if (*cmd == "close_window") {
    chrome::ExecuteCommand(b, IDC_CLOSE_WINDOW);
  }
}

void AssChromeMessageHandler::HandleRestorePreviousSession(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  RestorePreviousSessionForBrowser(b);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleDismissRestorePrompt(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || !b->GetProfile()) {
    return;
  }
  DismissRestorePrompt(b->GetProfile());
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleCmdkClose(const base::ListValue &) {
  if (content::WebContents *wc =
          web_ui() ? web_ui()->GetWebContents() : nullptr) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && binding->close_cmdk_cb) {
      binding->close_cmdk_cb.Run();
    }
  }
}

void AssChromeMessageHandler::HandleCmdkNavigate(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    HandleCmdkClose(base::ListValue());
    return;
  }
  const std::string *raw = args[0].GetDict().FindString("input");
  const bool new_tab = args[0].GetDict().FindBool("newTab").value_or(false);
  const bool force_new_tab =
      args[0].GetDict().FindBool("forceNewTab").value_or(false);
  const bool has_explicit_input =
      raw && !base::TrimWhitespaceASCII(*raw, base::TRIM_ALL).empty();
  Profile *profile = b->GetProfile();
  const bool is_private = profile && profile->IsOffTheRecord();
  GURL target;
  if (has_explicit_input) {
    target = ResolveNavigationUrl(*raw, profile);
  } else if (new_tab) {
    target = GURL("chrome://newtab/");
  }
  if (target.is_valid()) {
    TabStripModel *model = b->GetTabStripModel();
    const std::string active_space =
        (!is_private && profile && profile->GetPrefs())
            ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
            : "personal";
    std::string target_space = active_space;
    if (!is_private && target.SchemeIsHTTPOrHTTPS()) {
      if (std::optional<std::string> atc_space =
              ResolveAirTrafficSpace(profile, target);
          atc_space && !atc_space->empty()) {
        target_space = *atc_space;
      }
    }
    const bool switch_space = target_space != active_space;
    bool reuse_blank = false;
    if (has_explicit_input && !force_new_tab && model &&
        model->active_index() >= 0 &&
        !model->IsTabPinned(model->active_index())) {
      if (content::WebContents *active = model->GetActiveWebContents()) {
        auto is_blank_or_start = [](const GURL &u) {
          return u.is_empty() || u.IsAboutBlank() || IsAssBlankStartUrl(u);
        };
        bool has_non_blank_pending = false;
        if (content::NavigationEntry *pending =
                active->GetController().GetPendingEntry()) {
          has_non_blank_pending = !is_blank_or_start(pending->GetVirtualURL());
        }
        if (!active->GetController().CanGoBack() && !has_non_blank_pending &&
            is_blank_or_start(active->GetVisibleURL())) {
          reuse_blank = true;
        }
      }
    }
    if (!is_private && model && (!new_tab || reuse_blank) &&
        model->active_index() >= 0) {
      content::WebContents *moved = MoveOrAssignTabToSpace(
          b, model->active_index(), target_space, &target, switch_space);
      if (moved && switch_space) {
        SetTabAtcLastRoutedUrl(moved, target.spec());
      }
    } else {
      NavigateParams params(b, target, ui::PAGE_TRANSITION_TYPED);
      params.disposition = (new_tab && !reuse_blank)
                               ? WindowOpenDisposition::kNewForegroundTab
                               : WindowOpenDisposition::kCurrentTab;
      Navigate(&params);
      if (!is_private && model && model->GetActiveWebContents()) {
        if (switch_space) {
          if (content::WebContents *moved = MoveOrAssignTabToSpace(
                  b, model->active_index(), target_space, nullptr,
                  /*switch_space=*/true)) {
            SetTabAtcLastRoutedUrl(moved, target.spec());
          }
        } else {
          SetTabSpace(model->GetActiveWebContents(), active_space);
        }
      }
    }
  }
  HandleCmdkClose(base::ListValue());
}

void AssChromeMessageHandler::HandleCmdkRunAction(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!b || !profile || args.empty() || !args[0].is_dict()) {
    HandleCmdkClose(base::ListValue());
    return;
  }
  const std::string *act = args[0].GetDict().FindString("action");
  if (!act) {
    HandleCmdkClose(base::ListValue());
    return;
  }
  const std::string action = *act;
  HandleCmdkClose(base::ListValue());
  if (action == "new_start") {
    HandleNewTab(base::ListValue());
  } else if (action == "theme" || action == "settings" || action == "agents" ||
             action == "welcome" || action == "library") {
    OpenOrFocusAssPage(b, action);
  } else if (action == "history") {
    chrome::ExecuteCommand(b, IDC_SHOW_HISTORY);
  } else if (action == "downloads") {
    chrome::ExecuteCommand(b, IDC_SHOW_DOWNLOADS);
  } else if (action == "extensions") {
    OpenOrFocusAssPage(b, "extensions");
  } else if (action == "little_window") {
    OpenLittleAssForProfile(profile, GURL("chrome://newtab/"));
  } else if (action == "toggle_sidebar") {
    if (PrefService *prefs = profile->GetPrefs()) {
      if (prefs->GetBoolean(kPrefTabsCompactHover)) {
        prefs->SetBoolean(kPrefTabsCompactHover, false);
        prefs->SetBoolean(kPrefSidebarCollapsed, false);
      } else {
        prefs->SetBoolean(kPrefSidebarCollapsed,
                          !prefs->GetBoolean(kPrefSidebarCollapsed));
      }
    }
  } else if (action == "layout_top") {
    if (PrefService *prefs = profile->GetPrefs()) {
      prefs->SetBoolean(kPrefTabsCompactHover, false);
      prefs->SetString(kPrefTabsLayout, "top");
    }
  } else if (action == "layout_sidebar") {
    if (PrefService *prefs = profile->GetPrefs()) {
      prefs->SetBoolean(kPrefTabsCompactHover, false);
      prefs->SetString(kPrefTabsLayout, "sidebar");
      prefs->SetBoolean(kPrefSidebarCollapsed, false);
    }
  } else if (action == "clear_space") {
    HandleClearSpaceTabs(base::ListValue());
  } else if (action == "copy_clean") {
    HandleCopyCleanUrl(base::ListValue());
  } else if (action == "copy_ai") {
    HandleCopyForAi(base::ListValue());
  } else if (action == "new_private") {
    chrome::ExecuteCommand(b, IDC_NEW_INCOGNITO_WINDOW);
  } else if (action == "fullscreen") {
    chrome::ExecuteCommand(b, IDC_FULLSCREEN);
  }
}

void AssChromeMessageHandler::HandleCmdkQuery(const base::ListValue &args) {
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
  BrowserWindowInterface *browser = ResolveBrowser();
  const bool is_private = profile && profile->IsOffTheRecord();
  const std::string active_space =
      (!is_private && profile && profile->GetPrefs())
          ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
          : "private";

  std::vector<AssSearchCandidate> candidates;
  GatherSearchCandidatesFromBrowser(browser, profile,
                                    /*include_all_spaces=*/true, active_space,
                                    &candidates);

  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const bool allow_history =
      !prefs || !prefs->FindPreference(kPrefOmniboxHistory) ||
      prefs->GetBoolean(kPrefOmniboxHistory);
  history::HistoryService *hs =
      (profile && !is_private && allow_history)
          ? HistoryServiceFactory::GetForProfile(
                profile, ServiceAccessType::EXPLICIT_ACCESS)
          : nullptr;
  if (!hs || is_private) {
    base::DictValue out = BuildRankedQueryPayload(
        raw_query, active_space, std::move(candidates), nullptr, 6, 6, 8);
    ReconcileCustomEngineBang(profile, raw_query, &out);
    ResolveJavascriptCallback(base::Value(callback_id),
                              base::Value(std::move(out)));
    return;
  }

  query_tracker_.TryCancelAll();
  history::QueryOptions opts;
  opts.max_count = raw_query.empty() ? 48 : 160;
  opts.duplicate_policy = history::QueryOptions::REMOVE_ALL_DUPLICATES;
  hs->QueryHistory(
      base::UTF8ToUTF16(raw_query), opts,
      base::BindOnce(&AssChromeMessageHandler::OnHistoryQueryComplete,
                     weak_factory_.GetWeakPtr(), callback_id, raw_query,
                     active_space, std::move(candidates)),
      &query_tracker_);
}

void AssChromeMessageHandler::OnHistoryQueryComplete(
    std::string callback_id, std::string raw_query, std::string active_space,
    std::vector<AssSearchCandidate> candidates, history::QueryResults results) {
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
      allow_history ? &results : nullptr, 6, 6, 8, &history_filter);
  ReconcileCustomEngineBang(profile, raw_query, &out);
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(out)));
}

void AssChromeMessageHandler::HandleBookmarkGetState(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_string()) {
    return;
  }
  AllowJavascript();
  const std::string callback_id = args[0].GetString();
  std::string raw_url;
  if (args.size() >= 2 && args[1].is_dict()) {
    if (const std::string *u = args[1].GetDict().FindString("url")) {
      raw_url = *u;
    }
  } else if (args.size() >= 2 && args[1].is_string()) {
    raw_url = args[1].GetString();
  }

  Profile *profile = Profile::FromWebUI(web_ui());
  bookmarks::BookmarkModel *bm =
      profile ? BookmarkModelFactory::GetForBrowserContext(profile) : nullptr;
  GURL target_url(raw_url);
  if (!target_url.is_valid()) {
    if (BrowserWindowInterface *b = ResolveBrowser();
        b && b->GetTabStripModel()) {
      if (content::WebContents *active =
              b->GetTabStripModel()->GetActiveWebContents()) {
        target_url = active->GetVisibleURL();
      }
    }
  }

  base::DictValue out;
  out.Set("url", target_url.spec());
  if (profile && target_url.is_valid()) {
    const std::string fav2 = BuildFavicon2Url(profile, target_url);
    if (!fav2.empty()) {
      out.Set("favicon2", fav2);
    }
  }

  base::ListValue folders;
  const std::string active_profile_id =
      (profile && !profile->IsOffTheRecord() && profile->GetPrefs())
          ? ResolveActiveSpaceProfileId(profile->GetPrefs())
          : "personal";
  if (bm && bm->loaded()) {
    const bookmarks::BookmarkNode *node =
        target_url.is_valid()
            ? FindBookmarkNodeForUrlInProfile(bm, target_url, active_profile_id)
            : nullptr;
    if (node) {
      out.Set("id", base::NumberToString(node->id()));
      out.Set("title", base::UTF16ToUTF8(node->GetTitle()));
      if (node->parent()) {
        out.Set("folderId", base::NumberToString(node->parent()->id()));
      }
    }
    auto append_folders = [&](auto &self, const bookmarks::BookmarkNode *folder,
                              const std::string &fallback_name,
                              int depth) -> void {
      if (!folder || !folder->is_folder()) {
        return;
      }
      if (!bm->is_permanent_node(folder) &&
          !IsBookmarkVisibleInProfile(folder, active_profile_id)) {
        return;
      }
      base::DictValue f;
      f.Set("id", base::NumberToString(folder->id()));
      std::string name = base::UTF16ToUTF8(folder->GetTitle());
      f.Set("title", name.empty() ? fallback_name : name);
      f.Set("depth", depth);
      folders.Append(std::move(f));
      if (depth >= 4) {
        return;
      }
      for (const auto &child : folder->children()) {
        if (child && child->is_folder()) {
          self(self, child.get(), "Folder", depth + 1);
        }
      }
    };
    append_folders(append_folders, bm->bookmark_bar_node(), "Bookmarks Bar", 0);
    append_folders(append_folders, bm->other_node(), "Other Bookmarks", 0);
    if (bm->mobile_node() && !bm->mobile_node()->children().empty()) {
      append_folders(append_folders, bm->mobile_node(), "Mobile Bookmarks", 0);
    }
  }
  out.Set("folders", std::move(folders));
  ResolveJavascriptCallback(base::Value(callback_id),
                            base::Value(std::move(out)));
}

void AssChromeMessageHandler::HandleBookmarkSave(const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  bookmarks::BookmarkModel *bm =
      profile ? BookmarkModelFactory::GetForBrowserContext(profile) : nullptr;
  if (!bm || !bm->loaded()) {
    return;
  }
  const base::DictValue &dict = args[0].GetDict();
  const std::string *id_str = dict.FindString("id");
  const std::string *title_str = dict.FindString("title");
  const std::string *folder_id_str = dict.FindString("folderId");
  int64_t node_id = 0;
  if (!id_str || !base::StringToInt64(*id_str, &node_id)) {
    return;
  }
  const bookmarks::BookmarkNode *node =
      bookmarks::GetBookmarkNodeByID(bm, node_id);
  if (!node || !node->is_url()) {
    return;
  }
  const std::string active_profile_id =
      (profile && !profile->IsOffTheRecord() && profile->GetPrefs())
          ? ResolveActiveSpaceProfileId(profile->GetPrefs())
          : "personal";
  if (title_str) {
    bm->SetTitle(node, base::UTF8ToUTF16(*title_str),
                 bookmarks::metrics::BookmarkEditSource::kUser);
  }
  SetBookmarkNodeProfileId(bm, node, active_profile_id);
  int64_t target_folder_id = 0;
  if (folder_id_str && base::StringToInt64(*folder_id_str, &target_folder_id)) {
    const bookmarks::BookmarkNode *target_folder =
        bookmarks::GetBookmarkNodeByID(bm, target_folder_id);
    if (target_folder && target_folder->is_folder() &&
        target_folder != node->parent() &&
        (bm->is_permanent_node(target_folder) ||
         IsBookmarkVisibleInProfile(target_folder, active_profile_id))) {
      bm->Move(node, target_folder, target_folder->children().size());
    }
  }
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleBookmarkRemove(
    const base::ListValue &args) {
  if (args.empty() || !args[0].is_dict()) {
    return;
  }
  Profile *profile = Profile::FromWebUI(web_ui());
  bookmarks::BookmarkModel *bm =
      profile ? BookmarkModelFactory::GetForBrowserContext(profile) : nullptr;
  if (!bm || !bm->loaded()) {
    return;
  }
  const std::string *id_str = args[0].GetDict().FindString("id");
  int64_t node_id = 0;
  if (!id_str || !base::StringToInt64(*id_str, &node_id)) {
    return;
  }
  const bookmarks::BookmarkNode *node =
      bookmarks::GetBookmarkNodeByID(bm, node_id);
  const std::string active_profile_id =
      (profile && !profile->IsOffTheRecord() && profile->GetPrefs())
          ? ResolveActiveSpaceProfileId(profile->GetPrefs())
          : "personal";
  if (!node || !node->is_url() ||
      !IsBookmarkVisibleInProfile(node, active_profile_id)) {
    return;
  }
  bm->Remove(node, bookmarks::metrics::BookmarkEditSource::kUser, FROM_HERE);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleStartDownloadDrag(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> id = args[0].GetDict().FindInt("id");
  if (!id || *id < 0) {
    return;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  if (!dm) {
    return;
  }
  download::DownloadItem *item = dm->GetDownload(static_cast<uint32_t>(*id));
  if (!item || item->GetState() != download::DownloadItem::COMPLETE) {
    return;
  }
#if BUILDFLAG(IS_MAC)
  const uint32_t dl_id = item->GetId();
  StartNativeDownloadDrag(
      web_ui()->GetWebContents(), item->GetTargetFilePath(),
      item->GetFileNameToReportUser().BaseName().AsUTF8Unsafe(),
      base::BindOnce(
          [](base::WeakPtr<AssChromeMessageHandler> self, uint32_t dragged_id,
             bool accepted) {
            if (!self || !accepted) {
              return;
            }
            Profile *p = Profile::FromWebUI(self->web_ui());
            if (p && p->GetPrefs() &&
                p->GetPrefs()->GetBoolean(kPrefGeneralDownloadDragAutoclear)) {
              self->dismissed_download_id_ = dragged_id;
              if (content::DownloadManager *mgr = p->GetDownloadManager()) {
                if (download::DownloadItem *dl = mgr->GetDownload(dragged_id)) {
                  MarkDownloadDismissed(p->GetPrefs(), dl);
                }
              }
              self->PushStateUpdate();
            }
          },
          weak_factory_.GetWeakPtr(), dl_id));
#endif
}

void AssChromeMessageHandler::HandleOpenLittleWindow(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile) {
    return;
  }
  GURL target("chrome://newtab/");
  if (!args.empty() && args[0].is_dict()) {
    if (const std::string *raw = args[0].GetDict().FindString("url");
        raw && !raw->empty()) {
      GURL parsed = ResolveNavigationUrl(*raw, profile);
      if (parsed.is_valid()) {
        target = parsed;
      }
    }
  }
  OpenLittleAssForProfile(profile, target);
}

void AssChromeMessageHandler::HandleCreatePinFolder(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *title = args[0].GetDict().FindString("title");
  const std::string *space_id = args[0].GetDict().FindString("spaceId");
  const std::string *parent_id = args[0].GetDict().FindString("parentId");
  const std::string effective_space =
      space_id && !space_id->empty()
          ? NormalizeSpaceId(*space_id)
          : NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace));
  const std::string id = CreatePinnedFolder(
      profile->GetPrefs(), title ? *title : "New Folder", effective_space,
      parent_id ? *parent_id : "");
  if (!id.empty()) {
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleRenamePinFolder(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  const std::string *title = args[0].GetDict().FindString("title");
  if (!id || id->empty() || !title) {
    return;
  }
  if (RenamePinnedFolder(profile->GetPrefs(), *id, *title)) {
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleDeletePinFolder(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  const bool unpin_children =
      args[0].GetDict().FindBool("unpinChildren").value_or(false);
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
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleTogglePinFolder(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  std::optional<bool> expanded = args[0].GetDict().FindBool("expanded");
  if (!expanded.has_value()) {
    const base::ListValue tree = LoadPinnedTree(profile->GetPrefs());
    if (const base::DictValue *node = FindPinTreeNodeById(tree, *id)) {
      expanded = !node->FindBool("expanded").value_or(true);
    } else {
      expanded = true;
    }
  }
  if (SetPinnedFolderExpanded(profile->GetPrefs(), *id, *expanded)) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleMovePinNode(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  const std::string *parent_id = args[0].GetDict().FindString("parentId");
  const int to_index = args[0].GetDict().FindInt("toIndex").value_or(-1);
  const std::string *space_id = args[0].GetDict().FindString("spaceId");
  if (MovePinnedNode(profile->GetPrefs(), *id, parent_id ? *parent_id : "",
                     to_index, space_id ? *space_id : "")) {
    const base::ListValue updated = LoadPinnedTree(profile->GetPrefs());
    if (const base::DictValue *node = FindPinTreeNodeById(updated, *id)) {
      SyncLivePinnedSubtreeSpace(b, *node);
    }
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleArchiveTab(const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  if (!idx || *idx < 0) {
    return;
  }
  if (ArchiveTabByIndex(b, *idx)) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleRunAutoArchiveSweep(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  std::optional<base::TimeDelta> override_age;
  if (!args.empty() && args[0].is_dict()) {
    if (std::optional<int> max_age_sec =
            args[0].GetDict().FindInt("maxAgeSeconds");
        max_age_sec && *max_age_sec >= 0) {
      override_age = base::Seconds(*max_age_sec);
    }
  }
  RunAutoArchiveSweep(profile, override_age);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleRestoreArchivedTab(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  if (RestoreArchivedTab(b, *id)) {
    PushStateUpdate();
  }
}

void AssChromeMessageHandler::HandleRestoreAllArchivedTabs(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  if (!b) {
    return;
  }
  std::string space_filter;
  if (!args.empty() && args[0].is_dict()) {
    if (const std::string *sp = args[0].GetDict().FindString("spaceId")) {
      space_filter = *sp;
    }
  }
  RestoreAllArchivedTabs(b, space_filter);
  PushStateUpdate();
}

void AssChromeMessageHandler::HandleDismissArchivedTab(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs() || args.empty() || !args[0].is_dict()) {
    return;
  }
  const std::string *id = args[0].GetDict().FindString("id");
  if (!id || id->empty()) {
    return;
  }
  if (DismissArchivedTab(profile->GetPrefs(), *id)) {
    PushStateUpdate();
    NotifySpacesChanged(profile);
  }
}

void AssChromeMessageHandler::HandleClearArchivedTabs(
    const base::ListValue &args) {
  Profile *profile = Profile::FromWebUI(web_ui());
  if (!profile || !profile->GetPrefs()) {
    return;
  }
  std::string space_filter;
  if (!args.empty() && args[0].is_dict()) {
    if (const std::string *sp = args[0].GetDict().FindString("spaceId")) {
      space_filter = *sp;
    }
  }
  ClearArchivedTabs(profile->GetPrefs(), space_filter);
  PushStateUpdate();
  NotifySpacesChanged(profile);
}

void AssChromeMessageHandler::HandleCmdkCommitMru(
    const base::ListValue &args) {
  BrowserWindowInterface *b = ResolveBrowser();
  HandleCmdkClose(base::ListValue());
  if (!b || !b->GetTabStripModel() || args.empty() || !args[0].is_dict()) {
    return;
  }
  std::optional<int> idx = args[0].GetDict().FindInt("index");
  TabStripModel *model = b->GetTabStripModel();
  if (!idx || *idx < 0 || *idx >= model->count()) {
    return;
  }
  Profile *profile = b->GetProfile();
  if (content::WebContents *wc = model->GetWebContentsAt(*idx)) {
    if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
      const std::string tab_space = GetOrAssignTabSpace(wc, "personal");
      if (NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace)) !=
          tab_space) {
        SwitchBrowserToSpace(b, tab_space);
      }
    }
    TouchTabSpaceActivity(wc);
  }
  model->ActivateTabAt(*idx);
}

void SetPopoverSiteMenuCallback(content::WebContents *web_contents,
                                PopoverSiteMenuCallback cb) {
  if (!web_contents) {
    return;
  }
  if (!cb) {
    web_contents->RemoveUserData(kPopoverSiteMenuUserDataKey);
    return;
  }
  web_contents->SetUserData(
      kPopoverSiteMenuUserDataKey,
      std::make_unique<PopoverSiteMenuUserData>(std::move(cb)));
}

void SetPopoverDismissAllCallback(content::WebContents *web_contents,
                                  base::RepeatingClosure cb) {
  if (!web_contents) {
    return;
  }
  if (!cb) {
    web_contents->RemoveUserData(kPopoverDismissAllUserDataKey);
    return;
  }
  web_contents->SetUserData(
      kPopoverDismissAllUserDataKey,
      std::make_unique<PopoverDismissAllUserData>(std::move(cb)));
}

} // namespace ass_webui
