// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_

#include <memory>
#include <optional>

#include "base/functional/callback.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/native_ui_types.h"

namespace ass_sidebar {

inline constexpr int kPeekResizeEdgeNone = 0;
inline constexpr int kPeekResizeEdgeLeft = 1 << 0;
inline constexpr int kPeekResizeEdgeRight = 1 << 1;
inline constexpr int kPeekResizeEdgeTop = 1 << 2;
inline constexpr int kPeekResizeEdgeBottom = 1 << 3;

enum class PeekMacMouseKind {
  kMoved,
  kLeftDown,
  kLeftDragged,
  kLeftUp,
};

// Invoked on macOS BEFORE AppKit dispatches mouse events to `RenderWidgetHostViewCocoa`
// or other subviews so 8-edge/corner resize and header drag work smoothly across
// both `Little Ass` and frameless Modal Peek. Sets `*out_consumed = true` to swallow
// the event before reaching Cocoa subviews.
using PeekMouseInterceptCallback =
    base::RepeatingCallback<void(PeekMacMouseKind kind,
                                 const gfx::Point& screen_pt,
                                 bool has_control_modifier,
                                 int* out_cursor_edge_mask,
                                 bool* out_consumed)>;

// Scoped process-local NSEvent monitor bound to one Peek NSWindow.
class ScopedPeekResizeMonitorMac {
 public:
  ScopedPeekResizeMonitorMac();
  ~ScopedPeekResizeMonitorMac();

  ScopedPeekResizeMonitorMac(const ScopedPeekResizeMonitorMac&) = delete;
  ScopedPeekResizeMonitorMac& operator=(const ScopedPeekResizeMonitorMac&) =
      delete;

  void Attach(gfx::NativeWindow window, PeekMouseInterceptCallback callback);
  void Detach();

 private:
  struct State;
  std::shared_ptr<State> state_;
};

// Installs one-time Browser-UI-process AppKit swizzles so external-link
// AppleEvents routed to floating `Little Ass` never raise main browser
// windows above the foreground external app or switch macOS Spaces away from it.
void InstallFloatingPeekAppKitHooksMac();
void SetFloatingPeekHooksEnabledMac(bool enabled);

// Arms/clears short-lived AppKit activation window-ordering & Space-switch
// suppression when AppController routes an external URL directly to floating
// `Little Ass`.
void BeginExternalFloatingUrlOpenMac();
void ClearFloatingExternalOrderingSuppressionMac();

// Configures a standalone external-link Peek NSWindow's Spaces/collection
// behavior and floating window level BEFORE showing so Chromium's widget
// activation never steals Spaces or pulls main browser windows forward.
void PrepareFloatingPeekWindowMac(gfx::NativeWindow window);

// Configures a standalone external-link Peek NSWindow to float on the current
// macOS Desktop Space (including over another app's fullscreen Space) and
// acquire key focus WITHOUT raising behind-the-scenes main Ass browser windows.
void ActivateFloatingPeekWindowMac(gfx::NativeWindow window);

// Clears or restores focus to the external app (e.g. Telegram) that was active
// when an external-link floating Peek opened, preventing macOS from falling back
// to Ass's main browser Space when the floating card is dismissed.
void ClearPreviousExternalAppMac();
void RestorePreviousExternalAppMac(gfx::NativeWindow closing_window);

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

// Toggles native macOS Liquid Glass (NSGlassEffectView on macOS 26+ /
// NSVisualEffectView fallback) on the main browser window without suppressing
// the window's native drop shadow or outer corner geometry, and cleanly removes
// the glass view + restores opaque bare-color painting when disabled.
void SetMainWindowSpaceGlassMac(gfx::NativeWindow window,
                                bool enabled,
                                SkColor chrome_color,
                                bool dark);
void SyncMainWindowCompositorOpacityMac(gfx::NativeWindow window, bool opaque);
void InvalidateMainWindowSpaceGlassMac(gfx::NativeWindow window);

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

// Synchronously updates an NSWindow's background color inside a disabled-action
// CATransaction so outer window corners match Viz chrome on the same swap.
void ApplyWindowChromeColorMac(gfx::NativeWindow window, SkColor color);

// Synchronously updates a floating NSWindow's Cocoa frame in screen DIPs
// during live drag-move or 8-edge resize without implicit CoreAnimation lag.
void SetWindowBoundsImmediateMac(gfx::NativeWindow window,
                                 const gfx::Rect& screen_rect);

// True while the physical Control modifier key is held down.
bool IsControlKeyPressedMac();

// Installs a process-local AppKit NSEventMaskFlagsChanged monitor that fires
// |on_ctrl_release| once when the Control key lifts while the Ctrl+Tab MRU HUD
// is visible, then removes itself.
void InstallMruCtrlReleaseMonitor(base::RepeatingClosure on_ctrl_release);
void RemoveMruCtrlReleaseMonitor();

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_MAC_H_
