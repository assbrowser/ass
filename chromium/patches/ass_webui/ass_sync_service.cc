// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_sync_service.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/supports_user_data.h"
#include "base/time/time.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/load_flags.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "net/ssl/ssl_connection_status_flags.h"
#include "net/ssl/ssl_info.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/boringssl/src/include/openssl/aead.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/hkdf.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/mldsa.h"
#include "third_party/boringssl/src/include/openssl/mlkem.h"
#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/sha.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
#include "url/gurl.h"

extern "C" {
int32_t ass_sync_v2_seal_json(const char* req_ptr,
                              size_t req_len,
                              uint8_t** out_ptr,
                              size_t* out_len);
int32_t ass_sync_v2_open_and_merge_json(const char* req_ptr,
                                        size_t req_len,
                                        uint8_t** out_ptr,
                                        size_t* out_len);
int32_t ass_sync_pair_create_local_json(const char* req_ptr,
                                        size_t req_len,
                                        uint8_t** out_ptr,
                                        size_t* out_len);
int32_t ass_sync_pair_parse_local_json(const char* uri_ptr,
                                       size_t uri_len,
                                       uint8_t** out_ptr,
                                       size_t* out_len);
void ass_sync_bytes_free(uint8_t* ptr, size_t len);
}

namespace ass_webui {

namespace {

constexpr size_t kMaxSyncResponseBytes = 4 * 1024 * 1024 + 65536;
constexpr int kMaxConflictRetries = 4;
const void* const kAssSyncSessionKey = &kAssSyncSessionKey;

constexpr net::NetworkTrafficAnnotationTag kAssSyncTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("ass_e2ee_sync", R"(
      semantics {
        sender: "Ass E2EE Sync"
        description:
          "Synchronizes end-to-end encrypted browser state (Vault v2: "
          "ChaCha20-Poly1305 with random 256-bit key wrapped via Argon2id) "
          "against the user's configured self-hosted sync server."
        trigger: "Explicit user sync action in ass://settings."
        data: "Opaque client-encrypted VaultEnvelope JSON and Bearer token."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Off unless the user configures a sync server URL."
      })");

void CleanseString(std::string& s) {
  if (!s.empty()) {
    OPENSSL_cleanse(s.data(), s.size());
    s.clear();
  }
}

std::string DescribeSslTransport(const network::mojom::URLResponseHead* head,
                                 const GURL& url) {
  if (!url.SchemeIsCryptographic()) {
    return "HTTP (loopback)";
  }
  if (!head || !head->ssl_info.has_value() || !head->ssl_info->is_valid()) {
    return "TLS";
  }
  const net::SSLInfo& ssl = *head->ssl_info;
  std::string proto = "TLS";
  switch (net::SSLConnectionStatusToVersion(ssl.connection_status)) {
    case net::SSL_CONNECTION_VERSION_QUIC:
      proto = "QUIC (TLS 1.3)";
      break;
    case net::SSL_CONNECTION_VERSION_TLS1_3:
      proto = "TLS 1.3";
      break;
    case net::SSL_CONNECTION_VERSION_TLS1_2:
      proto = "TLS 1.2";
      break;
    default:
      break;
  }
  std::string group;
  if (ssl.key_exchange_group != 0) {
    if (const char* name = SSL_get_group_name(ssl.key_exchange_group);
        name && *name) {
      group = name;
    }
  }
  const char* cipher = nullptr;
  const char* mac = nullptr;
  const char* kx = nullptr;
  bool is_aead = false;
  bool is_tls13 = false;
  net::SSLCipherSuiteToStrings(
      &kx, &cipher, &mac, &is_aead, &is_tls13,
      net::SSLConnectionStatusToCipherSuite(ssl.connection_status));

  std::string out = proto;
  if (!group.empty()) {
    out += " · " + group;
  }
  if (cipher && *cipher) {
    out += " · " + std::string(cipher);
  }
  return out;
}

std::string ComputePqSas(const uint8_t* a,
                         size_t a_len,
                         const uint8_t* b,
                         size_t b_len) {
  SHA256_CTX ctx;
  SHA256_Init(&ctx);
  static constexpr char kDomain[] = "ass-pq-pair-v1-sas";
  SHA256_Update(&ctx, kDomain, sizeof(kDomain));
  SHA256_Update(&ctx, a, a_len);
  SHA256_Update(&ctx, b, b_len);
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256_Final(digest, &ctx);
  uint32_t v = (uint32_t(digest[0]) << 24) | (uint32_t(digest[1]) << 16) |
               (uint32_t(digest[2]) << 8) | uint32_t(digest[3]);
  return base::StringPrintf("%06u", v % 1000000u);
}

std::string FormatRustError(int32_t rc) {
  switch (rc) {
    case -1:
      return "invalid sync arguments (provide passphrase or pair device first)";
    case -2:
      return "sync payload exceeds size limit";
    case -3:
      return "invalid UTF-8 in sync payload";
    case -5:
      return "malformed sync vault payload";
    case -6:
      return "decryption failed (wrong passphrase or tampered vault)";
    case -7:
      return "rollback rejected (remote revision older than last seen)";
    default:
      return "internal sync crypto error";
  }
}

struct PendingPqPairing {
  MLKEM1024_private_key kem_priv;
  MLDSA87_private_key dsa_priv;
  std::array<uint8_t, MLKEM1024_PUBLIC_KEY_BYTES> kem_pub{};
  std::array<uint8_t, MLDSA87_PUBLIC_KEY_BYTES> dsa_pub{};
  std::array<uint8_t, 16> nonce{};
  bool active = false;

  void Clear() {
    OPENSSL_cleanse(&kem_priv, sizeof(kem_priv));
    OPENSSL_cleanse(&dsa_priv, sizeof(dsa_priv));
    OPENSSL_cleanse(kem_pub.data(), kem_pub.size());
    OPENSSL_cleanse(dsa_pub.data(), dsa_pub.size());
    OPENSSL_cleanse(nonce.data(), nonce.size());
    active = false;
  }

  ~PendingPqPairing() { Clear(); }
};

class SyncRunner;

class AssSyncSession final : public base::SupportsUserData::Data {
 public:
  AssSyncSession();
  ~AssSyncSession() override;

  static AssSyncSession* GetOrCreate(Profile* profile) {
    if (!profile) {
      return nullptr;
    }
    if (auto* existing = FromMutable(profile)) {
      return existing;
    }
    auto created = std::make_unique<AssSyncSession>();
    auto* ptr = created.get();
    profile->SetUserData(kAssSyncSessionKey, std::move(created));
    return ptr;
  }

  static AssSyncSession* FromMutable(Profile* profile) {
    if (!profile) {
      return nullptr;
    }
    return static_cast<AssSyncSession*>(
        profile->GetUserData(kAssSyncSessionKey));
  }

  static const AssSyncSession* From(const Profile* profile) {
    if (!profile) {
      return nullptr;
    }
    return static_cast<const AssSyncSession*>(
        profile->GetUserData(kAssSyncSessionKey));
  }

  // Ephemeral in-memory secrets (never written to plaintext prefs or logs).
  std::string vault_key_b64;
  std::string bearer_token;
  std::string salt_b64;
  std::string wrapped_key_nonce_b64;
  std::string wrapped_key_b64;
  uint32_t kdf_memory_kib = 0;
  uint32_t kdf_iterations = 0;
  uint32_t kdf_parallelism = 0;

  // Non-secret live telemetry for Settings UI.
  std::string last_tls;
  std::string last_kdf = "argon2id";
  PendingPqPairing pending_pq;
  std::unique_ptr<SyncRunner> active_runner;
};

base::DictValue BuildLocalSyncState(Profile* profile,
                                    const std::string& device_id) {
  base::DictValue state;
  state.Set("format", 1);

  if (profile) {
    AssThemeConfig theme_cfg = AssThemeConfig::FromProfile(profile);
    base::DictValue theme;
    theme.Set("ink", theme_cfg.ink_hex.value_or("#141413"));
    theme.Set("ground", theme_cfg.ground_hex.value_or("#f6f5f2"));
    theme.Set("radius", theme_cfg.radius);
    theme.Set("pattern", theme_cfg.pattern);
    theme.Set("shape", theme_cfg.shape);
    theme.Set("density", theme_cfg.density);
    base::DictValue stamp;
    stamp.Set("updated_ms",
              static_cast<int>(base::Time::Now().InMillisecondsSinceUnixEpoch() /
                               1000));
    stamp.Set("device_id", device_id);
    theme.Set("stamp", std::move(stamp));
    state.Set("theme", std::move(theme));
  }

  base::DictValue tabs;
  base::DictValue pinned_folders;
  base::DictValue pinned_parents;
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    const PrefService* prefs = profile->GetPrefs();
    const uint64_t stamp_ms =
        static_cast<uint64_t>(std::max<int64_t>(
            1, base::Time::Now().InMillisecondsSinceUnixEpoch()));
    base::DictValue common_stamp;
    common_stamp.Set("updated_ms", static_cast<double>(stamp_ms));
    common_stamp.Set("device_id", device_id);

    uint32_t tab_order = 0;
    for (const base::Value& v : LoadPinnedItems(prefs)) {
      const base::DictValue* d = v.GetIfDict();
      const std::string* id = d ? d->FindString("id") : nullptr;
      const std::string* url = d ? d->FindString("url") : nullptr;
      if (!id || id->empty() || !url ||
          (!base::StartsWith(*url, "https://", base::CompareCase::INSENSITIVE_ASCII) &&
           !base::StartsWith(*url, "http://", base::CompareCase::INSENSITIVE_ASCII))) {
        continue;
      }
      const std::string* title = d->FindString("title");
      const std::string* sp = d->FindString("spaceId");
      base::DictValue tab;
      tab.Set("id", *id);
      tab.Set("url", *url);
      tab.Set("title", title ? *title : *id);
      tab.Set("pinned", true);
      tab.Set("workspace", sp ? *sp : "personal");
      tab.Set("order", static_cast<int>(tab_order));
      tab.Set("deleted", false);
      tab.Set("stamp", common_stamp.Clone());
      tabs.Set(*id, std::move(tab));

      if (const std::string* parent = d->FindString("parentId");
          parent && !parent->empty()) {
        base::DictValue pref;
        pref.Set("id", *id);
        pref.Set("parent_id", *parent);
        pref.Set("order", static_cast<int>(tab_order));
        pref.Set("stamp", common_stamp.Clone());
        pinned_parents.Set(*id, std::move(pref));
      }
      ++tab_order;
    }

    uint32_t folder_order = 0;
    auto collect_folders = [&](auto& self, const base::ListValue& nodes,
                               const std::string& parent_id) -> void {
      for (const base::Value& node : nodes) {
        const base::DictValue* fd = node.GetIfDict();
        const std::string* kind = fd ? fd->FindString("kind") : nullptr;
        const std::string* fid = fd ? fd->FindString("id") : nullptr;
        if (!fd || !kind || *kind != "folder" || !fid || fid->empty()) {
          continue;
        }
        base::DictValue folder;
        folder.Set("id", *fid);
        const std::string* title = fd->FindString("title");
        folder.Set("title", title ? *title : "Folder");
        const std::string* sp = fd->FindString("spaceId");
        folder.Set("workspace", sp ? *sp : "personal");
        folder.Set("parent_id", parent_id);
        folder.Set("order", static_cast<int>(folder_order++));
        folder.Set("expanded", fd->FindBool("expanded").value_or(true));
        folder.Set("deleted", false);
        folder.Set("stamp", common_stamp.Clone());
        pinned_folders.Set(*fid, std::move(folder));
        if (const base::ListValue* ch = fd->FindList("children")) {
          self(self, *ch, *fid);
        }
      }
    };
    collect_folders(collect_folders, LoadPinnedTree(prefs), std::string());
  }
  state.Set("tabs", std::move(tabs));
  if (!pinned_folders.empty()) {
    state.Set("pinned_folders", std::move(pinned_folders));
  }
  if (!pinned_parents.empty()) {
    state.Set("pinned_parents", std::move(pinned_parents));
  }
  return state;
}

void ApplyMergedPinnedStateToProfile(Profile* profile,
                                     const base::DictValue& merged_state) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  PrefService* prefs = profile->GetPrefs();
  const base::DictValue* tabs = merged_state.FindDict("tabs");
  const base::DictValue* folders = merged_state.FindDict("pinned_folders");
  const base::DictValue* parents = merged_state.FindDict("pinned_parents");
  if (!tabs && !folders) {
    return;
  }

  base::ListValue flat_nodes;
  if (folders) {
    for (const auto [fid, val] : *folders) {
      const base::DictValue* fd = val.GetIfDict();
      if (!fd || fd->FindBool("deleted").value_or(false)) {
        continue;
      }
      base::DictValue item;
      item.Set("id", fid);
      item.Set("kind", "folder");
      const std::string* title = fd->FindString("title");
      item.Set("title", (title && !title->empty()) ? *title : "Folder");
      const std::string* ws = fd->FindString("workspace");
      item.Set("spaceId", ws ? *ws : "personal");
      item.Set("expanded", fd->FindBool("expanded").value_or(true));
      if (const std::string* pid = fd->FindString("parent_id");
          pid && !pid->empty()) {
        item.Set("parentId", *pid);
      }
      flat_nodes.Append(std::move(item));
    }
  }
  if (tabs) {
    for (const auto [tid, val] : *tabs) {
      const base::DictValue* td = val.GetIfDict();
      if (!td || td->FindBool("deleted").value_or(false) ||
          !td->FindBool("pinned").value_or(false)) {
        continue;
      }
      const std::string* url = td->FindString("url");
      if (!url || url->empty()) {
        continue;
      }
      base::DictValue item;
      item.Set("id", tid);
      item.Set("kind", "tab");
      item.Set("url", *url);
      const std::string* title = td->FindString("title");
      item.Set("title", (title && !title->empty()) ? *title : "Pinned tab");
      const std::string* ws = td->FindString("workspace");
      item.Set("spaceId", ws ? *ws : "personal");
      if (parents) {
        if (const base::DictValue* pd = parents->FindDict(tid)) {
          if (const std::string* pid = pd->FindString("parent_id");
              pid && !pid->empty()) {
            item.Set("parentId", *pid);
          }
        }
      }
      flat_nodes.Append(std::move(item));
    }
  }
  if (!flat_nodes.empty()) {
    SavePinnedItems(prefs, flat_nodes);
  }
}

bool EnsureVaultKeyInSession(AssSyncSession* session) {
  if (!session) {
    return false;
  }
  if (!session->vault_key_b64.empty()) {
    return true;
  }
  uint8_t key[32];
  if (!RAND_bytes(key, sizeof(key))) {
    return false;
  }
  session->vault_key_b64 = base::Base64Encode(key);
  OPENSSL_cleanse(key, sizeof(key));
  return true;
}

bool DeriveRemoteWrapKey(base::span<const uint8_t> ss,
                         std::string_view pin,
                         base::span<const uint8_t> nonce,
                         base::span<uint8_t, 32> out_key) {
  std::vector<uint8_t> ikm;
  ikm.reserve(ss.size() + pin.size());
  ikm.insert(ikm.end(), ss.begin(), ss.end());
  ikm.insert(ikm.end(), pin.begin(), pin.end());
  static constexpr std::string_view kInfo = "ass-pq-pair-v1-wrap";
  const int ok = HKDF(out_key.data(), out_key.size(), EVP_sha256(), ikm.data(),
                      ikm.size(), nonce.data(), nonce.size(),
                      reinterpret_cast<const uint8_t*>(kInfo.data()),
                      kInfo.size());
  OPENSSL_cleanse(ikm.data(), ikm.size());
  return ok == 1;
}

std::vector<uint8_t> BuildPqReqTranscript(base::span<const uint8_t> kem_pub,
                                          base::span<const uint8_t> nonce,
                                          std::string_view device_id) {
  static constexpr std::string_view kTag = "ass-pq-pair-v1-init";
  std::vector<uint8_t> msg;
  msg.reserve(kTag.size() + 1 + kem_pub.size() + nonce.size() +
              device_id.size());
  msg.insert(msg.end(), kTag.begin(), kTag.end());
  msg.push_back(0);
  msg.insert(msg.end(), kem_pub.begin(), kem_pub.end());
  msg.insert(msg.end(), nonce.begin(), nonce.end());
  msg.insert(msg.end(), device_id.begin(), device_id.end());
  return msg;
}

std::vector<uint8_t> BuildPqRespTranscript(
    base::span<const uint8_t> kem_ct,
    base::span<const uint8_t> aead_nonce,
    base::span<const uint8_t> aead_ct,
    base::span<const uint8_t> receiver_kem_pub) {
  static constexpr std::string_view kTag = "ass-pq-pair-v1-resp";
  std::vector<uint8_t> msg;
  msg.reserve(kTag.size() + 1 + kem_ct.size() + aead_nonce.size() +
              aead_ct.size() + receiver_kem_pub.size());
  msg.insert(msg.end(), kTag.begin(), kTag.end());
  msg.push_back(0);
  msg.insert(msg.end(), kem_ct.begin(), kem_ct.end());
  msg.insert(msg.end(), aead_nonce.begin(), aead_nonce.end());
  msg.insert(msg.end(), aead_ct.begin(), aead_ct.end());
  msg.insert(msg.end(), receiver_kem_pub.begin(), receiver_kem_pub.end());
  return msg;
}

// Async state machine owned by `AssSyncSession`, executing GET -> open/merge
// -> seal -> PUT (with 409 conflict retry) over Chromium's BoringSSL
// URLLoaderFactory. Teardown of the Profile cancels any active loader and
// cleanses ephemeral credentials.
class SyncRunner {
 public:
  SyncRunner(Profile* profile,
             std::string server_url,
             std::string device_id,
             std::string passphrase,
             std::string bearer_token,
             SyncResultCallback callback)
      : profile_(profile),
        server_url_(std::move(server_url)),
        device_id_(std::move(device_id)),
        passphrase_(std::move(passphrase)),
        bearer_token_(std::move(bearer_token)),
        callback_(std::move(callback)) {
    while (!server_url_.empty() && server_url_.back() == '/') {
      server_url_.pop_back();
    }
    vault_url_ = GURL(server_url_ + "/v1/vault");
    local_state_ = BuildLocalSyncState(profile_, device_id_);
  }

  ~SyncRunner() {
    loader_.reset();
    CleanseString(passphrase_);
    CleanseString(bearer_token_);
  }

  void InvalidateProfile() {
    profile_ = nullptr;
    loader_.reset();
  }

  void Cancel(const std::string& message) {
    loader_.reset();
    profile_ = nullptr;
    if (callback_) {
      base::DictValue out;
      out.Set("ok", false);
      out.Set("error", message);
      std::move(callback_).Run(std::move(out));
    }
  }

  static void Start(Profile* profile,
                    std::string server_url,
                    std::string device_id,
                    std::string passphrase,
                    std::string bearer_token,
                    SyncResultCallback callback) {
    AssSyncSession* session = AssSyncSession::GetOrCreate(profile);
    if (!session) {
      base::DictValue err;
      err.Set("ok", false);
      err.Set("error", "profile unavailable");
      std::move(callback).Run(std::move(err));
      return;
    }
    if (session->active_runner) {
      session->active_runner->Cancel("sync superseded");
      session->active_runner.reset();
    }
    session->active_runner = std::make_unique<SyncRunner>(
        profile, std::move(server_url), std::move(device_id),
        std::move(passphrase), std::move(bearer_token), std::move(callback));
    session->active_runner->DoGet();
  }

 private:
  void FinishAndRelease(base::DictValue out) {
    Profile* p = profile_;
    profile_ = nullptr;
    auto cb = std::move(callback_);
    std::unique_ptr<SyncRunner> self_keep;
    if (p) {
      if (auto* session = AssSyncSession::FromMutable(p)) {
        if (session->active_runner.get() == this) {
          self_keep = std::move(session->active_runner);
        }
      }
    }
    if (cb) {
      std::move(cb).Run(std::move(out));
    }
  }

  void FinishError(std::string message) {
    base::DictValue out;
    out.Set("ok", false);
    out.Set("error", std::move(message));
    if (!last_tls_.empty()) {
      out.Set("tls", last_tls_);
    }
    FinishAndRelease(std::move(out));
  }

  void FinishSuccess(uint64_t rev, int merged_tabs) {
    if (profile_) {
      ApplyMergedPinnedStateToProfile(profile_, local_state_);
      if (PrefService* prefs = profile_->GetPrefs()) {
        prefs->SetInteger(kPrefSyncLastRevision, static_cast<int>(rev));
      }
      if (auto* session = AssSyncSession::GetOrCreate(profile_)) {
        session->last_tls = last_tls_;
        session->last_kdf = "argon2id";
        if (!bearer_token_.empty()) {
          session->bearer_token = bearer_token_;
        }
      }
    }
    base::DictValue out;
    out.Set("ok", true);
    out.Set("revision", static_cast<int>(rev));
    out.Set("format", 2);
    out.Set("kdf", "argon2id");
    out.Set("tls", last_tls_);
    out.Set("device_id", device_id_);
    out.Set("merged_tabs", merged_tabs);
    FinishAndRelease(std::move(out));
  }

  std::unique_ptr<network::SimpleURLLoader> MakeLoader(
      const std::string& method,
      const std::optional<std::string>& json_body) {
    auto req = std::make_unique<network::ResourceRequest>();
    req->url = vault_url_;
    req->method = method;
    req->credentials_mode = network::mojom::CredentialsMode::kOmit;
    req->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;
    req->headers.SetHeader(net::HttpRequestHeaders::kAuthorization,
                           "Bearer " + bearer_token_);
    auto loader =
        network::SimpleURLLoader::Create(std::move(req), kAssSyncTrafficAnnotation);
    loader->SetAllowHttpErrorResults(true);
    loader->SetURLLoaderFactoryOptions(
        network::mojom::kURLLoadOptionSendSSLInfoWithResponse);
    loader->SetTimeoutDuration(base::Seconds(15));
    if (json_body.has_value()) {
      loader->AttachStringForUpload(*json_body, "application/json");
    }
    return loader;
  }

  void DoGet() {
    if (!profile_) {
      FinishError("profile unavailable");
      return;
    }
    auto* partition = profile_->GetDefaultStoragePartition();
    if (!partition) {
      FinishError("network partition unavailable");
      return;
    }
    loader_ = MakeLoader("GET", std::nullopt);
    loader_->DownloadToString(
        partition->GetURLLoaderFactoryForBrowserProcess().get(),
        base::BindOnce(&SyncRunner::OnGetComplete, base::Unretained(this)),
        kMaxSyncResponseBytes);
  }

  void OnGetComplete(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("sync loader unavailable");
      return;
    }
    const int net_err = loader_->NetError();
    const auto* head = loader_->ResponseInfo();
    int status = 0;
    if (head && head->headers) {
      status = head->headers->response_code();
      last_tls_ = DescribeSslTransport(head, vault_url_);
    }
    loader_.reset();

    if (!profile_) {
      FinishError("profile unavailable");
      return;
    }
    if (status == 0) {
      FinishError("sync transport failed: " + net::ErrorToShortString(net_err));
      return;
    }

    auto* session = AssSyncSession::GetOrCreate(profile_);
    PrefService* prefs = profile_->GetPrefs();
    const uint64_t last_seen =
        prefs ? static_cast<uint64_t>(
                    std::max(0, prefs->GetInteger(kPrefSyncLastRevision)))
              : 0;

    if (status == 404) {
      if (last_seen > 0) {
        FinishError("rollback rejected (remote vault vanished)");
        return;
      }
      expected_revision_ = 0;
      DoPut();
      return;
    }
    if (status != 200 || !body.has_value()) {
      FinishError(base::StringPrintf("sync GET failed (HTTP %d)", status));
      return;
    }

    base::DictValue open_req;
    open_req.Set("envelope_json", *body);
    open_req.Set("local_state", local_state_.Clone());
    open_req.Set("last_seen_revision", static_cast<int>(last_seen));
    if (!passphrase_.empty()) {
      open_req.Set("passphrase", passphrase_);
    }
    if (session && !session->vault_key_b64.empty()) {
      open_req.Set("vault_key_b64", session->vault_key_b64);
    }

    std::optional<std::string> req_json = base::WriteJson(open_req);
    if (!req_json.has_value()) {
      FinishError("failed to encode sync open request");
      return;
    }

    uint8_t* out_ptr = nullptr;
    size_t out_len = 0;
    const int32_t rc = ass_sync_v2_open_and_merge_json(
        req_json->data(), req_json->size(), &out_ptr, &out_len);
    CleanseString(*req_json);
    if (rc != 0 || !out_ptr || out_len == 0) {
      if (out_ptr) {
        ass_sync_bytes_free(out_ptr, out_len);
      }
      FinishError(FormatRustError(rc));
      return;
    }

    std::string out_str(reinterpret_cast<const char*>(out_ptr), out_len);
    ass_sync_bytes_free(out_ptr, out_len);
    std::optional<base::DictValue> opened = base::JSONReader::ReadDict(
        out_str, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
    CleanseString(out_str);
    if (!opened.has_value()) {
      FinishError("invalid sync open output");
      return;
    }

    expected_revision_ =
        static_cast<uint64_t>(opened->FindDouble("revision").value_or(0));
    if (const base::DictValue* merged = opened->FindDict("merged_state")) {
      local_state_ = merged->Clone();
    }
    if (session) {
      if (const std::string* vk = opened->FindString("vault_key_b64");
          vk && !vk->empty()) {
        session->vault_key_b64 = *vk;
      }
      if (opened->FindInt("format").value_or(1) == 2) {
        if (const std::string* s = opened->FindString("salt_b64")) {
          session->salt_b64 = *s;
        }
        if (const std::string* n =
                opened->FindString("wrapped_key_nonce_b64")) {
          session->wrapped_key_nonce_b64 = *n;
        }
        if (const std::string* w = opened->FindString("wrapped_key_b64")) {
          session->wrapped_key_b64 = *w;
        }
        session->kdf_memory_kib =
            static_cast<uint32_t>(opened->FindInt("kdf_memory_kib").value_or(0));
        session->kdf_iterations =
            static_cast<uint32_t>(opened->FindInt("kdf_iterations").value_or(0));
        session->kdf_parallelism = static_cast<uint32_t>(
            opened->FindInt("kdf_parallelism").value_or(0));
      }
    }
    DoPut();
  }

  void DoPut() {
    if (!profile_) {
      FinishError("profile unavailable");
      return;
    }
    auto* session = AssSyncSession::GetOrCreate(profile_);
    base::DictValue seal_req;
    seal_req.Set("state", local_state_.Clone());
    seal_req.Set("device_id", device_id_);
    seal_req.Set("expected_revision", static_cast<int>(expected_revision_));
    if (!passphrase_.empty()) {
      seal_req.Set("passphrase", passphrase_);
    }
    if (session && !session->vault_key_b64.empty()) {
      seal_req.Set("vault_key_b64", session->vault_key_b64);
    }
    if (session && !session->salt_b64.empty() &&
        !session->wrapped_key_nonce_b64.empty() &&
        !session->wrapped_key_b64.empty()) {
      seal_req.Set("salt_b64", session->salt_b64);
      seal_req.Set("wrapped_key_nonce_b64", session->wrapped_key_nonce_b64);
      seal_req.Set("wrapped_key_b64", session->wrapped_key_b64);
      if (session->kdf_memory_kib > 0) {
        seal_req.Set("kdf_memory_kib", static_cast<int>(session->kdf_memory_kib));
      }
      if (session->kdf_iterations > 0) {
        seal_req.Set("kdf_iterations", static_cast<int>(session->kdf_iterations));
      }
      if (session->kdf_parallelism > 0) {
        seal_req.Set("kdf_parallelism",
                     static_cast<int>(session->kdf_parallelism));
      }
    }

    std::optional<std::string> req_json = base::WriteJson(seal_req);
    if (!req_json.has_value()) {
      FinishError("failed to encode sync seal request");
      return;
    }

    uint8_t* out_ptr = nullptr;
    size_t out_len = 0;
    const int32_t rc = ass_sync_v2_seal_json(req_json->data(), req_json->size(),
                                             &out_ptr, &out_len);
    CleanseString(*req_json);
    if (rc != 0 || !out_ptr || out_len == 0) {
      if (out_ptr) {
        ass_sync_bytes_free(out_ptr, out_len);
      }
      FinishError(FormatRustError(rc));
      return;
    }

    std::string out_str(reinterpret_cast<const char*>(out_ptr), out_len);
    ass_sync_bytes_free(out_ptr, out_len);
    std::optional<base::DictValue> sealed = base::JSONReader::ReadDict(
        out_str, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
    CleanseString(out_str);
    if (!sealed.has_value()) {
      FinishError("invalid sync seal output");
      return;
    }

    if (session) {
      if (const std::string* vk = sealed->FindString("vault_key_b64");
          vk && !vk->empty()) {
        session->vault_key_b64 = *vk;
      }
      if (const std::string* s = sealed->FindString("salt_b64")) {
        session->salt_b64 = *s;
      }
      if (const std::string* n = sealed->FindString("wrapped_key_nonce_b64")) {
        session->wrapped_key_nonce_b64 = *n;
      }
      if (const std::string* w = sealed->FindString("wrapped_key_b64")) {
        session->wrapped_key_b64 = *w;
      }
      session->kdf_memory_kib =
          static_cast<uint32_t>(sealed->FindInt("kdf_memory_kib").value_or(0));
      session->kdf_iterations =
          static_cast<uint32_t>(sealed->FindInt("kdf_iterations").value_or(0));
      session->kdf_parallelism =
          static_cast<uint32_t>(sealed->FindInt("kdf_parallelism").value_or(0));
    }

    const std::string* put_body = sealed->FindString("put_request_json");
    if (!put_body || put_body->empty()) {
      FinishError("missing put_request_json");
      return;
    }

    if (!profile_) {
      FinishError("profile unavailable");
      return;
    }
    auto* partition = profile_->GetDefaultStoragePartition();
    if (!partition) {
      FinishError("network partition unavailable");
      return;
    }
    loader_ = MakeLoader("PUT", *put_body);
    loader_->DownloadToString(
        partition->GetURLLoaderFactoryForBrowserProcess().get(),
        base::BindOnce(&SyncRunner::OnPutComplete, base::Unretained(this)),
        kMaxSyncResponseBytes);
  }

  void OnPutComplete(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("sync loader unavailable");
      return;
    }
    const int net_err = loader_->NetError();
    const auto* head = loader_->ResponseInfo();
    int status = 0;
    if (head && head->headers) {
      status = head->headers->response_code();
      last_tls_ = DescribeSslTransport(head, vault_url_);
    }
    loader_.reset();

    if (status == 0) {
      FinishError("sync PUT transport failed: " +
                  net::ErrorToShortString(net_err));
      return;
    }
    if (status == 409 && conflict_retries_ < kMaxConflictRetries) {
      conflict_retries_++;
      DoGet();
      return;
    }
    if (status != 200 || !body.has_value()) {
      FinishError(base::StringPrintf("sync PUT failed (HTTP %d)", status));
      return;
    }
    std::optional<base::DictValue> stored = base::JSONReader::ReadDict(
        *body, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
    const uint64_t new_rev =
        stored ? static_cast<uint64_t>(stored->FindDouble("revision").value_or(0))
               : 0;
    if (new_rev != expected_revision_ + 1) {
      FinishError("rollback rejected (unexpected revision from server)");
      return;
    }
    int merged_tabs = 0;
    if (const base::DictValue* tabs = local_state_.FindDict("tabs")) {
      merged_tabs = static_cast<int>(tabs->size());
    }
    FinishSuccess(new_rev, merged_tabs);
  }

  raw_ptr<Profile> profile_;
  std::string server_url_;
  GURL vault_url_;
  std::string device_id_;
  std::string passphrase_;
  std::string bearer_token_;
  SyncResultCallback callback_;

  base::DictValue local_state_;
  uint64_t expected_revision_ = 0;
  int conflict_retries_ = 0;
  std::string last_tls_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
};

AssSyncSession::AssSyncSession() = default;

AssSyncSession::~AssSyncSession() {
  if (active_runner) {
    active_runner->InvalidateProfile();
    active_runner.reset();
  }
  CleanseString(vault_key_b64);
  CleanseString(bearer_token);
  pending_pq.Clear();
}

}  // namespace

base::DictValue GetSyncStatusDict(Profile* profile) {
  base::DictValue out;
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  const int rev = prefs && prefs->FindPreference(kPrefSyncLastRevision)
                      ? std::max(0, prefs->GetInteger(kPrefSyncLastRevision))
                      : 0;
  const AssSyncSession* session = AssSyncSession::From(profile);
  out.Set("sync_last_revision", rev);
  out.Set("sync_last_tls", session ? session->last_tls : "");
  out.Set("sync_paired", session && !session->vault_key_b64.empty());
  out.Set("sync_kdf", session ? session->last_kdf : "argon2id");
  return out;
}

void RunBrowserSyncNow(Profile* profile,
                       std::string passphrase,
                       std::string bearer_token,
                       SyncResultCallback callback) {
  if (!profile || !profile->GetPrefs()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "profile unavailable");
    std::move(callback).Run(std::move(err));
    return;
  }
  PrefService* prefs = profile->GetPrefs();
  std::string server_url = prefs->GetString(kPrefSyncServerUrl);
  std::string canonical_url;
  if (server_url.empty() || !ValidateSyncServerUrl(server_url, &canonical_url)) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "configure a valid https:// or loopback sync server URL first");
    std::move(callback).Run(std::move(err));
    return;
  }
  auto* session = AssSyncSession::GetOrCreate(profile);
  std::string eff_token =
      bearer_token.empty() && session ? session->bearer_token : bearer_token;
  if (eff_token.empty()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "enter the sync server bearer token");
    std::move(callback).Run(std::move(err));
    return;
  }
  if (passphrase.empty() && (!session || session->vault_key_b64.empty())) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "enter your vault passphrase or pair a device first");
    std::move(callback).Run(std::move(err));
    return;
  }
  std::string device_id = prefs->GetString(kPrefSyncDeviceName);
  if (device_id.empty()) {
    device_id = "ass-mac";
  }
  SyncRunner::Start(profile, canonical_url, std::move(device_id),
                    std::move(passphrase), std::move(eff_token),
                    std::move(callback));
}

base::DictValue CreateLocalSyncPairing(Profile* profile,
                                       std::string_view bearer_token) {
  base::DictValue out;
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  auto* session = AssSyncSession::GetOrCreate(profile);
  if (!prefs || !session) {
    out.Set("ok", false);
    out.Set("error", "profile unavailable");
    return out;
  }
  std::string canonical_url;
  if (!ValidateSyncServerUrl(prefs->GetString(kPrefSyncServerUrl),
                             &canonical_url) ||
      canonical_url.empty()) {
    out.Set("ok", false);
    out.Set("error", "set a valid sync server URL before creating a pairing code");
    return out;
  }
  std::string tok = bearer_token.empty() ? session->bearer_token
                                         : std::string(bearer_token);
  if (tok.empty()) {
    out.Set("ok", false);
    out.Set("error", "enter the sync server bearer token to include in pairing");
    return out;
  }
  if (!EnsureVaultKeyInSession(session)) {
    out.Set("ok", false);
    out.Set("error", "failed to generate 256-bit vault key");
    return out;
  }
  session->bearer_token = tok;

  base::DictValue req;
  req.Set("server_url", canonical_url);
  req.Set("vault_key_b64", session->vault_key_b64);
  req.Set("bearer_token", tok);
  std::optional<std::string> req_json = base::WriteJson(req);
  if (!req_json.has_value()) {
    out.Set("ok", false);
    out.Set("error", "encoding error");
    return out;
  }

  uint8_t* out_ptr = nullptr;
  size_t out_len = 0;
  const int32_t rc = ass_sync_pair_create_local_json(
      req_json->data(), req_json->size(), &out_ptr, &out_len);
  CleanseString(*req_json);
  if (rc != 0 || !out_ptr || out_len == 0) {
    if (out_ptr) {
      ass_sync_bytes_free(out_ptr, out_len);
    }
    out.Set("ok", false);
    out.Set("error", "invalid pairing parameters");
    return out;
  }

  std::string res_str(reinterpret_cast<const char*>(out_ptr), out_len);
  ass_sync_bytes_free(out_ptr, out_len);
  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      res_str, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  CleanseString(res_str);
  if (!parsed.has_value()) {
    out.Set("ok", false);
    out.Set("error", "invalid pairing output");
    return out;
  }
  out.Set("ok", true);
  out.Set("uri", parsed->FindString("uri") ? *parsed->FindString("uri") : "");
  out.Set("sas_code",
          parsed->FindString("sas_code") ? *parsed->FindString("sas_code") : "");
  out.Set("server_url", canonical_url);
  return out;
}

base::DictValue ImportLocalSyncPairing(Profile* profile,
                                       std::string_view pairing_uri) {
  base::DictValue out;
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  auto* session = AssSyncSession::GetOrCreate(profile);
  if (!prefs || !session) {
    out.Set("ok", false);
    out.Set("error", "profile unavailable");
    return out;
  }

  uint8_t* out_ptr = nullptr;
  size_t out_len = 0;
  const int32_t rc = ass_sync_pair_parse_local_json(
      pairing_uri.data(), pairing_uri.size(), &out_ptr, &out_len);
  if (rc != 0 || !out_ptr || out_len == 0) {
    if (out_ptr) {
      ass_sync_bytes_free(out_ptr, out_len);
    }
    out.Set("ok", false);
    out.Set("error", "invalid or tampered pairing URI");
    return out;
  }

  std::string res_str(reinterpret_cast<const char*>(out_ptr), out_len);
  ass_sync_bytes_free(out_ptr, out_len);
  std::optional<base::DictValue> parsed = base::JSONReader::ReadDict(
      res_str, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  CleanseString(res_str);
  if (!parsed.has_value()) {
    out.Set("ok", false);
    out.Set("error", "malformed pairing bundle");
    return out;
  }

  const std::string* url = parsed->FindString("server_url");
  const std::string* vk = parsed->FindString("vault_key_b64");
  const std::string* tok = parsed->FindString("bearer_token");
  const std::string* sas = parsed->FindString("sas_code");
  std::string canonical_url;
  if (!url || !vk || !tok || !ValidateSyncServerUrl(*url, &canonical_url)) {
    out.Set("ok", false);
    out.Set("error", "invalid pairing server URL or key");
    return out;
  }

  prefs->SetString(kPrefSyncServerUrl, canonical_url);
  session->vault_key_b64 = *vk;
  session->bearer_token = *tok;
  out.Set("ok", true);
  out.Set("server_url", canonical_url);
  out.Set("sas_code", sas ? *sas : "");
  out.Set("paired", true);
  return out;
}

base::DictValue StartRemotePqSyncPairing(Profile* profile) {
  base::DictValue out;
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  auto* session = AssSyncSession::GetOrCreate(profile);
  if (!prefs || !session) {
    out.Set("ok", false);
    out.Set("error", "profile unavailable");
    return out;
  }

  session->pending_pq.Clear();
  uint8_t kem_seed[MLKEM_SEED_BYTES];
  uint8_t dsa_seed[MLDSA_SEED_BYTES];
  MLKEM1024_generate_key(session->pending_pq.kem_pub.data(), kem_seed,
                         &session->pending_pq.kem_priv);
  const int dsa_ok = MLDSA87_generate_key(session->pending_pq.dsa_pub.data(),
                                          dsa_seed, &session->pending_pq.dsa_priv);
  OPENSSL_cleanse(kem_seed, sizeof(kem_seed));
  OPENSSL_cleanse(dsa_seed, sizeof(dsa_seed));
  if (dsa_ok != 1 ||
      !RAND_bytes(session->pending_pq.nonce.data(),
                  session->pending_pq.nonce.size())) {
    session->pending_pq.Clear();
    out.Set("ok", false);
    out.Set("error", "BoringSSL ML-KEM-1024/ML-DSA-87 key generation failed");
    return out;
  }

  std::string device_id = prefs->GetString(kPrefSyncDeviceName);
  if (device_id.empty()) {
    device_id = "ass-mac";
  }
  std::vector<uint8_t> transcript = BuildPqReqTranscript(
      session->pending_pq.kem_pub, session->pending_pq.nonce, device_id);

  std::array<uint8_t, MLDSA87_SIGNATURE_BYTES> sig{};
  if (MLDSA87_sign(sig.data(), &session->pending_pq.dsa_priv, transcript.data(),
                   transcript.size(), nullptr, 0) != 1) {
    session->pending_pq.Clear();
    out.Set("ok", false);
    out.Set("error", "ML-DSA-87 signing failed");
    return out;
  }
  session->pending_pq.active = true;

  base::DictValue payload;
  payload.Set("type", "ass-pq-pair-req-v1");
  payload.Set("alg", "ML-KEM-1024+ML-DSA-87");
  payload.Set("device_id", device_id);
  payload.Set("kem_pk_b64", base::Base64Encode(session->pending_pq.kem_pub));
  payload.Set("dsa_pk_b64", base::Base64Encode(session->pending_pq.dsa_pub));
  payload.Set("nonce_b64", base::Base64Encode(session->pending_pq.nonce));
  payload.Set("sig_b64", base::Base64Encode(sig));

  std::optional<std::string> json = base::WriteJson(payload);
  if (!json.has_value()) {
    session->pending_pq.Clear();
    out.Set("ok", false);
    out.Set("error", "encoding error");
    return out;
  }

  out.Set("ok", true);
  out.Set("alg", "ML-KEM-1024 + ML-DSA-87");
  out.Set("request_b64", base::Base64Encode(*json));
  out.Set("sas_code", ComputePqSas(session->pending_pq.kem_pub.data(),
                                   session->pending_pq.kem_pub.size(),
                                   session->pending_pq.dsa_pub.data(),
                                   session->pending_pq.dsa_pub.size()));
  return out;
}

base::DictValue RespondRemotePqSyncPairing(Profile* profile,
                                           std::string_view request_b64,
                                           std::string_view pairing_pin,
                                           std::string_view bearer_token) {
  base::DictValue out;
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  auto* session = AssSyncSession::GetOrCreate(profile);
  if (!prefs || !session) {
    out.Set("ok", false);
    out.Set("error", "profile unavailable");
    return out;
  }
  if (pairing_pin.size() < 6) {
    out.Set("ok", false);
    out.Set("error", "pairing PIN must be at least 6 characters");
    return out;
  }
  std::string canonical_url;
  if (!ValidateSyncServerUrl(prefs->GetString(kPrefSyncServerUrl),
                             &canonical_url) ||
      canonical_url.empty()) {
    out.Set("ok", false);
    out.Set("error", "configure a valid sync server URL first");
    return out;
  }
  std::string tok = bearer_token.empty() ? session->bearer_token
                                         : std::string(bearer_token);
  if (tok.empty()) {
    out.Set("ok", false);
    out.Set("error", "enter the sync server bearer token");
    return out;
  }
  if (!EnsureVaultKeyInSession(session)) {
    out.Set("ok", false);
    out.Set("error", "failed to generate 256-bit vault key");
    return out;
  }

  std::string req_json;
  if (!base::Base64Decode(base::TrimWhitespaceASCII(request_b64, base::TRIM_ALL),
                          &req_json)) {
    out.Set("ok", false);
    out.Set("error", "invalid base64 pairing request");
    return out;
  }
  std::optional<base::DictValue> req = base::JSONReader::ReadDict(
      req_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!req.has_value() ||
      req->FindString("type") == nullptr ||
      *req->FindString("type") != "ass-pq-pair-req-v1") {
    out.Set("ok", false);
    out.Set("error", "invalid PQ pairing request payload");
    return out;
  }

  auto decode_field = [&](const char* key) -> std::optional<std::vector<uint8_t>> {
    const std::string* s = req->FindString(key);
    if (!s) {
      return std::nullopt;
    }
    return base::Base64Decode(*s);
  };
  auto kem_pk_bytes = decode_field("kem_pk_b64");
  auto dsa_pk_bytes = decode_field("dsa_pk_b64");
  auto nonce_bytes = decode_field("nonce_b64");
  auto sig_bytes = decode_field("sig_b64");
  const std::string* peer_device = req->FindString("device_id");
  if (!kem_pk_bytes || kem_pk_bytes->size() != MLKEM1024_PUBLIC_KEY_BYTES ||
      !dsa_pk_bytes || dsa_pk_bytes->size() != MLDSA87_PUBLIC_KEY_BYTES ||
      !nonce_bytes || nonce_bytes->size() != 16 || !sig_bytes ||
      sig_bytes->size() != MLDSA87_SIGNATURE_BYTES || !peer_device) {
    out.Set("ok", false);
    out.Set("error", "malformed PQ pairing request fields");
    return out;
  }

  MLDSA87_public_key peer_dsa_pk;
  CBS dsa_cbs;
  CBS_init(&dsa_cbs, dsa_pk_bytes->data(), dsa_pk_bytes->size());
  if (MLDSA87_parse_public_key(&peer_dsa_pk, &dsa_cbs) != 1) {
    out.Set("ok", false);
    out.Set("error", "invalid peer ML-DSA-87 public key");
    return out;
  }
  std::vector<uint8_t> req_transcript =
      BuildPqReqTranscript(*kem_pk_bytes, *nonce_bytes, *peer_device);
  if (MLDSA87_verify(&peer_dsa_pk, sig_bytes->data(), sig_bytes->size(),
                     req_transcript.data(), req_transcript.size(), nullptr,
                     0) != 1) {
    out.Set("ok", false);
    out.Set("error", "ML-DSA-87 request signature verification failed");
    return out;
  }

  MLKEM1024_public_key peer_kem_pk;
  CBS kem_cbs;
  CBS_init(&kem_cbs, kem_pk_bytes->data(), kem_pk_bytes->size());
  if (MLKEM1024_parse_public_key(&peer_kem_pk, &kem_cbs) != 1) {
    out.Set("ok", false);
    out.Set("error", "invalid peer ML-KEM-1024 public key");
    return out;
  }

  std::array<uint8_t, MLKEM1024_CIPHERTEXT_BYTES> kem_ct{};
  std::array<uint8_t, MLKEM_SHARED_SECRET_BYTES> shared_secret{};
  MLKEM1024_encap(kem_ct.data(), shared_secret.data(), &peer_kem_pk);

  std::array<uint8_t, 32> wrap_key{};
  const bool kdf_ok = DeriveRemoteWrapKey(shared_secret, pairing_pin,
                                          *nonce_bytes, wrap_key);
  OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
  if (!kdf_ok) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    out.Set("ok", false);
    out.Set("error", "HKDF wrapping key derivation failed");
    return out;
  }

  base::DictValue secret_bundle;
  secret_bundle.Set("server_url", canonical_url);
  secret_bundle.Set("vault_key_b64", session->vault_key_b64);
  secret_bundle.Set("bearer_token", tok);
  std::optional<std::string> secret_pt = base::WriteJson(secret_bundle);
  if (!secret_pt.has_value()) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    out.Set("ok", false);
    out.Set("error", "failed to serialize pairing bundle");
    return out;
  }

  std::array<uint8_t, 12> aead_nonce{};
  if (!RAND_bytes(aead_nonce.data(), aead_nonce.size())) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    CleanseString(*secret_pt);
    out.Set("ok", false);
    out.Set("error", "RNG failure");
    return out;
  }

  EVP_AEAD_CTX aead_ctx;
  if (!EVP_AEAD_CTX_init(&aead_ctx, EVP_aead_chacha20_poly1305(),
                         wrap_key.data(), wrap_key.size(),
                         EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr)) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    CleanseString(*secret_pt);
    out.Set("ok", false);
    out.Set("error", "AEAD init failed");
    return out;
  }
  OPENSSL_cleanse(wrap_key.data(), wrap_key.size());

  std::vector<uint8_t> aead_ct(secret_pt->size() +
                               EVP_AEAD_max_overhead(EVP_aead_chacha20_poly1305()));
  size_t ct_len = 0;
  const int seal_ok = EVP_AEAD_CTX_seal(
      &aead_ctx, aead_ct.data(), &ct_len, aead_ct.size(), aead_nonce.data(),
      aead_nonce.size(), reinterpret_cast<const uint8_t*>(secret_pt->data()),
      secret_pt->size(), kem_ct.data(), kem_ct.size());
  EVP_AEAD_CTX_cleanup(&aead_ctx);
  CleanseString(*secret_pt);
  if (seal_ok != 1) {
    out.Set("ok", false);
    out.Set("error", "AEAD seal failed");
    return out;
  }
  aead_ct.resize(ct_len);

  // Authenticate response with an ephemeral ML-DSA-87 signature binding the
  // receiver's ML-KEM-1024 public key + ciphertext + AEAD payload.
  MLDSA87_private_key sender_dsa_priv;
  std::array<uint8_t, MLDSA87_PUBLIC_KEY_BYTES> sender_dsa_pub{};
  uint8_t sender_seed[MLDSA_SEED_BYTES];
  const int gen_ok = MLDSA87_generate_key(sender_dsa_pub.data(), sender_seed,
                                          &sender_dsa_priv);
  OPENSSL_cleanse(sender_seed, sizeof(sender_seed));
  std::vector<uint8_t> resp_transcript =
      BuildPqRespTranscript(kem_ct, aead_nonce, aead_ct, *kem_pk_bytes);
  std::array<uint8_t, MLDSA87_SIGNATURE_BYTES> resp_sig{};
  const int sign_ok =
      gen_ok == 1 ? MLDSA87_sign(resp_sig.data(), &sender_dsa_priv,
                                 resp_transcript.data(), resp_transcript.size(),
                                 nullptr, 0)
                  : 0;
  OPENSSL_cleanse(&sender_dsa_priv, sizeof(sender_dsa_priv));
  if (sign_ok != 1) {
    out.Set("ok", false);
    out.Set("error", "ML-DSA-87 response signing failed");
    return out;
  }

  base::DictValue resp;
  resp.Set("type", "ass-pq-pair-resp-v1");
  resp.Set("alg", "ML-KEM-1024+ML-DSA-87");
  resp.Set("kem_ct_b64", base::Base64Encode(kem_ct));
  resp.Set("aead_nonce_b64", base::Base64Encode(aead_nonce));
  resp.Set("aead_ct_b64", base::Base64Encode(aead_ct));
  resp.Set("sender_dsa_pk_b64", base::Base64Encode(sender_dsa_pub));
  resp.Set("sig_b64", base::Base64Encode(resp_sig));

  std::optional<std::string> resp_json = base::WriteJson(resp);
  if (!resp_json.has_value()) {
    out.Set("ok", false);
    out.Set("error", "encoding error");
    return out;
  }

  out.Set("ok", true);
  out.Set("alg", "ML-KEM-1024 + ML-DSA-87");
  out.Set("response_b64", base::Base64Encode(*resp_json));
  out.Set("sas_code", ComputePqSas(kem_pk_bytes->data(), kem_pk_bytes->size(),
                                   dsa_pk_bytes->data(), dsa_pk_bytes->size()));
  return out;
}

base::DictValue FinishRemotePqSyncPairing(Profile* profile,
                                          std::string_view response_b64,
                                          std::string_view pairing_pin) {
  base::DictValue out;
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  auto* session = AssSyncSession::GetOrCreate(profile);
  if (!prefs || !session || !session->pending_pq.active) {
    out.Set("ok", false);
    out.Set("error", "no active PQ pairing request; start pairing first");
    return out;
  }
  if (pairing_pin.size() < 6) {
    out.Set("ok", false);
    out.Set("error", "pairing PIN must be at least 6 characters");
    return out;
  }

  std::string resp_json;
  if (!base::Base64Decode(
          base::TrimWhitespaceASCII(response_b64, base::TRIM_ALL), &resp_json)) {
    out.Set("ok", false);
    out.Set("error", "invalid base64 pairing response");
    return out;
  }
  std::optional<base::DictValue> resp = base::JSONReader::ReadDict(
      resp_json, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!resp.has_value() || resp->FindString("type") == nullptr ||
      *resp->FindString("type") != "ass-pq-pair-resp-v1") {
    out.Set("ok", false);
    out.Set("error", "invalid PQ pairing response payload");
    return out;
  }

  auto decode_field = [&](const char* key) -> std::optional<std::vector<uint8_t>> {
    const std::string* s = resp->FindString(key);
    if (!s) {
      return std::nullopt;
    }
    return base::Base64Decode(*s);
  };
  auto kem_ct = decode_field("kem_ct_b64");
  auto aead_nonce = decode_field("aead_nonce_b64");
  auto aead_ct = decode_field("aead_ct_b64");
  auto sender_dsa_pk_bytes = decode_field("sender_dsa_pk_b64");
  auto sig_bytes = decode_field("sig_b64");
  if (!kem_ct || kem_ct->size() != MLKEM1024_CIPHERTEXT_BYTES || !aead_nonce ||
      aead_nonce->size() != 12 || !aead_ct || aead_ct->size() < 16 ||
      !sender_dsa_pk_bytes ||
      sender_dsa_pk_bytes->size() != MLDSA87_PUBLIC_KEY_BYTES || !sig_bytes ||
      sig_bytes->size() != MLDSA87_SIGNATURE_BYTES) {
    out.Set("ok", false);
    out.Set("error", "malformed PQ pairing response fields");
    return out;
  }

  MLDSA87_public_key sender_dsa_pk;
  CBS dsa_cbs;
  CBS_init(&dsa_cbs, sender_dsa_pk_bytes->data(), sender_dsa_pk_bytes->size());
  if (MLDSA87_parse_public_key(&sender_dsa_pk, &dsa_cbs) != 1) {
    out.Set("ok", false);
    out.Set("error", "invalid sender ML-DSA-87 public key");
    return out;
  }
  std::vector<uint8_t> resp_transcript = BuildPqRespTranscript(
      *kem_ct, *aead_nonce, *aead_ct, session->pending_pq.kem_pub);
  if (MLDSA87_verify(&sender_dsa_pk, sig_bytes->data(), sig_bytes->size(),
                     resp_transcript.data(), resp_transcript.size(), nullptr,
                     0) != 1) {
    out.Set("ok", false);
    out.Set("error", "ML-DSA-87 response signature verification failed");
    return out;
  }

  std::array<uint8_t, MLKEM_SHARED_SECRET_BYTES> shared_secret{};
  if (MLKEM1024_decap(shared_secret.data(), kem_ct->data(), kem_ct->size(),
                      &session->pending_pq.kem_priv) != 1) {
    OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
    out.Set("ok", false);
    out.Set("error", "ML-KEM-1024 decapsulation failed");
    return out;
  }

  std::array<uint8_t, 32> wrap_key{};
  const bool kdf_ok = DeriveRemoteWrapKey(
      shared_secret, pairing_pin, session->pending_pq.nonce, wrap_key);
  OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
  if (!kdf_ok) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    out.Set("ok", false);
    out.Set("error", "HKDF wrapping key derivation failed");
    return out;
  }

  EVP_AEAD_CTX aead_ctx;
  if (!EVP_AEAD_CTX_init(&aead_ctx, EVP_aead_chacha20_poly1305(),
                         wrap_key.data(), wrap_key.size(),
                         EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr)) {
    OPENSSL_cleanse(wrap_key.data(), wrap_key.size());
    out.Set("ok", false);
    out.Set("error", "AEAD init failed");
    return out;
  }
  OPENSSL_cleanse(wrap_key.data(), wrap_key.size());

  std::string pt(aead_ct->size(), '\0');
  size_t pt_len = 0;
  const int open_ok = EVP_AEAD_CTX_open(
      &aead_ctx, reinterpret_cast<uint8_t*>(pt.data()), &pt_len, pt.size(),
      aead_nonce->data(), aead_nonce->size(), aead_ct->data(), aead_ct->size(),
      kem_ct->data(), kem_ct->size());
  EVP_AEAD_CTX_cleanup(&aead_ctx);
  if (open_ok != 1) {
    CleanseString(pt);
    out.Set("ok", false);
    out.Set("error", "wrong pairing PIN or corrupted response");
    return out;
  }
  pt.resize(pt_len);

  std::optional<base::DictValue> bundle =
      base::JSONReader::ReadDict(pt, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  CleanseString(pt);
  if (!bundle.has_value()) {
    out.Set("ok", false);
    out.Set("error", "malformed decrypted pairing bundle");
    return out;
  }

  const std::string* url = bundle->FindString("server_url");
  const std::string* vk = bundle->FindString("vault_key_b64");
  const std::string* tok = bundle->FindString("bearer_token");
  std::string canonical_url;
  if (!url || !vk || !tok || !ValidateSyncServerUrl(*url, &canonical_url)) {
    out.Set("ok", false);
    out.Set("error", "invalid server URL or vault key in pairing response");
    return out;
  }

  const std::string sas = ComputePqSas(session->pending_pq.kem_pub.data(),
                                       session->pending_pq.kem_pub.size(),
                                       session->pending_pq.dsa_pub.data(),
                                       session->pending_pq.dsa_pub.size());
  session->pending_pq.Clear();
  prefs->SetString(kPrefSyncServerUrl, canonical_url);
  session->vault_key_b64 = *vk;
  session->bearer_token = *tok;

  out.Set("ok", true);
  out.Set("alg", "ML-KEM-1024 + ML-DSA-87");
  out.Set("server_url", canonical_url);
  out.Set("sas_code", sas);
  out.Set("paired", true);
  return out;
}

}  // namespace ass_webui
