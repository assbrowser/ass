// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_zoom_hud_widget.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "components/zoom/page_zoom.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/native_theme/native_theme.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_decoration.h"
#include "ui/views/widget/widget.h"

namespace ass_sidebar {

namespace {

constexpr int kHudHeight = 36;
constexpr int kHudPadTop = 14;
constexpr int kHudPadX = 20;
constexpr int kHudPadBottom = 24;
constexpr int kHudInsetTop = 14;
constexpr int kHudInsetRight = 14;
constexpr int kAutoHideMs = 1900;
constexpr int kHoverExitHideMs = 700;

std::unordered_map<BrowserWindowInterface*, std::unique_ptr<AssZoomHudWidget>>&
ActiveZoomHuds() {
  static base::NoDestructor<std::unordered_map<
      BrowserWindowInterface*, std::unique_ptr<AssZoomHudWidget>>>
      widgets;
  return *widgets;
}

class ZoomHudRootView : public views::BoxLayoutView {
  METADATA_HEADER(ZoomHudRootView, views::BoxLayoutView)
 public:
  explicit ZoomHudRootView(AssZoomHudWidget* owner) : owner_(owner) {}

  void OnMouseEntered(const ui::MouseEvent&) override {
    if (owner_) {
      owner_->OnHoverChanged(true);
    }
  }
  void OnMouseExited(const ui::MouseEvent&) override {
    if (owner_) {
      owner_->OnHoverChanged(false);
    }
  }

 private:
  raw_ptr<AssZoomHudWidget> owner_;
};

class ZoomPillButton : public views::Button {
  METADATA_HEADER(ZoomPillButton, views::Button)
 public:
  ZoomPillButton(PressedCallback callback,
                 std::u16string text,
                 std::u16string tooltip,
                 SkColor ink,
                 SkColor hover_bg,
                 SkColor press_bg,
                 bool is_reset)
      : views::Button(std::move(callback)),
        text_(std::move(text)),
        ink_(ink),
        hover_bg_(hover_bg),
        press_bg_(press_bg),
        is_reset_(is_reset) {
    SetTooltipText(tooltip);
    SetFocusBehavior(views::View::FocusBehavior::NEVER);
    SetPreferredSize(is_reset_ ? gfx::Size(48, 24) : gfx::Size(26, 26));
  }

  void PaintButtonContents(gfx::Canvas* canvas) override {
    const gfx::RectF rect(GetLocalBounds());
    const float r = rect.height() * 0.5f;
    if (GetState() == STATE_HOVERED || GetState() == STATE_PRESSED) {
      cc::PaintFlags bg;
      bg.setAntiAlias(true);
      bg.setColor(GetState() == STATE_PRESSED ? press_bg_ : hover_bg_);
      canvas->DrawRoundRect(rect, r, bg);
    }
    gfx::FontList font =
        gfx::FontList().DeriveWithSizeDelta(is_reset_ ? -1 : 2);
    if (is_reset_) {
      font = font.DeriveWithWeight(gfx::Font::Weight::MEDIUM);
    }
    canvas->DrawStringRectWithFlags(
        text_, font, ink_, GetLocalBounds(),
        gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  }

 private:
  std::u16string text_;
  SkColor ink_;
  SkColor hover_bg_;
  SkColor press_bg_;
  bool is_reset_;
};

BEGIN_METADATA(ZoomHudRootView)
END_METADATA

BEGIN_METADATA(ZoomPillButton)
END_METADATA

}  // namespace

// static
void AssZoomHudWidget::ShowForBrowser(BrowserWindowInterface* browser,
                                      views::View* content_anchor,
                                      content::WebContents* contents) {
  if (!browser || !content_anchor || !contents) {
    return;
  }
  auto& map = ActiveZoomHuds();
  if (auto it = map.find(browser);
      it != map.end() && it->second && !it->second->closing_) {
    it->second->UpdateForContents(contents);
    return;
  }
  map.erase(browser);
  map[browser] =
      std::make_unique<AssZoomHudWidget>(browser, content_anchor, contents);
}

// static
void AssZoomHudWidget::CloseForBrowser(BrowserWindowInterface* browser) {
  if (browser) {
    ActiveZoomHuds().erase(browser);
  }
}

AssZoomHudWidget::AssZoomHudWidget(BrowserWindowInterface* browser,
                                   views::View* content_anchor,
                                   content::WebContents* contents)
    : browser_(browser),
      content_anchor_(content_anchor),
      contents_(contents) {
  anchor_observation_.Observe(content_anchor_);
  Observe(contents_);
  InitWidget();
}

AssZoomHudWidget::~AssZoomHudWidget() {
  closing_ = true;
  hide_timer_.Stop();
  anchor_observation_.Reset();
  Observe(nullptr);
  card_shadow_.reset();
  pill_view_ = nullptr;
  percent_label_ = nullptr;
  reset_btn_ = nullptr;
  if (widget_) {
    widget_observation_.Reset();
    widget_->CloseNow();
    widget_.reset();
  }
}

void AssZoomHudWidget::InitWidget() {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile || !content_anchor_ || !content_anchor_->GetWidget()) {
    return;
  }

  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const SidebarPalette palette = SidebarPalette::Neutral(
      profile->GetPrefs(), system_dark, profile->IsOffTheRecord());
  dark_ = palette.dark;

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.parent = content_anchor_->GetWidget()->GetNativeView();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  widget_->Init(std::move(params));
  widget_observation_.Observe(widget_.get());

  auto outer = std::make_unique<views::View>();
  outer->SetLayoutManager(std::make_unique<views::FillLayout>());
  outer->SetBorder(views::CreateEmptyBorder(
      gfx::Insets::TLBR(kHudPadTop, kHudPadX, kHudPadBottom, kHudPadX)));

  auto root = std::make_unique<ZoomHudRootView>(this);
  root->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  root->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  root->SetBetweenChildSpacing(4);
  root->SetInsideBorderInsets(gfx::Insets::VH(4, 10));
  root->SetPaintToLayer();
  root->layer()->SetFillsBoundsOpaquely(false);
  const float radius = static_cast<float>(kHudHeight) * 0.5f;
  root->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(radius));
  root->layer()->SetIsFastRoundedCorner(true);
#if BUILDFLAG(IS_MAC)
  root->SetBackground(views::CreateRoundedRectBackground(
      SkColorSetA(palette.raised, dark_ ? 18 : 30), radius));
#else
  root->SetBackground(
      views::CreateRoundedRectBackground(palette.raised, radius));
  root->SetBorder(views::CreateRoundedRectBorder(1, radius, palette.line));
#endif

  const SkColor ink = palette.ink;
  const SkColor hover_bg = SkColorSetA(ink, dark_ ? 28 : 20);
  const SkColor press_bg = SkColorSetA(ink, dark_ ? 44 : 32);

  auto label = std::make_unique<views::Label>(u"100%");
  label->SetEnabledColor(ink);
  label->SetAutoColorReadabilityEnabled(false);
  label->SetHorizontalAlignment(gfx::ALIGN_CENTER);
  label->SetFontList(
      gfx::FontList().DeriveWithWeight(gfx::Font::Weight::SEMIBOLD));
  label->SetPreferredSize(gfx::Size(44, 24));
  percent_label_ = root->AddChildView(std::move(label));

  root->AddChildView(std::make_unique<ZoomPillButton>(
      base::BindRepeating(&AssZoomHudWidget::ZoomOut,
                          weak_factory_.GetWeakPtr()),
      u"\u2212", u"Zoom Out (\u2318-)", ink, hover_bg, press_bg,
      /*is_reset=*/false));

  root->AddChildView(std::make_unique<ZoomPillButton>(
      base::BindRepeating(&AssZoomHudWidget::ZoomIn,
                          weak_factory_.GetWeakPtr()),
      u"+", u"Zoom In (\u2318+)", ink, hover_bg, press_bg,
      /*is_reset=*/false));

  auto reset = std::make_unique<ZoomPillButton>(
      base::BindRepeating(&AssZoomHudWidget::ZoomReset,
                          weak_factory_.GetWeakPtr()),
      u"Reset", u"Actual Size (\u23180)", palette.muted, hover_bg, press_bg,
      /*is_reset=*/true);
  reset_btn_ = root->AddChildView(std::move(reset));

  pill_view_ = outer->AddChildView(std::move(root));
  card_shadow_ = std::make_unique<views::ViewDecoration>(pill_view_);
  card_shadow_->SetShadow(/*elevation=*/3);
  card_shadow_->SetRoundedCornerRadius(kHudHeight / 2);
  widget_->SetContentsView(std::move(outer));
  RefreshZoomLabel();
  SyncBounds();
#if BUILDFLAG(IS_MAC)
  SetWindowAlphaMac(widget_->GetNativeWindow(), 0.0f, 0);
  widget_->ShowInactive();
  SetWindowAlphaMac(widget_->GetNativeWindow(), 1.0f, 130);
#else
  widget_->ShowInactive();
#endif
  ScheduleAutoHide(kAutoHideMs);
}

void AssZoomHudWidget::UpdateForContents(content::WebContents* contents) {
  if (closing_ || !widget_) {
    return;
  }
  contents_ = contents;
  Observe(contents_);
  RefreshZoomLabel();
  SyncBounds();
  if (!widget_->IsVisible()) {
    widget_->ShowInactive();
  }
  ScheduleAutoHide(kAutoHideMs);
}

void AssZoomHudWidget::RefreshZoomLabel() {
  if (!percent_label_ || !contents_) {
    return;
  }
  int pct = 100;
  if (auto* zc = zoom::ZoomController::FromWebContents(contents_)) {
    pct = zc->GetZoomPercent();
  }
  percent_label_->SetText(base::ASCIIToUTF16(base::StringPrintf("%d%%", pct)));
  if (reset_btn_) {
    reset_btn_->SetVisible(pct != 100);
  }
}

void AssZoomHudWidget::SyncBounds() {
  if (closing_ || !widget_ || !content_anchor_) {
    return;
  }
  const gfx::Rect anchor_rect = content_anchor_->GetBoundsInScreen();
  if (anchor_rect.IsEmpty()) {
    return;
  }
  const int w =
      pill_view_ ? std::max(120, pill_view_->GetPreferredSize({}).width())
                 : 168;
  const int x = std::max(anchor_rect.x() + 12,
                         anchor_rect.right() - w - kHudInsetRight);
  const int y = anchor_rect.y() + kHudInsetTop;
  widget_->SetBounds(gfx::Rect(x - kHudPadX, y - kHudPadTop,
                               w + kHudPadX * 2,
                               kHudHeight + kHudPadTop + kHudPadBottom));
  widget_->LayoutRootViewIfNecessary();
#if BUILDFLAG(IS_MAC)
  InstallMacLiquidGlass(widget_->GetNativeWindow(),
                        gfx::Rect(kHudPadX, kHudPadTop, w, kHudHeight),
                        static_cast<float>(kHudHeight) * 0.5f, dark_);
#endif
}

void AssZoomHudWidget::OnHoverChanged(bool hovered) {
  hovered_ = hovered;
  if (hovered_) {
    hide_timer_.Stop();
  } else {
    ScheduleAutoHide(kHoverExitHideMs);
  }
}

void AssZoomHudWidget::ScheduleAutoHide(int delay_ms) {
  hide_timer_.Stop();
  if (hovered_) {
    return;
  }
  hide_timer_.Start(FROM_HERE, base::Milliseconds(delay_ms),
                    base::BindOnce(&AssZoomHudWidget::PostDismiss,
                                   weak_factory_.GetWeakPtr()));
}

void AssZoomHudWidget::ZoomOut() {
  if (contents_) {
    zoom::PageZoom::Zoom(contents_, content::PAGE_ZOOM_OUT);
    RefreshZoomLabel();
    SyncBounds();
    ScheduleAutoHide(kAutoHideMs);
  }
}

void AssZoomHudWidget::ZoomIn() {
  if (contents_) {
    zoom::PageZoom::Zoom(contents_, content::PAGE_ZOOM_IN);
    RefreshZoomLabel();
    SyncBounds();
    ScheduleAutoHide(kAutoHideMs);
  }
}

void AssZoomHudWidget::ZoomReset() {
  if (contents_) {
    zoom::PageZoom::Zoom(contents_, content::PAGE_ZOOM_RESET);
    RefreshZoomLabel();
    SyncBounds();
    ScheduleAutoHide(kAutoHideMs);
  }
}

void AssZoomHudWidget::WebContentsDestroyed() {
  contents_ = nullptr;
  PostDismiss();
}

void AssZoomHudWidget::OnViewBoundsChanged(views::View*) { SyncBounds(); }

void AssZoomHudWidget::OnViewIsDeleting(views::View*) {
  anchor_observation_.Reset();
  content_anchor_ = nullptr;
  PostDismiss();
}

void AssZoomHudWidget::OnWidgetDestroying(views::Widget*) {
  widget_observation_.Reset();
  card_shadow_.reset();
  pill_view_ = nullptr;
  percent_label_ = nullptr;
  reset_btn_ = nullptr;
  if (!closing_) {
    PostDismiss();
  }
}

void AssZoomHudWidget::PostDismiss() {
  if (closing_) {
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssZoomHudWidget::Dismiss, weak_factory_.GetWeakPtr()));
}

void AssZoomHudWidget::Dismiss() {
  if (closing_) {
    return;
  }
  closing_ = true;
  CloseForBrowser(browser_);
}

}  // namespace ass_sidebar
