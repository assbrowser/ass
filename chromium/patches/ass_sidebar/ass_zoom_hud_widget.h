// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_ZOOM_HUD_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_ZOOM_HUD_WIDGET_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}

namespace views {
class Label;
class View;
class ViewDecoration;
class Widget;
}  // namespace views

namespace ass_sidebar {

// Floating, non-activating macOS Liquid Glass Zoom HUD anchored at the
// top-right of the webpage viewport. Replaces stock Chromium's ZoomBubbleView.
class AssZoomHudWidget : public views::ViewObserver,
                         public views::WidgetObserver,
                         public content::WebContentsObserver {
 public:
  static void ShowForBrowser(BrowserWindowInterface* browser,
                             views::View* content_anchor,
                             content::WebContents* contents);
  static void CloseForBrowser(BrowserWindowInterface* browser);

  AssZoomHudWidget(BrowserWindowInterface* browser,
                   views::View* content_anchor,
                   content::WebContents* contents);
  AssZoomHudWidget(const AssZoomHudWidget&) = delete;
  AssZoomHudWidget& operator=(const AssZoomHudWidget&) = delete;
  ~AssZoomHudWidget() override;

  void UpdateForContents(content::WebContents* contents);
  void OnHoverChanged(bool hovered);

 private:
  void InitWidget();
  void RefreshZoomLabel();
  void SyncBounds();
  void ScheduleAutoHide(int delay_ms);
  void PostDismiss();
  void Dismiss();
  void ZoomOut();
  void ZoomIn();
  void ZoomReset();

  // content::WebContentsObserver:
  void WebContentsDestroyed() override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<views::View> content_anchor_ = nullptr;
  raw_ptr<content::WebContents> contents_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::View> pill_view_ = nullptr;
  raw_ptr<views::Label> percent_label_ = nullptr;
  raw_ptr<views::View> reset_btn_ = nullptr;
  bool dark_ = true;
  bool hovered_ = false;
  bool closing_ = false;
  base::OneShotTimer hide_timer_;

  base::ScopedObservation<views::View, views::ViewObserver> anchor_observation_{
      this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::WeakPtrFactory<AssZoomHudWidget> weak_factory_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_ZOOM_HUD_WIDGET_H_
