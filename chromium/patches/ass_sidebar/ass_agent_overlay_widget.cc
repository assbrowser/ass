// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_agent_overlay_widget.h"

#include <utility>

#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {
constexpr float kViewportCornerRadius = 10.0f;
}  // namespace

AssAgentOverlayWidget::AssAgentOverlayWidget(BrowserWindowInterface* browser,
                                             views::View* content_anchor)
    : browser_(browser) {
  if (browser_) {
    if (Profile* profile = browser_->GetProfile()) {
      if (auto* agent_service =
              ass_agent::AssAgentServiceFactory::GetForProfile(profile)) {
        agent_obs_.Observe(agent_service);
      }
    }
    if (TabStripModel* model = browser_->GetTabStripModel()) {
      model->AddObserver(this);
    }
  }
  SetContentAnchor(content_anchor);
}

AssAgentOverlayWidget::~AssAgentOverlayWidget() {
  agent_obs_.Reset();
  if (browser_ && browser_->GetTabStripModel()) {
    browser_->GetTabStripModel()->RemoveObserver(this);
  }
  anchor_obs_.Reset();
  parent_widget_obs_.Reset();
  overlay_widget_obs_.Reset();
  Observe(nullptr);
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  if (widget_) {
    widget_->CloseNow();
    widget_.reset();
  }
  content_anchor_ = nullptr;
  browser_ = nullptr;
}

void AssAgentOverlayWidget::SetContentAnchor(views::View* content_anchor) {
  if (content_anchor_ == content_anchor) {
    return;
  }
  anchor_obs_.Reset();
  parent_widget_obs_.Reset();
  content_anchor_ = content_anchor;
  if (content_anchor_) {
    anchor_obs_.Observe(content_anchor_);
    if (views::Widget* pw = content_anchor_->GetWidget()) {
      parent_widget_obs_.Observe(pw);
    }
  }
  SyncNow();
}

void AssAgentOverlayWidget::SetSuppressed(bool suppressed) {
  if (suppressed_ == suppressed) {
    return;
  }
  suppressed_ = suppressed;
  SyncNow();
}

void AssAgentOverlayWidget::SetDark(bool dark) {
  if (dark_ == dark) {
    return;
  }
  dark_ = dark;
  if (active_) {
    PushStateToWebUI();
  }
}

void AssAgentOverlayWidget::OnAgentAccessChanged(bool) { SyncNow(); }

void AssAgentOverlayWidget::OnAgentTabsChanged() { SyncNow(); }

void AssAgentOverlayWidget::OnTabStripModelChanged(
    TabStripModel*,
    const TabStripModelChange&,
    const TabStripSelectionChange&) {
  SyncNow();
}

void AssAgentOverlayWidget::OnViewBoundsChanged(views::View*) {
  if (active_) {
    SyncBounds();
  }
}

void AssAgentOverlayWidget::OnViewVisibilityChanged(views::View*,
                                                    views::View*,
                                                    bool) {
  SyncNow();
}

void AssAgentOverlayWidget::OnViewIsDeleting(views::View* observed_view) {
  if (observed_view == content_anchor_) {
    anchor_obs_.Reset();
    parent_widget_obs_.Reset();
    content_anchor_ = nullptr;
    HideOverlay();
  }
}

void AssAgentOverlayWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                                  const gfx::Rect&) {
  if (widget != widget_.get() && active_) {
    SyncBounds();
  }
}

void AssAgentOverlayWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == widget_.get()) {
    overlay_widget_obs_.Reset();
    Observe(nullptr);
    web_view_ = nullptr;
    page_loaded_ = false;
    active_ = false;
    widget_.reset();
    return;
  }
  if (parent_widget_obs_.IsObservingSource(widget)) {
    parent_widget_obs_.Reset();
    HideOverlay();
  }
}

void AssAgentOverlayWidget::RenderViewReady() {
  ApplyTransparentBackground();
}

void AssAgentOverlayWidget::DidFinishLoad(content::RenderFrameHost* rfh,
                                          const GURL&) {
  if (!rfh || !rfh->IsInPrimaryMainFrame()) {
    return;
  }
  page_loaded_ = true;
  ApplyTransparentBackground();
  PushStateToWebUI();
}

void AssAgentOverlayWidget::SyncNow() {
  if (!browser_ || !content_anchor_ || !content_anchor_->GetWidget() ||
      suppressed_ || !content_anchor_->GetVisible()) {
    HideOverlay();
    return;
  }
  if (!parent_widget_obs_.IsObserving() && content_anchor_->GetWidget()) {
    parent_widget_obs_.Observe(content_anchor_->GetWidget());
  }
  Profile* profile = browser_->GetProfile();
  auto* agent_service =
      profile ? ass_agent::AssAgentServiceFactory::GetForProfile(profile)
              : nullptr;
  content::WebContents* active_wc =
      browser_->GetTabStripModel()
          ? browser_->GetTabStripModel()->GetActiveWebContents()
          : nullptr;
  if (!agent_service || !active_wc ||
      !ass_agent::AssAgentService::IsAgentTab(active_wc)) {
    HideOverlay();
    return;
  }

  auto banner = agent_service->GetAgentTabBannerInfo(active_wc);
  if (!banner) {
    HideOverlay();
    return;
  }

  const gfx::Rect bounds = content_anchor_->GetBoundsInScreen();
  if (bounds.IsEmpty()) {
    HideOverlay();
    return;
  }

  client_name_ = banner->client_name;
  live_action_ = banner->live_action;
  paused_ = banner->paused;
  active_ = true;

  EnsureWidget();
  if (!widget_) {
    return;
  }
  SyncBounds();
  if (web_view_ && web_view_->GetWebContents()) {
    content::WebContents* wc = web_view_->GetWebContents();
    if (wc->GetVisibility() != content::Visibility::VISIBLE) {
      wc->SetPageFrozen(false);
    }
    wc->UpdateWebContentsVisibility(content::Visibility::VISIBLE);
  }
  if (!widget_->IsVisible()) {
    widget_->ShowInactive();
#if BUILDFLAG(IS_MAC)
    SetWindowIgnoresMouseEventsMac(widget_->GetNativeWindow(), true);
#endif
  }
  PushStateToWebUI();
}

void AssAgentOverlayWidget::EnsureWidget() {
  if (widget_ || !browser_ || !content_anchor_ || !content_anchor_->GetWidget()) {
    return;
  }
  Profile* profile = browser_->GetProfile();
  if (!profile) {
    return;
  }
  views::Widget* parent_w = content_anchor_->GetWidget();
  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.parent = parent_w->GetNativeView();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.accept_events = false;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  params.bounds = content_anchor_->GetBoundsInScreen();
  widget_->Init(std::move(params));
  overlay_widget_obs_.Observe(widget_.get());

  auto root = std::make_unique<views::View>();
  root->SetLayoutManager(std::make_unique<views::FillLayout>());
  root->SetPaintToLayer();
  root->layer()->SetFillsBoundsOpaquely(false);
  root->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(kViewportCornerRadius));
  root->layer()->SetIsFastRoundedCorner(true);
  root->layer()->SetMasksToBounds(true);

  auto wv = std::make_unique<views::WebView>(profile);
  if (wv->holder()) {
    wv->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(kViewportCornerRadius));
  }
  web_view_ = root->AddChildView(std::move(wv));
  widget_->SetContentsView(std::move(root));

  content::WebContents* wc = web_view_->GetWebContents();
  AssChromeWebDelegate::LockZoom(wc);
  Observe(wc);
  ApplyTransparentBackground();
  page_loaded_ = false;
  web_view_->LoadInitialURL(GURL("chrome://ass-agent-overlay/"));
#if BUILDFLAG(IS_MAC)
  SetWindowIgnoresMouseEventsMac(widget_->GetNativeWindow(), true);
#endif
}

void AssAgentOverlayWidget::ApplyTransparentBackground() {
  if (web_view_ && web_view_->GetWebContents()) {
    ApplyWebContentsBackground(web_view_->GetWebContents(),
                               SK_ColorTRANSPARENT);
  }
}

void AssAgentOverlayWidget::PushStateToWebUI() {
  if (!page_loaded_ || !web_view_ || !web_view_->GetWebContents()) {
    return;
  }
  content::WebUI* web_ui = web_view_->GetWebContents()->GetWebUI();
  if (!web_ui) {
    return;
  }
  base::DictValue payload;
  payload.Set("active", active_);
  payload.Set("dark", dark_);
  payload.Set("paused", paused_);
  payload.Set("clientName", client_name_);
  payload.Set("liveAction", live_action_);
  web_ui->CallJavascriptFunctionUnsafe("assAgentOverlayUpdate",
                                       base::Value(std::move(payload)));
}

void AssAgentOverlayWidget::HideOverlay() {
  const bool was_active = active_;
  active_ = false;
  if (!widget_) {
    return;
  }
  if (was_active) {
    PushStateToWebUI();
  }
  if (widget_->IsVisible()) {
    widget_->Hide();
  }
  if (web_view_ && web_view_->GetWebContents()) {
    content::WebContents* wc = web_view_->GetWebContents();
    wc->UpdateWebContentsVisibility(content::Visibility::HIDDEN);
    if (wc->GetVisibility() != content::Visibility::VISIBLE) {
      wc->SetPageFrozen(true);
    }
  }
}

void AssAgentOverlayWidget::SyncBounds() {
  if (!widget_ || !content_anchor_) {
    return;
  }
  const gfx::Rect bounds = content_anchor_->GetBoundsInScreen();
  if (!bounds.IsEmpty() && widget_->GetWindowBoundsInScreen() != bounds) {
    widget_->SetBounds(bounds);
  }
}

}  // namespace ass_sidebar
