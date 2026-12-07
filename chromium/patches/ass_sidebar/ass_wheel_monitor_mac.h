// Copyright 2026 ass authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_WHEEL_MONITOR_MAC_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_WHEEL_MONITOR_MAC_H_

#include <memory>

#include "base/memory/raw_ptr.h"

namespace ass_sidebar {

class AssLibraryView;
class AssSidebarView;

// Native macOS AppKit local `NSEventMaskScrollWheel` monitor attached to the
// browser `NSWindow`.
//
// Why AppKit instead of `RenderWidgetHost::InputEventObserver`:
// 1. `RenderWidgetHostViewMac::RouteOrProcessWheelEvent` swallows genuine
//    `NSEventPhaseEnded` events (replacing them with either a 100ms delayed
//    synthetic end event or momentum events), which leaves WebUI swipes stuck.
// 2. Observing at the `NSWindow` level keeps Space-0 <-> Library swipes alive
//    even when `AssLibraryView` slides directly underneath the mouse pointer.
// 3. Horizontal momentum tails are swallowed cleanly in C++ (`return nil`),
//    guaranteeing strictly 1 gesture = at most 1 Space/Library transition with
//    zero inertia bleed and zero artificial cooldown before the next gesture.
class AssWheelMonitorMac {
 public:
  AssWheelMonitorMac(AssSidebarView* sidebar_view,
                     AssLibraryView* library_view);
  ~AssWheelMonitorMac();

  AssWheelMonitorMac(const AssWheelMonitorMac&) = delete;
  AssWheelMonitorMac& operator=(const AssWheelMonitorMac&) = delete;

  void Attach();
  void Detach();
  void SetLibraryView(AssLibraryView* library_view);

  // Test-only helper (gated by `ASS_ALLOW_REMOTE_DEBUG=1`): constructs a real
  // Quartz `CGEventRef` scroll wheel event with OS `phase`/`momentumPhase`,
  // wraps it via `[NSEvent eventWithCGEvent:]`, and routes it through the exact
  // `AssWheelMonitorMac` handler. Returns true when consumed (`return nil`).
  bool DispatchCGScrollForTest(int phase,
                               int momentum_phase,
                               double scrolling_delta_x,
                               double scrolling_delta_y,
                               int widget_x,
                               int widget_y,
                               double timestamp_sec);

 private:
  struct Impl;

  raw_ptr<AssSidebarView> sidebar_view_ = nullptr;
  raw_ptr<AssLibraryView> library_view_ = nullptr;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_WHEEL_MONITOR_MAC_H_
