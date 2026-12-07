// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_MENU_MAC_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_MENU_MAC_H_

#if defined(__OBJC__)
@class NSMenuItem;
#else
using NSMenuItem = void;
#endif

namespace ass_webui {

// Builds the dynamic `Spaces` top-level NSMenuItem placed between `View` and
// `History` in the macOS menu bar. Returns nil for PWA windows.
NSMenuItem* BuildSpacesMenuItem(bool is_pwa);

// Builds the dynamic `Agents` top-level NSMenuItem placed right after `Spaces`
// in the macOS menu bar. Returns nil for PWA windows.
NSMenuItem* BuildAgentsMenuItem(bool is_pwa);

// Rebuilds the dynamic Space list items (`⌃1..⌃0` + active checkmark + icons)
// in `[NSApp mainMenu]`. Safe to call anytime on the UI thread.
void RefreshSpacesMenu();

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_SPACES_MENU_MAC_H_
