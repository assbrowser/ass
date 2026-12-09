// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_agent/ass_agent_bridge.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace ass_agent {

namespace {

AssAgentService* ServiceFor(BrowserWindowInterface* browser) {
  if (!browser || !browser->GetProfile()) {
    return nullptr;
  }
  return AssAgentServiceFactory::GetForProfile(browser->GetProfile());
}

}  // namespace

ChromiumAgentBridge::ChromiumAgentBridge(BrowserWindowInterface* browser)
    : browser_(browser) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
}

ChromiumAgentBridge::~ChromiumAgentBridge() = default;

uint32_t ChromiumAgentBridge::OpenTab(uint64_t agent_id,
                                      const std::string& url,
                                      const std::string& requested_space,
                                      std::string* opened_space_out,
                                      std::string* error_out) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  AssAgentService* service = ServiceFor(browser_);
  if (!service || !service->CheckAccess(agent_id, std::nullopt)) {
    if (error_out) {
      *error_out = "access denied";
    }
    return 0;
  }

  const GURL gurl(url);
  if (!AssAgentService::IsAllowedWebUrl(gurl)) {
    service->AppendAuditLog(agent_id, "tab_open", std::nullopt, std::string(),
                            "rejected_non_web_url");
    if (error_out) {
      *error_out = "that address is not a web page";
    }
    return 0;
  }
  if (!service->IsUrlAllowedForAgent(agent_id, gurl)) {
    service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                            "rejected_out_of_scope");
    if (error_out) {
      *error_out = "blocked by this agent's permission scope or domain allowlist";
    }
    return 0;
  }
  if (service->CountAgentTabs(agent_id) >= service->MaxTabsForScope()) {
    service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                            "too_many_tabs");
    if (error_out) {
      *error_out = "too many agent tabs are already open";
    }
    return 0;
  }

  Profile* profile = browser_->GetProfile();
  const AgentSpaceHooks& hooks = GetAgentSpaceHooks();
  std::string target_space;
  content::WebContents* contents = nullptr;

  if (!hooks.open_background_tab_in_space || !hooks.ensure_agent_space ||
      !hooks.is_space_allowed_for_agents) {
    // Fail closed: never open an agent tab in the human's default partition.
    service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                            "space_hooks_unavailable");
    if (error_out) {
      *error_out = "agent space isolation is not initialized";
    }
    return 0;
  }

  if (!requested_space.empty() && requested_space != "agent") {
    if (!hooks.is_space_allowed_for_agents.Run(profile, requested_space)) {
      service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                              "space_not_allowed");
      if (error_out) {
        *error_out =
            "agents are not allowed in that Space; enable 'Allow agents in this Space' in Edit Space";
      }
      return 0;
    }
    target_space = requested_space;
  } else {
    target_space = hooks.ensure_agent_space.Run(profile);
    if (target_space.empty() ||
        !hooks.is_space_allowed_for_agents.Run(profile, target_space)) {
      service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                              "agent_space_unavailable");
      if (error_out) {
        *error_out = "the isolated Agent Space could not be created";
      }
      return 0;
    }
  }
  uint32_t tab_id = 0;
  contents = hooks.open_background_tab_in_space.Run(
      browser_, gurl, target_space,
      base::BindOnce(
          [](AssAgentService* svc, uint64_t aid, uint32_t* tid_out,
             content::WebContents* wc) {
            *tid_out = svc->TagTabForAgent(wc, aid);
          },
          service, agent_id, &tab_id));

  if (!contents || tab_id == 0) {
    service->AppendAuditLog(agent_id, "tab_open", std::nullopt, gurl.spec(),
                            "failed");
    if (error_out) {
      *error_out = "the tab could not be opened";
    }
    return 0;
  }

  service->EnsureCdpSessionForTab(tab_id);
  if (opened_space_out) {
    *opened_space_out = target_space;
  }
  service->AppendAuditLog(agent_id, "tab_open", tab_id, gurl.spec(), "ok");
  return tab_id;
}

bool ChromiumAgentBridge::NavigateTab(uint64_t agent_id,
                                      uint32_t tab_id,
                                      const std::string& url) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  AssAgentService* service = ServiceFor(browser_);
  if (!service || !service->CheckAccess(agent_id, tab_id) ||
      !service->EnsureTabBoundForAgent(agent_id, tab_id)) {
    return false;
  }

  const GURL gurl(url);
  if (!AssAgentService::IsAllowedWebUrl(gurl)) {
    service->AppendAuditLog(agent_id, "tab_navigate", tab_id, std::string(),
                            "rejected_non_web_url");
    return false;
  }
  if (!service->IsUrlAllowedForTab(agent_id, tab_id, gurl)) {
    service->AppendAuditLog(agent_id, "tab_navigate", tab_id, gurl.spec(),
                            "rejected_out_of_scope");
    return false;
  }

  content::WebContents* contents = service->FindWebContentsByTabId(tab_id);
  if (!contents ||
      browser_->tab_strip_model()->GetIndexOfWebContents(contents) ==
          TabStripModel::kNoTab) {
    service->AppendAuditLog(agent_id, "tab_navigate", tab_id, gurl.spec(),
                            "no_such_tab");
    return false;
  }

  service->InvalidateTabSnapshot(agent_id, tab_id);
  service->EnsureCdpSessionForTab(tab_id);
  content::NavigationController::LoadURLParams load_params(gurl);
  load_params.transition_type = ui::PAGE_TRANSITION_TYPED;
  load_params.referrer = content::Referrer();
  contents->GetController().LoadURLWithParams(load_params);

  service->AppendAuditLog(agent_id, "tab_navigate", tab_id, gurl.spec(), "ok");
  return true;
}

std::vector<TabSnapshot> ChromiumAgentBridge::ListTabs(uint64_t agent_id) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  std::vector<TabSnapshot> snapshots;
  AssAgentService* service = ServiceFor(browser_);
  if (!service || !service->CheckAccess(agent_id, std::nullopt) ||
      !browser_->tab_strip_model()) {
    return snapshots;
  }

  Profile* profile = browser_->GetProfile();
  const AgentSpaceHooks& hooks = GetAgentSpaceHooks();
  const bool check_space_access =
      profile && !profile->IsOffTheRecord() && hooks.get_tab_space_id &&
      hooks.is_space_allowed_for_agents && !service->IsIsolatedHeadlessWorker();

  TabStripModel* model = browser_->tab_strip_model();
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* contents = model->GetWebContentsAt(i);
    if (!contents) {
      continue;
    }
    const GURL committed_url = contents->GetLastCommittedURL();
    const GURL effective_url =
        (committed_url.is_valid() && !committed_url.is_empty())
            ? committed_url
            : contents->GetVisibleURL();
    const auto* tag = AgentTabTag::FromWebContents(contents);
    if (tag && tag->taken_over()) {
      continue;
    }
    if (!effective_url.is_empty()) {
      if (!service->IsUrlAllowedForScope(effective_url) ||
          !service->IsUrlAllowedForAgent(agent_id, effective_url)) {
        continue;
      }
    } else if (!tag || tag->agent_id() != agent_id) {
      continue;
    }

    const std::string tab_space =
        hooks.get_tab_space_id ? hooks.get_tab_space_id.Run(contents)
                               : std::string();
    uint32_t tab_id = 0;
    if (tag) {
      if (!service->CanAgentAccessTab(agent_id, contents, tag)) {
        continue;
      }
      tab_id = tag->tab_id();
    } else {
      if (!check_space_access || tab_space.empty() ||
          effective_url.is_empty() ||
          !AssAgentService::IsAllowedWebUrl(effective_url) ||
          !hooks.is_space_allowed_for_agents.Run(profile, tab_space)) {
        continue;
      }
      tab_id = service->EnsureSpaceAccessibleTab(contents);
      if (tab_id == 0) {
        continue;
      }
      tag = AgentTabTag::FromWebContents(contents);
    }

    if (!tag) {
      continue;
    }
    TabSnapshot snap;
    snap.id = tab_id;
    snap.address = effective_url.spec();
    snap.title = base::UTF16ToUTF8(contents->GetTitle());
    snap.space = tab_space;
    snap.loading = contents->IsLoading();
    snap.seen_on_screen = tag->seen_on_screen();
    snapshots.push_back(std::move(snap));
  }
  return snapshots;
}

bool ChromiumAgentBridge::CloseTab(uint64_t agent_id, uint32_t tab_id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  AssAgentService* service = ServiceFor(browser_);
  if (!service || !service->CheckAccess(agent_id, tab_id) ||
      !browser_->tab_strip_model()) {
    return false;
  }

  content::WebContents* contents = service->FindWebContentsByTabId(tab_id);
  if (!contents) {
    return false;
  }
  int index = browser_->tab_strip_model()->GetIndexOfWebContents(contents);
  if (index == TabStripModel::kNoTab) {
    return false;
  }

  std::string url = contents->GetLastCommittedURL().spec();
  service->InvalidateTabSnapshot(agent_id, tab_id);
  service->DropCdpSessionForTab(tab_id);
  browser_->tab_strip_model()->CloseWebContentsAt(index,
                                                  TabCloseTypes::CLOSE_NONE);
  service->AppendAuditLog(agent_id, "tab_close", tab_id, url, "ok");
  return true;
}

void ChromiumAgentBridge::TakeOverTab(uint32_t tab_id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (AssAgentService* service = ServiceFor(browser_)) {
    service->TakeOverTab(tab_id);
  }
}

}  // namespace ass_agent
