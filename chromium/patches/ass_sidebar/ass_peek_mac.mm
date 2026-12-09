// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_sidebar/ass_peek_mac.h"

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <time.h>
#include <utility>

#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/mac/coordinate_conversion.h"
#include "ui/views/cocoa/native_widget_mac_ns_window_host.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/non_client_view.h"

API_AVAILABLE(macos(26.0))
@interface AssMainSpaceGlassView : NSGlassEffectView
@end

@implementation AssMainSpaceGlassView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

@interface AssMainSpaceVisualEffectView : NSVisualEffectView
@end

@implementation AssMainSpaceVisualEffectView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

namespace ass_sidebar {

namespace {
NSString* const kAssGlassViewIdentifier = @"dev.ass.browser.LiquidGlassView";
NSString* const kAssMainSpaceGlassId = @"ass_main_space_glass";

base::RepeatingClosure& MruReleaseCallbackStorage() {
  static base::NoDestructor<base::RepeatingClosure> cb;
  return *cb;
}

id g_mru_flags_monitor = nil;
pid_t g_floating_prev_app_pid = 0;
NSInteger g_floating_window_number = 0;
id g_floating_resign_observer = nil;
id g_workspace_active_observer = nil;
id g_key_window_observer = nil;
std::atomic<pid_t> g_last_external_app_pid{0};
std::atomic<bool> g_floating_hooks_enabled{true};
std::atomic<bool> g_suppress_one_shot{false};
std::atomic<uint64_t> g_suppress_until_ns{0};

using FindKeyWin4Imp = BOOL (*)(id, SEL, int, BOOL, BOOL, BOOL);
using FindKeyWin3Imp = BOOL (*)(id, SEL, int, BOOL, BOOL);
using OrderAndSwitchImp = void (*)(id, SEL, unsigned long long);
using SwitchSpaceImp = void (*)(id, SEL);

FindKeyWin4Imp g_orig_find_key_win4 = nullptr;
FindKeyWin3Imp g_orig_find_key_win3 = nullptr;
OrderAndSwitchImp g_orig_order_and_switch = nullptr;
SwitchSpaceImp g_orig_switch_to_space = nullptr;

bool IsExternalFloatingOrderingSuppressed() {
  const uint64_t until = g_suppress_until_ns.load(std::memory_order_relaxed);
  if (until != 0 && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) <= until) {
    return true;
  }
  if (g_floating_window_number > 0 && NSApp) {
    NSWindow* key_win = [NSApp keyWindow];
    NSWindow* main_win = [NSApp mainWindow];
    if (key_win && [key_win windowNumber] == g_floating_window_number &&
        (!main_win || [main_win windowNumber] == g_floating_window_number)) {
      return true;
    }
  }
  return false;
}

BOOL HookFindKeyWindow4(id self,
                        SEL _cmd,
                        int display_hint,
                        BOOL is_apple_event_pending,
                        BOOL make_key,
                        BOOL prefer_recent) {
  if (g_floating_hooks_enabled.load(std::memory_order_relaxed) &&
      is_apple_event_pending && !make_key) {
    return NO;
  }
  return g_orig_find_key_win4 ? g_orig_find_key_win4(
                                    self, _cmd, display_hint,
                                    is_apple_event_pending, make_key,
                                    prefer_recent)
                              : YES;
}

BOOL HookFindKeyWindow3(id self,
                        SEL _cmd,
                        int display_hint,
                        BOOL is_apple_event_pending,
                        BOOL make_key) {
  if (g_floating_hooks_enabled.load(std::memory_order_relaxed) &&
      is_apple_event_pending && !make_key) {
    return NO;
  }
  return g_orig_find_key_win3
             ? g_orig_find_key_win3(self, _cmd, display_hint,
                                    is_apple_event_pending, make_key)
             : YES;
}

void HookOrderWindowsAndSwitch(id self,
                               SEL _cmd,
                               unsigned long long event_time) {
  const bool was_one_shot =
      g_suppress_one_shot.exchange(false, std::memory_order_relaxed);
  if (was_one_shot || IsExternalFloatingOrderingSuppressed()) {
    return;
  }
  if (g_orig_order_and_switch) {
    g_orig_order_and_switch(self, _cmd, event_time);
  }
}

void HookSwitchToSpaceIfNeeded(id self, SEL _cmd) {
  if (IsExternalFloatingOrderingSuppressed()) {
    return;
  }
  if (g_orig_switch_to_space) {
    g_orig_switch_to_space(self, _cmd);
  }
}

void ClearFloatingExternalPreviousAppOnly() {
  g_floating_prev_app_pid = 0;
  if (g_floating_resign_observer) {
    [[NSNotificationCenter defaultCenter]
        removeObserver:g_floating_resign_observer];
    g_floating_resign_observer = nil;
  }
}

void ClearFloatingExternalFocusTracking() {
  ClearFloatingExternalPreviousAppOnly();
  g_floating_window_number = 0;
}

void ConfigureFloatingPeekWindowBehavior(NSWindow* nsw) {
  if (!nsw) {
    return;
  }
  NSWindowCollectionBehavior behavior = [nsw collectionBehavior];
  behavior &= ~(NSWindowCollectionBehaviorCanJoinAllSpaces |
                NSWindowCollectionBehaviorManaged |
                NSWindowCollectionBehaviorStationary |
                NSWindowCollectionBehaviorFullScreenPrimary |
                NSWindowCollectionBehaviorFullScreenNone |
                NSWindowCollectionBehaviorPrimary |
                NSWindowCollectionBehaviorAuxiliary);
  behavior |= NSWindowCollectionBehaviorMoveToActiveSpace |
              NSWindowCollectionBehaviorTransient |
              NSWindowCollectionBehaviorFullScreenAuxiliary |
              NSWindowCollectionBehaviorFullScreenDisallowsTiling;
  if (@available(macOS 13.0, *)) {
    behavior |= NSWindowCollectionBehaviorCanJoinAllApplications;
  }
  [nsw setCollectionBehavior:behavior];
  [nsw setHidesOnDeactivate:NO];
  // Match ui::ZOrderLevel::kFloatingWindow + Widget::SetActivationIndependence:
  // AppKit's `_allowedInOtherAppsFullScreenSpaceWithCollectionBehavior:` forces
  // NO unless `_isNonactivatingPanel` is YES, and NSFloatingWindowLevel keeps
  // the floating window above fullscreen external apps without hijacking
  // NSApp.mainWindow.
  [nsw setLevel:NSFloatingWindowLevel];
}

NSCursor* ResizeCursorForMask(int mask) {
  if (mask == kPeekResizeEdgeNone) {
    return nil;
  }
  if (@available(macOS 15.0, *)) {
    NSUInteger pos_bits = 0;
    if (mask & kPeekResizeEdgeTop) {
      pos_bits |= NSCursorFrameResizePositionTop;
    }
    if (mask & kPeekResizeEdgeLeft) {
      pos_bits |= NSCursorFrameResizePositionLeft;
    }
    if (mask & kPeekResizeEdgeBottom) {
      pos_bits |= NSCursorFrameResizePositionBottom;
    }
    if (mask & kPeekResizeEdgeRight) {
      pos_bits |= NSCursorFrameResizePositionRight;
    }
    if (pos_bits != 0) {
      return [NSCursor
          frameResizeCursorFromPosition:static_cast<NSCursorFrameResizePosition>(
                                            pos_bits)
                           inDirections:NSCursorFrameResizeDirectionsAll];
    }
  }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  const bool horiz = (mask & (kPeekResizeEdgeLeft | kPeekResizeEdgeRight)) != 0;
  const bool vert = (mask & (kPeekResizeEdgeTop | kPeekResizeEdgeBottom)) != 0;
  if (horiz && !vert) {
    return [NSCursor resizeLeftRightCursor];
  }
  if (vert && !horiz) {
    return [NSCursor resizeUpDownCursor];
  }
#pragma clang diagnostic pop
  return [NSCursor arrowCursor];
}
}  // namespace

struct ScopedPeekResizeMonitorMac::State {
  __weak NSWindow* window = nil;
  id monitor = nil;
  PeekMouseInterceptCallback callback;
  bool active_drag = false;
  bool active_resize_cursor = false;
};

ScopedPeekResizeMonitorMac::ScopedPeekResizeMonitorMac() = default;

ScopedPeekResizeMonitorMac::~ScopedPeekResizeMonitorMac() {
  Detach();
}

void ScopedPeekResizeMonitorMac::Attach(gfx::NativeWindow window,
                                        PeekMouseInterceptCallback callback) {
  Detach();
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw || !callback) {
      return;
    }
    [nsw setAcceptsMouseMovedEvents:YES];
    auto state = std::make_shared<State>();
    state->window = nsw;
    state->callback = std::move(callback);
    const NSEventMask mask = NSEventMaskMouseMoved | NSEventMaskLeftMouseDown |
                             NSEventMaskLeftMouseDragged |
                             NSEventMaskLeftMouseUp;
    state->monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:mask
                                     handler:^NSEvent*(NSEvent* event) {
          if (!state || !state->callback) {
            return event;
          }
          NSWindow* target_win = state->window;
          if (!target_win) {
            return event;
          }
          const NSEventType etype = [event type];
          if (etype == NSEventTypeMouseMoved ||
              etype == NSEventTypeLeftMouseDown) {
            if ([event window] != target_win || ![target_win isVisible]) {
              if (etype == NSEventTypeMouseMoved &&
                  state->active_resize_cursor) {
                [[NSCursor arrowCursor] set];
                state->active_resize_cursor = false;
              }
              return event;
            }
          } else if (etype == NSEventTypeLeftMouseDragged ||
                     etype == NSEventTypeLeftMouseUp) {
            if (!state->active_drag) {
              return event;
            }
          } else {
            return event;
          }

          PeekMacMouseKind kind = PeekMacMouseKind::kMoved;
          switch (etype) {
            case NSEventTypeMouseMoved:
              kind = PeekMacMouseKind::kMoved;
              break;
            case NSEventTypeLeftMouseDown:
              kind = PeekMacMouseKind::kLeftDown;
              break;
            case NSEventTypeLeftMouseDragged:
              kind = PeekMacMouseKind::kLeftDragged;
              break;
            case NSEventTypeLeftMouseUp:
              kind = PeekMacMouseKind::kLeftUp;
              break;
            default:
              return event;
          }

          const NSPoint screen_ns =
              ([event window] == target_win)
                  ? [target_win convertPointToScreen:[event locationInWindow]]
                  : [NSEvent mouseLocation];
          const gfx::Point screen_pt = gfx::ScreenPointFromNSPoint(screen_ns);
          const bool has_ctrl =
              ([event modifierFlags] & NSEventModifierFlagControl) != 0;
          int cursor_mask = kPeekResizeEdgeNone;
          bool consumed = false;
          state->callback.Run(kind, screen_pt, has_ctrl, &cursor_mask,
                              &consumed);

          if (etype == NSEventTypeLeftMouseDown && consumed) {
            state->active_drag = true;
          } else if (etype == NSEventTypeLeftMouseUp) {
            state->active_drag = false;
          }

          if (cursor_mask != kPeekResizeEdgeNone) {
            if (NSCursor* rc = ResizeCursorForMask(cursor_mask)) {
              [rc set];
              state->active_resize_cursor = true;
            }
          } else if (state->active_resize_cursor) {
            [[NSCursor arrowCursor] set];
            state->active_resize_cursor = false;
          }

          return consumed ? nil : event;
        }];
    state_ = std::move(state);
  }
}

void ScopedPeekResizeMonitorMac::Detach() {
  if (!state_) {
    return;
  }
  @autoreleasepool {
    if (state_->monitor) {
      [NSEvent removeMonitor:state_->monitor];
      state_->monitor = nil;
    }
    if (state_->active_resize_cursor) {
      [[NSCursor arrowCursor] set];
      state_->active_resize_cursor = false;
    }
    state_->active_drag = false;
    state_->callback.Reset();
    state_->window = nil;
  }
  state_.reset();
}

void InstallFloatingPeekAppKitHooksMac() {
  static dispatch_once_t once_token;
  dispatch_once(&once_token, ^{
    @autoreleasepool {
      Class app_cls = [NSApplication class];
      if (!app_cls) {
        return;
      }

      SEL sel4 = NSSelectorFromString(
          @"_findKeyWindowConsideringSpacesWithOriginatingDisplayHint:"
          @"isAppleEventPending:makeKey:preferRecentKeyWindow:");
      if (Method m4 = class_getInstanceMethod(app_cls, sel4)) {
        g_orig_find_key_win4 = reinterpret_cast<FindKeyWin4Imp>(
            method_setImplementation(m4, reinterpret_cast<IMP>(&HookFindKeyWindow4)));
      }

      SEL sel3 = NSSelectorFromString(
          @"_findKeyWindowConsideringSpacesWithOriginatingDisplayHint:"
          @"isAppleEventPending:makeKey:");
      if (Method m3 = class_getInstanceMethod(app_cls, sel3)) {
        g_orig_find_key_win3 = reinterpret_cast<FindKeyWin3Imp>(
            method_setImplementation(m3, reinterpret_cast<IMP>(&HookFindKeyWindow3)));
      }

      SEL sel_order = NSSelectorFromString(
          @"_orderWindowsAndSwitchToSpaceIfNeeded:");
      if (Method m_order = class_getInstanceMethod(app_cls, sel_order)) {
        g_orig_order_and_switch = reinterpret_cast<OrderAndSwitchImp>(
            method_setImplementation(
                m_order, reinterpret_cast<IMP>(&HookOrderWindowsAndSwitch)));
      }

      SEL sel_space = NSSelectorFromString(@"_switchToSpaceIfNeeded");
      if (Method m_space = class_getInstanceMethod(app_cls, sel_space)) {
        g_orig_switch_to_space = reinterpret_cast<SwitchSpaceImp>(
            method_setImplementation(
                m_space, reinterpret_cast<IMP>(&HookSwitchToSpaceIfNeeded)));
      }

      NSRunningApplication* initial_front =
          [[NSWorkspace sharedWorkspace] frontmostApplication];
      NSRunningApplication* self_app = [NSRunningApplication currentApplication];
      if (initial_front && self_app &&
          [initial_front processIdentifier] != [self_app processIdentifier] &&
          [initial_front activationPolicy] == NSApplicationActivationPolicyRegular) {
        g_last_external_app_pid.store([initial_front processIdentifier],
                                      std::memory_order_relaxed);
      }

      if (!g_workspace_active_observer) {
        g_workspace_active_observer = [[[NSWorkspace sharedWorkspace]
            notificationCenter]
            addObserverForName:NSWorkspaceDidActivateApplicationNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification* note) {
                      NSRunningApplication* app =
                          note.userInfo[NSWorkspaceApplicationKey];
                      NSRunningApplication* me =
                          [NSRunningApplication currentApplication];
                      if (app && me &&
                          [app processIdentifier] != [me processIdentifier] &&
                          [app activationPolicy] ==
                              NSApplicationActivationPolicyRegular) {
                        g_last_external_app_pid.store([app processIdentifier],
                                                      std::memory_order_relaxed);
                      }
                    }];
      }

      if (!g_key_window_observer) {
        g_key_window_observer = [[NSNotificationCenter defaultCenter]
            addObserverForName:NSWindowDidBecomeKeyNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification* note) {
                      NSWindow* win = note.object;
                      if (win && g_floating_window_number > 0 &&
                          [win windowNumber] != g_floating_window_number) {
                        g_suppress_one_shot.store(false,
                                                  std::memory_order_relaxed);
                        g_suppress_until_ns.store(0, std::memory_order_relaxed);
                      }
                    }];
      }
    }
  });
}

void SetFloatingPeekHooksEnabledMac(bool enabled) {
  g_floating_hooks_enabled.store(enabled, std::memory_order_relaxed);
}

void BeginExternalFloatingUrlOpenMac() {
  InstallFloatingPeekAppKitHooksMac();
  g_suppress_one_shot.store(true, std::memory_order_relaxed);
  g_suppress_until_ns.store(
      clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 1200000000ULL,
      std::memory_order_relaxed);
}

void ClearFloatingExternalOrderingSuppressionMac() {
  g_suppress_one_shot.store(false, std::memory_order_relaxed);
  g_suppress_until_ns.store(0, std::memory_order_relaxed);
}

void PrepareFloatingPeekWindowMac(gfx::NativeWindow window) {
  @autoreleasepool {
    InstallFloatingPeekAppKitHooksMac();
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const bool suppress_active =
        g_suppress_until_ns.load(std::memory_order_relaxed) != 0;
    const pid_t preserved_prev_pid =
        suppress_active ? g_floating_prev_app_pid : 0;
    ClearFloatingExternalFocusTracking();

    pid_t sender_pid = 0;
    NSAppleEventDescriptor* current_ae =
        [[NSAppleEventManager sharedAppleEventManager] currentAppleEvent];
    if (current_ae) {
      NSAppleEventDescriptor* pid_desc =
          [current_ae attributeDescriptorForKeyword:keySenderPIDAttr];
      if (pid_desc) {
        const pid_t cand = static_cast<pid_t>([pid_desc int32Value]);
        NSRunningApplication* self_app =
            [NSRunningApplication currentApplication];
        if (cand > 0 && (!self_app || cand != [self_app processIdentifier])) {
          NSRunningApplication* sender_app =
              [NSRunningApplication runningApplicationWithProcessIdentifier:cand];
          if (sender_app && [sender_app activationPolicy] ==
                                NSApplicationActivationPolicyRegular) {
            sender_pid = cand;
          }
        }
      }
    }

    if (sender_pid <= 0 && (![NSApp isActive] || suppress_active)) {
      NSRunningApplication* front =
          [[NSWorkspace sharedWorkspace] frontmostApplication];
      NSRunningApplication* self_app =
          [NSRunningApplication currentApplication];
      if (front && self_app &&
          [front processIdentifier] != [self_app processIdentifier] &&
          [front activationPolicy] == NSApplicationActivationPolicyRegular) {
        sender_pid = [front processIdentifier];
      } else if (preserved_prev_pid > 0) {
        sender_pid = preserved_prev_pid;
      } else if (suppress_active) {
        sender_pid = g_last_external_app_pid.load(std::memory_order_relaxed);
      }
    }

    g_floating_window_number = [nsw windowNumber];
    if (sender_pid > 0) {
      g_floating_prev_app_pid = sender_pid;
      g_floating_resign_observer = [[NSNotificationCenter defaultCenter]
          addObserverForName:NSApplicationWillResignActiveNotification
                      object:NSApp
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification*) {
                    ClearFloatingExternalPreviousAppOnly();
                  }];
    }
    ConfigureFloatingPeekWindowBehavior(nsw);
  }
}

void ActivateFloatingPeekWindowMac(gfx::NativeWindow window) {
  @autoreleasepool {
    InstallFloatingPeekAppKitHooksMac();
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    ConfigureFloatingPeekWindowBehavior(nsw);
    g_floating_window_number = [nsw windowNumber];
    const char* test_env = std::getenv("ASS_TEST_WINDOW");
    if (test_env && std::string_view(test_env) == "invisible") {
      [nsw orderFront:nil];
      return;
    }
    // Order ONLY this non-activating floating Peek window onto the active
    // Space (including over another app's fullscreen Space) and give it key
    // focus WITHOUT calling makeMainWindow or touching behind-the-scenes
    // browser windows.
    [nsw orderFrontRegardless];
    [nsw makeKeyAndOrderFront:nil];
    if (![NSApp isActive]) {
      if (@available(macOS 14.0, *)) {
        [[NSRunningApplication currentApplication] activateWithOptions:0];
      } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [[NSRunningApplication currentApplication]
            activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
      }
    }
    // Once ordered onto the active Space, clear MoveToActiveSpace so future
    // activations of Ass on Desktop 1 do not yank Little Ass off its Space.
    const NSInteger tracked_win = g_floating_window_number;
    __weak NSWindow* weak_nsw = nsw;
    dispatch_after(
        dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC),
        dispatch_get_main_queue(), ^{
          NSWindow* strong_nsw = weak_nsw;
          if (!strong_nsw || ![strong_nsw isVisible] ||
              [strong_nsw windowNumber] != tracked_win) {
            return;
          }
          [strong_nsw setCollectionBehavior:
                          ([strong_nsw collectionBehavior] &
                           ~NSWindowCollectionBehaviorMoveToActiveSpace)];
        });
  }
}

void ClearPreviousExternalAppMac() {
  @autoreleasepool {
    ClearFloatingExternalFocusTracking();
    ClearFloatingExternalOrderingSuppressionMac();
  }
}

void RestorePreviousExternalAppMac(gfx::NativeWindow closing_window) {
  @autoreleasepool {
    const pid_t prev_pid = g_floating_prev_app_pid;
    const NSInteger tracked_win = g_floating_window_number;
    ClearFloatingExternalFocusTracking();
    if (prev_pid <= 0 || ![NSApp isActive]) {
      return;
    }
    NSWindow* nsw = closing_window.GetNativeNSWindow();
    if (!nsw || [nsw windowNumber] != tracked_win) {
      return;
    }
    if ([NSApp keyWindow] != nsw && [NSApp mainWindow] != nsw) {
      return;
    }
    NSRunningApplication* prev_app =
        [NSRunningApplication runningApplicationWithProcessIdentifier:prev_pid];
    if (!prev_app || [prev_app isTerminated]) {
      return;
    }
    if (@available(macOS 14.0, *)) {
      [NSApp yieldActivationToApplication:prev_app];
      [prev_app activateWithOptions:0];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      [prev_app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
    }
  }
}

bool IsMacColorPanelVisible() {
  @autoreleasepool {
    return [NSColorPanel sharedColorPanelExists] &&
           [[NSColorPanel sharedColorPanel] isVisible];
  }
}

void InstallMacLiquidGlass(gfx::NativeWindow window,
                           const gfx::Rect& dip_rect_in_window,
                           float corner_radius,
                           bool dark,
                           std::optional<SkColor> tint_color) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [nsw setOpaque:NO];
    [nsw setBackgroundColor:[NSColor clearColor]];

    const NSRect content_bounds = [content bounds];
    CGFloat x = static_cast<CGFloat>(dip_rect_in_window.x());
    CGFloat w = static_cast<CGFloat>(dip_rect_in_window.width());
    CGFloat h = static_cast<CGFloat>(dip_rect_in_window.height());
    CGFloat y = [content isFlipped]
                    ? static_cast<CGFloat>(dip_rect_in_window.y())
                    : (content_bounds.size.height -
                       static_cast<CGFloat>(dip_rect_in_window.y()) - h);
    NSRect target_frame = content_bounds;
    NSAutoresizingMaskOptions target_mask =
        NSViewWidthSizable | NSViewHeightSizable;
    if (w > 0 && h > 0) {
      target_frame = NSMakeRect(x, y, w, h);
      if (!(x == 0 && y == 0 && w == content_bounds.size.width &&
            h == content_bounds.size.height)) {
        target_mask = NSViewNotSizable;
      }
    }

    if (@available(macOS 26.0, *)) {
      // Suppress AppKit's rectangular NSWindow shadow/rim so macOS never paints
      // square dark corners behind the rounded NSGlassEffectView.
      [nsw setHasShadow:NO];
      NSGlassEffectView* glass = nil;
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssGlassViewIdentifier]) {
          if ([sub isKindOfClass:[NSGlassEffectView class]]) {
            glass = static_cast<NSGlassEffectView*>(sub);
          } else {
            [sub removeFromSuperview];
          }
        }
      }
      [CATransaction begin];
      [CATransaction setDisableActions:YES];
      if (!glass) {
        glass = [[NSGlassEffectView alloc] initWithFrame:NSZeroRect];
        glass.identifier = kAssGlassViewIdentifier;
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      }
      glass.frame = target_frame;
      glass.autoresizingMask = target_mask;
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = static_cast<CGFloat>(corner_radius);
      glass.appearance = [NSAppearance
          appearanceNamed:(dark ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua)];
      if (tint_color.has_value()) {
        const SkColor c = *tint_color;
        glass.tintColor = [NSColor
            colorWithSRGBRed:static_cast<CGFloat>(SkColorGetR(c)) / 255.0
                       green:static_cast<CGFloat>(SkColorGetG(c)) / 255.0
                        blue:static_cast<CGFloat>(SkColorGetB(c)) / 255.0
                       alpha:static_cast<CGFloat>(SkColorGetA(c)) / 255.0];
      } else {
        glass.tintColor = nil;
      }
      if (@available(macOS 27.0, *)) {
        glass.effectIsInteractive = NO;
      }
      [CATransaction commit];
      return;
    }

    NSVisualEffectView* glass = nil;
    for (NSView* sub in [content subviews]) {
      if ([sub isKindOfClass:[NSVisualEffectView class]] &&
          [sub.identifier isEqualToString:kAssGlassViewIdentifier]) {
        glass = static_cast<NSVisualEffectView*>(sub);
        break;
      }
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (!glass) {
      glass = [[NSVisualEffectView alloc] initWithFrame:NSZeroRect];
      glass.identifier = kAssGlassViewIdentifier;
      glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      glass.state = NSVisualEffectStateActive;
      glass.wantsLayer = YES;
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }

    glass.frame = target_frame;
    glass.autoresizingMask = target_mask;
    glass.material =
        dark ? NSVisualEffectMaterialHUDWindow : NSVisualEffectMaterialPopover;
    glass.appearance = [NSAppearance
        appearanceNamed:(dark ? NSAppearanceNameVibrantDark
                              : NSAppearanceNameVibrantLight)];
    glass.state = NSVisualEffectStateActive;
    glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    glass.wantsLayer = YES;
    if (CALayer* layer = glass.layer) {
      layer.cornerRadius = static_cast<CGFloat>(corner_radius);
      layer.masksToBounds = YES;
      layer.borderWidth = 1.0;
      layer.borderColor =
          dark ? [[NSColor colorWithWhite:1.0 alpha:0.18] CGColor]
               : [[NSColor colorWithWhite:0.0 alpha:0.09] CGColor];
    }
    [CATransaction commit];
  }
}

void SetMainWindowSpaceGlassMac(gfx::NativeWindow window,
                                bool enabled,
                                SkColor chrome_color,
                                bool dark) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (!enabled) {
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssMainSpaceGlassId]) {
          [sub removeFromSuperview];
        }
      }
      SyncMainWindowCompositorOpacityMac(window, /*opaque=*/true);
      [nsw setOpaque:YES];
      [nsw setHasShadow:YES];
      nsw.backgroundColor = [NSColor
          colorWithSRGBRed:static_cast<CGFloat>(SkColorGetR(chrome_color)) / 255.0
                     green:static_cast<CGFloat>(SkColorGetG(chrome_color)) / 255.0
                      blue:static_cast<CGFloat>(SkColorGetB(chrome_color)) / 255.0
                     alpha:1.0];
      [CATransaction commit];
      [nsw invalidateShadow];
      return;
    }

    SyncMainWindowCompositorOpacityMac(window, /*opaque=*/false);
    [nsw setOpaque:NO];
    [nsw setHasShadow:YES];
    [nsw setBackgroundColor:[[NSColor windowBackgroundColor]
                                colorWithAlphaComponent:0.001]];
    [content setWantsLayer:YES];
    if (CALayer* content_layer = [content layer]) {
      content_layer.opaque = NO;
    }
    const NSRect bounds = [content bounds];
    if (bounds.size.width <= 0 || bounds.size.height <= 0) {
      [CATransaction commit];
      return;
    }

    if (@available(macOS 26.0, *)) {
      AssMainSpaceGlassView* glass = nil;
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssMainSpaceGlassId]) {
          if ([sub isKindOfClass:[AssMainSpaceGlassView class]]) {
            glass = static_cast<AssMainSpaceGlassView*>(sub);
          } else {
            [sub removeFromSuperview];
          }
        }
      }
      const BOOL created = (glass == nil);
      if (created) {
        glass = [[AssMainSpaceGlassView alloc] initWithFrame:bounds];
        glass.identifier = kAssMainSpaceGlassId;
        glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        glass.wantsLayer = YES;
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      } else if ([[content subviews] firstObject] != glass) {
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      }
      const BOOL frame_changed = created || !NSEqualRects(glass.frame, bounds);
      glass.wantsLayer = YES;
      glass.frame = bounds;
      glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = 0.0;
      glass.appearance = [NSAppearance
          appearanceNamed:(dark ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua)];
      glass.tintColor = [NSColor
          colorWithSRGBRed:static_cast<CGFloat>(SkColorGetR(chrome_color)) / 255.0
                     green:static_cast<CGFloat>(SkColorGetG(chrome_color)) / 255.0
                      blue:static_cast<CGFloat>(SkColorGetB(chrome_color)) / 255.0
                     alpha:(dark ? 0.56 : 0.64)];
      if (@available(macOS 27.0, *)) {
        glass.effectIsInteractive = NO;
      }
      if (frame_changed) {
        [glass setNeedsLayout:YES];
        [glass layoutSubtreeIfNeeded];
        [glass setNeedsDisplay:YES];
      }
      [CATransaction commit];
      if (created || frame_changed) {
        [nsw invalidateShadow];
      }
      return;
    }

    AssMainSpaceVisualEffectView* glass = nil;
    for (NSView* sub in [[content subviews] copy]) {
      if ([sub.identifier isEqualToString:kAssMainSpaceGlassId]) {
        if ([sub isKindOfClass:[AssMainSpaceVisualEffectView class]]) {
          glass = static_cast<AssMainSpaceVisualEffectView*>(sub);
        } else {
          [sub removeFromSuperview];
        }
      }
    }
    const BOOL created = (glass == nil);
    if (created) {
      glass = [[AssMainSpaceVisualEffectView alloc] initWithFrame:bounds];
      glass.identifier = kAssMainSpaceGlassId;
      glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      glass.wantsLayer = YES;
      glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      glass.state = NSVisualEffectStateActive;
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    } else if ([[content subviews] firstObject] != glass) {
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }
    const BOOL frame_changed = created || !NSEqualRects(glass.frame, bounds);
    glass.wantsLayer = YES;
    glass.frame = bounds;
    glass.material = NSVisualEffectMaterialSidebar;
    glass.appearance = [NSAppearance
        appearanceNamed:(dark ? NSAppearanceNameVibrantDark
                              : NSAppearanceNameVibrantLight)];
    glass.state = NSVisualEffectStateActive;
    glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    if (frame_changed) {
      [glass setNeedsLayout:YES];
      [glass layoutSubtreeIfNeeded];
      [glass setNeedsDisplay:YES];
    }
    [CATransaction commit];
    if (created || frame_changed) {
      [nsw invalidateShadow];
    }
  }
}

void SyncMainWindowCompositorOpacityMac(gfx::NativeWindow window, bool opaque) {
  bool changed = false;
  if (auto* host =
          views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(window)) {
    if (!host->layer() || host->layer()->fills_bounds_opaquely() != opaque) {
      changed = true;
      host->SetLayerAndCompositorOpaque(opaque);
    }
  }
  if (changed) {
    if (views::Widget* widget =
            views::Widget::GetWidgetForNativeWindow(window)) {
      if (views::View* root = widget->GetRootView()) {
        root->SchedulePaint();
      }
      if (widget->non_client_view() &&
          widget->non_client_view()->frame_view()) {
        widget->non_client_view()->frame_view()->SchedulePaint();
      }
    }
  }
}

void InvalidateMainWindowSpaceGlassMac(gfx::NativeWindow window) {
  @autoreleasepool {
    SyncMainWindowCompositorOpacityMac(window, /*opaque=*/false);
    if (views::Widget* widget =
            views::Widget::GetWidgetForNativeWindow(window)) {
      if (views::View* root = widget->GetRootView()) {
        root->SchedulePaint();
      }
      if (widget->non_client_view() &&
          widget->non_client_view()->frame_view()) {
        widget->non_client_view()->frame_view()->SchedulePaint();
      }
    }
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (NSView* sub in [[content subviews] copy]) {
      if ([sub.identifier isEqualToString:kAssMainSpaceGlassId]) {
        [sub setNeedsLayout:YES];
        [sub layoutSubtreeIfNeeded];
        [sub setNeedsDisplay:YES];
      }
    }
    [content setNeedsDisplay:YES];
    [CATransaction commit];
    [nsw invalidateShadow];
  }
}

void SetWindowAlphaMac(gfx::NativeWindow window, float alpha, int duration_ms) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const CGFloat clamped =
        static_cast<CGFloat>(alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha));
    if (duration_ms <= 0) {
      [nsw setAlphaValue:clamped];
      return;
    }
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext* ctx) {
          ctx.duration = static_cast<NSTimeInterval>(duration_ms) / 1000.0;
          ctx.timingFunction =
              [CAMediaTimingFunction functionWithControlPoints:0.23f
                                                              :1.0f
                                                              :0.32f
                                                              :1.0f];
          [[nsw animator] setAlphaValue:clamped];
        }
        completionHandler:nil];
  }
}

void SetWindowFrameAndAlphaMac(gfx::NativeWindow window,
                               const gfx::Rect& screen_rect,
                               float alpha,
                               int duration_ms) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const NSRect target_frame = gfx::ScreenRectToNSRect(screen_rect);
    const CGFloat clamped =
        static_cast<CGFloat>(alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha));
    if (duration_ms <= 0) {
      [nsw setFrame:target_frame display:YES];
      [nsw setAlphaValue:clamped];
      return;
    }
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext* ctx) {
          ctx.duration = static_cast<NSTimeInterval>(duration_ms) / 1000.0;
          ctx.timingFunction =
              (clamped >= 0.5)
                  ? [CAMediaTimingFunction functionWithControlPoints:0.22f
                                                                  :1.0f
                                                                  :0.36f
                                                                  :1.0f]
                  : [CAMediaTimingFunction functionWithControlPoints:0.4f
                                                                  :0.0f
                                                                  :0.2f
                                                                  :1.0f];
          [[nsw animator] setFrame:target_frame display:YES];
          [[nsw animator] setAlphaValue:clamped];
        }
        completionHandler:nil];
  }
}

bool IsLeftMouseButtonPressedMac() {
  @autoreleasepool {
    return ([NSEvent pressedMouseButtons] & 1) != 0;
  }
}

void EnableInactiveMouseTrackingMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setAcceptsMouseMovedEvents:YES];
  }
}

void SetWindowIgnoresMouseEventsMac(gfx::NativeWindow window, bool ignores) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setOpaque:NO];
    [nsw setBackgroundColor:[NSColor clearColor]];
    [nsw setHasShadow:NO];
    [nsw setIgnoresMouseEvents:(ignores ? YES : NO)];
  }
}

void EnableMovableByBackgroundMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setMovableByWindowBackground:YES];
  }
}

void ApplyWindowChromeColorMac(gfx::NativeWindow window, SkColor color) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    nsw.backgroundColor = [NSColor
        colorWithSRGBRed:static_cast<CGFloat>(SkColorGetR(color)) / 255.0
                   green:static_cast<CGFloat>(SkColorGetG(color)) / 255.0
                    blue:static_cast<CGFloat>(SkColorGetB(color)) / 255.0
                   alpha:static_cast<CGFloat>(SkColorGetA(color)) / 255.0];
    [CATransaction commit];
  }
}

void SetWindowBoundsImmediateMac(gfx::NativeWindow window,
                                 const gfx::Rect& screen_rect) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [nsw setFrame:gfx::ScreenRectToNSRect(screen_rect) display:NO animate:NO];
    [CATransaction commit];
  }
}

bool IsControlKeyPressedMac() {
  @autoreleasepool {
    return ([NSEvent modifierFlags] & NSEventModifierFlagControl) != 0;
  }
}

void RemoveMruCtrlReleaseMonitor() {
  @autoreleasepool {
    MruReleaseCallbackStorage().Reset();
    if (g_mru_flags_monitor) {
      [NSEvent removeMonitor:g_mru_flags_monitor];
      g_mru_flags_monitor = nil;
    }
  }
}

void InstallMruCtrlReleaseMonitor(base::RepeatingClosure on_ctrl_release) {
  @autoreleasepool {
    RemoveMruCtrlReleaseMonitor();
    MruReleaseCallbackStorage() = std::move(on_ctrl_release);
    g_mru_flags_monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:NSEventMaskFlagsChanged
                                     handler:^NSEvent*(NSEvent* event) {
          if (([event modifierFlags] & NSEventModifierFlagControl) == 0) {
            base::RepeatingClosure cb = MruReleaseCallbackStorage();
            RemoveMruCtrlReleaseMonitor();
            if (cb) {
              cb.Run();
            }
          }
          return event;
        }];
  }
}

}  // namespace ass_sidebar
