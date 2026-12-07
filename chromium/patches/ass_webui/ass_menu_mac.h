// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_MENU_MAC_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_MENU_MAC_H_

#include <string>

#include "base/functional/callback.h"
#include "base/values.h"
#include "ui/gfx/native_ui_types.h"

namespace ass_webui {

// Returns a snapshot of the live macOS NSApp.mainMenu hierarchy (top-level
// menus and submenus with titles, tags, visibility, and key equivalents).
base::ListValue SnapshotMacMainMenu(
    gfx::NativeWindow fallback_window = gfx::NativeWindow());

// Prompts for macOS OS user authentication (Touch ID / Apple Watch / device
// password via LocalAuthentication) and invokes `callback` on the calling
// sequence with `true` iff authentication succeeded.
void RequestMacOsPasswordAuth(std::string reason,
                              base::OnceCallback<void(bool)> callback);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_MENU_MAC_H_
