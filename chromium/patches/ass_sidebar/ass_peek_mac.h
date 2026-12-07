// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_

#include <optional>

#include "base/functional/callback_forward.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/native_ui_types.h"

namespace ass_sidebar {

// Configures a standalone external-link Peek NSWindow to float on the current
// macOS Desktop Space and acquire key focus WITHOUT raising behind-the-scenes
// main Ass browser windows above external apps.
void ActivateFloatingPeekWindowMac(gfx::NativeWindow window);

// True while the native macOS color picker panel is visible, so `<input type="color">`
// inside floating popovers does not dismiss the popover on focus handoff.
bool IsMacColorPanelVisible();

// Installs or updates a native macOS Liquid Glass backdrop (`NSGlassEffectView`
// on macOS 26+ with optical lensing/refraction and specular rim; falling back
// to `NSVisualEffectView` on older macOS) behind Chromium's
// `ViewsCompositorSuperview` inside a translucent popup/modal NSWindow.
void InstallMacLiquidGlass(gfx::NativeWindow window,
                           const gfx::Rect& dip_rect_in_window,
                           float corner_radius,
                           bool dark,
                           std::optional<SkColor> tint_color = std::nullopt);

// Atomically sets or ease-out fades an NSWindow's alphaValue so Liquid Glass,
// drop shadow, Views layers, and hosted WebViews reveal together with zero
// transform clipping on `NativeViewHostMac`.
void SetWindowAlphaMac(gfx::NativeWindow window, float alpha, int duration_ms);

// Atomically sets or animates an NSWindow's screen frame and alpha together on
// the macOS WindowServer so floating cards containing `NativeViewHostMac`
// WebViews slide and fade as one crisp 120Hz surface without layer desync.
void SetWindowFrameAndAlphaMac(gfx::NativeWindow window,
                               const gfx::Rect& screen_rect,
                               float alpha,
                               int duration_ms);

// True while the primary (left) mouse button is physically held down so hover
// overlays never auto-hide mid-drag (tabs, pins, extensions, spaces, resize).
bool IsLeftMouseButtonPressedMac();

// Ensures a non-key floating NSWindow still receives mouse-moved events from
// AppKit while the application is active (e.g., Compact Hover sidebar overlay).
void EnableInactiveMouseTrackingMac(gfx::NativeWindow window);

// Makes a floating translucent NSWindow completely click-through so mouse and
// scroll events pass directly to the webpage viewport underneath.
void SetWindowIgnoresMouseEventsMac(gfx::NativeWindow window, bool ignores);

// Allows dragging a frameless floating mini-window (`Little Ass`) by its
// translucent header / background region.
void EnableMovableByBackgroundMac(gfx::NativeWindow window);

// True while the physical Control modifier key is held down.
bool IsControlKeyPressedMac();

// Installs a process-local AppKit NSEventMaskFlagsChanged monitor that fires
// |on_ctrl_release| once when the Control key lifts while the Ctrl+Tab MRU HUD
// is visible, then removes itself.
void InstallMruCtrlReleaseMonitor(base::RepeatingClosure on_ctrl_release);
void RemoveMruCtrlReleaseMonitor();

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_
