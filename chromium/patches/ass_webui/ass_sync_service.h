// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_SYNC_SERVICE_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_SYNC_SERVICE_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/values.h"

class Profile;

namespace ass_webui {

// Returns live non-secret sync metadata for Settings (`sync_last_revision`,
// `sync_last_tls`, `sync_paired`, `sync_kdf`).
base::DictValue GetSyncStatusDict(Profile* profile);

// Performs a full end-to-end encrypted Vault v2 sync cycle (`GET /v1/vault`,
// rollback check, Argon2id unwrap or cached 256-bit vault key open, LWW merge,
// Argon2id wrap + ChaCha20-Poly1305 seal, `PUT /v1/vault` with 409 retry)
// routed through Chromium's BoringSSL `URLLoaderFactory` (inheriting PQ TLS).
using SyncResultCallback = base::OnceCallback<void(base::DictValue)>;
void RunBrowserSyncNow(Profile* profile,
                       std::string passphrase,
                       std::string bearer_token,
                       SyncResultCallback callback);

// Creates a 256-bit symmetric local QR/clipboard pairing URI
// (`ass-pair://v1?...`) with 6-digit SAS verification code.
base::DictValue CreateLocalSyncPairing(Profile* profile,
                                       std::string_view bearer_token);

// Parses and validates a 256-bit symmetric local pairing URI, storing the
// canonical server URL in prefs and caching the 256-bit vault key & bearer
// token in memory (never written in plaintext to prefs/logs).
base::DictValue ImportLocalSyncPairing(Profile* profile,
                                       std::string_view pairing_uri);

// BoringSSL ML-KEM-1024 + ML-DSA-87 authenticated remote pairing:
// 1. New device generates ephemeral ML-KEM-1024 + ML-DSA-87 keys and signs a
//    pairing request (`ass-pq-pair-req-v1`).
base::DictValue StartRemotePqSyncPairing(Profile* profile);

// 2. Existing device verifies the request's ML-DSA-87 signature, encapsulates
//    via ML-KEM-1024, mixes shared secret + `pairing_pin` via HKDF-SHA256,
//    encrypts the sync bundle with ChaCha20-Poly1305, and signs the response
//    with ML-DSA-87 (`ass-pq-pair-resp-v1`).
base::DictValue RespondRemotePqSyncPairing(Profile* profile,
                                           std::string_view request_b64,
                                           std::string_view pairing_pin,
                                           std::string_view bearer_token);

// 3. New device verifies the response's ML-DSA-87 signature, decapsulates via
//    ML-KEM-1024, derives the wrapping key from `ss || pairing_pin`, decrypts
//    and activates the paired 256-bit vault key + server URL, and cleanses all
//    ephemeral PQ private keys.
base::DictValue FinishRemotePqSyncPairing(Profile* profile,
                                          std::string_view response_b64,
                                          std::string_view pairing_pin);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_SYNC_SERVICE_H_
