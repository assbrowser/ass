// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"

#include "base/functional/bind.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/views/view.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#endif

namespace ass_sidebar {

namespace {
constexpr base::TimeDelta kFallbackRevealDelay = base::Milliseconds(160);
} // namespace

void ApplyWebContentsBackground(content::WebContents *wc, SkColor color) {
  if (!wc) {
    return;
  }
  wc->SetPageBaseBackgroundColor(color);
  ApplyWebContentsBackingColor(wc, color);
}

void ApplyWebContentsBackingColor(content::WebContents *wc, SkColor color) {
  if (!wc) {
    return;
  }
  if (content::RenderWidgetHostView *rwhv = wc->GetRenderWidgetHostView()) {
    rwhv->SetBackgroundColor(color);
  }
  if (content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame()) {
    if (content::RenderWidgetHostView *rwhv = rfh->GetView()) {
      rwhv->SetBackgroundColor(color);
    }
  }
}

AssPopupRevealHelper::AssPopupRevealHelper() = default;
AssPopupRevealHelper::~AssPopupRevealHelper() { Reset(); }

void AssPopupRevealHelper::Prepare(views::View *root_view,
                                   views::Widget *parent_widget,
                                   const RevealConfig &config) {
  Reset();
  root_view_ = root_view;
  config_ = config;
  if (parent_widget) {
    parent_active_lock_ = parent_widget->LockPaintAsActive();
  }
  // Never call SetTransform(scale) on a views::View containing a WebView:
  // on macOS, NativeViewHostMac clips its Cocoa NSView to the scaled bounds and
  // does not re-expand when the ui::Layer transform animates back to identity
  // (producing a permanent right/bottom inset). Instead, fade the NSWindow
  // atomically so Liquid Glass, drop shadow, Views, and WebView reveal as one
  // edge-to-edge surface.
  if (root_view_) {
    if (!root_view_->layer()) {
      root_view_->SetPaintToLayer();
    }
    root_view_->layer()->SetFillsBoundsOpaquely(false);
#if BUILDFLAG(IS_MAC)
    root_view_->layer()->SetOpacity(1.0f);
    if (views::Widget* w = root_view_->GetWidget()) {
      SetWindowAlphaMac(w->GetNativeWindow(), 0.0f, 0);
    }
#else
    root_view_->layer()->SetOpacity(0.0f);
#endif
  }
  if (!config_.reveal_immediately) {
    fallback_timer_.Start(FROM_HERE, kFallbackRevealDelay,
                          base::BindOnce(&AssPopupRevealHelper::RevealNow,
                                         weak_factory_.GetWeakPtr()));
  }
}

void AssPopupRevealHelper::OnFirstVisualPaint() { RevealNow(); }

void AssPopupRevealHelper::Reset() {
  fallback_timer_.Stop();
  root_view_ = nullptr;
  config_ = RevealConfig{};
  parent_active_lock_.reset();
  revealed_ = false;
}

void AssPopupRevealHelper::RevealNow() {
  fallback_timer_.Stop();
  if (revealed_ || !root_view_) {
    return;
  }
  revealed_ = true;
  const bool rich = gfx::Animation::ShouldRenderRichAnimation();
  const base::TimeDelta dur =
      config_.instant_reveal
          ? base::Milliseconds(0)
          : (rich ? config_.duration : base::Milliseconds(120));

#if BUILDFLAG(IS_MAC)
  if (views::Widget* w = root_view_->GetWidget()) {
    SetWindowAlphaMac(w->GetNativeWindow(), 1.0f,
                      static_cast<int>(dur.InMilliseconds()));
    return;
  }
#endif

  if (!root_view_->layer()) {
    return;
  }
  if (dur.is_zero()) {
    root_view_->layer()->SetOpacity(1.0f);
    return;
  }
  ui::Layer* layer = root_view_->layer();
  ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
  settings.SetTransitionDuration(dur);
  settings.SetTweenType(gfx::Tween::EASE_OUT_3);
  layer->SetOpacity(1.0f);
}

} // namespace ass_sidebar
