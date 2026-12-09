// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_AGENT_ASS_AGENT_SERVICE_H_
#define CHROME_BROWSER_ASS_AGENT_ASS_AGENT_SERVICE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/scoped_observation.h"
#include "base/sequence_checker.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_keyed_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "components/keyed_service/core/keyed_service.h"
#include "components/pref_registry/pref_registry_syncable.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "url/origin.h"

class BrowserWindowInterface;
class Profile;
class GURL;

namespace base {
class FileDescriptorWatcher;
}  // namespace base

namespace content {
class BrowserContext;
class WebContents;
}  // namespace content

namespace user_prefs {
class PrefRegistrySyncable;
}  // namespace user_prefs

namespace ass_agent {

inline constexpr char kPrefAgentEnabled[] = "ass.agent.enabled";
inline constexpr char kPrefAgentScope[] = "ass.agent.scope";
inline constexpr char kAgentSocketFileName[] = "agent.sock";
inline constexpr char kAgentAuditLogFileName[] = "ass-agent-log.jsonl";
inline constexpr size_t kMaxTabsPerAgent = 8;
inline constexpr size_t kMaxConnections = 16;
inline constexpr size_t kMaxLineBytes = 1024 * 1024;

enum class AgentScope {
  kThisTab,
  kLocalhost,
  kFullSession,
};

// Hooks provided by `ass_webui` so `ass_agent` can create and query Spaces,
// open background tabs in Space-isolated StoragePartitions, query sanitized
// knowledge stores, and copy cookies across StoragePartitions in C++ without a
// circular GN dependency.
struct AgentSpaceHooks {
  base::RepeatingCallback<std::string(Profile*)> ensure_agent_space;
  base::RepeatingCallback<bool(Profile*, std::string_view)> has_space;
  base::RepeatingCallback<bool(Profile*, std::string_view)>
      is_space_allowed_for_agents;
  base::RepeatingCallback<content::WebContents*(
      BrowserWindowInterface*,
      const GURL&,
      std::string_view,
      base::OnceCallback<void(content::WebContents*)>)>
      open_background_tab_in_space;
  base::RepeatingCallback<std::string(content::WebContents*)> get_tab_space_id;

  // Browser-native Space, tab, knowledge, and zero-leak handoff hooks.
  base::RepeatingCallback<base::ListValue(Profile*, BrowserWindowInterface*)>
      list_spaces;
  base::RepeatingCallback<base::DictValue(Profile*,
                                          const base::DictValue&,
                                          std::string*)>
      create_space;
  base::RepeatingCallback<base::DictValue(Profile*,
                                          const base::DictValue&,
                                          std::string*)>
      update_space;
  base::RepeatingCallback<bool(BrowserWindowInterface*,
                               std::string_view,
                               std::string*)>
      switch_space;
  base::RepeatingCallback<content::WebContents*(
      BrowserWindowInterface*,
      content::WebContents*,
      std::string_view,
      base::OnceCallback<void(content::WebContents*)>,
      std::string*)>
      move_tab_to_space;
  base::RepeatingCallback<bool(BrowserWindowInterface*,
                               content::WebContents*,
                               bool,
                               std::string*)>
      pin_tab;
  base::RepeatingCallback<bool(BrowserWindowInterface*,
                               content::WebContents*,
                               content::WebContents*,
                               std::string*)>
      split_tabs;
  base::RepeatingCallback<void(
      Profile*,
      std::string,
      size_t,
      base::CancelableTaskTracker*,
      base::OnceCallback<void(base::ListValue)>)>
      query_history;
  base::RepeatingCallback<base::ListValue(Profile*, std::string_view, size_t)>
      query_bookmarks;
  base::RepeatingCallback<base::ListValue(Profile*, size_t)> list_downloads;
  base::RepeatingCallback<void(
      Profile*,
      std::string_view,
      std::string_view,
      std::vector<std::string>,
      base::OnceCallback<void(bool ok, int copied_count, std::string error)>)>
      copy_cookies_between_spaces;
};

void SetAgentSpaceHooks(AgentSpaceHooks hooks);
const AgentSpaceHooks& GetAgentSpaceHooks();

// Per-WebContents tag binding a Chromium tab to an agent session until closed
// or taken over by the human. Tracks whether the page has been visible on
// screen since navigation started, and holds a hidden capturer handle so
// background tabs in the Agent Space keep rendering and painting without
// stealing user focus.
class AgentTabTag : public content::WebContentsUserData<AgentTabTag>,
                    public content::WebContentsObserver {
 public:
  ~AgentTabTag() override;

  AgentTabTag(const AgentTabTag&) = delete;
  AgentTabTag& operator=(const AgentTabTag&) = delete;

  static void TagTab(content::WebContents* web_contents,
                     uint32_t tab_id,
                     uint64_t agent_id,
                     const std::string& owner_program,
                     base::RepeatingClosure on_doc_changed);

  uint32_t tab_id() const { return tab_id_; }
  uint64_t agent_id() const { return agent_id_; }
  const std::string& owner_program() const { return owner_program_; }
  void RebindAgent(uint64_t agent_id,
                   const std::string& owner_program = std::string()) {
    agent_id_ = agent_id;
    if (!owner_program.empty() && owner_program_.empty()) {
      owner_program_ = owner_program;
    }
  }
  uint64_t doc_generation() const { return doc_generation_; }
  bool taken_over() const { return taken_over_; }
  bool seen_on_screen() const { return seen_on_screen_; }
  bool explicitly_shared() const { return explicitly_shared_; }
  bool shared_with_any_agent() const { return shared_with_any_agent_; }
  bool space_accessible() const { return space_accessible_; }
  const std::optional<url::Origin>& pinned_origin() const {
    return pinned_origin_;
  }
  void SetExplicitlyShared(std::optional<url::Origin> origin) {
    explicitly_shared_ = true;
    pinned_origin_ = std::move(origin);
  }
  void SetSharedWithAnyAgent(bool shared) { shared_with_any_agent_ = shared; }
  void SetSpaceAccessible(bool accessible) { space_accessible_ = accessible; }
  void MarkRefusedNewTab() { refused_new_tab_ = true; }
  bool ConsumeRefusedNewTab() {
    bool was = refused_new_tab_;
    refused_new_tab_ = false;
    return was;
  }

  void ClearAgent(bool keep_owner_program = false, bool keep_shared = false);
  void MarkTakenOver();

  // content::WebContentsObserver:
  void OnVisibilityChanged(content::Visibility visibility) override;
  void DidStartNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void WebContentsDestroyed() override;

 private:
  friend class content::WebContentsUserData<AgentTabTag>;
  AgentTabTag(content::WebContents* web_contents,
              uint32_t tab_id,
              uint64_t agent_id,
              const std::string& owner_program,
              base::RepeatingClosure on_doc_changed);

  uint32_t tab_id_;
  uint64_t agent_id_;
  std::string owner_program_;
  uint64_t doc_generation_ = 1;
  bool taken_over_ = false;
  bool seen_on_screen_ = false;
  bool refused_new_tab_ = false;
  bool explicitly_shared_ = false;
  bool shared_with_any_agent_ = false;
  bool space_accessible_ = false;
  std::optional<url::Origin> pinned_origin_;
  base::RepeatingClosure on_doc_changed_;
  base::ScopedClosureRunner capturer_handle_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

// NavigationThrottle enforcing agent scope + per-client domain allowlist BEFORE
// any request or redirect leaves the network stack on agent-owned tabs.
class AssAgentNavigationThrottle final : public content::NavigationThrottle {
 public:
  static void MaybeCreateAndAdd(content::NavigationThrottleRegistry& registry);

  explicit AssAgentNavigationThrottle(
      content::NavigationThrottleRegistry& registry);
  ~AssAgentNavigationThrottle() override;

  AssAgentNavigationThrottle(const AssAgentNavigationThrottle&) = delete;
  AssAgentNavigationThrottle& operator=(const AssAgentNavigationThrottle&) =
      delete;

  ThrottleCheckResult WillStartRequest() override;
  ThrottleCheckResult WillRedirectRequest() override;
  const char* GetNameForLogging() override;

 private:
  ThrottleCheckResult CheckNavigationUrl();
};

// Per-connection capability matrix configurable in `ass://agents`.
struct AgentCapabilities {
  bool spaces = true;
  bool knowledge = false;  // History, bookmarks, downloads (OFF by default).
  bool handoff = true;     // Still requires explicit 500ms HITL approval.
  bool cdp = false;        // Space-scoped raw CDP (OFF on desktop; ON in headless workers).
  std::string domain_allowlist;  // Optional newline/comma rules (`*.example.com`).
};

// Metadata for a connected local MCP client shown in the sidebar approval card
// and `ass://agents`.
struct AgentConnectionInfo {
  uint64_t agent_id = 0;
  std::string client_name;
  std::string peer_program;
  int32_t peer_pid = 0;
  bool approved = false;
  bool pending_approval = false;
  bool paused = false;
  AgentCapabilities capabilities;
  base::Time connected_at;
};

// Pending consented zero-leak session & cookie handoff waiting on user HITL.
struct PendingHandoffInfo {
  uint64_t handoff_id = 0;
  uint64_t agent_id = 0;
  std::string client_name;
  std::string from_space;
  std::string to_space;
  bool from_private_space = false;
  std::vector<std::string> origins;
};

// Pending consequential action (checkout/delete/WebMCP) waiting on user HITL.
struct PendingActionInfo {
  uint64_t action_id = 0;
  uint64_t agent_id = 0;
  uint32_t tab_id = 0;
  std::string client_name;
  std::string reason;
  std::string summary;
  std::string host;
};

// Live status shown by the Monochrome Whisper Bar when viewing an Agent tab
// OR when an agent is actively working in background tabs.
struct AgentTabBannerInfo {
  uint64_t agent_id = 0;
  uint32_t tab_id = 0;
  std::string client_name;
  std::string live_action;
  bool paused = false;
  bool is_background = false;
  size_t active_tab_count = 0;
};

// Profile-scoped KeyedService owning:
// - The opt-in pref (`ass.agent.enabled`, default false).
// - The `0600` Unix domain socket (`agent.sock` or short `<95B` fallback +
//   `~/.config/ass/runtime.json` discovery).
// - Rust `crates/ass-agent` MCP protocol state machines per connection.
// - Non-blocking async `DevToolsAgentHost` CDP sessions + passive console/network
//   ring buffers + cached fail-closed accessibility snapshots.
// - Per-connection approval, instant Stop, human Take Over, and JSONL audit log.
class AssAgentService : public KeyedService, public BrowserCollectionObserver {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnAgentAccessChanged(bool enabled) {}
    virtual void OnAgentTabsChanged() {}
    virtual void OnPendingApprovalChanged() {}
    virtual void OnAgentAuditEvent(const base::DictValue& entry) {}
    virtual void OnAgentReplayProgress(const base::DictValue& progress) {}
  };

  using CdpCallback = base::OnceCallback<void(bool ok, std::string result_json)>;

  explicit AssAgentService(Profile* profile);
  ~AssAgentService() override;

  AssAgentService(const AssAgentService&) = delete;
  AssAgentService& operator=(const AssAgentService&) = delete;

  static bool IsAllowedWebUrl(const GURL& url);
  static bool IsLoopbackWebUrl(const GURL& url);
  static bool IsAgentTab(content::WebContents* web_contents);
  static bool IsSharedTab(content::WebContents* web_contents);
  static std::optional<uint32_t> GetTabId(content::WebContents* web_contents);

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  bool IsEnabled() const;
  bool IsIsolatedHeadlessWorker() const;
  void SetEnabled(bool enabled);
  AgentScope GetScope() const;
  bool IsUrlAllowedForScope(const GURL& url) const;
  bool IsUrlAllowedForAgent(uint64_t agent_id, const GURL& url) const;
  bool IsUrlAllowedForTab(uint64_t agent_id,
                          uint32_t tab_id,
                          const GURL& url) const;
  bool IsUrlAllowedForProgram(const std::string& peer_program,
                              const GURL& url) const;
  size_t MaxTabsForScope() const;
  const base::FilePath& socket_path() const { return socket_path_; }
  base::WeakPtr<AssAgentService> GetWeakPtr();

  // Per-connection approval, pause, capability matrix & instant stop controls.
  bool CheckAccess(uint64_t agent_id, std::optional<uint32_t> tab_id) const;
  bool ApproveConnection(uint64_t agent_id);
  void DenyConnection(uint64_t agent_id);
  void StopAgent(uint64_t agent_id);
  void StopAllAgents();
  bool SetAgentPaused(uint64_t agent_id, bool paused);
  void PauseAllAgents();
  void ResumeAllAgents();
  bool AreAllAgentsPaused() const;
  bool IsAnyAgentWorking() const;
  bool SetAgentCapabilities(uint64_t agent_id, const AgentCapabilities& caps);
  std::vector<AgentConnectionInfo> ListConnections() const;

  // Consented zero-leak session & cookie handoff HITL controls.
  std::optional<PendingHandoffInfo> GetPendingHandoff() const;
  bool ApproveHandoff(uint64_t handoff_id);
  void DenyHandoff(uint64_t handoff_id);

  // Consequential action HITL controls (checkout, account deletion, WebMCP).
  std::optional<PendingActionInfo> GetPendingAction() const;
  bool ApproveAction(uint64_t action_id);
  void DenyAction(uint64_t action_id);

  // Returns active-agent metadata for the Whisper Bar when viewing an agent tab
  // (or an active background agent strip when agents are working in the background).
  std::optional<AgentTabBannerInfo> GetAgentTabBannerInfo(
      content::WebContents* web_contents) const;
  std::optional<AgentTabBannerInfo> GetActiveAgentBannerInfo(
      content::WebContents* active_web_contents) const;

  // Per-tab tagging, explicit human share/borrow, snapshot cache, CDP session
  // lifecycle, and human takeover.
  uint32_t TagTabForAgent(content::WebContents* web_contents,
                          uint64_t agent_id);
  uint32_t ShareTabWithAgent(content::WebContents* web_contents,
                             uint64_t agent_id);
  void UnshareTabWithAgent(content::WebContents* web_contents);
  bool HasActiveConnection(uint64_t agent_id) const;
  bool CanAgentAccessTab(uint64_t agent_id,
                         content::WebContents* web_contents,
                         const AgentTabTag* tag) const;
  uint32_t EnsureSpaceAccessibleTab(content::WebContents* web_contents);
  bool EnsureTabBoundForAgent(uint64_t agent_id, uint32_t tab_id);
  content::WebContents* FindWebContentsByTabId(uint32_t tab_id) const;
  size_t CountAgentTabs(uint64_t agent_id) const;
  void TakeOverTab(uint32_t tab_id);
  void RevokeTabsInSpace(std::string_view space_id);
  void InvalidateTabSnapshot(uint64_t agent_id, uint32_t tab_id);
  void InvalidateSnapshotsForTab(uint32_t tab_id);
  void EnsureCdpSessionForTab(uint32_t tab_id);
  void DropCdpSessionForTab(uint32_t tab_id);

  // Dispatches an async non-blocking JSON CDP command on the UI thread.
  void SendCdpCommandAsync(uint32_t tab_id,
                           const std::string& method,
                           base::DictValue params,
                           base::TimeDelta timeout,
                           CdpCallback callback);

  void AppendAuditLog(uint64_t agent_id,
                      const std::string& tool,
                      std::optional<uint32_t> tab_id,
                      const std::string& url,
                      const std::string& outcome,
                      std::string_view hitl = {},
                      int64_t tokens_saved = 0,
                      std::string_view detail = {});

  // Zero-token replay storage & execution (`<profile>/ass-replays/*.json`).
  base::FilePath GetReplaysDir() const;
  void ListAgentReplays(base::OnceCallback<void(base::DictValue)> callback);
  void SaveAgentReplay(std::string preferred_id,
                       std::string raw_json,
                       base::OnceCallback<void(base::DictValue)> callback);
  void SaveRecordedTabAsReplay(
      uint32_t tab_id,
      std::string title,
      base::OnceCallback<void(base::DictValue)> callback);
  void DeleteAgentReplay(std::string replay_id,
                         base::OnceCallback<void(bool)> callback);
  void StartAgentReplay(std::string replay_id,
                        base::OnceCallback<void(base::DictValue)> callback);

  // KeyedService:
  void Shutdown() override;

  // BrowserCollectionObserver:
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

 private:
  struct SocketConnection;
  struct PersistedClientGrant;
  struct RecordedAction;
  struct CachedSnapshotElement;
  struct CachedTabSnapshot;
  struct PendingHandoffRequest;
  struct PendingActionRequest;
  struct InternalReplayJob;
  class AsyncTabCdpSession;
  class AsyncTabWaiter;

  void OnEnabledPrefChanged();
  void OnScopePrefChanged();
  void StartSocketListener();
  void StopSocketListener();
  void OnListenerReadable();
  void AcceptPendingConnections();
  void OnClientReadable(uint64_t agent_id);
  void OnClientWritable(uint64_t agent_id);
  void ProcessBufferedLines(uint64_t agent_id);
  void HandleRpcLine(uint64_t agent_id, const std::string& line);
  void DispatchToolCall(uint64_t agent_id,
                        const std::string& id_json,
                        const std::string& tool,
                        const base::DictValue& args);
  void HandleToolWait(uint64_t agent_id,
                      const std::string& id_json,
                      uint32_t tab_id,
                      double seconds);
  void HandleToolRead(uint64_t agent_id,
                      const std::string& id_json,
                      uint32_t tab_id,
                      size_t start,
                      size_t max_chars,
                      const std::string& format);
  void HandleToolSnapshot(uint64_t agent_id,
                          const std::string& id_json,
                          uint32_t tab_id,
                          size_t start,
                          size_t max_chars,
                          bool interactive,
                          bool diff);
  void HandleToolScreenshot(uint64_t agent_id,
                            const std::string& id_json,
                            uint32_t tab_id,
                            uint8_t quality);
  void HandleToolClick(uint64_t agent_id,
                       const std::string& id_json,
                       uint32_t tab_id,
                       int32_t element_ref,
                       bool ref_is_alias,
                       bool hitl_approved = false);
  void HandleToolType(uint64_t agent_id,
                      const std::string& id_json,
                      uint32_t tab_id,
                      int32_t element_ref,
                      bool ref_is_alias,
                      const std::string& text,
                      bool submit,
                      bool hitl_approved = false);
  void HandleToolScroll(uint64_t agent_id,
                        const std::string& id_json,
                        uint32_t tab_id,
                        const std::string& direction,
                        int32_t amount,
                        std::optional<int32_t> element_ref,
                        bool ref_is_alias);
  void HandleToolKey(uint64_t agent_id,
                     const std::string& id_json,
                     uint32_t tab_id,
                     const std::string& key,
                     bool hitl_approved = false,
                     std::optional<uint64_t> expected_doc_gen = std::nullopt,
                     std::optional<std::string> expected_url = std::nullopt,
                     std::optional<std::string> expected_active_sig =
                         std::nullopt);
  void CancelPendingActionsForTab(uint32_t tab_id, const std::string& reason);
  void OnTabDocumentChanged(uint32_t tab_id);
  void HandleToolTabCdp(uint64_t agent_id,
                        const std::string& id_json,
                        uint32_t tab_id,
                        const std::string& method,
                        base::DictValue params);
  void HandleToolTabRecordedActions(uint64_t agent_id,
                                    const std::string& id_json,
                                    uint32_t tab_id,
                                    bool clear);
  void EvaluateInIsolatedWorld(uint32_t tab_id,
                               const std::string& expression,
                               bool await_promise,
                               base::TimeDelta timeout,
                               CdpCallback callback);
  void EnsureIsolatedWorldContext(
      uint32_t tab_id,
      base::OnceCallback<void(bool ok, int context_id)> callback);
  void RecordTabAction(uint32_t tab_id, RecordedAction action);
  void SetAgentLiveAction(uint64_t agent_id, const std::string& action_text);
  void BeginAgentToolCall(uint64_t agent_id, const std::string& action_text);
  void EndAgentToolCall(uint64_t agent_id);
  void ReattachTabsForProgram(uint64_t agent_id,
                              const std::string& peer_program);
  void HandleToolConsole(uint64_t agent_id,
                         const std::string& id_json,
                         uint32_t tab_id,
                         const std::string& level,
                         size_t limit);
  void HandleToolNetwork(uint64_t agent_id,
                         const std::string& id_json,
                         uint32_t tab_id,
                         size_t limit,
                         bool failed_only);
  void HandleToolSessionHandoff(uint64_t agent_id,
                                const std::string& id_json,
                                const std::string& from_space,
                                const std::string& to_space,
                                std::vector<std::string> origins);
  void OnHandoffCookiesCopied(uint64_t agent_id,
                              std::string id_json,
                              std::string from_space,
                              std::string to_space,
                              std::vector<std::string> origins,
                              bool ok,
                              int copied_count,
                              std::string error);
  void HandleToolWebMcpList(uint64_t agent_id,
                            const std::string& id_json,
                            uint32_t tab_id);
  void HandleToolWebMcpCall(uint64_t agent_id,
                            const std::string& id_json,
                            uint32_t tab_id,
                            const std::string& tool_name,
                            const std::string& args_json,
                            bool hitl_approved = false,
                            const std::string& expected_origin = std::string());
  bool QueuePendingAction(uint64_t agent_id,
                          uint32_t tab_id,
                          const std::string& id_json,
                          const std::string& reason,
                          const std::string& summary,
                          const GURL& url,
                          base::OnceClosure execute_cb);

  content::WebContents* VerifyLivePageForAction(
      uint64_t agent_id,
      uint32_t tab_id,
      std::optional<uint64_t> expected_doc_gen,
      std::optional<std::string_view> expected_url,
      bool require_not_loading,
      std::string* error_out) const;
  bool HasNonLoopbackSubframe(content::WebContents* wc) const;

  void BeginParsedAgentReplay(
      std::string replay_id,
      base::OnceCallback<void(base::DictValue)> callback,
      std::optional<base::DictValue> parsed_recipe);
  bool HandleInternalReplayReply(uint64_t agent_id,
                                 bool ok,
                                 const base::DictValue* payload,
                                 const std::string& error_message);
  void AdvanceInternalReplayJob(uint64_t agent_id);
  void DispatchReplayToolCall(uint64_t agent_id,
                              const std::string& tool,
                              base::DictValue args);
  void FinishInternalReplayJob(uint64_t agent_id,
                               bool ok,
                               const std::string& message);

  void SendOkReply(uint64_t agent_id,
                   const std::string& id_json,
                   const base::DictValue& payload);
  void SendImageReply(uint64_t agent_id,
                      const std::string& id_json,
                      const std::string& b64_data,
                      const std::string& mime,
                      const base::DictValue& meta);
  void SendFailedReply(uint64_t agent_id,
                       const std::string& id_json,
                       const std::string& message);
  void SendFallbackRpcError(uint64_t agent_id, const std::string& id_json);
  void CloseConnection(uint64_t agent_id, bool keep_tabs);
  void WriteLineToClient(uint64_t agent_id, const std::string& line);
  void NotifyTabsChanged();
  void FinishWaiter(uint64_t waiter_id,
                    uint64_t agent_id,
                    const std::string& id_json,
                    uint32_t tab_id,
                    bool destroyed);
  void UpdateRuntimeManifest(bool register_entry);

  raw_ptr<Profile> profile_;
  PrefChangeRegistrar pref_registrar_;
  base::ObserverList<Observer> observers_;
  base::ScopedObservation<ProfileBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};

  // Unix domain socket state (mode 0600, verified by dev/ino).
  base::ScopedFD listen_fd_;
  base::FilePath socket_path_;
  uint64_t socket_dev_ = 0;
  uint64_t socket_ino_ = 0;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> accept_watcher_;

  // Active client connections keyed by monotonic `agent_id`.
  std::unordered_map<uint64_t, std::unique_ptr<SocketConnection>> connections_;
  // Session-scoped approved grants keyed by verified realpath `peer_program`
  // so short-lived CLI commands & reconnects keep approval, capabilities,
  // allowlist, and agent tab ownership until Stop All / Revoke / browser exit.
  std::unordered_map<std::string, PersistedClientGrant> client_grants_;
  // Semantic action recording ring buffers keyed by `tab_id` (max 128/tab).
  std::unordered_map<uint32_t, std::vector<RecordedAction>> recorded_actions_;
  uint64_t next_agent_id_ = 1;

  // Monotonic tab IDs, taken-over tab registry, async CDP sessions, and snapshot cache.
  uint32_t next_tab_id_ = 1;
  std::unordered_map<uint32_t, base::WeakPtr<content::WebContents>> tab_index_;
  std::unordered_set<uint32_t> taken_over_tabs_;
  std::unordered_map<uint32_t, std::unique_ptr<AsyncTabCdpSession>>
      cdp_sessions_;
  std::map<std::pair<uint64_t, uint32_t>, CachedTabSnapshot> snapshots_;

  // Active async `tab_wait` observers keyed by monotonic waiter ID.
  uint64_t next_waiter_id_ = 1;
  std::unordered_map<uint64_t, std::unique_ptr<AsyncTabWaiter>> waiters_;

  // Pending consented cookie handoff requests waiting on user approval.
  uint64_t next_handoff_id_ = 1;
  std::map<uint64_t, PendingHandoffRequest> pending_handoffs_;

  // Pending consequential action HITL requests waiting on user approval.
  uint64_t next_action_id_ = 1;
  std::map<uint64_t, PendingActionRequest> pending_actions_;

  // Active internal in-process zero-token replay runners keyed by internal `agent_id`.
  std::unordered_map<uint64_t, std::unique_ptr<InternalReplayJob>>
      internal_replay_jobs_;

  // Owned task tracker for async history queries (cancelled in Shutdown).
  base::CancelableTaskTracker history_task_tracker_;

  // Anti-nagging cooldown after "Don't allow".
  base::TimeTicks deny_cooldown_until_;

  // Ordered task runner for 0600 JSONL audit log & runtime.json manifest writes.
  scoped_refptr<base::SequencedTaskRunner> log_task_runner_;

  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<AssAgentService> weak_factory_{this};
};

class AssAgentServiceFactory : public ProfileKeyedServiceFactory {
 public:
  static AssAgentService* GetForProfile(Profile* profile);
  static AssAgentServiceFactory* GetInstance();

  AssAgentServiceFactory(const AssAgentServiceFactory&) = delete;
  AssAgentServiceFactory& operator=(const AssAgentServiceFactory&) = delete;

 private:
  friend class base::NoDestructor<AssAgentServiceFactory>;
  AssAgentServiceFactory();
  ~AssAgentServiceFactory() override;

  // BrowserContextKeyedServiceFactory:
  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
  bool ServiceIsCreatedWithBrowserContext() const override;
  void RegisterProfilePrefs(
      user_prefs::PrefRegistrySyncable* registry) override;
};

}  // namespace ass_agent

#endif  // CHROME_BROWSER_ASS_AGENT_ASS_AGENT_SERVICE_H_
