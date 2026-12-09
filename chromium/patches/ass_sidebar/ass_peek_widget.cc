// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_peek_widget.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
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
#include "content/public/browser/security_principal.h"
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
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/ui_base_types.h"
#include "ui/color/color_provider_key.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_animator.h"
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
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/transform.h"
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
#include "ui/views/view_targeter.h"
#include "ui/views/view_targeter_delegate.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

constexpr int kMaxModalCardWidth = 1160;
constexpr int kMaxModalCardHeight = 800;
constexpr int kMinPersistedFloatingWidth = 480;
constexpr int kMinPersistedFloatingHeight = 480;
constexpr int kMinCardWidth = 360;
constexpr int kMinCardHeight = 280;
constexpr float kModalSqueezeScaleX = 0.015f;
constexpr float kModalSqueezeScaleY = 0.035f;
constexpr int kHeaderHeight = 38;
constexpr int kCircleVisualSize = 35;
constexpr int kCircleBtnSize = 40;
constexpr int kCircleColGap = 14;
constexpr int kFloatPadX = 28;
constexpr int kFloatPadTop = 24;
constexpr int kFloatPadBottom = 34;
constexpr int kResizeOuterHalo = 10;
constexpr int kResizeInnerBand = 7;
constexpr int kResizeTopHeaderInner = 5;
constexpr int kResizeCornerBand = 20;
constexpr int kSpaceMenuBaseId = 2400;

#if BUILDFLAG(IS_MAC)
constexpr int kEdgeNone = kPeekResizeEdgeNone;
constexpr int kEdgeLeft = kPeekResizeEdgeLeft;
constexpr int kEdgeRight = kPeekResizeEdgeRight;
constexpr int kEdgeTop = kPeekResizeEdgeTop;
constexpr int kEdgeBottom = kPeekResizeEdgeBottom;
#else
enum ResizeEdgeMask : int {
  kEdgeNone = 0,
  kEdgeLeft = 1 << 0,
  kEdgeRight = 1 << 1,
  kEdgeTop = 1 << 2,
  kEdgeBottom = 1 << 3,
};
#endif

bool IsInvisibleTestWindowMode() {
  const char *env_val = std::getenv("ASS_TEST_WINDOW");
  return env_val && std::string_view(env_val) == "invisible";
}

gfx::Rect GetUntransformedContainerBoundsInScreen(const views::View *container) {
  if (!container) {
    return gfx::Rect();
  }
  if (const views::View *parent = container->parent()) {
    gfx::Point origin = container->bounds().origin();
    if (parent->GetMirrored()) {
      origin.set_x(container->GetMirroredX());
    }
    views::View::ConvertPointToScreen(parent, &origin);
    return gfx::Rect(origin, container->size());
  }
  return container->GetBoundsInScreen();
}

SkColor ComputePeekScrimColor(const SidebarPalette &palette) {
  return palette.dark ? SkColorSetA(palette.ground, 168)
                      : SkColorSetA(palette.ink, 96);
}

float EvalCubicBezierCoord(float p1, float p2, float u) {
  const float inv = 1.0f - u;
  return 3.0f * inv * inv * u * p1 + 3.0f * inv * u * u * p2 + u * u * u;
}

float SolveCubicBezier(float x1, float y1, float x2, float y2, float t) {
  if (t <= 0.0f) {
    return 0.0f;
  }
  if (t >= 1.0f) {
    return 1.0f;
  }
  float lo = 0.0f;
  float hi = 1.0f;
  float u = t;
  for (int i = 0; i < 14; ++i) {
    u = 0.5f * (lo + hi);
    if (EvalCubicBezierCoord(x1, x2, u) < t) {
      lo = u;
    } else {
      hi = u;
    }
  }
  return EvalCubicBezierCoord(y1, y2, u);
}

bool SamePartitionConfig(
    const std::optional<content::StoragePartitionConfig> &a,
    const std::optional<content::StoragePartitionConfig> &b) {
  if (a.has_value() != b.has_value()) {
    return false;
  }
  if (!a.has_value()) {
    return true;
  }
  return a->partition_domain() == b->partition_domain() &&
         a->partition_name() == b->partition_name() &&
         a->in_memory() == b->in_memory();
}

bool ShouldUseDefaultPartitionForPeek(const GURL &url) {
  return url.SchemeIs(content::kChromeUIScheme) ||
         url.SchemeIs(content::kChromeDevToolsScheme) || url.IsAboutBlank();
}

int HitTestCardEdges(const gfx::Rect &card, const gfx::Point &pt,
                     bool allow_top_header_strip) {
  if (card.IsEmpty()) {
    return kEdgeNone;
  }
  gfx::Rect outer = card;
  outer.Inset(-kResizeOuterHalo);
  if (!outer.Contains(pt)) {
    return kEdgeNone;
  }
  const bool near_left = pt.x() >= card.x() - kResizeOuterHalo &&
                         pt.x() <= card.x() + kResizeInnerBand;
  const bool near_right = pt.x() >= card.right() - kResizeInnerBand &&
                          pt.x() <= card.right() + kResizeOuterHalo;
  const bool near_top =
      allow_top_header_strip
          ? (pt.y() >= card.y() - kResizeOuterHalo &&
             pt.y() <= card.y() + kResizeTopHeaderInner)
          : (pt.y() >= card.y() - kResizeOuterHalo &&
             pt.y() <= card.y() + kResizeInnerBand);
  const bool near_bottom = pt.y() >= card.bottom() - kResizeInnerBand &&
                           pt.y() <= card.bottom() + kResizeOuterHalo;
  const bool corner_left = pt.x() <= card.x() + kResizeCornerBand;
  const bool corner_right = pt.x() >= card.right() - kResizeCornerBand;
  const bool corner_top = pt.y() <= card.y() + kResizeCornerBand;
  const bool corner_bottom = pt.y() >= card.bottom() - kResizeCornerBand;

  int mask = kEdgeNone;
  if (near_left || (corner_left && (near_top || near_bottom))) {
    mask |= kEdgeLeft;
  }
  if (near_right || (corner_right && (near_top || near_bottom))) {
    mask |= kEdgeRight;
  }
  if (near_top || (corner_top && (near_left || near_right))) {
    mask |= kEdgeTop;
  }
  if (near_bottom || (corner_bottom && (near_left || near_right))) {
    mask |= kEdgeBottom;
  }
  return mask;
}

gfx::Rect ApplyResizeEdgeDelta(const gfx::Rect &start, int edge, int dx, int dy,
                               int max_w, int max_h, int min_l, int min_t,
                               int max_r, int max_b) {
  int l = start.x();
  int t = start.y();
  int r = start.right();
  int b = start.bottom();
  if (edge & kEdgeLeft) {
    const int lo = std::max(min_l, r - max_w);
    const int hi = r - kMinCardWidth;
    l = std::clamp(start.x() + dx, std::min(lo, hi), hi);
  } else if (edge & kEdgeRight) {
    const int lo = l + kMinCardWidth;
    const int hi = std::min(max_r, l + max_w);
    r = std::clamp(start.right() + dx, lo, std::max(lo, hi));
  }
  if (edge & kEdgeTop) {
    const int lo = std::max(min_t, b - max_h);
    const int hi = b - kMinCardHeight;
    t = std::clamp(start.y() + dy, std::min(lo, hi), hi);
  } else if (edge & kEdgeBottom) {
    const int lo = t + kMinCardHeight;
    const int hi = std::min(max_b, t + max_h);
    b = std::clamp(start.bottom() + dy, lo, std::max(lo, hi));
  }
  return gfx::Rect(l, t, r - l, b - t);
}

ui::Cursor CursorForResizeMask(int mask) {
  if ((mask == (kEdgeLeft | kEdgeTop)) || (mask == (kEdgeRight | kEdgeBottom))) {
    return ui::mojom::CursorType::kNorthWestSouthEastResize;
  }
  if ((mask == (kEdgeRight | kEdgeTop)) || (mask == (kEdgeLeft | kEdgeBottom))) {
    return ui::mojom::CursorType::kNorthEastSouthWestResize;
  }
  if (mask & (kEdgeLeft | kEdgeRight)) {
    return ui::mojom::CursorType::kEastWestResize;
  }
  if (mask & (kEdgeTop | kEdgeBottom)) {
    return ui::mojom::CursorType::kNorthSouthResize;
  }
  return ui::Cursor();
}

gfx::Rect ExpandCardToFloatingWindow(const gfx::Rect &card_bounds) {
  return gfx::Rect(card_bounds.x() - kFloatPadX, card_bounds.y() - kFloatPadTop,
                   card_bounds.width() + kFloatPadX * 2,
                   card_bounds.height() + kFloatPadTop + kFloatPadBottom);
}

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

// Compact monochrome Space dropdown button shown inside Peek's header bar or
// floating glass action column.
class PeekSpacePillButton : public views::Button {
  METADATA_HEADER(PeekSpacePillButton, views::Button)

public:
  PeekSpacePillButton(PressedCallback cb, const SidebarPalette &palette,
                      bool floating_glass = false)
      : views::Button(std::move(cb)),
        palette_(palette),
        floating_glass_(floating_glass) {
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
    SetSpaceName("Personal");
  }

  void SetSpaceName(std::string_view name) {
    label_ = base::UTF8ToUTF16(name);
    const std::u16string tip = u"Space: " + label_ + u" (Click to change)";
    SetTooltipText(tip);
    GetViewAccessibility().SetName(tip);
    RefreshPreferredSize();
    SchedulePaint();
  }

  void SetMaxWidth(int max_w) {
    const int clamped = std::max(kCircleBtnSize, max_w);
    if (max_width_ == clamped) {
      return;
    }
    max_width_ = clamped;
    RefreshPreferredSize();
    SchedulePaint();
  }

  bool is_floating_glass() const { return floating_glass_; }

  ui::Cursor GetCursor(const ui::MouseEvent &event) override {
    return ui::mojom::CursorType::kHand;
  }

  void UpdatePalette(const SidebarPalette &palette) {
    palette_ = palette;
    SchedulePaint();
  }

  void PaintButtonContents(gfx::Canvas *canvas) override {
    const gfx::RectF bounds(GetLocalBounds());
    const bool pressed = (GetState() == STATE_PRESSED);
    const bool hovered = (GetState() == STATE_HOVERED);

    if (floating_glass_) {
      constexpr float kOpticalInset =
          (kCircleBtnSize - kCircleVisualSize) / 2.0f;
      const bool compact_circle = width() < 58;
      gfx::RectF pill_rect =
          compact_circle
              ? gfx::RectF(kOpticalInset, kOpticalInset,
                           static_cast<float>(kCircleVisualSize),
                           static_cast<float>(kCircleVisualSize))
              : gfx::RectF(kOpticalInset, 6.0f,
                           std::max(32.0f, bounds.width() - kOpticalInset * 2.0f),
                           28.0f);
      if (pressed) {
        pill_rect.Inset(0.7f);
      }
      const float radius = pill_rect.height() / 2.0f;
      const uint8_t fill_alpha =
          pressed ? 245 : (hovered ? (palette_.dark ? 236 : 246)
                                   : (palette_.dark ? 204 : 228));
      cc::PaintFlags fill;
      fill.setAntiAlias(true);
      fill.setStyle(cc::PaintFlags::kFill_Style);
      fill.setColor(SkColorSetA(palette_.raised, fill_alpha));
      canvas->DrawRoundRect(pill_rect, radius, fill);

      if (hovered || pressed) {
        cc::PaintFlags tint;
        tint.setAntiAlias(true);
        tint.setStyle(cc::PaintFlags::kFill_Style);
        tint.setColor(pressed ? palette_.active : palette_.hover);
        canvas->DrawRoundRect(pill_rect, radius, tint);
      }

      cc::PaintFlags rim;
      rim.setAntiAlias(true);
      rim.setStyle(cc::PaintFlags::kStroke_Style);
      rim.setStrokeWidth(1.0f);
      rim.setColor(palette_.line);
      canvas->DrawRoundRect(pill_rect, radius, rim);

      cc::PaintFlags dot;
      dot.setAntiAlias(true);
      dot.setStyle(cc::PaintFlags::kFill_Style);
      dot.setColor(palette_.ink);
      if (compact_circle) {
        canvas->DrawCircle(
            gfx::PointF(pill_rect.CenterPoint().x() - 3.5f,
                        pill_rect.CenterPoint().y()),
            3.0f, dot);
      } else {
        canvas->DrawCircle(
            gfx::PointF(pill_rect.x() + 10.5f, pill_rect.CenterPoint().y()),
            2.8f, dot);
        const int tx = static_cast<int>(pill_rect.x() + 17.5f);
        const int tw = std::max(0, static_cast<int>(pill_rect.right() - 15.0f) - tx);
        const gfx::Rect text_rect(tx, static_cast<int>(pill_rect.y()), tw,
                                  static_cast<int>(pill_rect.height()));
        canvas->DrawStringRect(label_, gfx::FontList(), palette_.ink, text_rect);
      }

      cc::PaintFlags chev;
      chev.setAntiAlias(true);
      chev.setStyle(cc::PaintFlags::kStroke_Style);
      chev.setStrokeWidth(1.5f);
      chev.setStrokeCap(cc::PaintFlags::kRound_Cap);
      chev.setColor(palette_.muted);
      const float cx =
          compact_circle ? (pill_rect.CenterPoint().x() + 5.0f)
                         : (pill_rect.right() - 9.5f);
      const float cy = pill_rect.CenterPoint().y();
      canvas->DrawLine(gfx::PointF(cx - 2.4f, cy - 1.0f),
                       gfx::PointF(cx, cy + 1.4f), chev);
      canvas->DrawLine(gfx::PointF(cx, cy + 1.4f),
                       gfx::PointF(cx + 2.4f, cy - 1.0f), chev);
      return;
    }

    cc::PaintFlags bg;
    bg.setAntiAlias(true);
    bg.setStyle(cc::PaintFlags::kFill_Style);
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
  void RefreshPreferredSize() {
    const int text_w = gfx::GetStringWidth(label_, gfx::FontList());
    if (floating_glass_) {
      const int desired = std::clamp(text_w + 40, 68, 96);
      const int w =
          (max_width_ < 58) ? kCircleBtnSize : std::min(desired, max_width_);
      SetPreferredSize(gfx::Size(w, kCircleBtnSize));
    } else {
      SetPreferredSize(gfx::Size(std::clamp(text_w + 36, 68, 152), 24));
    }
    PreferredSizeChanged();
  }

  SidebarPalette palette_;
  bool floating_glass_ = false;
  int max_width_ = 96;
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
  enum class Kind { kBack, kForward, kReload, kClose, kExpand, kSplit };

  PeekNavButton(PressedCallback cb, const SidebarPalette &palette, Kind kind,
                const std::u16string &label)
      : views::Button(std::move(cb)), palette_(palette), kind_(kind) {
    SetPreferredSize(gfx::Size(24, 24));
    SetTooltipText(label);
    GetViewAccessibility().SetName(label);
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
  }

  void UpdatePalette(const SidebarPalette &palette) {
    palette_ = palette;
    SchedulePaint();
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
    switch (kind_) {
    case Kind::kBack: {
      canvas->DrawLine(gfx::PointF(cx + 2.0f, cy - 4.0f),
                       gfx::PointF(cx - 2.0f, cy), icon);
      canvas->DrawLine(gfx::PointF(cx - 2.0f, cy),
                       gfx::PointF(cx + 2.0f, cy + 4.0f), icon);
      break;
    }
    case Kind::kForward: {
      canvas->DrawLine(gfx::PointF(cx - 2.0f, cy - 4.0f),
                       gfx::PointF(cx + 2.0f, cy), icon);
      canvas->DrawLine(gfx::PointF(cx + 2.0f, cy),
                       gfx::PointF(cx - 2.0f, cy + 4.0f), icon);
      break;
    }
    case Kind::kReload: {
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
      break;
    }
    case Kind::kClose: {
      canvas->DrawLine(gfx::PointF(cx - 4.0f, cy - 4.0f),
                       gfx::PointF(cx + 4.0f, cy + 4.0f), icon);
      canvas->DrawLine(gfx::PointF(cx + 4.0f, cy - 4.0f),
                       gfx::PointF(cx - 4.0f, cy + 4.0f), icon);
      break;
    }
    case Kind::kExpand: {
      canvas->DrawLine(gfx::PointF(cx - 4.0f, cy + 4.0f),
                       gfx::PointF(cx + 4.0f, cy - 4.0f), icon);
      canvas->DrawLine(gfx::PointF(cx + 1.0f, cy - 4.0f),
                       gfx::PointF(cx + 4.0f, cy - 4.0f), icon);
      canvas->DrawLine(gfx::PointF(cx + 4.0f, cy - 4.0f),
                       gfx::PointF(cx + 4.0f, cy - 1.0f), icon);
      canvas->DrawLine(gfx::PointF(cx - 1.0f, cy + 4.0f),
                       gfx::PointF(cx - 4.0f, cy + 4.0f), icon);
      canvas->DrawLine(gfx::PointF(cx - 4.0f, cy + 4.0f),
                       gfx::PointF(cx - 4.0f, cy + 1.0f), icon);
      break;
    }
    case Kind::kSplit: {
      canvas->DrawRoundRect(gfx::RectF(cx - 5.0f, cy - 4.2f, 10.0f, 8.4f), 2.0f,
                            icon);
      canvas->DrawLine(gfx::PointF(cx, cy - 4.2f), gfx::PointF(cx, cy + 4.2f),
                       icon);
      break;
    }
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

// 35 px visual / 40 px hit-target floating circular glass action button
// (`×`, `⤢`, `◫`, `Copy link`).
class PeekCircleButton : public views::Button {
  METADATA_HEADER(PeekCircleButton, views::Button)

public:
  enum class IconKind { kClose, kExpand, kSplit, kCopyUrl };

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

  void UpdatePalette(const SidebarPalette &palette) {
    palette_ = palette;
    SchedulePaint();
  }

  void SetCopied(bool copied) {
    if (copied_ == copied) {
      return;
    }
    copied_ = copied;
    const std::u16string tip = copied_ ? u"Copied link" : u"Copy link";
    SetTooltipText(tip);
    GetViewAccessibility().SetName(tip);
    SchedulePaint();
  }

  void PaintButtonContents(gfx::Canvas *canvas) override {
    const gfx::RectF bounds(GetLocalBounds());
    const gfx::PointF center = bounds.CenterPoint();
    const bool pressed = (GetState() == STATE_PRESSED);
    const bool hovered = (GetState() == STATE_HOVERED);
    const float base_r = (kCircleVisualSize / 2.0f) - 0.5f;
    const float r = pressed ? (base_r * 0.96f) : base_r;

    const uint8_t fill_alpha =
        pressed ? 245 : (hovered ? (palette_.dark ? 236 : 246)
                                 : (palette_.dark ? 204 : 228));
    cc::PaintFlags fill;
    fill.setAntiAlias(true);
    fill.setStyle(cc::PaintFlags::kFill_Style);
    fill.setColor(SkColorSetA(palette_.raised, fill_alpha));
    canvas->DrawCircle(center, r, fill);

    if (hovered || pressed) {
      cc::PaintFlags tint;
      tint.setAntiAlias(true);
      tint.setStyle(cc::PaintFlags::kFill_Style);
      tint.setColor(pressed ? palette_.active : palette_.hover);
      canvas->DrawCircle(center, r, tint);
    }

    cc::PaintFlags stroke;
    stroke.setAntiAlias(true);
    stroke.setStyle(cc::PaintFlags::kStroke_Style);
    stroke.setStrokeWidth(1.0f);
    stroke.setColor(palette_.line);
    canvas->DrawCircle(center, r, stroke);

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
    case IconKind::kCopyUrl: {
      if (copied_) {
        icon.setStrokeWidth(1.7f);
        canvas->DrawLine(gfx::PointF(cx - 4.2f, cy + 0.4f),
                         gfx::PointF(cx - 1.2f, cy + 3.4f), icon);
        canvas->DrawLine(gfx::PointF(cx - 1.2f, cy + 3.4f),
                         gfx::PointF(cx + 4.4f, cy - 3.2f), icon);
      } else {
        // Two overlapping rounded copy sheets.
        canvas->DrawRoundRect(gfx::RectF(cx - 1.8f, cy - 2.0f, 6.4f, 7.2f),
                              1.4f, icon);
        canvas->DrawLine(gfx::PointF(cx - 4.6f, cy + 1.6f),
                         gfx::PointF(cx - 4.6f, cy - 4.0f), icon);
        canvas->DrawLine(gfx::PointF(cx - 4.6f, cy - 4.0f),
                         gfx::PointF(cx - 3.4f, cy - 5.2f), icon);
        canvas->DrawLine(gfx::PointF(cx - 3.4f, cy - 5.2f),
                         gfx::PointF(cx + 1.6f, cy - 5.2f), icon);
      }
      break;
    }
    }
  }

private:
  SidebarPalette palette_;
  IconKind kind_;
  bool copied_ = false;
};

BEGIN_METADATA(PeekCircleButton)
END_METADATA

} // namespace

// Scrim view filling the active WebContents bounds with centered Peek card and
// floating circular glass action column at the card's top-right edge.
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

  bool OnMousePressed(const ui::MouseEvent &event) override {
    if (!owner_ || floating_) {
      return false;
    }
    if (card_) {
      gfx::Rect card_halo = card_->bounds();
      card_halo.Inset(-kResizeOuterHalo);
      if (card_halo.Contains(event.location())) {
        return false;
      }
    }
    if (actions_ && actions_->bounds().Contains(event.location())) {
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
      const int card_w = std::max(kMinCardWidth, width() - kFloatPadX * 2);
      const int card_h =
          std::max(kMinCardHeight, height() - kFloatPadTop - kFloatPadBottom);
      card_->SetBounds(kFloatPadX, kFloatPadTop, card_w, card_h);
      card_->DeprecatedLayoutImmediately();
      if (web_view_ && web_view_->holder()) {
        web_view_->holder()->DeprecatedLayoutImmediately();
      }
      if (actions_) {
        actions_->SetVisible(false);
        actions_->SetBounds(0, 0, 0, 0);
      }
      if (resize_overlay_) {
        resize_overlay_->SetBounds(0, 0, width(), height());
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
    gfx::Rect target_bounds;
    if (const std::optional<gfx::Rect> &custom =
            owner_ ? owner_->CustomModalCardBounds() : std::nullopt;
        custom.has_value()) {
      const int max_w = std::max(kMinCardWidth, width() - 48 - action_gutter);
      const int max_h = std::max(kMinCardHeight, height() - 48);
      const int cw = std::clamp(custom->width(), kMinCardWidth, max_w);
      const int ch = std::clamp(custom->height(), kMinCardHeight, max_h);
      const int cx = std::clamp(custom->x(), 24,
                                std::max(24, width() - 24 - action_gutter - cw));
      const int cy = std::clamp(custom->y(), 24, std::max(24, height() - 24 - ch));
      target_bounds = gfx::Rect(cx, cy, cw, ch);
    } else {
      const int avail_w = std::max(kMinCardWidth, width() - 64 - action_gutter);
      const int avail_h = std::max(kMinCardHeight, height() - 56);
      const int pct_w = static_cast<int>(std::lround(width() * 0.87));
      const int pct_h = static_cast<int>(std::lround(height() * 0.88));
      const int card_w =
          std::clamp(pct_w, kMinCardWidth, std::min(kMaxModalCardWidth, avail_w));
      const int card_h =
          std::clamp(pct_h, kMinCardHeight, std::min(kMaxModalCardHeight, avail_h));
      const int total_w = card_w + action_gutter;
      const int card_x = std::max(24, (width() - total_w) / 2);
      const int card_y = std::max(24, (height() - card_h) / 2);
      target_bounds = gfx::Rect(card_x, card_y, card_w, card_h);
    }

    gfx::Rect card_bounds = target_bounds;
    const float scale = owner_ ? owner_->BloomScale() : 1.0f;
    const float dy = owner_ ? owner_->BloomOffsetY() : 0.0f;
    if (std::abs(scale - 1.0f) > 0.0005f || std::abs(dy) > 0.1f) {
      const int bw = std::max(
          kMinCardWidth / 2,
          static_cast<int>(std::lround(target_bounds.width() * scale)));
      const int bh = std::max(
          kMinCardHeight / 2,
          static_cast<int>(std::lround(target_bounds.height() * scale)));
      const int bx = target_bounds.x() + (target_bounds.width() - bw) / 2;
      const int by = target_bounds.y() + (target_bounds.height() - bh) / 2 +
                     static_cast<int>(std::lround(dy));
      card_bounds = gfx::Rect(bx, by, bw, bh);
    }
    card_->SetBoundsRect(card_bounds);
    card_->DeprecatedLayoutImmediately();
    if (web_view_ && web_view_->holder()) {
      web_view_->holder()->DeprecatedLayoutImmediately();
    }

    if (actions_) {
      actions_->SetVisible(true);
      const int right_gutter =
          std::max(kCircleBtnSize, width() - card_bounds.right() - kCircleColGap - 10);
      if (space_btn_ &&
          static_cast<PeekSpacePillButton *>(space_btn_.get())->is_floating_glass()) {
        static_cast<PeekSpacePillButton *>(space_btn_.get())
            ->SetMaxWidth(std::min(96, right_gutter));
      }
      const gfx::Size apref = actions_->GetPreferredSize();
      const int ax = std::min(card_bounds.right() + kCircleColGap - 2,
                              std::max(10, width() - apref.width() - 10));
      const int ay = std::clamp(card_bounds.y() + 2, 12,
                                std::max(12, height() - apref.height() - 12));
      actions_->SetBounds(ax, ay, std::max(kCircleBtnSize, apref.width()),
                          apref.height());
    }
    if (resize_overlay_) {
      resize_overlay_->SetBounds(0, 0, width(), height());
    }
  }

  void SetParts(views::View *card, views::View *actions,
                views::View *resize_overlay, views::WebView *web_view,
                views::Button *space_btn) {
    card_ = card;
    actions_ = actions;
    resize_overlay_ = resize_overlay;
    web_view_ = web_view;
    space_btn_ = space_btn;
  }

  void SetVisualAppearance(float card_radius, bool dark) {
    card_radius_ = card_radius;
    dark_ = dark;
  }

  void DetachOwner() {
    owner_ = nullptr;
    card_ = nullptr;
    actions_ = nullptr;
    resize_overlay_ = nullptr;
    web_view_ = nullptr;
    space_btn_ = nullptr;
  }

private:
  raw_ptr<AssPeekWidget> owner_;
  bool floating_ = false;
  float card_radius_ = 16.0f;
  bool dark_ = false;
  raw_ptr<views::View> card_ = nullptr;
  raw_ptr<views::View> actions_ = nullptr;
  raw_ptr<views::View> resize_overlay_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<views::Button> space_btn_ = nullptr;
};

BEGIN_METADATA(AssPeekWidget, PeekScrimView)
END_METADATA

// Transparent top-most hit-test overlay claiming ONLY the 8 resize edges/corners
// around `card_` (plus the floating Little Ass header drag blank area) so both
// floating and modal Peek cards resize smoothly 1:1 without stealing button or
// Space pill clicks.
class AssPeekWidget::PeekResizeOverlay : public views::View,
                                         public views::ViewTargeterDelegate {
  METADATA_HEADER(PeekResizeOverlay, views::View)

public:
  PeekResizeOverlay(AssPeekWidget *owner, views::View *card,
                    views::View *header, bool floating, float card_radius,
                    SkColor halo_ink)
      : owner_(owner), card_(card), header_(header), floating_(floating),
        card_radius_(card_radius), halo_ink_(halo_ink) {
    SetEventTargeter(std::make_unique<views::ViewTargeter>(this));
  }

  void Detach() {
    owner_ = nullptr;
    card_ = nullptr;
    header_ = nullptr;
  }

  void SetHaloAppearance(float card_radius, SkColor halo_ink) {
    card_radius_ = card_radius;
    halo_ink_ = halo_ink;
    SchedulePaint();
  }

  void OnPaint(gfx::Canvas *canvas) override {
    if (!floating_ || !card_ || card_->bounds().IsEmpty()) {
      return;
    }
    // Paint a nearly imperceptible 10 px hit-target halo around `card_` while
    // keeping outer NSWindow corners at alpha 0 so macOS WindowServer delivers
    // edge/corner hover and drag events to the translucent Little Ass window.
    gfx::RectF halo_rect(card_->bounds());
    halo_rect.Inset(-static_cast<float>(kResizeOuterHalo));
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setColor(SkColorSetA(halo_ink_, 3));
    canvas->DrawRoundRect(halo_rect, card_radius_ + kResizeOuterHalo, flags);
  }

  bool DoesIntersectRect(const views::View *target,
                         const gfx::Rect &rect) const override {
    if (target != this || !owner_ || !card_) {
      return false;
    }
    const gfx::Point pt = rect.CenterPoint();
    if (owner_->IsHeaderInteractiveControlAt(pt)) {
      return false;
    }
    if (HitTestCardEdges(card_->bounds(), pt,
                         /*allow_top_header_strip=*/header_ != nullptr) !=
        kEdgeNone) {
      return true;
    }
    if (floating_ && header_) {
      gfx::Point header_screen = pt;
      views::View::ConvertPointToScreen(this, &header_screen);
      if (header_->GetBoundsInScreen().Contains(header_screen) &&
          !owner_->IsHeaderInteractiveControlAt(pt)) {
        return true;
      }
    }
    return false;
  }

  ui::Cursor GetCursor(const ui::MouseEvent &event) override {
    if (!card_) {
      return ui::Cursor();
    }
    if (active_edge_ != kEdgeNone) {
      return CursorForResizeMask(active_edge_);
    }
    const int mask = HitTestCardEdges(
        card_->bounds(), event.location(),
        /*allow_top_header_strip=*/header_ != nullptr);
    if (mask != kEdgeNone) {
      return CursorForResizeMask(mask);
    }
    return ui::Cursor();
  }

  bool OnMousePressed(const ui::MouseEvent &event) override {
    if (!event.IsOnlyLeftMouseButton() || !owner_ || !card_) {
      return false;
    }
    const int edge = HitTestCardEdges(
        card_->bounds(), event.location(),
        /*allow_top_header_strip=*/header_ != nullptr);
    if (edge != kEdgeNone) {
      owner_->CompleteEnterBloomNow();
      dragging_ = true;
      moving_window_ = false;
      active_edge_ = edge;
      drag_start_cursor_ = display::Screen::Get()->GetCursorScreenPoint();
      drag_start_card_screen_ = card_->GetBoundsInScreen();
      drag_start_card_local_ = card_->bounds();
      return true;
    }
    if (floating_ && header_) {
      gfx::Point screen_pt = event.location();
      views::View::ConvertPointToScreen(this, &screen_pt);
      if (header_->GetBoundsInScreen().Contains(screen_pt) &&
          !owner_->IsHeaderInteractiveControlAt(event.location())) {
        dragging_ = true;
        moving_window_ = true;
        active_edge_ = kEdgeNone;
        drag_start_cursor_ = display::Screen::Get()->GetCursorScreenPoint();
        drag_start_card_screen_ = card_->GetBoundsInScreen();
        drag_start_card_local_ = card_->bounds();
        return true;
      }
    }
    return false;
  }

  bool OnMouseDragged(const ui::MouseEvent &event) override {
    if (!dragging_ || !owner_) {
      return false;
    }
    const gfx::Point cur = display::Screen::Get()->GetCursorScreenPoint();
    const int dx = cur.x() - drag_start_cursor_.x();
    const int dy = cur.y() - drag_start_cursor_.y();
    if (moving_window_ && floating_) {
      gfx::Rect moved = drag_start_card_screen_;
      moved.Offset(dx, dy);
      owner_->CommitFloatingCardBounds(moved, /*persist=*/false);
      return true;
    }
    if (active_edge_ == kEdgeNone) {
      return false;
    }
    if (floating_) {
      gfx::Rect next = ApplyResizeEdgeDelta(
          drag_start_card_screen_, active_edge_, dx, dy,
          /*max_w=*/2400, /*max_h=*/1800, /*min_l=*/-16000, /*min_t=*/-16000,
          /*max_r=*/16000, /*max_b=*/16000);
      owner_->CommitFloatingCardBounds(next, /*persist=*/false);
    } else if (const views::View *scrim = parent()) {
      const int gutter = kCircleBtnSize + kCircleColGap;
      const int max_w = std::max(kMinCardWidth, scrim->width() - 48 - gutter);
      const int max_h = std::max(kMinCardHeight, scrim->height() - 48);
      gfx::Rect next = ApplyResizeEdgeDelta(
          drag_start_card_local_, active_edge_, dx, dy, max_w, max_h,
          /*min_l=*/24, /*min_t=*/24,
          /*max_r=*/std::max(24 + kMinCardWidth, scrim->width() - 24 - gutter),
          /*max_b=*/std::max(24 + kMinCardHeight, scrim->height() - 24));
      owner_->CommitModalCardBounds(next);
    }
    return true;
  }

  void OnMouseReleased(const ui::MouseEvent &event) override {
    FinishDrag(/*persist=*/true);
  }

  void OnMouseCaptureLost() override { FinishDrag(/*persist=*/false); }

private:
  void FinishDrag(bool persist) {
    if (!dragging_) {
      return;
    }
    dragging_ = false;
    if (persist && owner_ && floating_ && card_) {
      owner_->CommitFloatingCardBounds(card_->GetBoundsInScreen(),
                                       /*persist=*/true);
    }
    moving_window_ = false;
    active_edge_ = kEdgeNone;
  }

  raw_ptr<AssPeekWidget> owner_;
  raw_ptr<views::View> card_;
  raw_ptr<views::View> header_;
  bool floating_ = false;
  float card_radius_ = 16.0f;
  SkColor halo_ink_ = SK_ColorBLACK;
  bool dragging_ = false;
  bool moving_window_ = false;
  int active_edge_ = kEdgeNone;
  gfx::Point drag_start_cursor_;
  gfx::Rect drag_start_card_screen_;
  gfx::Rect drag_start_card_local_;
};

BEGIN_METADATA(AssPeekWidget, PeekResizeOverlay)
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
  if (auto it = ActivePeekWidgets().find(browser);
      it != ActivePeekWidgets().end() && it->second &&
      it->second->contents_container_ == resolved_container) {
    it->second->preserve_container_exit_animation_ = true;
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
  if (auto it = ActivePeekWidgets().find(browser);
      it != ActivePeekWidgets().end() && it->second &&
      it->second->contents_container_ == resolved_container) {
    it->second->preserve_container_exit_animation_ = true;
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
  palette_ = SidebarPalette::FromPrefsAndSpace(prefs, target_space_id_,
                                               system_dark, is_private);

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
  bloom_timer_.Stop();
  copy_feedback_timer_.Stop();
  close_timer_.Stop();
#if BUILDFLAG(IS_MAC)
  resize_monitor_mac_.Detach();
#endif
  reveal_helper_.Reset();
  profile_observation_.Reset();
  container_observation_.Reset();
  card_shadow_.reset();
  space_menu_runner_.reset();
  space_menu_model_.reset();
  favicon_observation_.Reset();
  if (resize_overlay_) {
    resize_overlay_->Detach();
    resize_overlay_ = nullptr;
  }
  if (scrim_view_) {
    scrim_view_->DetachOwner();
    scrim_view_ = nullptr;
  }
  if (web_view_) {
    web_view_->SetWebContents(nullptr);
    web_view_ = nullptr;
  }
  actions_view_ = nullptr;
  header_view_ = nullptr;
  floating_header_actions_.clear();
  back_btn_ = nullptr;
  forward_btn_ = nullptr;
  reload_btn_ = nullptr;
  space_btn_ = nullptr;
  copy_url_btn_ = nullptr;
  url_label_ = nullptr;
  url_field_ = nullptr;
  card_view_ = nullptr;
  Observe(nullptr);
  if (!preserve_container_exit_animation_) {
    ResetContainerSqueezeImmediate();
  }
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
  initial_url_ = url;
  const bool floating = (contents_container_ == nullptr);
  const bool has_header = little_mode_ || floating;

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
    int card_w = std::clamp(
        static_cast<int>(std::lround(work.width() * 0.56f)), 640, 880);
    int card_h = std::clamp(
        static_cast<int>(std::lround(work.height() * 0.80f)), 620, 860);
    if (little_mode_ && profile_ && !profile_->IsOffTheRecord() &&
        profile_->GetPrefs() &&
        profile_->GetPrefs()->FindPreference(ass_webui::kPrefLittleAssBounds)) {
      const base::DictValue &saved =
          profile_->GetPrefs()->GetDict(ass_webui::kPrefLittleAssBounds);
      if (std::optional<int> sw = saved.FindInt("w");
          sw && *sw >= kMinPersistedFloatingWidth) {
        card_w = *sw;
      }
      if (std::optional<int> sh = saved.FindInt("h");
          sh && *sh >= kMinPersistedFloatingHeight) {
        card_h = *sh;
      }
    }
    const int max_cw = std::max(kMinCardWidth, work.width() - kFloatPadX * 2 - 48);
    const int max_ch = std::max(
        kMinCardHeight, work.height() - kFloatPadTop - kFloatPadBottom - 48);
    card_w = std::clamp(card_w, kMinCardWidth, max_cw);
    card_h = std::clamp(card_h, kMinCardHeight, max_ch);
    const gfx::Rect card_rect(work.x() + (work.width() - card_w) / 2,
                              work.y() + (work.height() - card_h) / 2, card_w,
                              card_h);
    params.bounds = ExpandCardToFloatingWindow(card_rect);
  } else {
    params.bounds = GetUntransformedContainerBoundsInScreen(contents_container_);
  }
  widget_->SetColorModeOverride(palette_.dark
                                    ? ui::ColorProviderKey::ColorMode::kDark
                                    : ui::ColorProviderKey::ColorMode::kLight);
  widget_->Init(std::move(params));
#if BUILDFLAG(IS_MAC)
  if (floating) {
    widget_->SetZOrderLevel(ui::ZOrderLevel::kFloatingWindow);
    widget_->SetActivationIndependence(true);
  }
#endif
  widget_observation_.Observe(widget_.get());

  const int card_radius = (!floating && !little_mode_)
                              ? std::max(16, palette_.radius + 6)
                              : std::max(12, palette_.radius + 6);
  const SkColor scrim_color = ComputePeekScrimColor(palette_);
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

  if (has_header) {
    auto *header = card->AddChildView(std::make_unique<views::BoxLayoutView>());
    header_view_ = header;
    header->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    header->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    header->SetBetweenChildSpacing(8);
    header->SetPreferredSize(gfx::Size(0, kHeaderHeight));
    header->SetInsideBorderInsets(gfx::Insets::VH(0, 10));
    header->SetBorder(views::CreateSolidSidedBorder(
        gfx::Insets::TLBR(0, 0, 1, 0), palette_.line));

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
          palette_, /*floating_glass=*/false);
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
      url_label_ = header->AddChildView(
          std::make_unique<views::Label>(FormatPeekUrl(url)));
      url_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
      url_label_->SetElideBehavior(gfx::ELIDE_MIDDLE);
      url_label_->SetEnabledColor(palette_.muted);
      url_label_->SetAutoColorReadabilityEnabled(false);
      header->SetFlexForView(url_label_, 1);
    }

    if (floating) {
      auto *right_acts =
          header->AddChildView(std::make_unique<views::BoxLayoutView>());
      right_acts->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      right_acts->SetCrossAxisAlignment(
          views::BoxLayout::CrossAxisAlignment::kCenter);
      right_acts->SetBetweenChildSpacing(4);
      floating_header_actions_.push_back(
          right_acts->AddChildView(std::make_unique<PeekNavButton>(
              base::BindRepeating(&AssPeekWidget::PostPromoteToSplitView,
                                  weak_factory_.GetWeakPtr()),
              palette_, PeekNavButton::Kind::kSplit,
              u"Open in Split View (Cmd+Opt+O)")));
      floating_header_actions_.push_back(
          right_acts->AddChildView(std::make_unique<PeekNavButton>(
              base::BindRepeating(&AssPeekWidget::PostPromoteToTab,
                                  weak_factory_.GetWeakPtr()),
              palette_, PeekNavButton::Kind::kExpand,
              u"Open as Full Tab (Cmd+O)")));
      floating_header_actions_.push_back(
          right_acts->AddChildView(std::make_unique<PeekNavButton>(
              base::BindRepeating(&AssPeekWidget::PostDismiss,
                                  weak_factory_.GetWeakPtr()),
              palette_, PeekNavButton::Kind::kClose, u"Close (Esc)")));
    }
  }

  auto web_view = std::make_unique<views::WebView>(profile_);
  web_view->SetWebContents(peek_contents_.get());
  web_view_ = card->AddChildView(std::move(web_view));
  card->SetFlexForView(web_view_, 1);

  std::unique_ptr<views::BoxLayoutView> actions;
  if (!floating) {
    actions = std::make_unique<views::BoxLayoutView>();
    actions->SetOrientation(views::BoxLayout::Orientation::kVertical);
    actions->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kStart);
    actions->SetBetweenChildSpacing(4);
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
    copy_url_btn_ = actions->AddChildView(std::make_unique<PeekCircleButton>(
        base::BindRepeating(&AssPeekWidget::CopyCurrentUrl,
                            weak_factory_.GetWeakPtr()),
        palette_, PeekCircleButton::IconKind::kCopyUrl, u"Copy link"));
    if (!profile_->IsOffTheRecord()) {
      auto space_btn = std::make_unique<PeekSpacePillButton>(
          base::BindRepeating(&AssPeekWidget::OpenSpaceSelectorMenu,
                              weak_factory_.GetWeakPtr()),
          palette_, /*floating_glass=*/true);
      space_btn_ = actions->AddChildView(std::move(space_btn));
      RefreshSpaceButtonLabel();
    }
  }

  card_view_ = scrim->AddChildView(std::move(card));
  card_shadow_ = std::make_unique<views::ViewDecoration>(card_view_);
  card_shadow_->SetShadow(/*elevation=*/floating ? 8 : 16);
  card_shadow_->SetRoundedCornerRadius(card_radius);
  actions_view_ = actions ? scrim->AddChildView(std::move(actions)) : nullptr;
  resize_overlay_ = scrim->AddChildView(std::make_unique<PeekResizeOverlay>(
      this, card_view_, header_view_, floating,
      static_cast<float>(card_radius), palette_.ink));
  scrim->SetParts(card_view_, actions_view_, resize_overlay_, web_view_,
                  space_btn_);

  scrim_view_ = widget_->SetContentsView(std::move(scrim));
  views::View *root_ptr = scrim_view_;
  SyncWebViewCornerRadii();
  ApplyWebBackground();
  SyncBoundsToContainer();

  const bool rich = gfx::Animation::ShouldRenderRichAnimation();
  if (!floating && rich) {
    bloom_current_scale_ = 0.93f;
    bloom_current_dy_ = 10.0f;
    PrepareContainerSqueeze();
  } else {
    bloom_current_scale_ = 1.0f;
    bloom_current_dy_ = 0.0f;
    squeeze_current_p_ = 0.0f;
  }

  widget_->LayoutRootViewIfNecessary();
  views::Widget *parent_w =
      contents_container_ ? contents_container_->GetWidget() : nullptr;
  RevealConfig reveal_cfg;
  reveal_cfg.duration = base::Milliseconds(
      !floating ? kPeekScrimFadeInMs : (little_mode_ ? 200 : 180));
  reveal_cfg.reveal_immediately = true;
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
    fm->RegisterAccelerator(ui::Accelerator(ui::VKEY_W, kMod),
                            ui::AcceleratorManager::kNormalPriority, this);
  }

  const bool invisible_test = IsInvisibleTestWindowMode();
  if (floating) {
#if BUILDFLAG(IS_MAC)
    PrepareFloatingPeekWindowMac(widget_->GetNativeWindow());
    if (invisible_test) {
      widget_->ShowInactive();
    } else {
      widget_->Show();
      ActivateFloatingPeekWindowMac(widget_->GetNativeWindow());
    }
#else
    if (invisible_test) {
      widget_->ShowInactive();
    } else {
      widget_->Show();
    }
#endif
  } else {
    if (invisible_test) {
      widget_->ShowInactive();
    } else {
      widget_->Show();
      widget_->Activate();
    }
  }

  if (reveal_cfg.reveal_immediately) {
    reveal_helper_.OnFirstVisualPaint();
  }
  if (!floating && rich) {
    StartCardBloom(/*target_scale=*/1.0f, /*target_dy=*/0.0f,
                   /*target_squeeze_p=*/1.0f,
                   base::Milliseconds(kPeekEnterDurationMs),
                   /*exiting=*/false);
  }

#if BUILDFLAG(IS_MAC)
  resize_monitor_mac_.Attach(
      widget_->GetNativeWindow(),
      base::BindRepeating(&AssPeekWidget::HandleMacMouseIntercept,
                          weak_factory_.GetWeakPtr()));
#endif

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
  bloom_timer_.Stop();
  copy_feedback_timer_.Stop();
  close_timer_.Stop();
#if BUILDFLAG(IS_MAC)
  resize_monitor_mac_.Detach();
  ClearPreviousExternalAppMac();
#endif

  const gfx::Transform promote_from_tx =
      (browser_ != nullptr) ? DetachContainerTransformForPromote()
                            : gfx::Transform();
  base::WeakPtr<AssPeekWidget> self_weak = weak_factory_.GetWeakPtr();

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

  if (!self_weak) {
    return;
  }
  if (!was_floating) {
    StartContainerPromoteExitAnimation(promote_from_tx);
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
  copy_feedback_timer_.Stop();
  close_timer_.Stop();
  views::View *root = widget_ ? widget_->GetContentsView() : nullptr;
  if (!root || !root->layer()) {
    bloom_timer_.Stop();
    ResetContainerSqueezeImmediate();
    FinishDismiss();
    return;
  }
  const bool floating = (contents_container_ == nullptr);
  const bool rich = gfx::Animation::ShouldRenderRichAnimation();
  const int exit_ms = rich ? kPeekExitDurationMs : 100;
  const base::TimeDelta dur = base::Milliseconds(exit_ms);

#if BUILDFLAG(IS_MAC)
  if (floating) {
    gfx::Rect end_win = widget_->GetWindowBoundsInScreen();
    if (rich) {
      end_win.Offset(0, 6);
    }
    SetWindowFrameAndAlphaMac(widget_->GetNativeWindow(), end_win, 0.0f,
                              exit_ms);
  } else {
    SetWindowAlphaMac(widget_->GetNativeWindow(), 0.0f, exit_ms);
    if (rich) {
      StartCardBloom(/*target_scale=*/0.95f, /*target_dy=*/6.0f,
                     /*target_squeeze_p=*/0.0f, dur,
                     /*exiting=*/true);
    } else {
      ResetContainerSqueezeImmediate();
    }
  }
#else
  {
    ui::Layer *layer = root->layer();
    ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
    settings.SetPreemptionStrategy(
        ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
    settings.SetTransitionDuration(dur);
    settings.SetTweenType(gfx::Tween::EASE_OUT_3);
    layer->SetOpacity(0.0f);
  }
  if (!floating && rich) {
    StartCardBloom(/*target_scale=*/0.95f, /*target_dy=*/6.0f,
                   /*target_squeeze_p=*/0.0f, dur,
                   /*exiting=*/true);
  } else if (!floating) {
    ResetContainerSqueezeImmediate();
  }
#endif
  close_timer_.Start(FROM_HERE, dur + base::Milliseconds(16),
                     base::BindOnce(&AssPeekWidget::FinishDismiss,
                                    weak_factory_.GetWeakPtr()));
}

void AssPeekWidget::FinishDismiss() {
  if (erased_) {
    return;
  }
  ResetContainerSqueezeImmediate();
  if (browser_) {
    CloseForBrowser(browser_);
  } else {
#if BUILDFLAG(IS_MAC)
    if (widget_ && !IsInvisibleTestWindowMode()) {
      RestorePreviousExternalAppMac(widget_->GetNativeWindow());
    }
#endif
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
  if (!space_manually_selected_ && profile_ && !profile_->IsOffTheRecord() &&
      nav_url.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ass_webui::ResolveAirTrafficSpace(profile_, nav_url);
        atc_space && !atc_space->empty() && *atc_space != target_space_id_) {
      const std::optional<content::StoragePartitionConfig> cur_cfg =
          ass_webui::PartitionConfigForSpace(profile_, target_space_id_);
      const std::optional<content::StoragePartitionConfig> atc_cfg =
          ass_webui::PartitionConfigForSpace(profile_, *atc_space);
      if (SamePartitionConfig(cur_cfg, atc_cfg)) {
        target_space_id_ = *atc_space;
        RefreshSpaceButtonLabel();
      }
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
    if (event.windows_key_code == ui::VKEY_W && primary_mod &&
        (mods & blink::WebInputEvent::kAltKey) == 0) {
      PostDismiss();
      return content::KeyboardEventProcessingResult::HANDLED;
    }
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
    if (event.windows_key_code == ui::VKEY_W && primary_mod &&
        (mods & blink::WebInputEvent::kAltKey) == 0) {
      PostDismiss();
      return true;
    }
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
  if (container_squeeze_enabled_ && squeeze_current_p_ > 0.0005f) {
    ApplyContainerSqueeze(squeeze_current_p_);
  }
}

void AssPeekWidget::OnViewIsDeleting(views::View *) {
  container_observation_.Reset();
  contents_container_ = nullptr;
  container_squeeze_enabled_ = false;
  FinishDismiss();
}

void AssPeekWidget::OnWidgetDestroying(views::Widget *) {
  widget_observation_.Reset();
  bloom_timer_.Stop();
  if (!preserve_container_exit_animation_) {
    ResetContainerSqueezeImmediate();
  }
  copy_feedback_timer_.Stop();
  close_timer_.Stop();
#if BUILDFLAG(IS_MAC)
  resize_monitor_mac_.Detach();
#endif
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
  if (resize_overlay_) {
    resize_overlay_->Detach();
    resize_overlay_ = nullptr;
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
  header_view_ = nullptr;
  floating_header_actions_.clear();
  actions_view_ = nullptr;
  space_btn_ = nullptr;
  copy_url_btn_ = nullptr;
  url_label_ = nullptr;
  url_field_ = nullptr;
  back_btn_ = nullptr;
  forward_btn_ = nullptr;
  reload_btn_ = nullptr;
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
  if (accelerator.key_code() == ui::VKEY_W &&
      (accelerator.IsCmdDown() || accelerator.IsCtrlDown()) &&
      !accelerator.IsAltDown()) {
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
    ApplyWebContentsBackground(peek_contents_.get(),
                               palette_.dark ? palette_.page : SK_ColorWHITE);
  }
}

void AssPeekWidget::SyncBoundsToContainer() {
  if (widget_ && contents_container_) {
    widget_->SetBounds(
        GetUntransformedContainerBoundsInScreen(contents_container_));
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
  const bool in_right_actions =
      static_cast<PeekSpacePillButton *>(space_btn_.get())->is_floating_glass();
  space_menu_runner_->RunMenuAt(
      widget_.get(), nullptr, space_btn_->GetBoundsInScreen(),
      in_right_actions ? views::MenuAnchorPosition::kTopRight
                       : views::MenuAnchorPosition::kTopLeft,
      ui::mojom::MenuSourceType::kMouse);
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
  space_manually_selected_ = true;
  SwitchTargetSpace(menu_space_ids_[idx]);
}

void AssPeekWidget::CopyCurrentUrl() {
  GURL target_url;
  if (peek_contents_) {
    target_url = peek_contents_->GetVisibleURL();
    if (target_url.is_empty() || target_url.IsAboutBlank()) {
      if (content::NavigationEntry *pending =
              peek_contents_->GetController().GetPendingEntry()) {
        if (pending->GetVirtualURL().is_valid()) {
          target_url = pending->GetVirtualURL();
        }
      }
    }
    if (target_url.is_empty() || target_url.IsAboutBlank()) {
      target_url = peek_contents_->GetLastCommittedURL();
    }
  }
  if ((target_url.is_empty() || target_url.IsAboutBlank()) &&
      initial_url_.is_valid()) {
    target_url = initial_url_;
  }
  if (!target_url.is_valid() || target_url.is_empty()) {
    return;
  }
  const std::string clean = ass_webui::CleanTrackingUrl(target_url);
  if (clean.empty()) {
    return;
  }
  {
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(base::UTF8ToUTF16(clean));
  }
  if (copy_url_btn_) {
    static_cast<PeekCircleButton *>(copy_url_btn_.get())->SetCopied(true);
    copy_feedback_timer_.Start(FROM_HERE, base::Milliseconds(1400),
                               base::BindOnce(&AssPeekWidget::ClearCopyFeedback,
                                              weak_factory_.GetWeakPtr()));
  }
}

void AssPeekWidget::ClearCopyFeedback() {
  if (copy_url_btn_) {
    static_cast<PeekCircleButton *>(copy_url_btn_.get())->SetCopied(false);
  }
}

void AssPeekWidget::SyncWebViewCornerRadii() {
  if (!web_view_ || !web_view_->holder()) {
    return;
  }
  const bool floating = (contents_container_ == nullptr);
  const int card_radius = (!floating && !little_mode_)
                              ? std::max(16, palette_.radius + 6)
                              : std::max(12, palette_.radius + 6);
  const float br = static_cast<float>(std::max(1, card_radius - 1));
  if (header_view_ == nullptr) {
    web_view_->holder()->SetNativeViewCornerRadii(gfx::RoundedCornersF(br));
  } else {
    web_view_->holder()->SetNativeViewCornerRadii(
        gfx::RoundedCornersF(0.0f, 0.0f, br, br));
  }
}

void AssPeekWidget::StartCardBloom(float target_scale, float target_dy,
                                   float target_squeeze_p,
                                   base::TimeDelta duration, bool exiting) {
  bloom_start_scale_ = bloom_current_scale_;
  bloom_start_dy_ = bloom_current_dy_;
  bloom_target_scale_ = target_scale;
  bloom_target_dy_ = target_dy;
  squeeze_start_p_ = squeeze_current_p_;
  squeeze_target_p_ = target_squeeze_p;
  bloom_duration_ = std::max(base::Milliseconds(1), duration);
  bloom_start_ts_ = base::TimeTicks::Now();
  bloom_exiting_ = exiting;
  if (!bloom_timer_.IsRunning()) {
    bloom_timer_.Start(FROM_HERE, base::Milliseconds(8),
                       base::BindRepeating(&AssPeekWidget::StepCardBloom,
                                           base::Unretained(this)));
  }
}

void AssPeekWidget::StepCardBloom() {
  if (!widget_ || !scrim_view_) {
    bloom_timer_.Stop();
    return;
  }
  const float raw_t = std::clamp(
      static_cast<float>((base::TimeTicks::Now() - bloom_start_ts_) /
                         bloom_duration_),
      0.0f, 1.0f);
  const float eased =
      bloom_exiting_ ? SolveCubicBezier(0.23f, 1.0f, 0.32f, 1.0f, raw_t)
                     : SolveCubicBezier(0.22f, 1.0f, 0.36f, 1.0f, raw_t);
  bloom_current_scale_ =
      bloom_start_scale_ + (bloom_target_scale_ - bloom_start_scale_) * eased;
  bloom_current_dy_ =
      bloom_start_dy_ + (bloom_target_dy_ - bloom_start_dy_) * eased;
  squeeze_current_p_ =
      squeeze_start_p_ + (squeeze_target_p_ - squeeze_start_p_) * eased;
  if (container_squeeze_enabled_) {
    ApplyContainerSqueeze(squeeze_current_p_);
  }
  scrim_view_->InvalidateLayout();
  widget_->LayoutRootViewIfNecessary();
  if (web_view_ && web_view_->holder()) {
    web_view_->holder()->DeprecatedLayoutImmediately();
  }
  if (raw_t >= 1.0f) {
    bloom_current_scale_ = bloom_target_scale_;
    bloom_current_dy_ = bloom_target_dy_;
    squeeze_current_p_ = squeeze_target_p_;
    bloom_timer_.Stop();
    if (container_squeeze_enabled_) {
      if (squeeze_target_p_ <= 0.0005f) {
        ResetContainerSqueezeImmediate();
      } else {
        ApplyContainerSqueeze(squeeze_current_p_);
      }
    }
  }
}

void AssPeekWidget::CompleteEnterBloomNow() {
  if (bloom_exiting_) {
    return;
  }
  bloom_timer_.Stop();
  if (std::abs(bloom_current_scale_ - 1.0f) <= 0.0005f &&
      std::abs(bloom_current_dy_) <= 0.1f &&
      (!container_squeeze_enabled_ ||
       std::abs(squeeze_current_p_ - 1.0f) <= 0.0005f)) {
    return;
  }
  bloom_current_scale_ = 1.0f;
  bloom_current_dy_ = 0.0f;
  if (container_squeeze_enabled_) {
    squeeze_current_p_ = 1.0f;
    ApplyContainerSqueeze(1.0f);
  }
  if (scrim_view_ && widget_) {
    scrim_view_->InvalidateLayout();
    widget_->LayoutRootViewIfNecessary();
    if (web_view_ && web_view_->holder()) {
      web_view_->holder()->DeprecatedLayoutImmediately();
    }
  }
}

void AssPeekWidget::PrepareContainerSqueeze() {
  if (!contents_container_ || !gfx::Animation::ShouldRenderRichAnimation()) {
    return;
  }
  container_squeeze_enabled_ = true;
  if (!contents_container_->layer()) {
    contents_container_->SetPaintToLayer();
    contents_container_->layer()->SetFillsBoundsOpaquely(false);
  }
  ui::Layer *layer = contents_container_->layer();
  if (!layer) {
    container_squeeze_enabled_ = false;
    return;
  }
  const gfx::Transform cur_tx = layer->transform();
  layer->GetAnimator()->AbortAllAnimations();
  squeeze_current_p_ =
      cur_tx.IsIdentity()
          ? 0.0f
          : std::clamp(
                static_cast<float>((1.0 - cur_tx.rc(1, 1)) /
                                   kModalSqueezeScaleY),
                0.0f, 1.0f);
  ApplyContainerSqueeze(squeeze_current_p_);
}

void AssPeekWidget::ApplyContainerSqueeze(float p) {
  if (!contents_container_ || !contents_container_->layer()) {
    return;
  }
  ui::Layer *layer = contents_container_->layer();
  const float clamped_p = std::clamp(p, 0.0f, 1.0f);
  if (clamped_p <= 0.0005f) {
    layer->SetTransform(gfx::Transform());
    return;
  }
  if (layer->rounded_corner_radii().IsEmpty()) {
    const float r = static_cast<float>(std::max(8, palette_.radius));
    layer->SetRoundedCornerRadius(gfx::RoundedCornersF(r));
    layer->SetIsFastRoundedCorner(true);
    layer->SetMasksToBounds(true);
    applied_container_radii_ = true;
  }
  const gfx::Size sz = contents_container_->size();
  if (sz.IsEmpty()) {
    return;
  }
  const float sx = 1.0f - kModalSqueezeScaleX * clamped_p;
  const float sy = 1.0f - kModalSqueezeScaleY * clamped_p;
  const float tx_x = sz.width() * (1.0f - sx) * 0.5f;
  const float tx_y = sz.height() * (1.0f - sy) * 0.5f;
  gfx::Transform tx;
  tx.Translate(tx_x, tx_y);
  tx.Scale(sx, sy);
  layer->SetTransform(tx);
}

void AssPeekWidget::ResetContainerSqueezeImmediate() {
  container_squeeze_enabled_ = false;
  squeeze_current_p_ = 0.0f;
  if (!contents_container_) {
    applied_container_radii_ = false;
    return;
  }
  if (ui::Layer *layer = contents_container_->layer()) {
    layer->GetAnimator()->AbortAllAnimations();
    layer->SetTransform(gfx::Transform());
    if (applied_container_radii_) {
      layer->SetRoundedCornerRadius(gfx::RoundedCornersF());
      layer->SetIsFastRoundedCorner(false);
      layer->SetMasksToBounds(false);
    }
  }
  applied_container_radii_ = false;
  if (views::Widget *w = contents_container_->GetWidget();
      w && !w->IsClosed()) {
    contents_container_->InvalidateLayout();
  }
}

gfx::Transform AssPeekWidget::DetachContainerTransformForPromote() {
  container_squeeze_enabled_ = false;
  squeeze_current_p_ = 0.0f;
  if (!contents_container_ || !contents_container_->layer()) {
    applied_container_radii_ = false;
    return gfx::Transform();
  }
  ui::Layer *layer = contents_container_->layer();
  const gfx::Transform active_tx = layer->transform();
  layer->GetAnimator()->AbortAllAnimations();
  layer->SetTransform(gfx::Transform());
  if (applied_container_radii_) {
    layer->SetRoundedCornerRadius(gfx::RoundedCornersF());
    layer->SetIsFastRoundedCorner(false);
    layer->SetMasksToBounds(false);
    applied_container_radii_ = false;
  }
  return active_tx;
}

void AssPeekWidget::StartContainerPromoteExitAnimation(
    const gfx::Transform &from_tx) {
  if (!contents_container_ || !contents_container_->layer() ||
      from_tx.IsIdentity() || !gfx::Animation::ShouldRenderRichAnimation()) {
    return;
  }
  ui::Layer *layer = contents_container_->layer();
  layer->GetAnimator()->AbortAllAnimations();
  layer->SetTransform(from_tx);
  ui::ScopedLayerAnimationSettings settings(layer->GetAnimator());
  settings.SetPreemptionStrategy(
      ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);
  settings.SetTransitionDuration(base::Milliseconds(kPeekExitDurationMs));
  settings.SetTweenType(gfx::Tween::EASE_OUT_3);
  layer->SetTransform(gfx::Transform());
  preserve_container_exit_animation_ = true;
}

void AssPeekWidget::RefreshPaletteForSpace() {
  const PrefService *prefs = profile_ ? profile_->GetPrefs() : nullptr;
  const bool is_private = profile_ && profile_->IsOffTheRecord();
  bool system_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  if (contents_container_ && contents_container_->GetNativeTheme()) {
    system_dark =
        contents_container_->GetNativeTheme()->preferred_color_scheme() ==
        ui::NativeTheme::PreferredColorScheme::kDark;
  }
  palette_ = SidebarPalette::FromPrefsAndSpace(prefs, target_space_id_,
                                               system_dark, is_private);
  const bool floating = (contents_container_ == nullptr);
  const int card_radius = (!floating && !little_mode_)
                              ? std::max(16, palette_.radius + 6)
                              : std::max(12, palette_.radius + 6);
  if (widget_) {
    widget_->SetColorModeOverride(palette_.dark
                                      ? ui::ColorProviderKey::ColorMode::kDark
                                      : ui::ColorProviderKey::ColorMode::kLight);
  }
  if (scrim_view_) {
    scrim_view_->SetVisualAppearance(static_cast<float>(card_radius),
                                     palette_.dark);
    if (!floating) {
      scrim_view_->SetBackground(
          views::CreateSolidBackground(ComputePeekScrimColor(palette_)));
    }
  }
  if (resize_overlay_) {
    resize_overlay_->SetHaloAppearance(static_cast<float>(card_radius),
                                       palette_.ink);
  }
  if (card_view_) {
#if BUILDFLAG(IS_MAC)
    card_view_->SetBackground(views::CreateRoundedRectBackground(
        floating ? SkColorSetA(palette_.raised, palette_.dark ? 42 : 68)
                 : palette_.raised,
        card_radius));
#else
    card_view_->SetBackground(
        views::CreateRoundedRectBackground(palette_.raised, card_radius));
#endif
    card_view_->SetBorder(
        views::CreateRoundedRectBorder(1, card_radius, palette_.line));
  }
  if (card_shadow_) {
    card_shadow_->SetRoundedCornerRadius(card_radius);
  }
  if (header_view_) {
    header_view_->SetBorder(views::CreateSolidSidedBorder(
        gfx::Insets::TLBR(0, 0, 1, 0), palette_.line));
  }
  if (url_label_) {
    url_label_->SetEnabledColor(palette_.muted);
  }
  if (back_btn_) {
    static_cast<PeekNavButton *>(back_btn_.get())->UpdatePalette(palette_);
  }
  if (forward_btn_) {
    static_cast<PeekNavButton *>(forward_btn_.get())->UpdatePalette(palette_);
  }
  if (reload_btn_) {
    static_cast<PeekNavButton *>(reload_btn_.get())->UpdatePalette(palette_);
  }
  for (views::View *btn : floating_header_actions_) {
    if (btn) {
      static_cast<PeekNavButton *>(btn)->UpdatePalette(palette_);
    }
  }
  if (actions_view_) {
    for (views::View *child : actions_view_->children()) {
      if (child && child != space_btn_.get()) {
        static_cast<PeekCircleButton *>(child)->UpdatePalette(palette_);
      }
    }
  }
  if (space_btn_) {
    static_cast<PeekSpacePillButton *>(space_btn_.get())
        ->UpdatePalette(palette_);
  }
  SyncWebViewCornerRadii();
  ApplyWebBackground();
#if BUILDFLAG(IS_MAC)
  if (floating && widget_ && card_view_) {
    InstallMacLiquidGlass(widget_->GetNativeWindow(), card_view_->bounds(),
                          static_cast<float>(card_radius), palette_.dark);
  }
#endif
}

void AssPeekWidget::SwitchTargetSpace(std::string_view next_space_id,
                                      const GURL &navigate_url) {
  const std::string normalized = ass_webui::NormalizeSpaceId(next_space_id);
  const std::string prev_space = target_space_id_;
  target_space_id_ = normalized;
  RefreshSpaceButtonLabel();
  RefreshPaletteForSpace();

  if (!profile_ || profile_->IsOffTheRecord() || !web_view_) {
    if (navigate_url.is_valid() && peek_contents_) {
      content::NavigationController::LoadURLParams lp(navigate_url);
      lp.transition_type = ui::PAGE_TRANSITION_TYPED;
      peek_contents_->GetController().LoadURLWithParams(lp);
    }
    return;
  }

  const std::optional<content::StoragePartitionConfig> old_cfg =
      ass_webui::PartitionConfigForSpace(profile_, prev_space);
  const std::optional<content::StoragePartitionConfig> new_cfg =
      ass_webui::PartitionConfigForSpace(profile_, target_space_id_);
  bool partition_changed = !SamePartitionConfig(old_cfg, new_cfg);

  auto is_usable_url = [](const GURL &candidate) {
    return candidate.is_valid() && !candidate.is_empty() &&
           !candidate.IsAboutBlank();
  };
  GURL target_url =
      is_usable_url(navigate_url) ? navigate_url : GURL();
  if (!is_usable_url(target_url) && peek_contents_) {
    target_url = peek_contents_->GetVisibleURL();
    if (!is_usable_url(target_url)) {
      if (content::NavigationEntry *pending =
              peek_contents_->GetController().GetPendingEntry()) {
        if (is_usable_url(pending->GetVirtualURL())) {
          target_url = pending->GetVirtualURL();
        }
      }
    }
    if (!is_usable_url(target_url)) {
      target_url = peek_contents_->GetLastCommittedURL();
    }
  }
  if (!is_usable_url(target_url) && is_usable_url(initial_url_)) {
    target_url = initial_url_;
  }
  if (!is_usable_url(target_url)) {
    target_url = GURL("chrome://newtab/");
    ass_webui::AssWebUIController::HandleAssURLRewrite(&target_url, profile_);
  }

  if (!partition_changed && peek_contents_ &&
      peek_contents_->GetSiteInstance() &&
      !ShouldUseDefaultPartitionForPeek(target_url)) {
    const content::StoragePartitionConfig desired_cfg =
        new_cfg.has_value()
            ? *new_cfg
            : content::StoragePartitionConfig::CreateDefault(profile_);
    if (peek_contents_->GetSiteInstance()
            ->GetSecurityPrincipal()
            .GetStoragePartitionConfig() != desired_cfg) {
      partition_changed = true;
    }
  }

  if (partition_changed) {
    scoped_refptr<content::SiteInstance> next_si;
    if (new_cfg.has_value() && !ShouldUseDefaultPartitionForPeek(target_url)) {
      next_si = content::SiteInstance::CreateForFixedStoragePartition(
          profile_, target_url, *new_cfg);
    }
    content::WebContents::CreateParams wc_params(profile_, next_si);
    std::unique_ptr<content::WebContents> next_wc =
        content::WebContents::Create(wc_params);

    favicon_observation_.Reset();
    Observe(nullptr);
    if (peek_contents_) {
      peek_contents_->SetDelegate(nullptr);
    }
    web_view_->SetWebContents(nullptr);
    peek_contents_ = std::move(next_wc);
    peek_contents_->SetDelegate(this);
    Observe(peek_contents_.get());
    AttachAndObserveFavicon(peek_contents_.get());
    web_view_->SetWebContents(peek_contents_.get());
    SyncWebViewCornerRadii();
    ApplyWebBackground();

    content::NavigationController::LoadURLParams load_params(target_url);
    load_params.transition_type = navigate_url.is_valid()
                                      ? ui::PAGE_TRANSITION_TYPED
                                      : ui::PAGE_TRANSITION_LINK;
    peek_contents_->GetController().LoadURLWithParams(load_params);
    UpdateUrlBar();
    if (widget_) {
      widget_->LayoutRootViewIfNecessary();
      if (web_view_->holder()) {
        web_view_->holder()->DeprecatedLayoutImmediately();
      }
      if (widget_->IsActive()) {
        web_view_->RequestFocus();
        peek_contents_->Focus();
      }
    }
    return;
  }

  if (navigate_url.is_valid() && peek_contents_) {
    content::NavigationController::LoadURLParams load_params(navigate_url);
    load_params.transition_type = ui::PAGE_TRANSITION_TYPED;
    peek_contents_->GetController().LoadURLWithParams(load_params);
    UpdateUrlBar();
  }
  if (widget_) {
    widget_->LayoutRootViewIfNecessary();
  }
}

void AssPeekWidget::CommitFloatingCardBounds(
    const gfx::Rect &card_screen_bounds, bool persist) {
  if (!widget_ || contents_container_ != nullptr) {
    return;
  }
  display::Screen *screen = display::Screen::Get();
  const gfx::Rect work =
      screen->GetDisplayMatching(card_screen_bounds).work_area();
  const int max_w = std::max(kMinCardWidth, work.width() - kFloatPadX * 2);
  const int max_h =
      std::max(kMinCardHeight, work.height() - kFloatPadTop - kFloatPadBottom);
  const int cw = std::clamp(card_screen_bounds.width(), kMinCardWidth, max_w);
  const int ch = std::clamp(card_screen_bounds.height(), kMinCardHeight, max_h);
  const int cx = std::clamp(card_screen_bounds.x(), work.x() - 40,
                            std::max(work.x(), work.right() - cw + 40));
  const int cy = std::clamp(card_screen_bounds.y(), work.y(),
                            std::max(work.y(), work.bottom() - 48));
  const gfx::Rect clamped_card(cx, cy, cw, ch);
  const gfx::Rect win_bounds = ExpandCardToFloatingWindow(clamped_card);
#if BUILDFLAG(IS_MAC)
  SetWindowBoundsImmediateMac(widget_->GetNativeWindow(), win_bounds);
#else
  widget_->SetBounds(win_bounds);
#endif
  if (scrim_view_) {
    scrim_view_->InvalidateLayout();
  }
  widget_->LayoutRootViewIfNecessary();
  if (web_view_ && web_view_->holder()) {
    web_view_->holder()->DeprecatedLayoutImmediately();
  }
  if (persist && little_mode_ && profile_ && !profile_->IsOffTheRecord() &&
      profile_->GetPrefs() &&
      profile_->GetPrefs()->FindPreference(ass_webui::kPrefLittleAssBounds)) {
    base::DictValue next;
    next.Set("w", std::max(kMinPersistedFloatingWidth, cw));
    next.Set("h", std::max(kMinPersistedFloatingHeight, ch));
    profile_->GetPrefs()->SetDict(ass_webui::kPrefLittleAssBounds,
                                  std::move(next));
  }
}

void AssPeekWidget::CommitModalCardBounds(const gfx::Rect &card_local_bounds) {
  CompleteEnterBloomNow();
  custom_modal_card_bounds_ = card_local_bounds;
  if (scrim_view_) {
    scrim_view_->InvalidateLayout();
  }
  if (widget_) {
    widget_->LayoutRootViewIfNecessary();
    if (web_view_ && web_view_->holder()) {
      web_view_->holder()->DeprecatedLayoutImmediately();
    }
  }
}

bool AssPeekWidget::IsHeaderInteractiveControlAt(
    const gfx::Point &scrim_pt) const {
  gfx::Point screen_pt = scrim_pt;
  if (scrim_view_) {
    views::View::ConvertPointToScreen(scrim_view_, &screen_pt);
  }
  return IsInteractiveControlAtScreenPoint(screen_pt);
}

bool AssPeekWidget::IsInteractiveControlAtScreenPoint(
    const gfx::Point &screen_pt) const {
  auto contains_screen = [&](const views::View *v) {
    return v && v->GetVisible() && v->GetBoundsInScreen().Contains(screen_pt);
  };
  if (contains_screen(back_btn_) || contains_screen(forward_btn_) ||
      contains_screen(reload_btn_) || contains_screen(space_btn_) ||
      contains_screen(copy_url_btn_) || contains_screen(url_field_)) {
    return true;
  }
  for (views::View *act : floating_header_actions_) {
    if (contains_screen(act)) {
      return true;
    }
  }
  if (actions_view_ && actions_view_->GetVisible()) {
    for (const views::View *child : actions_view_->children()) {
      if (contains_screen(child)) {
        return true;
      }
    }
  }
  return false;
}

#if BUILDFLAG(IS_MAC)
void AssPeekWidget::HandleMacMouseIntercept(PeekMacMouseKind kind,
                                            const gfx::Point &screen_pt,
                                            bool has_control_modifier,
                                            int *out_cursor_edge_mask,
                                            bool *out_consumed) {
  if (out_cursor_edge_mask) {
    *out_cursor_edge_mask = kPeekResizeEdgeNone;
  }
  if (out_consumed) {
    *out_consumed = false;
  }
  if (closing_ || !widget_ || !card_view_) {
    mac_dragging_ = false;
    mac_moving_window_ = false;
    mac_active_edge_ = kPeekResizeEdgeNone;
    return;
  }

  const bool floating = (contents_container_ == nullptr);
  const bool allow_top_strip = (header_view_ != nullptr);
  const gfx::Rect card_screen = card_view_->GetBoundsInScreen();

  switch (kind) {
  case PeekMacMouseKind::kMoved: {
    if (mac_dragging_) {
      if (out_cursor_edge_mask) {
        *out_cursor_edge_mask = mac_active_edge_;
      }
      if (out_consumed) {
        *out_consumed = true;
      }
      return;
    }
    if (IsInteractiveControlAtScreenPoint(screen_pt)) {
      return;
    }
    const int edge = HitTestCardEdges(card_screen, screen_pt, allow_top_strip);
    if (out_cursor_edge_mask) {
      *out_cursor_edge_mask = edge;
    }
    if (out_consumed) {
      *out_consumed = (edge != kPeekResizeEdgeNone);
    }
    return;
  }
  case PeekMacMouseKind::kLeftDown: {
    if (has_control_modifier || IsInteractiveControlAtScreenPoint(screen_pt)) {
      return;
    }
    const int edge = HitTestCardEdges(card_screen, screen_pt, allow_top_strip);
    if (edge != kPeekResizeEdgeNone) {
      CompleteEnterBloomNow();
      mac_dragging_ = true;
      mac_moving_window_ = false;
      mac_active_edge_ = edge;
      mac_drag_start_cursor_ = screen_pt;
      mac_drag_start_card_screen_ = card_view_->GetBoundsInScreen();
      mac_drag_start_card_local_ = card_view_->bounds();
      if (out_cursor_edge_mask) {
        *out_cursor_edge_mask = edge;
      }
      if (out_consumed) {
        *out_consumed = true;
      }
      return;
    }
    if (floating && header_view_ &&
        header_view_->GetBoundsInScreen().Contains(screen_pt)) {
      mac_dragging_ = true;
      mac_moving_window_ = true;
      mac_active_edge_ = kPeekResizeEdgeNone;
      mac_drag_start_cursor_ = screen_pt;
      mac_drag_start_card_screen_ = card_view_->GetBoundsInScreen();
      mac_drag_start_card_local_ = card_view_->bounds();
      if (out_consumed) {
        *out_consumed = true;
      }
      return;
    }
    return;
  }
  case PeekMacMouseKind::kLeftDragged: {
    if (!mac_dragging_) {
      return;
    }
    const int dx = screen_pt.x() - mac_drag_start_cursor_.x();
    const int dy = screen_pt.y() - mac_drag_start_cursor_.y();
    if (mac_moving_window_ && floating) {
      gfx::Rect moved = mac_drag_start_card_screen_;
      moved.Offset(dx, dy);
      CommitFloatingCardBounds(moved, /*persist=*/false);
      if (out_consumed) {
        *out_consumed = true;
      }
      return;
    }
    if (mac_active_edge_ == kPeekResizeEdgeNone) {
      return;
    }
    if (out_cursor_edge_mask) {
      *out_cursor_edge_mask = mac_active_edge_;
    }
    if (floating) {
      display::Screen *screen = display::Screen::Get();
      const gfx::Rect work =
          screen->GetDisplayMatching(mac_drag_start_card_screen_).work_area();
      const int max_w = std::max(kMinCardWidth, work.width() - kFloatPadX * 2);
      const int max_h = std::max(kMinCardHeight,
                                 work.height() - kFloatPadTop - kFloatPadBottom);
      gfx::Rect next = ApplyResizeEdgeDelta(
          mac_drag_start_card_screen_, mac_active_edge_, dx, dy, max_w, max_h,
          /*min_l=*/work.x() - 40, /*min_t=*/work.y(),
          /*max_r=*/work.right() + 40, /*max_b=*/work.bottom() + 40);
      CommitFloatingCardBounds(next, /*persist=*/false);
    } else if (scrim_view_) {
      const int gutter = kCircleBtnSize + kCircleColGap;
      const int max_w =
          std::max(kMinCardWidth, scrim_view_->width() - 48 - gutter);
      const int max_h = std::max(kMinCardHeight, scrim_view_->height() - 48);
      gfx::Rect next = ApplyResizeEdgeDelta(
          mac_drag_start_card_local_, mac_active_edge_, dx, dy, max_w, max_h,
          /*min_l=*/24, /*min_t=*/24,
          /*max_r=*/
          std::max(24 + kMinCardWidth, scrim_view_->width() - 24 - gutter),
          /*max_b=*/std::max(24 + kMinCardHeight, scrim_view_->height() - 24));
      CommitModalCardBounds(next);
    }
    if (out_consumed) {
      *out_consumed = true;
    }
    return;
  }
  case PeekMacMouseKind::kLeftUp: {
    if (!mac_dragging_) {
      return;
    }
    mac_dragging_ = false;
    if (floating && card_view_) {
      CommitFloatingCardBounds(card_view_->GetBoundsInScreen(),
                               /*persist=*/true);
    }
    mac_moving_window_ = false;
    mac_active_edge_ = kPeekResizeEdgeNone;
    if (out_cursor_edge_mask && !IsInteractiveControlAtScreenPoint(screen_pt)) {
      *out_cursor_edge_mask =
          HitTestCardEdges(card_view_->GetBoundsInScreen(), screen_pt,
                           allow_top_strip);
    }
    if (out_consumed) {
      *out_consumed = true;
    }
    return;
  }
  }
}
#endif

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
  std::string next_space = target_space_id_;
  if (!profile_->IsOffTheRecord() && target.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ass_webui::ResolveAirTrafficSpace(profile_, target);
        atc_space && !atc_space->empty()) {
      next_space = *atc_space;
    }
  }
  SwitchTargetSpace(next_space, target);
  if (web_view_) {
    web_view_->RequestFocus();
  }
  if (peek_contents_) {
    peek_contents_->Focus();
  }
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
