// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_LIBRARY_VIEW_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_LIBRARY_VIEW_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/view.h"

class BrowserWindowInterface;

namespace views {
class FocusManager;
class WebView;
}  // namespace views

namespace ass_sidebar {

class AssSidebarView;

// Pre-mounted, GPU-animated Library view inside `BrowserView`
// (`chrome://ass-library/`).
//
// Supports two layout modes:
// - Drawer mode (`History`, `Bookmarks`, `Downloads`, `Extensions`): 384 px
//   rail + list drawer on the left while the live webpage stays visible and
//   interactive on the right.
// - Full-width mode (`Spaces`): edge-to-edge multi-column Spaces board.
//
// Tracks 1:1 macOS trackpad swipe progress (`open_progress_` in
// `[0, 1]` with rubber-band damping) and settles with a 120 Hz underdamped
// spring on both open and retract. Preserves macOS 38 px native traffic lights
// and window dragging in the top-left rail region.
class AssLibraryView : public views::View,
                       public content::WebContentsObserver {
  METADATA_HEADER(AssLibraryView, views::View)

 public:
  explicit AssLibraryView(BrowserWindowInterface* browser);
  ~AssLibraryView() override;

  AssLibraryView(const AssLibraryView&) = delete;
  AssLibraryView& operator=(const AssLibraryView&) = delete;

  void RegisterAccelerators(views::FocusManager* focus_manager);
  void SetSidebarView(AssSidebarView* sidebar);

  void Open(const std::string& query);
  void Close();
  void CloseImmediate();
  void PostClose();
  void RefreshPalette();

  // Switches between `"drawer"` (live webpage visible on right) and `"full"`
  // (edge-to-edge Spaces board).
  void SetLayoutMode(const std::string& mode);

  // Drives 1:1 finger-tracked swipe in/out (`"start"`, `"progress"`, `"end"`,
  // `"cancel"`). `progress` is in `[0, 1]` (overshoot rubber-banded);
  // `velocity` is normalized units/second toward the target direction.
  void HandleSwipe(const std::string& action, double progress, double velocity);

  bool IsOpen() const { return is_open_; }
  bool IsSwiping() const { return is_swiping_; }
  bool IsFullWidthMode() const { return full_width_mode_; }
  content::WebContents* GetWebContents() const;
  bool IsPositionInWindowCaption(const gfx::Point& point) const;

  // views::View:
  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override;
  gfx::Size GetMinimumSize() const override;
  void Layout(PassKey) override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void OnThemeChanged() override;
  void RemovedFromWidget() override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFirstVisuallyNonEmptyPaint() override;

 private:
  void EnsureLoaded(const std::string& initial_tab);
  void ApplyWebBackground();
  void ApplyBorderForMode();
  void ApplyProgressVisuals();
  void SyncWebViewBounds();
  int FullWidthOvershootOffset() const;
  void BeginPendingOpenLaunch(bool cold_load);
  void OnVisualStateReady(uint64_t launch_id, bool success);
  void LaunchPendingOpenSpring(uint64_t launch_id);
  void CancelPendingOpenLaunch();
  void StartSpringLoop();
  void AnimateTo(float target, float initial_velocity = 0.0f);
  void StepSpring();
  void FinishSettledState();
  bool IsRightSide() const;

  static float RubberBand(float offset, float dimension, float constant);
  static std::string ExtractTabFromQuery(const std::string& query);

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<AssSidebarView> sidebar_view_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<views::FocusManager> registered_focus_manager_ = nullptr;
  AssChromeWebDelegate web_delegate_;

  bool loaded_ = false;
  bool first_paint_done_ = false;
  bool waiting_for_open_paint_ = false;
  bool is_open_ = false;
  bool full_width_mode_ = true;
  bool is_swiping_ = false;
  bool swipe_started_open_ = false;
  bool closing_ = false;
  bool retract_tuck_active_ = false;
  uint64_t pending_open_launch_id_ = 0;

  float open_progress_ = 0.0f;
  float swipe_start_progress_ = 0.0f;
  float spring_target_ = 0.0f;
  float spring_velocity_ = 0.0f;
  // Smoothly springs between 0.0 (384px Drawer) and 1.0 (Full-width Spaces)
  // so toggling Library tabs physically pushes the webpage in/out at 120 Hz.
  float width_mix_ = 1.0f;
  float width_target_ = 1.0f;
  float width_velocity_ = 0.0f;
  base::TimeTicks last_spring_tick_;
  base::RepeatingTimer spring_timer_;
  base::OneShotTimer open_fallback_timer_;

  base::WeakPtrFactory<AssLibraryView> close_weak_factory_{this};
  base::WeakPtrFactory<AssLibraryView> weak_factory_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_LIBRARY_VIEW_H_
