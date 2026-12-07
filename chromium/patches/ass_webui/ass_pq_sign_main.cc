// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.
//
// Standalone offline dual post-quantum signing CLI (`ass_pq_sign`) for Ass's
// `updates.assbrowser.com` manifest feed. Uses BoringSSL's FIPS 204 ML-DSA-87
// and FIPS 205 SLH-DSA-SHAKE-256f with domain context `"ass-update-manifest-v1"`.
//
// Usage:
//   ass_pq_sign keygen <key_id> <out_private.json> <out_public.json>
//   ass_pq_sign sign <private.json> <manifest.json> <out_envelope.json>
//   ass_pq_sign verify <public.json> <envelope.json>

#include <sys/stat.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/mldsa.h"
#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/slhdsa.h"

namespace {

constexpr char kManifestSigContext[] = "ass-update-manifest-v1";

int DoKeygen(const std::string& key_id,
             const base::FilePath& priv_path,
             const base::FilePath& pub_path) {
  std::array<uint8_t, MLDSA87_PUBLIC_KEY_BYTES> mldsa_pub{};
  std::array<uint8_t, MLDSA_SEED_BYTES> mldsa_seed{};
  auto mldsa_priv = std::make_unique<MLDSA87_private_key>();
  if (MLDSA87_generate_key(mldsa_pub.data(), mldsa_seed.data(),
                           mldsa_priv.get()) != 1) {
    std::cerr << "MLDSA87_generate_key failed\n";
    return 1;
  }

  std::array<uint8_t, SLHDSA_SHAKE_256F_SEED_BYTES> slh_seed{};
  RAND_bytes(slh_seed.data(), slh_seed.size());
  std::array<uint8_t, SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES> slh_pub{};
  std::array<uint8_t, SLHDSA_SHAKE_256F_PRIVATE_KEY_BYTES> slh_priv{};
  SLHDSA_SHAKE_256F_generate_key_from_seed(slh_pub.data(), slh_priv.data(),
                                           slh_seed.data());

  base::DictValue priv_doc;
  priv_doc.Set("schema", "ass-update-root-private-v1");
  priv_doc.Set("key_id", key_id);
  priv_doc.Set("ml_dsa_87_seed_b64", base::Base64Encode(mldsa_seed));
  priv_doc.Set("ml_dsa_87_pub_b64", base::Base64Encode(mldsa_pub));
  priv_doc.Set("slh_dsa_shake_256f_seed_b64", base::Base64Encode(slh_seed));
  priv_doc.Set("slh_dsa_shake_256f_pub_b64", base::Base64Encode(slh_pub));

  base::DictValue pub_doc;
  pub_doc.Set("schema", "ass-update-root-public-v1");
  pub_doc.Set("key_id", key_id);
  pub_doc.Set("ml_dsa_87_pub_b64", base::Base64Encode(mldsa_pub));
  pub_doc.Set("slh_dsa_shake_256f_pub_b64", base::Base64Encode(slh_pub));

  OPENSSL_cleanse(mldsa_seed.data(), mldsa_seed.size());
  OPENSSL_cleanse(mldsa_priv.get(), sizeof(MLDSA87_private_key));
  OPENSSL_cleanse(slh_seed.data(), slh_seed.size());
  OPENSSL_cleanse(slh_priv.data(), slh_priv.size());

  std::string priv_json;
  std::string pub_json;
  if (!base::JSONWriter::WriteWithOptions(
          priv_doc, base::JSONWriter::OPTIONS_PRETTY_PRINT, &priv_json) ||
      !base::JSONWriter::WriteWithOptions(
          pub_doc, base::JSONWriter::OPTIONS_PRETTY_PRINT, &pub_json)) {
    std::cerr << "JSON serialization failed\n";
    return 1;
  }

  if (!base::WriteFile(priv_path, priv_json)) {
    std::cerr << "Failed to write private key file\n";
    return 1;
  }
  chmod(priv_path.value().c_str(), 0600);

  if (!base::WriteFile(pub_path, pub_json)) {
    std::cerr << "Failed to write public key file\n";
    return 1;
  }
  OPENSSL_cleanse(priv_json.data(), priv_json.size());
  return 0;
}

int DoSign(const base::FilePath& priv_path,
           const base::FilePath& manifest_path,
           const base::FilePath& out_path) {
  std::string priv_raw;
  std::string manifest_raw;
  if (!base::ReadFileToString(priv_path, &priv_raw) ||
      !base::ReadFileToString(manifest_path, &manifest_raw)) {
    std::cerr << "Failed to read input files\n";
    return 1;
  }
  std::optional<base::Value> priv_val =
      base::JSONReader::Read(priv_raw, base::JSON_PARSE_RFC);
  OPENSSL_cleanse(priv_raw.data(), priv_raw.size());
  const base::DictValue* priv = priv_val ? priv_val->GetIfDict() : nullptr;
  if (!priv) {
    std::cerr << "Invalid private key JSON\n";
    return 1;
  }
  const std::string* key_id = priv->FindString("key_id");
  const std::string* mldsa_seed_b64 = priv->FindString("ml_dsa_87_seed_b64");
  const std::string* slh_seed_b64 =
      priv->FindString("slh_dsa_shake_256f_seed_b64");
  if (!key_id || !mldsa_seed_b64 || !slh_seed_b64) {
    std::cerr << "Private key JSON missing required fields\n";
    return 1;
  }

  std::optional<std::vector<uint8_t>> mldsa_seed =
      base::Base64Decode(*mldsa_seed_b64);
  std::optional<std::vector<uint8_t>> slh_seed =
      base::Base64Decode(*slh_seed_b64);
  if (!mldsa_seed || mldsa_seed->size() != MLDSA_SEED_BYTES || !slh_seed ||
      slh_seed->size() != SLHDSA_SHAKE_256F_SEED_BYTES) {
    std::cerr << "Invalid private key seed sizes\n";
    return 1;
  }

  auto mldsa_priv = std::make_unique<MLDSA87_private_key>();
  if (MLDSA87_private_key_from_seed(mldsa_priv.get(), mldsa_seed->data(),
                                    mldsa_seed->size()) != 1) {
    std::cerr << "MLDSA87_private_key_from_seed failed\n";
    return 1;
  }
  std::array<uint8_t, SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES> slh_pub{};
  std::array<uint8_t, SLHDSA_SHAKE_256F_PRIVATE_KEY_BYTES> slh_priv{};
  SLHDSA_SHAKE_256F_generate_key_from_seed(slh_pub.data(), slh_priv.data(),
                                           slh_seed->data());

  const auto msg_span = base::as_byte_span(manifest_raw);
  const auto ctx_span = base::as_byte_span(std::string_view(kManifestSigContext));

  std::vector<uint8_t> mldsa_sig(MLDSA87_SIGNATURE_BYTES);
  if (MLDSA87_sign(mldsa_sig.data(), mldsa_priv.get(), msg_span.data(),
                   msg_span.size(), ctx_span.data(), ctx_span.size()) != 1) {
    std::cerr << "MLDSA87_sign failed\n";
    return 1;
  }

  std::vector<uint8_t> slh_sig(SLHDSA_SHAKE_256F_SIGNATURE_BYTES);
  if (SLHDSA_SHAKE_256F_sign(slh_sig.data(), slh_priv.data(), msg_span.data(),
                             msg_span.size(), ctx_span.data(),
                             ctx_span.size()) != 1) {
    std::cerr << "SLHDSA_SHAKE_256F_sign failed\n";
    return 1;
  }

  OPENSSL_cleanse(mldsa_seed->data(), mldsa_seed->size());
  OPENSSL_cleanse(slh_seed->data(), slh_seed->size());
  OPENSSL_cleanse(mldsa_priv.get(), sizeof(MLDSA87_private_key));
  OPENSSL_cleanse(slh_priv.data(), slh_priv.size());

  base::DictValue sigs;
  sigs.Set("ml_dsa_87_b64", base::Base64Encode(mldsa_sig));
  sigs.Set("slh_dsa_shake_256f_b64", base::Base64Encode(slh_sig));

  base::DictValue env;
  env.Set("schema", "ass-update-envelope-v1");
  env.Set("key_id", *key_id);
  env.Set("payload_b64", base::Base64Encode(msg_span));
  env.Set("signatures", std::move(sigs));

  std::string out_json;
  if (!base::JSONWriter::Write(env, &out_json) ||
      !base::WriteFile(out_path, out_json)) {
    std::cerr << "Failed to write signed envelope\n";
    return 1;
  }
  return 0;
}

int DoVerify(const base::FilePath& pub_path, const base::FilePath& env_path) {
  std::string pub_raw;
  std::string env_raw;
  if (!base::ReadFileToString(pub_path, &pub_raw) ||
      !base::ReadFileToString(env_path, &env_raw)) {
    std::cerr << "Failed to read input files\n";
    return 1;
  }
  std::optional<base::Value> pub_val =
      base::JSONReader::Read(pub_raw, base::JSON_PARSE_RFC);
  std::optional<base::Value> env_val =
      base::JSONReader::Read(env_raw, base::JSON_PARSE_RFC);
  const base::DictValue* pub = pub_val ? pub_val->GetIfDict() : nullptr;
  const base::DictValue* env = env_val ? env_val->GetIfDict() : nullptr;
  if (!pub || !env) {
    std::cerr << "Invalid JSON input\n";
    return 1;
  }
  const std::string* mldsa_pub_b64 = pub->FindString("ml_dsa_87_pub_b64");
  const std::string* slh_pub_b64 = pub->FindString("slh_dsa_shake_256f_pub_b64");
  const std::string* payload_b64 = env->FindString("payload_b64");
  const base::DictValue* sigs = env->FindDict("signatures");
  if (!mldsa_pub_b64 || !slh_pub_b64 || !payload_b64 || !sigs) {
    std::cerr << "Missing required fields\n";
    return 1;
  }
  const std::string* mldsa_sig_b64 = sigs->FindString("ml_dsa_87_b64");
  const std::string* slh_sig_b64 = sigs->FindString("slh_dsa_shake_256f_b64");
  if (!mldsa_sig_b64 || !slh_sig_b64) {
    std::cerr << "Missing required dual signatures\n";
    return 1;
  }

  auto mldsa_pub_bytes = base::Base64Decode(*mldsa_pub_b64);
  auto slh_pub_bytes = base::Base64Decode(*slh_pub_b64);
  auto payload = base::Base64Decode(*payload_b64);
  auto mldsa_sig = base::Base64Decode(*mldsa_sig_b64);
  auto slh_sig = base::Base64Decode(*slh_sig_b64);
  if (!mldsa_pub_bytes || mldsa_pub_bytes->size() != MLDSA87_PUBLIC_KEY_BYTES ||
      !slh_pub_bytes ||
      slh_pub_bytes->size() != SLHDSA_SHAKE_256F_PUBLIC_KEY_BYTES || !payload ||
      !mldsa_sig || mldsa_sig->size() != MLDSA87_SIGNATURE_BYTES || !slh_sig ||
      slh_sig->size() != SLHDSA_SHAKE_256F_SIGNATURE_BYTES) {
    std::cerr << "Invalid decoded key or signature lengths\n";
    return 1;
  }

  auto mldsa_pub = std::make_unique<MLDSA87_public_key>();
  CBS cbs;
  CBS_init(&cbs, mldsa_pub_bytes->data(), mldsa_pub_bytes->size());
  if (!MLDSA87_parse_public_key(mldsa_pub.get(), &cbs) || CBS_len(&cbs) != 0) {
    std::cerr << "Failed to parse ML-DSA-87 public key\n";
    return 1;
  }

  const auto ctx_span = base::as_byte_span(std::string_view(kManifestSigContext));
  if (MLDSA87_verify(mldsa_pub.get(), mldsa_sig->data(), mldsa_sig->size(),
                     payload->data(), payload->size(), ctx_span.data(),
                     ctx_span.size()) != 1) {
    std::cerr << "ML-DSA-87 verification FAILED\n";
    return 2;
  }
  if (SLHDSA_SHAKE_256F_verify(slh_sig->data(), slh_sig->size(),
                               slh_pub_bytes->data(), payload->data(),
                               payload->size(), ctx_span.data(),
                               ctx_span.size()) != 1) {
    std::cerr << "SLH-DSA-SHAKE-256f verification FAILED\n";
    return 3;
  }
  std::cout << "OK: ML-DSA-87 + SLH-DSA-SHAKE-256f verified\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  const auto args = base::CommandLine::ForCurrentProcess()->GetArgs();
  if (args.empty()) {
    std::cerr
        << "Usage:\n"
        << "  ass_pq_sign keygen <key_id> <out_private.json> <out_public.json>\n"
        << "  ass_pq_sign sign <private.json> <manifest.json> <out_envelope.json>\n"
        << "  ass_pq_sign verify <public.json> <envelope.json>\n";
    return 2;
  }
  const std::string& cmd = args[0];
  if (cmd == "keygen" && args.size() == 4) {
    return DoKeygen(args[1], base::FilePath(args[2]), base::FilePath(args[3]));
  }
  if (cmd == "sign" && args.size() == 4) {
    return DoSign(base::FilePath(args[1]), base::FilePath(args[2]),
                  base::FilePath(args[3]));
  }
  if (cmd == "verify" && args.size() == 3) {
    return DoVerify(base::FilePath(args[1]), base::FilePath(args[2]));
  }
  std::cerr << "Invalid arguments for command: " << cmd << "\n";
  return 2;
}
