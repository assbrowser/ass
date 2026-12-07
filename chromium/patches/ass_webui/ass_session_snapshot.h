// Copyright 2026 The Ass Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_SESSION_SNAPSHOT_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_SESSION_SNAPSHOT_H_

#include <optional>
#include <string>

#include "base/values.h"

class BrowserWindowInterface;
class GURL;
class Profile;

namespace content {
class WebContents;
}  // namespace content

namespace ass_webui {

struct StartupRestorePrompt {
  int tab_count = 0;
  int space_count = 0;
};

using AddRestoredTabFn = content::WebContents* (*)(
    BrowserWindowInterface* browser,
    const GURL& url,
    const std::string& title,
    const std::string& space_id,
    bool pinned,
    bool select);

using AckCrashFn = void (*)(Profile* profile);

void SetSessionSnapshotHooks(AddRestoredTabFn add_restored_tab_fn,
                             AckCrashFn ack_crash_fn);

// Ensures the per-profile session snapshot tracker is attached and observing
// tabs, browsers, and space preferences.
void EnsureSessionSnapshotTracker(Profile* profile);

// Marks |browser| closing, synchronously captures and flushes the profile's
// session snapshot before CloseAllTabs() runs inside UnloadController, and
// preserves any last non-empty snapshot if zero open tabs remain.
void NotifyBrowserClosingForSnapshot(BrowserWindowInterface* browser,
                                     bool is_quitting);

// Synchronously flushes snapshots for all tracked profiles during macOS
// NSApplication termination, preserving the last non-empty snapshot when
// Red-X / Cmd+W closed the last window right before Quit.
void FlushAllSessionSnapshotsOnTerminate();

// Notifies the profile tracker that a tab's Space assignment changed.
void NotifyTabSpaceChangedForSnapshot(content::WebContents* wc);

// Reconciles restored Spaces, active Space/tab, and missing tabs on startup when
// ass.general.startup == "restore", recovering cleanly from skipped
// SYNCHRONOUS_RESTORE (post-crash or Red-X before Quit) with a 2-crash-in-10s
// crash-loop guard.
void ReconcileStartupSession(Profile* profile,
                             BrowserWindowInterface* browser,
                             bool is_process_startup,
                             bool is_post_crash_launch);

// Restores the saved session snapshot into |browser| when macOS reopens the
// sole browser window after closing all windows via Red-X while the app stayed
// running in the Dock (and ass.general.startup == "restore").
void ReconcileSessionOnReopen(Profile* profile,
                              BrowserWindowInterface* browser);

// Returns non-empty prompt info while the crash-loop guard is paused waiting
// for user confirmation.
std::optional<StartupRestorePrompt> GetPendingRestorePrompt(Profile* profile);

// Restores the saved session snapshot into |browser| in response to clicking
// [Restore Previous Tabs] on the crash-loop toast.
bool RestorePreviousSessionForBrowser(BrowserWindowInterface* browser);

// Dismisses the crash-loop restore toast for this session.
void DismissRestorePrompt(Profile* profile);

// Loads the freshest valid snapshot dictionary for |profile|.
base::DictValue LoadSessionSnapshotDict(Profile* profile);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_SESSION_SNAPSHOT_H_
