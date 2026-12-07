// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_

#include <memory>
#include <optional>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_observer.h"
#include "components/prefs/pref_change_registrar.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/animation/slide_animation.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/animation/animation_delegate_views.h"
#include "ui/views/view.h"
#include "url/gurl.h"

class BrowserWindowInterface;
class PrefService;

namespace user_prefs {
class PrefRegistrySyncable;
} // namespace user_prefs

namespace views {
class EventMonitor;
class FocusManager;
class WebView;
} // namespace views

namespace content {
class WebContents;
} // namespace content

namespace ass_sidebar {

class AssAgentOverlayWidget;
class AssLibraryView;
class AssWheelMonitorMac;

inline constexpr char kPrefSidebarWidth[] = "ass.sidebar.width";
inline constexpr char kPrefSidebarCollapsed[] = "ass.sidebar.collapsed";
inline constexpr char kPrefTabLayout[] = "ass.tabs.layout";
inline constexpr char kTabLayoutSidebar[] = "sidebar";
inline constexpr char kTabLayoutTop[] = "top";
inline constexpr char kPrefSidebarCompact[] = "ass.tabs.compact_hover";

inline constexpr int kSidebarMinWidth = 200;
inline constexpr int kSidebarDefaultWidth = 260;
inline constexpr int kSidebarMaxWidth = 400;
inline constexpr int kCollapsedBarHeight = 38;
inline constexpr int kTopChromeHeight = 74;
inline constexpr int kHoverOverlayPadTop = 12;

enum class ChromeMode {
  kSidebar,
  kCollapsed,
  kTop,
};

// 2-color monochrome-first palette derived purely from `ink` and `ground`
// matching `design/tokens.css` (zero hard-coded third color).
struct SidebarPalette {
  SkColor ink = SK_ColorBLACK;
  SkColor ground = SK_ColorWHITE;
  SkColor chrome = SK_ColorWHITE;
  SkColor page = SK_ColorWHITE;
  SkColor raised = SK_ColorWHITE;
  SkColor hover = SK_ColorTRANSPARENT;
  SkColor active = SK_ColorTRANSPARENT;
  SkColor line = SK_ColorTRANSPARENT;
  SkColor muted = SK_ColorBLACK;
  int radius = 10;
  bool dark = false;

  static SidebarPalette FromPrefsAndTheme(const PrefService *prefs,
                                          bool system_dark,
                                          bool is_off_the_record = false);
  static SidebarPalette Neutral(const PrefService *prefs, bool system_dark,
                                bool is_off_the_record = false);
};

// Native Chromium Views sidebar container hosting `chrome://ass-chrome/` inside
// a dedicated `views::WebView` with drag-to-resize sash (200-400 px), `Cmd+S`
// collapse, `Cmd+K`/`Cmd+L` address focus, `Cmd+,` singleton Settings, and
// unified outer chrome frame color sync.
class AssSidebarView : public views::View,
                       public ThemeServiceObserver,
                       public views::AnimationDelegateViews {
  METADATA_HEADER(AssSidebarView, views::View)

public:
  explicit AssSidebarView(BrowserWindowInterface *browser);
  ~AssSidebarView() override;

  AssSidebarView(const AssSidebarView &) = delete;
  AssSidebarView &operator=(const AssSidebarView &) = delete;

  static void RegisterProfilePrefs(user_prefs::PrefRegistrySyncable *registry);

  void RegisterAccelerators(views::FocusManager *focus_manager);
  void FocusAddressBar();
  void OpenCommandBar(const std::string &mode, bool prefill_url);
  void ToggleCollapsed();
  void ShowToast(const std::string &message);
  ChromeMode GetChromeMode() const;
  bool IsRightSide() const { return right_side_; }
  int CurrentWidth() const { return width_; }
  void SetSidebarWidth(int width, bool persist);
  void SetPeekAnchorView(views::View *anchor);
  void SetLibraryView(AssLibraryView *view);
  bool IsPositionInWindowCaption(const gfx::Point &point) const;
  void OnFullscreenChanged();
  const SidebarPalette &palette() const { return palette_; }
  SkColor EffectiveChromeColor() const {
    return blend_chrome_color_.value_or(palette_.chrome);
  }

  // views::View:
  gfx::Size CalculatePreferredSize(
      const views::SizeBounds &available_size) const override;
  void Layout(PassKey) override;
  void OnThemeChanged() override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void OnMouseEntered(const ui::MouseEvent &event) override;
  void OnMouseExited(const ui::MouseEvent &event) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator &accelerator) override;
  bool CanHandleAccelerators() const override;

  // views::AnimationDelegateViews:
  void AnimationProgressed(const gfx::Animation *animation) override;
  void AnimationEnded(const gfx::Animation *animation) override;

  void OpenModal(const std::string &host, const std::string &query);
  void OpenPopover(const std::string &kind, const std::string &param, int rel_x,
                   int rel_y);
  void OpenSpaceStudio(const std::string &kind, const std::string &param);
  void OpenPeek(const GURL &url);
  void OpenMruSwitcher(bool backward);
  views::View *PrepareExtensionPopupAnchor(int rel_x, int rel_y);
  gfx::Point ResolveExtensionMenuScreenPoint(int rel_x, int rel_y);
  void ShowZoomHud(content::WebContents *contents);
  void HideZoomHud();
  void OpenBookmarkPopover(const GURL &url, bool already_bookmarked);
  static AssSidebarView *FromBrowser(BrowserWindowInterface *browser);
  void OnHoverOverlayMouseInside(bool inside);
  void SetBlendChromeColor(std::optional<SkColor> blended);
  void ForwardLibrarySwipe(const std::string &action, double progress,
                           double velocity);
  void DispatchTestWheelEvent(int phase, int momentum_phase,
                              double scrolling_delta_x,
                              double scrolling_delta_y, int widget_x,
                              int widget_y, double timestamp_sec,
                              bool *consumed_out);
  content::WebContents *GetWebContents() const;
  gfx::NativeWindow GetHoverOverlayNativeWindow() const;
  content::WebContents *GetHoverOverlayWebContents() const;
  bool IsHoverOverlayVisible() const;
  gfx::Rect GetHoverOverlayCardBoundsInScreen() const;
  void SetHoverOverlaySwipeAlpha(float alpha);
  void DismissHoverOverlayImmediate();
  bool IsOnFirstSpace() const;
  bool HasBlockingOverlay() const;
  double SwipeSensitivity() const;
  void SetExtensionMenuOpen(bool open);
  void OnBlockingOverlayClosed();
  base::WeakPtr<AssSidebarView> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

private:
  class ResizeHandleView;
  class CompactHoverEventObserver;
  class CompactHoverOverlay;

  void BuildLayout();
  void RefreshPalette();
  void UpdateIsOnFirstSpace();
  void ClearBlendFallback();
  void ApplyCollapsedState(bool animate = true);
  void SyncWebChromeMode();
  void MaybeShowWelcomeModal();
  void UpdateHoverMonitor();
  gfx::Rect ComputeHoverCardBounds() const;
  void SetHoverOverlayVisible(bool show);
  void ScheduleHoverHide();
  void OnHoverCollapseTimeout();
  bool IsCursorInHoverRegion() const;
  void HandleCompactHoverEvent(const ui::Event &event);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::View> content_anchor_ = nullptr;
  raw_ptr<AssLibraryView> library_view_ = nullptr;
  raw_ptr<ThemeService> theme_service_ = nullptr;
  PrefChangeRegistrar pref_registrar_;

  SidebarPalette palette_;
  int width_ = kSidebarDefaultWidth;
  bool collapsed_ = false;
  bool horizontal_layout_ = false;
  bool right_side_ = false;
  bool compact_hover_ = false;
  bool hover_expanded_ = false;
  bool extension_menu_open_ = false;
  bool welcome_prompted_ = false;
  bool refreshing_widget_theme_ = false;
  bool is_on_first_space_ = true;
  bool blend_active_ = false;
  base::OneShotTimer blend_fallback_timer_;
  base::OneShotTimer hover_enter_timer_;
  base::OneShotTimer hover_collapse_timer_;
  gfx::SlideAnimation collapse_anim_{this};
  gfx::SlideAnimation layout_anim_{this};
  bool was_horizontal_layout_ = false;
  bool was_collapsed_ = false;
  std::unique_ptr<CompactHoverEventObserver> hover_event_observer_;
  std::unique_ptr<views::EventMonitor> hover_event_monitor_;
  std::unique_ptr<CompactHoverOverlay> hover_overlay_;
  std::unique_ptr<AssAgentOverlayWidget> agent_overlay_;

  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<ResizeHandleView> resize_handle_ = nullptr;
  raw_ptr<views::View> extension_popup_anchor_ = nullptr;
  std::unique_ptr<AssWheelMonitorMac> wheel_monitor_;
  std::optional<SkColor> blend_chrome_color_;
  AssChromeWebDelegate web_delegate_;

  base::ScopedObservation<ThemeService, ThemeServiceObserver>
      theme_observation_{this};
  raw_ptr<views::FocusManager> registered_focus_manager_ = nullptr;

  base::WeakPtrFactory<AssSidebarView> weak_factory_{this};
};

} // namespace ass_sidebar

#endif // CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_
