// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_modal_widget.h"

#include "chrome/browser/ass_sidebar/ass_peek_widget.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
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

std::unordered_map<BrowserWindowInterface*, std::unique_ptr<AssModalWidget>>&
ActiveModals() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface*, std::unique_ptr<AssModalWidget>>>
      widgets;
  return *widgets;
}

std::vector<std::unique_ptr<AssModalWidget>>& RetiringModals() {
  static base::NoDestructor<std::vector<std::unique_ptr<AssModalWidget>>>
      widgets;
  return *widgets;
}

SidebarPalette ComputeModalPalette(Profile* profile, const std::string& host) {
  const bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  const bool use_space_theme =
      (host == "extensions" || host == "theme" || host == "welcome");
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  const bool is_otr = profile && profile->IsOffTheRecord();
  return (use_space_theme && !is_otr)
             ? SidebarPalette::FromPrefsAndTheme(prefs, system_dark)
             : SidebarPalette::Neutral(prefs, system_dark, is_otr);
}

}  // namespace

class AssModalWidget::ModalScrimView : public views::View {
 public:
  ModalScrimView(AssModalWidget* owner,
                 SkColor scrim_color,
                 int max_card_w,
                 int max_card_h,
                 float card_radius,
                 bool dark,
                 bool dismiss_on_scrim,
                 bool full_bleed)
      : owner_(owner),
        scrim_color_(scrim_color),
        max_card_w_(max_card_w),
        max_card_h_(max_card_h),
        card_radius_(card_radius),
        dark_(dark),
        dismiss_on_scrim_(dismiss_on_scrim),
        full_bleed_(full_bleed) {}

  void UpdateAppearance(SkColor scrim_color, float card_radius, bool dark) {
    scrim_color_ = scrim_color;
    card_radius_ = card_radius;
    dark_ = dark;
#if BUILDFLAG(IS_MAC)
    if (!full_bleed_) {
      if (views::Widget* w = GetWidget(); w && !children().empty()) {
        InstallMacLiquidGlass(w->GetNativeWindow(),
                              children().front()->bounds(), card_radius_,
                              dark_);
      }
    }
#endif
    SchedulePaint();
  }

  void OnPaint(gfx::Canvas* canvas) override {
    if (full_bleed_) {
      return;
    }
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

  void Layout(PassKey) override {
    if (children().empty()) {
      return;
    }
    views::View* card = children().front();
    if (full_bleed_) {
      card->SetBounds(0, 0, width(), height());
      return;
    }
    const int avail_w = std::max(360, width() - 64);
    const int avail_h = std::max(320, height() - 64);
    const int card_w = std::min(max_card_w_, avail_w);
    const int card_h = std::min(max_card_h_, avail_h);
    const int card_x = (width() - card_w) / 2;
    const int card_y = (height() - card_h) / 2;
    card->SetBounds(card_x, card_y, card_w, card_h);
#if BUILDFLAG(IS_MAC)
    if (views::Widget* w = GetWidget()) {
      InstallMacLiquidGlass(w->GetNativeWindow(), card->bounds(), card_radius_,
                            dark_);
    }
#endif
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (!dismiss_on_scrim_ || !owner_) {
      return false;
    }
    if (!children().empty()) {
      if (children().front()->bounds().Contains(event.location())) {
        return false;
      }
    }
    owner_->PostDismiss();
    return true;
  }

 private:
  raw_ptr<AssModalWidget> owner_;
  SkColor scrim_color_;
  int max_card_w_;
  int max_card_h_;
  float card_radius_;
  bool dark_;
  bool dismiss_on_scrim_;
  bool full_bleed_;
};

void AssModalWidget::ShowForBrowser(BrowserWindowInterface* browser,
                                    views::View* anchor_view,
                                    const std::string& host,
                                    const std::string& query) {
  if (!browser || !anchor_view) {
    return;
  }
  AssPeekWidget::CloseForBrowser(browser);
  auto& map = ActiveModals();
  if (auto it = map.find(browser);
      it != map.end() && it->second && !it->second->dismiss_fading_ &&
      it->second->host() == host && query.empty()) {
    if ((base::TimeTicks::Now() - it->second->opened_at_) <
        base::Milliseconds(250)) {
      if (it->second->widget_) {
        it->second->widget_->Activate();
      }
      return;
    }
    map.erase(it);
    return;
  }
  if (auto it = map.find(browser);
      it != map.end() && it->second && it->second->dismiss_fading_ &&
      it->second->host() != host) {
    it->second->QuickHideForReplacedModal();
    RetiringModals().push_back(std::move(it->second));
    map.erase(it);
  } else {
    map.erase(browser);
  }
  map[browser] =
      std::make_unique<AssModalWidget>(browser, anchor_view, host, query);
}

void AssModalWidget::CloseForBrowser(BrowserWindowInterface* browser) {
  if (browser) {
    ActiveModals().erase(browser);
  }
}

bool AssModalWidget::IsOpenForBrowser(BrowserWindowInterface* browser) {
  return browser && ActiveModals().contains(browser);
}

AssModalWidget::AssModalWidget(BrowserWindowInterface* browser,
                               views::View* anchor_view,
                               const std::string& host,
                               const std::string& query)
    : browser_(browser),
      anchor_view_(anchor_view),
      host_(host),
      opened_at_(base::TimeTicks::Now()) {
  anchor_observation_.Observe(anchor_view_);
  InitWidget(host, query);
}

AssModalWidget::~AssModalWidget() {
  closing_ = true;
  dismiss_tail_timer_.Stop();
  ass_webui::UnregisterLiveWebUIListener(this);
  pref_registrar_.Reset();
  native_theme_observation_.Reset();
  reveal_helper_.Reset();
  anchor_observation_.Reset();
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents* wc = web_view_->GetWebContents()) {
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  card_view_ = nullptr;
  scrim_view_ = nullptr;
  Observe(nullptr);
  if (widget_) {
    if (views::FocusManager* fm = widget_->GetFocusManager()) {
      fm->UnregisterAccelerators(this);
    }
    widget_observation_.Reset();
    widget_->CloseNow();
    widget_.reset();
  }
}

void AssModalWidget::InitWidget(const std::string& host,
                                const std::string& query) {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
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

  const SidebarPalette palette = ComputeModalPalette(profile, host);

  const bool is_welcome = (host == "welcome");
  const bool is_about = (host == "about");
  const bool is_library = (host == "library");
  const int max_w =
      is_about ? 440 : (is_welcome ? 880 : (is_library ? 1060 : 1040));
  const int max_h = is_about ? 480 : (is_welcome ? 640 : 720);
  const float card_r =
      is_welcome ? 12.0f : static_cast<float>(std::max(14, palette.radius + 4));
  const SkColor scrim_color = SkColorSetA(palette.ground, 118);
  auto root = std::make_unique<ModalScrimView>(
      this, scrim_color, max_w, max_h, card_r, palette.dark,
      /*dismiss_on_scrim=*/!is_welcome, /*full_bleed=*/is_welcome);

  auto card = std::make_unique<views::View>();
  card->SetPaintToLayer();
  card->layer()->SetFillsBoundsOpaquely(false);
  card->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(card_r));
  card->layer()->SetIsFastRoundedCorner(true);
  if (is_welcome) {
    card->SetBackground(
        views::CreateRoundedRectBackground(palette.ground, card_r));
  } else {
#if BUILDFLAG(IS_MAC)
    card->SetBackground(views::CreateRoundedRectBackground(
        SkColorSetA(palette.page, palette.dark ? 22 : 34), card_r));
#else
    card->SetBackground(
        views::CreateRoundedRectBackground(palette.page, card_r));
    card->SetBorder(views::CreateRoundedRectBorder(1, card_r, palette.line));
#endif
  }

  auto wv = std::make_unique<views::WebView>(profile);
  const float inner_r = is_welcome ? card_r : std::max(1.0f, card_r - 1.0f);
  if (wv->holder()) {
    wv->holder()->SetNativeViewCornerRadii(gfx::RoundedCornersF(inner_r));
  }
  web_view_ = card->AddChildView(std::move(wv));
  card->SetLayoutManager(std::make_unique<views::FillLayout>());
  card_view_ = root->AddChildView(std::move(card));
  if (!is_welcome) {
    card_shadow_ = std::make_unique<views::ViewDecoration>(card_view_);
    card_shadow_->SetShadow(/*elevation=*/16);
    card_shadow_->SetRoundedCornerRadius(static_cast<int>(card_r));
  }

  content::WebContents* wc = web_view_->GetWebContents();
  web_delegate_.set_focus_manager(widget_->GetFocusManager());
  wc->SetDelegate(&web_delegate_);
  AssChromeWebDelegate::LockZoom(wc);
  Observe(wc);
  ass_webui::AttachBrowserToChromeWebContents(wc, browser_);
  ass_webui::SetModalCloseCallback(
      wc, base::BindRepeating(&AssModalWidget::PostDismiss,
                              weak_factory_.GetWeakPtr()));

  ModalScrimView* root_ptr = widget_->SetContentsView(std::move(root));
  scrim_view_ = root_ptr;
  native_theme_observation_.Observe(ui::NativeTheme::GetInstanceForNativeUi());
  if (PrefService* prefs = profile->GetPrefs()) {
    pref_registrar_.Init(prefs);
    auto refresh = base::BindRepeating(&AssModalWidget::RefreshPalette,
                                       weak_factory_.GetWeakPtr());
    for (const char* key : {
             ass_webui::kPrefThemeInk,
             ass_webui::kPrefThemeGround,
             ass_webui::kPrefThemeArtInk,
             ass_webui::kPrefThemeButton,
             ass_webui::kPrefPrivateThemeInk,
             ass_webui::kPrefPrivateThemeGround,
             ass_webui::kPrefPrivateThemeArtInk,
             ass_webui::kPrefPrivateThemeButton,
             ass_webui::kPrefThemeRadius,
             ass_webui::kPrefActiveSpace,
             ass_webui::kPrefSpacesJson,
         }) {
      if (prefs->FindPreference(key)) {
        pref_registrar_.Add(key, refresh);
      }
    }
  }
  ass_webui::RegisterLiveWebUIListener(
      this, profile, ass_webui::StartBlendCallback(),
      base::RepeatingClosure(), base::RepeatingClosure(),
      base::BindRepeating(&AssModalWidget::RefreshPalette,
                          weak_factory_.GetWeakPtr()));
  // NativeViewHost creates its native wrapper only after being added to a
  // Widget; set corner radii here so the WebContents CALayer clips cleanly
  // inside card's 1px RoundedRectBorder without overpainting the curved arc.
  if (web_view_->holder()) {
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(inner_r));
  }
  SyncBoundsToAnchor();
  widget_->LayoutRootViewIfNecessary();
  RevealConfig reveal_cfg;
  reveal_cfg.duration = base::Milliseconds(180);
  reveal_helper_.Prepare(root_ptr, anchor_view_->GetWidget(), reveal_cfg);

  std::string url = "chrome://ass-" + host + "/?modal=1";
  if (!query.empty()) {
    if (query.starts_with("#")) {
      url += query;
    } else if (query.starts_with("?")) {
      url += "&" + query.substr(1);
    } else {
      url += "&" + query;
    }
  }
  ApplyWebBackground();
  web_view_->LoadInitialURL(GURL(url));

  if (views::FocusManager* fm = widget_->GetFocusManager()) {
    fm->RegisterAccelerator(
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE),
        ui::AcceleratorManager::kNormalPriority, this);
  }

  widget_->Show();
  widget_->Activate();
  web_view_->RequestFocus();
  wc->Focus();
}

void AssModalWidget::RefreshPalette() {
  if (closing_ || !widget_ || !scrim_view_ || !card_view_) {
    return;
  }
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!profile) {
    return;
  }
  const SidebarPalette palette = ComputeModalPalette(profile, host_);
  const bool is_welcome = (host_ == "welcome");
  const float card_r =
      is_welcome ? 12.0f : static_cast<float>(std::max(14, palette.radius + 4));
  const SkColor scrim_color = SkColorSetA(palette.ground, 118);

  if (card_view_->layer()) {
    card_view_->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(card_r));
  }
  if (is_welcome) {
    card_view_->SetBackground(
        views::CreateRoundedRectBackground(palette.ground, card_r));
  } else {
#if BUILDFLAG(IS_MAC)
    card_view_->SetBackground(views::CreateRoundedRectBackground(
        SkColorSetA(palette.page, palette.dark ? 22 : 34), card_r));
#else
    card_view_->SetBackground(
        views::CreateRoundedRectBackground(palette.page, card_r));
    card_view_->SetBorder(
        views::CreateRoundedRectBorder(1, card_r, palette.line));
#endif
  }
  if (card_shadow_) {
    card_shadow_->SetRoundedCornerRadius(static_cast<int>(card_r));
  }
  if (web_view_ && web_view_->holder()) {
    const float inner_r = is_welcome ? card_r : std::max(1.0f, card_r - 1.0f);
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(inner_r));
  }
  scrim_view_->UpdateAppearance(scrim_color, card_r, palette.dark);
  card_view_->SchedulePaint();
#if !BUILDFLAG(IS_MAC)
  ApplyWebBackground();
#endif
}

void AssModalWidget::OnNativeThemeUpdated(ui::NativeTheme*) {
  RefreshPalette();
}

void AssModalWidget::ApplyWebBackground() {
  if (!web_view_) {
    return;
  }
  if (content::WebContents* wc = web_view_->GetWebContents()) {
    AssChromeWebDelegate::LockZoom(wc);
#if BUILDFLAG(IS_MAC)
    ApplyWebContentsBackground(wc, SK_ColorTRANSPARENT);
#else
    Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
    const SidebarPalette palette = ComputeModalPalette(profile, host_);
    ApplyWebContentsBackground(wc, palette.page);
#endif
  }
}

void AssModalWidget::RenderViewReady() { ApplyWebBackground(); }

void AssModalWidget::DidFinishNavigation(content::NavigationHandle*) {
  ApplyWebBackground();
}

void AssModalWidget::DidFirstVisuallyNonEmptyPaint() {
  reveal_helper_.OnFirstVisualPaint();
}

void AssModalWidget::SyncBoundsToAnchor() {
  if (!widget_ || !anchor_view_) {
    return;
  }
  const gfx::Rect bounds = anchor_view_->GetBoundsInScreen();
  if (!bounds.IsEmpty()) {
    widget_->SetBounds(bounds);
    if (scrim_view_) {
      widget_->LayoutRootViewIfNecessary();
    }
  }
}

void AssModalWidget::PostDismiss() {
  if (closing_ || dismiss_fading_) {
    return;
  }
  const char* test_env = std::getenv("ASS_TEST_WINDOW");
  const bool fast_test =
      test_env && std::string_view(test_env) == "invisible";
  if (host_ == "welcome" && !fast_test && widget_) {
    dismiss_fading_ = true;
    if (views::FocusManager* fm = widget_->GetFocusManager()) {
      fm->UnregisterAccelerators(this);
    }
    const int fade_ms = gfx::Animation::ShouldRenderRichAnimation() ? 550 : 120;
#if BUILDFLAG(IS_MAC)
    SetWindowIgnoresMouseEventsMac(widget_->GetNativeWindow(), true);
    SetWindowAlphaMac(widget_->GetNativeWindow(), 0.0f, fade_ms);
#else
    if (ui::Layer* layer = widget_->GetLayer()) {
      ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
      settings.SetTransitionDuration(base::Milliseconds(fade_ms));
      settings.SetTweenType(gfx::Tween::EASE_OUT_2);
      layer->SetOpacity(0.0f);
    }
#endif
    if (anchor_view_ && anchor_view_->GetWidget()) {
      anchor_view_->GetWidget()->Activate();
    }
    dismiss_tail_timer_.Start(
        FROM_HERE, base::Milliseconds(850),
        base::BindOnce(&AssModalWidget::CompleteDismiss,
                       weak_factory_.GetWeakPtr()));
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssModalWidget::Dismiss, weak_factory_.GetWeakPtr()));
}

void AssModalWidget::QuickHideForReplacedModal() {
  if (!widget_) {
    return;
  }
#if BUILDFLAG(IS_MAC)
  SetWindowIgnoresMouseEventsMac(widget_->GetNativeWindow(), true);
  SetWindowAlphaMac(widget_->GetNativeWindow(), 0.0f, 120);
#else
  if (ui::Layer* layer = widget_->GetLayer()) {
    layer->SetOpacity(0.0f);
  }
#endif
}

void AssModalWidget::CompleteDismiss() {
  dismiss_tail_timer_.Stop();
  Dismiss();
}

void AssModalWidget::Dismiss() {
  if (closing_) {
    return;
  }
  closing_ = true;
  dismiss_tail_timer_.Stop();
  if (browser_) {
    auto& map = ActiveModals();
    if (auto it = map.find(browser_);
        it != map.end() && it->second.get() == this) {
      map.erase(it);
      return;
    }
  }
  auto& retiring = RetiringModals();
  for (auto it = retiring.begin(); it != retiring.end(); ++it) {
    if (it->get() == this) {
      retiring.erase(it);
      return;
    }
  }
}

void AssModalWidget::OnViewBoundsChanged(views::View*) {
  SyncBoundsToAnchor();
}

void AssModalWidget::OnViewIsDeleting(views::View*) {
  anchor_observation_.Reset();
  anchor_view_ = nullptr;
  if (dismiss_fading_) {
    CompleteDismiss();
    return;
  }
  PostDismiss();
}

void AssModalWidget::OnWidgetDestroying(views::Widget*) {
  ass_webui::UnregisterLiveWebUIListener(this);
  pref_registrar_.Reset();
  native_theme_observation_.Reset();
  widget_observation_.Reset();
  reveal_helper_.Reset();
  dismiss_tail_timer_.Stop();
  card_shadow_.reset();
  if (web_view_) {
    if (content::WebContents* wc = web_view_->GetWebContents()) {
      wc->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  card_view_ = nullptr;
  scrim_view_ = nullptr;
  Observe(nullptr);
  if (!closing_) {
    if (dismiss_fading_) {
      CompleteDismiss();
    } else {
      PostDismiss();
    }
  }
}

bool AssModalWidget::AcceleratorPressed(const ui::Accelerator& accelerator) {
  if (accelerator.key_code() == ui::VKEY_ESCAPE) {
    PostDismiss();
    return true;
  }
  return false;
}

bool AssModalWidget::CanHandleAccelerators() const {
  return !closing_ && !dismiss_fading_ && widget_ != nullptr;
}

}  // namespace ass_sidebar
