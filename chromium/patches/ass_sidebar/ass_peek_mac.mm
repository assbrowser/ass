// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_sidebar/ass_peek_mac.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include <utility>

#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "ui/gfx/mac/coordinate_conversion.h"

namespace ass_sidebar {

namespace {
NSString* const kAssGlassViewIdentifier = @"dev.ass.browser.LiquidGlassView";

base::RepeatingClosure& MruReleaseCallbackStorage() {
  static base::NoDestructor<base::RepeatingClosure> cb;
  return *cb;
}

id g_mru_flags_monitor = nil;
}  // namespace

void ActivateFloatingPeekWindowMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setCollectionBehavior:([nsw collectionBehavior] |
                                NSWindowCollectionBehaviorMoveToActiveSpace |
                                NSWindowCollectionBehaviorFullScreenAuxiliary)];
    [nsw setLevel:NSFloatingWindowLevel];
    // Activate Ass so this floating Peek card acquires key focus without
    // forcing all behind-the-scenes browser windows forward over external apps.
    [NSApp activateIgnoringOtherApps:YES];
    [nsw makeKeyAndOrderFront:nil];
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
