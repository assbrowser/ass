// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_webui/ass_spaces_menu_mac.h"

#import <AppKit/AppKit.h>

#include <algorithm>
#include <string>
#include <string_view>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/sys_string_conversions.h"
#include "base/values.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "components/prefs/pref_service.h"
#include "ui/base/base_window.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/native_ui_types.h"
#include "url/gurl.h"

@interface AssSpacesMenuDelegate : NSObject <NSMenuDelegate, NSMenuItemValidation>
+ (instancetype)sharedInstance;
- (void)performSpaceCommand:(id)sender;
- (BOOL)validateMenuItem:(NSMenuItem*)menuItem;
@end

@interface AssAgentsMenuDelegate : NSObject <NSMenuDelegate, NSMenuItemValidation>
+ (instancetype)sharedInstance;
- (void)toggleAgentAccess:(id)sender;
- (void)openAgentsPanel:(id)sender;
- (void)switchToAgentSpace:(id)sender;
- (void)stopAllAgents:(id)sender;
- (BOOL)validateMenuItem:(NSMenuItem*)menuItem;
@end

namespace ass_webui {
namespace {

constexpr NSInteger kDynamicSpacesSepTag = 40319;

NSImage* BuildSpaceTemplateIcon(const std::string& icon_id) {
  const NSSize sz = NSMakeSize(14, 14);
  NSImage* img = [NSImage
      imageWithSize:sz
            flipped:YES
     drawingHandler:^BOOL(NSRect) {
       [[NSColor blackColor] setStroke];
       [[NSColor blackColor] setFill];
       auto stroke = [](NSBezierPath* path, CGFloat width = 1.25) {
         path.lineWidth = width;
         path.lineCapStyle = NSLineCapStyleRound;
         path.lineJoinStyle = NSLineJoinStyleRound;
         [path stroke];
       };

       if (icon_id == "briefcase") {
         stroke([NSBezierPath bezierPathWithRoundedRect:NSMakeRect(2, 4.5, 10, 7)
                                                xRadius:1.4
                                                yRadius:1.4]);
         NSBezierPath* h = [NSBezierPath bezierPath];
         [h moveToPoint:NSMakePoint(5, 4.5)];
         [h lineToPoint:NSMakePoint(5, 3.2)];
         [h lineToPoint:NSMakePoint(9, 3.2)];
         [h lineToPoint:NSMakePoint(9, 4.5)];
         stroke(h);
       } else if (icon_id == "sparkle" || icon_id == "spark") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 1.8)];
         [p curveToPoint:NSMakePoint(12.2, 7)
            controlPoint1:NSMakePoint(7.6, 5)
            controlPoint2:NSMakePoint(9, 6.4)];
         [p curveToPoint:NSMakePoint(7, 12.2)
            controlPoint1:NSMakePoint(9, 7.6)
            controlPoint2:NSMakePoint(7.6, 9)];
         [p curveToPoint:NSMakePoint(1.8, 7)
            controlPoint1:NSMakePoint(6.4, 9)
            controlPoint2:NSMakePoint(5, 7.6)];
         [p curveToPoint:NSMakePoint(7, 1.8)
            controlPoint1:NSMakePoint(5, 6.4)
            controlPoint2:NSMakePoint(6.4, 5)];
         stroke(p);
       } else if (icon_id == "code") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(4.8, 4.4)];
         [p lineToPoint:NSMakePoint(2.2, 7)];
         [p lineToPoint:NSMakePoint(4.8, 9.6)];
         [p moveToPoint:NSMakePoint(9.2, 4.4)];
         [p lineToPoint:NSMakePoint(11.8, 7)];
         [p lineToPoint:NSMakePoint(9.2, 9.6)];
         [p moveToPoint:NSMakePoint(7.9, 3.4)];
         [p lineToPoint:NSMakePoint(6.1, 10.6)];
         stroke(p);
       } else if (icon_id == "book") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.5, 3.3)];
         [p lineToPoint:NSMakePoint(6.8, 3.8)];
         [p lineToPoint:NSMakePoint(6.8, 11.2)];
         [p lineToPoint:NSMakePoint(2.5, 10.6)];
         [p closePath];
         [p moveToPoint:NSMakePoint(11.5, 3.3)];
         [p lineToPoint:NSMakePoint(7.2, 3.8)];
         [p lineToPoint:NSMakePoint(7.2, 11.2)];
         [p lineToPoint:NSMakePoint(11.5, 10.6)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "globe") {
         stroke([NSBezierPath bezierPathWithOvalInRect:NSMakeRect(2.1, 2.1, 9.8, 9.8)]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.3, 7)];
         [p lineToPoint:NSMakePoint(11.7, 7)];
         [p moveToPoint:NSMakePoint(7, 2.1)];
         [p lineToPoint:NSMakePoint(7, 11.9)];
         stroke(p);
       } else if (icon_id == "terminal") {
         stroke([NSBezierPath bezierPathWithRoundedRect:NSMakeRect(2, 2.8, 10, 8.4)
                                                xRadius:1.5
                                                yRadius:1.5]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(4.2, 5.6)];
         [p lineToPoint:NSMakePoint(6.0, 7.1)];
         [p lineToPoint:NSMakePoint(4.2, 8.6)];
         [p moveToPoint:NSMakePoint(7.2, 8.6)];
         [p lineToPoint:NSMakePoint(9.8, 8.6)];
         stroke(p);
       } else if (icon_id == "star") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2)];
         [p lineToPoint:NSMakePoint(8.5, 5.1)];
         [p lineToPoint:NSMakePoint(11.9, 5.6)];
         [p lineToPoint:NSMakePoint(9.4, 8.0)];
         [p lineToPoint:NSMakePoint(10.0, 11.4)];
         [p lineToPoint:NSMakePoint(7, 9.8)];
         [p lineToPoint:NSMakePoint(4.0, 11.4)];
         [p lineToPoint:NSMakePoint(4.6, 8.0)];
         [p lineToPoint:NSMakePoint(2.1, 5.6)];
         [p lineToPoint:NSMakePoint(5.5, 5.1)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "home") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.4, 6.4)];
         [p lineToPoint:NSMakePoint(7, 2.5)];
         [p lineToPoint:NSMakePoint(11.6, 6.4)];
         [p lineToPoint:NSMakePoint(11.6, 11.5)];
         [p lineToPoint:NSMakePoint(2.4, 11.5)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "shield") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2.0)];
         [p lineToPoint:NSMakePoint(11.2, 3.6)];
         [p lineToPoint:NSMakePoint(11.2, 7.1)];
         [p curveToPoint:NSMakePoint(7, 12.1)
            controlPoint1:NSMakePoint(11.2, 9.6)
            controlPoint2:NSMakePoint(9.4, 11.3)];
         [p curveToPoint:NSMakePoint(2.8, 7.1)
            controlPoint1:NSMakePoint(4.6, 11.3)
            controlPoint2:NSMakePoint(2.8, 9.6)];
         [p lineToPoint:NSMakePoint(2.8, 3.6)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "folder") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.1, 4.1)];
         [p lineToPoint:NSMakePoint(5.2, 4.1)];
         [p lineToPoint:NSMakePoint(6.4, 5.3)];
         [p lineToPoint:NSMakePoint(11.9, 5.3)];
         [p lineToPoint:NSMakePoint(11.9, 10.9)];
         [p lineToPoint:NSMakePoint(2.1, 10.9)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "bolt") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7.9, 2.0)];
         [p lineToPoint:NSMakePoint(3.4, 7.6)];
         [p lineToPoint:NSMakePoint(6.8, 7.6)];
         [p lineToPoint:NSMakePoint(6.1, 12.0)];
         [p lineToPoint:NSMakePoint(10.6, 6.4)];
         [p lineToPoint:NSMakePoint(7.2, 6.4)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "moon") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p appendBezierPathWithArcWithCenter:NSMakePoint(7.3, 7)
                                      radius:4.5
                                  startAngle:40
                                    endAngle:305
                                   clockwise:NO];
         [p closePath];
         stroke(p);
       } else if (icon_id == "layers") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2.2)];
         [p lineToPoint:NSMakePoint(11.8, 4.9)];
         [p lineToPoint:NSMakePoint(7, 7.6)];
         [p lineToPoint:NSMakePoint(2.2, 4.9)];
         [p closePath];
         [p moveToPoint:NSMakePoint(2.2, 7.3)];
         [p lineToPoint:NSMakePoint(7, 10.0)];
         [p lineToPoint:NSMakePoint(11.8, 7.3)];
         [p moveToPoint:NSMakePoint(2.2, 9.5)];
         [p lineToPoint:NSMakePoint(7, 12.2)];
         [p lineToPoint:NSMakePoint(11.8, 9.5)];
         stroke(p);
       } else if (icon_id == "cube") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2.0)];
         [p lineToPoint:NSMakePoint(11.5, 4.6)];
         [p lineToPoint:NSMakePoint(11.5, 9.4)];
         [p lineToPoint:NSMakePoint(7, 12.0)];
         [p lineToPoint:NSMakePoint(2.5, 9.4)];
         [p lineToPoint:NSMakePoint(2.5, 4.6)];
         [p closePath];
         [p moveToPoint:NSMakePoint(2.5, 4.6)];
         [p lineToPoint:NSMakePoint(7, 7.1)];
         [p lineToPoint:NSMakePoint(11.5, 4.6)];
         [p moveToPoint:NSMakePoint(7, 7.1)];
         [p lineToPoint:NSMakePoint(7, 12.0)];
         stroke(p);
       } else if (icon_id == "compass") {
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(2.1, 2.1, 9.8, 9.8)]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(9.1, 4.9)];
         [p lineToPoint:NSMakePoint(7.8, 7.8)];
         [p lineToPoint:NSMakePoint(4.9, 9.1)];
         [p lineToPoint:NSMakePoint(6.2, 6.2)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "flame") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2.0)];
         [p curveToPoint:NSMakePoint(10.5, 8.2)
            controlPoint1:NSMakePoint(7.5, 4.0)
            controlPoint2:NSMakePoint(10.5, 5.4)];
         [p curveToPoint:NSMakePoint(3.5, 8.2)
            controlPoint1:NSMakePoint(10.5, 10.6)
            controlPoint2:NSMakePoint(3.5, 10.6)];
         [p curveToPoint:NSMakePoint(5.2, 5.0)
            controlPoint1:NSMakePoint(3.5, 6.8)
            controlPoint2:NSMakePoint(4.3, 5.8)];
         [p curveToPoint:NSMakePoint(6.6, 7.1)
            controlPoint1:NSMakePoint(5.3, 6.2)
            controlPoint2:NSMakePoint(5.9, 6.9)];
         [p curveToPoint:NSMakePoint(7, 2.0)
            controlPoint1:NSMakePoint(6.2, 5.8)
            controlPoint2:NSMakePoint(6.4, 3.8)];
         stroke(p);
       } else if (icon_id == "heart") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 11.8)];
         [p curveToPoint:NSMakePoint(2.2, 5.6)
            controlPoint1:NSMakePoint(4.0, 9.8)
            controlPoint2:NSMakePoint(2.2, 7.8)];
         [p curveToPoint:NSMakePoint(7, 4.5)
            controlPoint1:NSMakePoint(2.2, 2.6)
            controlPoint2:NSMakePoint(5.8, 2.4)];
         [p curveToPoint:NSMakePoint(11.8, 5.6)
            controlPoint1:NSMakePoint(8.2, 2.4)
            controlPoint2:NSMakePoint(11.8, 2.6)];
         [p curveToPoint:NSMakePoint(7, 11.8)
            controlPoint1:NSMakePoint(11.8, 7.8)
            controlPoint2:NSMakePoint(10.0, 9.8)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "music") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(5.2, 10.5)];
         [p lineToPoint:NSMakePoint(5.2, 3.7)];
         [p lineToPoint:NSMakePoint(11.0, 2.4)];
         [p lineToPoint:NSMakePoint(11.0, 9.3)];
         stroke(p);
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(2.8, 9.3, 2.4, 2.4)]);
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(8.6, 8.1, 2.4, 2.4)]);
       } else if (icon_id == "camera") {
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(2.1, 4.2, 9.8, 7.2)
                               xRadius:1.4
                               yRadius:1.4]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(5.1, 4.2)];
         [p lineToPoint:NSMakePoint(5.9, 2.7)];
         [p lineToPoint:NSMakePoint(8.1, 2.7)];
         [p lineToPoint:NSMakePoint(8.9, 4.2)];
         stroke(p);
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(5.1, 5.9, 3.8, 3.8)]);
       } else if (icon_id == "pen") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(9.3, 2.5)];
         [p lineToPoint:NSMakePoint(11.5, 4.7)];
         [p lineToPoint:NSMakePoint(4.9, 11.3)];
         [p lineToPoint:NSMakePoint(2.2, 11.8)];
         [p lineToPoint:NSMakePoint(2.7, 9.1)];
         [p closePath];
         [p moveToPoint:NSMakePoint(8.1, 3.7)];
         [p lineToPoint:NSMakePoint(10.3, 5.9)];
         stroke(p);
       } else if (icon_id == "rocket") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 2.0)];
         [p curveToPoint:NSMakePoint(9.3, 8.0)
            controlPoint1:NSMakePoint(8.8, 3.4)
            controlPoint2:NSMakePoint(9.5, 5.4)];
         [p lineToPoint:NSMakePoint(4.7, 8.0)];
         [p curveToPoint:NSMakePoint(7, 2.0)
            controlPoint1:NSMakePoint(4.5, 5.4)
            controlPoint2:NSMakePoint(5.2, 3.4)];
         [p moveToPoint:NSMakePoint(4.7, 8.0)];
         [p lineToPoint:NSMakePoint(3.2, 9.9)];
         [p lineToPoint:NSMakePoint(5.1, 9.9)];
         [p moveToPoint:NSMakePoint(9.3, 8.0)];
         [p lineToPoint:NSMakePoint(10.8, 9.9)];
         [p lineToPoint:NSMakePoint(8.9, 9.9)];
         [p moveToPoint:NSMakePoint(6.1, 10.1)];
         [p lineToPoint:NSMakePoint(7, 12.1)];
         [p lineToPoint:NSMakePoint(7.9, 10.1)];
         stroke(p);
       } else if (icon_id == "leaf") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.6, 11.4)];
         [p curveToPoint:NSMakePoint(11.4, 2.6)
            controlPoint1:NSMakePoint(2.6, 6.0)
            controlPoint2:NSMakePoint(6.0, 2.9)];
         [p curveToPoint:NSMakePoint(2.6, 11.4)
            controlPoint1:NSMakePoint(11.6, 8.3)
            controlPoint2:NSMakePoint(8.2, 11.4)];
         [p moveToPoint:NSMakePoint(2.6, 11.4)];
         [p lineToPoint:NSMakePoint(7.4, 6.6)];
         stroke(p);
       } else if (icon_id == "sun") {
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(4.7, 4.7, 4.6, 4.6)]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7, 1.8)];
         [p lineToPoint:NSMakePoint(7, 3.0)];
         [p moveToPoint:NSMakePoint(7, 11.0)];
         [p lineToPoint:NSMakePoint(7, 12.2)];
         [p moveToPoint:NSMakePoint(1.8, 7)];
         [p lineToPoint:NSMakePoint(3.0, 7)];
         [p moveToPoint:NSMakePoint(11.0, 7)];
         [p lineToPoint:NSMakePoint(12.2, 7)];
         [p moveToPoint:NSMakePoint(3.3, 3.3)];
         [p lineToPoint:NSMakePoint(4.2, 4.2)];
         [p moveToPoint:NSMakePoint(9.8, 9.8)];
         [p lineToPoint:NSMakePoint(10.7, 10.7)];
         [p moveToPoint:NSMakePoint(3.3, 10.7)];
         [p lineToPoint:NSMakePoint(4.2, 9.8)];
         [p moveToPoint:NSMakePoint(9.8, 4.2)];
         [p lineToPoint:NSMakePoint(10.7, 3.3)];
         stroke(p);
       } else if (icon_id == "cloud") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(4.1, 10.7)];
         [p lineToPoint:NSMakePoint(10.0, 10.7)];
         [p curveToPoint:NSMakePoint(10.3, 5.9)
            controlPoint1:NSMakePoint(12.4, 10.7)
            controlPoint2:NSMakePoint(12.6, 6.0)];
         [p curveToPoint:NSMakePoint(3.8, 6.8)
            controlPoint1:NSMakePoint(9.7, 2.9)
            controlPoint2:NSMakePoint(4.4, 3.3)];
         [p curveToPoint:NSMakePoint(4.1, 10.7)
            controlPoint1:NSMakePoint(1.8, 7.0)
            controlPoint2:NSMakePoint(1.9, 10.7)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "coffee") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.6, 5.2)];
         [p lineToPoint:NSMakePoint(9.6, 5.2)];
         [p lineToPoint:NSMakePoint(9.6, 8.4)];
         [p curveToPoint:NSMakePoint(6.8, 11.2)
            controlPoint1:NSMakePoint(9.6, 10.0)
            controlPoint2:NSMakePoint(8.4, 11.2)];
         [p lineToPoint:NSMakePoint(5.4, 11.2)];
         [p curveToPoint:NSMakePoint(2.6, 8.4)
            controlPoint1:NSMakePoint(3.8, 11.2)
            controlPoint2:NSMakePoint(2.6, 10.0)];
         [p closePath];
         [p moveToPoint:NSMakePoint(9.6, 6.1)];
         [p lineToPoint:NSMakePoint(10.4, 6.1)];
         [p curveToPoint:NSMakePoint(10.4, 8.9)
            controlPoint1:NSMakePoint(12.2, 6.1)
            controlPoint2:NSMakePoint(12.2, 8.9)];
         [p lineToPoint:NSMakePoint(9.6, 8.9)];
         [p moveToPoint:NSMakePoint(4.8, 2.3)];
         [p lineToPoint:NSMakePoint(4.8, 3.7)];
         [p moveToPoint:NSMakePoint(7.0, 2.3)];
         [p lineToPoint:NSMakePoint(7.0, 3.7)];
         stroke(p);
       } else if (icon_id == "cpu") {
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(3.5, 3.5, 7.0, 7.0)
                               xRadius:1.2
                               yRadius:1.2]);
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(5.6, 5.6, 2.8, 2.8)
                               xRadius:0.4
                               yRadius:0.4]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(5.6, 2.0)];
         [p lineToPoint:NSMakePoint(5.6, 3.5)];
         [p moveToPoint:NSMakePoint(8.4, 2.0)];
         [p lineToPoint:NSMakePoint(8.4, 3.5)];
         [p moveToPoint:NSMakePoint(5.6, 10.5)];
         [p lineToPoint:NSMakePoint(5.6, 12.0)];
         [p moveToPoint:NSMakePoint(8.4, 10.5)];
         [p lineToPoint:NSMakePoint(8.4, 12.0)];
         [p moveToPoint:NSMakePoint(2.0, 5.6)];
         [p lineToPoint:NSMakePoint(3.5, 5.6)];
         [p moveToPoint:NSMakePoint(2.0, 8.4)];
         [p lineToPoint:NSMakePoint(3.5, 8.4)];
         [p moveToPoint:NSMakePoint(10.5, 5.6)];
         [p lineToPoint:NSMakePoint(12.0, 5.6)];
         [p moveToPoint:NSMakePoint(10.5, 8.4)];
         [p lineToPoint:NSMakePoint(12.0, 8.4)];
         stroke(p);
       } else if (icon_id == "database") {
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(2.8, 2.1, 8.4, 3.2)]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.8, 3.7)];
         [p lineToPoint:NSMakePoint(2.8, 10.3)];
         [p curveToPoint:NSMakePoint(11.2, 10.3)
            controlPoint1:NSMakePoint(2.8, 12.2)
            controlPoint2:NSMakePoint(11.2, 12.2)];
         [p lineToPoint:NSMakePoint(11.2, 3.7)];
         [p moveToPoint:NSMakePoint(2.8, 7.0)];
         [p curveToPoint:NSMakePoint(11.2, 7.0)
            controlPoint1:NSMakePoint(2.8, 8.9)
            controlPoint2:NSMakePoint(11.2, 8.9)];
         stroke(p);
       } else if (icon_id == "mail") {
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(2.1, 3.1, 9.8, 7.8)
                               xRadius:1.4
                               yRadius:1.4]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.4, 4.0)];
         [p lineToPoint:NSMakePoint(7.0, 7.5)];
         [p lineToPoint:NSMakePoint(11.6, 4.0)];
         stroke(p);
       } else if (icon_id == "message") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(3.1, 2.6)];
         [p lineToPoint:NSMakePoint(10.9, 2.6)];
         [p curveToPoint:NSMakePoint(11.9, 3.6)
            controlPoint1:NSMakePoint(11.5, 2.6)
            controlPoint2:NSMakePoint(11.9, 3.0)];
         [p lineToPoint:NSMakePoint(11.9, 8.6)];
         [p curveToPoint:NSMakePoint(10.9, 9.6)
            controlPoint1:NSMakePoint(11.9, 9.2)
            controlPoint2:NSMakePoint(11.5, 9.6)];
         [p lineToPoint:NSMakePoint(6.3, 9.6)];
         [p lineToPoint:NSMakePoint(3.8, 11.6)];
         [p lineToPoint:NSMakePoint(3.8, 9.6)];
         [p lineToPoint:NSMakePoint(3.1, 9.6)];
         [p curveToPoint:NSMakePoint(2.1, 8.6)
            controlPoint1:NSMakePoint(2.5, 9.6)
            controlPoint2:NSMakePoint(2.1, 9.2)];
         [p lineToPoint:NSMakePoint(2.1, 3.6)];
         [p curveToPoint:NSMakePoint(3.1, 2.6)
            controlPoint1:NSMakePoint(2.1, 3.0)
            controlPoint2:NSMakePoint(2.5, 2.6)];
         [p closePath];
         stroke(p);
       } else if (icon_id == "chart") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.4, 11.5)];
         [p lineToPoint:NSMakePoint(11.6, 11.5)];
         [p moveToPoint:NSMakePoint(4.0, 11.5)];
         [p lineToPoint:NSMakePoint(4.0, 7.9)];
         [p moveToPoint:NSMakePoint(7.0, 11.5)];
         [p lineToPoint:NSMakePoint(7.0, 4.0)];
         [p moveToPoint:NSMakePoint(10.0, 11.5)];
         [p lineToPoint:NSMakePoint(10.0, 6.1)];
         stroke(p);
       } else if (icon_id == "calendar") {
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(2.2, 3.1, 9.6, 8.6)
                               xRadius:1.4
                               yRadius:1.4]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.2, 5.9)];
         [p lineToPoint:NSMakePoint(11.8, 5.9)];
         [p moveToPoint:NSMakePoint(4.9, 2.0)];
         [p lineToPoint:NSMakePoint(4.9, 4.1)];
         [p moveToPoint:NSMakePoint(9.1, 2.0)];
         [p lineToPoint:NSMakePoint(9.1, 4.1)];
         stroke(p);
       } else if (icon_id == "clock") {
         stroke([NSBezierPath
             bezierPathWithOvalInRect:NSMakeRect(2.2, 2.2, 9.6, 9.6)]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(7.0, 4.4)];
         [p lineToPoint:NSMakePoint(7.0, 7.2)];
         [p lineToPoint:NSMakePoint(9.0, 8.4)];
         stroke(p);
       } else if (icon_id == "lock") {
         stroke([NSBezierPath
             bezierPathWithRoundedRect:NSMakeRect(3.0, 6.3, 8.0, 5.4)
                               xRadius:1.2
                               yRadius:1.2]);
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(4.8, 6.3)];
         [p lineToPoint:NSMakePoint(4.8, 4.6)];
         [p curveToPoint:NSMakePoint(9.2, 4.6)
            controlPoint1:NSMakePoint(4.8, 2.2)
            controlPoint2:NSMakePoint(9.2, 2.2)];
         [p lineToPoint:NSMakePoint(9.2, 6.3)];
         stroke(p);
       } else if (icon_id == "map") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.3, 3.7)];
         [p lineToPoint:NSMakePoint(5.2, 2.5)];
         [p lineToPoint:NSMakePoint(8.8, 3.7)];
         [p lineToPoint:NSMakePoint(11.7, 2.5)];
         [p lineToPoint:NSMakePoint(11.7, 10.3)];
         [p lineToPoint:NSMakePoint(8.8, 11.5)];
         [p lineToPoint:NSMakePoint(5.2, 10.3)];
         [p lineToPoint:NSMakePoint(2.3, 11.5)];
         [p closePath];
         [p moveToPoint:NSMakePoint(5.2, 2.5)];
         [p lineToPoint:NSMakePoint(5.2, 10.3)];
         [p moveToPoint:NSMakePoint(8.8, 3.7)];
         [p lineToPoint:NSMakePoint(8.8, 11.5)];
         stroke(p);
       } else if (icon_id == "wand") {
         NSBezierPath* p = [NSBezierPath bezierPath];
         [p moveToPoint:NSMakePoint(2.6, 11.4)];
         [p lineToPoint:NSMakePoint(9.1, 4.9)];
         [p moveToPoint:NSMakePoint(8.1, 3.8)];
         [p lineToPoint:NSMakePoint(10.2, 5.9)];
         [p moveToPoint:NSMakePoint(10.9, 1.7)];
         [p lineToPoint:NSMakePoint(10.9, 3.2)];
         [p moveToPoint:NSMakePoint(10.1, 2.45)];
         [p lineToPoint:NSMakePoint(11.7, 2.45)];
         [p moveToPoint:NSMakePoint(11.9, 6.7)];
         [p lineToPoint:NSMakePoint(11.9, 7.9)];
         [p moveToPoint:NSMakePoint(11.3, 7.3)];
         [p lineToPoint:NSMakePoint(12.5, 7.3)];
         [p moveToPoint:NSMakePoint(5.6, 2.0)];
         [p lineToPoint:NSMakePoint(5.6, 3.2)];
         [p moveToPoint:NSMakePoint(5.0, 2.6)];
         [p lineToPoint:NSMakePoint(6.2, 2.6)];
         stroke(p);
       } else {
         stroke([NSBezierPath bezierPathWithOvalInRect:NSMakeRect(2.4, 2.4, 9.2, 9.2)]);
       }
       return YES;
     }];
  [img setTemplate:YES];
  return img;
}

NSMenuItem* MakeCmdItem(NSString* title,
                        NSInteger tag,
                        NSString* key_equiv,
                        NSEventModifierFlags mask) {
  NSMenuItem* item =
      [[NSMenuItem alloc] initWithTitle:title
                                 action:@selector(performSpaceCommand:)
                          keyEquivalent:key_equiv ?: @""];
  item.target = [AssSpacesMenuDelegate sharedInstance];
  item.tag = tag;
  item.keyEquivalentModifierMask = mask;
  item.enabled = YES;
  return item;
}

bool IsNormalProfileBrowser(BrowserWindowInterface* b) {
  return b && b->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
         b->GetProfile() && !b->GetProfile()->IsOffTheRecord();
}

NSWindow* NativeWindowFor(BrowserWindowInterface* b) {
  return b && b->GetWindow() ? b->GetWindow()->GetNativeWindow().GetNativeNSWindow()
                             : nil;
}

BrowserWindowInterface* ResolveActiveNormalBrowser() {
  GlobalBrowserCollection* gbc = GlobalBrowserCollection::GetInstance();
  if (!gbc) {
    return nullptr;
  }
  if (NSApp.modalWindow != nil) {
    return nullptr;
  }
  NSWindow* key = NSApp.keyWindow;
  if (key && ([key isSheet] || key.sheetParent != nil)) {
    return nullptr;
  }
  NSWindow* main_win = NSApp.mainWindow;
  BrowserWindowInterface* key_browser = nullptr;
  BrowserWindowInterface* main_browser = nullptr;
  BrowserWindowInterface* active_normal = nullptr;
  BrowserWindowInterface* fallback = nullptr;
  bool active_is_non_normal = false;
  gbc->ForEach([&](BrowserWindowInterface* b) {
    if (!b) {
      return true;
    }
    NSWindow* nsw = NativeWindowFor(b);
    if (key && nsw == key) {
      key_browser = b;
    }
    if (main_win && nsw == main_win) {
      main_browser = b;
    }
    const bool normal = IsNormalProfileBrowser(b);
    if (b->IsActive()) {
      if (!normal) {
        active_is_non_normal = true;
        return false;
      }
      if (!active_normal) {
        active_normal = b;
      }
    }
    if (normal && !fallback) {
      fallback = b;
    }
    return true;
  });
  if (active_is_non_normal) {
    return nullptr;
  }
  if (key_browser) {
    return IsNormalProfileBrowser(key_browser) ? key_browser : nullptr;
  }
  if (main_browser) {
    return IsNormalProfileBrowser(main_browser) ? main_browser : nullptr;
  }
  if (active_normal) {
    return active_normal;
  }
  return fallback;
}

Profile* ResolveActiveNormalProfile() {
  BrowserWindowInterface* b = ResolveActiveNormalBrowser();
  return b ? b->GetProfile() : nullptr;
}

}  // namespace
}  // namespace ass_webui

@implementation AssSpacesMenuDelegate

+ (instancetype)sharedInstance {
  static AssSpacesMenuDelegate* instance = nil;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    instance = [[AssSpacesMenuDelegate alloc] init];
  });
  return instance;
}

- (void)menuNeedsUpdate:(NSMenu*)menu {
  (void)menu;
  ass_webui::RefreshSpacesMenu();
}

- (BOOL)validateMenuItem:(NSMenuItem*)menuItem {
  if (!menuItem) {
    return NO;
  }
  BrowserWindowInterface* browser = ass_webui::ResolveActiveNormalBrowser();
  if (!browser) {
    return NO;
  }
  Profile* profile = browser->GetProfile();
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs) {
    return NO;
  }
  const NSInteger tag = menuItem.tag;
  const base::ListValue spaces = ass_webui::LoadSpacesList(prefs);
  if (tag == IDC_ASS_SPACE_NEXT || tag == IDC_ASS_SPACE_PREV) {
    return spaces.size() >= 2 ? YES : NO;
  }
  if (tag >= IDC_ASS_SPACE_SELECT_0 && tag <= IDC_ASS_SPACE_SELECT_11) {
    const size_t idx = static_cast<size_t>(tag - IDC_ASS_SPACE_SELECT_0);
    return idx < spaces.size() ? YES : NO;
  }
  if (tag == IDC_ASS_SPACE_CREATE) {
    return spaces.size() < 12 ? YES : NO;
  }
  return (tag == IDC_ASS_SPACE_THEME || tag == IDC_ASS_SPACE_RENAME ||
          tag == IDC_ASS_SPACE_ICON)
             ? YES
             : NO;
}

- (void)performSpaceCommand:(id)sender {
  if (![sender isKindOfClass:[NSMenuItem class]]) {
    return;
  }
  NSMenuItem* menuItem = static_cast<NSMenuItem*>(sender);
  BrowserWindowInterface* browser = ass_webui::ResolveActiveNormalBrowser();
  if (!browser) {
    return;
  }
  chrome::ExecuteCommand(browser, static_cast<int>(menuItem.tag));
}

@end

@implementation AssAgentsMenuDelegate

+ (instancetype)sharedInstance {
  static AssAgentsMenuDelegate* instance = nil;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    instance = [[AssAgentsMenuDelegate alloc] init];
  });
  return instance;
}

- (void)menuNeedsUpdate:(NSMenu*)menu {
  Profile* profile = ass_webui::ResolveActiveNormalProfile();
  auto* agent = profile
                    ? ass_agent::AssAgentServiceFactory::GetForProfile(profile)
                    : nullptr;
  const bool enabled = agent && agent->IsEnabled();
  size_t approved = 0;
  size_t pending = 0;
  size_t total = 0;
  bool working = false;
  bool all_paused = false;
  std::vector<std::string> active_names;
  if (agent) {
    auto conns = agent->ListConnections();
    total = conns.size();
    working = agent->IsAnyAgentWorking();
    all_paused = agent->AreAllAgentsPaused();
    for (const auto& c : conns) {
      if (c.approved) {
        ++approved;
        std::string label =
            c.client_name.empty() ? "Local agent" : c.client_name;
        if (c.paused) {
          label += " (Paused)";
        }
        active_names.push_back(std::move(label));
      } else if (c.pending_approval) {
        ++pending;
      }
    }
  }
  NSString* status_title = @"Status: Off";
  if (enabled) {
    if (all_paused && approved > 0) {
      status_title = [NSString
          stringWithFormat:@"Status: %zu %@ Paused", approved,
                           approved == 1 ? @"Agent" : @"Agents"];
    } else if (working) {
      status_title = [NSString
          stringWithFormat:@"Status: %zu %@ Working", approved,
                           approved == 1 ? @"Agent" : @"Agents"];
    } else if (pending > 0) {
      status_title = [NSString
          stringWithFormat:@"Status: %zu Waiting for Approval", pending];
    } else if (approved > 0) {
      status_title = [NSString
          stringWithFormat:@"Status: %zu %@ Connected", approved,
                           approved == 1 ? @"Agent" : @"Agents"];
    } else {
      status_title = @"Status: Listening";
    }
  }
  // Remove previously inserted dynamic client items (tag 940360).
  for (NSInteger i = menu.numberOfItems - 1; i >= 0; --i) {
    NSMenuItem* it = [menu itemAtIndex:i];
    if (it.tag == 940360) {
      [menu removeItemAtIndex:i];
    }
  }
  if (NSMenuItem* status_item = [menu itemWithTag:940350]) {
    status_item.title = status_title;
    NSInteger insert_idx = [menu indexOfItem:status_item] + 1;
    for (size_t i = 0; i < active_names.size() && i < 5; ++i) {
      NSString* name_ns =
          [NSString stringWithUTF8String:active_names[i].c_str()];
      NSString* t =
          [NSString stringWithFormat:@"  \u2022 %@",
                                     name_ns ? name_ns : @"Local agent"];
      NSMenuItem* citem = [[NSMenuItem alloc] initWithTitle:t
                                                     action:nil
                                              keyEquivalent:@""];
      citem.tag = 940360;
      citem.enabled = NO;
      [menu insertItem:citem atIndex:insert_idx++];
    }
  }
  if (NSMenuItem* toggle_item = [menu itemWithTag:940351]) {
    toggle_item.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
  }
  if (NSMenuItem* pause_item = [menu itemWithTag:940355]) {
    pause_item.title = all_paused ? @"Resume All Agents" : @"Pause All Agents";
    pause_item.enabled = (approved > 0);
  }
  if (NSMenuItem* stop_item = [menu itemWithTag:940354]) {
    stop_item.enabled = (total > 0);
  }
}

- (BOOL)validateMenuItem:(NSMenuItem*)menuItem {
  if (menuItem.tag == 940350 || menuItem.tag == 940360) {
    return NO;
  }
  Profile* profile = ass_webui::ResolveActiveNormalProfile();
  if (!profile) {
    return NO;
  }
  auto* agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile);
  if (menuItem.tag == 940351) {
    menuItem.state =
        (agent && agent->IsEnabled()) ? NSControlStateValueOn
                                      : NSControlStateValueOff;
    return agent != nullptr;
  }
  if (menuItem.tag == 940355) {
    if (!agent) {
      return NO;
    }
    bool any_approved = false;
    for (const auto& c : agent->ListConnections()) {
      if (c.approved) {
        any_approved = true;
        break;
      }
    }
    menuItem.title =
        agent->AreAllAgentsPaused() ? @"Resume All Agents" : @"Pause All Agents";
    return any_approved;
  }
  if (menuItem.tag == 940354) {
    return agent != nullptr && !agent->ListConnections().empty();
  }
  return ass_webui::ResolveActiveNormalBrowser() != nullptr;
}

- (void)toggleAgentAccess:(id)sender {
  Profile* profile = ass_webui::ResolveActiveNormalProfile();
  if (!profile) {
    return;
  }
  if (auto* agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent->SetEnabled(!agent->IsEnabled());
  }
}

- (void)openAgentsPanel:(id)sender {
  BrowserWindowInterface* browser = ass_webui::ResolveActiveNormalBrowser();
  if (!browser) {
    return;
  }
  NavigateParams params(browser, GURL("chrome://ass-agents/"),
                        ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
  params.disposition = WindowOpenDisposition::kSingletonTab;
  Navigate(&params);
}

- (void)switchToAgentSpace:(id)sender {
  BrowserWindowInterface* browser = ass_webui::ResolveActiveNormalBrowser();
  if (!browser || !browser->GetProfile()) {
    return;
  }
  std::string agent_space = ass_webui::EnsureAgentSpace(browser->GetProfile());
  if (!agent_space.empty()) {
    ass_webui::SwitchBrowserToSpace(browser, agent_space);
  }
}

- (void)togglePauseAllAgents:(id)sender {
  Profile* profile = ass_webui::ResolveActiveNormalProfile();
  if (!profile) {
    return;
  }
  if (auto* agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    if (agent->AreAllAgentsPaused()) {
      agent->ResumeAllAgents();
    } else {
      agent->PauseAllAgents();
    }
  }
}

- (void)stopAllAgents:(id)sender {
  Profile* profile = ass_webui::ResolveActiveNormalProfile();
  if (!profile) {
    return;
  }
  if (auto* agent = ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
    agent->StopAllAgents();
  }
}

@end

namespace ass_webui {

NSMenuItem* BuildAgentsMenuItem(bool is_pwa) {
  if (is_pwa) {
    return nil;
  }
  NSMenu* submenu = [[NSMenu alloc] initWithTitle:@"Agents"];
  AssAgentsMenuDelegate* delegate = [AssAgentsMenuDelegate sharedInstance];
  submenu.delegate = delegate;

  auto make_item = [&](NSString* title, SEL action, NSInteger tag,
                       NSString* key, NSEventModifierFlags mask) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:action
                                           keyEquivalent:key];
    item.target = action ? delegate : nil;
    item.tag = tag;
    item.keyEquivalentModifierMask = mask;
    return item;
  };

  NSMenuItem* status_item = make_item(@"Status: Off", nil, 940350, @"", 0);
  status_item.enabled = NO;
  [submenu addItem:status_item];
  [submenu addItem:[NSMenuItem separatorItem]];
  [submenu addItem:make_item(@"Allow Local Agents", @selector(toggleAgentAccess:),
                             940351, @"", 0)];
  [submenu addItem:make_item(@"Open AI Agents\u2026", @selector(openAgentsPanel:),
                             940352, @"", 0)];
  [submenu addItem:make_item(@"Switch to Agent Space",
                             @selector(switchToAgentSpace:), 940353, @"", 0)];
  [submenu addItem:[NSMenuItem separatorItem]];
  [submenu addItem:make_item(@"Pause All Agents", @selector(togglePauseAllAgents:),
                             940355, @"", 0)];
  [submenu addItem:make_item(@"Stop All Agents", @selector(stopAllAgents:),
                             940354, @"", 0)];

  NSMenuItem* top = [[NSMenuItem alloc] initWithTitle:@"Agents"
                                               action:nil
                                        keyEquivalent:@""];
  top.tag = 940349;
  top.submenu = submenu;
  return top;
}

NSMenuItem* BuildSpacesMenuItem(bool is_pwa) {
  if (is_pwa) {
    return nil;
  }

  NSMenu* submenu = [[NSMenu alloc] initWithTitle:@"Spaces"];
  submenu.delegate = [AssSpacesMenuDelegate sharedInstance];

  [submenu addItem:MakeCmdItem(@"Create Space", IDC_ASS_SPACE_CREATE, @"", 0)];
  [submenu addItem:MakeCmdItem(@"Theme\u2026", IDC_ASS_SPACE_THEME, @"", 0)];
  [submenu addItem:MakeCmdItem(@"Change Name\u2026", IDC_ASS_SPACE_RENAME, @"",
                               0)];
  [submenu addItem:MakeCmdItem(@"Change Icon\u2026", IDC_ASS_SPACE_ICON, @"",
                               0)];
  [submenu addItem:[NSMenuItem separatorItem]];

  NSString* right_key =
      [NSString stringWithFormat:@"%C", (unichar)NSRightArrowFunctionKey];
  NSString* left_key =
      [NSString stringWithFormat:@"%C", (unichar)NSLeftArrowFunctionKey];
  const NSEventModifierFlags nav_mask =
      NSEventModifierFlagOption | NSEventModifierFlagCommand;
  [submenu
      addItem:MakeCmdItem(@"Next Space", IDC_ASS_SPACE_NEXT, right_key, nav_mask)];
  [submenu addItem:MakeCmdItem(@"Previous Space", IDC_ASS_SPACE_PREV, left_key,
                               nav_mask)];

  NSMenuItem* dyn_sep = [NSMenuItem separatorItem];
  dyn_sep.tag = kDynamicSpacesSepTag;
  [submenu addItem:dyn_sep];

  NSMenuItem* top = [[NSMenuItem alloc] initWithTitle:@"Spaces"
                                               action:nil
                                        keyEquivalent:@""];
  top.tag = IDC_ASS_SPACES_MENU;
  top.submenu = submenu;

  SetMacSpacesMenuRefreshCallback(base::BindRepeating(&RefreshSpacesMenu));
  return top;
}

void RefreshSpacesMenu() {
  NSMenu* main_menu = NSApp.mainMenu;
  if (!main_menu) {
    return;
  }
  NSMenuItem* spaces_root = [main_menu itemWithTag:IDC_ASS_SPACES_MENU];
  NSMenu* submenu = spaces_root.submenu;
  if (!submenu) {
    return;
  }

  NSInteger sep_idx = [submenu indexOfItemWithTag:kDynamicSpacesSepTag];
  if (sep_idx < 0) {
    return;
  }
  while (submenu.numberOfItems > sep_idx + 1) {
    [submenu removeItemAtIndex:submenu.numberOfItems - 1];
  }

  Profile* profile = ResolveActiveNormalProfile();
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs) {
    return;
  }

  const std::string active =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  const base::ListValue spaces = LoadSpacesList(prefs);
  const size_t count = std::min<size_t>(spaces.size(), 12);
  for (size_t i = 0; i < count; ++i) {
    const base::DictValue* sp = spaces[i].GetIfDict();
    if (!sp) {
      continue;
    }
    const std::string* sid = sp->FindString("id");
    const std::string* name = sp->FindString("name");
    const std::string* ico = sp->FindString("icon");
    if (!sid || !name) {
      continue;
    }
    NSString* label = base::SysUTF8ToNSString(
        name->empty() ? std::string("New Space") : *name);
    NSString* key = @"";
    NSEventModifierFlags mask = 0;
    if (i < 9) {
      key = base::SysUTF8ToNSString(base::NumberToString(i + 1));
      mask = NSEventModifierFlagControl;
    } else if (i == 9) {
      key = @"0";
      mask = NSEventModifierFlagControl;
    }
    NSMenuItem* item = MakeCmdItem(
        label, static_cast<NSInteger>(IDC_ASS_SPACE_SELECT_0 + i), key, mask);
    item.state = (*sid == active) ? NSControlStateValueOn : NSControlStateValueOff;
    item.image = BuildSpaceTemplateIcon(ico ? *ico : "circle");
    [submenu addItem:item];
  }
}

}  // namespace ass_webui
