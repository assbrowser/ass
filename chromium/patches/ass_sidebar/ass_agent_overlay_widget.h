// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_AGENT_OVERLAY_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_AGENT_OVERLAY_WIDGET_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace views {
class View;
class WebView;
class Widget;
}  // namespace views

namespace ass_sidebar {

// Click-through translucent overlay anchored to the live tab viewport
// (`multi_contents_view_`) that renders the BorderBeam perimeter glow and
// ThinkingOrb HUD while an agent actively controls the visible tab.
class AssAgentOverlayWidget : public ass_agent::AssAgentService::Observer,
                              public TabStripModelObserver,
                              public views::ViewObserver,
                              public views::WidgetObserver,
                              public content::WebContentsObserver {
 public:
  AssAgentOverlayWidget(BrowserWindowInterface* browser,
                        views::View* content_anchor);
  ~AssAgentOverlayWidget() override;

  AssAgentOverlayWidget(const AssAgentOverlayWidget&) = delete;
  AssAgentOverlayWidget& operator=(const AssAgentOverlayWidget&) = delete;

  void SetContentAnchor(views::View* content_anchor);
  void SetSuppressed(bool suppressed);
  void SetDark(bool dark);
  void SyncNow();

  // ass_agent::AssAgentService::Observer:
  void OnAgentAccessChanged(bool enabled) override;
  void OnAgentTabsChanged() override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void DidFinishLoad(content::RenderFrameHost* render_frame_host,
                     const GURL& validated_url) override;

 private:
  void EnsureWidget();
  void ApplyTransparentBackground();
  void PushStateToWebUI();
  void HideOverlay();
  void SyncBounds();

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<views::View> content_anchor_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::WebView> web_view_ = nullptr;

  bool suppressed_ = false;
  bool dark_ = false;
  bool active_ = false;
  bool paused_ = false;
  bool page_loaded_ = false;
  std::string client_name_;
  std::string live_action_;

  base::ScopedObservation<ass_agent::AssAgentService,
                          ass_agent::AssAgentService::Observer>
      agent_obs_{this};
  base::ScopedObservation<views::View, views::ViewObserver> anchor_obs_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      parent_widget_obs_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      overlay_widget_obs_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_AGENT_OVERLAY_WIDGET_H_
