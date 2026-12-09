// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_observer.h"
#include "components/prefs/pref_change_registrar.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"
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
  static SidebarPalette FromPrefsAndSpace(const PrefService *prefs,
                                          std::string_view space_id,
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
                       public views::ViewObserver,
                       public views::WidgetObserver {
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
  void SetChromeBackdropView(views::View *backdrop);
  void SetContentsBackgroundSyncCallback(base::RepeatingClosure cb);
  bool IsPositionInWindowCaption(const gfx::Point &point) const;
  void OnFullscreenChanged();
  const SidebarPalette &palette() const { return palette_; }
  bool SpaceGlass() const { return space_glass_; }
  SkColor EffectiveChromeColor() const;

  // views::View:
  gfx::Size CalculatePreferredSize(
      const views::SizeBounds &available_size) const override;
  gfx::Size GetMinimumSize() const override;
  void Layout(PassKey) override;
  void OnBoundsChanged(const gfx::Rect &previous_bounds) override;
  void OnThemeChanged() override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void VisibilityChanged(views::View *starting_from, bool is_visible) override;
  void OnMouseEntered(const ui::MouseEvent &event) override;
  void OnMouseExited(const ui::MouseEvent &event) override;

  // views::ViewObserver:
  void OnViewIsDeleting(views::View *observed_view) override;

  // views::WidgetObserver:
  void OnWidgetVisibilityChanged(views::Widget *widget, bool visible) override;
  void OnWidgetBoundsChanged(views::Widget *widget,
                             const gfx::Rect &new_bounds) override;
  void OnWidgetUserResizeStarted(views::Widget *widget) override;
  void OnWidgetUserResizeEnded(views::Widget *widget) override;
  void OnWidgetDestroying(views::Widget *widget) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator &accelerator) override;
  bool CanHandleAccelerators() const override;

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
  void InvalidateSpaceGlassSurface(bool resync_mac_glass = true);
  base::WeakPtr<AssSidebarView> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

private:
  class ResizeHandleView;
  class CompactHoverEventObserver;
  class CompactHoverOverlay;
  class SidebarWebObserver;

  void BuildLayout();
  void RefreshPalette();
  void EnsureSpaceGlassSynced();
  void OnSidebarFirstVisuallyNonEmptyPaint();
  void SyncBackdropAndWindowColor(SkColor chrome);
  void UpdateIsOnFirstSpace();
  void ClearBlendFallback();
  void ApplyCollapsedState(bool animate = true);
  void SettleModeSpringsImmediate();
  void StartSpringIfNeeded();
  void StepModeSprings();
  bool IsModeAnimating() const;
  ChromeMode TargetChromeMode() const;
  float TargetSidebarW() const;
  float TargetBarH() const;
  void SyncWebChromeMode(bool force = false);
  void MaybeShowWelcomeModal();
  void MaybeStartLaunchContentFade();
  void EnsureLaunchContentOpacityRestored();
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
  raw_ptr<views::View> chrome_backdrop_ = nullptr;
  base::RepeatingClosure contents_bg_sync_cb_;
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
  bool space_glass_ = false;
  bool applied_space_glass_ = false;
  bool main_window_glass_synced_ = false;
  bool last_library_visible_ = false;
  bool window_user_resizing_ = false;
  bool did_launch_fade_ = false;
  bool launch_fade_active_ = false;
  bool last_web_visible_ = false;
  gfx::Rect last_web_bounds_;
  gfx::Rect last_glass_widget_bounds_;
  bool blend_active_ = false;
  base::OneShotTimer launch_fade_guard_timer_;
  base::OneShotTimer blend_fallback_timer_;
  base::OneShotTimer hover_enter_timer_;
  base::OneShotTimer hover_collapse_timer_;
  base::RepeatingTimer spring_timer_;
  base::TimeTicks spring_last_ts_;
  float sidebar_w_ = static_cast<float>(kSidebarDefaultWidth);
  float sidebar_vel_ = 0.0f;
  float bar_h_ = 0.0f;
  float bar_vel_ = 0.0f;
  float active_bar_full_h_ = static_cast<float>(kCollapsedBarHeight);
  std::optional<ChromeMode> last_synced_web_mode_;
  std::unique_ptr<CompactHoverEventObserver> hover_event_observer_;
  std::unique_ptr<views::EventMonitor> hover_event_monitor_;
  std::unique_ptr<CompactHoverOverlay> hover_overlay_;
  std::unique_ptr<AssAgentOverlayWidget> agent_overlay_;
  std::unique_ptr<SidebarWebObserver> web_observer_;

  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<ResizeHandleView> resize_handle_ = nullptr;
  raw_ptr<views::View> extension_popup_anchor_ = nullptr;
  std::unique_ptr<AssWheelMonitorMac> wheel_monitor_;
  std::optional<SkColor> blend_chrome_color_;
  AssChromeWebDelegate web_delegate_;

  base::ScopedObservation<ThemeService, ThemeServiceObserver>
      theme_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      content_anchor_observation_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  raw_ptr<views::FocusManager> registered_focus_manager_ = nullptr;

  base::WeakPtrFactory<AssSidebarView> weak_factory_{this};
};

} // namespace ass_sidebar

#endif // CHROME_BROWSER_ASS_SIDEBAR_ASS_SIDEBAR_VIEW_H_
