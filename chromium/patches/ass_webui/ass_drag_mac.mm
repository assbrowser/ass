#import "chrome/browser/ass_webui/ass_drag_mac.h"

#import <AppKit/AppKit.h>

#include <utility>

#include "base/apple/foundation_util.h"
#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "ui/gfx/native_ui_types.h"

@interface AssDownloadDragSource : NSObject <NSDraggingSource>
- (instancetype)initWithCallback:
    (base::OnceCallback<void(bool accepted)>)callback;
- (void)finishWithAccepted:(BOOL)accepted;
@end

@implementation AssDownloadDragSource {
  base::OnceCallback<void(bool accepted)> _callback;
}

+ (NSMutableSet<AssDownloadDragSource*>*)activeSources {
  static NSMutableSet<AssDownloadDragSource*>* sources = nil;
  if (!sources) {
    sources = [[NSMutableSet alloc] init];
  }
  return sources;
}

- (instancetype)initWithCallback:
    (base::OnceCallback<void(bool accepted)>)callback {
  self = [super init];
  if (self) {
    _callback = std::move(callback);
  }
  return self;
}

- (void)markActive {
  [[AssDownloadDragSource activeSources] addObject:self];
}

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
  if (context == NSDraggingContextOutsideApplication) {
    return NSDragOperationCopy | NSDragOperationLink | NSDragOperationGeneric;
  }
  return NSDragOperationCopy | NSDragOperationMove | NSDragOperationGeneric;
}

- (BOOL)ignoreModifierKeysForDraggingSession:(NSDraggingSession*)session {
  return NO;
}

- (void)finishWithAccepted:(BOOL)accepted {
  if (_callback) {
    std::move(_callback).Run(accepted);
  }
  [[AssDownloadDragSource activeSources] removeObject:self];
}

- (void)draggingSession:(NSDraggingSession*)session
           endedAtPoint:(NSPoint)screenPoint
              operation:(NSDragOperation)operation {
  [self finishWithAccepted:(operation != NSDragOperationNone)];
}

@end

namespace ass_webui {

void StartNativeDownloadDrag(
    content::WebContents* web_contents,
    const base::FilePath& file_path,
    const std::string& /*display_name*/,
    base::OnceCallback<void(bool accepted)> on_finished) {
  if (!web_contents || file_path.empty()) {
    if (on_finished) {
      std::move(on_finished).Run(false);
    }
    return;
  }

  NSView* ns_view = web_contents->GetNativeView().GetNativeNSView();
  NSWindow* window = ns_view ? [ns_view window] : nil;
  if (!ns_view || !window) {
    if (on_finished) {
      std::move(on_finished).Run(false);
    }
    return;
  }

  NSString* path_str = base::apple::FilePathToNSString(file_path);
  BOOL is_dir = NO;
  if (!path_str ||
      ![[NSFileManager defaultManager] fileExistsAtPath:path_str
                                            isDirectory:&is_dir]) {
    if (on_finished) {
      std::move(on_finished).Run(false);
    }
    return;
  }

  NSURL* file_url = [NSURL fileURLWithPath:path_str isDirectory:is_dir];
  if (!file_url) {
    if (on_finished) {
      std::move(on_finished).Run(false);
    }
    return;
  }

  NSPoint win_point = [window mouseLocationOutsideOfEventStream];
  NSEvent* event = [NSApp currentEvent];
  if (!event || [event window] != window ||
      ([event type] != NSEventTypeLeftMouseDown &&
       [event type] != NSEventTypeLeftMouseDragged)) {
    event = [NSEvent
        mouseEventWithType:NSEventTypeLeftMouseDragged
                  location:win_point
             modifierFlags:[NSEvent modifierFlags]
                 timestamp:[[NSProcessInfo processInfo] systemUptime]
              windowNumber:[window windowNumber]
                   context:nil
               eventNumber:0
                clickCount:1
                  pressure:1.0];
  } else {
    win_point = [event locationInWindow];
  }

  if (!event) {
    if (on_finished) {
      std::move(on_finished).Run(false);
    }
    return;
  }

  NSImage* icon = [[NSWorkspace sharedWorkspace] iconForFile:path_str];
  if (!icon) {
    icon = [NSImage imageNamed:NSImageNameMultipleDocuments];
  }
  [icon setSize:NSMakeSize(48.0, 48.0)];

  NSPoint view_point = [ns_view convertPoint:win_point fromView:nil];
  NSRect drag_frame =
      NSMakeRect(view_point.x - 24.0, view_point.y - 24.0, 48.0, 48.0);

  NSDraggingItem* item =
      [[NSDraggingItem alloc] initWithPasteboardWriter:file_url];
  [item setDraggingFrame:drag_frame contents:icon];

  AssDownloadDragSource* source =
      [[AssDownloadDragSource alloc] initWithCallback:std::move(on_finished)];
  [source markActive];

  NSDraggingSession* session = [ns_view beginDraggingSessionWithItems:@[ item ]
                                                                event:event
                                                               source:source];
  if (!session) {
    [source finishWithAccepted:NO];
    return;
  }
  session.animatesToStartingPositionsOnCancelOrFail = YES;
}

}  // namespace ass_webui
