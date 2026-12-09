// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_sidebar/ass_agent_overlay_widget.h"
#include "chrome/browser/ass_sidebar/ass_cmdk_widget.h"
#include "chrome/browser/ass_sidebar/ass_library_view.h"
#include "chrome/browser/ass_sidebar/ass_modal_widget.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_peek_widget.h"
#include "chrome/browser/ass_sidebar/ass_popover_widget.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "chrome/browser/ass_sidebar/ass_wheel_monitor_mac.h"
#include "chrome/browser/ass_sidebar/ass_zoom_hud_widget.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>

#include "base/auto_reset.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/fullscreen_util_mac.h"
#endif
#include "components/pref_registry/pref_registry_syncable.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_animation_element.h"
#include "ui/compositor/layer_animator.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/event_observer.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/native_theme/native_theme.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/event_monitor.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/view_decoration.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

constexpr double kContrastFloor = 7.5;
constexpr double kMutedFloor = 4.5;
constexpr int kResizeHandleWidth = 4;

std::optional<SkColor> ParseHexColor(std::string_view hex) {
  if (hex.size() != 7 || hex[0] != '#') {
    return std::nullopt;
  }
  uint32_t rgb = 0;
  if (!base::HexStringToUInt(hex.substr(1), &rgb)) {
    return std::nullopt;
  }
  return SkColorSetARGB(0xFF, (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF,
                        rgb & 0xFF);
}

double ChannelLuminance(uint8_t c) {
  double v = static_cast<double>(c) / 255.0;
  return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double RelativeLuminance(SkColor c) {
  return 0.2126 * ChannelLuminance(SkColorGetR(c)) +
         0.7152 * ChannelLuminance(SkColorGetG(c)) +
         0.0722 * ChannelLuminance(SkColorGetB(c));
}

double ContrastRatio(SkColor a, SkColor b) {
  double la = RelativeLuminance(a);
  double lb = RelativeLuminance(b);
  return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

SkColor MixOpaque(SkColor ink, SkColor ground, int ink_percent) {
  double share = static_cast<double>(ink_percent) / 100.0;
  auto mix_ch = [share](uint8_t a, uint8_t b) -> uint8_t {
    return static_cast<uint8_t>(std::lround(a * share + b * (1.0 - share)));
  };
  return SkColorSetARGB(0xFF, mix_ch(SkColorGetR(ink), SkColorGetR(ground)),
                        mix_ch(SkColorGetG(ink), SkColorGetG(ground)),
                        mix_ch(SkColorGetB(ink), SkColorGetB(ground)));
}

SkColor WithAlphaPercent(SkColor base, int percent) {
  return SkColorSetA(
      base, static_cast<uint8_t>(std::lround(255.0 * percent / 100.0)));
}

std::unordered_map<BrowserWindowInterface*, AssSidebarView*>&
ActiveSidebarRegistry() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface*, AssSidebarView*>>
      reg;
  return *reg;
}

} // namespace

// -----------------------------------------------------------------------------
// SidebarPalette
// -----------------------------------------------------------------------------

// static
SidebarPalette SidebarPalette::FromPrefsAndTheme(const PrefService *prefs,
                                                 bool system_dark,
                                                 bool is_off_the_record) {
  std::string active_space = "personal";
  if (prefs && !is_off_the_record &&
      prefs->FindPreference(ass_webui::kPrefActiveSpace)) {
    active_space =
        ass_webui::NormalizeSpaceId(prefs->GetString(ass_webui::kPrefActiveSpace));
  }
  return FromPrefsAndSpace(prefs, active_space, system_dark, is_off_the_record);
}

// static
SidebarPalette SidebarPalette::FromPrefsAndSpace(const PrefService *prefs,
                                                 std::string_view space_id,
                                                 bool system_dark,
                                                 bool is_off_the_record) {
  SidebarPalette p;
  p.ink = system_dark ? SK_ColorWHITE : SK_ColorBLACK;
  p.ground = system_dark ? SK_ColorBLACK : SK_ColorWHITE;
  p.dark = system_dark;

  if (prefs) {
    std::string eff_ink;
    std::string eff_ground;
    if (ass_webui::ResolveEffectiveThemeColorsForSpace(
            prefs, space_id, &eff_ink, &eff_ground, is_off_the_record)) {
      auto parsed_ink = ParseHexColor(eff_ink);
      auto parsed_ground = ParseHexColor(eff_ground);
      if (parsed_ink && parsed_ground &&
          ContrastRatio(*parsed_ink, *parsed_ground) >= kContrastFloor) {
        p.ink = *parsed_ink;
        p.ground = *parsed_ground;
        p.dark = RelativeLuminance(p.ground) <= 0.4;
      }
    }
    if (prefs->FindPreference(ass_webui::kPrefThemeRadius)) {
      p.radius =
          std::clamp(prefs->GetInteger(ass_webui::kPrefThemeRadius), 0, 16);
    }
  }

  if (p.dark) {
    p.chrome = p.ground;
    p.page = MixOpaque(p.ink, p.ground, 6);
    p.raised = MixOpaque(p.ink, p.ground, 11);
  } else {
    p.chrome = MixOpaque(p.ink, p.ground, 5);
    p.page = p.ground;
    p.raised = p.ground;
  }
  p.hover = WithAlphaPercent(p.ink, 6);
  p.active = WithAlphaPercent(p.ink, 10);
  p.line = WithAlphaPercent(p.ink, 12);

  SkColor check_ground = p.dark ? p.raised : p.chrome;
  p.muted = p.ink;
  for (int share = 60; share <= 100; ++share) {
    SkColor candidate = MixOpaque(p.ink, p.ground, share);
    if (ContrastRatio(candidate, p.ground) >= kMutedFloor &&
        ContrastRatio(candidate, check_ground) >= kMutedFloor) {
      p.muted = candidate;
      break;
    }
  }
  return p;
}

SidebarPalette SidebarPalette::Neutral(const PrefService *prefs,
                                       bool system_dark,
                                       bool is_off_the_record) {
  SidebarPalette p;
  p.dark = system_dark;
  if (prefs) {
    std::string eff_ink;
    std::string eff_ground;
    if (ass_webui::ResolveEffectiveThemeColors(
            prefs, &eff_ink, &eff_ground, is_off_the_record)) {
      if (auto parsed_ground = ParseHexColor(eff_ground)) {
        p.dark = RelativeLuminance(*parsed_ground) <= 0.4;
      }
    }
    if (prefs->FindPreference(ass_webui::kPrefThemeRadius)) {
      p.radius =
          std::clamp(prefs->GetInteger(ass_webui::kPrefThemeRadius), 0, 16);
    }
  }
  if (p.dark) {
    p.ink = SK_ColorWHITE;
    p.ground = SkColorSetRGB(0x12, 0x12, 0x12);
    p.chrome = SkColorSetRGB(0x18, 0x18, 0x1a);
    p.page = SkColorSetRGB(0x1b, 0x1b, 0x1d);
    p.raised = SkColorSetRGB(0x23, 0x23, 0x26);
    p.muted = SkColorSetRGB(0xa6, 0xa6, 0xab);
  } else {
    p.ink = SkColorSetRGB(0x0a, 0x0a, 0x0a);
    p.ground = SkColorSetRGB(0xfb, 0xfa, 0xf7);
    p.chrome = SkColorSetRGB(0xf3, 0xf1, 0xed);
    p.page = SK_ColorWHITE;
    p.raised = SK_ColorWHITE;
    p.muted = SkColorSetRGB(0x5a, 0x59, 0x55);
  }
  p.hover = WithAlphaPercent(p.ink, 6);
  p.active = WithAlphaPercent(p.ink, 10);
  p.line = WithAlphaPercent(p.ink, 11);
  return p;
}

// -----------------------------------------------------------------------------
// AssSidebarView::ResizeHandleView
// -----------------------------------------------------------------------------

class AssSidebarView::ResizeHandleView : public views::View {
  METADATA_HEADER(ResizeHandleView, views::View)

public:
  explicit ResizeHandleView(AssSidebarView *sidebar) : sidebar_(sidebar) {
    SetPreferredSize(gfx::Size(kResizeHandleWidth, 0));
  }

  ui::Cursor GetCursor(const ui::MouseEvent &event) override {
    return ui::mojom::CursorType::kColumnResize;
  }

  void OnMouseEntered(const ui::MouseEvent &event) override {
    hovered_ = true;
    SchedulePaint();
  }

  void OnMouseExited(const ui::MouseEvent &event) override {
    hovered_ = false;
    SchedulePaint();
  }

  bool OnMousePressed(const ui::MouseEvent &event) override {
    if (event.IsOnlyLeftMouseButton()) {
      if (event.GetClickCount() == 2) {
        sidebar_->SetSidebarWidth(kSidebarDefaultWidth, /*persist=*/true);
        return true;
      }
      dragging_ = true;
      drag_start_x_ = event.root_location().x();
      start_width_ = sidebar_->CurrentWidth();
      SchedulePaint();
      return true;
    }
    return false;
  }

  bool OnMouseDragged(const ui::MouseEvent &event) override {
    if (!dragging_) {
      return false;
    }
    int delta = event.root_location().x() - drag_start_x_;
    if (sidebar_->IsRightSide()) {
      delta = -delta;
    }
    sidebar_->SetSidebarWidth(start_width_ + delta, /*persist=*/false);
    return true;
  }

  void OnMouseReleased(const ui::MouseEvent &event) override {
    if (dragging_) {
      dragging_ = false;
      sidebar_->SetSidebarWidth(sidebar_->CurrentWidth(), /*persist=*/true);
      SchedulePaint();
    }
  }

  void OnPaint(gfx::Canvas *canvas) override {
    // Paint the 2px sash pill only while hovering or dragging.
    if (hovered_ || dragging_) {
      const int pill_h = std::min(48, std::max(24, height() / 12));
      gfx::Rect pill((width() - 2) / 2, (height() - pill_h) / 2, 2, pill_h);
      canvas->FillRect(pill, sidebar_->palette().line);
    }
  }

private:
  raw_ptr<AssSidebarView> sidebar_;
  bool hovered_ = false;
  bool dragging_ = false;
  int drag_start_x_ = 0;
  int start_width_ = kSidebarDefaultWidth;
};

BEGIN_METADATA(AssSidebarView, ResizeHandleView)
END_METADATA

class AssSidebarView::CompactHoverEventObserver : public ui::EventObserver {
public:
  explicit CompactHoverEventObserver(AssSidebarView *owner) : owner_(owner) {}
  CompactHoverEventObserver(const CompactHoverEventObserver &) = delete;
  CompactHoverEventObserver &
  operator=(const CompactHoverEventObserver &) = delete;
  ~CompactHoverEventObserver() override = default;

  void OnEvent(const ui::Event &event) override {
    owner_->HandleCompactHoverEvent(event);
  }

private:
  raw_ptr<AssSidebarView> owner_;
};

// Floating GPU-composited sidebar overlay revealed when Compact on Hover is
// enabled so webpages underneath never reflow or jump while hovering the edge.
class AssSidebarView::CompactHoverOverlay
    : public content::WebContentsObserver,
      public views::WidgetObserver {
public:
  // Transparent outer gutter large enough for elevation-8 shadow to decay
  // to alpha 0 before the window edge without rectangular clipping.
  static constexpr int kPadX = 26;
  static constexpr int kPadTop = kHoverOverlayPadTop;
  static constexpr int kPadBottom = 34;
  // Matches `multi_contents_view->SetBackgroundRadii(gfx::RoundedCornersF(10.0f))`
  // so the floating compact sidebar aligns pixel-for-pixel with the tab viewport.
  static constexpr float kViewportCornerRadius = 10.0f;
  static constexpr int kOverlayResizeWidth = 6;

  CompactHoverOverlay(AssSidebarView *owner, BrowserWindowInterface *browser)
      : owner_(owner), browser_(browser) {
    InitWidget();
  }

  ~CompactHoverOverlay() override {
    widget_observation_.Reset();
    ClearWidgetRefs();
    if (widget_) {
      widget_->CloseNow();
      widget_.reset();
    }
    owner_ = nullptr;
    browser_ = nullptr;
  }

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget *widget) override {
    if (widget != widget_.get()) {
      return;
    }
    widget_observation_.Reset();
    visible_ = false;
    ClearWidgetRefs();
    if (widget_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->DeleteSoon(
          FROM_HERE, std::move(widget_));
    }
  }

  // content::WebContentsObserver:
  void RenderViewReady() override {
#if BUILDFLAG(IS_MAC)
    if (web_view_ && web_view_->GetWebContents()) {
      ApplyWebContentsBackground(web_view_->GetWebContents(),
                                 SK_ColorTRANSPARENT);
    }
#endif
  }

  void DidFinishNavigation(content::NavigationHandle *) override {
#if BUILDFLAG(IS_MAC)
    if (web_view_ && web_view_->GetWebContents()) {
      ApplyWebContentsBackground(web_view_->GetWebContents(),
                                 SK_ColorTRANSPARENT);
    }
#endif
    if (!visible_ && initial_load_done_ && web_view_ &&
        web_view_->GetWebContents()) {
      web_view_->GetWebContents()->UpdateWebContentsVisibility(
          content::Visibility::HIDDEN);
    }
  }

  void DidFinishLoad(content::RenderFrameHost *rfh, const GURL &) override {
    if (!rfh || !rfh->IsInPrimaryMainFrame()) {
      return;
    }
    initial_load_done_ = true;
    if (!visible_ && web_view_ && web_view_->GetWebContents()) {
      web_view_->GetWebContents()->UpdateWebContentsVisibility(
          content::Visibility::HIDDEN);
    }
  }

  bool IsVisible() const { return visible_; }
  bool IsResizing() const { return resize_handle_ && resize_handle_->is_dragging(); }

  gfx::NativeWindow GetNativeWindow() const {
    return widget_ ? widget_->GetNativeWindow() : gfx::NativeWindow();
  }

  content::WebContents *GetWebContents() const {
    return web_view_ ? web_view_->GetWebContents() : nullptr;
  }

  gfx::Rect GetBoundsInScreen() const {
    if (card_ && widget_ && widget_->IsVisible()) {
      return card_->GetBoundsInScreen();
    }
    return last_card_bounds_;
  }

  void SetSwipeAlpha(float alpha) {
#if BUILDFLAG(IS_MAC)
    if (widget_ && widget_->IsVisible()) {
      SetWindowAlphaMac(widget_->GetNativeWindow(), alpha, /*duration_ms=*/0);
    }
#endif
  }

  void ApplyPalette(const SidebarPalette &palette) {
    palette_ = palette;
    ApplySurfaceColor(blend_color_.value_or(palette_.chrome), /*update_wc=*/true);
  }

  void ApplyBlendColor(std::optional<SkColor> blended) {
    if (blend_color_ == blended) {
      return;
    }
    blend_color_ = blended;
    ApplySurfaceColor(blend_color_.value_or(palette_.chrome),
                      /*update_wc=*/!blended.has_value());
  }

  void UpdateBounds(const gfx::Rect &card_bounds, bool right_side) {
    if (!widget_ || card_bounds.IsEmpty()) {
      return;
    }
    last_card_bounds_ = card_bounds;
    SyncResizeHandleSide(right_side);
    const gfx::Rect win_bounds = ExpandToWindowBounds(card_bounds);
    if (widget_->GetWindowBoundsInScreen() != win_bounds) {
#if BUILDFLAG(IS_MAC)
      if (visible_) {
        SetWindowFrameAndAlphaMac(widget_->GetNativeWindow(), win_bounds, 1.0f,
                                  /*duration_ms=*/0);
      } else {
        widget_->SetBounds(win_bounds);
      }
      widget_->LayoutRootViewIfNecessary();
      SyncGlass();
#else
      widget_->SetBounds(win_bounds);
#endif
    }
  }

  void SetShown(bool show, const gfx::Rect &card_bounds, bool right_side,
                bool immediate = false) {
    if (!widget_ || !card_ || !card_->layer()) {
      return;
    }
    const bool rich = !immediate && gfx::Animation::ShouldRenderRichAnimation();
    SyncResizeHandleSide(right_side);
    if (show) {
      hide_timer_.Stop();
      if (!card_bounds.IsEmpty()) {
        last_card_bounds_ = card_bounds;
      }
      const gfx::Rect target_win = ExpandToWindowBounds(last_card_bounds_);
      if (visible_) {
        if (!last_card_bounds_.IsEmpty() &&
            widget_->GetWindowBoundsInScreen() != target_win) {
          UpdateBounds(last_card_bounds_, right_side);
        }
        return;
      }
      if (web_view_ && web_view_->GetWebContents()) {
        web_view_->GetWebContents()->UpdateWebContentsVisibility(
            content::Visibility::VISIBLE);
        ass_webui::NotifyChromeStateChanged(web_view_->GetWebContents());
      }
      if (views::Widget *parent_w = owner_ ? owner_->GetWidget() : nullptr;
          parent_w && !parent_active_lock_) {
        parent_active_lock_ = parent_w->LockPaintAsActive();
      }
      visible_ = true;
#if BUILDFLAG(IS_MAC)
      const int slide_dx = rich ? (right_side ? 24 : -24) : 0;
      if (!widget_->IsVisible()) {
        gfx::Rect start_win = target_win;
        start_win.Offset(slide_dx, 0);
        SetWindowFrameAndAlphaMac(widget_->GetNativeWindow(), start_win, 0.0f,
                                  /*duration_ms=*/0);
        widget_->LayoutRootViewIfNecessary();
        SyncGlass();
        widget_->ShowInactive();
        EnableInactiveMouseTrackingMac(widget_->GetNativeWindow());
      } else {
        SyncGlass();
        EnableInactiveMouseTrackingMac(widget_->GetNativeWindow());
      }
      SetWindowFrameAndAlphaMac(widget_->GetNativeWindow(), target_win, 1.0f,
                                rich ? 230 : 0);
#else
      if (!last_card_bounds_.IsEmpty() &&
          widget_->GetWindowBoundsInScreen() != target_win) {
        widget_->SetBounds(target_win);
      }
      ui::Layer *layer = card_->layer();
      if (!widget_->IsVisible()) {
        gfx::Transform tx;
        if (rich) {
          tx.Translate(right_side ? 24.0f : -24.0f, 0.0f);
        }
        layer->SetTransform(tx);
        layer->SetOpacity(0.0f);
        widget_->ShowInactive();
      }
      ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
      settings.SetPreemptionStrategy(
          ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
      settings.SetTransitionDuration(base::Milliseconds(rich ? 230 : 0));
      settings.SetTweenType(gfx::Tween::EASE_OUT_4);
      layer->SetTransform(gfx::Transform());
      layer->SetOpacity(1.0f);
#endif
    } else {
      if (!visible_ && !widget_->IsVisible()) {
        return;
      }
      visible_ = false;
      hide_timer_.Stop();
      if (immediate || !rich) {
        FinishHide(/*restore_parent_focus=*/false);
        return;
      }
      const int exit_ms = 145;
#if BUILDFLAG(IS_MAC)
      gfx::Rect end_win = ExpandToWindowBounds(last_card_bounds_);
      if (end_win.IsEmpty()) {
        end_win = widget_->GetWindowBoundsInScreen();
      }
      end_win.Offset(right_side ? 16 : -16, 0);
      SetWindowFrameAndAlphaMac(widget_->GetNativeWindow(), end_win, 0.0f,
                                exit_ms);
#else
      ui::Layer *layer = card_->layer();
      ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
      settings.SetPreemptionStrategy(
          ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
      settings.SetTransitionDuration(base::Milliseconds(exit_ms));
      settings.SetTweenType(gfx::Tween::EASE_IN_OUT);
      gfx::Transform tx;
      tx.Translate(right_side ? 16.0f : -16.0f, 0.0f);
      layer->SetTransform(tx);
      layer->SetOpacity(0.0f);
#endif
      hide_timer_.Start(FROM_HERE, base::Milliseconds(exit_ms + 16),
                        base::BindOnce(&CompactHoverOverlay::FinishHide,
                                       weak_factory_.GetWeakPtr(),
                                       /*restore_parent_focus=*/true));
    }
  }

private:
  static gfx::Rect ExpandToWindowBounds(const gfx::Rect &card_bounds) {
    if (card_bounds.IsEmpty()) {
      return gfx::Rect();
    }
    return gfx::Rect(card_bounds.x() - kPadX, card_bounds.y() - kPadTop,
                     card_bounds.width() + kPadX * 2,
                     card_bounds.height() + kPadTop + kPadBottom);
  }

  void SyncGlass() {
#if BUILDFLAG(IS_MAC)
    if (!widget_ || !card_) {
      return;
    }
    gfx::Rect rect = card_->bounds();
    if (rect.IsEmpty() && !last_card_bounds_.IsEmpty()) {
      rect = gfx::Rect(kPadX, kPadTop, last_card_bounds_.width(),
                       last_card_bounds_.height());
    }
    if (rect.IsEmpty()) {
      return;
    }
    const float r = kViewportCornerRadius;
    const SkColor chrome = blend_color_.value_or(palette_.chrome);
    const bool is_dark = blend_color_.has_value()
                             ? (RelativeLuminance(*blend_color_) <= 0.4)
                             : palette_.dark;
    InstallMacLiquidGlass(widget_->GetNativeWindow(), rect, r, is_dark,
                          SkColorSetA(chrome, is_dark ? 156 : 180));
#endif
  }

  void ApplySurfaceColor(SkColor chrome, bool update_wc) {
    const float r = kViewportCornerRadius;
#if BUILDFLAG(IS_MAC)
    const float inner_r = r;
#else
    const float inner_r = std::max(2.0f, r - 1.0f);
#endif
    const bool is_dark = blend_color_.has_value()
                             ? (RelativeLuminance(*blend_color_) <= 0.4)
                             : palette_.dark;
    if (card_) {
      if (card_->layer()) {
        card_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(r));
      }
#if BUILDFLAG(IS_MAC)
      card_->SetBackground(views::CreateRoundedRectBackground(
          SkColorSetA(chrome, is_dark ? 58 : 88), r));
      card_->SetBorder(nullptr);
#else
      card_->SetBackground(views::CreateRoundedRectBackground(chrome, r));
      card_->SetBorder(views::CreateRoundedRectBorder(1, r, palette_.line));
#endif
      card_->SchedulePaint();
    }
    if (card_shadow_) {
      card_shadow_->SetRoundedCornerRadius(static_cast<int>(r));
    }
    if (web_view_) {
#if BUILDFLAG(IS_MAC)
      web_view_->SetBackground(nullptr);
#else
      web_view_->SetBackground(views::CreateSolidBackground(chrome));
#endif
      if (web_view_->holder()) {
        web_view_->holder()->SetNativeViewCornerRadii(
            gfx::RoundedCornersF(inner_r));
      }
      if (update_wc) {
        if (content::WebContents *wc = web_view_->GetWebContents()) {
#if BUILDFLAG(IS_MAC)
          ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
#else
          ApplyWebContentsBackground(wc, chrome);
#endif
        }
      }
    }
    SyncGlass();
  }

  void SyncResizeHandleSide(bool right_side) {
    if (!card_ || !resize_handle_) {
      return;
    }
    const size_t target_idx = right_side ? 0u : 1u;
    if (card_->GetIndexOf(resize_handle_) != target_idx) {
      card_->ReorderChildView(resize_handle_, target_idx);
    }
  }

  class OverlayResizeHandleView : public views::View {
  public:
    explicit OverlayResizeHandleView(AssSidebarView *sidebar)
        : sidebar_(sidebar) {
      SetPreferredSize(gfx::Size(kOverlayResizeWidth, 0));
    }

    void Detach() { sidebar_ = nullptr; }

    bool is_dragging() const { return dragging_; }

    ui::Cursor GetCursor(const ui::MouseEvent &event) override {
      return ui::mojom::CursorType::kColumnResize;
    }

    void OnMouseEntered(const ui::MouseEvent &event) override {
      hovered_ = true;
      if (sidebar_) {
        sidebar_->OnHoverOverlayMouseInside(true);
      }
      SchedulePaint();
    }

    void OnMouseExited(const ui::MouseEvent &event) override {
      hovered_ = false;
      SchedulePaint();
    }

    bool OnMousePressed(const ui::MouseEvent &event) override {
      if (!sidebar_ || !event.IsOnlyLeftMouseButton()) {
        return false;
      }
      if (event.GetClickCount() == 2) {
        sidebar_->SetSidebarWidth(kSidebarDefaultWidth, /*persist=*/true);
        return true;
      }
      dragging_ = true;
      drag_start_screen_x_ =
          display::Screen::Get()->GetCursorScreenPoint().x();
      start_width_ = sidebar_->CurrentWidth();
      SchedulePaint();
      return true;
    }

    bool OnMouseDragged(const ui::MouseEvent &event) override {
      if (!dragging_ || !sidebar_) {
        return false;
      }
      int delta =
          display::Screen::Get()->GetCursorScreenPoint().x() -
          drag_start_screen_x_;
      if (sidebar_->IsRightSide()) {
        delta = -delta;
      }
      sidebar_->SetSidebarWidth(start_width_ + delta, /*persist=*/false);
      return true;
    }

    void OnMouseReleased(const ui::MouseEvent &event) override {
      if (dragging_) {
        dragging_ = false;
        if (sidebar_) {
          sidebar_->SetSidebarWidth(sidebar_->CurrentWidth(), /*persist=*/true);
        }
        SchedulePaint();
      }
    }

    void OnMouseCaptureLost() override {
      if (dragging_) {
        dragging_ = false;
        if (sidebar_) {
          sidebar_->SetSidebarWidth(sidebar_->CurrentWidth(), /*persist=*/true);
        }
        SchedulePaint();
      }
    }

    void OnPaint(gfx::Canvas *canvas) override {
      if ((hovered_ || dragging_) && sidebar_) {
        const int pill_h = std::min(56, std::max(28, height() / 10));
        gfx::Rect pill((width() - 2) / 2, (height() - pill_h) / 2, 2, pill_h);
        canvas->FillRect(pill, sidebar_->palette().line);
      }
    }

  private:
    raw_ptr<AssSidebarView> sidebar_;
    bool hovered_ = false;
    bool dragging_ = false;
    int drag_start_screen_x_ = 0;
    int start_width_ = kSidebarDefaultWidth;
  };

  class OverlayWindowEventObserver : public ui::EventObserver {
  public:
    explicit OverlayWindowEventObserver(AssSidebarView *owner)
        : owner_(owner) {}
    void OnEvent(const ui::Event &event) override {
      if (!owner_) {
        return;
      }
      if (event.type() == ui::EventType::kMouseExited) {
        owner_->OnHoverOverlayMouseInside(false);
      } else {
        owner_->OnHoverOverlayMouseInside(true);
      }
    }

  private:
    raw_ptr<AssSidebarView> owner_;
  };

  class HoverCardView : public views::View {
  public:
    HoverCardView(AssSidebarView *owner, CompactHoverOverlay *overlay)
        : owner_(owner), overlay_(overlay) {
      SetNotifyEnterExitOnChild(true);
    }
    void Detach() {
      owner_ = nullptr;
      overlay_ = nullptr;
    }
    void OnBoundsChanged(const gfx::Rect &previous_bounds) override {
      views::View::OnBoundsChanged(previous_bounds);
      if (overlay_) {
        overlay_->SyncGlass();
      }
    }
    void OnMouseEntered(const ui::MouseEvent &event) override {
      views::View::OnMouseEntered(event);
      if (owner_) {
        owner_->OnHoverOverlayMouseInside(true);
      }
    }
    void OnMouseMoved(const ui::MouseEvent &event) override {
      views::View::OnMouseMoved(event);
      if (owner_) {
        owner_->OnHoverOverlayMouseInside(true);
      }
    }
    void OnMouseExited(const ui::MouseEvent &event) override {
      views::View::OnMouseExited(event);
      if (owner_) {
        owner_->OnHoverOverlayMouseInside(false);
      }
    }

  private:
    raw_ptr<AssSidebarView> owner_;
    raw_ptr<CompactHoverOverlay> overlay_;
  };

  void InitWidget() {
    Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
    views::Widget *parent_w = owner_ ? owner_->GetWidget() : nullptr;
    if (!profile || !parent_w) {
      return;
    }

    widget_ = std::make_unique<views::Widget>();
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET,
        views::Widget::InitParams::TYPE_POPUP);
    params.parent = parent_w->GetNativeView();
    params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
    params.activatable = views::Widget::InitParams::Activatable::kYes;
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    gfx::Rect initial_card =
        owner_ ? owner_->ComputeHoverCardBounds() : gfx::Rect();
    gfx::Rect initial_win = ExpandToWindowBounds(initial_card);
    if (initial_win.IsEmpty()) {
      initial_win = gfx::Rect(0, 0, kSidebarDefaultWidth + kPadX * 2, 420);
    } else {
      last_card_bounds_ = initial_card;
    }
    params.bounds = initial_win;
    widget_->Init(std::move(params));
    widget_observation_.Observe(widget_.get());

    auto outer = std::make_unique<views::View>();
    outer->SetLayoutManager(std::make_unique<views::FillLayout>());
    outer->SetBorder(views::CreateEmptyBorder(
        gfx::Insets::TLBR(kPadTop, kPadX, kPadBottom, kPadX)));

    auto card = std::make_unique<HoverCardView>(owner_, this);
    auto *box = card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal));
    box->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);
    card->SetPaintToLayer();
    card->layer()->SetFillsBoundsOpaquely(false);
    card->layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(kViewportCornerRadius));
    card->layer()->SetIsFastRoundedCorner(true);
    card->layer()->SetMasksToBounds(true);

    auto wv = std::make_unique<views::WebView>(profile);
    web_view_ = card->AddChildView(std::move(wv));
    box->SetFlexForView(web_view_, 1);
    auto rh = std::make_unique<OverlayResizeHandleView>(owner_);
    resize_handle_ = rh.get();
    card->AddChildView(std::unique_ptr<views::View>(std::move(rh)));
    card_ = card.get();
    outer->AddChildView(std::unique_ptr<views::View>(std::move(card)));
    card_shadow_ = std::make_unique<views::ViewDecoration>(card_);
    card_shadow_->SetShadow(/*elevation=*/3);
    card_shadow_->SetRoundedCornerRadius(
        static_cast<int>(kViewportCornerRadius));
    widget_->SetContentsView(std::move(outer));

    if (widget_->GetNativeWindow()) {
      overlay_event_observer_ =
          std::make_unique<OverlayWindowEventObserver>(owner_);
      overlay_event_monitor_ = views::EventMonitor::CreateWindowMonitor(
          overlay_event_observer_.get(), widget_->GetNativeWindow(),
          {ui::EventType::kMouseMoved, ui::EventType::kMouseExited});
    }

    content::WebContents *wc = web_view_->GetWebContents();
    web_delegate_.set_focus_manager(parent_w->GetFocusManager());
    wc->SetDelegate(&web_delegate_);
    AssChromeWebDelegate::LockZoom(wc);
    Observe(wc);
    ass_webui::AttachBrowserToChromeWebContents(wc, browser_);
    ass_webui::SetChromeModeOverride(wc, "sidebar");
    ass_webui::SetOpenCommandBarCallback(
        wc, base::BindRepeating(&AssSidebarView::OpenCommandBar,
                                owner_->weak_factory_.GetWeakPtr()));
    ass_webui::SetChromeBlendCallback(
        wc, base::BindRepeating(&AssSidebarView::SetBlendChromeColor,
                                owner_->weak_factory_.GetWeakPtr()));
    ass_webui::SetLibrarySwipeCallback(
        wc, base::BindRepeating(&AssSidebarView::ForwardLibrarySwipe,
                                owner_->weak_factory_.GetWeakPtr()));
    ass_webui::SetTestWheelCallback(
        wc, base::BindRepeating(&AssSidebarView::DispatchTestWheelEvent,
                                owner_->weak_factory_.GetWeakPtr()));
    web_view_->LoadInitialURL(GURL("chrome://ass-chrome/?overlay=1"));
    SyncResizeHandleSide(owner_->IsRightSide());
    ApplyPalette(owner_->palette());
    // Keep the native popup window ordered out until first hover, but let the
    // initial document parse/bootstrap un-throttled until `DidFinishLoad` so
    // `document.body` and theme observers are ready immediately.
    widget_->Hide();
    if (wc) {
      wc->UpdateWebContentsVisibility(content::Visibility::VISIBLE);
    }
  }

  void FinishHide(bool restore_parent_focus) {
    if (!visible_ && widget_) {
      const bool was_active = widget_->IsActive();
      widget_->Hide();
      if (web_view_ && web_view_->GetWebContents()) {
        web_view_->GetWebContents()->UpdateWebContentsVisibility(
            content::Visibility::HIDDEN);
      }
      parent_active_lock_.reset();
      if (restore_parent_focus && was_active && owner_ && owner_->GetWidget() &&
          !owner_->HasBlockingOverlay()) {
        owner_->GetWidget()->Activate();
      }
    }
  }

  void ClearWidgetRefs() {
    Observe(nullptr);
    hide_timer_.Stop();
    parent_active_lock_.reset();
    overlay_event_monitor_.reset();
    overlay_event_observer_.reset();
    card_shadow_.reset();
    if (web_view_) {
      if (content::WebContents *wc = web_view_->GetWebContents()) {
        wc->SetDelegate(nullptr);
      }
      web_view_->SetWebContents(nullptr);
      web_view_ = nullptr;
    }
    if (resize_handle_) {
      resize_handle_->Detach();
      resize_handle_ = nullptr;
    }
    if (card_) {
      card_->Detach();
      card_ = nullptr;
    }
  }

  raw_ptr<AssSidebarView> owner_;
  raw_ptr<BrowserWindowInterface> browser_;
  SidebarPalette palette_;
  std::optional<SkColor> blend_color_;
  gfx::Rect last_card_bounds_;
  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<views::Widget::PaintAsActiveLock> parent_active_lock_;
  std::unique_ptr<OverlayWindowEventObserver> overlay_event_observer_;
  std::unique_ptr<views::EventMonitor> overlay_event_monitor_;
  raw_ptr<HoverCardView> card_ = nullptr;
  raw_ptr<OverlayResizeHandleView> resize_handle_ = nullptr;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  AssChromeWebDelegate web_delegate_;
  bool visible_ = false;
  bool initial_load_done_ = false;
  base::OneShotTimer hide_timer_;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::WeakPtrFactory<CompactHoverOverlay> weak_factory_{this};
};

// Keeps docked `chrome://ass-chrome/` WebContents backing transparent so the
// shared BrowserView solid-color backdrop paints both sidebar and rounded
// viewport corners atomically from a single GPU layer.
class AssSidebarView::SidebarWebObserver : public content::WebContentsObserver {
public:
  SidebarWebObserver(content::WebContents *wc,
                     base::WeakPtr<AssSidebarView> owner)
      : owner_(std::move(owner)) {
    Observe(wc);
  }
  ~SidebarWebObserver() override = default;

  void RenderViewReady() override {
#if BUILDFLAG(IS_MAC)
    if (web_contents()) {
      ApplyWebContentsBackground(web_contents(), SK_ColorTRANSPARENT);
    }
#endif
  }

  void DidFinishNavigation(content::NavigationHandle *) override {
#if BUILDFLAG(IS_MAC)
    if (web_contents()) {
      ApplyWebContentsBackground(web_contents(), SK_ColorTRANSPARENT);
    }
#endif
  }

  void DidFirstVisuallyNonEmptyPaint() override {
    if (owner_) {
      owner_->OnSidebarFirstVisuallyNonEmptyPaint();
    }
  }

private:
  base::WeakPtr<AssSidebarView> owner_;
};

// -----------------------------------------------------------------------------
// AssSidebarView
// -----------------------------------------------------------------------------

// static
void AssSidebarView::RegisterProfilePrefs(
    user_prefs::PrefRegistrySyncable *registry) {
  registry->RegisterIntegerPref(kPrefSidebarWidth, kSidebarDefaultWidth);
  registry->RegisterBooleanPref(kPrefSidebarCollapsed, false);
  registry->RegisterBooleanPref(ass_webui::kPrefThemeSpaceGlass, false);
}

AssSidebarView::AssSidebarView(BrowserWindowInterface *browser)
    : browser_(browser) {
  Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
  if (profile) {
    if (PrefService *prefs = profile->GetPrefs()) {
      width_ = std::clamp(prefs->GetInteger(kPrefSidebarWidth),
                          kSidebarMinWidth, kSidebarMaxWidth);
      if (prefs->FindPreference(ass_webui::kPrefTabsSidebarWidth)) {
        const int settings_w =
            prefs->GetInteger(ass_webui::kPrefTabsSidebarWidth);
        if (settings_w >= kSidebarMinWidth && settings_w <= kSidebarMaxWidth &&
            prefs->GetUserPrefValue(ass_webui::kPrefTabsSidebarWidth)) {
          width_ = settings_w;
        }
      }
      collapsed_ = prefs->GetBoolean(kPrefSidebarCollapsed);
      if (prefs->FindPreference(kPrefTabLayout)) {
        horizontal_layout_ = prefs->GetString(kPrefTabLayout) == kTabLayoutTop;
      }
      if (prefs->FindPreference(ass_webui::kPrefTabsSidebarSide)) {
        right_side_ =
            prefs->GetString(ass_webui::kPrefTabsSidebarSide) == "right";
      }
      if (prefs->FindPreference(ass_webui::kPrefThemeSpaceGlass)) {
        space_glass_ = prefs->GetBoolean(ass_webui::kPrefThemeSpaceGlass);
      }
      if (prefs->FindPreference(kPrefSidebarCompact)) {
        compact_hover_ = prefs->GetBoolean(kPrefSidebarCompact);
        if (compact_hover_ && horizontal_layout_) {
          compact_hover_ = false;
          prefs->SetBoolean(kPrefSidebarCompact, false);
        }
        if (compact_hover_ && collapsed_) {
          collapsed_ = false;
          prefs->SetBoolean(kPrefSidebarCollapsed, false);
        }
      }

      pref_registrar_.Init(prefs);
      auto refresh = base::BindRepeating(&AssSidebarView::RefreshPalette,
                                         weak_factory_.GetWeakPtr());
      auto refresh_spaces = base::BindRepeating(
          [](base::WeakPtr<AssSidebarView> self) {
            if (!self) {
              return;
            }
            self->UpdateIsOnFirstSpace();
            self->RefreshPalette();
          },
          weak_factory_.GetWeakPtr());
      pref_registrar_.Add(ass_webui::kPrefThemeInk, refresh);
      pref_registrar_.Add(ass_webui::kPrefThemeGround, refresh);
      pref_registrar_.Add(ass_webui::kPrefThemeRadius, refresh);
      if (prefs->FindPreference(ass_webui::kPrefPrivateThemeInk)) {
        pref_registrar_.Add(ass_webui::kPrefPrivateThemeInk, refresh);
      }
      if (prefs->FindPreference(ass_webui::kPrefPrivateThemeGround)) {
        pref_registrar_.Add(ass_webui::kPrefPrivateThemeGround, refresh);
      }
      if (prefs->FindPreference(ass_webui::kPrefActiveSpace)) {
        pref_registrar_.Add(ass_webui::kPrefActiveSpace, refresh_spaces);
      }
      if (prefs->FindPreference(ass_webui::kPrefSpacesJson)) {
        pref_registrar_.Add(ass_webui::kPrefSpacesJson, refresh_spaces);
      }
      if (prefs->FindPreference(ass_webui::kPrefThemeSpaceGlass)) {
        pref_registrar_.Add(
            ass_webui::kPrefThemeSpaceGlass,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile() ||
                      !self->browser_->GetProfile()->GetPrefs()) {
                    return;
                  }
                  const bool next_glass =
                      self->browser_->GetProfile()->GetPrefs()->GetBoolean(
                          ass_webui::kPrefThemeSpaceGlass);
                  if (self->space_glass_ == next_glass) {
                    return;
                  }
                  self->space_glass_ = next_glass;
                  self->RefreshPalette();
                },
                base::Unretained(this)));
      }
      if (prefs->FindPreference(kPrefTabLayout)) {
        pref_registrar_.Add(
            kPrefTabLayout,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile()) {
                    return;
                  }
                  PrefService *prefs = self->browser_->GetProfile()->GetPrefs();
                  const bool next_horiz =
                      prefs->GetString(kPrefTabLayout) == kTabLayoutTop;
                  const bool layout_changed =
                      (self->horizontal_layout_ != next_horiz);
                  self->horizontal_layout_ = next_horiz;
                  if (next_horiz || layout_changed) {
                    if (self->compact_hover_) {
                      self->compact_hover_ = false;
                      if (prefs->FindPreference(kPrefSidebarCompact) &&
                          prefs->GetBoolean(kPrefSidebarCompact)) {
                        prefs->SetBoolean(kPrefSidebarCompact, false);
                      }
                    }
                    if (!next_horiz && self->collapsed_) {
                      self->collapsed_ = false;
                      prefs->SetBoolean(kPrefSidebarCollapsed, false);
                    }
                    self->DismissHoverOverlayImmediate();
                    self->UpdateHoverMonitor();
                  }
                  self->ApplyCollapsedState();
                },
                base::Unretained(this)));
      }
      if (prefs->FindPreference(ass_webui::kPrefTabsSidebarWidth)) {
        pref_registrar_.Add(
            ass_webui::kPrefTabsSidebarWidth,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile()) {
                    return;
                  }
                  int next_w = std::clamp(
                      self->browser_->GetProfile()->GetPrefs()->GetInteger(
                          ass_webui::kPrefTabsSidebarWidth),
                      kSidebarMinWidth, kSidebarMaxWidth);
                  if (self->width_ != next_w) {
                    self->SetSidebarWidth(next_w, /*persist=*/false);
                  }
                },
                base::Unretained(this)));
      }
      if (prefs->FindPreference(ass_webui::kPrefTabsSidebarSide)) {
        pref_registrar_.Add(
            ass_webui::kPrefTabsSidebarSide,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile()) {
                    return;
                  }
                  const bool next_right =
                      self->browser_->GetProfile()->GetPrefs()->GetString(
                          ass_webui::kPrefTabsSidebarSide) == "right";
                  if (self->right_side_ == next_right) {
                    return;
                  }
                  self->right_side_ = next_right;
                  self->ApplyCollapsedState(/*animate=*/false);
                },
                base::Unretained(this)));
      }
      if (prefs->FindPreference(kPrefSidebarCompact)) {
        pref_registrar_.Add(
            kPrefSidebarCompact,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile()) {
                    return;
                  }
                  PrefService *prefs = self->browser_->GetProfile()->GetPrefs();
                  const bool next_compact =
                      prefs->GetBoolean(kPrefSidebarCompact);
                  if (self->compact_hover_ == next_compact) {
                    return;
                  }
                  self->compact_hover_ = next_compact;
                  if (self->compact_hover_) {
                    if (self->horizontal_layout_) {
                      self->horizontal_layout_ = false;
                      if (prefs->FindPreference(kPrefTabLayout)) {
                        prefs->SetString(kPrefTabLayout, kTabLayoutSidebar);
                      }
                    }
                    if (self->collapsed_) {
                      self->collapsed_ = false;
                      prefs->SetBoolean(kPrefSidebarCollapsed, false);
                    }
                  } else {
                    self->DismissHoverOverlayImmediate();
                  }
                  self->hover_expanded_ = false;
                  self->hover_enter_timer_.Stop();
                  self->hover_collapse_timer_.Stop();
                  self->UpdateHoverMonitor();
                  self->ApplyCollapsedState();
                },
                base::Unretained(this)));
      }
      pref_registrar_.Add(
          kPrefSidebarCollapsed,
          base::BindRepeating(
              [](AssSidebarView *self) {
                if (!self->browser_ || !self->browser_->GetProfile()) {
                  return;
                }
                const bool next_collapsed =
                    self->browser_->GetProfile()->GetPrefs()->GetBoolean(
                        kPrefSidebarCollapsed);
                if (self->collapsed_ == next_collapsed) {
                  return;
                }
                self->collapsed_ = next_collapsed;
                self->ApplyCollapsedState();
              },
              base::Unretained(this)));
      if (prefs->FindPreference(ass_webui::kPrefWelcomeCompleted)) {
        pref_registrar_.Add(
            ass_webui::kPrefWelcomeCompleted,
            base::BindRepeating(
                [](AssSidebarView *self) {
                  if (!self->browser_ || !self->browser_->GetProfile() ||
                      !self->browser_->GetProfile()->GetPrefs()) {
                    return;
                  }
                  if (self->browser_->GetProfile()->GetPrefs()->GetBoolean(
                          ass_webui::kPrefWelcomeCompleted)) {
                    self->did_launch_fade_ = false;
                    self->MaybeStartLaunchContentFade();
                  }
                },
                base::Unretained(this)));
      }
    }
    theme_service_ = ThemeServiceFactory::GetForProfile(profile);
    if (theme_service_) {
      theme_observation_.Observe(theme_service_);
    }
    ass_webui::RegisterLiveWebUIListener(
        this, profile, ass_webui::StartBlendCallback(),
        base::RepeatingClosure(), base::RepeatingClosure(),
        base::BindRepeating(&AssSidebarView::RefreshPalette,
                            weak_factory_.GetWeakPtr()));
  }

  BuildLayout();
  UpdateIsOnFirstSpace();
  RefreshPalette();
  ApplyCollapsedState(/*animate=*/false);
  if (browser_) {
    ActiveSidebarRegistry()[browser_] = this;
  }
}

AssSidebarView::~AssSidebarView() {
  EnsureLaunchContentOpacityRestored();
  content_anchor_observation_.Reset();
  pref_registrar_.RemoveAll();
  theme_observation_.Reset();
  widget_observation_.Reset();
  theme_service_ = nullptr;
  ass_webui::UnregisterLiveWebUIListener(this);
  if (browser_) {
    auto& reg = ActiveSidebarRegistry();
    if (auto it = reg.find(browser_); it != reg.end() && it->second == this) {
      reg.erase(it);
    }
  }
  wheel_monitor_.reset();
  spring_timer_.Stop();
  launch_fade_guard_timer_.Stop();
  blend_fallback_timer_.Stop();
  hover_enter_timer_.Stop();
  hover_collapse_timer_.Stop();
  hover_event_monitor_.reset();
  hover_event_observer_.reset();
  hover_overlay_.reset();
  agent_overlay_.reset();
  web_observer_.reset();
  chrome_backdrop_ = nullptr;
  contents_bg_sync_cb_.Reset();
  if (web_view_ && web_view_->GetWebContents()) {
    web_view_->GetWebContents()->SetDelegate(nullptr);
  }
  ass_webui::UnregisterBrowserChromeCallbacks(browser_);
  if (library_view_) {
    library_view_->SetSidebarView(nullptr);
    library_view_->CloseImmediate();
    library_view_ = nullptr;
  }
  AssZoomHudWidget::CloseForBrowser(browser_);
  AssModalWidget::CloseForBrowser(browser_);
  AssPopoverWidget::CloseForBrowser(browser_);
  AssCommandBarWidget::CloseForBrowser(browser_);
  AssPeekWidget::CloseForBrowser(browser_);
  AssPeekWidget::UnregisterBrowserAnchor(browser_);
  if (registered_focus_manager_) {
    registered_focus_manager_->UnregisterAccelerators(this);
    registered_focus_manager_ = nullptr;
  }
}

void AssSidebarView::SetPeekAnchorView(views::View *anchor) {
  if (content_anchor_ != anchor) {
    EnsureLaunchContentOpacityRestored();
    content_anchor_observation_.Reset();
    content_anchor_ = anchor;
    if (content_anchor_) {
      content_anchor_observation_.Observe(content_anchor_);
    }
  }
  AssPeekWidget::RegisterBrowserAnchor(browser_, anchor);
  if (anchor && browser_) {
    if (!agent_overlay_) {
      agent_overlay_ = std::make_unique<AssAgentOverlayWidget>(browser_, anchor);
    } else {
      agent_overlay_->SetContentAnchor(anchor);
    }
    agent_overlay_->SetDark(palette_.dark);
    agent_overlay_->SyncNow();
    MaybeStartLaunchContentFade();
  } else {
    agent_overlay_.reset();
  }
}

void AssSidebarView::OnViewIsDeleting(views::View *observed_view) {
  if (observed_view == content_anchor_) {
    launch_fade_guard_timer_.Stop();
    launch_fade_active_ = false;
    content_anchor_observation_.Reset();
    content_anchor_ = nullptr;
  }
}

void AssSidebarView::SetLibraryView(AssLibraryView *view) {
  library_view_ = view;
  last_library_visible_ = library_view_ && library_view_->GetVisible();
  if (library_view_) {
    library_view_->SetSidebarView(this);
  }
  if (wheel_monitor_) {
    wheel_monitor_->SetLibraryView(library_view_);
  }
}

void AssSidebarView::SetChromeBackdropView(views::View *backdrop) {
  chrome_backdrop_ = backdrop;
  SyncBackdropAndWindowColor(EffectiveChromeColor());
}

void AssSidebarView::SetContentsBackgroundSyncCallback(
    base::RepeatingClosure cb) {
  contents_bg_sync_cb_ = std::move(cb);
}

void AssSidebarView::RegisterAccelerators(views::FocusManager *focus_manager) {
  if (!focus_manager) {
    return;
  }
  if (registered_focus_manager_ && registered_focus_manager_ != focus_manager) {
    registered_focus_manager_->UnregisterAccelerators(this);
  }
  registered_focus_manager_ = focus_manager;
#if BUILDFLAG(IS_MAC)
  constexpr int kPrimaryMod = ui::EF_COMMAND_DOWN;
#else
  constexpr int kPrimaryMod = ui::EF_CONTROL_DOWN;
#endif
  for (const ui::Accelerator &acc : {
           ui::Accelerator(ui::VKEY_S, kPrimaryMod),
           ui::Accelerator(ui::VKEY_K, kPrimaryMod),
           ui::Accelerator(ui::VKEY_N, kPrimaryMod | ui::EF_ALT_DOWN),
           ui::Accelerator(ui::VKEY_OEM_COMMA, kPrimaryMod),
           ui::Accelerator(ui::VKEY_C, kPrimaryMod | ui::EF_SHIFT_DOWN),
           ui::Accelerator(ui::VKEY_A, kPrimaryMod | ui::EF_SHIFT_DOWN),
           ui::Accelerator(ui::VKEY_1, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_2, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_3, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_4, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_5, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_6, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_7, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_8, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_9, ui::EF_CONTROL_DOWN),
           ui::Accelerator(ui::VKEY_0, ui::EF_CONTROL_DOWN),
       }) {
    focus_manager->RegisterAccelerator(
        acc, ui::AcceleratorManager::kNormalPriority, this);
  }
}

void AssSidebarView::FocusAddressBar() {
  OpenCommandBar("navigate", /*prefill_url=*/true);
}

void AssSidebarView::OpenCommandBar(const std::string &mode, bool prefill_url) {
  SetHoverOverlayVisible(false);
  AssPopoverWidget::CloseForBrowser(browser_);
  views::View *anchor = parent() ? parent() : this;
  AssCommandBarWidget::ShowForBrowser(browser_, anchor, content_anchor_, mode,
                                      prefill_url);
}

void AssSidebarView::OpenModal(const std::string &host,
                               const std::string &query) {
  DismissHoverOverlayImmediate();
  AssPopoverWidget::CloseForBrowser(browser_);
  AssCommandBarWidget::CloseForBrowser(browser_);
  if (host == "library" && library_view_) {
    SettleModeSpringsImmediate();
    library_view_->Open(query);
    return;
  }
  views::View *anchor = parent() ? parent() : this;
  AssModalWidget::ShowForBrowser(browser_, anchor, host, query);
}

void AssSidebarView::OpenPopover(const std::string &kind,
                                 const std::string &param, int rel_x,
                                 int rel_y) {
  if (!web_view_) {
    return;
  }
  views::WebView *source_wv = web_view_;
  gfx::Point pt;
  const bool from_overlay =
      hover_expanded_ && hover_overlay_ && hover_overlay_->IsVisible();
  const bool top_bar_mode =
      horizontal_layout_ || (!compact_hover_ && collapsed_) ||
      (compact_hover_ && !hover_expanded_);
  if (kind == "menu") {
    if (from_overlay) {
      const gfx::Rect ob = hover_overlay_->GetBoundsInScreen();
      pt = gfx::Point(ob.x() + rel_x, ob.y() + rel_y);
    } else {
      pt = gfx::Point(rel_x, rel_y);
      views::View::ConvertPointToScreen(source_wv, &pt);
    }
  } else if (top_bar_mode) {
    const int eff_x = std::clamp(rel_x, 16, std::max(16, source_wv->width() - 8));
    const int eff_y = std::max(rel_y, source_wv->height() + 6);
    pt = gfx::Point(eff_x, eff_y);
    views::View::ConvertPointToScreen(source_wv, &pt);
  } else {
    const int eff_x = right_side_ ? 0 : rel_x;
    pt = gfx::Point(eff_x, rel_y);
    if (from_overlay) {
      const gfx::Rect ob = hover_overlay_->GetBoundsInScreen();
      pt.set_x(right_side_ ? ob.x() : ob.right());
      pt.set_y(ob.y() + std::clamp(rel_y, 24, std::max(24, ob.height() - 48)));
    } else {
      views::View::ConvertPointToScreen(source_wv, &pt);
    }
  }
  if (from_overlay) {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
  } else {
    SetHoverOverlayVisible(false);
  }
  views::View *anchor = parent() ? parent() : this;
  AssPopoverWidget::ShowForBrowser(browser_, anchor, pt, right_side_, kind,
                                   param, top_bar_mode);
}

void AssSidebarView::OpenSpaceStudio(const std::string &kind,
                                     const std::string &param) {
  if (horizontal_layout_ || (!compact_hover_ && collapsed_) ||
      (compact_hover_ && !hover_expanded_)) {
    const int anchor_x = std::max(140, width() - 150);
    OpenPopover(kind, param, anchor_x, height() + 6);
    return;
  }
  const int rel_x = right_side_ ? 0 : std::max(width_, 40);
  const int rel_y = std::max(120, height() - 110);
  OpenPopover(kind, param, rel_x, rel_y);
}

void AssSidebarView::OpenPeek(const GURL& url) {
  EnsureLaunchContentOpacityRestored();
  AssPeekWidget::ShowForBrowser(browser_, content_anchor_, url);
}

void AssSidebarView::OpenMruSwitcher(bool backward) {
  if (AssCommandBarWidget::StepMruForBrowser(browser_, backward)) {
    return;
  }
  SetHoverOverlayVisible(false);
  AssPopoverWidget::CloseForBrowser(browser_);
  views::View *anchor = parent() ? parent() : this;
  AssCommandBarWidget::ShowForBrowser(
      browser_, anchor, content_anchor_, backward ? "mru_prev" : "mru_next",
      false);
}

views::View* AssSidebarView::PrepareExtensionPopupAnchor(int rel_x, int rel_y) {
  const bool top_mode = (GetChromeMode() != ChromeMode::kSidebar);
  int ax = rel_x;
  int ay = rel_y;
  const bool from_overlay =
      hover_expanded_ && hover_overlay_ && hover_overlay_->IsVisible();
  if (ax < 0 || ay < 0) {
    if (top_mode) {
      ax = std::max(140, width() - 160);
      ay = std::max(height(), 38);
    } else {
      ax = right_side_ ? 12 : std::max(16, width() - 12);
      ay = std::min(std::max(height() - 12, 38), 96);
    }
  } else if (from_overlay) {
    // Convert hover-overlay-local point into AssSidebarView-local coordinates
    // before hiding the overlay so the popup drops right under the clicked icon.
    const gfx::Rect ob = hover_overlay_->GetBoundsInScreen();
    gfx::Point screen_pt(ob.x() + rel_x, ob.y() + rel_y);
    views::View::ConvertPointFromScreen(this, &screen_pt);
    ax = screen_pt.x();
    ay = screen_pt.y();
  }
  if (from_overlay && hover_overlay_) {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
    hover_expanded_ = false;
    hover_overlay_->SetShown(false, gfx::Rect(), right_side_, /*immediate=*/true);
    if (GetWidget() && !GetWidget()->IsActive()) {
      GetWidget()->Activate();
    }
  } else {
    SetHoverOverlayVisible(false);
  }
  AssPopoverWidget::CloseForBrowser(browser_);
  if (extension_popup_anchor_) {
    const int clamped_y = std::max(38, ay);
    extension_popup_anchor_->SetBounds(ax, clamped_y, 1, 1);
    return extension_popup_anchor_;
  }
  return this;
}

gfx::Point AssSidebarView::ResolveExtensionMenuScreenPoint(int rel_x,
                                                           int rel_y) {
  if (hover_expanded_ && hover_overlay_ && hover_overlay_->IsVisible()) {
    const gfx::Rect ob = hover_overlay_->GetBoundsInScreen();
    const int x = rel_x >= 0 ? ob.x() + rel_x : ob.x() + 24;
    const int y = rel_y >= 0 ? ob.y() + rel_y : ob.y() + 86;
    return gfx::Point(x, y);
  }
  views::View* base_view = web_view_ ? static_cast<views::View*>(web_view_) : this;
  gfx::Point pt(rel_x >= 0 ? rel_x : 24, rel_y >= 0 ? rel_y : 86);
  views::View::ConvertPointToScreen(base_view, &pt);
  return pt;
}

void AssSidebarView::ShowZoomHud(content::WebContents* contents) {
  views::View* anchor =
      content_anchor_ ? content_anchor_.get() : (parent() ? parent() : this);
  AssZoomHudWidget::ShowForBrowser(browser_, anchor, contents);
}

void AssSidebarView::HideZoomHud() {
  AssZoomHudWidget::CloseForBrowser(browser_);
}

void AssSidebarView::OpenBookmarkPopover(const GURL& url,
                                         bool already_bookmarked) {
  SetHoverOverlayVisible(false);
  views::View* anchor =
      content_anchor_ ? content_anchor_.get() : (parent() ? parent() : this);
  const gfx::Rect r = anchor->GetBoundsInScreen();
  const gfx::Point pt(r.right() - 14, r.y() + 14);
  std::string param = url.spec();
  if (already_bookmarked) {
    param += "|edit=1";
  }
  AssPopoverWidget::ShowForBrowser(browser_, anchor, pt,
                                   /*sidebar_is_right=*/true, "bookmark",
                                   param);
}

// static
AssSidebarView* AssSidebarView::FromBrowser(BrowserWindowInterface* browser) {
  if (!browser) {
    return nullptr;
  }
  auto& reg = ActiveSidebarRegistry();
  auto it = reg.find(browser);
  return it != reg.end() ? it->second : nullptr;
}

ChromeMode AssSidebarView::GetChromeMode() const {
  if (horizontal_layout_) {
    return ChromeMode::kTop;
  }
  if (collapsed_ || compact_hover_) {
    return ChromeMode::kCollapsed;
  }
  return ChromeMode::kSidebar;
}

void AssSidebarView::ToggleCollapsed() {
  if (horizontal_layout_) {
    horizontal_layout_ = false;
    collapsed_ = false;
    compact_hover_ = false;
    DismissHoverOverlayImmediate();
    if (browser_ && browser_->GetProfile() &&
        browser_->GetProfile()->GetPrefs()) {
      PrefService *prefs = browser_->GetProfile()->GetPrefs();
      prefs->SetBoolean(kPrefSidebarCompact, false);
      prefs->SetString(kPrefTabLayout, kTabLayoutSidebar);
      prefs->SetBoolean(kPrefSidebarCollapsed, false);
    }
    ApplyCollapsedState();
    return;
  }
  if (compact_hover_) {
    compact_hover_ = false;
    collapsed_ = false;
    DismissHoverOverlayImmediate();
    if (browser_ && browser_->GetProfile() &&
        browser_->GetProfile()->GetPrefs()) {
      PrefService *prefs = browser_->GetProfile()->GetPrefs();
      prefs->SetBoolean(kPrefSidebarCompact, false);
      prefs->SetBoolean(kPrefSidebarCollapsed, false);
    }
    ApplyCollapsedState();
    return;
  }
  collapsed_ = !collapsed_;
  if (browser_ && browser_->GetProfile() &&
      browser_->GetProfile()->GetPrefs()) {
    browser_->GetProfile()->GetPrefs()->SetBoolean(kPrefSidebarCollapsed,
                                                   collapsed_);
  }
  ApplyCollapsedState();
}

void AssSidebarView::ShowToast(const std::string& message) {
  (void)message;
}

void AssSidebarView::SetSidebarWidth(int width, bool persist) {
  int clamped = std::clamp(width, kSidebarMinWidth, kSidebarMaxWidth);
  if (width_ != clamped) {
    width_ = clamped;
    if (!IsModeAnimating() && TargetChromeMode() == ChromeMode::kSidebar) {
      sidebar_w_ = static_cast<float>(width_);
    }
    PreferredSizeChanged();
    if (hover_expanded_ && hover_overlay_ && hover_overlay_->IsVisible()) {
      hover_overlay_->UpdateBounds(ComputeHoverCardBounds(), right_side_);
    }
  }
  if (persist && browser_ && browser_->GetProfile() &&
      browser_->GetProfile()->GetPrefs()) {
    PrefService *prefs = browser_->GetProfile()->GetPrefs();
    prefs->SetInteger(kPrefSidebarWidth, width_);
    if (prefs->FindPreference(ass_webui::kPrefTabsSidebarWidth)) {
      prefs->SetInteger(ass_webui::kPrefTabsSidebarWidth, width_);
    }
  }
}

bool AssSidebarView::IsPositionInWindowCaption(const gfx::Point &point) const {
  if (GetChromeMode() == ChromeMode::kSidebar) {
    // 38px sidebar header matches macOS 38px native titlebar height.
    // Right action cluster holds Back, Forward, Reload, divider, Collapse
    // (~132px).
    const int actions_cluster_w = 132;
    return point.y() >= 0 && point.y() < 38 && point.x() >= 0 &&
           point.x() < std::max(78, width() - actions_cluster_w);
  }
  // Top & Collapsed horizontal bars: native macOS traffic-light clearance on
  // leading edge stays in the non-client caption region.
  return point.y() >= 0 && point.y() < 38 && point.x() >= 0 && point.x() < 78;
}

ChromeMode AssSidebarView::TargetChromeMode() const {
  return GetChromeMode();
}

float AssSidebarView::TargetSidebarW() const {
  return TargetChromeMode() == ChromeMode::kSidebar
             ? static_cast<float>(width_)
             : 0.0f;
}

float AssSidebarView::TargetBarH() const {
  const ChromeMode mode = TargetChromeMode();
  if (mode == ChromeMode::kTop) {
    return static_cast<float>(kTopChromeHeight);
  }
  if (mode == ChromeMode::kCollapsed) {
    return static_cast<float>(kCollapsedBarHeight);
  }
  return 0.0f;
}

gfx::Size AssSidebarView::CalculatePreferredSize(
    const views::SizeBounds &available_size) const {
  if (GetID() == 3) {
    return gfx::Size();
  }
  if (IsModeAnimating()) {
    if (sidebar_w_ > 0.5f) {
      const int anim_w = std::clamp(static_cast<int>(std::lround(sidebar_w_)),
                                    1, kSidebarMaxWidth + 14);
      return gfx::Size(anim_w, 0);
    }
    if (bar_h_ > 0.5f) {
      const int anim_h = std::clamp(static_cast<int>(std::lround(bar_h_)), 1,
                                    kTopChromeHeight + 10);
      return gfx::Size(0, anim_h);
    }
  }
  switch (GetChromeMode()) {
  case ChromeMode::kSidebar:
    return gfx::Size(width_, 0);
  case ChromeMode::kCollapsed:
    return gfx::Size(0, kCollapsedBarHeight);
  case ChromeMode::kTop:
    return gfx::Size(0, kTopChromeHeight);
  }
}

gfx::Size AssSidebarView::GetMinimumSize() const {
  if (GetID() == 3) {
    return gfx::Size();
  }
  if (IsModeAnimating()) {
    if (sidebar_w_ > 0.5f) {
      return gfx::Size(width_, TargetSidebarW() > 0.5f ? 1 : 2);
    }
    if (bar_h_ > 0.5f) {
      const int full_h = static_cast<int>(
          std::lround(TargetBarH() > 0.5f ? TargetBarH() : active_bar_full_h_));
      return gfx::Size(TargetBarH() > 0.5f ? 1 : 2,
                       std::max(kCollapsedBarHeight, full_h));
    }
  }
  return CalculatePreferredSize(views::SizeBounds());
}

void AssSidebarView::Layout(PassKey) {
  if (layer()) {
    layer()->SetMasksToBounds(false);
  }
  LayoutSuperclass<views::View>(this);
  const bool lib_visible = library_view_ && library_view_->GetVisible();
  const bool lib_just_closed = last_library_visible_ && !lib_visible;
  last_library_visible_ = lib_visible;
  if (space_glass_ && !bounds().IsEmpty()) {
    EnsureSpaceGlassSynced();
    if (lib_just_closed) {
      InvalidateSpaceGlassSurface(/*resync_mac_glass=*/true);
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&AssSidebarView::InvalidateSpaceGlassSurface,
                         weak_factory_.GetWeakPtr(), true));
    }
  }
  if (web_view_ && web_view_->holder()) {
    const gfx::Rect web_bounds = web_view_->bounds();
    const bool web_visible = web_view_->GetVisible();
    if (web_bounds != last_web_bounds_ || web_visible != last_web_visible_) {
      last_web_bounds_ = web_bounds;
      last_web_visible_ = web_visible;
      web_view_->holder()->DeprecatedLayoutImmediately();
    }
  }
  if (compact_hover_ && !horizontal_layout_ && !IsModeAnimating() &&
      hover_overlay_) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<AssSidebarView> self) {
              if (self && self->compact_hover_ && !self->horizontal_layout_ &&
                  !self->IsModeAnimating() && self->hover_overlay_) {
                self->hover_overlay_->UpdateBounds(
                    self->ComputeHoverCardBounds(), self->right_side_);
              }
            },
            weak_factory_.GetWeakPtr()));
  }
}

bool AssSidebarView::IsModeAnimating() const {
  if (!spring_timer_.IsRunning()) {
    return false;
  }
  const float target_sw = TargetSidebarW();
  const float target_bh = TargetBarH();
  return std::abs(sidebar_w_ - target_sw) > 0.4f ||
         std::abs(sidebar_vel_) > 1.0f ||
         std::abs(bar_h_ - target_bh) > 0.4f ||
         std::abs(bar_vel_) > 1.0f;
}

void AssSidebarView::StartSpringIfNeeded() {
  const float target_sw = TargetSidebarW();
  const float target_bh = TargetBarH();
  const bool need = std::abs(sidebar_w_ - target_sw) > 0.4f ||
                    std::abs(sidebar_vel_) > 1.0f ||
                    std::abs(bar_h_ - target_bh) > 0.4f ||
                    std::abs(bar_vel_) > 1.0f;
  if (!need) {
    spring_timer_.Stop();
    return;
  }
  if (!spring_timer_.IsRunning()) {
    spring_last_ts_ = base::TimeTicks::Now();
    spring_timer_.Start(FROM_HERE, base::Milliseconds(8),
                        base::BindRepeating(&AssSidebarView::StepModeSprings,
                                            base::Unretained(this)));
  }
}

void AssSidebarView::StepModeSprings() {
  const base::TimeTicks now = base::TimeTicks::Now();
  const float dt =
      std::clamp(static_cast<float>((now - spring_last_ts_).InSecondsF()),
                 0.001f, 0.032f);
  spring_last_ts_ = now;

  const float target_sw = TargetSidebarW();
  const float target_bh = TargetBarH();

  // Critically damped springs (~220-260ms) so sidebar width and top bar height
  // converge smoothly alongside the webpage with zero overshoot or extra late
  // Blink reflows.
  constexpr float kOpenStiffness = 420.0f;
  constexpr float kOpenDamping = 41.0f;
  constexpr float kCloseStiffness = 560.0f;
  constexpr float kCloseDamping = 47.4f;

  auto step_axis = [&](float &pos, float &vel, float target, float k, float d,
                       bool clamp_zero) -> bool {
    if (std::abs(pos - target) <= 0.4f && std::abs(vel) <= 2.0f) {
      pos = target;
      vel = 0.0f;
      return false;
    }
    const float accel = -k * (pos - target) - d * vel;
    vel += accel * dt;
    pos += vel * dt;
    if (clamp_zero && target <= 0.5f && pos <= 0.5f) {
      pos = 0.0f;
      vel = 0.0f;
      return false;
    }
    if (std::abs(pos - target) <= 0.4f && std::abs(vel) <= 2.0f) {
      pos = target;
      vel = 0.0f;
      return false;
    }
    return true;
  };

  bool still_running = false;
  if (sidebar_w_ > 0.5f) {
    const bool opening = target_sw > 0.5f;
    const bool active = step_axis(
        sidebar_w_, sidebar_vel_, target_sw,
        opening ? kOpenStiffness : kCloseStiffness,
        opening ? kOpenDamping : kCloseDamping, /*clamp_zero=*/true);
    if (!active && target_sw <= 0.5f && target_bh > 0.5f) {
      active_bar_full_h_ = target_bh;
      bar_h_ = 1.0f;
      bar_vel_ = 0.0f;
      still_running = true;
    } else {
      still_running = active;
    }
  } else if (bar_h_ > 0.5f) {
    if (target_bh > 0.5f) {
      active_bar_full_h_ = target_bh;
    }
    const bool opening = target_bh > 0.5f;
    const bool active = step_axis(
        bar_h_, bar_vel_, target_bh,
        opening ? kOpenStiffness : kCloseStiffness,
        opening ? kOpenDamping : kCloseDamping, /*clamp_zero=*/true);
    if (!active && target_bh <= 0.5f && target_sw > 0.5f) {
      sidebar_w_ = 1.0f;
      sidebar_vel_ = 0.0f;
      still_running = true;
    } else {
      still_running = active;
    }
  } else {
    if (target_sw > 0.5f) {
      sidebar_w_ = 1.0f;
      sidebar_vel_ = 0.0f;
      still_running = true;
    } else if (target_bh > 0.5f) {
      active_bar_full_h_ = target_bh;
      bar_h_ = 1.0f;
      bar_vel_ = 0.0f;
      still_running = true;
    }
  }

  if (!still_running) {
    sidebar_w_ = target_sw;
    sidebar_vel_ = 0.0f;
    bar_h_ = target_bh;
    bar_vel_ = 0.0f;
    spring_timer_.Stop();
    if (content_anchor_) {
      content_anchor_->InvalidateLayout();
    }
    if (space_glass_) {
      InvalidateSpaceGlassSurface(/*resync_mac_glass=*/true);
    }
  }
  SyncWebChromeMode();
  PreferredSizeChanged();
  InvalidateLayout();
}

void AssSidebarView::OnFullscreenChanged() {
  bool content_fs = false;
#if BUILDFLAG(IS_MAC)
  content_fs = browser_ && fullscreen_utils::IsInContentFullscreen(browser_);
#endif
  SetVisible(!content_fs);
  SetID(content_fs ? 3 : (right_side_ ? 2 : 1));
  if (agent_overlay_) {
    agent_overlay_->SetSuppressed(content_fs);
  }
  RefreshPalette();
  SyncWebChromeMode(/*force=*/true);
  PreferredSizeChanged();
  InvalidateLayout();
}

void AssSidebarView::OnBoundsChanged(const gfx::Rect &previous_bounds) {
  views::View::OnBoundsChanged(previous_bounds);
  if (window_user_resizing_) {
    return;
  }
  if (space_glass_ && bounds() != previous_bounds) {
    const bool resync =
        !IsModeAnimating() && !bounds().IsEmpty() && previous_bounds.IsEmpty();
    InvalidateSpaceGlassSurface(resync);
  }
  if (space_glass_ && !bounds().IsEmpty() && !IsModeAnimating()) {
    EnsureSpaceGlassSynced();
  }
}

void AssSidebarView::OnThemeChanged() {
  views::View::OnThemeChanged();
  RefreshPalette();
}

void AssSidebarView::AddedToWidget() {
  views::View::AddedToWidget();
  main_window_glass_synced_ = false;
  last_glass_widget_bounds_ = gfx::Rect();
  widget_observation_.Reset();
  if (views::Widget *w = GetWidget()) {
    widget_observation_.Observe(w);
  }
  web_delegate_.set_focus_manager(GetFocusManager());
  RefreshPalette();
  if (space_glass_) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&AssSidebarView::EnsureSpaceGlassSynced,
                                  weak_factory_.GetWeakPtr()));
  }
  UpdateHoverMonitor();
  if (agent_overlay_) {
    agent_overlay_->SyncNow();
  }
  if (!wheel_monitor_) {
    wheel_monitor_ = std::make_unique<AssWheelMonitorMac>(this, library_view_);
  } else {
    wheel_monitor_->SetLibraryView(library_view_);
  }
  wheel_monitor_->Attach();
  MaybeShowWelcomeModal();
  if (views::Widget *w = GetWidget(); w && w->IsVisible()) {
    MaybeStartLaunchContentFade();
  }
}

void AssSidebarView::MaybeShowWelcomeModal() {
  if (welcome_prompted_ || !browser_ || !browser_->GetProfile()) {
    return;
  }
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("no-first-run")) {
    return;
  }
  Profile *profile = browser_->GetProfile();
  PrefService *prefs = profile->GetPrefs();
  if (profile->IsOffTheRecord() || !prefs ||
      prefs->GetBoolean(ass_webui::kPrefWelcomeCompleted)) {
    return;
  }
  welcome_prompted_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssSidebarView::OpenModal, weak_factory_.GetWeakPtr(),
                     std::string("welcome"), std::string()));
}

void AssSidebarView::RemovedFromWidget() {
  window_user_resizing_ = false;
  EnsureLaunchContentOpacityRestored();
  widget_observation_.Reset();
  main_window_glass_synced_ = false;
  last_glass_widget_bounds_ = gfx::Rect();
  if (wheel_monitor_) {
    wheel_monitor_->Detach();
  }
  hover_enter_timer_.Stop();
  hover_collapse_timer_.Stop();
  hover_event_monitor_.reset();
  hover_event_observer_.reset();
  hover_overlay_.reset();
  agent_overlay_.reset();
  if (registered_focus_manager_) {
    registered_focus_manager_->UnregisterAccelerators(this);
    registered_focus_manager_ = nullptr;
  }
  views::View::RemovedFromWidget();
}

void AssSidebarView::VisibilityChanged(views::View *starting_from,
                                       bool is_visible) {
  views::View::VisibilityChanged(starting_from, is_visible);
  if (space_glass_ && is_visible) {
    InvalidateSpaceGlassSurface(/*resync_mac_glass=*/!main_window_glass_synced_);
    if (!main_window_glass_synced_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&AssSidebarView::InvalidateSpaceGlassSurface,
                                    weak_factory_.GetWeakPtr(), true));
    }
  }
}

void AssSidebarView::OnMouseEntered(const ui::MouseEvent &event) {
  views::View::OnMouseEntered(event);
}

void AssSidebarView::OnMouseExited(const ui::MouseEvent &event) {
  views::View::OnMouseExited(event);
  if (compact_hover_ && hover_expanded_) {
    ScheduleHoverHide();
  }
}

void AssSidebarView::MaybeStartLaunchContentFade() {
  if (did_launch_fade_ || !content_anchor_) {
    return;
  }
  if (browser_ && browser_->GetProfile() && !browser_->GetProfile()->IsOffTheRecord() &&
      !base::CommandLine::ForCurrentProcess()->HasSwitch("no-first-run")) {
    PrefService *prefs = browser_->GetProfile()->GetPrefs();
    if (prefs && !prefs->GetBoolean(ass_webui::kPrefWelcomeCompleted)) {
      return;
    }
  }
  views::Widget *w = GetWidget();
  if (!w || !w->IsVisible()) {
    return;
  }
  did_launch_fade_ = true;
  const char *test_env = std::getenv("ASS_TEST_WINDOW");
  if ((test_env && std::string_view(test_env) == "invisible") ||
      !gfx::Animation::ShouldRenderRichAnimation()) {
    return;
  }
  if (!content_anchor_->layer()) {
    content_anchor_->SetPaintToLayer();
    content_anchor_->layer()->SetFillsBoundsOpaquely(false);
  }
  ui::Layer *layer = content_anchor_->layer();
  if (!layer) {
    return;
  }
  layer->GetAnimator()->StopAnimatingProperty(
      ui::LayerAnimationElement::OPACITY);
  layer->SetOpacity(0.0f);
  {
    ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
    settings.SetTransitionDuration(base::Milliseconds(300));
    settings.SetTweenType(gfx::Tween::EASE_OUT_2);
    layer->SetOpacity(1.0f);
  }
  launch_fade_active_ = true;
  launch_fade_guard_timer_.Start(
      FROM_HERE, base::Milliseconds(380),
      base::BindOnce(&AssSidebarView::EnsureLaunchContentOpacityRestored,
                     weak_factory_.GetWeakPtr()));
}

void AssSidebarView::EnsureLaunchContentOpacityRestored() {
  launch_fade_guard_timer_.Stop();
  if (!launch_fade_active_) {
    return;
  }
  launch_fade_active_ = false;
  if (content_anchor_ && content_anchor_->layer()) {
    ui::Layer *layer = content_anchor_->layer();
    if (layer->opacity() < 1.0f ||
        layer->GetAnimator()->IsAnimatingProperty(
            ui::LayerAnimationElement::OPACITY)) {
      layer->GetAnimator()->StopAnimatingProperty(
          ui::LayerAnimationElement::OPACITY);
      layer->SetOpacity(1.0f);
    }
  }
}

void AssSidebarView::OnWidgetVisibilityChanged(views::Widget *widget,
                                               bool visible) {
  if (widget != GetWidget()) {
    return;
  }
  if (visible) {
    MaybeStartLaunchContentFade();
    if (space_glass_) {
      InvalidateSpaceGlassSurface(/*resync_mac_glass=*/true);
    }
  } else {
    window_user_resizing_ = false;
    EnsureLaunchContentOpacityRestored();
  }
}

void AssSidebarView::OnWidgetBoundsChanged(views::Widget *widget,
                                           const gfx::Rect &new_bounds) {
  if (widget == GetWidget() && !window_user_resizing_ && space_glass_ &&
      !new_bounds.IsEmpty() &&
      (!main_window_glass_synced_ ||
       last_glass_widget_bounds_ != new_bounds)) {
    SyncBackdropAndWindowColor(EffectiveChromeColor());
  }
}

void AssSidebarView::OnWidgetUserResizeStarted(views::Widget *widget) {
  if (widget == GetWidget()) {
    window_user_resizing_ = true;
  }
}

void AssSidebarView::OnWidgetUserResizeEnded(views::Widget *widget) {
  if (widget != GetWidget()) {
    return;
  }
  window_user_resizing_ = false;
  if (space_glass_) {
    main_window_glass_synced_ = false;
    EnsureSpaceGlassSynced();
    if (!bounds().IsEmpty()) {
      InvalidateSpaceGlassSurface(/*resync_mac_glass=*/false);
    }
  }
}

void AssSidebarView::OnWidgetDestroying(views::Widget *widget) {
  window_user_resizing_ = false;
  EnsureLaunchContentOpacityRestored();
  if (widget_observation_.IsObservingSource(widget)) {
    widget_observation_.Reset();
  }
  main_window_glass_synced_ = false;
  last_glass_widget_bounds_ = gfx::Rect();
}

void AssSidebarView::UpdateHoverMonitor() {
  const bool want_hover =
      compact_hover_ && !horizontal_layout_ && GetWidget();
  if (!want_hover) {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
    hover_event_monitor_.reset();
    hover_event_observer_.reset();
    hover_expanded_ = false;
    hover_overlay_.reset();
    return;
  }
  if (!hover_event_monitor_ && GetWidget() && GetWidget()->GetNativeWindow()) {
    hover_event_observer_ = std::make_unique<CompactHoverEventObserver>(this);
    hover_event_monitor_ = views::EventMonitor::CreateWindowMonitor(
        hover_event_observer_.get(), GetWidget()->GetNativeWindow(),
        {ui::EventType::kMouseMoved, ui::EventType::kMouseExited});
    // Pre-warm the hidden overlay WebView once so first hover has 0ms paint
    // latency and never flashes a blank white/black box.
    if (!hover_overlay_) {
      hover_overlay_ = std::make_unique<CompactHoverOverlay>(this, browser_);
    }
  }
}

gfx::Rect AssSidebarView::ComputeHoverCardBounds() const {
  if (!GetWidget()) {
    return gfx::Rect();
  }
  // Match the live tab viewport (`multi_contents_view_`) height, top/bottom,
  // and leading/trailing inset pixel-for-pixel in both windowed and fullscreen.
  if (content_anchor_ && content_anchor_->GetVisible()) {
    const gfx::Rect content = content_anchor_->GetBoundsInScreen();
    if (!content.IsEmpty()) {
      const int w =
          std::min(width_, std::max(kSidebarMinWidth, content.width()));
      const int ox = right_side_ ? (content.right() - w) : content.x();
      return gfx::Rect(ox, content.y(), w, content.height());
    }
  }
  const gfx::Rect win = GetWidget()->GetWindowBoundsInScreen();
  const int avail_h = std::max(240, win.height() - kCollapsedBarHeight - 8);
  const int ox = right_side_ ? (win.right() - width_ - 8) : (win.x() + 8);
  const int oy = win.y() + kCollapsedBarHeight;
  return gfx::Rect(ox, oy, width_, avail_h);
}

void AssSidebarView::SetHoverOverlayVisible(bool show) {
  if (!compact_hover_ || horizontal_layout_ || !GetWidget()) {
    return;
  }
  if (show && IsModeAnimating()) {
    return;
  }
  if (show) {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
    if (!hover_overlay_) {
      hover_overlay_ = std::make_unique<CompactHoverOverlay>(this, browser_);
    }
    hover_expanded_ = true;
    hover_overlay_->SetShown(true, ComputeHoverCardBounds(), right_side_);
  } else {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
    hover_expanded_ = false;
    if (hover_overlay_) {
      hover_overlay_->SetShown(false, gfx::Rect(), right_side_);
    }
  }
}

void AssSidebarView::ScheduleHoverHide() {
  if (!compact_hover_ || !hover_expanded_) {
    return;
  }
  if ((hover_overlay_ && hover_overlay_->IsResizing()) ||
      AssPopoverWidget::IsOpenForBrowser(browser_) || extension_menu_open_) {
    hover_collapse_timer_.Stop();
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (IsLeftMouseButtonPressedMac()) {
    hover_collapse_timer_.Stop();
    return;
  }
#endif
  hover_collapse_timer_.Start(
      FROM_HERE, base::Milliseconds(190),
      base::BindOnce(&AssSidebarView::OnHoverCollapseTimeout,
                     weak_factory_.GetWeakPtr()));
}

bool AssSidebarView::IsCursorInHoverRegion() const {
  if (!GetWidget() || !hover_overlay_ || !hover_overlay_->IsVisible()) {
    return false;
  }
  const gfx::Point cursor = display::Screen::Get()->GetCursorScreenPoint();
  gfx::Rect card_tol = hover_overlay_->GetBoundsInScreen();
  card_tol.Inset(-14);
  const gfx::Rect win = GetWidget()->GetWindowBoundsInScreen();
  const bool in_edge =
      cursor.y() >= win.y() + kCollapsedBarHeight &&
      cursor.y() <= win.bottom() &&
      (right_side_
           ? (cursor.x() >= win.right() - 14 && cursor.x() <= win.right())
           : (cursor.x() >= win.x() && cursor.x() <= win.x() + 14));
  return card_tol.Contains(cursor) || in_edge;
}

void AssSidebarView::OnHoverCollapseTimeout() {
  if (!compact_hover_ || !hover_expanded_) {
    return;
  }
  if ((hover_overlay_ && hover_overlay_->IsResizing()) ||
      AssPopoverWidget::IsOpenForBrowser(browser_) || extension_menu_open_) {
    hover_collapse_timer_.Stop();
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (IsLeftMouseButtonPressedMac()) {
    hover_collapse_timer_.Start(
        FROM_HERE, base::Milliseconds(140),
        base::BindOnce(&AssSidebarView::OnHoverCollapseTimeout,
                       weak_factory_.GetWeakPtr()));
    return;
  }
#endif
  if (IsCursorInHoverRegion()) {
    return;
  }
  SetHoverOverlayVisible(false);
}

void AssSidebarView::SetExtensionMenuOpen(bool open) {
  extension_menu_open_ = open;
  if (open) {
    hover_enter_timer_.Stop();
    hover_collapse_timer_.Stop();
  } else {
    OnBlockingOverlayClosed();
  }
}

void AssSidebarView::OnBlockingOverlayClosed() {
  if (space_glass_) {
    InvalidateSpaceGlassSurface(/*resync_mac_glass=*/true);
  }
  if (!compact_hover_ || !hover_expanded_) {
    return;
  }
  if (AssPopoverWidget::IsOpenForBrowser(browser_) || extension_menu_open_) {
    hover_collapse_timer_.Stop();
    return;
  }
  if (!IsCursorInHoverRegion()) {
    ScheduleHoverHide();
  }
}

void AssSidebarView::OnHoverOverlayMouseInside(bool inside) {
  if (!compact_hover_ || horizontal_layout_) {
    return;
  }
  if (inside) {
    hover_collapse_timer_.Stop();
  } else {
    ScheduleHoverHide();
  }
}

void AssSidebarView::HandleCompactHoverEvent(const ui::Event &event) {
  if (!compact_hover_ || horizontal_layout_ || !GetWidget() ||
      !hover_event_monitor_) {
    return;
  }
  if (hover_overlay_ && hover_overlay_->IsResizing()) {
    hover_collapse_timer_.Stop();
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (hover_expanded_ && IsLeftMouseButtonPressedMac()) {
    hover_collapse_timer_.Stop();
    return;
  }
#endif
  if (AssCommandBarWidget::IsOpenForBrowser(browser_) ||
      AssModalWidget::IsOpenForBrowser(browser_) ||
      AssPopoverWidget::IsOpenForBrowser(browser_) ||
      AssPeekWidget::IsOpenForBrowser(browser_) || extension_menu_open_ ||
      (library_view_ && (library_view_->GetVisible() || library_view_->IsOpen()))) {
    hover_enter_timer_.Stop();
    if (AssPopoverWidget::IsOpenForBrowser(browser_) || extension_menu_open_) {
      hover_collapse_timer_.Stop();
    }
    return;
  }
  const gfx::Point screen_pt = display::Screen::Get()->GetCursorScreenPoint();
  const gfx::Rect win = GetWidget()->GetWindowBoundsInScreen();
  const bool in_edge_strip =
      screen_pt.y() >= win.y() + kCollapsedBarHeight &&
      screen_pt.y() <= win.bottom() &&
      (right_side_
           ? (screen_pt.x() >= win.right() - 14 && screen_pt.x() <= win.right())
           : (screen_pt.x() >= win.x() && screen_pt.x() <= win.x() + 14));

  if (in_edge_strip) {
    hover_collapse_timer_.Stop();
    if (!hover_expanded_ && !hover_enter_timer_.IsRunning()) {
      hover_enter_timer_.Start(
          FROM_HERE, base::Milliseconds(55),
          base::BindOnce(&AssSidebarView::SetHoverOverlayVisible,
                         weak_factory_.GetWeakPtr(), true));
    }
    return;
  }
  hover_enter_timer_.Stop();
  if (hover_expanded_) {
    bool over_overlay = false;
    if (hover_overlay_ && hover_overlay_->IsVisible()) {
      gfx::Rect tol = hover_overlay_->GetBoundsInScreen();
      tol.Inset(-14);
      over_overlay = tol.Contains(screen_pt);
    }
    if (over_overlay) {
      hover_collapse_timer_.Stop();
    } else if (!hover_collapse_timer_.IsRunning()) {
      ScheduleHoverHide();
    }
  }
}

bool AssSidebarView::AcceleratorPressed(const ui::Accelerator &accelerator) {
  const ui::KeyboardCode code = accelerator.key_code();
  const PrefService *prefs = (browser_ && browser_->GetProfile())
                                 ? browser_->GetProfile()->GetPrefs()
                                 : nullptr;
  if (code == ui::VKEY_S) {
    if (prefs && prefs->FindPreference(ass_webui::kPrefShortcutSidebar) &&
        !prefs->GetBoolean(ass_webui::kPrefShortcutSidebar)) {
      return false;
    }
    ToggleCollapsed();
    return true;
  }
  if (code == ui::VKEY_K) {
    if (prefs && prefs->FindPreference(ass_webui::kPrefShortcutCommandBar) &&
        !prefs->GetBoolean(ass_webui::kPrefShortcutCommandBar)) {
      return false;
    }
    OpenCommandBar("new_tab", /*prefill_url=*/false);
    return true;
  }
  if (code == ui::VKEY_N && accelerator.IsAltDown()) {
    AssPeekWidget::ShowLittleAss(
        browser_ ? browser_->GetProfile() : nullptr,
        GURL("chrome://newtab/"));
    return true;
  }
  if (code == ui::VKEY_OEM_COMMA) {
    ass_webui::OpenOrFocusAssPage(browser_, "settings");
    return true;
  }
  if (code == ui::VKEY_C && accelerator.IsShiftDown()) {
    ass_webui::CopyActiveTabCleanUrl(browser_);
    return true;
  }
  if (code == ui::VKEY_A && accelerator.IsShiftDown()) {
    ass_webui::CopyActiveTabForAi(browser_);
    return true;
  }
  if (accelerator.IsCtrlDown() &&
      ((code >= ui::VKEY_1 && code <= ui::VKEY_9) || code == ui::VKEY_0)) {
    if (browser_ && browser_->GetProfile() &&
        browser_->GetProfile()->IsOffTheRecord()) {
      return false;
    }
    const int idx =
        (code == ui::VKEY_0) ? 9 : static_cast<int>(code - ui::VKEY_1);
    if (ass_webui::SelectSpaceByIndex(browser_, idx) && web_view_ &&
        web_view_->GetWebContents()) {
      ass_webui::NotifyChromeStateChanged(web_view_->GetWebContents());
    }
    return true;
  }
  return false;
}

bool AssSidebarView::CanHandleAccelerators() const {
  return GetWidget() != nullptr;
}

void AssSidebarView::BuildLayout() {
  SetNotifyEnterExitOnChild(true);
  auto *layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kHorizontal));
  layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kStretch);

  Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
  web_view_ = AddChildView(std::make_unique<views::WebView>(profile));
  layout->SetFlexForView(web_view_, 1);

  auto ext_anchor = std::make_unique<views::View>();
  ext_anchor->SetProperty(views::kViewIgnoredByLayoutKey, true);
  ext_anchor->SetCanProcessEventsWithinSubtree(false);
  ext_anchor->SetBounds(0, 86, 1, 1);
  extension_popup_anchor_ = AddChildView(std::move(ext_anchor));

  if (profile) {
    content::WebContents *wc = web_view_->GetWebContents();
    wc->SetDelegate(&web_delegate_);
    AssChromeWebDelegate::LockZoom(wc);
    web_observer_ = std::make_unique<SidebarWebObserver>(
        wc, weak_factory_.GetWeakPtr());
#if BUILDFLAG(IS_MAC)
    ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
#endif
    ass_webui::AttachBrowserToChromeWebContents(wc, browser_);
    ass_webui::SetOpenCommandBarCallback(
        wc, base::BindRepeating(&AssSidebarView::OpenCommandBar,
                                weak_factory_.GetWeakPtr()));
    ass_webui::SetChromeBlendCallback(
        wc, base::BindRepeating(&AssSidebarView::SetBlendChromeColor,
                                weak_factory_.GetWeakPtr()));
    ass_webui::SetLibrarySwipeCallback(
        wc, base::BindRepeating(&AssSidebarView::ForwardLibrarySwipe,
                                weak_factory_.GetWeakPtr()));
    ass_webui::SetTestWheelCallback(
        wc, base::BindRepeating(&AssSidebarView::DispatchTestWheelEvent,
                                weak_factory_.GetWeakPtr()));
    ass_webui::RegisterOpenModalCallback(
        browser_, base::BindRepeating(&AssSidebarView::OpenModal,
                                      weak_factory_.GetWeakPtr()));
    ass_webui::RegisterOpenPopoverCallback(
        browser_, base::BindRepeating(&AssSidebarView::OpenPopover,
                                      weak_factory_.GetWeakPtr()));
    ass_webui::RegisterOpenScreenMenuCallback(
        browser_,
        base::BindRepeating(
            [](base::WeakPtr<AssSidebarView> self, const std::string &spec_json,
               int screen_x, int screen_y) {
              if (!self || !self->browser_) {
                return;
              }
              views::View *anchor = self->parent() ? self->parent() : self.get();
              AssPopoverWidget::ShowForBrowser(
                  self->browser_, anchor, gfx::Point(screen_x, screen_y),
                  self->right_side_, "menu", spec_json, /*from_top_bar=*/false);
            },
            weak_factory_.GetWeakPtr()));
    ass_webui::RegisterOpenPeekCallback(
        browser_, base::BindRepeating(&AssSidebarView::OpenPeek,
                                      weak_factory_.GetWeakPtr()));
    ass_webui::RegisterOpenMruCallback(
        browser_, base::BindRepeating(&AssSidebarView::OpenMruSwitcher,
                                      weak_factory_.GetWeakPtr()));
    ass_webui::SetLittleAssCallback(
        base::BindRepeating(&AssPeekWidget::ShowLittleAss));
    // Defer initial sidebar WebUI navigation by one UI-thread tick so window
    // init and the first tab's navigation begin immediately in parallel.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<AssSidebarView> self) {
              if (self && self->web_view_) {
                self->web_view_->LoadInitialURL(GURL("chrome://ass-chrome/"));
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  resize_handle_ = AddChildView(std::make_unique<ResizeHandleView>(this));
}

SkColor AssSidebarView::EffectiveChromeColor() const {
  const SkColor base = blend_chrome_color_.value_or(palette_.chrome);
#if BUILDFLAG(IS_MAC)
  if (space_glass_) {
    // Soft translucent veil across BrowserFrameViewMac + BrowserView +
    // chrome_backdrop_ over macOS NSGlassEffectView / NSVisualEffectView.
    return SkColorSetA(base, 44);
  }
#endif
  return base;
}

void AssSidebarView::EnsureSpaceGlassSynced() {
  if (!space_glass_ || window_user_resizing_) {
    return;
  }
  views::Widget *w = GetWidget();
  if (!w) {
    return;
  }
  const gfx::Rect win_bounds = w->GetWindowBoundsInScreen();
  if (!main_window_glass_synced_ ||
      (!win_bounds.IsEmpty() && last_glass_widget_bounds_ != win_bounds)) {
    SyncBackdropAndWindowColor(EffectiveChromeColor());
  }
}

void AssSidebarView::OnSidebarFirstVisuallyNonEmptyPaint() {
  if (!space_glass_) {
    return;
  }
  main_window_glass_synced_ = false;
  EnsureSpaceGlassSynced();
}

void AssSidebarView::InvalidateSpaceGlassSurface(bool resync_mac_glass) {
  if (!space_glass_) {
    return;
  }
  if (resync_mac_glass) {
    main_window_glass_synced_ = false;
    SyncBackdropAndWindowColor(EffectiveChromeColor());
  }
  if (views::View *p = parent()) {
    p->SchedulePaint();
  }
  if (views::Widget *w = GetWidget()) {
    if (w->non_client_view() && w->non_client_view()->frame_view()) {
      w->non_client_view()->frame_view()->SchedulePaint();
    }
    if (views::View *root = w->GetRootView()) {
      root->SchedulePaint();
    }
  }
  SchedulePaint();
  if (web_view_) {
    web_view_->SchedulePaint();
  }
}

void AssSidebarView::SyncBackdropAndWindowColor(SkColor chrome) {
  if (chrome_backdrop_ && chrome_backdrop_->layer() &&
      chrome_backdrop_->layer()->AsSolidColor()) {
    chrome_backdrop_->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(space_glass_ ? SK_ColorTRANSPARENT : chrome));
  }
#if BUILDFLAG(IS_MAC)
  if (views::Widget *w = GetWidget()) {
    if (space_glass_) {
      const gfx::Rect win_bounds = w->GetWindowBoundsInScreen();
      if (!win_bounds.IsEmpty()) {
        const SkColor base_chrome =
            blend_chrome_color_.value_or(palette_.chrome);
        const bool is_dark =
            blend_chrome_color_.has_value()
                ? (RelativeLuminance(*blend_chrome_color_) <= 0.4)
                : palette_.dark;
        SetMainWindowSpaceGlassMac(w->GetNativeWindow(), true, base_chrome,
                                   is_dark);
        if (w->IsVisible()) {
          main_window_glass_synced_ = true;
          last_glass_widget_bounds_ = win_bounds;
        } else {
          main_window_glass_synced_ = false;
        }
      } else {
        main_window_glass_synced_ = false;
      }
    } else {
      SetMainWindowSpaceGlassMac(w->GetNativeWindow(), false, chrome,
                                 palette_.dark);
      main_window_glass_synced_ = false;
      last_glass_widget_bounds_ = gfx::Rect();
    }
  }
#endif
}

void AssSidebarView::SetBlendChromeColor(std::optional<SkColor> blended) {
  if (blended.has_value()) {
    blend_active_ = true;
    blend_fallback_timer_.Start(
        FROM_HERE, base::Milliseconds(2500),
        base::BindOnce(&AssSidebarView::ClearBlendFallback,
                       weak_factory_.GetWeakPtr()));
  } else {
    blend_active_ = false;
    blend_fallback_timer_.Stop();
  }
  if (blend_chrome_color_ == blended) {
    return;
  }
  blend_chrome_color_ = blended;
  const SkColor chrome = EffectiveChromeColor();
  SetBackground(views::CreateSolidBackground(
      space_glass_ ? SK_ColorTRANSPARENT : chrome));
  SyncBackdropAndWindowColor(chrome);
  if (web_view_) {
    web_view_->SetBackground(views::CreateSolidBackground(SK_ColorTRANSPARENT));
#if BUILDFLAG(IS_MAC)
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
    }
#endif
  }
  if (hover_overlay_) {
    hover_overlay_->ApplyBlendColor(blended);
  }
  if (views::View *p = parent()) {
    p->SetBackground(views::CreateSolidBackground(chrome));
    p->SchedulePaint();
  }
  if (views::Widget *w = GetWidget()) {
    if (w->non_client_view() && w->non_client_view()->frame_view()) {
      w->non_client_view()->frame_view()->SchedulePaint();
    }
  }
  SchedulePaint();
}

void AssSidebarView::ClearBlendFallback() {
  if (!blend_active_) {
    return;
  }
  SetBlendChromeColor(std::nullopt);
}

void AssSidebarView::ForwardLibrarySwipe(const std::string &action,
                                         double progress,
                                         double velocity) {
  if (library_view_) {
    library_view_->HandleSwipe(action, progress, velocity);
  }
}

void AssSidebarView::DispatchTestWheelEvent(int phase,
                                            int momentum_phase,
                                            double scrolling_delta_x,
                                            double scrolling_delta_y,
                                            int widget_x,
                                            int widget_y,
                                            double timestamp_sec,
                                            bool* consumed_out) {
  const bool consumed =
      wheel_monitor_ && wheel_monitor_->DispatchCGScrollForTest(
                            phase, momentum_phase, scrolling_delta_x,
                            scrolling_delta_y, widget_x, widget_y,
                            timestamp_sec);
  if (consumed_out) {
    *consumed_out = consumed;
  }
}

content::WebContents* AssSidebarView::GetWebContents() const {
  return web_view_ ? web_view_->GetWebContents() : nullptr;
}

gfx::NativeWindow AssSidebarView::GetHoverOverlayNativeWindow() const {
  return hover_overlay_ ? hover_overlay_->GetNativeWindow()
                        : gfx::NativeWindow();
}

content::WebContents* AssSidebarView::GetHoverOverlayWebContents() const {
  return hover_overlay_ ? hover_overlay_->GetWebContents() : nullptr;
}

bool AssSidebarView::IsHoverOverlayVisible() const {
  return hover_expanded_ && hover_overlay_ && hover_overlay_->IsVisible();
}

gfx::Rect AssSidebarView::GetHoverOverlayCardBoundsInScreen() const {
  return hover_overlay_ ? hover_overlay_->GetBoundsInScreen() : gfx::Rect();
}

void AssSidebarView::SetHoverOverlaySwipeAlpha(float alpha) {
  if (hover_overlay_) {
    hover_overlay_->SetSwipeAlpha(alpha);
  }
}

void AssSidebarView::DismissHoverOverlayImmediate() {
  hover_enter_timer_.Stop();
  hover_collapse_timer_.Stop();
  hover_expanded_ = false;
  if (hover_overlay_) {
    hover_overlay_->SetShown(false, gfx::Rect(), right_side_,
                             /*immediate=*/true);
  }
}

void AssSidebarView::UpdateIsOnFirstSpace() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile || profile->IsOffTheRecord()) {
    is_on_first_space_ = false;
    return;
  }
  const PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    is_on_first_space_ = false;
    return;
  }
  const base::ListValue spaces = ass_webui::LoadSpacesList(prefs);
  if (spaces.empty()) {
    is_on_first_space_ = true;
    return;
  }
  const base::DictValue* first = spaces[0].GetIfDict();
  const std::string* first_id = first ? first->FindString("id") : nullptr;
  if (!first_id || first_id->empty()) {
    is_on_first_space_ = true;
    return;
  }
  const std::string active = prefs->GetString(ass_webui::kPrefActiveSpace);
  is_on_first_space_ = active.empty() || active == *first_id;
}

bool AssSidebarView::IsOnFirstSpace() const {
  return is_on_first_space_;
}

bool AssSidebarView::HasBlockingOverlay() const {
  return AssModalWidget::IsOpenForBrowser(browser_) ||
         AssPopoverWidget::IsOpenForBrowser(browser_) ||
         AssCommandBarWidget::IsOpenForBrowser(browser_);
}

double AssSidebarView::SwipeSensitivity() const {
  const PrefService *prefs = (browser_ && browser_->GetProfile())
                                 ? browser_->GetProfile()->GetPrefs()
                                 : nullptr;
  if (!prefs || !prefs->FindPreference(ass_webui::kPrefTabsSwipeSensitivity)) {
    return 0.72;
  }
  return std::clamp(prefs->GetDouble(ass_webui::kPrefTabsSwipeSensitivity),
                    0.45, 1.50);
}

void AssSidebarView::RefreshPalette() {
  if (refreshing_widget_theme_) {
    return;
  }
  const bool had_blend = blend_chrome_color_.has_value();
  if (!blend_active_) {
    blend_chrome_color_.reset();
  }
  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const PrefService *prefs = (browser_ && browser_->GetProfile())
                                 ? browser_->GetProfile()->GetPrefs()
                                 : nullptr;
  const bool is_otr =
      browser_ && browser_->GetProfile() && browser_->GetProfile()->IsOffTheRecord();
  const SidebarPalette next =
      SidebarPalette::FromPrefsAndTheme(prefs, system_dark, is_otr);
  const bool same_palette =
      (!had_blend || blend_active_) &&
      applied_space_glass_ == space_glass_ &&
      palette_.ink == next.ink &&
      palette_.ground == next.ground && palette_.chrome == next.chrome &&
      palette_.page == next.page && palette_.raised == next.raised &&
      palette_.line == next.line && palette_.radius == next.radius &&
      palette_.dark == next.dark;
  if (same_palette && GetBackground() &&
      (!space_glass_ || main_window_glass_synced_)) {
    return;
  }
  const bool color_pair_changed =
      palette_.ink != next.ink || palette_.ground != next.ground ||
      palette_.dark != next.dark || applied_space_glass_ != space_glass_;
  palette_ = next;
  applied_space_glass_ = space_glass_;

  const SkColor chrome = EffectiveChromeColor();
  SetBackground(views::CreateSolidBackground(
      space_glass_ ? SK_ColorTRANSPARENT : chrome));
  SyncBackdropAndWindowColor(chrome);
  if (web_view_) {
    web_view_->SetBackground(views::CreateSolidBackground(SK_ColorTRANSPARENT));
#if BUILDFLAG(IS_MAC)
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
    }
#endif
  }
  if (hover_overlay_) {
    hover_overlay_->ApplyPalette(palette_);
  }
  if (agent_overlay_) {
    agent_overlay_->SetDark(palette_.dark);
  }
  if (library_view_) {
    library_view_->RefreshPalette();
  }
  if (views::View *p = parent()) {
    p->SetBackground(views::CreateSolidBackground(chrome));
    p->SchedulePaint();
  }
  if (views::Widget *w = GetWidget()) {
    if (color_pair_changed) {
      base::AutoReset<bool> theme_guard(&refreshing_widget_theme_, true);
      w->ThemeChanged();
    }
    if (contents_bg_sync_cb_) {
      contents_bg_sync_cb_.Run();
    }
    if (views::View *root = w->GetRootView()) {
      root->SchedulePaint();
    }
  }
  SchedulePaint();
}

void AssSidebarView::SyncWebChromeMode(bool force) {
  const ChromeMode effective_mode =
      (sidebar_w_ > 0.5f)
          ? ChromeMode::kSidebar
          : (bar_h_ > 0.5f
                 ? (horizontal_layout_ ? ChromeMode::kTop
                                       : ChromeMode::kCollapsed)
                 : GetChromeMode());
  if (resize_handle_) {
    const bool show_handle =
        effective_mode == ChromeMode::kSidebar && !IsModeAnimating();
    if (resize_handle_->GetVisible() != show_handle) {
      resize_handle_->SetVisible(show_handle);
    }
    ReorderChildView(resize_handle_, right_side_ ? 0 : 1);
  }
  if (!force && last_synced_web_mode_.has_value() &&
      *last_synced_web_mode_ == effective_mode) {
    return;
  }
  last_synced_web_mode_ = effective_mode;
  if (web_view_ && web_view_->GetWebContents()) {
    ass_webui::SetChromeModeOverride(
        web_view_->GetWebContents(),
        effective_mode == ChromeMode::kTop
            ? "top"
            : (effective_mode == ChromeMode::kCollapsed ? "collapsed"
                                                        : "sidebar"));
    ass_webui::NotifyChromeStateChanged(web_view_->GetWebContents());
  }
}

void AssSidebarView::SettleModeSpringsImmediate() {
  if (IsModeAnimating()) {
    ApplyCollapsedState(/*animate=*/false);
  }
}

void AssSidebarView::ApplyCollapsedState(bool animate) {
  bool content_fs = false;
#if BUILDFLAG(IS_MAC)
  content_fs = browser_ && fullscreen_utils::IsInContentFullscreen(browser_);
#endif
  SetVisible(!content_fs);
  SetID(content_fs ? 3 : (right_side_ ? 2 : 1));
  if (agent_overlay_) {
    agent_overlay_->SetSuppressed(content_fs);
  }
  if (!compact_hover_ || horizontal_layout_) {
    DismissHoverOverlayImmediate();
  }
  UpdateHoverMonitor();
  const bool rich =
      animate && !content_fs && gfx::Animation::ShouldRenderRichAnimation();

  const float target_sw = TargetSidebarW();
  const float target_bh = TargetBarH();
  if (!rich) {
    sidebar_w_ = target_sw;
    sidebar_vel_ = 0.0f;
    bar_h_ = target_bh;
    bar_vel_ = 0.0f;
    if (target_bh > 0.5f) {
      active_bar_full_h_ = target_bh;
    }
    spring_timer_.Stop();
  } else {
    if (target_bh > 0.5f && sidebar_w_ <= 0.5f) {
      active_bar_full_h_ = target_bh;
      if (bar_h_ <= 0.5f) {
        bar_h_ = 1.0f;
      }
    } else if (target_sw > 0.5f && bar_h_ <= 0.5f) {
      if (sidebar_w_ <= 0.5f) {
        sidebar_w_ = 1.0f;
      }
    }
    StartSpringIfNeeded();
  }
  SyncWebChromeMode(/*force=*/true);
  const SkColor chrome = EffectiveChromeColor();
  SyncBackdropAndWindowColor(chrome);
  if (views::View *p = parent()) {
    p->SetBackground(views::CreateSolidBackground(chrome));
  }
  PreferredSizeChanged();
  InvalidateLayout();
}

BEGIN_METADATA(AssSidebarView)
END_METADATA

} // namespace ass_sidebar
