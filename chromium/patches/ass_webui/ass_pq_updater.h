// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_

#include <string>

#include "base/functional/callback.h"
#include "base/values.h"

class Profile;

namespace ass_webui {

// Default zero-telemetry dual PQ-signed update & trust-data feed endpoint.
// Never contacted automatically on startup — only on explicit user action.
inline constexpr char kDefaultUpdateFeedUrl[] =
    "https://updates.assbrowser.com/v1/manifest.json";

// Returns live non-network updater & Merkle Tree Certificate (MTC) status for
// `ass://settings#advanced` and `ass://about`. Never performs network I/O.
base::DictValue GetUpdaterStatusDict(Profile* profile);

// Returns live compiled-in Chrome Root Store version and `kVerifyMTCs` status.
base::DictValue GetMtcTrustStatusDict();

// Performs an explicit, user-triggered update & trust-data manifest check over
// Chromium's BoringSSL `URLLoaderFactory` (inheriting X25519MLKEM768 / CNSA 2.0
// PQ TLS). Strictly requires BOTH a valid BoringSSL `ML-DSA-87` signature AND
// a valid hash-based `SLH-DSA-SHAKE-256f` signature, enforces monotonic epoch
// anti-rollback, and SHA-256-verifies small trust/shield artifacts when present.
using UpdaterCheckCallback = base::OnceCallback<void(base::DictValue)>;
void CheckForDualPqUpdates(Profile* profile, UpdaterCheckCallback callback);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_
