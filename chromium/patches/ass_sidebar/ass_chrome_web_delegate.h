// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_CHROME_WEB_DELEGATE_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_CHROME_WEB_DELEGATE_H_

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "content/public/browser/web_contents_delegate.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"

namespace content {
class FileSelectListener;
class RenderFrameHost;
class WebContents;
struct ContextMenuParams;
}  // namespace content

namespace views {
class FocusManager;
}  // namespace views

namespace ass_sidebar {

// Shared WebContentsDelegate for all native Ass chrome surfaces (sidebar,
// topbar, floating Command Bar, popovers, and system modals):
//  1. Suppresses Chromium's stock web context menu ("Back / Forward / Reload /
//     Save As / Print / Cast / View Page Source / Inspect") when right-clicking
//     chrome UI, while preserving custom JS `contextmenu` menus on tabs/Spaces.
//  2. Blocks trackpad pinch-to-zoom gestures on chrome WebViews.
//  3. Forwards unhandled keyboard shortcuts (⌘K, ⌘L, ⌘T, ⌘W, ⌘,, Esc, ...)
//     up to the owning Views FocusManager so accelerators always work.
class AssChromeWebDelegate : public content::WebContentsDelegate {
 public:
  explicit AssChromeWebDelegate(views::FocusManager* focus_manager = nullptr);
  ~AssChromeWebDelegate() override;

  void set_focus_manager(views::FocusManager* focus_manager) {
    focus_manager_ = focus_manager;
  }

  // Locks the WebContents at 100% zoom so Cmd+/-, Ctrl+wheel, and trackpad
  // pinch can never zoom chrome UI.
  static void LockZoom(content::WebContents* web_contents);

  // content::WebContentsDelegate:
  bool HandleContextMenu(content::RenderFrameHost& render_frame_host,
                         const content::ContextMenuParams& params) override;
  bool PreHandleGestureEvent(content::WebContents* source,
                             const blink::WebGestureEvent& event) override;
  bool HandleKeyboardEvent(content::WebContents* source,
                           const input::NativeWebKeyboardEvent& event) override;
  void RunFileChooser(content::RenderFrameHost* render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams& params) override;

 private:
  raw_ptr<views::FocusManager> focus_manager_ = nullptr;
  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_CHROME_WEB_DELEGATE_H_
