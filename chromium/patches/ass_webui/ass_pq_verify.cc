// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pq_verify.h"

#include <algorithm>
#include <array>
#include <memory>
#include <utility>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/values.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/mldsa.h"
#include "third_party/boringssl/src/include/openssl/sha.h"
#include "third_party/boringssl/src/include/openssl/slhdsa.h"

namespace ass_webui {

namespace {

bool ParseVersionTuple(std::string_view v, std::vector<uint64_t>* out) {
  if (v.empty() || v.size() > 64) {
    return false;
  }
  if (v.starts_with('v') || v.starts_with('V')) {
    v.remove_prefix(1);
  }
  if (v.empty()) {
    return false;
  }
  // Strip optional pre-release/build suffix only after parsing core digits.
  if (size_t dash = v.find_first_of("-+"); dash != std::string_view::npos) {
    v = v.substr(0, dash);
  }
  std::vector<std::string_view> parts = base::SplitStringPiece(
      v, ".", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  if (parts.empty() || parts.size() > 5) {
    return false;
  }
  out->clear();
  for (std::string_view part : parts) {
    uint64_t val = 0;
    if (part.empty() || !base::StringToUint64(part, &val)) {
      return false;
    }
    out->push_back(val);
  }
  return true;
}

}  // namespace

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

std::optional<int> CompareAppVersions(std::string_view a, std::string_view b) {
  std::vector<uint64_t> va;
  std::vector<uint64_t> vb;
  if (!ParseVersionTuple(a, &va) || !ParseVersionTuple(b, &vb)) {
    return std::nullopt;
  }
  const size_t n = std::max(va.size(), vb.size());
  va.resize(n, 0);
  vb.resize(n, 0);
  for (size_t i = 0; i < n; ++i) {
    if (va[i] < vb[i]) {
      return -1;
    }
    if (va[i] > vb[i]) {
      return 1;
    }
  }
  return 0;
}

bool IsLoopbackUpdateHost(std::string_view host) {
  return host == "127.0.0.1" || host == "localhost" || host == "::1" ||
         host == "[::1]";
}

bool IsAllowedFeedUrl(const GURL& url, bool allow_loopback_http) {
  if (!url.is_valid() || url.has_username() || url.has_password()) {
    return false;
  }
  if (url.SchemeIs("https")) {
    return true;
  }
  return allow_loopback_http && url.SchemeIs("http") &&
         IsLoopbackUpdateHost(url.host());
}

std::optional<DualPqTrustRoot> ParseTrustRootJson(std::string_view raw_json,
                                                  std::string* err_out) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw_json, base::JSON_PARSE_RFC);
  const base::DictValue* dict = parsed ? parsed->GetIfDict() : nullptr;
  if (!dict) {
    if (err_out) {
      *err_out = "Test trust root JSON is malformed.";
    }
    return std::nullopt;
  }
  const std::string* schema = dict->FindString("schema");
  const std::string* key_id = dict->FindString("key_id");
  const std::string* mldsa_b64 = dict->FindString("ml_dsa_87_pub_b64");
  const std::string* slh_b64 = dict->FindString("slh_dsa_shake_256f_pub_b64");
  if (!schema || *schema != "ass-update-root-public-v1" || !key_id ||
      key_id->empty() || !mldsa_b64 || !slh_b64) {
    if (err_out) {
      *err_out = "Test trust root JSON is missing required fields.";
    }
    return std::nullopt;
  }
  std::optional<std::vector<uint8_t>> mldsa_pub =
      base::Base64Decode(*mldsa_b64);
  std::optional<std::vector<uint8_t>> slh_pub = base::Base64Decode(*slh_b64);
  if (!mldsa_pub || mldsa_pub->size() != MLDSA87_PUBLIC_KEY_BYTES ||
      !slh_pub || slh_pub->size() != SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES) {
    if (err_out) {
      *err_out = "Test trust root public key lengths are invalid.";
    }
    return std::nullopt;
  }
  DualPqTrustRoot root;
  root.key_id = *key_id;
  root.ml_dsa_87_pub = std::move(*mldsa_pub);
  root.slh_dsa_shake_256f_pub = std::move(*slh_pub);
  root.provisioned = true;
  return root;
}

VerifyResult VerifyDualPqEnvelope(std::string_view raw_envelope,
                                  const DualPqTrustRoot& root,
                                  int last_verified_epoch,
                                  std::string_view min_app_version,
                                  bool allow_loopback_http,
                                  base::Time now) {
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
  const auto ctx_span =
      base::as_byte_span(std::string_view(kManifestSigContext));
  if (MLDSA87_verify(mldsa_pub.get(), mldsa_sig->data(), mldsa_sig->size(),
                     payload_bytes->data(), payload_bytes->size(),
                     ctx_span.data(), ctx_span.size()) != 1) {
    res.code = "mldsa87_invalid";
    res.message = "ML-DSA-87 signature verification failed.";
    return res;
  }
  res.mldsa87_verified = true;

  // 2. Verify BoringSSL SLH-DSA-SHAKE-256f (FIPS 205 hash-based signature).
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

  const int64_t now_unix = now.InMillisecondsSinceUnixEpoch() / 1000;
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
    if (!IsAllowedFeedUrl(art_url, allow_loopback_http)) {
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
    if (name == "app_release" ||
        (name == "app_release_mac_arm64" && out.app_version.empty())) {
      out.app_version = va.version;
    }
    out.artifacts.push_back(std::move(va));
  }

  if (out.artifacts.empty()) {
    res.code = "empty_artifacts";
    res.message = "Signed manifest contains no verifiable artifacts.";
    return res;
  }

  if (!out.app_version.empty() && !min_app_version.empty()) {
    std::optional<int> cmp =
        CompareAppVersions(out.app_version, min_app_version);
    if (!cmp.has_value()) {
      res.code = "invalid_artifact_entry";
      res.message = "Manifest app_release version is malformed.";
      return res;
    }
    if (*cmp < 0) {
      res.code = "rollback_detected";
      res.message = base::StringPrintf(
          "Rollback rejected: manifest version %s is older than %s.",
          out.app_version.c_str(), std::string(min_app_version).c_str());
      return res;
    }
  }

  res.ok = true;
  res.code = "verified";
  res.manifest = std::move(out);
  return res;
}

}  // namespace ass_webui
