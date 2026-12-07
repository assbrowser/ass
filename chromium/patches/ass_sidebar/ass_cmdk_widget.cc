// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_cmdk_widget.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/native_theme/native_theme.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_decoration.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

constexpr int kCardWidth = 640;
constexpr int kCardHeight = 468;
constexpr int kMruCardWidth = 580;
constexpr int kMruCardHeight = 368;

std::unordered_map<BrowserWindowInterface *,
                   std::unique_ptr<AssCommandBarWidget>> &
ActiveCommandBars() {
  static base::NoDestructor<std::unordered_map<
      BrowserWindowInterface *, std::unique_ptr<AssCommandBarWidget>>>
      widgets;
  return *widgets;
}

} // namespace

class AssCommandBarWidget::CmdkScrimView : public views::View {
public:
  CmdkScrimView(AssCommandBarWidget *owner, views::View *root_anchor,
                views::View *content_anchor, SkColor scrim_color,
                float card_radius, bool dark, bool is_mru)
      : owner_(owner), root_anchor_(root_anchor),
        content_anchor_(content_anchor), scrim_color_(scrim_color),
        card_radius_(card_radius), dark_(dark), is_mru_(is_mru) {}

  void ClearContentAnchor() { content_anchor_ = nullptr; }

  void Detach() {
    owner_ = nullptr;
    root_anchor_ = nullptr;
    content_anchor_ = nullptr;
  }

  void OnPaint(gfx::Canvas *canvas) override {
    canvas->Save();
    if (!children().empty()) {
      const gfx::Rect cb = children().front()->bounds();
      if (!cb.IsEmpty()) {
        SkRRect rrect = SkRRect::MakeRectXY(
            SkRect::MakeXYWH(cb.x(), cb.y(), cb.width(), cb.height()),
            card_radius_, card_radius_);
        canvas->sk_canvas()->clipRRect(rrect, SkClipOp::kDifference, true);
      }
    }
    canvas->DrawColor(scrim_color_);
    canvas->Restore();
  }

  bool OnMousePressed(const ui::MouseEvent &event) override {
    if (!children().empty()) {
      if (children().front()->bounds().Contains(event.location())) {
        return false;
      }
    }
    if (owner_) {
      owner_->PostDismiss();
    }
    return true;
  }

  void Layout(PassKey) override {
    if (children().empty()) {
      return;
    }
    views::View *card = children().front();
    int center_x = width() / 2;
    if (content_anchor_ && content_anchor_->parent() && root_anchor_ &&
        !content_anchor_->bounds().IsEmpty()) {
      gfx::Point origin(content_anchor_->x(), 0);
      views::View::ConvertPointToScreen(content_anchor_->parent(), &origin);
      gfx::Point root_origin(0, 0);
      views::View::ConvertPointToScreen(root_anchor_, &root_origin);
      const int content_x = origin.x() - root_origin.x();
      center_x = content_x + content_anchor_->width() / 2;
    }
    const int max_w = is_mru_ ? kMruCardWidth : kCardWidth;
    const int max_h = is_mru_ ? kMruCardHeight : kCardHeight;
    const int avail_w = std::max(340, width() - 48);
    const int card_w = std::min(max_w, avail_w);
    const int avail_h = std::max(240, height() - 96);
    const int card_h = std::min(max_h, avail_h);
    const int card_x = std::clamp(center_x - card_w / 2, 24,
                                  std::max(24, width() - card_w - 24));
    const int card_y = is_mru_
                           ? std::max(40, (height() - card_h) / 2)
                           : std::min(std::max(72, height() / 6),
                                      std::max(40, height() - card_h - 40));
    card->SetBounds(card_x, card_y, card_w, card_h);
#if BUILDFLAG(IS_MAC)
    if (views::Widget *w = GetWidget()) {
      InstallMacLiquidGlass(w->GetNativeWindow(), card->bounds(), card_radius_,
                            dark_);
    }
#endif
  }

private:
  raw_ptr<AssCommandBarWidget> owner_;
  raw_ptr<views::View> root_anchor_;
  raw_ptr<views::View> content_anchor_;
  SkColor scrim_color_;
  float card_radius_;
  bool dark_;
  bool is_mru_;
};

void AssCommandBarWidget::ShowForBrowser(BrowserWindowInterface *browser,
                                         views::View *anchor_view,
                                         views::View *content_anchor_view,
                                         const std::string &mode,
                                         bool prefill_url) {
  if (!browser || !anchor_view) {
    return;
  }
  ActiveCommandBars().erase(browser);
  ActiveCommandBars()[browser] = std::make_unique<AssCommandBarWidget>(
      browser, anchor_view, content_anchor_view, mode, prefill_url);
}

bool AssCommandBarWidget::StepMruForBrowser(BrowserWindowInterface *browser,
                                            bool backward) {
  auto it = ActiveCommandBars().find(browser);
  if (it == ActiveCommandBars().end() || !it->second || !it->second->is_mru_) {
    return false;
  }
  it->second->StepMru(backward);
  return true;
}

void AssCommandBarWidget::CloseForBrowser(BrowserWindowInterface *browser) {
  if (browser) {
    ActiveCommandBars().erase(browser);
  }
}

bool AssCommandBarWidget::IsOpenForBrowser(BrowserWindowInterface *browser) {
  return browser && ActiveCommandBars().contains(browser);
}

bool AssCommandBarWidget::IsMruOpenForBrowser(BrowserWindowInterface *browser) {
  auto it = ActiveCommandBars().find(browser);
  return it != ActiveCommandBars().end() && it->second && it->second->is_mru_;
}

AssCommandBarWidget::AssCommandBarWidget(BrowserWindowInterface *browser,
                                         views::View *anchor_view,
                                         views::View *content_anchor_view,
                                         const std::string &mode,
                                         bool prefill_url)
    : browser_(browser), anchor_view_(anchor_view),
      content_anchor_view_(content_anchor_view),
      is_mru_(mode == "mru" || mode == "mru_next" || mode == "mru_prev") {
  anchor_observation_.Observe(anchor_view_);
  if (content_anchor_view_ && content_anchor_view_ != anchor_view_) {
    content_anchor_observation_.Observe(content_anchor_view_);
  }
  InitWidget(mode, prefill_url);
}

AssCommandBarWidget::~AssCommandBarWidget() {
  closing_ = true;
#if BUILDFLAG(IS_MAC)
  if (is_mru_) {
    RemoveMruCtrlReleaseMonitor();
  }
#endif
  reveal_helper_.Reset();
  anchor_observation_.Reset();
  content_anchor_observation_.Reset();
  if (scrim_view_) {
    scrim_view_->Detach();
    scrim_view_ = nullptr;
  }
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  card_view_ = nullptr;
  anchor_view_ = nullptr;
  content_anchor_view_ = nullptr;
  Observe(nullptr);
  if (widget_) {
    if (views::FocusManager *fm = widget_->GetFocusManager()) {
      fm->UnregisterAccelerators(this);
    }
    widget_observation_.Reset();
    widget_->CloseNow();
    widget_.reset();
  }
}

void AssCommandBarWidget::InitWidget(const std::string &mode,
                                     bool prefill_url) {
  Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile || !anchor_view_ || !anchor_view_->GetWidget()) {
    return;
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.parent = anchor_view_->GetWidget()->GetNativeView();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  params.bounds = anchor_view_->GetBoundsInScreen();
  widget_->Init(std::move(params));
  widget_observation_.Observe(widget_.get());

  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const SidebarPalette palette = SidebarPalette::Neutral(
      profile->GetPrefs(), system_dark, profile->IsOffTheRecord());

  const float cmdk_r = static_cast<float>(std::max(14, palette.radius + 4));
  SkColor scrim_color = SkColorSetA(palette.ground, 96);
  auto root =
      std::make_unique<CmdkScrimView>(this, anchor_view_, content_anchor_view_,
                                      scrim_color, cmdk_r, palette.dark, is_mru_);

  auto card = std::make_unique<views::View>();
  card->SetPaintToLayer();
  card->layer()->SetFillsBoundsOpaquely(false);
  card->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(cmdk_r));
  card->layer()->SetIsFastRoundedCorner(true);
#if BUILDFLAG(IS_MAC)
  card->SetBackground(views::CreateRoundedRectBackground(
      SkColorSetA(palette.raised, palette.dark ? 28 : 44), cmdk_r));
#else
  card->SetBackground(
      views::CreateRoundedRectBackground(palette.raised, cmdk_r));
  card->SetBorder(views::CreateRoundedRectBorder(1, cmdk_r, palette.line));
#endif
  card->SetLayoutManager(std::make_unique<views::FillLayout>());

  auto wv = std::make_unique<views::WebView>(profile);
  web_view_ = card->AddChildView(std::move(wv));
  card_view_ = root->AddChildView(std::move(card));
  card_shadow_ = std::make_unique<views::ViewDecoration>(card_view_);
  card_shadow_->SetShadow(/*elevation=*/16);
  card_shadow_->SetRoundedCornerRadius(static_cast<int>(cmdk_r));

  content::WebContents *wc = web_view_->GetWebContents();
  web_delegate_.set_focus_manager(widget_->GetFocusManager());
  wc->SetDelegate(&web_delegate_);
  AssChromeWebDelegate::LockZoom(wc);
  Observe(wc);
  ass_webui::AttachBrowserToChromeWebContents(wc, browser_);
  ass_webui::SetCommandBarCloseCallback(
      wc, base::BindRepeating(&AssCommandBarWidget::PostDismiss,
                              weak_factory_.GetWeakPtr()));

  std::string url;
  if (is_mru_) {
    url = std::string("chrome://ass-cmdk/?mode=mru&dir=") +
          (mode == "mru_prev" ? "prev" : "next");
  } else {
    url = "chrome://ass-cmdk/?mode=" +
          (mode == "new_tab" ? std::string("new_tab")
                             : std::string("navigate")) +
          "&prefill=" + (prefill_url ? "1" : "0");
  }
  web_view_->LoadInitialURL(GURL(url));
  ApplyTransparentBackground();

  scrim_view_ = widget_->SetContentsView(std::move(root));
  views::View *root_ptr = scrim_view_;
  if (web_view_->holder()) {
    const float inner_r = std::max(1.0f, cmdk_r - 1.0f);
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(inner_r));
  }
  SyncBoundsToAnchor();
  widget_->LayoutRootViewIfNecessary();
  RevealConfig reveal_cfg;
  reveal_cfg.instant_reveal = true;
  reveal_helper_.Prepare(root_ptr, anchor_view_->GetWidget(), reveal_cfg);

  if (views::FocusManager *fm = widget_->GetFocusManager()) {
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE),
                            ui::AcceleratorManager::kNormalPriority, this);
    if (is_mru_) {
      fm->RegisterAccelerator(
          ui::Accelerator(ui::VKEY_TAB, ui::EF_CONTROL_DOWN),
          ui::AcceleratorManager::kNormalPriority, this);
      fm->RegisterAccelerator(
          ui::Accelerator(ui::VKEY_TAB,
                          ui::EF_CONTROL_DOWN | ui::EF_SHIFT_DOWN),
          ui::AcceleratorManager::kNormalPriority, this);
    }
  }

#if BUILDFLAG(IS_MAC)
  if (is_mru_ && IsControlKeyPressedMac()) {
    InstallMruCtrlReleaseMonitor(base::BindRepeating(
        &AssCommandBarWidget::CommitMru, weak_factory_.GetWeakPtr()));
  }
#endif

  SyncBoundsToAnchor();
  widget_->Show();
  widget_->Activate();
  web_view_->RequestFocus();
  wc->Focus();
}

void AssCommandBarWidget::ApplyTransparentBackground() {
  if (!web_view_) {
    return;
  }
  if (content::WebContents *wc = web_view_->GetWebContents()) {
    AssChromeWebDelegate::LockZoom(wc);
    ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
  }
}

void AssCommandBarWidget::RenderViewReady() { ApplyTransparentBackground(); }

void AssCommandBarWidget::DidFinishNavigation(content::NavigationHandle *) {
  ApplyTransparentBackground();
}

void AssCommandBarWidget::DidFirstVisuallyNonEmptyPaint() {
  reveal_helper_.OnFirstVisualPaint();
}

void AssCommandBarWidget::SyncBoundsToAnchor() {
  if (!widget_ || !anchor_view_) {
    return;
  }
  const gfx::Rect bounds = anchor_view_->GetBoundsInScreen();
  if (!bounds.IsEmpty()) {
    widget_->SetBounds(bounds);
  }
}

void AssCommandBarWidget::PostDismiss() {
  if (closing_) {
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&AssCommandBarWidget::Dismiss,
                                weak_factory_.GetWeakPtr()));
}

void AssCommandBarWidget::Dismiss() {
  if (closing_) {
    return;
  }
  closing_ = true;
  CloseForBrowser(browser_);
}

void AssCommandBarWidget::OnViewBoundsChanged(views::View *) {
  SyncBoundsToAnchor();
}

void AssCommandBarWidget::OnViewIsDeleting(views::View *observed_view) {
  if (observed_view == content_anchor_view_) {
    content_anchor_observation_.Reset();
    content_anchor_view_ = nullptr;
    if (scrim_view_) {
      scrim_view_->ClearContentAnchor();
    }
    if (observed_view != anchor_view_) {
      return;
    }
  }
  anchor_observation_.Reset();
  content_anchor_observation_.Reset();
  anchor_view_ = nullptr;
  content_anchor_view_ = nullptr;
  if (scrim_view_) {
    scrim_view_->Detach();
    scrim_view_ = nullptr;
  }
  Dismiss();
}

void AssCommandBarWidget::OnWidgetDestroying(views::Widget *) {
  widget_observation_.Reset();
  anchor_observation_.Reset();
  content_anchor_observation_.Reset();
  reveal_helper_.Reset();
  if (scrim_view_) {
    scrim_view_->Detach();
    scrim_view_ = nullptr;
  }
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  card_view_ = nullptr;
  anchor_view_ = nullptr;
  content_anchor_view_ = nullptr;
  Observe(nullptr);
  if (!closing_) {
    PostDismiss();
  }
}

void AssCommandBarWidget::OnWidgetActivationChanged(views::Widget *,
                                                    bool active) {
  if (active) {
    activated_once_ = true;
    return;
  }
  if (activated_once_ && !closing_) {
    PostDismiss();
  }
}

bool AssCommandBarWidget::AcceleratorPressed(
    const ui::Accelerator &accelerator) {
  if (accelerator.key_code() == ui::VKEY_ESCAPE) {
    PostDismiss();
    return true;
  }
  if (is_mru_ && accelerator.key_code() == ui::VKEY_TAB &&
      accelerator.IsCtrlDown()) {
    StepMru(accelerator.IsShiftDown());
    return true;
  }
  return false;
}

void AssCommandBarWidget::StepMru(bool backward) {
  if (closing_ || !web_view_) {
    return;
  }
  ass_webui::NotifyMruStep(web_view_->GetWebContents(), backward);
}

void AssCommandBarWidget::CommitMru() {
  if (closing_ || !web_view_) {
    return;
  }
  ass_webui::NotifyMruCommit(web_view_->GetWebContents());
}

bool AssCommandBarWidget::CanHandleAccelerators() const {
  return !closing_ && widget_ != nullptr;
}

} // namespace ass_sidebar
