// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_SIDEBAR_ASS_MODAL_WIDGET_H_
#define CHROME_BROWSER_ASS_SIDEBAR_ASS_MODAL_WIDGET_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_sidebar/ass_chrome_web_delegate.h"
#include "chrome/browser/ass_sidebar/ass_popup_helpers.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/native_theme/native_theme_observer.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace ui {
class NativeTheme;
}  // namespace ui

namespace views {
class View;
class ViewDecoration;
class WebView;
class Widget;
}  // namespace views

namespace ass_sidebar {

// Real native floating modal window (`TYPE_POPUP` over translucent backdrop
// scrim) hosting Ass system sheets (`ass://settings`, `ass://theme`,
// `ass://agents`, `ass://history`, `ass://downloads`, `ass://extensions`,
// `ass://library`, `ass://welcome`) without spawning fake tabs.
class AssModalWidget : public views::ViewObserver,
                       public views::WidgetObserver,
                       public ui::AcceleratorTarget,
                       public ui::NativeThemeObserver,
                       public content::WebContentsObserver {
 public:
  static void ShowForBrowser(BrowserWindowInterface* browser,
                             views::View* anchor_view,
                             const std::string& host,
                             const std::string& query = "");
  static void CloseForBrowser(BrowserWindowInterface* browser);
  static bool IsOpenForBrowser(BrowserWindowInterface* browser);

  AssModalWidget(BrowserWindowInterface* browser,
                 views::View* anchor_view,
                 const std::string& host,
                 const std::string& query);
  AssModalWidget(const AssModalWidget&) = delete;
  AssModalWidget& operator=(const AssModalWidget&) = delete;
  ~AssModalWidget() override;

  void PostDismiss();
  const std::string& host() const { return host_; }

 private:
  class ModalScrimView;

  void InitWidget(const std::string& host, const std::string& query);
  void SyncBoundsToAnchor();
  void RefreshPalette();
  void ApplyWebBackground();
  void Dismiss();
  void CompleteDismiss();
  void QuickHideForReplacedModal();

  // content::WebContentsObserver:
  void RenderViewReady() override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFirstVisuallyNonEmptyPaint() override;

  // ui::NativeThemeObserver:
  void OnNativeThemeUpdated(ui::NativeTheme* observed_theme) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;

  // ui::AcceleratorTarget:
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  bool CanHandleAccelerators() const override;

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<views::View> anchor_view_ = nullptr;
  std::string host_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ModalScrimView> scrim_view_ = nullptr;
  raw_ptr<views::View> card_view_ = nullptr;
  std::unique_ptr<views::ViewDecoration> card_shadow_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  PrefChangeRegistrar pref_registrar_;
  AssChromeWebDelegate web_delegate_;
  AssPopupRevealHelper reveal_helper_;
  base::TimeTicks opened_at_;
  bool closing_ = false;
  bool dismiss_fading_ = false;
  base::OneShotTimer dismiss_tail_timer_;

  base::ScopedObservation<views::View, views::ViewObserver> anchor_observation_{
      this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::ScopedObservation<ui::NativeTheme, ui::NativeThemeObserver>
      native_theme_observation_{this};
  base::WeakPtrFactory<AssModalWidget> weak_factory_{this};
};

}  // namespace ass_sidebar

#endif  // CHROME_BROWSER_ASS_SIDEBAR_ASS_MODAL_WIDGET_H_
