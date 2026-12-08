// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_PQ_VERIFY_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_PQ_VERIFY_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/time/time.h"
#include "url/gurl.h"

namespace ass_webui {

inline constexpr char kAssAppVersion[] = "0.1.0";
inline constexpr char kDefaultUpdateFeedUrl[] =
    "https://updates.assbrowser.com/v1/manifest.json";
inline constexpr char kManifestSigContext[] = "ass-update-manifest-v1";
inline constexpr char kEnvelopeSchema[] = "ass-update-envelope-v1";
inline constexpr char kManifestSchema[] = "ass-update-manifest-v1";
inline constexpr char kDefaultRootKeyId[] = "ass-root-2026-v1";
inline constexpr size_t kMaxEnvelopeBytes = 512 * 1024;
inline constexpr size_t kMaxInlineArtifactBytes = 256 * 1024;

struct DualPqTrustRoot {
  std::string key_id;
  std::vector<uint8_t> ml_dsa_87_pub;
  std::vector<uint8_t> slh_dsa_shake_256f_pub;
  bool provisioned = false;
};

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

bool IsValidLowerHexSha256(std::string_view hex);
std::string ComputeSha256LowerHex(std::string_view bytes);

// Compares dotted numeric semver strings (e.g., "0.1.0" vs "0.1.1").
// Returns -1 if a < b, 0 if equal, +1 if a > b, or std::nullopt if malformed.
std::optional<int> CompareAppVersions(std::string_view a, std::string_view b);

bool IsLoopbackUpdateHost(std::string_view host);
bool IsAllowedFeedUrl(const GURL& url, bool allow_loopback_http);

// Parses an `ass-update-root-public-v1` JSON document into a DualPqTrustRoot.
std::optional<DualPqTrustRoot> ParseTrustRootJson(std::string_view raw_json,
                                                  std::string* err_out);

// Verifies BOTH BoringSSL ML-DSA-87 (FIPS 204) and SLH-DSA-SHAKE-256f (FIPS
// 205) signatures with context `"ass-update-manifest-v1"`, expiry, monotonic
// epoch anti-rollback, monotonic semver anti-rollback against
// `min_app_version`, and artifact URL/SHA-256 validity.
VerifyResult VerifyDualPqEnvelope(std::string_view raw_envelope,
                                  const DualPqTrustRoot& root,
                                  int last_verified_epoch,
                                  std::string_view min_app_version,
                                  bool allow_loopback_http,
                                  base::Time now);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_PQ_VERIFY_H_
