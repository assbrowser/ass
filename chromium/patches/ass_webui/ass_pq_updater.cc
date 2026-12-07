// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pq_updater.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/time/time.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/features.h"
#include "net/base/load_flags.h"
#include "net/net_buildflags.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "net/ssl/ssl_connection_status_flags.h"
#include "net/ssl/ssl_info.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/mldsa.h"
#include "third_party/boringssl/src/include/openssl/sha.h"
#include "third_party/boringssl/src/include/openssl/slhdsa.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
#include "url/gurl.h"

#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
#include "net/cert/internal/trust_store_chrome.h"
#endif

namespace ass_webui {

namespace {

constexpr char kManifestSigContext[] = "ass-update-manifest-v1";
constexpr char kEnvelopeSchema[] = "ass-update-envelope-v1";
constexpr char kManifestSchema[] = "ass-update-manifest-v1";
constexpr char kDefaultRootKeyId[] = "ass-root-2026-v1";
constexpr size_t kMaxEnvelopeBytes = 512 * 1024;
constexpr size_t kMaxInlineArtifactBytes = 256 * 1024;

constexpr net::NetworkTrafficAnnotationTag kAssUpdaterTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("ass_dual_pq_updater", R"(
      semantics {
        sender: "Ass Dual PQ Updater"
        description:
          "Fetches the dual post-quantum signed (ML-DSA-87 + "
          "SLH-DSA-SHAKE-256f) update and trust-data manifest from "
          "updates.assbrowser.com only when explicitly triggered by the user."
        trigger: "Explicit user click on Check for updates in ass://settings."
        data: "None (static GET request with no cookies or user identifiers)."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Manual-only; never runs automatically on startup."
      })");

bool IsTestWindowMode() {
  const char* val = std::getenv("ASS_TEST_WINDOW");
  return val && std::string_view(val) == "invisible";
}

bool IsLoopbackHost(std::string_view host) {
  return host == "127.0.0.1" || host == "localhost" || host == "::1" ||
         host == "[::1]";
}

bool IsAllowedFeedUrl(const GURL& url) {
  if (!url.is_valid()) {
    return false;
  }
  if (url.SchemeIs("https")) {
    return true;
  }
  return IsTestWindowMode() && url.SchemeIs("http") &&
         IsLoopbackHost(url.host());
}

GURL ResolveFeedUrl() {
  const char* env_url = std::getenv("ASS_UPDATE_FEED_URL");
  if (env_url && *env_url != '\0') {
    GURL candidate(env_url);
    if (IsAllowedFeedUrl(candidate)) {
      return candidate;
    }
  }
  return GURL(kDefaultUpdateFeedUrl);
}

std::string DescribeUpdaterSsl(const network::mojom::URLResponseHead* head,
                               const GURL& url) {
  if (!url.SchemeIsCryptographic()) {
    return "HTTP (loopback test)";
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
    const char* name = SSL_get_group_name(ssl.key_exchange_group);
    if (name && *name != '\0') {
      group = name;
    }
  }
  const char* cipher = nullptr;
  const char* key_exchange = nullptr;
  const char* mac = nullptr;
  bool is_aead = false;
  bool is_tls13 = false;
  net::SSLCipherSuiteToStrings(
      &key_exchange, &cipher, &mac, &is_aead, &is_tls13,
      net::SSLConnectionStatusToCipherSuite(ssl.connection_status));

  std::string out = proto;
  if (!group.empty()) {
    out += " · " + group;
  }
  if (cipher && *cipher != '\0') {
    out += std::string(" · ") + cipher;
  }
  return out;
}

bool IsValidLowerHexSha256(std::string_view hex) {
  if (hex.size() != 64) {
    return false;
  }
  for (char c : hex) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::string ComputeSha256LowerHex(std::string_view bytes) {
  std::array<uint8_t, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
         digest.data());
  return base::ToLowerASCII(base::HexEncode(digest));
}

struct DualPqTrustRoot {
  std::string key_id;
  std::vector<uint8_t> ml_dsa_87_pub;
  std::vector<uint8_t> slh_dsa_shake_256f_pub;
  bool provisioned = false;
};

// Loads the pinned dual-PQ trust root. In normal builds, returns the compiled
// root key metadata (until the offline release HSM public keys are pinned for
// production updates.assbrowser.com, `provisioned` is false so forged envelopes
// fail closed). In isolated `ASS_TEST_WINDOW=invisible` test runs only,
// `ASS_UPDATE_TRUST_ROOT_JSON` may supply ephemeral test public keys generated
// by `ass_pq_sign keygen`.
std::optional<DualPqTrustRoot> LoadActiveTrustRoot(std::string* err_out) {
  if (IsTestWindowMode()) {
    const char* root_path = std::getenv("ASS_UPDATE_TRUST_ROOT_JSON");
    if (root_path && *root_path != '\0') {
      std::string raw;
      if (!base::ReadFileToStringWithMaxSize(base::FilePath(root_path), &raw,
                                             64 * 1024)) {
        *err_out = "Could not read test trust root JSON.";
        return std::nullopt;
      }
      std::optional<base::Value> parsed =
          base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
      const base::DictValue* dict = parsed ? parsed->GetIfDict() : nullptr;
      if (!dict) {
        *err_out = "Test trust root JSON is malformed.";
        return std::nullopt;
      }
      const std::string* schema = dict->FindString("schema");
      const std::string* key_id = dict->FindString("key_id");
      const std::string* mldsa_b64 = dict->FindString("ml_dsa_87_pub_b64");
      const std::string* slh_b64 =
          dict->FindString("slh_dsa_shake_256f_pub_b64");
      if (!schema || *schema != "ass-update-root-public-v1" || !key_id ||
          key_id->empty() || !mldsa_b64 || !slh_b64) {
        *err_out = "Test trust root JSON is missing required fields.";
        return std::nullopt;
      }
      std::optional<std::vector<uint8_t>> mldsa_pub =
          base::Base64Decode(*mldsa_b64);
      std::optional<std::vector<uint8_t>> slh_pub =
          base::Base64Decode(*slh_b64);
      if (!mldsa_pub || mldsa_pub->size() != MLDSA87_PUBLIC_KEY_BYTES ||
          !slh_pub || slh_pub->size() != SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES) {
        *err_out = "Test trust root public key lengths are invalid.";
        return std::nullopt;
      }
      DualPqTrustRoot root;
      root.key_id = *key_id;
      root.ml_dsa_87_pub = std::move(*mldsa_pub);
      root.slh_dsa_shake_256f_pub = std::move(*slh_pub);
      root.provisioned = true;
      return root;
    }
  }

  // Production offline signing keys for `updates.assbrowser.com` are provisioned
  // offline using `ass_pq_sign keygen` before release hosting goes live.
  // Until pinned here, verification fails closed (never accepts unsigned data).
  DualPqTrustRoot unprovisioned;
  unprovisioned.key_id = kDefaultRootKeyId;
  unprovisioned.provisioned = false;
  return unprovisioned;
}

struct VerifiedArtifact {
  std::string name;
  std::string version;
  GURL url;
  std::string sha256;
  int64_t size_bytes = 0;
};

struct VerifiedManifest {
  std::string key_id;
  std::string channel;
  int epoch = 0;
  std::string published_at;
  std::string app_version;
  std::vector<VerifiedArtifact> artifacts;
};

struct VerifyResult {
  bool ok = false;
  std::string code;
  std::string message;
  bool mldsa87_verified = false;
  bool slhdsa_verified = false;
  std::optional<VerifiedManifest> manifest;
};

VerifyResult VerifyDualPqEnvelope(std::string_view raw_envelope,
                                  const DualPqTrustRoot& root,
                                  int last_verified_epoch) {
  VerifyResult res;
  if (!root.provisioned) {
    res.code = "trust_root_unprovisioned";
    res.message =
        "Production trust root keys for updates.assbrowser.com are not yet "
        "pinned; refusing unverified update.";
    return res;
  }

  std::optional<base::Value> env_val =
      base::JSONReader::Read(raw_envelope, base::JSON_PARSE_RFC);
  const base::DictValue* env = env_val ? env_val->GetIfDict() : nullptr;
  if (!env) {
    res.code = "invalid_envelope_json";
    res.message = "Update envelope is not valid JSON.";
    return res;
  }

  const std::string* env_schema = env->FindString("schema");
  const std::string* key_id = env->FindString("key_id");
  const std::string* payload_b64 = env->FindString("payload_b64");
  const base::DictValue* sigs = env->FindDict("signatures");
  if (!env_schema || *env_schema != kEnvelopeSchema || !key_id ||
      !payload_b64 || !sigs) {
    res.code = "invalid_envelope_fields";
    res.message = "Update envelope is missing required schema or signatures.";
    return res;
  }
  if (*key_id != root.key_id) {
    res.code = "unknown_key_id";
    res.message = "Update envelope key_id does not match the pinned root key.";
    return res;
  }

  std::optional<std::vector<uint8_t>> payload_bytes =
      base::Base64Decode(*payload_b64);
  if (!payload_bytes || payload_bytes->empty() ||
      payload_bytes->size() > kMaxEnvelopeBytes) {
    res.code = "invalid_payload_b64";
    res.message = "Update manifest payload is empty or malformed.";
    return res;
  }

  // 1. Verify BoringSSL ML-DSA-87 (FIPS 204 Category 5 lattice signature).
  const std::string* mldsa_b64 = sigs->FindString("ml_dsa_87_b64");
  if (!mldsa_b64 || mldsa_b64->empty()) {
    res.code = "mldsa87_missing";
    res.message = "Manifest is missing required ML-DSA-87 signature.";
    return res;
  }
  std::optional<std::vector<uint8_t>> mldsa_sig =
      base::Base64Decode(*mldsa_b64);
  if (!mldsa_sig || mldsa_sig->size() != MLDSA87_SIGNATURE_BYTES) {
    res.code = "mldsa87_invalid";
    res.message = "ML-DSA-87 signature length is invalid.";
    return res;
  }
  auto mldsa_pub = std::make_unique<MLDSA87_public_key>();
  CBS pub_cbs;
  CBS_init(&pub_cbs, root.ml_dsa_87_pub.data(), root.ml_dsa_87_pub.size());
  if (!MLDSA87_parse_public_key(mldsa_pub.get(), &pub_cbs) ||
      CBS_len(&pub_cbs) != 0) {
    res.code = "trust_root_corrupt";
    res.message = "Pinned ML-DSA-87 root public key failed to parse.";
    return res;
  }
  const auto ctx_span = base::as_byte_span(std::string_view(kManifestSigContext));
  if (MLDSA87_verify(mldsa_pub.get(), mldsa_sig->data(), mldsa_sig->size(),
                     payload_bytes->data(), payload_bytes->size(),
                     ctx_span.data(), ctx_span.size()) != 1) {
    res.code = "mldsa87_invalid";
    res.message = "ML-DSA-87 signature verification failed.";
    return res;
  }
  res.mldsa87_verified = true;

  // 2. Verify BoringSSL SLH-DSA-SHAKE-256f (FIPS 205 hash-based signature).
  // BOTH signatures are strictly required so updates survive even a lattice break.
  const std::string* slh_b64 = sigs->FindString("slh_dsa_shake_256f_b64");
  if (!slh_b64 || slh_b64->empty()) {
    res.code = "slhdsa_missing";
    res.message =
        "Manifest is missing required SLH-DSA-SHAKE-256f hash-based signature.";
    return res;
  }
  std::optional<std::vector<uint8_t>> slh_sig = base::Base64Decode(*slh_b64);
  if (!slh_sig || slh_sig->size() != SLHDSA_SHAKE_256F_SIGNATURE_BYTES) {
    res.code = "slhdsa_invalid";
    res.message = "SLH-DSA-SHAKE-256f signature length is invalid.";
    return res;
  }
  if (root.slh_dsa_shake_256f_pub.size() !=
          SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES ||
      SLHDSA_SHAKE_256F_verify(
          slh_sig->data(), slh_sig->size(), root.slh_dsa_shake_256f_pub.data(),
          payload_bytes->data(), payload_bytes->size(), ctx_span.data(),
          ctx_span.size()) != 1) {
    res.code = "slhdsa_invalid";
    res.message = "SLH-DSA-SHAKE-256f signature verification failed.";
    return res;
  }
  res.slhdsa_verified = true;

  // 3. Parse verified manifest payload and enforce anti-rollback + expiry.
  const std::string_view payload_sv(
      reinterpret_cast<const char*>(payload_bytes->data()),
      payload_bytes->size());
  std::optional<base::Value> man_val =
      base::JSONReader::Read(payload_sv, base::JSON_PARSE_RFC);
  const base::DictValue* man = man_val ? man_val->GetIfDict() : nullptr;
  if (!man) {
    res.code = "invalid_manifest_json";
    res.message = "Signed manifest payload is not valid JSON.";
    return res;
  }
  const std::string* man_schema = man->FindString("schema");
  const std::string* channel = man->FindString("channel");
  std::optional<int> epoch = man->FindInt("epoch");
  std::optional<double> expires_at = man->FindDouble("expires_at_unix");
  const base::DictValue* artifacts = man->FindDict("artifacts");
  if (!man_schema || *man_schema != kManifestSchema || !channel ||
      channel->empty() || !epoch || *epoch <= 0 || !expires_at || !artifacts) {
    res.code = "invalid_manifest_fields";
    res.message = "Signed manifest is missing required metadata fields.";
    return res;
  }

  const int64_t now_unix =
      base::Time::Now().InMillisecondsSinceUnixEpoch() / 1000;
  if (static_cast<int64_t>(*expires_at) <= now_unix) {
    res.code = "manifest_expired";
    res.message = "Signed manifest has expired.";
    return res;
  }

  if (last_verified_epoch > 0 && *epoch < last_verified_epoch) {
    res.code = "rollback_detected";
    res.message = base::StringPrintf(
        "Rollback rejected: manifest epoch %d is older than verified epoch %d.",
        *epoch, last_verified_epoch);
    return res;
  }

  VerifiedManifest out;
  out.key_id = *key_id;
  out.channel = *channel;
  out.epoch = *epoch;
  if (const std::string* pub_at = man->FindString("published_at")) {
    out.published_at = *pub_at;
  }

  for (const auto [name, val] : *artifacts) {
    const base::DictValue* art = val.GetIfDict();
    if (!art) {
      res.code = "invalid_artifact_entry";
      res.message = "Manifest artifact entry is malformed.";
      return res;
    }
    const std::string* ver = art->FindString("version");
    const std::string* url_str = art->FindString("url");
    const std::string* sha = art->FindString("sha256");
    std::optional<double> size_d = art->FindDouble("size_bytes");
    if (!ver || ver->empty() || !url_str || !sha ||
        !IsValidLowerHexSha256(*sha) || !size_d || *size_d <= 0) {
      res.code = "invalid_artifact_entry";
      res.message = "Manifest artifact '" + name +
                    "' has an invalid version, URL, size, or SHA-256.";
      return res;
    }
    GURL art_url(*url_str);
    if (!IsAllowedFeedUrl(art_url)) {
      res.code = "invalid_artifact_url";
      res.message = "Manifest artifact '" + name + "' URL is not HTTPS.";
      return res;
    }
    VerifiedArtifact va;
    va.name = name;
    va.version = *ver;
    va.url = std::move(art_url);
    va.sha256 = *sha;
    va.size_bytes = static_cast<int64_t>(*size_d);
    if (name == "app_release") {
      out.app_version = va.version;
    }
    out.artifacts.push_back(std::move(va));
  }

  if (out.artifacts.empty()) {
    res.code = "empty_artifacts";
    res.message = "Signed manifest contains no verifiable artifacts.";
    return res;
  }

  res.ok = true;
  res.code = "verified";
  res.manifest = std::move(out);
  return res;
}

class DualPqUpdateCheckJob {
 public:
  DualPqUpdateCheckJob(Profile* profile,
                       DualPqTrustRoot root,
                       GURL feed_url,
                       UpdaterCheckCallback callback)
      : profile_(profile ? profile->GetWeakPtr() : nullptr),
        root_(std::move(root)),
        feed_url_(std::move(feed_url)),
        callback_(std::move(callback)) {}

  void Start() {
    if (!profile_ || profile_->IsOffTheRecord() ||
        !profile_->GetDefaultStoragePartition()) {
      FinishError("no_storage_partition",
                  "Network loader is unavailable for this profile.", false,
                  false);
      return;
    }
    factory_ = profile_->GetDefaultStoragePartition()
                   ->GetURLLoaderFactoryForBrowserProcess();
    if (!factory_) {
      FinishError("no_loader_factory", "URLLoaderFactory is unavailable.",
                  false, false);
      return;
    }

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = feed_url_;
    request->method = "GET";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kAssUpdaterTrafficAnnotation);
    loader_->SetAllowHttpErrorResults(true);
    loader_->SetTimeoutDuration(base::Seconds(15));
    loader_->SetURLLoaderFactoryOptions(
        network::mojom::kURLLoadOptionSendSSLInfoWithResponse);
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&DualPqUpdateCheckJob::OnManifestFetched,
                       base::Unretained(this)),
        kMaxEnvelopeBytes);
  }

 private:
  PrefService* OriginalProfilePrefs() const {
    if (!profile_) {
      return nullptr;
    }
    Profile* orig = profile_->GetOriginalProfile();
    return orig ? orig->GetPrefs() : profile_->GetPrefs();
  }

  void OnManifestFetched(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("network_error", "Update loader unavailable.", false, false);
      return;
    }
    const int net_err = loader_->NetError();
    int http_status = 0;
    const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
    if (head && head->headers) {
      http_status = head->headers->response_code();
    }
    tls_desc_ = DescribeUpdaterSsl(head, feed_url_);
    loader_.reset();

    if (!profile_) {
      FinishError("profile_unavailable", "Profile closed during update check.",
                  false, false);
      return;
    }
    if (net_err != net::OK || !body) {
      FinishError("network_error",
                  base::StringPrintf("Update feed unreachable (net error %d).",
                                     net_err),
                  false, false);
      return;
    }
    if (http_status != 200) {
      FinishError("http_error",
                  base::StringPrintf("Update feed returned HTTP %d.",
                                     http_status),
                  false, false);
      return;
    }

    const PrefService* prefs = OriginalProfilePrefs();
    const int last_epoch =
        prefs ? prefs->GetInteger(kPrefUpdaterLastEpoch) : 0;

    VerifyResult vr = VerifyDualPqEnvelope(*body, root_, last_epoch);
    if (!vr.ok || !vr.manifest) {
      FinishError(vr.code, vr.message, vr.mldsa87_verified, vr.slhdsa_verified);
      return;
    }

    manifest_ = std::move(*vr.manifest);

    // Collect small inline trust/shield artifacts (<= 256 KiB) to fetch and
    // SHA-256 verify before accepting the manifest.
    for (const auto& art : manifest_.artifacts) {
      if ((art.name == "shield_rules" || art.name == "trust_metadata" ||
           art.name == "crlset" || art.name == "ct_log_list") &&
          art.size_bytes <= static_cast<int64_t>(kMaxInlineArtifactBytes)) {
        pending_artifacts_.push_back(art);
      }
    }
    FetchNextArtifact();
  }

  void FetchNextArtifact() {
    if (next_artifact_idx_ >= pending_artifacts_.size()) {
      FinishSuccess();
      return;
    }
    if (!profile_ || !factory_) {
      FinishError("profile_unavailable", "Profile closed during artifact check.",
                  true, true);
      return;
    }
    const VerifiedArtifact& art = pending_artifacts_[next_artifact_idx_];
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = art.url;
    request->method = "GET";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kAssUpdaterTrafficAnnotation);
    loader_->SetAllowHttpErrorResults(true);
    loader_->SetTimeoutDuration(base::Seconds(15));
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&DualPqUpdateCheckJob::OnArtifactFetched,
                       base::Unretained(this)),
        kMaxInlineArtifactBytes + 1024);
  }

  void OnArtifactFetched(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("artifact_fetch_failed", "Update loader unavailable.", true,
                  true);
      return;
    }
    const int net_err = loader_->NetError();
    int http_status = 0;
    const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
    if (head && head->headers) {
      http_status = head->headers->response_code();
    }
    loader_.reset();

    const VerifiedArtifact& art = pending_artifacts_[next_artifact_idx_];
    if (net_err != net::OK || http_status != 200 || !body) {
      FinishError("artifact_fetch_failed",
                  "Failed to download signed artifact '" + art.name + "'.",
                  true, true);
      return;
    }
    if (static_cast<int64_t>(body->size()) != art.size_bytes) {
      FinishError("artifact_size_mismatch",
                  "Artifact '" + art.name +
                      "' byte size does not match signed manifest.",
                  true, true);
      return;
    }
    const std::string actual_sha = ComputeSha256LowerHex(*body);
    if (actual_sha != art.sha256) {
      FinishError("artifact_sha256_mismatch",
                  "Artifact '" + art.name +
                      "' SHA-256 digest does not match signed manifest.",
                  true, true);
      return;
    }
    ++artifacts_sha256_verified_;
    ++next_artifact_idx_;
    FetchNextArtifact();
  }

  void FinishSuccess() {
    const int64_t now_unix =
        base::Time::Now().InMillisecondsSinceUnixEpoch() / 1000;
    if (PrefService* prefs = OriginalProfilePrefs()) {
      prefs->SetInteger(kPrefUpdaterLastEpoch, manifest_.epoch);
      if (!manifest_.app_version.empty()) {
        prefs->SetString(kPrefUpdaterLastAppVersion, manifest_.app_version);
      }
      prefs->SetInt64(kPrefUpdaterLastCheckedUnix, now_unix);
      prefs->SetString(kPrefUpdaterLastTls, tls_desc_);
    }

    base::ListValue art_list;
    for (const auto& art : manifest_.artifacts) {
      base::DictValue item;
      item.Set("name", art.name);
      item.Set("version", art.version);
      item.Set("sha256", art.sha256);
      item.Set("sizeBytes", static_cast<double>(art.size_bytes));
      art_list.Append(std::move(item));
    }

    base::DictValue out;
    out.Set("ok", true);
    out.Set("code", "verified");
    out.Set("feedUrl", feed_url_.spec());
    out.Set("keyId", manifest_.key_id);
    out.Set("channel", manifest_.channel);
    out.Set("epoch", manifest_.epoch);
    out.Set("appVersion", manifest_.app_version);
    out.Set("publishedAt", manifest_.published_at);
    out.Set("mldsa87Verified", true);
    out.Set("slhdsaVerified", true);
    out.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    out.Set("artifactsCount", static_cast<int>(manifest_.artifacts.size()));
    out.Set("artifactsSha256Verified", artifacts_sha256_verified_);
    out.Set("artifacts", std::move(art_list));
    out.Set("tls", tls_desc_);
    out.Set("checkedUnix", static_cast<double>(now_unix));
    out.Set("mtc", GetMtcTrustStatusDict());
    out.Set("message",
            base::StringPrintf(
                "Verified epoch %d%s · ML-DSA-87 + SLH-DSA-SHAKE-256f · %s",
                manifest_.epoch,
                manifest_.app_version.empty()
                    ? ""
                    : (" · v" + manifest_.app_version).c_str(),
                tls_desc_.c_str()));

    auto cb = std::move(callback_);
    delete this;
    std::move(cb).Run(std::move(out));
  }

  void FinishError(std::string code,
                   std::string message,
                   bool mldsa_ok,
                   bool slh_ok) {
    base::DictValue out;
    out.Set("ok", false);
    out.Set("code", std::move(code));
    out.Set("message", std::move(message));
    out.Set("feedUrl", feed_url_.spec());
    out.Set("mldsa87Verified", mldsa_ok);
    out.Set("slhdsaVerified", slh_ok);
    out.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    out.Set("tls", tls_desc_);
    out.Set("mtc", GetMtcTrustStatusDict());

    auto cb = std::move(callback_);
    delete this;
    std::move(cb).Run(std::move(out));
  }

  base::WeakPtr<Profile> profile_;
  DualPqTrustRoot root_;
  GURL feed_url_;
  UpdaterCheckCallback callback_;
  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  std::string tls_desc_;
  VerifiedManifest manifest_;
  std::vector<VerifiedArtifact> pending_artifacts_;
  size_t next_artifact_idx_ = 0;
  int artifacts_sha256_verified_ = 0;
};

}  // namespace

base::DictValue GetMtcTrustStatusDict() {
  base::DictValue mtc;
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
  const bool enabled = base::FeatureList::IsEnabled(net::features::kVerifyMTCs);
  const int64_t crs_version = net::CompiledChromeRootStoreVersion();
  const int anchor_count = static_cast<int>(
      net::TrustStoreChrome::GetTrustedMtcCaIDsFromCompiledInRootStore()
          .size());
  mtc.Set("compiledIn", true);
  mtc.Set("enabled", enabled);
  mtc.Set("crsVersion", static_cast<double>(crs_version));
  mtc.Set("anchorCount", anchor_count);
  if (enabled && anchor_count > 0) {
    mtc.Set("summary",
            base::StringPrintf("Active · %d MTC anchors (CRS v%lld)",
                               anchor_count,
                               static_cast<long long>(crs_version)));
  } else {
    mtc.Set("summary",
            base::StringPrintf(
                "Compiled in (CRS v%lld) · awaiting Q1 2027 public CA anchors",
                static_cast<long long>(crs_version)));
  }
#else
  mtc.Set("compiledIn", false);
  mtc.Set("enabled", false);
  mtc.Set("crsVersion", 0);
  mtc.Set("anchorCount", 0);
  mtc.Set("summary", "Unavailable on this platform");
#endif
  return mtc;
}

base::DictValue GetUpdaterStatusDict(Profile* profile) {
  base::DictValue out;
  Profile* orig = profile ? profile->GetOriginalProfile() : nullptr;
  const PrefService* prefs =
      orig ? orig->GetPrefs() : (profile ? profile->GetPrefs() : nullptr);
  const GURL feed_url = ResolveFeedUrl();
  std::string root_err;
  std::optional<DualPqTrustRoot> root = LoadActiveTrustRoot(&root_err);

  out.Set("updater_feed_url", feed_url.spec());
  out.Set("updater_policy", "Dual PQ required: ML-DSA-87 + SLH-DSA-SHAKE-256f");
  out.Set("updater_root_key_id",
          root ? root->key_id : std::string(kDefaultRootKeyId));
  out.Set("updater_root_provisioned", root ? root->provisioned : false);
  out.Set("updater_last_epoch",
          prefs ? prefs->GetInteger(kPrefUpdaterLastEpoch) : 0);
  out.Set("updater_last_app_version",
          prefs ? prefs->GetString(kPrefUpdaterLastAppVersion) : std::string());
  out.Set("updater_last_checked_unix",
          prefs ? static_cast<double>(
                      prefs->GetInt64(kPrefUpdaterLastCheckedUnix))
                : 0.0);
  out.Set("updater_last_tls",
          prefs ? prefs->GetString(kPrefUpdaterLastTls) : std::string());
  out.Set("updater_mtc", GetMtcTrustStatusDict());
  return out;
}

void CheckForDualPqUpdates(Profile* profile, UpdaterCheckCallback callback) {
  std::string root_err;
  std::optional<DualPqTrustRoot> root = LoadActiveTrustRoot(&root_err);
  const GURL feed_url = ResolveFeedUrl();
  if (!profile || profile->IsOffTheRecord()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "profile_not_permitted");
    err.Set("message", "Update check requires a regular non-private profile.");
    err.Set("feedUrl", feed_url.spec());
    err.Set("mldsa87Verified", false);
    err.Set("slhdsaVerified", false);
    err.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    err.Set("mtc", GetMtcTrustStatusDict());
    std::move(callback).Run(std::move(err));
    return;
  }
  if (!root) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "trust_root_error");
    err.Set("message", root_err);
    err.Set("feedUrl", feed_url.spec());
    err.Set("mldsa87Verified", false);
    err.Set("slhdsaVerified", false);
    err.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    err.Set("mtc", GetMtcTrustStatusDict());
    std::move(callback).Run(std::move(err));
    return;
  }

  auto* job = new DualPqUpdateCheckJob(profile, std::move(*root), feed_url,
                                       std::move(callback));
  job->Start();
}

}  // namespace ass_webui
