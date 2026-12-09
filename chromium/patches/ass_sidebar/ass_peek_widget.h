// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_WIDGET_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "components/favicon/core/favicon_driver.h"
#include "components/favicon/core/favicon_driver_observer.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_observer.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ass_sidebar/ass_peek_mac.h"
#endif

class BrowserWindowInterface;
class Profile;

namespace content {
class FileSelectListener;
class RenderFrameHost;
class WebContents;
} // namespace content

namespace views {
class Button;
class Label;
class MenuRunner;
class Textfield;
class ViewDecoration;
class WebView;
class Widget;
} // namespace views

namespace ass_sidebar {

inline constexpr int kPeekEnterDurationMs = 240;
inline constexpr int kPeekScrimFadeInMs = 220;
inline constexpr int kPeekExitDurationMs = 150;

// Native `views::Widget` Link Peek modal over the active WebContents container.
//
// - Overlays only the active page container (never covers the sidebar).
// - Loads the peeked URL in a live off-strip `content::WebContents` inheriting
//   the active Space Profile's StoragePartition.
// - Frameless modal card with sleek right-hand floating glass action column:
//   - Close (`×`, `Esc`)
//   - Promote to Full Tab (`⤢`, `Cmd+O`)
//   - Open in Split View (`◫`, `Cmd+Opt+O`)
//   - Copy Link + Space Switcher pill
class AssPeekWidget : public content::WebContentsObserver,
                      public content::WebContentsDelegate,
                      public views::ViewObserver,
                      public views::WidgetObserver,
                      public ProfileObserver,
                      public ui::AcceleratorTarget,
                      public ui::SimpleMenuModel::Delegate,
                      public views::TextfieldController,
                      public favicon::FaviconDriverObserver {
public:
  static void ShowForBrowser(BrowserWindowInterface *browser,
                             views::View *contents_container, const GURL &url);
  static content::WebContents *
  ShowAdoptedForBrowser(BrowserWindowInterface *browser,
                        std::unique_ptr<content::WebContents> &adopted_contents,
                        const GURL &target_url);
  static void ShowFloatingExternalUrl(Profile *profile, const GURL &url);
  static void ShowLittleAss(Profile *profile, const GURL &url);
  static void CloseForBrowser(BrowserWindowInterface *browser);
  static void CloseFloating();
  static bool IsOpenForBrowser(BrowserWindowInterface *browser);
  static void RegisterBrowserAnchor(BrowserWindowInterface *browser,
                                    views::View *contents_container);
  static void UnregisterBrowserAnchor(BrowserWindowInterface *browser);

  AssPeekWidget(
      BrowserWindowInterface *browser, Profile *profile,
      views::View *contents_container, const GURL &url,
      std::unique_ptr<content::WebContents> adopted_contents = nullptr,
      bool little_mode = false);
  ~AssPeekWidget() override;

  AssPeekWidget(const AssPeekWidget &) = delete;
  AssPeekWidget &operator=(const AssPeekWidget &) = delete;

  void PromoteToTab();
  void PromoteToSplitView();
  void Dismiss();

  void PostPromoteToTab();
  void PostPromoteToSplitView();
  void PostDismiss();

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void
  DidStartNavigation(content::NavigationHandle *navigation_handle) override;
  void
  DidFinishNavigation(content::NavigationHandle *navigation_handle) override;
  void DidFirstVisuallyNonEmptyPaint() override;
  void LoadProgressChanged(double progress) override;

  // content::WebContentsDelegate:
  content::KeyboardEventProcessingResult
  PreHandleKeyboardEvent(content::WebContents *source,
                         const input::NativeWebKeyboardEvent &event) override;
  bool HandleKeyboardEvent(content::WebContents *source,
                           const input::NativeWebKeyboardEvent &event) override;
  content::WebContents *
  OpenURLFromTab(content::WebContents *source,
                 const content::OpenURLParams &params,
                 base::OnceCallback<void(content::NavigationHandle &)>
                     navigation_handle_callback) override;
  void CloseContents(content::WebContents *source) override;
  void RunFileChooser(content::RenderFrameHost *render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams &params) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View *observed_view) override;
  void OnViewIsDeleting(views::View *observed_view) override;

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget *widget) override;

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile *profile) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator &accelerator) override;
  bool CanHandleAccelerators() const override;

  // ui::SimpleMenuModel::Delegate:
  bool IsCommandIdChecked(int command_id) const override;
  void ExecuteCommand(int command_id, int event_flags) override;

  // views::TextfieldController:
  bool HandleKeyEvent(views::Textfield *sender,
                      const ui::KeyEvent &key_event) override;

  // favicon::FaviconDriverObserver:
  void OnFaviconUpdated(favicon::FaviconDriver *favicon_driver,
                        NotificationIconType notification_icon_type,
                        const GURL &icon_url, bool icon_url_changed,
                        const gfx::Image &image) override;

private:
  class PeekScrimView;
  class PeekResizeOverlay;

  void InitWidget(const GURL &url,
                  std::unique_ptr<content::WebContents> adopted_contents);
  void PromoteInternal(bool in_split);
  void CopyCurrentUrl();
  void ClearCopyFeedback();
  void OpenSpaceSelectorMenu();
  void RefreshSpaceButtonLabel();
  void RefreshPaletteForSpace();
  void SwitchTargetSpace(std::string_view next_space_id,
                         const GURL &navigate_url = GURL());
  void CommitFloatingCardBounds(const gfx::Rect &card_screen_bounds,
                                bool persist);
  void CommitModalCardBounds(const gfx::Rect &card_local_bounds);
  const std::optional<gfx::Rect> &CustomModalCardBounds() const {
    return custom_modal_card_bounds_;
  }
  bool IsHeaderInteractiveControlAt(const gfx::Point &scrim_pt) const;
  bool IsInteractiveControlAtScreenPoint(const gfx::Point &screen_pt) const;
  void AttachAndObserveFavicon(content::WebContents *wc);
  void SyncWebViewCornerRadii();
  void ApplyWebBackground();
  void SyncBoundsToContainer();
  void UpdateUrlBar();
  void StartCardBloom(float target_scale, float target_dy,
                      float target_squeeze_p, base::TimeDelta duration,
                      bool exiting);
  void StepCardBloom();
  void CompleteEnterBloomNow();
  void PrepareContainerSqueeze();
  void ApplyContainerSqueeze(float p);
  void ResetContainerSqueezeImmediate();
  gfx::Transform DetachContainerTransformForPromote();
  void StartContainerPromoteExitAnimation(const gfx::Transform &from_tx);
  float BloomScale() const { return bloom_current_scale_; }
  float BloomOffsetY() const { return bloom_current_dy_; }
  void FinishDismiss();
#if BUILDFLAG(IS_MAC)
  void HandleMacMouseIntercept(PeekMacMouseKind kind,
                               const gfx::Point &screen_pt,
                               bool has_control_modifier,
                               int *out_cursor_edge_mask,
                               bool *out_consumed);
#endif

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<Profile> profile_;
  raw_ptr<views::View> contents_container_;
  SidebarPalette palette_;
  std::string target_space_id_;
  GURL initial_url_;
  bool space_manually_selected_ = false;
  std::vector<std::string> menu_space_ids_;

  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<content::WebContents> peek_contents_;

  raw_ptr<PeekScrimView> scrim_view_ = nullptr;
  raw_ptr<PeekResizeOverlay> resize_overlay_ = nullptr;
  raw_ptr<views::View> card_view_ = nullptr;
  raw_ptr<views::View> header_view_ = nullptr;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::View> actions_view_ = nullptr;
  raw_ptr<views::Button> back_btn_ = nullptr;
  raw_ptr<views::Button> forward_btn_ = nullptr;
  raw_ptr<views::Button> reload_btn_ = nullptr;
  raw_ptr<views::Button> space_btn_ = nullptr;
  raw_ptr<views::Button> copy_url_btn_ = nullptr;
  raw_ptr<views::Label> url_label_ = nullptr;
  raw_ptr<views::Textfield> url_field_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::vector<raw_ptr<views::View>> floating_header_actions_;
  std::optional<gfx::Rect> custom_modal_card_bounds_;

  std::unique_ptr<ui::SimpleMenuModel> space_menu_model_;
  std::unique_ptr<views::MenuRunner> space_menu_runner_;

  AssPopupRevealHelper reveal_helper_;
  base::OneShotTimer close_timer_;
  base::OneShotTimer copy_feedback_timer_;
  base::RepeatingTimer bloom_timer_;
  base::TimeTicks bloom_start_ts_;
  base::TimeDelta bloom_duration_;
  bool bloom_exiting_ = false;
  float bloom_start_scale_ = 1.0f;
  float bloom_target_scale_ = 1.0f;
  float bloom_current_scale_ = 1.0f;
  float bloom_start_dy_ = 0.0f;
  float bloom_target_dy_ = 0.0f;
  float bloom_current_dy_ = 0.0f;
  float squeeze_start_p_ = 0.0f;
  float squeeze_target_p_ = 0.0f;
  float squeeze_current_p_ = 0.0f;
  bool container_squeeze_enabled_ = false;
  bool applied_container_radii_ = false;
  bool preserve_container_exit_animation_ = false;
  bool little_mode_ = false;
  bool closing_ = false;
  bool erased_ = false;
#if BUILDFLAG(IS_MAC)
  ScopedPeekResizeMonitorMac resize_monitor_mac_;
  bool mac_dragging_ = false;
  bool mac_moving_window_ = false;
  int mac_active_edge_ = kPeekResizeEdgeNone;
  gfx::Point mac_drag_start_cursor_;
  gfx::Rect mac_drag_start_card_screen_;
  gfx::Rect mac_drag_start_card_local_;
#endif
  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  base::ScopedObservation<favicon::FaviconDriver,
                          favicon::FaviconDriverObserver>
      favicon_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      container_observation_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::WeakPtrFactory<AssPeekWidget> weak_factory_{this};
};

// Tracks Option+Click (`Alt+Click`), `Shift+Click`, and target="_blank" /
// new-window link navigations so valid `http(s)` links open immediately in
// `AssPeekWidget` when `ass.peek.enabled` is true.
class PeekAltClickTracker
    : public content::WebContentsObserver,
      public content::RenderWidgetHostObserver,
      public content::RenderWidgetHost::InputEventObserver {
public:
  explicit PeekAltClickTracker(BrowserWindowInterface *browser);
  ~PeekAltClickTracker() override;

  PeekAltClickTracker(const PeekAltClickTracker &) = delete;
  PeekAltClickTracker &operator=(const PeekAltClickTracker &) = delete;

  void OnTargetURLUpdated(content::WebContents *source, const GURL &url);
  bool ShouldInterceptDownload(const GURL &url);
  bool ShouldInterceptOpenUrl(content::WebContents *source, const GURL &url,
                              WindowOpenDisposition disposition,
                              ui::PageTransition transition);
  content::WebContents *
  MaybeInterceptNewContents(content::WebContents *source,
                            std::unique_ptr<content::WebContents> &new_contents,
                            const GURL &target_url,
                            WindowOpenDisposition disposition,
                            bool user_gesture);

  // content::WebContentsObserver:
  void RenderFrameHostChanged(content::RenderFrameHost *old_host,
                              content::RenderFrameHost *new_host) override;
  void WebContentsDestroyed() override;

  // content::RenderWidgetHostObserver:
  void RenderWidgetHostDestroyed(content::RenderWidgetHost *host) override;

  // content::RenderWidgetHost::InputEventObserver:
  void OnInputEvent(const content::RenderWidgetHost &host,
                    const blink::WebInputEvent &event,
                    InputEventSource source) override;

private:
  void ObserveCurrentRwh();
  void PostShowPeek(const GURL &url);
  bool IsPeekEnabled() const;

  raw_ptr<BrowserWindowInterface> browser_;
  GURL hovered_url_;
  bool mod_down_ = false;
  gfx::PointF mod_down_pos_;
  base::TimeTicks last_mod_click_time_;
  GURL suppressed_url_;
  base::TimeTicks suppressed_until_;

  base::ScopedObservation<content::RenderWidgetHost,
                          content::RenderWidgetHost::InputEventObserver>
      input_observation_{this};
  base::ScopedObservation<content::RenderWidgetHost,
                          content::RenderWidgetHostObserver>
      rwh_observation_{this};
  base::WeakPtrFactory<PeekAltClickTracker> weak_factory_{this};
};

} // namespace ass_sidebar

#endif // CHROME_BROWSER_ASS_SIDEBAR_ASS_PEEK_WIDGET_H_
