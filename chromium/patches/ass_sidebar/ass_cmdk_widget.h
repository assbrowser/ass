// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_CMDK_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_CMDK_WIDGET_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/accelerators/accelerator.h"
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

// Floating centered Command Bar (`chrome://ass-cmdk/`) anchored over the full
// browser window (Cmd+K, Cmd+L, Cmd+T, or clicking the sidebar URL pill).
class AssCommandBarWidget : public views::ViewObserver,
                            public views::WidgetObserver,
                            public ui::AcceleratorTarget,
                            public content::WebContentsObserver {
 public:
  static void ShowForBrowser(BrowserWindowInterface* browser,
                             views::View* anchor_view,
                             views::View* content_anchor_view,
                             const std::string& mode,
                             bool prefill_url);
  static bool StepMruForBrowser(BrowserWindowInterface* browser, bool backward);
  static void CloseForBrowser(BrowserWindowInterface* browser);
  static bool IsOpenForBrowser(BrowserWindowInterface* browser);
  static bool IsMruOpenForBrowser(BrowserWindowInterface* browser);

  AssCommandBarWidget(BrowserWindowInterface* browser,
                      views::View* anchor_view,
                      views::View* content_anchor_view,
                      const std::string& mode,
                      bool prefill_url);
  ~AssCommandBarWidget() override;

  AssCommandBarWidget(const AssCommandBarWidget&) = delete;
  AssCommandBarWidget& operator=(const AssCommandBarWidget&) = delete;

  void PostDismiss();
  void Dismiss();

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFirstVisuallyNonEmptyPaint() override;

 private:
  class CmdkScrimView;

  void InitWidget(const std::string& mode, bool prefill_url);
  void ApplyTransparentBackground();
  void SyncBoundsToAnchor();
  void StepMru(bool backward);
  void CommitMru();

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::View> anchor_view_;
  raw_ptr<views::View> content_anchor_view_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<CmdkScrimView> scrim_view_ = nullptr;
  raw_ptr<views::View> card_view_ = nullptr;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  AssChromeWebDelegate web_delegate_;
  AssPopupRevealHelper reveal_helper_;
  bool is_mru_ = false;
  bool closing_ = false;
  bool activated_once_ = false;

  base::ScopedObservation<views::View, views::ViewObserver> anchor_observation_{
      this};
  base::ScopedObservation<views::View, views::ViewObserver>
      content_anchor_observation_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::WeakPtrFactory<AssCommandBarWidget> weak_factory_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_CMDK_WIDGET_H_
