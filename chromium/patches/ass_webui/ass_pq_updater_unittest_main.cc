// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.
//
// Standalone unit test runner for Ass's Dual PQ update manifest verifier
// (`VerifyDualPqEnvelope`, `CompareAppVersions`, `ParseTrustRootJson`).

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#define ASS_TEST_CHECK(cond)                                            \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": "    \
                << #cond << "\n";                                       \
      std::exit(1);                                                     \
    }                                                                   \
  } while (0)

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/ass_webui/ass_pq_verify.h"
#include "third_party/boringssl/src/include/openssl/mldsa.h"
#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/slhdsa.h"

namespace {

struct TestKeypair {
  std::string key_id = "ass-unit-test-v1";
  std::vector<uint8_t> mldsa_seed;
  std::vector<uint8_t> slh_seed;
  ass_webui::DualPqTrustRoot root;
};

TestKeypair GenerateTestKeypair() {
  TestKeypair kp;
  std::array<uint8_t, MLDSA87_PUBLIC_KEY_BYTES> mldsa_pub{};
  std::array<uint8_t, MLDSA_SEED_BYTES> mldsa_seed{};
  auto mldsa_priv = std::make_unique<MLDSA87_private_key>();
  ASS_TEST_CHECK(MLDSA87_generate_key(mldsa_pub.data(), mldsa_seed.data(),
                                      mldsa_priv.get()) == 1);

  std::array<uint8_t, SLHDSA_SHAKE_256F_SEED_BYTES> slh_seed{};
  RAND_bytes(slh_seed.data(), slh_seed.size());
  std::array<uint8_t, SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES> slh_pub{};
  std::array<uint8_t, SLHDSA_SHAKE_256F_PRIVATE_KEY_BYTES> slh_priv{};
  SLHDSA_SHAKE_256F_generate_key_from_seed(slh_pub.data(), slh_priv.data(),
                                           slh_seed.data());

  kp.mldsa_seed.assign(mldsa_seed.begin(), mldsa_seed.end());
  kp.slh_seed.assign(slh_seed.begin(), slh_seed.end());

  base::DictValue pub_doc;
  pub_doc.Set("schema", "ass-update-root-public-v1");
  pub_doc.Set("key_id", kp.key_id);
  pub_doc.Set("ml_dsa_87_pub_b64", base::Base64Encode(mldsa_pub));
  pub_doc.Set("slh_dsa_shake_256f_pub_b64", base::Base64Encode(slh_pub));
  std::string pub_json;
  ASS_TEST_CHECK(base::JSONWriter::Write(pub_doc, &pub_json));
  std::string err;
  auto parsed_root = ass_webui::ParseTrustRootJson(pub_json, &err);
  ASS_TEST_CHECK(parsed_root.has_value());
  kp.root = std::move(*parsed_root);
  return kp;
}

std::string SignManifest(const TestKeypair& kp,
                         int epoch,
                         const std::string& version,
                         const std::string& url,
                         int64_t expires_unix) {
  base::DictValue art;
  art.Set("version", version);
  art.Set("url", url);
  art.Set("sha256",
          "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
  art.Set("size_bytes", 1048576.0);

  base::DictValue arts;
  arts.Set("app_release", std::move(art));

  base::DictValue man;
  man.Set("schema", "ass-update-manifest-v1");
  man.Set("channel", "official");
  man.Set("epoch", epoch);
  man.Set("expires_at_unix", static_cast<double>(expires_unix));
  man.Set("published_at", "2026-12-08T00:00:00Z");
  man.Set("artifacts", std::move(arts));

  std::string man_json;
  ASS_TEST_CHECK(base::JSONWriter::Write(man, &man_json));

  auto mldsa_priv = std::make_unique<MLDSA87_private_key>();
  ASS_TEST_CHECK(MLDSA87_private_key_from_seed(
                     mldsa_priv.get(), kp.mldsa_seed.data(),
                     kp.mldsa_seed.size()) == 1);
  std::array<uint8_t, SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES> slh_pub{};
  std::array<uint8_t, SLHDSA_SHAKE_256F_PRIVATE_KEY_BYTES> slh_priv{};
  SLHDSA_SHAKE_256F_generate_key_from_seed(slh_pub.data(), slh_priv.data(),
                                           kp.slh_seed.data());

  const auto msg_span = base::as_byte_span(man_json);
  const auto ctx_span =
      base::as_byte_span(std::string_view(ass_webui::kManifestSigContext));

  std::vector<uint8_t> mldsa_sig(MLDSA87_SIGNATURE_BYTES);
  ASS_TEST_CHECK(MLDSA87_sign(mldsa_sig.data(), mldsa_priv.get(),
                              msg_span.data(), msg_span.size(),
                              ctx_span.data(), ctx_span.size()) == 1);

  std::vector<uint8_t> slh_sig(SLHDSA_SHAKE_256F_SIGNATURE_BYTES);
  ASS_TEST_CHECK(SLHDSA_SHAKE_256F_sign(slh_sig.data(), slh_priv.data(),
                                        msg_span.data(), msg_span.size(),
                                        ctx_span.data(),
                                        ctx_span.size()) == 1);

  base::DictValue sigs;
  sigs.Set("ml_dsa_87_b64", base::Base64Encode(mldsa_sig));
  sigs.Set("slh_dsa_shake_256f_b64", base::Base64Encode(slh_sig));

  base::DictValue env;
  env.Set("schema", "ass-update-envelope-v1");
  env.Set("key_id", kp.key_id);
  env.Set("payload_b64", base::Base64Encode(msg_span));
  env.Set("signatures", std::move(sigs));

  std::string env_json;
  ASS_TEST_CHECK(base::JSONWriter::Write(env, &env_json));
  return env_json;
}

std::string FlipOneByteInBase64Field(const std::string& env_json,
                                     bool in_payload,
                                     const std::string& sig_key) {
  auto parsed = base::JSONReader::Read(env_json, base::JSON_PARSE_RFC);
  ASS_TEST_CHECK(parsed && parsed->is_dict());
  base::DictValue& env = parsed->GetDict();
  if (in_payload) {
    auto bytes = base::Base64Decode(*env.FindString("payload_b64"));
    ASS_TEST_CHECK(bytes && !bytes->empty());
    (*bytes)[0] ^= 0x01;
    env.Set("payload_b64", base::Base64Encode(*bytes));
  } else {
    base::DictValue* sigs = env.FindDict("signatures");
    ASS_TEST_CHECK(sigs);
    auto bytes = base::Base64Decode(*sigs->FindString(sig_key));
    ASS_TEST_CHECK(bytes && !bytes->empty());
    (*bytes)[12] ^= 0x01;
    sigs->Set(sig_key, base::Base64Encode(*bytes));
  }
  std::string out;
  ASS_TEST_CHECK(base::JSONWriter::Write(env, &out));
  return out;
}

}  // namespace

int main() {
  // 1. Semver comparison tests
  ASS_TEST_CHECK(*ass_webui::CompareAppVersions("0.1.0", "0.1.0") == 0);
  ASS_TEST_CHECK(*ass_webui::CompareAppVersions("0.1.1", "0.1.0") > 0);
  ASS_TEST_CHECK(*ass_webui::CompareAppVersions("0.2.0", "0.1.9") > 0);
  ASS_TEST_CHECK(*ass_webui::CompareAppVersions("0.0.9", "0.1.0") < 0);
  ASS_TEST_CHECK(!ass_webui::CompareAppVersions("bad.ver", "0.1.0").has_value());

  const TestKeypair kp = GenerateTestKeypair();
  const base::Time now = base::Time::FromSecondsSinceUnixEpoch(1796600000);
  const int64_t future_exp = 1796686400;

  // 2. Valid dual-PQ update manifest
  const std::string valid_env = SignManifest(
      kp, /*epoch=*/5, "0.1.1",
      "https://updates.assbrowser.com/releases/v0.1.1/Ass-0.1.1-arm64.zip",
      future_exp);
  auto res = ass_webui::VerifyDualPqEnvelope(valid_env, kp.root, /*last_epoch=*/4,
                                             "0.1.0", /*allow_loopback=*/false,
                                             now);
  ASS_TEST_CHECK(res.ok && res.mldsa87_verified && res.slhdsa_verified);
  ASS_TEST_CHECK(res.manifest->epoch == 5 && res.manifest->app_version == "0.1.1");

  // 3. Unprovisioned trust root must fail closed
  ass_webui::DualPqTrustRoot unprov;
  unprov.key_id = kp.key_id;
  unprov.provisioned = false;
  auto unprov_res = ass_webui::VerifyDualPqEnvelope(valid_env, unprov, 0, "0.1.0",
                                                    false, now);
  ASS_TEST_CHECK(!unprov_res.ok && unprov_res.code == "trust_root_unprovisioned");

  // 4. Tampered payload fails ML-DSA-87 verification
  const std::string tampered_payload =
      FlipOneByteInBase64Field(valid_env, /*in_payload=*/true, "");
  auto tamp_res = ass_webui::VerifyDualPqEnvelope(tampered_payload, kp.root, 0,
                                                  "0.1.0", false, now);
  ASS_TEST_CHECK(!tamp_res.ok && tamp_res.code == "mldsa87_invalid");

  // 5. Bad ML-DSA-87 signature rejected
  const std::string bad_mldsa =
      FlipOneByteInBase64Field(valid_env, /*in_payload=*/false, "ml_dsa_87_b64");
  auto mldsa_res = ass_webui::VerifyDualPqEnvelope(bad_mldsa, kp.root, 0,
                                                   "0.1.0", false, now);
  ASS_TEST_CHECK(!mldsa_res.ok && mldsa_res.code == "mldsa87_invalid");

  // 6. Bad SLH-DSA-SHAKE-256f signature rejected even when ML-DSA-87 passes
  const std::string bad_slh = FlipOneByteInBase64Field(
      valid_env, /*in_payload=*/false, "slh_dsa_shake_256f_b64");
  auto slh_res = ass_webui::VerifyDualPqEnvelope(bad_slh, kp.root, 0, "0.1.0",
                                                 false, now);
  ASS_TEST_CHECK(!slh_res.ok && slh_res.mldsa87_verified &&
                 !slh_res.slhdsa_verified && slh_res.code == "slhdsa_invalid");

  // 7. Epoch rollback rejected
  auto rb_epoch = ass_webui::VerifyDualPqEnvelope(valid_env, kp.root,
                                                  /*last_epoch=*/6, "0.1.0",
                                                  false, now);
  ASS_TEST_CHECK(!rb_epoch.ok && rb_epoch.code == "rollback_detected");

  // 8. Version rollback rejected even with higher epoch
  const std::string old_ver_env = SignManifest(
      kp, /*epoch=*/9, "0.0.9",
      "https://updates.assbrowser.com/releases/v0.0.9/Ass-0.0.9-arm64.zip",
      future_exp);
  auto rb_ver = ass_webui::VerifyDualPqEnvelope(old_ver_env, kp.root,
                                                /*last_epoch=*/5, "0.1.0",
                                                false, now);
  ASS_TEST_CHECK(!rb_ver.ok && rb_ver.code == "rollback_detected");

  // 9. Expired manifest rejected
  const std::string exp_env = SignManifest(
      kp, /*epoch=*/9, "0.2.0",
      "https://updates.assbrowser.com/releases/v0.2.0/Ass-0.2.0-arm64.zip",
      /*expires_unix=*/1796500000);
  auto exp_res = ass_webui::VerifyDualPqEnvelope(exp_env, kp.root, 0, "0.1.0",
                                                 false, now);
  ASS_TEST_CHECK(!exp_res.ok && exp_res.code == "manifest_expired");

  // 10. Non-HTTPS artifact URL rejected in production mode
  const std::string http_env = SignManifest(
      kp, /*epoch=*/9, "0.2.0", "http://127.0.0.1:8080/Ass.zip", future_exp);
  auto http_res = ass_webui::VerifyDualPqEnvelope(http_env, kp.root, 0, "0.1.0",
                                                  /*allow_loopback=*/false, now);
  ASS_TEST_CHECK(!http_res.ok && http_res.code == "invalid_artifact_url");

  std::cout << "ass_pq_updater_unittest: ALL 10 TESTS PASSED.\n";
  return 0;
}
