// Copyright 2026 ass authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_sidebar/ass_wheel_monitor_mac.h"

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cmath>

#include "base/values.h"
#include "chrome/browser/ass_sidebar/ass_library_view.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

namespace ass_sidebar {

namespace {

constexpr double kDefaultSwipeSensitivity = 0.72;
constexpr double kLibSwipeRatio = 0.92;
constexpr double kAxisLockDistancePx = 5.5;
constexpr double kVerticalDominanceRatio = 1.0;
constexpr double kPauseVelocityDecayMs = 60.0;
constexpr int kSidebarTopExcludePx = 76;
constexpr int kSidebarBottomExcludePx = 40;
constexpr int kOverlayTopExcludePx = 8;
constexpr int kOverlayBottomExcludePx = 42;
constexpr int kLibraryRailWidthPx = 84;

enum class GestureOwner {
  kNone,
  kSidebar,
  kLibrary,
};

enum class GestureAxis {
  kUndecided,
  kVertical,
  kHorizontal,
};

enum class LibrarySwipeMode {
  kNone,
  kOpen,
  kClose,
};

base::DictValue MakePhaseDict(const char* phase,
                              double dx,
                              double dy,
                              double raw_x,
                              double raw_y,
                              double vel_x,
                              double x,
                              double y,
                              double ts_ms,
                              bool right_side) {
  base::DictValue d;
  d.Set("phase", phase);
  d.Set("momentumPhase", "none");
  d.Set("dx", dx);
  d.Set("dy", dy);
  d.Set("rawX", raw_x);
  d.Set("rawY", raw_y);
  d.Set("velX", vel_x);
  d.Set("x", x);
  d.Set("y", y);
  d.Set("ts", ts_ms);
  d.Set("sidebarSide", right_side ? "right" : "left");
  d.Set("precise", true);
  return d;
}

void NotifySidebarLibProgress(AssSidebarView* sidebar,
                              double progress,
                              bool from_overlay = false) {
  content::WebContents* wc =
      sidebar ? (from_overlay ? sidebar->GetHoverOverlayWebContents()
                              : sidebar->GetWebContents())
              : nullptr;
  if (!wc) {
    return;
  }
  base::DictValue d;
  d.Set("phase", "lib_progress");
  d.Set("momentumPhase", "none");
  d.Set("progress", std::clamp(progress, 0.0, 1.0));
  ass_webui::NotifyWheelPhase(wc, d);
}

}  // namespace

struct AssWheelMonitorMac::Impl {
  id monitor = nil;
  __weak NSWindow* window = nil;

  GestureOwner owner = GestureOwner::kNone;
  GestureAxis axis = GestureAxis::kUndecided;
  LibrarySwipeMode lib_mode = LibrarySwipeMode::kNone;

  double raw_x = 0.0;
  double raw_y = 0.0;
  double vel_x = 0.0;
  double last_ts_ms = 0.0;
  gfx::Point start_local_pt;

  bool sidebar_started = false;
  bool gesture_in_overlay = false;
  bool library_swipe_active = false;
  bool library_forwarded_to_js = false;
  bool consume_momentum = false;

  content::WebContents* ActiveSidebarWebContents(
      AssSidebarView* sidebar) const {
    if (!sidebar) {
      return nullptr;
    }
    return gesture_in_overlay ? sidebar->GetHoverOverlayWebContents()
                              : sidebar->GetWebContents();
  }

  void ResetGesture() {
    owner = GestureOwner::kNone;
    axis = GestureAxis::kUndecided;
    lib_mode = LibrarySwipeMode::kNone;
    raw_x = 0.0;
    raw_y = 0.0;
    vel_x = 0.0;
    sidebar_started = false;
    gesture_in_overlay = false;
    library_swipe_active = false;
    library_forwarded_to_js = false;
  }

  void CancelActiveIfAny(AssSidebarView* sidebar, AssLibraryView* library) {
    const bool right_side = sidebar && sidebar->IsRightSide();
    if (library_swipe_active && library) {
      library->HandleSwipe("cancel", lib_mode == LibrarySwipeMode::kClose ? 1.0 : 0.0, 0.0);
      NotifySidebarLibProgress(sidebar, 0.0, gesture_in_overlay);
      if (gesture_in_overlay && sidebar) {
        sidebar->SetHoverOverlaySwipeAlpha(1.0f);
      }
    } else if (sidebar_started && ActiveSidebarWebContents(sidebar)) {
      ass_webui::NotifyWheelPhase(
          ActiveSidebarWebContents(sidebar),
          MakePhaseDict("cancelled", 0.0, 0.0, raw_x, raw_y, 0.0,
                        start_local_pt.x(), start_local_pt.y(), last_ts_ms,
                        right_side));
    } else if (library_forwarded_to_js && library && library->GetWebContents()) {
      ass_webui::NotifyWheelPhase(
          library->GetWebContents(),
          MakePhaseDict("cancelled", 0.0, 0.0, raw_x, raw_y, 0.0,
                        start_local_pt.x(), start_local_pt.y(), last_ts_ms,
                        right_side));
    }
    ResetGesture();
  }

  NSEvent* HandleEvent(NSEvent* event,
                       AssSidebarView* sidebar,
                       AssLibraryView* library) {
    if (!event || !sidebar || !window) {
      return event;
    }
    NSWindow* ev_win = [event window];
    NSWindow* overlay_win =
        sidebar->IsHoverOverlayVisible()
            ? sidebar->GetHoverOverlayNativeWindow().GetNativeNSWindow()
            : nil;
    const bool from_overlay = (overlay_win != nil && ev_win == overlay_win);
    if (ev_win != window && !from_overlay) {
      return event;
    }

    NSView* content_view = [ev_win contentView];
    if (!content_view) {
      return event;
    }
    const NSPoint p_win = [event locationInWindow];
    const NSPoint p_cv = [content_view convertPoint:p_win fromView:nil];
    const CGFloat content_h = NSHeight([content_view bounds]);
    const gfx::Point widget_pt(
        static_cast<int>(std::lround(p_cv.x)),
        static_cast<int>(std::lround(
            [content_view isFlipped] ? p_cv.y : (content_h - p_cv.y))));

    return HandleWheelSample(event, widget_pt, [event timestamp] * 1000.0,
                             sidebar, library, from_overlay);
  }

  NSEvent* HandleWheelSample(NSEvent* event,
                             const gfx::Point& widget_pt,
                             double now_ms,
                             AssSidebarView* sidebar,
                             AssLibraryView* library,
                             bool from_overlay = false) {
    if (!event || !sidebar) {
      return event;
    }

    // Discrete notched scroll wheels pass through to Blink DOM `wheel`.
    if (![event hasPreciseScrollingDeltas]) {
      return event;
    }

    const NSEventPhase phase = [event phase];
    const NSEventPhase mphase = [event momentumPhase];

    // 1. Pure momentum tail (no active finger phase): strictly swallow
    //    horizontal gesture inertia so it can never trigger a second Space
    //    switch or leak into vertical scroll. If a real finger phase
    //    (`MayBegin`, `Began`, `Changed`) arrives on the same event as
    //    `momentumPhase == Cancelled/Ended`, the new finger swipe ALWAYS wins
    //    immediately at 0ms so rapid back-to-back multi-swipes are never blocked.
    if (phase == NSEventPhaseNone && mphase != NSEventPhaseNone) {
      if (consume_momentum) {
        if (mphase == NSEventPhaseEnded || mphase == NSEventPhaseCancelled) {
          consume_momentum = false;
        }
        return nil;
      }
      return event;
    }

    // 2. Finger contact (`MayBegin`): immediately lift momentum suppression so
    //    the next swipe starts with zero cooldown, without locking or eating.
    if (phase == NSEventPhaseMayBegin) {
      consume_momentum = false;
      return event;
    }

    // Match Blink DOM WheelEvent sign (`+dx` = content scrolling left / next Space).
    const double dx = -static_cast<double>([event scrollingDeltaX]);
    const double dy = -static_cast<double>([event scrollingDeltaY]);

    // 3. Gesture Began: hit-test once to assign ownership cleanly.
    if (phase == NSEventPhaseBegan) {
      CancelActiveIfAny(sidebar, library);
      consume_momentum = false;

      if (sidebar->HasBlockingOverlay()) {
        return event;
      }

      if (from_overlay && sidebar->IsHoverOverlayVisible() &&
          sidebar->GetHoverOverlayWebContents()) {
        const gfx::Rect card_bounds = sidebar->GetHoverOverlayCardBoundsInScreen();
        if (!card_bounds.IsEmpty()) {
          // widget_pt is in the overlay NSWindow's content coordinates where the
          // card starts at kHoverOverlayPadTop.
          const int card_h = card_bounds.height();
          if (widget_pt.y() >= kHoverOverlayPadTop + kOverlayTopExcludePx &&
              widget_pt.y() <=
                  kHoverOverlayPadTop + card_h - kOverlayBottomExcludePx) {
            owner = GestureOwner::kSidebar;
            gesture_in_overlay = true;
            start_local_pt = widget_pt;
          }
        }
      }

      if (!from_overlay && library && library->GetVisible()) {
        gfx::Point lib_pt = widget_pt;
        views::View::ConvertPointFromWidget(library, &lib_pt);
        if (library->GetLocalBounds().Contains(lib_pt)) {
          owner = GestureOwner::kLibrary;
          start_local_pt = lib_pt;
        }
      }

      if (!from_overlay && owner == GestureOwner::kNone &&
          sidebar->GetVisible() &&
          sidebar->GetChromeMode() == ChromeMode::kSidebar) {
        gfx::Point side_pt = widget_pt;
        views::View::ConvertPointFromWidget(sidebar, &side_pt);
        const gfx::Rect sb = sidebar->GetLocalBounds();
        // Allow swiping across the entire sidebar body while preserving the
        // address bar at top and horizontally-scrollable Space icon strip below.
        if (sb.Contains(side_pt) && side_pt.y() >= kSidebarTopExcludePx &&
            side_pt.y() <= sb.height() - kSidebarBottomExcludePx) {
          owner = GestureOwner::kSidebar;
          gesture_in_overlay = false;
          start_local_pt = side_pt;
        }
      }

      if (owner == GestureOwner::kNone) {
        return event;
      }

      axis = GestureAxis::kUndecided;
      raw_x = 0.0;
      raw_y = 0.0;
      vel_x = 0.0;
      last_ts_ms = now_ms;
      // Prime WebUI's native gesture timestamp at `0ms` before `<4px` motion
      // so Blink DOM `wheel` events never trigger the discrete-wheel fallback.
      const bool right_side = sidebar->IsRightSide();
      if (owner == GestureOwner::kSidebar && ActiveSidebarWebContents(sidebar)) {
        ass_webui::NotifyWheelPhase(
            ActiveSidebarWebContents(sidebar),
            MakePhaseDict("may_begin", 0.0, 0.0, 0.0, 0.0, 0.0,
                          start_local_pt.x(), start_local_pt.y(), now_ms,
                          right_side));
      } else if (owner == GestureOwner::kLibrary && library &&
                 library->GetWebContents()) {
        ass_webui::NotifyWheelPhase(
            library->GetWebContents(),
            MakePhaseDict("may_begin", 0.0, 0.0, 0.0, 0.0, 0.0,
                          start_local_pt.x(), start_local_pt.y(), now_ms,
                          right_side));
      }
      // Fall through to accumulate initial delta if Began already moved.
    }

    if (owner == GestureOwner::kNone) {
      return event;
    }

    // 4. Gesture Began / Changed / Stationary update.
    if (phase == NSEventPhaseBegan || phase == NSEventPhaseChanged ||
        phase == NSEventPhaseStationary) {
      const double dt_ms = now_ms - last_ts_ms;
      if (now_ms > last_ts_ms) {
        last_ts_ms = now_ms;
      }
      raw_x += dx;
      raw_y += dy;

      if (phase == NSEventPhaseChanged) {
        if (dx != 0.0 && vel_x != 0.0 && std::signbit(dx) != std::signbit(vel_x)) {
          vel_x = 0.0;
        }
        const double dt_sec =
            std::clamp(std::max(dt_ms, 6.0) / 1000.0, 0.006, 0.08);
        const double inst_vel = dx / dt_sec;
        vel_x = vel_x * 0.55 + inst_vel * 0.45;
      }

      if (axis == GestureAxis::kUndecided) {
        if (std::hypot(raw_x, raw_y) < kAxisLockDistancePx) {
          return event;
        }
        if (std::abs(raw_y) > std::abs(raw_x) * kVerticalDominanceRatio) {
          axis = GestureAxis::kVertical;
          return event;
        }
        axis = GestureAxis::kHorizontal;
      }

      if (axis == GestureAxis::kVertical) {
        return event;
      }

      // ---- Horizontal-locked gesture ----
      if (owner == GestureOwner::kSidebar) {
        const double strip_w = std::max(
            180.0,
            static_cast<double>(gesture_in_overlay ? sidebar->CurrentWidth()
                                                   : sidebar->width()));
        const bool on_first = sidebar->IsOnFirstSpace();
        const bool right_side = sidebar->IsRightSide();
        const double toward_lib_x = right_side ? raw_x : -raw_x;

        // Space 0 -> Library continuous 1:1 slide-in driven directly in C++.
        if (library && on_first &&
            (library_swipe_active || toward_lib_x > kAxisLockDistancePx)) {
          if (sidebar_started && ActiveSidebarWebContents(sidebar)) {
            ass_webui::NotifyWheelPhase(
                ActiveSidebarWebContents(sidebar),
                MakePhaseDict("cancelled", 0.0, 0.0, 0.0, 0.0, 0.0,
                              start_local_pt.x(), start_local_pt.y(), now_ms,
                              right_side));
            sidebar_started = false;
          }
          if (!library_swipe_active) {
            library_swipe_active = true;
            lib_mode = LibrarySwipeMode::kOpen;
            library->HandleSwipe("start", 0.0, 0.0);
          }
          const double sens =
              sidebar ? sidebar->SwipeSensitivity() : kDefaultSwipeSensitivity;
          const bool full_width = library->IsFullWidthMode();
          const double win_w =
              sidebar->parent()
                  ? static_cast<double>(sidebar->parent()->width())
                  : 1200.0;
          const double open_span =
              full_width ? std::clamp(win_w * 0.72, 620.0, 960.0)
                         : (strip_w * kLibSwipeRatio);
          const double gain =
              full_width ? std::clamp(sens * (1.0 / kDefaultSwipeSensitivity),
                                      0.55, 1.65)
                         : sens;
          const double lib_p = (toward_lib_x * gain) / open_span;
          library->HandleSwipe("progress", lib_p, 0.0);
          NotifySidebarLibProgress(sidebar, lib_p, gesture_in_overlay);
          if (gesture_in_overlay && sidebar) {
            sidebar->SetHoverOverlaySwipeAlpha(
                std::clamp(1.0f - static_cast<float>(lib_p) * 2.2f, 0.0f, 1.0f));
          }
          return nil;
        }

        // Normal Space-to-Space 1:1 scrubbing in chrome.js.
        if (content::WebContents* wc = ActiveSidebarWebContents(sidebar)) {
          if (!sidebar_started) {
            sidebar_started = true;
            ass_webui::NotifyWheelPhase(
                wc, MakePhaseDict("began", raw_x, raw_y, raw_x, raw_y, vel_x,
                                  start_local_pt.x(), start_local_pt.y(),
                                  now_ms, right_side));
          } else {
            ass_webui::NotifyWheelPhase(
                wc, MakePhaseDict("changed", dx, dy, raw_x, raw_y, vel_x,
                                  start_local_pt.x(), start_local_pt.y(),
                                  now_ms, right_side));
          }
        }
        return nil;
      }

      if (owner == GestureOwner::kLibrary && library) {
        const bool right_side = sidebar->IsRightSide();
        const double close_delta = right_side ? -raw_x : raw_x;

        // In Full-width Spaces board outside the 84px rail, delegate to
        // library.js so horizontal board scrolling takes priority unless at
        // the scroll boundary.
        const bool defer_to_board =
            library->IsFullWidthMode() &&
            start_local_pt.x() >= kLibraryRailWidthPx;

        if (defer_to_board) {
          if (content::WebContents* wc = library->GetWebContents()) {
            if (!library_forwarded_to_js) {
              library_forwarded_to_js = true;
              ass_webui::NotifyWheelPhase(
                  wc, MakePhaseDict("began", raw_x, raw_y, raw_x, raw_y, vel_x,
                                    start_local_pt.x(), start_local_pt.y(),
                                    now_ms, right_side));
            } else {
              ass_webui::NotifyWheelPhase(
                  wc, MakePhaseDict("changed", dx, dy, raw_x, raw_y, vel_x,
                                    start_local_pt.x(), start_local_pt.y(),
                                    now_ms, right_side));
            }
          }
          // Once library.js transitions this gesture into a close-swipe, eat
          // subsequent events so native momentum cannot bleed back into `.lib-board`.
          return library->IsSwiping() ? nil : event;
        }

        // Drawer mode or left rail: drive Library swipe-out directly in C++.
        if (!library_swipe_active) {
          if (close_delta <= kAxisLockDistancePx) {
            // Pulling further open while already open: keep gentle no-op.
            return nil;
          }
          library_swipe_active = true;
          lib_mode = LibrarySwipeMode::kClose;
          library->HandleSwipe("start", 1.0, 0.0);
        }
        const double sens =
            sidebar ? sidebar->SwipeSensitivity() : kDefaultSwipeSensitivity;
        const bool full_width = library->IsFullWidthMode();
        const double win_w =
            sidebar->parent()
                ? static_cast<double>(sidebar->parent()->width())
                : 1200.0;
        const double span_w =
            full_width
                ? std::clamp(win_w * 0.72, 620.0, 960.0)
                : std::max(240.0,
                           std::min(static_cast<double>(library->width()),
                                    460.0) *
                               kLibSwipeRatio);
        const double gain =
            full_width ? std::clamp(sens * (1.0 / kDefaultSwipeSensitivity),
                                    0.55, 1.65)
                       : sens;
        const double progress = 1.0 - (close_delta * gain) / span_w;
        library->HandleSwipe("progress", progress, 0.0);
        return nil;
      }

      return event;
    }

    // 5. Gesture Ended / Cancelled: fires at 0ms the instant fingers lift!
    if (phase == NSEventPhaseEnded || phase == NSEventPhaseCancelled) {
      const bool cancelled = (phase == NSEventPhaseCancelled);
      const double idle_ms = now_ms - last_ts_ms;
      const double final_vel =
          (cancelled || idle_ms > kPauseVelocityDecayMs) ? 0.0 : vel_x;
      const bool was_horizontal = (axis == GestureAxis::kHorizontal);
      const bool right_side = sidebar->IsRightSide();

      const bool defer_passthrough =
          library_forwarded_to_js && !library_swipe_active &&
          !(library && library->IsSwiping());
      if (library_swipe_active && library) {
        const double sens =
            sidebar ? sidebar->SwipeSensitivity() : kDefaultSwipeSensitivity;
        const bool full_width = library->IsFullWidthMode();
        const double win_w =
            sidebar->parent()
                ? static_cast<double>(sidebar->parent()->width())
                : 1200.0;
        const double gain =
            full_width ? std::clamp(sens * (1.0 / kDefaultSwipeSensitivity),
                                    0.55, 1.65)
                       : sens;
        if (lib_mode == LibrarySwipeMode::kOpen) {
          const double strip_w = std::max(
              180.0,
              static_cast<double>(gesture_in_overlay ? sidebar->CurrentWidth()
                                                     : sidebar->width()));
          const double open_span =
              full_width ? std::clamp(win_w * 0.72, 620.0, 960.0)
                         : (strip_w * kLibSwipeRatio);
          const double toward_lib_x = right_side ? raw_x : -raw_x;
          const double toward_lib_vel = right_side ? final_vel : -final_vel;
          library->HandleSwipe(
              cancelled ? "cancel" : "end",
              (toward_lib_x * gain) / open_span,
              (toward_lib_vel * gain) / open_span);
          NotifySidebarLibProgress(sidebar, 0.0, gesture_in_overlay);
          if (gesture_in_overlay && sidebar) {
            if (!cancelled && library->IsOpen()) {
              sidebar->DismissHoverOverlayImmediate();
            } else {
              sidebar->SetHoverOverlaySwipeAlpha(1.0f);
            }
          }
        } else if (lib_mode == LibrarySwipeMode::kClose) {
          const double span_w =
              full_width
                  ? std::clamp(win_w * 0.72, 620.0, 960.0)
                  : std::max(240.0,
                             std::min(static_cast<double>(library->width()),
                                      460.0) *
                                 kLibSwipeRatio);
          const double close_delta = right_side ? -raw_x : raw_x;
          const double close_vel = right_side ? final_vel : -final_vel;
          library->HandleSwipe(cancelled ? "cancel" : "end",
                               1.0 - (close_delta * gain) / span_w,
                               (close_vel * gain) / span_w);
        }
      } else if (sidebar_started && ActiveSidebarWebContents(sidebar)) {
        ass_webui::NotifyWheelPhase(
            ActiveSidebarWebContents(sidebar),
            MakePhaseDict(cancelled ? "cancelled" : "ended", 0.0, 0.0, raw_x,
                          raw_y, final_vel, start_local_pt.x(),
                          start_local_pt.y(), now_ms, right_side));
      } else if (library_forwarded_to_js && library &&
                 library->GetWebContents()) {
        ass_webui::NotifyWheelPhase(
            library->GetWebContents(),
            MakePhaseDict(cancelled ? "cancelled" : "ended", 0.0, 0.0, raw_x,
                          raw_y, final_vel, start_local_pt.x(),
                          start_local_pt.y(), now_ms, right_side));
      }

      // CRITICAL: When `.lib-board` scrolled natively (defer_passthrough),
      // NEVER swallow NSEventPhaseEnded or momentum — otherwise Blink's scroll
      // gesture state gets wedged and native trackpad inertia breaks.
      if (defer_passthrough) {
        consume_momentum = false;
        ResetGesture();
        return event;
      }

      consume_momentum = was_horizontal;
      ResetGesture();
      return was_horizontal ? nil : event;
    }

    return event;
  }
};

AssWheelMonitorMac::AssWheelMonitorMac(AssSidebarView* sidebar_view,
                                       AssLibraryView* library_view)
    : sidebar_view_(sidebar_view),
      library_view_(library_view),
      impl_(std::make_unique<Impl>()) {}

AssWheelMonitorMac::~AssWheelMonitorMac() {
  Detach();
  impl_.reset();
}

void AssWheelMonitorMac::SetLibraryView(AssLibraryView* library_view) {
  library_view_ = library_view;
}

void AssWheelMonitorMac::Attach() {
  Detach();
  if (!sidebar_view_ || !sidebar_view_->GetWidget()) {
    return;
  }
  NSWindow* nsw =
      sidebar_view_->GetWidget()->GetNativeWindow().GetNativeNSWindow();
  if (!nsw) {
    return;
  }
  impl_->window = nsw;
  AssWheelMonitorMac* self = this;
  impl_->monitor = [NSEvent
      addLocalMonitorForEventsMatchingMask:NSEventMaskScrollWheel
                                   handler:^NSEvent*(NSEvent* event) {
                                     if (!self->impl_) {
                                       return event;
                                     }
                                     return self->impl_->HandleEvent(
                                         event, self->sidebar_view_.get(),
                                         self->library_view_.get());
                                   }];
}

void AssWheelMonitorMac::Detach() {
  if (!impl_) {
    return;
  }
  if (impl_->monitor) {
    [NSEvent removeMonitor:impl_->monitor];
    impl_->monitor = nil;
  }
  impl_->window = nil;
  impl_->ResetGesture();
  impl_->consume_momentum = false;
}

bool AssWheelMonitorMac::DispatchCGScrollForTest(int phase,
                                                 int momentum_phase,
                                                 double scrolling_delta_x,
                                                 double scrolling_delta_y,
                                                 int widget_x,
                                                 int widget_y,
                                                 double timestamp_sec) {
  if (!impl_ || !sidebar_view_) {
    return false;
  }
  @autoreleasepool {
    CGEventRef cg = CGEventCreateScrollWheelEvent(
        nullptr, kCGScrollEventUnitPixel, 2,
        static_cast<int32_t>(std::lround(scrolling_delta_y)),
        static_cast<int32_t>(std::lround(scrolling_delta_x)));
    if (!cg) {
      return false;
    }
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventIsContinuous, 1);
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventPointDeltaAxis1,
                                static_cast<int64_t>(std::lround(scrolling_delta_y)));
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventPointDeltaAxis2,
                                static_cast<int64_t>(std::lround(scrolling_delta_x)));
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventScrollPhase, phase);
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventMomentumPhase,
                                momentum_phase);
    NSEvent* ev = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);
    if (!ev) {
      return false;
    }
    const double ts_ms =
        timestamp_sec > 0.0 ? timestamp_sec * 1000.0 : ([ev timestamp] * 1000.0);
    NSEvent* out = impl_->HandleWheelSample(
        ev, gfx::Point(widget_x, widget_y), ts_ms, sidebar_view_.get(),
        library_view_.get());
    return out == nil;
  }
}

}  // namespace ass_sidebar
