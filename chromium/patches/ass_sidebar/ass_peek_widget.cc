// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_peek_widget.h"

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/favicon/favicon_utils.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "content/public/common/url_constants.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPathBuilder.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/base/base_window.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/color/color_provider_key.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/geometry/transform_util.h"
#include "ui/gfx/text_utils.h"
#include "ui/native_theme/native_theme.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view_decoration.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

constexpr int kMaxCardWidth = 840;
constexpr int kMaxCardHeight = 580;
constexpr int kLittleCardWidth = 540;
constexpr int kLittleCardHeight = 660;
constexpr int kHeaderHeight = 36;
constexpr int kCircleBtnSize = 36;
constexpr int kCircleColGap = 12;
constexpr int kSpaceMenuBaseId = 2400;

std::unique_ptr<AssPeekWidget> &ActiveFloatingPeek() {
  static base::NoDestructor<std::unique_ptr<AssPeekWidget>> floating;
  return *floating;
}

std::string ResolveSpaceDisplayName(const PrefService *prefs,
                                    std::string_view space_id) {
  if (!prefs) {
    return "Personal";
  }
  const std::string target = ass_webui::NormalizeSpaceId(space_id);
  const base::ListValue spaces = ass_webui::LoadSpacesList(prefs);
  for (const base::Value &entry : spaces) {
    const base::DictValue *sp = entry.GetIfDict();
    const std::string *id = sp ? sp->FindString("id") : nullptr;
    const std::string *name = sp ? sp->FindString("name") : nullptr;
    if (id && *id == target && name && !name->empty()) {
      return *name;
    }
  }
  return "Personal";
}

// Compact monochrome Space dropdown button shown inside Peek's header bar.
class PeekSpacePillButton : public views::Button {
  METADATA_HEADER(PeekSpacePillButton, views::Button)

public:
  PeekSpacePillButton(PressedCallback cb, const SidebarPalette &palette)
      : views::Button(std::move(cb)), palette_(palette) {
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
    SetSpaceName("Personal");
  }

  void SetSpaceName(std::string_view name) {
    label_ = base::UTF8ToUTF16(name);
    const std::u16string tip = u"Space: " + label_ + u" (Click to change)";
    SetTooltipText(tip);
    GetViewAccessibility().SetName(tip);
    const int text_w = gfx::GetStringWidth(label_, gfx::FontList());
    SetPreferredSize(gfx::Size(std::clamp(text_w + 36, 68, 152), 24));
    PreferredSizeChanged();
    SchedulePaint();
  }

  ui::Cursor GetCursor(const ui::MouseEvent &event) override {
    return ui::mojom::CursorType::kHand;
  }

  void PaintButtonContents(gfx::Canvas *canvas) override {
    const gfx::RectF bounds(GetLocalBounds());
    cc::PaintFlags bg;
    bg.setAntiAlias(true);
    bg.setStyle(cc::PaintFlags::kFill_Style);
    const bool pressed = (GetState() == STATE_PRESSED);
    const bool hovered = (GetState() == STATE_HOVERED);
    bg.setColor(pressed ? palette_.line
                        : (hovered ? palette_.active : palette_.hover));
    canvas->DrawRoundRect(bounds, 6.0f, bg);

    cc::PaintFlags dot;
    dot.setAntiAlias(true);
    dot.setStyle(cc::PaintFlags::kFill_Style);
    dot.setColor(palette_.ink);
    canvas->DrawCircle(gfx::PointF(10.0f, bounds.CenterPoint().y()), 2.8f, dot);

    const gfx::Rect text_rect(17, 0, std::max(0, width() - 32), height());
    canvas->DrawStringRect(label_, gfx::FontList(), palette_.ink, text_rect);

    cc::PaintFlags chev;
    chev.setAntiAlias(true);
    chev.setStyle(cc::PaintFlags::kStroke_Style);
    chev.setStrokeWidth(1.5f);
    chev.setStrokeCap(cc::PaintFlags::kRound_Cap);
    chev.setColor(palette_.muted);
    const float cx = static_cast<float>(width() - 9);
    const float cy = bounds.CenterPoint().y();
    canvas->DrawLine(gfx::PointF(cx - 2.6f, cy - 1.1f),
                     gfx::PointF(cx, cy + 1.5f), chev);
    canvas->DrawLine(gfx::PointF(cx, cy + 1.5f),
                     gfx::PointF(cx + 2.6f, cy - 1.1f), chev);
  }

private:
  SidebarPalette palette_;
  std::u16string label_;
};

BEGIN_METADATA(PeekSpacePillButton)
END_METADATA

bool IsAllowedPeekUrl(const GURL &url) {
  return url.is_valid() && url.SchemeIsHTTPOrHTTPS() && !url.has_username() &&
         !url.has_password() && url.has_host();
}

bool IsAllowedAdoptedInitialUrl(const GURL &url) {
  return IsAllowedPeekUrl(url) || url.is_empty() || url.IsAboutBlank();
}

bool IsAllowedLittleAssUrl(const GURL &url) {
  if (IsAllowedAdoptedInitialUrl(url)) {
    return true;
  }
  if (url.is_valid() && url.SchemeIs(content::kChromeUIScheme)) {
    const std::string_view host = url.host();
    return host != "ass-chrome" && host != "ass-cmdk" && host != "ass-library";
  }
  return false;
}

class PeekNavButton : public views::Button {
  METADATA_HEADER(PeekNavButton, views::Button)

public:
  enum class Kind { kBack, kForward, kReload };

  PeekNavButton(PressedCallback cb, const SidebarPalette &palette, Kind kind,
                const std::u16string &label)
      : views::Button(std::move(cb)), palette_(palette), kind_(kind) {
    SetPreferredSize(gfx::Size(24, 24));
    SetTooltipText(label);
    GetViewAccessibility().SetName(label);
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
  }

  ui::Cursor GetCursor(const ui::MouseEvent &) override {
    return GetEnabled() ? ui::mojom::CursorType::kHand
                        : ui::mojom::CursorType::kPointer;
  }

  void PaintButtonContents(gfx::Canvas *canvas) override {
    const gfx::RectF bounds(GetLocalBounds());
    if (GetEnabled() &&
        (GetState() == STATE_HOVERED || GetState() == STATE_PRESSED)) {
      cc::PaintFlags bg;
      bg.setAntiAlias(true);
      bg.setStyle(cc::PaintFlags::kFill_Style);
      bg.setColor(GetState() == STATE_PRESSED ? palette_.line
                                              : palette_.hover);
      canvas->DrawRoundRect(bounds, 6.0f, bg);
    }
    cc::PaintFlags icon;
    icon.setAntiAlias(true);
    icon.setStyle(cc::PaintFlags::kStroke_Style);
    icon.setStrokeWidth(1.5f);
    icon.setStrokeCap(cc::PaintFlags::kRound_Cap);
    icon.setStrokeJoin(cc::PaintFlags::kRound_Join);
    icon.setColor(GetEnabled() ? palette_.ink : palette_.muted);
    const float cx = bounds.CenterPoint().x();
    const float cy = bounds.CenterPoint().y();
    if (kind_ == Kind::kBack) {
      canvas->DrawLine(gfx::PointF(cx + 2.0f, cy - 4.0f),
                       gfx::PointF(cx - 2.0f, cy), icon);
      canvas->DrawLine(gfx::PointF(cx - 2.0f, cy),
                       gfx::PointF(cx + 2.0f, cy + 4.0f), icon);
    } else if (kind_ == Kind::kForward) {
      canvas->DrawLine(gfx::PointF(cx - 2.0f, cy - 4.0f),
                       gfx::PointF(cx + 2.0f, cy), icon);
      canvas->DrawLine(gfx::PointF(cx + 2.0f, cy),
                       gfx::PointF(cx - 2.0f, cy + 4.0f), icon);
    } else {
      const SkPath arc =
          SkPathBuilder()
              .addArc(SkRect::MakeXYWH(cx - 4.5f, cy - 4.5f, 9.0f, 9.0f), 40.0f,
                      290.0f)
              .detach();
      canvas->DrawPath(arc, icon);
      canvas->DrawLine(gfx::PointF(cx + 3.9f, cy - 2.25f),
                       gfx::PointF(cx + 3.9f, cy - 5.2f), icon);
      canvas->DrawLine(gfx::PointF(cx + 3.9f, cy - 2.25f),
                       gfx::PointF(cx + 1.0f, cy - 2.0f), icon);
    }
  }

private:
  SidebarPalette palette_;
  Kind kind_;
};

BEGIN_METADATA(PeekNavButton)
END_METADATA

std::u16string FormatPeekUrl(const GURL &url) {
  if (!url.is_valid()) {
    return std::u16string();
  }
  std::u16string formatted = url_formatter::FormatUrlForSecurityDisplay(
      url, url_formatter::SchemeDisplay::SHOW);
  if (url.SchemeIs("http")) {
    return u"Not secure · " + formatted;
  }
  return formatted;
}

std::unordered_map<BrowserWindowInterface *, std::unique_ptr<AssPeekWidget>> &
ActivePeekWidgets() {
  static base::NoDestructor<std::unordered_map<BrowserWindowInterface *,
                                               std::unique_ptr<AssPeekWidget>>>
      widgets;
  return *widgets;
}

std::unordered_map<BrowserWindowInterface *, raw_ptr<views::View>> &
BrowserPeekAnchors() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, raw_ptr<views::View>>>
      anchors;
  return *anchors;
}

// 36 px floating circular action button (`×`, `⤢`, `◫`).
class PeekCircleButton : public views::Button {
  METADATA_HEADER(PeekCircleButton, views::Button)

public:
  enum class IconKind { kClose, kExpand, kSplit };

  PeekCircleButton(PressedCallback cb, const SidebarPalette &palette,
                   IconKind kind, const std::u16string &label)
      : views::Button(std::move(cb)), palette_(palette), kind_(kind) {
    SetPreferredSize(gfx::Size(kCircleBtnSize, kCircleBtnSize));
    SetTooltipText(label);
    GetViewAccessibility().SetName(label);
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
  }

  ui::Cursor GetCursor(const ui::MouseEvent &event) override {
    return ui::mojom::CursorType::kHand;
  }

  void PaintButtonContents(gfx::Canvas *canvas) override {
    const gfx::RectF bounds(GetLocalBounds());
    const gfx::PointF center = bounds.CenterPoint();
    const float r = (kCircleBtnSize / 2.0f) - 1.0f;

    cc::PaintFlags fill;
    fill.setAntiAlias(true);
    fill.setStyle(cc::PaintFlags::kFill_Style);
    const bool pressed = (GetState() == STATE_PRESSED);
    const bool hovered = (GetState() == STATE_HOVERED);
    fill.setColor(pressed ? palette_.line
                          : (hovered ? palette_.active : palette_.raised));
    canvas->DrawCircle(center, pressed ? (r - 0.6f) : r, fill);

    cc::PaintFlags stroke;
    stroke.setAntiAlias(true);
    stroke.setStyle(cc::PaintFlags::kStroke_Style);
    stroke.setStrokeWidth(1.0f);
    stroke.setColor(palette_.line);
    canvas->DrawCircle(center, pressed ? (r - 0.6f) : r, stroke);

    cc::PaintFlags icon;
    icon.setAntiAlias(true);
    icon.setStyle(cc::PaintFlags::kStroke_Style);
    icon.setStrokeWidth(1.5f);
    icon.setStrokeCap(cc::PaintFlags::kRound_Cap);
    icon.setStrokeJoin(cc::PaintFlags::kRound_Join);
    icon.setColor(palette_.ink);

    const float cx = center.x();
    const float cy = center.y();
    switch (kind_) {
    case IconKind::kClose: {
      canvas->DrawLine(gfx::PointF(cx - 4.2f, cy - 4.2f),
                       gfx::PointF(cx + 4.2f, cy + 4.2f), icon);
      canvas->DrawLine(gfx::PointF(cx + 4.2f, cy - 4.2f),
                       gfx::PointF(cx - 4.2f, cy + 4.2f), icon);
      break;
    }
    case IconKind::kExpand: {
      // Two outward diagonal arrows (`⤢`).
      canvas->DrawLine(gfx::PointF(cx - 4.5f, cy + 4.5f),
                       gfx::PointF(cx + 4.5f, cy - 4.5f), icon);
      canvas->DrawLine(gfx::PointF(cx + 1.0f, cy - 4.5f),
                       gfx::PointF(cx + 4.5f, cy - 4.5f), icon);
      canvas->DrawLine(gfx::PointF(cx + 4.5f, cy - 4.5f),
                       gfx::PointF(cx + 4.5f, cy - 1.0f), icon);
      canvas->DrawLine(gfx::PointF(cx - 1.0f, cy + 4.5f),
                       gfx::PointF(cx - 4.5f, cy + 4.5f), icon);
      canvas->DrawLine(gfx::PointF(cx - 4.5f, cy + 4.5f),
                       gfx::PointF(cx - 4.5f, cy + 1.0f), icon);
      break;
    }
    case IconKind::kSplit: {
      // Side-by-side split pane glyph (`◫`).
      canvas->DrawRoundRect(gfx::RectF(cx - 5.5f, cy - 4.5f, 11.0f, 9.0f), 2.0f,
                            icon);
      canvas->DrawLine(gfx::PointF(cx, cy - 4.5f), gfx::PointF(cx, cy + 4.5f),
                       icon);
      break;
    }
    }
  }

private:
  SidebarPalette palette_;
  IconKind kind_;
};

BEGIN_METADATA(PeekCircleButton)
END_METADATA

} // namespace

// Scrim view filling the active WebContents bounds with centered Peek card and
// floating circular action column at the card's top-right edge.
class AssPeekWidget::PeekScrimView : public views::View {
  METADATA_HEADER(PeekScrimView, views::View)

public:
  PeekScrimView(AssPeekWidget *owner, SkColor scrim_color, bool floating,
                float card_radius, bool dark)
      : owner_(owner), floating_(floating), card_radius_(card_radius),
        dark_(dark) {
    if (!floating_) {
      SetBackground(views::CreateSolidBackground(scrim_color));
    }
  }

  void SetParts(views::View *card, views::View *actions) {
    card_ = card;
    actions_ = actions;
  }

  void DetachOwner() {
    owner_ = nullptr;
    card_ = nullptr;
    actions_ = nullptr;
  }

  bool OnMousePressed(const ui::MouseEvent &event) override {
    if (!owner_ || floating_) {
      return false;
    }
    if ((card_ && card_->bounds().Contains(event.location())) ||
        (actions_ && actions_->bounds().Contains(event.location()))) {
      return false;
    }
    owner_->PostDismiss();
    return true;
  }

  void Layout(PassKey) override {
    if (!card_) {
      return;
    }
    if (floating_) {
      const int action_gutter = actions_ ? (kCircleBtnSize + kCircleColGap) : 0;
      const int card_w = std::max(320, width() - action_gutter - 8);
      const int card_h = std::max(240, height() - 8);
      card_->SetBounds(4, 4, card_w, card_h);
      if (actions_) {
        const gfx::Size apref = actions_->GetPreferredSize();
        actions_->SetBounds(4 + card_w + kCircleColGap, 8,
                            std::max(kCircleBtnSize, apref.width()),
                            apref.height());
      }
#if BUILDFLAG(IS_MAC)
      if (views::Widget *w = GetWidget()) {
        InstallMacLiquidGlass(w->GetNativeWindow(), card_->bounds(),
                              card_radius_, dark_);
      }
#endif
      return;
    }
    const int action_gutter = actions_ ? (kCircleBtnSize + kCircleColGap) : 0;
    const int avail_w = std::max(320, width() - 64 - action_gutter);
    const int avail_h = std::max(240, height() - 64);
    const int card_w = std::min(kMaxCardWidth, avail_w);
    const int card_h = std::min(kMaxCardHeight, avail_h);
    const int total_w =
        card_w + (actions_ ? kCircleColGap + kCircleBtnSize : 0);
    const int card_x = std::max(24, (width() - total_w) / 2);
    const int card_y = (height() - card_h) / 2;
    card_->SetBounds(card_x, card_y, card_w, card_h);

    if (actions_) {
      const gfx::Size apref = actions_->GetPreferredSize();
      actions_->SetBounds(card_x + card_w + kCircleColGap, card_y + 4,
                          std::max(kCircleBtnSize, apref.width()),
                          apref.height());
    }
  }

private:
  raw_ptr<AssPeekWidget> owner_;
  bool floating_ = false;
  float card_radius_ = 16.0f;
  bool dark_ = false;
  raw_ptr<views::View> card_ = nullptr;
  raw_ptr<views::View> actions_ = nullptr;
};

BEGIN_METADATA(AssPeekWidget, PeekScrimView)
END_METADATA

void AssPeekWidget::ShowForBrowser(BrowserWindowInterface *browser,
                                   views::View *contents_container,
                                   const GURL &url) {
  if (!browser || !browser->GetProfile() || !IsAllowedPeekUrl(url)) {
    return;
  }
  views::View *resolved_container = contents_container;
  if (!resolved_container) {
    if (auto it = BrowserPeekAnchors().find(browser);
        it != BrowserPeekAnchors().end()) {
      resolved_container = it->second;
    }
  }
  if (!resolved_container) {
    return;
  }
  ActivePeekWidgets().erase(browser);
  ActivePeekWidgets()[browser] = std::make_unique<AssPeekWidget>(
      browser, browser->GetProfile(), resolved_container, url, nullptr);
}

content::WebContents *AssPeekWidget::ShowAdoptedForBrowser(
    BrowserWindowInterface *browser,
    std::unique_ptr<content::WebContents> &adopted_contents,
    const GURL &target_url) {
  if (!browser || !browser->GetProfile() || !adopted_contents) {
    return nullptr;
  }
  views::View *resolved_container = nullptr;
  if (auto it = BrowserPeekAnchors().find(browser);
      it != BrowserPeekAnchors().end()) {
    resolved_container = it->second;
  }
  if (!resolved_container) {
    return nullptr;
  }
  GURL effective_url =
      target_url.is_valid() ? target_url : adopted_contents->GetVisibleURL();
  if (effective_url.is_empty() || effective_url.IsAboutBlank()) {
    if (content::NavigationEntry *pending =
            adopted_contents->GetController().GetPendingEntry()) {
      if (pending->GetVirtualURL().is_valid()) {
        effective_url = pending->GetVirtualURL();
      }
    }
  }
  if (!IsAllowedAdoptedInitialUrl(effective_url)) {
    return nullptr;
  }
  ActivePeekWidgets().erase(browser);
  auto widget = std::make_unique<AssPeekWidget>(
      browser, browser->GetProfile(), resolved_container, effective_url,
      std::move(adopted_contents));
  content::WebContents *raw = widget->peek_contents_.get();
  ActivePeekWidgets()[browser] = std::move(widget);
  return raw;
}

void AssPeekWidget::ShowFloatingExternalUrl(Profile *profile, const GURL &url) {
  if (!profile || !IsAllowedPeekUrl(url)) {
    return;
  }
  ActiveFloatingPeek().reset();
  ActiveFloatingPeek() = std::make_unique<AssPeekWidget>(
      nullptr, profile, nullptr, url, nullptr, /*little_mode=*/false);
}

void AssPeekWidget::ShowLittleAss(Profile *profile, const GURL &url) {
  if (!profile) {
    return;
  }
  GURL target = url;
  if (!target.is_valid() || target.is_empty()) {
    target = GURL("chrome://newtab/");
  }
  ass_webui::AssWebUIController::HandleAssURLRewrite(&target, profile);
  if (!IsAllowedLittleAssUrl(target)) {
    target = GURL("chrome://newtab/");
    ass_webui::AssWebUIController::HandleAssURLRewrite(&target, profile);
  }
  ActiveFloatingPeek().reset();
  ActiveFloatingPeek() = std::make_unique<AssPeekWidget>(
      nullptr, profile, nullptr, target, nullptr, /*little_mode=*/true);
}

void AssPeekWidget::CloseForBrowser(BrowserWindowInterface *browser) {
  if (browser) {
    ActivePeekWidgets().erase(browser);
  }
}

void AssPeekWidget::CloseFloating() { ActiveFloatingPeek().reset(); }

bool AssPeekWidget::IsOpenForBrowser(BrowserWindowInterface *browser) {
  return browser && ActivePeekWidgets().contains(browser);
}

void AssPeekWidget::RegisterBrowserAnchor(BrowserWindowInterface *browser,
                                          views::View *contents_container) {
  if (!browser || !contents_container) {
    return;
  }
  BrowserPeekAnchors()[browser] = contents_container;
}

void AssPeekWidget::UnregisterBrowserAnchor(BrowserWindowInterface *browser) {
  if (browser) {
    BrowserPeekAnchors().erase(browser);
  }
}

AssPeekWidget::AssPeekWidget(
    BrowserWindowInterface *browser, Profile *profile,
    views::View *contents_container, const GURL &url,
    std::unique_ptr<content::WebContents> adopted_contents, bool little_mode)
    : browser_(browser),
      profile_(profile ? profile : (browser ? browser->GetProfile() : nullptr)),
      contents_container_(contents_container),
      little_mode_(little_mode) {
  const PrefService *prefs = profile_ ? profile_->GetPrefs() : nullptr;
  const bool is_private = profile_ && profile_->IsOffTheRecord();
  target_space_id_ = (!is_private && prefs)
                         ? ass_webui::NormalizeSpaceId(
                               prefs->GetString(ass_webui::kPrefActiveSpace))
                         : "personal";
  if (!is_private && profile_ && url.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ass_webui::ResolveAirTrafficSpace(profile_, url);
        atc_space && !atc_space->empty()) {
      target_space_id_ = *atc_space;
    }
  }
  bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  if (contents_container_ && contents_container_->GetNativeTheme()) {
    system_dark =
        contents_container_->GetNativeTheme()->preferred_color_scheme() ==
        ui::NativeTheme::PreferredColorScheme::kDark;
  }
  palette_ = SidebarPalette::FromPrefsAndTheme(prefs, system_dark);

  if (profile_) {
    profile_observation_.Observe(profile_);
  }
  if (contents_container_) {
    container_observation_.Observe(contents_container_);
  }
  InitWidget(url, std::move(adopted_contents));
}

AssPeekWidget::~AssPeekWidget() {
  erased_ = true;
  closing_ = true;
  close_timer_.Stop();
  reveal_helper_.Reset();
  profile_observation_.Reset();
  container_observation_.Reset();
  card_shadow_.reset();
  space_menu_runner_.reset();
  space_menu_model_.reset();
  favicon_observation_.Reset();
  if (scrim_view_) {
    scrim_view_->DetachOwner();
    scrim_view_ = nullptr;
  }
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  actions_view_ = nullptr;
  back_btn_ = nullptr;
  forward_btn_ = nullptr;
  reload_btn_ = nullptr;
  space_btn_ = nullptr;
  url_label_ = nullptr;
  url_field_ = nullptr;
  card_view_ = nullptr;
  Observe(nullptr);
  if (peek_contents_) {
    peek_contents_->SetDelegate(nullptr);
  }
  peek_contents_.reset();
  profile_ = nullptr;
  browser_ = nullptr;
  contents_container_ = nullptr;
  if (widget_) {
    if (views::FocusManager *fm = widget_->GetFocusManager()) {
      fm->UnregisterAccelerators(this);
    }
    widget_observation_.Reset();
    widget_->CloseNow();
    widget_.reset();
  }
}

void AssPeekWidget::AttachAndObserveFavicon(content::WebContents *wc) {
  favicon_observation_.Reset();
  if (!wc) {
    return;
  }
  favicon::CreateContentFaviconDriverForWebContents(wc);
  if (auto *driver = favicon::ContentFaviconDriver::FromWebContents(wc)) {
    favicon_observation_.Observe(driver);
  }
}

void AssPeekWidget::InitWidget(
    const GURL &url, std::unique_ptr<content::WebContents> adopted_contents) {
  const bool url_ok = adopted_contents
                          ? IsAllowedAdoptedInitialUrl(url)
                          : (little_mode_ ? IsAllowedLittleAssUrl(url)
                                          : IsAllowedPeekUrl(url));
  if (!url_ok || !profile_) {
    return;
  }
  const bool floating = (contents_container_ == nullptr);

  if (adopted_contents) {
    peek_contents_ = std::move(adopted_contents);
  } else {
    scoped_refptr<content::SiteInstance> site_instance;
    if (!profile_->IsOffTheRecord()) {
      if (std::optional<content::StoragePartitionConfig> cfg =
              ass_webui::PartitionConfigForSpace(profile_, target_space_id_);
          cfg.has_value()) {
        site_instance = content::SiteInstance::CreateForFixedStoragePartition(
            profile_, url, *cfg);
      }
    }
    content::WebContents::CreateParams wc_params(profile_, site_instance);
    peek_contents_ = content::WebContents::Create(wc_params);
  }

  peek_contents_->SetDelegate(this);
  Observe(peek_contents_.get());
  AttachAndObserveFavicon(peek_contents_.get());

  if (!adopted_contents) {
    content::NavigationController::LoadURLParams load_params(url);
    load_params.transition_type = ui::PAGE_TRANSITION_LINK;
    load_params.referrer = content::Referrer();
    peek_contents_->GetController().LoadURLWithParams(load_params);
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      floating ? views::Widget::InitParams::TYPE_WINDOW_FRAMELESS
               : views::Widget::InitParams::TYPE_POPUP);
  if (!floating && contents_container_->GetWidget()) {
    params.parent = contents_container_->GetWidget()->GetNativeView();
  }
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  if (floating) {
    display::Screen *screen = display::Screen::Get();
    const gfx::Rect work =
        screen->GetDisplayNearestPoint(screen->GetCursorScreenPoint())
            .work_area();
    const int card_target_w = little_mode_ ? kLittleCardWidth : kMaxCardWidth;
    const int card_target_h = little_mode_ ? kLittleCardHeight : kMaxCardHeight;
    const int w = std::min(card_target_w + kCircleBtnSize + kCircleColGap + 16,
                           std::max(440, work.width() - 96));
    const int h =
        std::min(card_target_h + 16, std::max(360, work.height() - 96));
    params.bounds = gfx::Rect(work.x() + (work.width() - w) / 2,
                              work.y() + (work.height() - h) / 2, w, h);
  } else {
    params.bounds = contents_container_->GetBoundsInScreen();
  }
  widget_->SetColorModeOverride(palette_.dark
                                    ? ui::ColorProviderKey::ColorMode::kDark
                                    : ui::ColorProviderKey::ColorMode::kLight);
  widget_->Init(std::move(params));
  widget_observation_.Observe(widget_.get());

  const int card_radius = std::max(12, palette_.radius + 6);
  SkColor scrim_color = SkColorSetA(palette_.ground, 158);
  auto scrim = std::make_unique<PeekScrimView>(
      this, scrim_color, floating, static_cast<float>(card_radius),
      palette_.dark);
  scrim->SetPaintToLayer();
  scrim->layer()->SetFillsBoundsOpaquely(false);
  if (!floating) {
    scrim->layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(static_cast<float>(palette_.radius)));
    scrim->layer()->SetIsFastRoundedCorner(true);
  }

  auto card = std::make_unique<views::BoxLayoutView>();
  card->SetOrientation(views::BoxLayout::Orientation::kVertical);
  card->SetPaintToLayer();
  card->layer()->SetFillsBoundsOpaquely(false);
  card->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(static_cast<float>(card_radius)));
  card->layer()->SetIsFastRoundedCorner(true);
#if BUILDFLAG(IS_MAC)
  card->SetBackground(views::CreateRoundedRectBackground(
      floating ? SkColorSetA(palette_.raised, palette_.dark ? 42 : 68)
               : palette_.raised,
      card_radius));
#else
  card->SetBackground(
      views::CreateRoundedRectBackground(palette_.raised, card_radius));
#endif
  card->SetBorder(
      views::CreateRoundedRectBorder(1, card_radius, palette_.line));

  auto *header = card->AddChildView(std::make_unique<views::BoxLayoutView>());
  header->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  header->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  header->SetBetweenChildSpacing(8);
  header->SetPreferredSize(gfx::Size(0, kHeaderHeight));
  header->SetInsideBorderInsets(gfx::Insets::VH(0, 10));
  header->SetBorder(views::CreateSolidSidedBorder(gfx::Insets::TLBR(0, 0, 1, 0),
                                                  palette_.line));

  if (little_mode_) {
    back_btn_ = header->AddChildView(std::make_unique<PeekNavButton>(
        base::BindRepeating(
            [](base::WeakPtr<AssPeekWidget> self) {
              if (self && self->peek_contents_ &&
                  self->peek_contents_->GetController().CanGoBack()) {
                self->peek_contents_->GetController().GoBack();
              }
            },
            weak_factory_.GetWeakPtr()),
        palette_, PeekNavButton::Kind::kBack, u"Back"));
    forward_btn_ = header->AddChildView(std::make_unique<PeekNavButton>(
        base::BindRepeating(
            [](base::WeakPtr<AssPeekWidget> self) {
              if (self && self->peek_contents_ &&
                  self->peek_contents_->GetController().CanGoForward()) {
                self->peek_contents_->GetController().GoForward();
              }
            },
            weak_factory_.GetWeakPtr()),
        palette_, PeekNavButton::Kind::kForward, u"Forward"));
    reload_btn_ = header->AddChildView(std::make_unique<PeekNavButton>(
        base::BindRepeating(
            [](base::WeakPtr<AssPeekWidget> self) {
              if (!self || !self->peek_contents_) {
                return;
              }
              if (self->peek_contents_->IsLoading()) {
                self->peek_contents_->Stop();
              } else {
                self->peek_contents_->GetController().Reload(
                    content::ReloadType::NORMAL, false);
              }
            },
            weak_factory_.GetWeakPtr()),
        palette_, PeekNavButton::Kind::kReload, u"Reload"));
  }

  if (!profile_->IsOffTheRecord()) {
    auto space_btn = std::make_unique<PeekSpacePillButton>(
        base::BindRepeating(&AssPeekWidget::OpenSpaceSelectorMenu,
                            weak_factory_.GetWeakPtr()),
        palette_);
    space_btn_ = header->AddChildView(std::move(space_btn));
    RefreshSpaceButtonLabel();
  }

  if (little_mode_) {
    auto field = std::make_unique<views::Textfield>();
    field->SetController(this);
    field->SetBackgroundEnabled(false);
    field->SetBackgroundColor(SK_ColorTRANSPARENT);
    field->SetBorder(nullptr);
    field->SetTextColorId(ui::kColorLabelForeground);
    field->SetPlaceholderText(u"Search or enter address\u2026");
    field->GetViewAccessibility().SetName(u"Little Ass address bar");
    url_field_ = header->AddChildView(std::move(field));
    header->SetFlexForView(url_field_, 1);
  } else {
    url_label_ =
        header->AddChildView(std::make_unique<views::Label>(FormatPeekUrl(url)));
    url_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    url_label_->SetElideBehavior(gfx::ELIDE_MIDDLE);
    url_label_->SetEnabledColor(palette_.muted);
    url_label_->SetAutoColorReadabilityEnabled(false);
    header->SetFlexForView(url_label_, 1);
  }

  auto web_view = std::make_unique<views::WebView>(profile_);
  web_view->SetWebContents(peek_contents_.get());
  web_view_ = card->AddChildView(std::move(web_view));
  card->SetFlexForView(web_view_, 1);

  auto actions = std::make_unique<views::BoxLayoutView>();
  actions->SetOrientation(views::BoxLayout::Orientation::kVertical);
  actions->SetBetweenChildSpacing(10);
  actions->AddChildView(std::make_unique<PeekCircleButton>(
      base::BindRepeating(&AssPeekWidget::PostDismiss,
                          weak_factory_.GetWeakPtr()),
      palette_, PeekCircleButton::IconKind::kClose, u"Close Peek (Esc)"));
  actions->AddChildView(std::make_unique<PeekCircleButton>(
      base::BindRepeating(&AssPeekWidget::PostPromoteToTab,
                          weak_factory_.GetWeakPtr()),
      palette_, PeekCircleButton::IconKind::kExpand,
      u"Open as Full Tab (Cmd+O)"));
  actions->AddChildView(std::make_unique<PeekCircleButton>(
      base::BindRepeating(&AssPeekWidget::PostPromoteToSplitView,
                          weak_factory_.GetWeakPtr()),
      palette_, PeekCircleButton::IconKind::kSplit,
      u"Open in Split View (Cmd+Opt+O)"));

  card_view_ = scrim->AddChildView(std::move(card));
  card_shadow_ = std::make_unique<views::ViewDecoration>(card_view_);
  card_shadow_->SetShadow(/*elevation=*/16);
  card_shadow_->SetRoundedCornerRadius(card_radius);
  actions_view_ = scrim->AddChildView(std::move(actions));
  scrim->SetParts(card_view_, actions_view_);

  scrim_view_ = widget_->SetContentsView(std::move(scrim));
  views::View *root_ptr = scrim_view_;
  if (web_view_->holder()) {
    const float br = static_cast<float>(std::max(1, card_radius - 1));
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(0.0f, 0.0f, br, br));
  }
  ApplyWebBackground();
  SyncBoundsToContainer();
  widget_->LayoutRootViewIfNecessary();
  views::Widget *parent_w =
      contents_container_ ? contents_container_->GetWidget() : nullptr;
  RevealConfig reveal_cfg;
  reveal_cfg.duration = base::Milliseconds(kPeekEnterDurationMs);
  reveal_helper_.Prepare(root_ptr, parent_w, reveal_cfg);

  if (views::FocusManager *fm = widget_->GetFocusManager()) {
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE),
                            ui::AcceleratorManager::kNormalPriority, this);
#if BUILDFLAG(IS_MAC)
    constexpr int kMod = ui::EF_COMMAND_DOWN;
#else
    constexpr int kMod = ui::EF_CONTROL_DOWN;
#endif
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_O, kMod),
                            ui::AcceleratorManager::kNormalPriority, this);
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_O, kMod | ui::EF_ALT_DOWN),
                            ui::AcceleratorManager::kNormalPriority, this);
  }

  if (floating) {
    widget_->Show();
#if BUILDFLAG(IS_MAC)
    ActivateFloatingPeekWindowMac(widget_->GetNativeWindow());
    if (little_mode_) {
      EnableMovableByBackgroundMac(widget_->GetNativeWindow());
    }
#endif
  } else {
    widget_->Show();
    widget_->Activate();
  }
  UpdateUrlBar();
  if (little_mode_ && url_field_ && ass_webui::IsAssBlankStartUrl(url)) {
    url_field_->RequestFocus();
  } else {
    web_view_->RequestFocus();
    peek_contents_->Focus();
  }
}

void AssPeekWidget::PromoteToTab() { PromoteInternal(/*in_split=*/false); }

void AssPeekWidget::PromoteToSplitView() { PromoteInternal(/*in_split=*/true); }

void AssPeekWidget::PromoteInternal(bool in_split) {
  if (closing_ || !profile_ || !peek_contents_) {
    return;
  }
  closing_ = true;

  BrowserWindowInterface *target_browser = browser_;
  const bool was_floating = (browser_ == nullptr);
  if (!target_browser) {
    target_browser =
        ProfileBrowserCollection::GetForProfile(profile_)->FindTabbedBrowser();
    if (!target_browser) {
      target_browser = CreateBrowserWindow(
          BrowserWindowCreateParams(profile_, /*from_user_gesture=*/true));
    }
  }
  if (!target_browser || !target_browser->GetTabStripModel()) {
    CloseForBrowser(browser_);
    if (was_floating)
      CloseFloating();
    return;
  }

  favicon_observation_.Reset();
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
  }
  Observe(nullptr);
  peek_contents_->SetDelegate(nullptr);

  const GURL promoted_url = peek_contents_->GetVisibleURL().is_valid()
                                ? peek_contents_->GetVisibleURL()
                                : peek_contents_->GetLastCommittedURL();

  TabStripModel *model = target_browser->GetTabStripModel();
  if (!profile_->IsOffTheRecord() && !target_space_id_.empty()) {
    ass_webui::SwitchBrowserToSpace(target_browser, target_space_id_);
  }
  content::WebContents *base_wc =
      in_split ? model->GetActiveWebContents() : nullptr;

  int insert_at = model->active_index() != TabStripModel::kNoTab
                      ? model->active_index() + 1
                      : model->count();
  content::WebContents *raw_wc = peek_contents_.get();
  model->InsertWebContentsAt(insert_at, std::move(peek_contents_),
                             AddTabTypes::ADD_ACTIVE);

  content::WebContents *final_wc = raw_wc;
  if (!profile_->IsOffTheRecord() && !target_space_id_.empty()) {
    final_wc = ass_webui::MoveOrAssignTabToSpace(
        target_browser, model->GetIndexOfWebContents(raw_wc), target_space_id_,
        nullptr, /*switch_space=*/true);
  }
  if (!final_wc) {
    final_wc = raw_wc;
  }

  // Ensure Retina favicon is attached, fetched, and pushed to sidebar.
  favicon::CreateContentFaviconDriverForWebContents(final_wc);
  if (auto *driver = favicon::ContentFaviconDriver::FromWebContents(final_wc)) {
    const GURL fetch_url = final_wc->GetLastCommittedURL().is_valid()
                               ? final_wc->GetLastCommittedURL()
                               : promoted_url;
    if (!driver->FaviconIsValid() && fetch_url.SchemeIsHTTPOrHTTPS()) {
      driver->FetchFavicon(fetch_url, /*is_same_document=*/false);
    }
  }
  if (final_wc &&
      model->GetIndexOfWebContents(final_wc) != TabStripModel::kNoTab) {
    model->UpdateWebContentsState(final_wc, TabChangeType::kAll);
  }

  if (in_split && base_wc) {
    int base_idx = model->GetIndexOfWebContents(base_wc);
    int new_idx = model->GetIndexOfWebContents(final_wc);
    if (base_idx != TabStripModel::kNoTab && new_idx != TabStripModel::kNoTab &&
        base_idx != new_idx) {
      if (std::optional<split_tabs::SplitTabId> existing =
              model->GetSplitForTab(base_idx)) {
        model->RemoveSplit(*existing);
        base_idx = model->GetIndexOfWebContents(base_wc);
        new_idx = model->GetIndexOfWebContents(final_wc);
      }
      if (base_idx != TabStripModel::kNoTab &&
          new_idx != TabStripModel::kNoTab && base_idx != new_idx) {
        if (model->IsTabPinned(base_idx)) {
          model->SetTabPinned(base_idx, false);
          base_idx = model->GetIndexOfWebContents(base_wc);
          new_idx = model->GetIndexOfWebContents(final_wc);
        }
        model->AddToNewSplit(
            {base_idx, new_idx},
            split_tabs::SplitTabVisualData(
                split_tabs::SplitTabLayout::kSideBySide),
            split_tabs::SplitTabCreatedSource::kLinkContextMenu);
        if (int act = model->GetIndexOfWebContents(final_wc);
            act != TabStripModel::kNoTab) {
          model->ActivateTabAt(act);
        }
      }
    }
  }

  if (was_floating && target_browser->GetWindow()) {
    target_browser->GetWindow()->Activate();
  }
  if (was_floating) {
    CloseFloating();
  } else {
    CloseForBrowser(browser_);
  }
}

void AssPeekWidget::Dismiss() {
  if (closing_) {
    return;
  }
  closing_ = true;
  close_timer_.Stop();
  views::View *root = widget_ ? widget_->GetContentsView() : nullptr;
  if (!root || !root->layer()) {
    FinishDismiss();
    return;
  }
  const bool rich = gfx::Animation::ShouldRenderRichAnimation();
  const base::TimeDelta dur =
      base::Milliseconds(rich ? kPeekExitDurationMs : 100);
  {
    ui::Layer *layer = root->layer();
    ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
    settings.SetPreemptionStrategy(
        ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
    settings.SetTransitionDuration(dur);
    settings.SetTweenType(gfx::Tween::EASE_OUT_3);
    layer->SetOpacity(0.0f);
  }
  if (rich && card_view_ && card_view_->layer()) {
    const gfx::Rect bounds = card_view_->GetLocalBounds();
    if (!bounds.IsEmpty()) {
      ui::Layer *card_layer = card_view_->layer();
      ui::ScopedLayerAnimationSettings settings(card_layer->GetAnimator());
      settings.SetPreemptionStrategy(
          ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
      settings.SetTransitionDuration(dur);
      settings.SetTweenType(gfx::Tween::EASE_OUT_3);
      card_layer->SetTransform(
          gfx::GetScaleTransform(bounds.CenterPoint(), 0.96f));
    }
  }
  close_timer_.Start(FROM_HERE, dur + base::Milliseconds(10),
                     base::BindOnce(&AssPeekWidget::FinishDismiss,
                                    weak_factory_.GetWeakPtr()));
}

void AssPeekWidget::FinishDismiss() {
  if (erased_) {
    return;
  }
  if (browser_) {
    CloseForBrowser(browser_);
  } else {
    CloseFloating();
  }
}

void AssPeekWidget::PostPromoteToTab() {
  if (closing_) {
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssPeekWidget::PromoteToTab, weak_factory_.GetWeakPtr()));
}

void AssPeekWidget::PostPromoteToSplitView() {
  if (closing_) {
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&AssPeekWidget::PromoteToSplitView,
                                weak_factory_.GetWeakPtr()));
}

void AssPeekWidget::PostDismiss() {
  if (closing_) {
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AssPeekWidget::Dismiss, weak_factory_.GetWeakPtr()));
}

void AssPeekWidget::RenderViewReady() { ApplyWebBackground(); }

void AssPeekWidget::DidStartNavigation(
    content::NavigationHandle *navigation_handle) {
  if (!navigation_handle || !navigation_handle->IsInPrimaryMainFrame()) {
    return;
  }
  const GURL &nav_url = navigation_handle->GetURL();
  const bool allowed = little_mode_ ? IsAllowedLittleAssUrl(nav_url)
                                    : IsAllowedAdoptedInitialUrl(nav_url);
  if (!allowed) {
    PostDismiss();
    return;
  }
  if (profile_ && !profile_->IsOffTheRecord() && nav_url.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ass_webui::ResolveAirTrafficSpace(profile_, nav_url);
        atc_space && !atc_space->empty() && *atc_space != target_space_id_) {
      target_space_id_ = *atc_space;
      RefreshSpaceButtonLabel();
    }
  }
  UpdateUrlBar();
}

void AssPeekWidget::DidFinishNavigation(
    content::NavigationHandle *navigation_handle) {
  ApplyWebBackground();
  if (navigation_handle && navigation_handle->IsInPrimaryMainFrame()) {
    UpdateUrlBar();
  }
}

void AssPeekWidget::DidFirstVisuallyNonEmptyPaint() {
  reveal_helper_.OnFirstVisualPaint();
}

void AssPeekWidget::LoadProgressChanged(double progress) { UpdateUrlBar(); }

content::KeyboardEventProcessingResult AssPeekWidget::PreHandleKeyboardEvent(
    content::WebContents *source, const input::NativeWebKeyboardEvent &event) {
  if (event.GetType() == blink::WebInputEvent::Type::kRawKeyDown ||
      event.GetType() == blink::WebInputEvent::Type::kKeyDown) {
    const int mods = event.GetModifiers() & blink::WebInputEvent::kKeyModifiers;
    if (event.windows_key_code == ui::VKEY_ESCAPE && mods == 0) {
      PostDismiss();
      return content::KeyboardEventProcessingResult::HANDLED;
    }
    const bool primary_mod =
#if BUILDFLAG(IS_MAC)
        (mods & blink::WebInputEvent::kMetaKey) != 0 &&
        (mods & (blink::WebInputEvent::kControlKey |
                 blink::WebInputEvent::kShiftKey)) == 0;
#else
        (mods & blink::WebInputEvent::kControlKey) != 0 &&
        (mods & (blink::WebInputEvent::kMetaKey |
                 blink::WebInputEvent::kShiftKey)) == 0;
#endif
    if (event.windows_key_code == ui::VKEY_O && primary_mod) {
      if ((mods & blink::WebInputEvent::kAltKey) != 0) {
        PostPromoteToSplitView();
      } else {
        PostPromoteToTab();
      }
      return content::KeyboardEventProcessingResult::HANDLED;
    }
  }
  return content::KeyboardEventProcessingResult::NOT_HANDLED;
}

bool AssPeekWidget::HandleKeyboardEvent(
    content::WebContents *source, const input::NativeWebKeyboardEvent &event) {
  if (event.GetType() == blink::WebInputEvent::Type::kRawKeyDown ||
      event.GetType() == blink::WebInputEvent::Type::kKeyDown) {
    const int mods = event.GetModifiers() & blink::WebInputEvent::kKeyModifiers;
    if (event.windows_key_code == ui::VKEY_ESCAPE && mods == 0) {
      PostDismiss();
      return true;
    }
    const bool primary_mod =
#if BUILDFLAG(IS_MAC)
        (mods & blink::WebInputEvent::kMetaKey) != 0 &&
        (mods & (blink::WebInputEvent::kControlKey |
                 blink::WebInputEvent::kShiftKey)) == 0;
#else
        (mods & blink::WebInputEvent::kControlKey) != 0 &&
        (mods & (blink::WebInputEvent::kMetaKey |
                 blink::WebInputEvent::kShiftKey)) == 0;
#endif
    if (event.windows_key_code == ui::VKEY_O && primary_mod) {
      if ((mods & blink::WebInputEvent::kAltKey) != 0) {
        PostPromoteToSplitView();
      } else {
        PostPromoteToTab();
      }
      return true;
    }
  }
  return unhandled_keyboard_event_handler_.HandleKeyboardEvent(
      event, widget_ ? widget_->GetFocusManager() : nullptr);
}

content::WebContents *AssPeekWidget::OpenURLFromTab(
    content::WebContents *, const content::OpenURLParams &params,
    base::OnceCallback<void(content::NavigationHandle &)>) {
  if (!peek_contents_ || params.url.is_empty() ||
      !IsAllowedPeekUrl(params.url)) {
    return nullptr;
  }
  content::NavigationController::LoadURLParams load_params(params.url);
  load_params.referrer = params.referrer;
  load_params.transition_type = params.transition;
  load_params.extra_headers = params.extra_headers;
  peek_contents_->GetController().LoadURLWithParams(load_params);
  return peek_contents_.get();
}

void AssPeekWidget::CloseContents(content::WebContents *) { PostDismiss(); }

void AssPeekWidget::RunFileChooser(
    content::RenderFrameHost *render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams &params) {
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                   params);
}

void AssPeekWidget::OnViewBoundsChanged(views::View *) {
  SyncBoundsToContainer();
}

void AssPeekWidget::OnViewIsDeleting(views::View *) {
  container_observation_.Reset();
  contents_container_ = nullptr;
  FinishDismiss();
}

void AssPeekWidget::OnWidgetDestroying(views::Widget *) {
  widget_observation_.Reset();
  close_timer_.Stop();
  reveal_helper_.Reset();
  profile_observation_.Reset();
  container_observation_.Reset();
  card_shadow_.reset();
  space_menu_runner_.reset();
  space_menu_model_.reset();
  favicon_observation_.Reset();
  if (widget_ && widget_->GetFocusManager()) {
    widget_->GetFocusManager()->UnregisterAccelerators(this);
  }
  if (scrim_view_) {
    scrim_view_->DetachOwner();
    scrim_view_ = nullptr;
  }
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  card_view_ = nullptr;
  actions_view_ = nullptr;
  space_btn_ = nullptr;
  url_label_ = nullptr;
  Observe(nullptr);
  if (peek_contents_) {
    peek_contents_->SetDelegate(nullptr);
  }
  peek_contents_.reset();
  if (widget_) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
  if (!erased_) {
    erased_ = true;
    closing_ = true;
    BrowserWindowInterface *browser = browser_;
    browser_ = nullptr;
    profile_ = nullptr;
    contents_container_ = nullptr;
    if (browser) {
      ActivePeekWidgets().erase(browser);
    } else {
      ActiveFloatingPeek().reset();
    }
  }
}

void AssPeekWidget::OnProfileWillBeDestroyed(Profile *profile) {
  profile_observation_.Reset();
  profile_ = nullptr;
  if (browser_) {
    CloseForBrowser(browser_);
  } else {
    CloseFloating();
  }
}

bool AssPeekWidget::AcceleratorPressed(const ui::Accelerator &accelerator) {
  if (accelerator.key_code() == ui::VKEY_ESCAPE) {
    PostDismiss();
    return true;
  }
  if (accelerator.key_code() == ui::VKEY_O &&
      (accelerator.IsCmdDown() || accelerator.IsCtrlDown())) {
    if (accelerator.IsAltDown()) {
      PostPromoteToSplitView();
    } else {
      PostPromoteToTab();
    }
    return true;
  }
  return false;
}

bool AssPeekWidget::CanHandleAccelerators() const {
  return !closing_ && widget_ && widget_->IsVisible();
}

void AssPeekWidget::ApplyWebBackground() {
  if (peek_contents_) {
    ApplyWebContentsBackingColor(peek_contents_.get(),
                                 palette_.dark ? palette_.page : SK_ColorWHITE);
  }
}

void AssPeekWidget::SyncBoundsToContainer() {
  if (widget_ && contents_container_) {
    widget_->SetBounds(contents_container_->GetBoundsInScreen());
  }
}

void AssPeekWidget::OpenSpaceSelectorMenu() {
  if (!profile_ || !profile_->GetPrefs() || !space_btn_ || !widget_) {
    return;
  }
  space_menu_runner_.reset();
  space_menu_model_ = std::make_unique<ui::SimpleMenuModel>(this);
  menu_space_ids_.clear();

  const base::ListValue spaces =
      ass_webui::LoadSpacesList(profile_->GetPrefs());
  int idx = 0;
  for (const base::Value &entry : spaces) {
    const base::DictValue *sp = entry.GetIfDict();
    const std::string *id = sp ? sp->FindString("id") : nullptr;
    const std::string *name = sp ? sp->FindString("name") : nullptr;
    if (!id || id->empty()) {
      continue;
    }
    menu_space_ids_.push_back(*id);
    space_menu_model_->AddCheckItem(
        kSpaceMenuBaseId + idx,
        base::UTF8ToUTF16(name && !name->empty() ? *name : *id));
    ++idx;
  }
  if (menu_space_ids_.empty()) {
    return;
  }
  space_menu_runner_ = std::make_unique<views::MenuRunner>(
      space_menu_model_.get(), views::MenuRunner::COMBOBOX);
  space_menu_runner_->RunMenuAt(
      widget_.get(), nullptr, space_btn_->GetBoundsInScreen(),
      views::MenuAnchorPosition::kTopLeft, ui::mojom::MenuSourceType::kMouse);
}

void AssPeekWidget::RefreshSpaceButtonLabel() {
  if (!space_btn_ || !profile_) {
    return;
  }
  const std::string name =
      ResolveSpaceDisplayName(profile_->GetPrefs(), target_space_id_);
  static_cast<PeekSpacePillButton *>(space_btn_.get())->SetSpaceName(name);
}

bool AssPeekWidget::IsCommandIdChecked(int command_id) const {
  const int idx = command_id - kSpaceMenuBaseId;
  return idx >= 0 && idx < static_cast<int>(menu_space_ids_.size()) &&
         menu_space_ids_[idx] == target_space_id_;
}

void AssPeekWidget::ExecuteCommand(int command_id, int /*event_flags*/) {
  const int idx = command_id - kSpaceMenuBaseId;
  if (idx < 0 || idx >= static_cast<int>(menu_space_ids_.size())) {
    return;
  }
  target_space_id_ = menu_space_ids_[idx];
  RefreshSpaceButtonLabel();
}

void AssPeekWidget::OnFaviconUpdated(favicon::FaviconDriver *,
                                     NotificationIconType, const GURL &, bool,
                                     const gfx::Image &) {
  // Intentionally observed so ContentFaviconDriver stays active until
  // promoted to TabStripModel.
}

void AssPeekWidget::UpdateUrlBar() {
  if (!peek_contents_) {
    return;
  }
  if (back_btn_) {
    back_btn_->SetEnabled(peek_contents_->GetController().CanGoBack());
  }
  if (forward_btn_) {
    forward_btn_->SetEnabled(peek_contents_->GetController().CanGoForward());
  }
  GURL url = peek_contents_->GetVisibleURL();
  if (url.is_empty() || url.IsAboutBlank()) {
    if (content::NavigationEntry *pending =
            peek_contents_->GetController().GetPendingEntry()) {
      if (pending->GetVirtualURL().is_valid()) {
        url = pending->GetVirtualURL();
      }
    }
  }
  if (url_field_ && !url_field_->HasFocus()) {
    if (ass_webui::IsAssBlankStartUrl(url) || url.IsAboutBlank()) {
      url_field_->SetText(std::u16string());
    } else if (url.is_valid()) {
      url_field_->SetText(FormatPeekUrl(url));
    }
  }
  if (url_label_) {
    if (url.is_empty() || url.IsAboutBlank()) {
      url_label_->SetText(u"Loading\u2026");
    } else {
      url_label_->SetText(FormatPeekUrl(url));
    }
  }
}

bool AssPeekWidget::HandleKeyEvent(views::Textfield *sender,
                                   const ui::KeyEvent &key_event) {
  if (sender != url_field_ || key_event.type() != ui::EventType::kKeyPressed ||
      key_event.key_code() != ui::VKEY_RETURN || !peek_contents_ ||
      !profile_) {
    return false;
  }
  const std::string raw = base::UTF16ToUTF8(url_field_->GetText());
  GURL target = ass_webui::ResolveNavigationUrl(raw, profile_);
  ass_webui::AssWebUIController::HandleAssURLRewrite(&target, profile_);
  if (!target.is_valid() || !IsAllowedLittleAssUrl(target)) {
    return true;
  }
  if (!profile_->IsOffTheRecord() && target.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ass_webui::ResolveAirTrafficSpace(profile_, target);
        atc_space && !atc_space->empty()) {
      target_space_id_ = *atc_space;
      RefreshSpaceButtonLabel();
    }
  }
  content::NavigationController::LoadURLParams load_params(target);
  load_params.transition_type = ui::PAGE_TRANSITION_TYPED;
  peek_contents_->GetController().LoadURLWithParams(load_params);
  web_view_->RequestFocus();
  peek_contents_->Focus();
  return true;
}

// ---- PeekAltClickTracker ---------------------------------------------------

PeekAltClickTracker::PeekAltClickTracker(BrowserWindowInterface *browser)
    : browser_(browser) {}

PeekAltClickTracker::~PeekAltClickTracker() {
  input_observation_.Reset();
  rwh_observation_.Reset();
}

void PeekAltClickTracker::OnTargetURLUpdated(content::WebContents *source,
                                             const GURL &url) {
  if (source && source != web_contents()) {
    input_observation_.Reset();
    rwh_observation_.Reset();
    Observe(source);
    ObserveCurrentRwh();
  }
  hovered_url_ = url;
}

void PeekAltClickTracker::ObserveCurrentRwh() {
  input_observation_.Reset();
  rwh_observation_.Reset();
  content::WebContents *wc = web_contents();
  if (!wc || wc->IsBeingDestroyed()) {
    return;
  }
  content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame();
  content::RenderWidgetHost *rwh = rfh ? rfh->GetRenderWidgetHost() : nullptr;
  if (!rwh) {
    return;
  }
  rwh_observation_.Observe(rwh);
  input_observation_.Observe(rwh);
}

void PeekAltClickTracker::RenderFrameHostChanged(content::RenderFrameHost *,
                                                 content::RenderFrameHost *) {
  hovered_url_ = GURL();
  mod_down_ = false;
  ObserveCurrentRwh();
}

void PeekAltClickTracker::WebContentsDestroyed() {
  input_observation_.Reset();
  rwh_observation_.Reset();
  hovered_url_ = GURL();
  mod_down_ = false;
}

void PeekAltClickTracker::RenderWidgetHostDestroyed(
    content::RenderWidgetHost *host) {
  if (input_observation_.IsObservingSource(host)) {
    input_observation_.Reset();
  }
  if (rwh_observation_.IsObservingSource(host)) {
    rwh_observation_.Reset();
  }
}

bool PeekAltClickTracker::IsPeekEnabled() const {
  if (!browser_ || !browser_->GetProfile()) {
    return false;
  }
  const PrefService *prefs = browser_->GetProfile()->GetPrefs();
  return !prefs || prefs->GetBoolean(ass_webui::kPrefPeekEnabled);
}

void PeekAltClickTracker::OnInputEvent(const content::RenderWidgetHost &,
                                       const blink::WebInputEvent &event,
                                       InputEventSource) {
  const blink::WebInputEvent::Type type = event.GetType();
  if (type != blink::WebInputEvent::Type::kMouseDown &&
      type != blink::WebInputEvent::Type::kMouseUp) {
    return;
  }
  const auto &me = static_cast<const blink::WebMouseEvent &>(event);
  if (me.button != blink::WebMouseEvent::Button::kLeft) {
    mod_down_ = false;
    return;
  }
  const int mods = me.GetModifiers();
  const bool alt_only = (mods & blink::WebInputEvent::kAltKey) != 0 &&
                        (mods & (blink::WebInputEvent::kShiftKey |
                                 blink::WebInputEvent::kControlKey |
                                 blink::WebInputEvent::kMetaKey)) == 0;
  const bool shift_only = (mods & blink::WebInputEvent::kShiftKey) != 0 &&
                          (mods & (blink::WebInputEvent::kAltKey |
                                   blink::WebInputEvent::kControlKey |
                                   blink::WebInputEvent::kMetaKey)) == 0;
  const bool peek_mod = alt_only || shift_only;
  if (type == blink::WebInputEvent::Type::kMouseDown) {
    mod_down_ = peek_mod;
    mod_down_pos_ = me.PositionInWidget();
    return;
  }
  const bool was_clean_click =
      !mod_down_ ||
      (me.PositionInWidget() - mod_down_pos_).LengthSquared() <= 64.0f;
  mod_down_ = false;
  if (!peek_mod || !was_clean_click || !IsPeekEnabled()) {
    return;
  }
  last_mod_click_time_ = base::TimeTicks::Now();
  if (IsAllowedPeekUrl(hovered_url_)) {
    suppressed_url_ = hovered_url_;
    suppressed_until_ = last_mod_click_time_ + base::Seconds(2);
    const GURL peek_url = hovered_url_;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&PeekAltClickTracker::PostShowPeek,
                                  weak_factory_.GetWeakPtr(), peek_url));
  }
}

void PeekAltClickTracker::PostShowPeek(const GURL &url) {
  if (!browser_ || !IsPeekEnabled()) {
    return;
  }
  AssPeekWidget::ShowForBrowser(browser_, nullptr, url);
}

bool PeekAltClickTracker::ShouldInterceptDownload(const GURL &url) {
  if (!IsPeekEnabled()) {
    return false;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (suppressed_url_.is_valid() && url == suppressed_url_ &&
      now <= suppressed_until_) {
    suppressed_url_ = GURL();
    suppressed_until_ = base::TimeTicks();
    return true;
  }
  if (!last_mod_click_time_.is_null() &&
      now <= last_mod_click_time_ + base::Seconds(2) && IsAllowedPeekUrl(url)) {
    last_mod_click_time_ = base::TimeTicks();
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&PeekAltClickTracker::PostShowPeek,
                                  weak_factory_.GetWeakPtr(), url));
    return true;
  }
  return false;
}

bool PeekAltClickTracker::ShouldInterceptOpenUrl(
    content::WebContents *source, const GURL &url,
    WindowOpenDisposition disposition, ui::PageTransition transition) {
  if (!IsPeekEnabled() || !IsAllowedPeekUrl(url)) {
    return false;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  const bool recent_mod_click = !last_mod_click_time_.is_null() &&
                                now <= last_mod_click_time_ + base::Seconds(2);
  const bool new_tab_link =
      source && source->GetVisibleURL().SchemeIsHTTPOrHTTPS() &&
      !ui::PageTransitionCoreTypeIs(transition, ui::PAGE_TRANSITION_TYPED) &&
      !ui::PageTransitionCoreTypeIs(transition,
                                    ui::PAGE_TRANSITION_AUTO_BOOKMARK) &&
      (disposition == WindowOpenDisposition::kNewForegroundTab ||
       disposition == WindowOpenDisposition::kNewWindow ||
       disposition == WindowOpenDisposition::kNewPopup);
  if ((suppressed_url_.is_valid() && url == suppressed_url_ &&
       now <= suppressed_until_) ||
      new_tab_link ||
      (recent_mod_click &&
       (disposition == WindowOpenDisposition::kNewWindow ||
        disposition == WindowOpenDisposition::kNewForegroundTab ||
        disposition == WindowOpenDisposition::kNewBackgroundTab))) {
    suppressed_url_ = GURL();
    suppressed_until_ = base::TimeTicks();
    last_mod_click_time_ = base::TimeTicks();
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&PeekAltClickTracker::PostShowPeek,
                                  weak_factory_.GetWeakPtr(), url));
    return true;
  }
  return false;
}

content::WebContents *PeekAltClickTracker::MaybeInterceptNewContents(
    content::WebContents *source,
    std::unique_ptr<content::WebContents> &new_contents, const GURL &target_url,
    WindowOpenDisposition disposition, bool user_gesture) {
  if (!browser_ || !IsPeekEnabled() || !user_gesture || !new_contents ||
      !source || !source->GetVisibleURL().SchemeIsHTTPOrHTTPS() ||
      !IsAllowedAdoptedInitialUrl(target_url)) {
    return nullptr;
  }
  if (disposition != WindowOpenDisposition::kNewForegroundTab &&
      disposition != WindowOpenDisposition::kNewWindow &&
      disposition != WindowOpenDisposition::kNewPopup) {
    return nullptr;
  }
  return AssPeekWidget::ShowAdoptedForBrowser(browser_, new_contents,
                                              target_url);
}

} // namespace ass_sidebar
