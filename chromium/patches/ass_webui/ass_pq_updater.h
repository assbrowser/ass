// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_

#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/values.h"
#include "chrome/browser/ass_webui/ass_pq_verify.h"

class Profile;

namespace ass_webui {

// Returns the active running Ass app version string (`kAssAppVersion`, or test
// override when `ASS_TEST_WINDOW=invisible`).
std::string CurrentAssAppVersion();

// Validates a user-configured update feed URL (`https://...` or empty to reset
// to `kDefaultUpdateFeedUrl`, plus loopback `http://` in `ASS_TEST_WINDOW=invisible`).
bool ValidateCustomUpdateFeedUrl(std::string_view raw,
                                 std::string* canonical_out);

// Returns live non-network updater & Merkle Tree Certificate (MTC) status for
// `ass://settings#advanced` and `ass://about`. Never performs network I/O.
base::DictValue GetUpdaterStatusDict(Profile* profile);

// Returns live compiled-in Chrome Root Store version and `kVerifyMTCs` status.
base::DictValue GetMtcTrustStatusDict();

// Performs an explicit, user-triggered update & trust-data manifest check over
// Chromium's BoringSSL `URLLoaderFactory` (inheriting X25519MLKEM768 / CNSA 2.0
// PQ TLS). Strictly requires BOTH a valid BoringSSL `ML-DSA-87` signature AND
// a valid hash-based `SLH-DSA-SHAKE-256f` signature, enforces monotonic epoch
// & version anti-rollback, and SHA-256-verifies small trust/shield artifacts.
using UpdaterCheckCallback = base::OnceCallback<void(base::DictValue)>;
void CheckForDualPqUpdates(Profile* profile, UpdaterCheckCallback callback);

// Downloads the `app_release` bundle from a fresh Dual-PQ-verified manifest,
// verifies byte size + streaming SHA-256 + `codesign --verify --deep --strict`
// + signing TeamIdentifier continuity, and stages it atomically under
// `<user_data>/Updates/pending_update.json`.
void StageDualPqUpdate(Profile* profile, UpdaterCheckCallback callback);

// Spawns the detached atomic swap helper (`ass update-apply`) for a previously
// verified & staged bundle, optionally initiating clean browser exit for relaunch.
void ApplyStagedUpdateAndRelaunch(Profile* profile,
                                  bool relaunch,
                                  UpdaterCheckCallback callback);

// Called on startup (`PostProfileInit`) with ZERO network I/O to verify local
// `pending_update.json` health state, trigger automatic rollback if a prior
// relaunch failed before reaching healthy state, or mark the new build healthy.
void NotifyUpdaterLaunchStarted(Profile* profile);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_PQ_UPDATER_H_
