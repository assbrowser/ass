// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_POPOVER_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_POPOVER_WIDGET_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace views {
class View;
class ViewDecoration;
class WebView;
class Widget;
}  // namespace views

namespace ass_sidebar {

// Real native floating popover (`TYPE_POPUP` with drop shadow) anchored next
// to sidebar controls and floating freely OVER the web content pane.
class AssPopoverWidget : public views::ViewObserver,
                         public views::WidgetObserver,
                         public ui::AcceleratorTarget,
                         public content::WebContentsObserver {
 public:
  static void ShowForBrowser(BrowserWindowInterface* browser,
                             views::View* window_anchor,
                             const gfx::Point& anchor_screen_pt,
                             bool sidebar_is_right,
                             const std::string& kind,
                             const std::string& param = "",
                             bool from_top_bar = false);
  static void CloseForBrowser(BrowserWindowInterface* browser);
  static bool IsOpenForBrowser(BrowserWindowInterface* browser);

  AssPopoverWidget(BrowserWindowInterface* browser,
                   views::View* window_anchor,
                   const gfx::Point& anchor_screen_pt,
                   bool sidebar_is_right,
                   const std::string& kind,
                   const std::string& param,
                   bool from_top_bar = false);
  AssPopoverWidget(const AssPopoverWidget&) = delete;
  AssPopoverWidget& operator=(const AssPopoverWidget&) = delete;
  ~AssPopoverWidget() override;

  void PostDismiss();
  void ResizeTo(int width, int height);
  bool IsMenuOpen() const;
  void OpenSiteMenu(int rel_x,
                    int rel_y,
                    bool can_clear_data,
                    bool focus_first);
  void DismissAll();

 private:
  AssPopoverWidget(AssPopoverWidget* parent_popover,
                   BrowserWindowInterface* browser,
                   views::View* window_anchor,
                   const gfx::Point& anchor_screen_pt,
                   bool sidebar_is_right,
                   const std::string& kind,
                   const std::string& param,
                   bool from_top_bar);
  void OnChildMenuClosed(bool dismiss_parent,
                         bool restore_parent_focus,
                         bool was_blur,
                         bool parent_was_active);
  void InitWidget(const gfx::Point& anchor_screen_pt,
                  bool sidebar_is_right,
                  const std::string& kind,
                  const std::string& param);
  void ApplyWebBackground();
  void Dismiss();
  gfx::Rect ComputeBoundsForSize(int width, int height) const;

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFirstVisuallyNonEmptyPaint() override;

  // views::ViewObserver:
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<views::View> window_anchor_ = nullptr;
  raw_ptr<AssPopoverWidget> parent_popover_ = nullptr;
  std::unique_ptr<AssPopoverWidget> child_menu_;
  gfx::Point anchor_screen_pt_;
  bool sidebar_is_right_ = false;
  bool from_top_bar_ = false;
  bool is_menu_ = false;
  bool is_child_menu_ = false;
  std::string kind_;
  std::string param_;
  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  AssChromeWebDelegate web_delegate_;
  AssPopupRevealHelper reveal_helper_;
  bool activated_once_ = false;
  bool closing_ = false;
  bool dismiss_from_blur_ = false;
  bool dismiss_parent_ = false;
  bool restore_parent_focus_ = false;
  bool opening_child_menu_ = false;
  base::TimeTicks shown_at_;
  base::TimeTicks child_menu_closed_from_parent_at_;

  base::ScopedObservation<views::View, views::ViewObserver> anchor_observation_{
      this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::WeakPtrFactory<AssPopoverWidget> weak_factory_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_POPOVER_WIDGET_H_
