// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_EXTENSION_BRIDGE_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_EXTENSION_BRIDGE_H_

#include <string>

class BrowserWindowInterface;

namespace ass_sidebar {

// Registers the browser's native Chromium extension action popup runner
// (`ExtensionActionRunner::RunAction` + `ExtensionPopup::ShowPopup`) and native
// `ExtensionContextMenuModel` runner with `ass_webui`. Lives in its own GN
// target so `//chrome/browser/ass_sidebar` stays cycle-free from
// `//chrome/browser/extensions`.
void RegisterExtensionActionHandler(BrowserWindowInterface* browser);

// Runs the extension's toolbar action, anchoring the native `ExtensionPopup`
// right below `(rel_x, rel_y)` so it drops down with full available height.
void OpenExtensionActionForBrowser(BrowserWindowInterface* browser,
                                   const std::string& extension_id,
                                   int rel_x,
                                   int rel_y);

// Shows Chromium's full native `ExtensionContextMenuModel` (Site Access
// submenu, Remove from ass, Unpin/Pin, Open Side Panel, Options, Manage
// Extension, View Web Permissions, Inspect Popup) at `(rel_x, rel_y)`.
void OpenExtensionContextMenuForBrowser(BrowserWindowInterface* browser,
                                        const std::string& extension_id,
                                        int rel_x,
                                        int rel_y);

// Cancels and frees any active extension context menu session for `browser`.
void CloseExtensionMenusForBrowser(BrowserWindowInterface* browser);

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_EXTENSION_BRIDGE_H_
