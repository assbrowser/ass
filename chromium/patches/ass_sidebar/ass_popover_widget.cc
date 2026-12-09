// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_popover_widget.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/memory/ptr_util.h"
#include "base/no_destructor.h"
#include "base/strings/escape.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_webui/ass_chrome_handler.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "content/public/browser/web_contents.h"
#include "ui/compositor/layer.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/native_theme/native_theme.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_decoration.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

constexpr int kPopoverPadTop = 20;
constexpr int kPopoverPadX = 26;
constexpr int kPopoverPadBottom = 34;

gfx::Rect ExpandPopoverWindowBounds(const gfx::Rect &card_bounds) {
  return gfx::Rect(card_bounds.x() - kPopoverPadX,
                   card_bounds.y() - kPopoverPadTop,
                   card_bounds.width() + kPopoverPadX * 2,
                   card_bounds.height() + kPopoverPadTop + kPopoverPadBottom);
}

std::unordered_map<BrowserWindowInterface *,
                   std::unique_ptr<AssPopoverWidget>> &
ActivePopovers() {
  static base::NoDestructor<std::unordered_map<
      BrowserWindowInterface *, std::unique_ptr<AssPopoverWidget>>>
      widgets;
  return *widgets;
}

struct LastBlurDismiss {
  uintptr_t browser_addr = 0;
  std::string kind;
  std::string param;
  base::TimeTicks at;
};

LastBlurDismiss &RecentBlurDismiss() {
  static base::NoDestructor<LastBlurDismiss> last;
  return *last;
}

bool IsInvisibleTestWindowMode() {
  const char *env_val = std::getenv("ASS_TEST_WINDOW");
  return env_val && std::string_view(env_val) == "invisible";
}

} // namespace

void AssPopoverWidget::ShowForBrowser(
    BrowserWindowInterface *browser, views::View *window_anchor,
    const gfx::Point &anchor_screen_pt, bool sidebar_is_right,
    const std::string &kind, const std::string &param, bool from_top_bar) {
  if (!browser || !window_anchor) {
    return;
  }
  auto &map = ActivePopovers();
  if (auto it = map.find(browser);
      it != map.end() && it->second && !it->second->closing_ &&
      it->second->kind_ == "space-new" && kind == "space-new") {
    if (it->second->widget_ && !IsInvisibleTestWindowMode()) {
      it->second->widget_->Activate();
    }
    return;
  }
  LastBlurDismiss &recent = RecentBlurDismiss();
  const uintptr_t addr = reinterpret_cast<uintptr_t>(browser);
  if (recent.browser_addr == addr && recent.kind == kind &&
      recent.param == param &&
      (base::TimeTicks::Now() - recent.at) < base::Milliseconds(250)) {
    recent = LastBlurDismiss{};
    return;
  }
  recent = LastBlurDismiss{};
  map.erase(browser);
  map[browser] = std::make_unique<AssPopoverWidget>(
      browser, window_anchor, anchor_screen_pt, sidebar_is_right, kind, param,
      from_top_bar);
}

void AssPopoverWidget::CloseForBrowser(BrowserWindowInterface *browser) {
  if (browser) {
    ActivePopovers().erase(browser);
  }
}

bool AssPopoverWidget::IsOpenForBrowser(BrowserWindowInterface *browser) {
  return browser && ActivePopovers().contains(browser);
}

AssPopoverWidget::AssPopoverWidget(BrowserWindowInterface *browser,
                                   views::View *window_anchor,
                                   const gfx::Point &anchor_screen_pt,
                                   bool sidebar_is_right,
                                   const std::string &kind,
                                   const std::string &param, bool from_top_bar)
    : browser_(browser), window_anchor_(window_anchor),
      from_top_bar_(from_top_bar) {
  anchor_observation_.Observe(window_anchor_);
  InitWidget(anchor_screen_pt, sidebar_is_right, kind, param);
}

AssPopoverWidget::AssPopoverWidget(AssPopoverWidget *parent_popover,
                                   BrowserWindowInterface *browser,
                                   views::View *window_anchor,
                                   const gfx::Point &anchor_screen_pt,
                                   bool sidebar_is_right,
                                   const std::string &kind,
                                   const std::string &param, bool from_top_bar)
    : browser_(browser), window_anchor_(window_anchor),
      parent_popover_(parent_popover), from_top_bar_(from_top_bar),
      is_child_menu_(true) {
  if (window_anchor_) {
    anchor_observation_.Observe(window_anchor_);
  }
  InitWidget(anchor_screen_pt, sidebar_is_right, kind, param);
}

AssPopoverWidget::~AssPopoverWidget() {
  closing_ = true;
  parent_popover_ = nullptr;
  child_menu_.reset();
  if (kind_ == "space-new" && browser_ && browser_->GetProfile() &&
      browser_->GetProfile()->GetPrefs() &&
      ass_webui::HasDraftSpace(browser_->GetProfile()->GetPrefs())) {
    ass_webui::CancelDraftSpace(browser_);
  }
  reveal_helper_.Reset();
  anchor_observation_.Reset();
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      ass_webui::SetPopoverSiteMenuCallback(wc, {});
      ass_webui::SetPopoverDismissAllCallback(wc, {});
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  Observe(nullptr);
  if (widget_) {
    if (views::FocusManager *fm = widget_->GetFocusManager()) {
      fm->UnregisterAccelerators(this);
    }
    widget_observation_.Reset();
    widget_->CloseNow();
    widget_.reset();
  }
  if (!is_child_menu_) {
    if (AssSidebarView *sidebar = AssSidebarView::FromBrowser(browser_)) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&AssSidebarView::OnBlockingOverlayClosed,
                         sidebar->GetWeakPtr()));
    }
  }
}

bool AssPopoverWidget::IsMenuOpen() const {
  return opening_child_menu_ || (child_menu_ && !child_menu_->closing_);
}

void AssPopoverWidget::OpenSiteMenu(int rel_x, int rel_y, bool can_clear_data,
                                    bool focus_first) {
  if (closing_ || is_child_menu_ || !browser_ || !window_anchor_ || !widget_) {
    return;
  }
  if (IsMenuOpen()) {
    child_menu_.reset();
    if (!IsInvisibleTestWindowMode() && widget_) {
      widget_->Activate();
    }
    return;
  }
  if (!child_menu_closed_from_parent_at_.is_null() &&
      (base::TimeTicks::Now() - child_menu_closed_from_parent_at_) <
          base::Milliseconds(250)) {
    child_menu_closed_from_parent_at_ = base::TimeTicks();
    return;
  }
  child_menu_closed_from_parent_at_ = base::TimeTicks();

  gfx::Point screen_pt;
  if (rel_x >= 0 && rel_y >= 0 && web_view_) {
    screen_pt = gfx::Point(rel_x, rel_y);
    views::View::ConvertPointToScreen(web_view_, &screen_pt);
  } else if (display::Screen *screen = display::Screen::Get()) {
    screen_pt = screen->GetCursorScreenPoint();
  } else {
    screen_pt = anchor_screen_pt_;
  }

  base::DictValue spec;
  base::ListValue items;
  auto add_item = [&](const char *label, const char *method, bool disabled,
                      base::DictValue payload) {
    base::DictValue item;
    item.Set("type", "item");
    item.Set("label", label);
    item.Set("method", method);
    if (disabled) {
      item.Set("disabled", true);
    }
    if (!payload.empty()) {
      item.Set("payload", std::move(payload));
    }
    items.Append(std::move(item));
  };
  auto add_sep = [&]() {
    base::DictValue sep;
    sep.Set("type", "sep");
    items.Append(std::move(sep));
  };

  add_item("Clear cookies and site data\xE2\x80\xA6",
           "ass.chrome.clearSiteData", !can_clear_data, base::DictValue());
  add_sep();
  add_item("Manage Extensions", "ass.chrome.openExtensions", false,
           base::DictValue());
  add_item("Add Extensions", "ass.chrome.openWebStore", false,
           base::DictValue());
  add_sep();
  base::DictValue settings_payload;
  settings_payload.Set("page", "settings");
  settings_payload.Set("query", "#privacy");
  add_item("All Site Settings", "ass.chrome.openPage", false,
           std::move(settings_payload));

  spec.Set("items", std::move(items));
  spec.Set("childMenu", true);
  if (focus_first) {
    spec.Set("focusFirst", true);
  }
  std::string spec_json;
  if (!base::JSONWriter::Write(spec, &spec_json)) {
    return;
  }

  base::AutoReset<bool> opening_guard(&opening_child_menu_, true);
  child_menu_ = base::WrapUnique(new AssPopoverWidget(
      this, browser_, window_anchor_, screen_pt, sidebar_is_right_, "menu",
      spec_json, from_top_bar_));
}

void AssPopoverWidget::DismissAll() {
  if (closing_) {
    return;
  }
  if (is_child_menu_) {
    dismiss_parent_ = true;
  } else {
    child_menu_.reset();
  }
  PostDismiss();
}

void AssPopoverWidget::OnChildMenuClosed(bool dismiss_parent,
                                           bool restore_parent_focus,
                                           bool was_blur,
                                           bool parent_was_active) {
  if (was_blur && parent_was_active) {
    child_menu_closed_from_parent_at_ = base::TimeTicks::Now();
  }
  child_menu_.reset();
  if (closing_) {
    return;
  }
  if (dismiss_parent || (was_blur && !parent_was_active)) {
    dismiss_from_blur_ = !dismiss_parent;
    PostDismiss();
    return;
  }
  if (restore_parent_focus && widget_ && !IsInvisibleTestWindowMode()) {
    widget_->Activate();
  }
}

gfx::Rect AssPopoverWidget::ComputeBoundsForSize(int width, int height) const {
  if (is_child_menu_) {
    gfx::Rect bounds_limit;
    if (display::Screen *screen = display::Screen::Get()) {
      bounds_limit =
          screen->GetDisplayNearestPoint(anchor_screen_pt_).work_area();
    }
    if (bounds_limit.IsEmpty() && window_anchor_) {
      bounds_limit = window_anchor_->GetBoundsInScreen();
    }
    if (bounds_limit.IsEmpty()) {
      return gfx::Rect(anchor_screen_pt_.x(), anchor_screen_pt_.y(), width,
                       height);
    }
    const int pop_w =
        std::min(width, std::max(180, bounds_limit.width() - 16));
    const int pop_h =
        std::min(height, std::max(80, bounds_limit.height() - 16));
    int x = anchor_screen_pt_.x();
    int y = anchor_screen_pt_.y();
    if (x + pop_w > bounds_limit.right() - 8) {
      x = anchor_screen_pt_.x() - pop_w;
    }
    if (y + pop_h > bounds_limit.bottom() - 8) {
      y = anchor_screen_pt_.y() - pop_h;
    }
    x = std::clamp(
        x, bounds_limit.x() + 8,
        std::max(bounds_limit.x() + 8, bounds_limit.right() - pop_w - 8));
    y = std::clamp(
        y, bounds_limit.y() + 8,
        std::max(bounds_limit.y() + 8, bounds_limit.bottom() - pop_h - 8));
    return gfx::Rect(x, y, pop_w, pop_h);
  }
  if (!window_anchor_) {
    return gfx::Rect(anchor_screen_pt_.x(), anchor_screen_pt_.y(), width,
                     height);
  }
  const gfx::Rect win_bounds = window_anchor_->GetBoundsInScreen();
  const int pop_w = std::min(width, std::max(220, win_bounds.width() - 32));
  const int pop_h = std::min(height, std::max(120, win_bounds.height() - 48));

  int x = anchor_screen_pt_.x();
  int y = anchor_screen_pt_.y();
  if (kind_ == "bookmark") {
    x = anchor_screen_pt_.x() - pop_w;
    y = anchor_screen_pt_.y();
    x = std::clamp(
        x, win_bounds.x() + 14,
        std::max(win_bounds.x() + 14, win_bounds.right() - pop_w - 14));
    y = std::clamp(
        y, win_bounds.y() + 14,
        std::max(win_bounds.y() + 14, win_bounds.bottom() - pop_h - 14));
  } else if (is_menu_) {
    if (x + pop_w > win_bounds.right() - 12) {
      x = anchor_screen_pt_.x() - pop_w;
    }
    if (y + pop_h > win_bounds.bottom() - 12) {
      y = anchor_screen_pt_.y() - pop_h;
    }
    x = std::clamp(
        x, win_bounds.x() + 8,
        std::max(win_bounds.x() + 8, win_bounds.right() - pop_w - 8));
    y = std::clamp(
        y, win_bounds.y() + 8,
        std::max(win_bounds.y() + 8, win_bounds.bottom() - pop_h - 8));
  } else if (from_top_bar_) {
    // Top bar (or collapsed strip) anchor: drop below the bar and align inside
    // window bounds (right-aligning when triggered from Top Bar Spaces
    // cluster).
    const bool prefer_right =
        anchor_screen_pt_.x() - win_bounds.x() > win_bounds.width() / 2;
    x = prefer_right ? (anchor_screen_pt_.x() - pop_w)
                     : (anchor_screen_pt_.x() - 32);
    y = anchor_screen_pt_.y();
    x = std::clamp(
        x, win_bounds.x() + 14,
        std::max(win_bounds.x() + 14, win_bounds.right() - pop_w - 14));
    y = std::clamp(
        y, win_bounds.y() + 44,
        std::max(win_bounds.y() + 44, win_bounds.bottom() - pop_h - 14));
  } else {
    x = sidebar_is_right_ ? (anchor_screen_pt_.x() - pop_w - 8)
                          : (anchor_screen_pt_.x() + 8);
    y = anchor_screen_pt_.y() - 16;
    x = std::clamp(
        x, win_bounds.x() + 16,
        std::max(win_bounds.x() + 16, win_bounds.right() - pop_w - 16));
    y = std::clamp(
        y, win_bounds.y() + 44,
        std::max(win_bounds.y() + 44, win_bounds.bottom() - pop_h - 16));
  }
  return gfx::Rect(x, y, pop_w, pop_h);
}

void AssPopoverWidget::ResizeTo(int width, int height) {
  if (closing_ || !widget_) {
    return;
  }
  const gfx::Rect card_bounds = ComputeBoundsForSize(width, height);
  widget_->SetBounds(ExpandPopoverWindowBounds(card_bounds));
  widget_->LayoutRootViewIfNecessary();
#if BUILDFLAG(IS_MAC)
  Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const SidebarPalette palette = SidebarPalette::Neutral(
      profile ? profile->GetPrefs() : nullptr, system_dark,
      profile && profile->IsOffTheRecord());
  const float r =
      static_cast<float>(is_menu_ ? std::max(11, palette.radius + 1)
                                  : std::max(14, palette.radius + 4));
  InstallMacLiquidGlass(
      widget_->GetNativeWindow(),
      gfx::Rect(kPopoverPadX, kPopoverPadTop, card_bounds.width(),
                card_bounds.height()),
      r, palette.dark);
#endif
}

void AssPopoverWidget::InitWidget(const gfx::Point &anchor_screen_pt,
                                  bool sidebar_is_right,
                                  const std::string &kind,
                                  const std::string &param) {
  Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile || !window_anchor_ || !window_anchor_->GetWidget()) {
    return;
  }

  anchor_screen_pt_ = anchor_screen_pt;
  sidebar_is_right_ = sidebar_is_right;
  is_menu_ = (kind == "menu");
  kind_ = kind;
  param_ = param;

  int pop_w = 376;
  int pop_h = 560;
  if (kind == "site") {
    pop_w = 328;
    pop_h = 440;
  } else if (kind == "bookmark") {
    pop_w = 336;
    pop_h = 282;
  } else if (kind == "ram") {
    pop_w = 324;
    pop_h = 360;
  } else if (kind == "menu") {
    pop_w = 228;
    pop_h = is_child_menu_ ? 140 : 280;
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.parent =
      (is_child_menu_ && parent_popover_ && parent_popover_->widget_)
          ? parent_popover_->widget_->GetNativeView()
          : window_anchor_->GetWidget()->GetNativeView();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  const gfx::Rect init_card = ComputeBoundsForSize(pop_w, pop_h);
  params.bounds = ExpandPopoverWindowBounds(init_card);
  widget_->Init(std::move(params));
  widget_observation_.Observe(widget_.get());

  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const SidebarPalette palette = SidebarPalette::Neutral(
      profile->GetPrefs(), system_dark, profile->IsOffTheRecord());

  auto outer = std::make_unique<views::View>();
  outer->SetLayoutManager(std::make_unique<views::FillLayout>());
  outer->SetBorder(views::CreateEmptyBorder(gfx::Insets::TLBR(
      kPopoverPadTop, kPopoverPadX, kPopoverPadBottom, kPopoverPadX)));

  auto card = std::make_unique<views::View>();
  card->SetLayoutManager(std::make_unique<views::FillLayout>());
  card->SetPaintToLayer();
  card->layer()->SetFillsBoundsOpaquely(false);
  const float r =
      static_cast<float>(is_menu_ ? std::max(11, palette.radius + 1)
                                  : std::max(14, palette.radius + 4));
  card->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(r));
  card->layer()->SetIsFastRoundedCorner(true);
#if BUILDFLAG(IS_MAC)
  // Native NSGlassEffectView (macOS 26+) / NSVisualEffectView provides Liquid
  // Glass & specular rim; keep a light veil so WebUI text stays crisp over any
  // webpage content.
  card->SetBackground(views::CreateRoundedRectBackground(
      SkColorSetA(palette.raised, palette.dark ? 20 : 34), r));
#else
  card->SetBackground(views::CreateRoundedRectBackground(palette.raised, r));
  card->SetBorder(views::CreateRoundedRectBorder(1, r, palette.line));
#endif

  auto wv = std::make_unique<views::WebView>(profile);
  if (wv->holder()) {
    const float inner_r = std::max(1.0f, r - 1.0f);
    wv->holder()->SetNativeViewCornerRadii(gfx::RoundedCornersF(inner_r));
  }
  web_view_ = card->AddChildView(std::move(wv));
  views::View *card_ptr = outer->AddChildView(std::move(card));
  card_shadow_ = std::make_unique<views::ViewDecoration>(card_ptr);
  card_shadow_->SetShadow(/*elevation=*/3);
  card_shadow_->SetRoundedCornerRadius(static_cast<int>(r));

  content::WebContents *wc = web_view_->GetWebContents();
  web_delegate_.set_focus_manager(widget_->GetFocusManager());
  wc->SetDelegate(&web_delegate_);
  AssChromeWebDelegate::LockZoom(wc);
  Observe(wc);
  ass_webui::AttachBrowserToChromeWebContents(wc, browser_);
  ass_webui::SetPopoverCloseCallback(
      wc, base::BindRepeating(&AssPopoverWidget::PostDismiss,
                              weak_factory_.GetWeakPtr()));
  ass_webui::SetPopoverResizeCallback(
      wc, base::BindRepeating(&AssPopoverWidget::ResizeTo,
                              weak_factory_.GetWeakPtr()));
  if (kind == "site" && !is_child_menu_) {
    ass_webui::SetPopoverSiteMenuCallback(
        wc, base::BindRepeating(&AssPopoverWidget::OpenSiteMenu,
                                weak_factory_.GetWeakPtr()));
  }
  if (is_child_menu_) {
    ass_webui::SetPopoverDismissAllCallback(
        wc, base::BindRepeating(&AssPopoverWidget::DismissAll,
                                weak_factory_.GetWeakPtr()));
  }

  views::View *root_ptr = widget_->SetContentsView(std::move(outer));
  if (web_view_->holder()) {
    const float inner_r = std::max(1.0f, r - 1.0f);
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(inner_r));
  }
  widget_->LayoutRootViewIfNecessary();
#if BUILDFLAG(IS_MAC)
  InstallMacLiquidGlass(
      widget_->GetNativeWindow(),
      gfx::Rect(kPopoverPadX, kPopoverPadTop, init_card.width(),
                init_card.height()),
      r, palette.dark);
#endif
  RevealConfig reveal_cfg;
  reveal_cfg.duration = base::Milliseconds(is_child_menu_ ? 120 : 150);
  views::Widget *lock_parent =
      (is_child_menu_ && parent_popover_ && parent_popover_->widget_)
          ? parent_popover_->widget_.get()
          : window_anchor_->GetWidget();
  reveal_helper_.Prepare(root_ptr, lock_parent, reveal_cfg);

  std::string clean_param = param;
  std::string focus_param;
  if (const size_t sep = param.find("|focus="); sep != std::string::npos) {
    clean_param = param.substr(0, sep);
    focus_param = param.substr(sep + 7);
  }
  std::string url = "chrome://ass-popover/?kind=" +
                    base::EscapeQueryParamValue(kind, /*use_plus=*/false);
  if (!clean_param.empty()) {
    url += "&param=" +
           base::EscapeQueryParamValue(clean_param, /*use_plus=*/false);
  }
  if (!focus_param.empty()) {
    url += "&focus=" +
           base::EscapeQueryParamValue(focus_param, /*use_plus=*/false);
  }
  ApplyWebBackground();
  web_view_->LoadInitialURL(GURL(url));

  if (views::FocusManager *fm = widget_->GetFocusManager()) {
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE),
                            ui::AcceleratorManager::kNormalPriority, this);
  }

  shown_at_ = base::TimeTicks::Now();
  if (IsInvisibleTestWindowMode()) {
    widget_->ShowInactive();
  } else {
    widget_->Show();
    widget_->Activate();
  }
  web_view_->RequestFocus();
  wc->Focus();
}

void AssPopoverWidget::ApplyWebBackground() {
  if (!web_view_) {
    return;
  }
  if (content::WebContents *wc = web_view_->GetWebContents()) {
    AssChromeWebDelegate::LockZoom(wc);
#if BUILDFLAG(IS_MAC)
    ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
#else
    Profile *profile = browser_ ? browser_->GetProfile() : nullptr;
    const bool system_dark =
        ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
        ui::NativeTheme::PreferredColorScheme::kDark;
    const SidebarPalette palette = SidebarPalette::Neutral(
        profile ? profile->GetPrefs() : nullptr, system_dark,
        profile && profile->IsOffTheRecord());
    ApplyWebContentsBackground(wc, palette.raised);
#endif
  }
}

void AssPopoverWidget::RenderViewReady() { ApplyWebBackground(); }

void AssPopoverWidget::DidFinishNavigation(content::NavigationHandle *) {
  ApplyWebBackground();
}

void AssPopoverWidget::DidFirstVisuallyNonEmptyPaint() {
  reveal_helper_.OnFirstVisualPaint();
}

void AssPopoverWidget::PostDismiss() {
  if (closing_) {
    return;
  }
  if (is_child_menu_ && !dismiss_from_blur_ && !dismiss_parent_) {
    restore_parent_focus_ = true;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssPopoverWidget::Dismiss, weak_factory_.GetWeakPtr()));
}

void AssPopoverWidget::Dismiss() {
  if (closing_) {
    return;
  }
  closing_ = true;
  if (is_child_menu_) {
    const bool parent_was_active = parent_popover_ && parent_popover_->widget_ &&
                                   parent_popover_->widget_->IsActive();
    AssPopoverWidget *parent = parent_popover_;
    const bool dismiss_parent = dismiss_parent_;
    const bool restore_focus = restore_parent_focus_;
    const bool was_blur = dismiss_from_blur_ && activated_once_;
    parent_popover_ = nullptr;
    if (parent && !parent->closing_) {
      parent->OnChildMenuClosed(dismiss_parent, restore_focus, was_blur,
                                parent_was_active);
    }
    return;
  }
  child_menu_.reset();
  if (dismiss_from_blur_) {
    LastBlurDismiss &recent = RecentBlurDismiss();
    recent.browser_addr = reinterpret_cast<uintptr_t>(browser_.get());
    recent.kind = kind_;
    recent.param = param_;
    recent.at = base::TimeTicks::Now();
  }
  CloseForBrowser(browser_);
}

void AssPopoverWidget::OnViewIsDeleting(views::View *) {
  anchor_observation_.Reset();
  window_anchor_ = nullptr;
  PostDismiss();
}

void AssPopoverWidget::OnWidgetDestroying(views::Widget *) {
  widget_observation_.Reset();
  reveal_helper_.Reset();
  child_menu_.reset();
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents *wc = web_view_->GetWebContents()) {
      ass_webui::SetPopoverSiteMenuCallback(wc, {});
      ass_webui::SetPopoverDismissAllCallback(wc, {});
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  Observe(nullptr);
  if (!closing_) {
    PostDismiss();
  }
}

void AssPopoverWidget::OnWidgetActivationChanged(views::Widget *, bool active) {
  if (active) {
    activated_once_ = true;
    dismiss_from_blur_ = false;
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (IsMacColorPanelVisible()) {
    return;
  }
#endif
  if (IsMenuOpen()) {
    return;
  }
  if (activated_once_ && !closing_) {
    // When triggered from macOS top menu bar (`Spaces -> Create Space`),
    // NSMenu teardown can bounce focus back to the main window within ~150ms.
    // Re-activate once during that grace window instead of dismissing &
    // cancelling the live draft Space.
    if (kind_ == "space-new" &&
        (base::TimeTicks::Now() - shown_at_) < base::Milliseconds(260)) {
      if (widget_ && !IsInvisibleTestWindowMode()) {
        widget_->Activate();
      }
      return;
    }
    dismiss_from_blur_ = true;
    PostDismiss();
  }
}

bool AssPopoverWidget::AcceleratorPressed(const ui::Accelerator &accelerator) {
  if (accelerator.key_code() == ui::VKEY_ESCAPE) {
    if (is_child_menu_) {
      restore_parent_focus_ = true;
    }
    PostDismiss();
    return true;
  }
  return false;
}

bool AssPopoverWidget::CanHandleAccelerators() const {
  return !closing_ && widget_ != nullptr;
}

} // namespace ass_sidebar
