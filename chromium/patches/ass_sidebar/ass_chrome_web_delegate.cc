// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"

#include <utility>

#include "chrome/browser/file_select_helper.h"
#include "components/input/native_web_keyboard_event.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/input/web_gesture_event.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "ui/views/focus/focus_manager.h"

namespace ass_sidebar {

AssChromeWebDelegate::AssChromeWebDelegate(views::FocusManager* focus_manager)
    : focus_manager_(focus_manager) {}

AssChromeWebDelegate::~AssChromeWebDelegate() = default;

// static
void AssChromeWebDelegate::LockZoom(content::WebContents* web_contents) {
  if (!web_contents) {
    return;
  }
  zoom::ZoomController::CreateForWebContents(web_contents);
  if (auto* zc = zoom::ZoomController::FromWebContents(web_contents)) {
    zc->SetZoomLevel(0.0);
    zc->SetZoomMode(zoom::ZoomController::ZOOM_MODE_DISABLED);
  }
}

bool AssChromeWebDelegate::HandleContextMenu(
    content::RenderFrameHost& render_frame_host,
    const content::ContextMenuParams& params) {
  return true;
}

bool AssChromeWebDelegate::PreHandleGestureEvent(
    content::WebContents* source,
    const blink::WebGestureEvent& event) {
  if (blink::WebInputEvent::IsPinchGestureEventType(event.GetType())) {
    return true;
  }
  return false;
}

bool AssChromeWebDelegate::HandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  if (!focus_manager_) {
    return false;
  }
  return unhandled_keyboard_event_handler_.HandleKeyboardEvent(event,
                                                               focus_manager_);
}

void AssChromeWebDelegate::RunFileChooser(
    content::RenderFrameHost* render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams& params) {
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                   params);
}

}  // namespace ass_sidebar
