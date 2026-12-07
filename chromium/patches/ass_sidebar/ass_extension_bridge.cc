// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_sidebar/ass_extension_bridge.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/task/single_thread_task_runner.h"
#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/extensions/extension_action_runner.h"
#include "chrome/browser/extensions/extension_context_menu_model.h"
#include "chrome/browser/extensions/extension_view_host.h"
#include "chrome/browser/extensions/extension_view_host_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/extensions/extension_popup.h"
#include "chrome/browser/ui/views/extensions/extension_view_views.h"
#include "components/sessions/content/session_tab_helper.h"
#include "content/public/browser/web_contents.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/extension_host.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/common/manifest_handlers/options_page_info.h"
#include "ui/base/mojom/menu_source_type.mojom.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/bubble/bubble_border.h"
#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/controls/menu/menu_types.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"
#include "url/gurl.h"

namespace ass_sidebar {

namespace {

// Keeps the owning browser window painted as active while an extension action
// bubble holds activation, preventing Space-frame dimming/theme blips.
class ExtensionPopupPaintLockObserver : public views::WidgetObserver {
 public:
  ExtensionPopupPaintLockObserver(
      views::Widget* parent_widget,
      std::unique_ptr<views::Widget::PaintAsActiveLock> lock)
      : lock_(std::move(lock)) {
    if (parent_widget) {
      parent_obs_.Observe(parent_widget);
    }
  }

  ExtensionPopupPaintLockObserver(const ExtensionPopupPaintLockObserver&) =
      delete;
  ExtensionPopupPaintLockObserver& operator=(
      const ExtensionPopupPaintLockObserver&) = delete;
  ~ExtensionPopupPaintLockObserver() override = default;

  void ObservePopupWidget(views::Widget* popup_widget) {
    if (!popup_widget) {
      CleanupAndDelete();
      return;
    }
    popup_obs_.Observe(popup_widget);
  }

  void OnPopupResult(extensions::ExtensionHost* popup_host) {
    if (!popup_host) {
      CleanupAndDelete();
      return;
    }
    shown_ = true;
  }

  base::WeakPtr<ExtensionPopupPaintLockObserver> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

  // views::WidgetObserver:
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override {
    if (widget == popup_obs_.GetSource() && shown_ && !visible) {
      CleanupAndDelete();
    }
  }

  void OnWidgetDestroying(views::Widget* widget) override {
    if (widget == popup_obs_.GetSource() || widget == parent_obs_.GetSource()) {
      CleanupAndDelete();
    }
  }

 private:
  void CleanupAndDelete() {
    popup_obs_.Reset();
    parent_obs_.Reset();
    lock_.reset();
    delete this;
  }

  std::unique_ptr<views::Widget::PaintAsActiveLock> lock_;
  bool shown_ = false;
  base::ScopedObservation<views::Widget, views::WidgetObserver> popup_obs_{
      this};
  base::ScopedObservation<views::Widget, views::WidgetObserver> parent_obs_{
      this};
  base::WeakPtrFactory<ExtensionPopupPaintLockObserver> weak_factory_{this};
};

void ShowExtensionPopupInternal(BrowserWindowInterface* browser,
                                const std::string& extension_id,
                                int rel_x,
                                int rel_y,
                                PopupShowAction show_action_mode) {
  if (!browser || extension_id.empty()) {
    return;
  }
  Profile* profile = browser->GetProfile();
  if (!profile) {
    return;
  }

  AssSidebarView* sidebar = AssSidebarView::FromBrowser(browser);
  views::View* anchor =
      sidebar ? sidebar->PrepareExtensionPopupAnchor(rel_x, rel_y) : nullptr;

  auto* reg = extensions::ExtensionRegistry::Get(profile);
  const extensions::Extension* ext =
      reg ? reg->enabled_extensions().GetByID(extension_id) : nullptr;
  if (!ext) {
    ass_webui::OpenOrFocusAssPage(browser, "extensions");
    return;
  }

  auto* action_manager = extensions::ExtensionActionManager::Get(profile);
  extensions::ExtensionAction* action =
      action_manager ? action_manager->GetExtensionAction(*ext) : nullptr;
  content::WebContents* active_wc =
      browser->GetTabStripModel()
          ? browser->GetTabStripModel()->GetActiveWebContents()
          : nullptr;

  if (action && active_wc) {
    const int tab_id = sessions::SessionTabHelper::IdForTab(active_wc).id();
    extensions::ExtensionActionRunner* runner =
        extensions::ExtensionActionRunner::GetForWebContents(active_wc);
    const extensions::ExtensionAction::ShowAction show_action =
        (show_action_mode == PopupShowAction::kShowAndInspect)
            ? (action->HasPopup(tab_id)
                   ? extensions::ExtensionAction::ShowAction::kShowPopup
                   : extensions::ExtensionAction::ShowAction::kNone)
            : (runner ? runner->RunAction(ext, /*grant_tab_permissions=*/true)
                      : (action->HasPopup(tab_id)
                             ? extensions::ExtensionAction::ShowAction::kShowPopup
                             : extensions::ExtensionAction::ShowAction::kNone));
    if (show_action == extensions::ExtensionAction::ShowAction::kShowPopup) {
      const GURL popup_url = action->GetPopupUrl(tab_id);
      if (popup_url.is_valid() && anchor && anchor->GetWidget()) {
        auto host = extensions::ExtensionViewHostFactory::CreatePopupHost(
            *ext, popup_url, browser);
        if (host) {
          // Always drop downward (`TOP_LEFT` / `TOP_RIGHT`) from the 1x1 anchor
          // right below the clicked icon so Chromium gives the popup the full
          // browser height below instead of clipping against the top of screen.
          const views::BubbleBorder::Arrow arrow =
              (sidebar && sidebar->IsRightSide())
                  ? views::BubbleBorder::TOP_RIGHT
                  : views::BubbleBorder::TOP_LEFT;
          views::Widget* parent_widget =
              anchor->GetWidget()->GetPrimaryWindowWidget();
          if (!parent_widget) {
            parent_widget = anchor->GetWidget();
          }
          std::unique_ptr<views::Widget::PaintAsActiveLock> active_lock =
              parent_widget ? parent_widget->LockPaintAsActive() : nullptr;
          base::WeakPtr<ExtensionPopupPaintLockObserver> lock_observer;
          ShowPopupCallback show_cb = base::DoNothing();
          if (active_lock) {
            auto* observer = new ExtensionPopupPaintLockObserver(
                parent_widget, std::move(active_lock));
            lock_observer = observer->GetWeakPtr();
            show_cb = base::BindOnce(
                &ExtensionPopupPaintLockObserver::OnPopupResult, lock_observer);
          }
          extensions::ExtensionViewHost* host_ptr = host.get();
          ExtensionPopup::ShowPopup(
              browser, std::move(host), views::BubbleAnchor(anchor), arrow,
              show_action_mode, std::move(show_cb));
          if (lock_observer) {
            ExtensionViewViews* ext_view =
                host_ptr && host_ptr->view()
                    ? static_cast<ExtensionViewViews*>(host_ptr->view())
                    : nullptr;
            lock_observer->ObservePopupWidget(
                ext_view ? ext_view->GetWidget() : nullptr);
          }
          return;
        }
      }
    }
    if (action->GetIsVisible(tab_id)) {
      return;
    }
  }

  const GURL& opts = extensions::OptionsPageInfo::GetOptionsPage(ext);
  if (opts.is_valid()) {
    NavigateParams params(browser, opts, ui::PAGE_TRANSITION_LINK);
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
    return;
  }
  ass_webui::OpenOrFocusAssPage(browser, "extensions");
}

class AssExtensionMenuSession
    : public extensions::ExtensionContextMenuModel::PopupDelegate,
      public views::WidgetObserver {
 public:
  AssExtensionMenuSession(BrowserWindowInterface* browser,
                          const extensions::Extension* ext,
                          bool is_pinned,
                          int rel_x,
                          int rel_y)
      : browser_(browser),
        profile_(browser ? browser->GetProfile() : nullptr),
        extension_id_(ext->id()),
        rel_x_(rel_x),
        rel_y_(rel_y) {
    model_ = std::make_unique<extensions::ExtensionContextMenuModel>(
        ext, browser_, is_pinned, this, /*can_show_icon_in_toolbar=*/true,
        extensions::ExtensionContextMenuModel::ContextMenuSource::
            kToolbarAction);
    runner_ = std::make_unique<views::MenuRunner>(
        model_.get(),
        views::MenuRunner::CONTEXT_MENU | views::MenuRunner::HAS_MNEMONICS,
        base::BindRepeating(&AssExtensionMenuSession::OnMenuClosed,
                            weak_factory_.GetWeakPtr()));
  }

  ~AssExtensionMenuSession() override {
    closing_ = true;
    weak_factory_.InvalidateWeakPtrs();
    parent_obs_.Reset();
    browser_ = nullptr;
    profile_ = nullptr;
    if (runner_ && runner_->IsRunning()) {
      runner_->Cancel();
    }
  }

  void Run(views::Widget* parent, const gfx::Point& screen_pt) {
    if (!parent || !runner_) {
      return;
    }
    parent_obs_.Observe(parent);
    runner_->RunMenuAt(parent, /*button_controller=*/nullptr,
                       gfx::Rect(screen_pt, gfx::Size(1, 1)),
                       views::MenuAnchorPosition::kTopLeft,
                       ui::mojom::MenuSourceType::kMouse);
  }

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override {
    if (widget != parent_obs_.GetSource()) {
      return;
    }
    parent_obs_.Reset();
    closing_ = true;
    weak_factory_.InvalidateWeakPtrs();
    BrowserWindowInterface* browser = browser_;
    browser_ = nullptr;
    profile_ = nullptr;
    if (runner_ && runner_->IsRunning()) {
      runner_->Cancel();
    }
    if (browser) {
      ScheduleEraseSession(browser, this);
    }
  }

  // extensions::ExtensionContextMenuModel::PopupDelegate:
  void InspectPopup() override {
    if (closing_ || !browser_) {
      return;
    }
    ShowExtensionPopupInternal(browser_, extension_id_, rel_x_, rel_y_,
                               PopupShowAction::kShowAndInspect);
  }

  content::WebContents* GetCurrentWebContents() const override {
    if (!closing_ && browser_ && browser_->GetTabStripModel()) {
      return browser_->GetTabStripModel()->GetActiveWebContents();
    }
    return nullptr;
  }

 private:
  static void ScheduleEraseSession(BrowserWindowInterface* browser,
                                   AssExtensionMenuSession* expected);

  void OnMenuClosed() {
    if (closing_) {
      return;
    }
    closing_ = true;
    parent_obs_.Reset();
    Profile* profile = profile_;
    BrowserWindowInterface* browser = browser_;
    profile_ = nullptr;
    browser_ = nullptr;
    if (profile) {
      if (!profile->IsOffTheRecord() && profile->GetPrefs()) {
        if (auto* ext_prefs = extensions::ExtensionPrefs::Get(profile)) {
          const auto pinned_now = ext_prefs->GetPinnedExtensions();
          const bool is_pinned_now =
              std::ranges::contains(pinned_now, extension_id_);
          const std::string active_pid =
              ass_webui::ResolveActiveSpaceProfileId(profile->GetPrefs());
          ass_webui::SetProfileExtensionPinned(profile, active_pid,
                                               extension_id_, is_pinned_now);
        }
      }
      ass_webui::NotifySpacesChanged(profile);
    }
    if (browser) {
      ScheduleEraseSession(browser, this);
    }
  }

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<Profile> profile_;
  std::string extension_id_;
  int rel_x_ = -1;
  int rel_y_ = -1;
  bool closing_ = false;
  std::unique_ptr<extensions::ExtensionContextMenuModel> model_;
  std::unique_ptr<views::MenuRunner> runner_;
  base::ScopedObservation<views::Widget, views::WidgetObserver> parent_obs_{
      this};
  base::WeakPtrFactory<AssExtensionMenuSession> weak_factory_{this};
};

std::unordered_map<BrowserWindowInterface*,
                   std::unique_ptr<AssExtensionMenuSession>>&
ActiveMenuSessions() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface*,
                         std::unique_ptr<AssExtensionMenuSession>>>
      sessions;
  return *sessions;
}

// static
void AssExtensionMenuSession::ScheduleEraseSession(
    BrowserWindowInterface* browser,
    AssExtensionMenuSession* expected) {
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](BrowserWindowInterface* b, AssExtensionMenuSession* exp) {
            auto& sessions = ActiveMenuSessions();
            if (auto it = sessions.find(b);
                it != sessions.end() && it->second.get() == exp) {
              sessions.erase(it);
              if (AssSidebarView* sidebar = AssSidebarView::FromBrowser(b)) {
                sidebar->SetExtensionMenuOpen(false);
              }
            }
          },
          browser, expected));
}

}  // namespace

void RegisterExtensionActionHandler(BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  ass_webui::RegisterOpenExtensionCallback(
      browser,
      base::BindRepeating(&OpenExtensionActionForBrowser,
                          base::Unretained(browser)));
  ass_webui::RegisterOpenExtensionMenuCallback(
      browser,
      base::BindRepeating(&OpenExtensionContextMenuForBrowser,
                          base::Unretained(browser)));
  ass_webui::RegisterCloseExtensionMenusCallback(
      browser,
      base::BindRepeating(&CloseExtensionMenusForBrowser,
                          base::Unretained(browser)));
}

void CloseExtensionMenusForBrowser(BrowserWindowInterface* browser) {
  if (browser) {
    ActiveMenuSessions().erase(browser);
    if (AssSidebarView* sidebar = AssSidebarView::FromBrowser(browser)) {
      sidebar->SetExtensionMenuOpen(false);
    }
  }
}

void OpenExtensionActionForBrowser(BrowserWindowInterface* browser,
                                   const std::string& extension_id,
                                   int rel_x,
                                   int rel_y) {
  ShowExtensionPopupInternal(browser, extension_id, rel_x, rel_y,
                             PopupShowAction::kShow);
}

void OpenExtensionContextMenuForBrowser(BrowserWindowInterface* browser,
                                        const std::string& extension_id,
                                        int rel_x,
                                        int rel_y) {
  if (!browser || extension_id.empty()) {
    return;
  }
  Profile* profile = browser->GetProfile();
  AssSidebarView* sidebar = AssSidebarView::FromBrowser(browser);
  if (!profile || !sidebar || !sidebar->GetWidget()) {
    return;
  }
  auto* reg = extensions::ExtensionRegistry::Get(profile);
  const extensions::Extension* ext =
      reg ? reg->enabled_extensions().GetByID(extension_id) : nullptr;
  if (!ext) {
    return;
  }
  bool is_pinned = false;
  if (!profile->IsOffTheRecord() && profile->GetPrefs()) {
    const std::string active_pid =
        ass_webui::ResolveActiveSpaceProfileId(profile->GetPrefs());
    const auto pinned =
        ass_webui::GetProfilePinnedExtensionIds(profile, active_pid);
    is_pinned = std::ranges::contains(pinned, extension_id);
  } else if (auto* prefs = extensions::ExtensionPrefs::Get(profile)) {
    const auto pinned = prefs->GetPinnedExtensions();
    is_pinned = std::ranges::contains(pinned, extension_id);
  }
  gfx::Point screen_pt;
  if (auto* screen = display::Screen::Get()) {
    screen_pt = screen->GetCursorScreenPoint();
  } else {
    screen_pt = sidebar->ResolveExtensionMenuScreenPoint(rel_x, rel_y);
  }
  ActiveMenuSessions().erase(browser);
  auto session = std::make_unique<AssExtensionMenuSession>(
      browser, ext, is_pinned, rel_x, rel_y);
  AssExtensionMenuSession* session_ptr = session.get();
  ActiveMenuSessions()[browser] = std::move(session);
  sidebar->SetExtensionMenuOpen(true);
  session_ptr->Run(sidebar->GetWidget(), screen_pt);
}

}  // namespace ass_sidebar
