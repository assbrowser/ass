// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_shield_throttle.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

#include "base/barrier_closure.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/ptr_util.h"
#include "base/memory/raw_ptr.h"
#include "base/values.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "net/base/isolation_info.h"
#include "net/base/net_errors.h"
#include "net/http/http_request_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/redirect_info.h"
#include "services/network/public/cpp/http_request_headers_update_params.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/mojom/early_hints.mojom.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace ass_webui {

namespace {

const void* const kAssShieldProfileStatsKey = &kAssShieldProfileStatsKey;
const void* const kAssShieldProxyRegistryKey = &kAssShieldProxyRegistryKey;

struct ShieldEvalConfig {
  uint8_t level = 1;
  bool strip_tracking = true;
  bool gpc_enabled = true;
  std::string allowlist_lines;
};

bool IsNavigationResourceType(int resource_type) {
  // blink::mojom::ResourceType: kMainFrame (0), kSubFrame (1),
  // kNavigationPreloadMainFrame (19), kNavigationPreloadSubFrame (20).
  return resource_type == 0 || resource_type == 1 || resource_type == 19 ||
         resource_type == 20;
}

bool IsGetOrHeadMethod(std::string_view method) {
  return method == "GET" || method == "HEAD";
}

bool IsInternalExemptScheme(std::string_view scheme) {
  return scheme == "chrome" || scheme == "chrome-untrusted" ||
         scheme == "chrome-extension" || scheme == "devtools" ||
         scheme == "ass";
}

uint8_t ResolveShieldLevel(const Profile* profile) {
  if (!profile) {
    return 1;
  }
  const PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    return 1;
  }
  const std::string& raw = prefs->GetString(kPrefPrivacyShieldLevel);
  uint8_t level = 1;
  if (raw == "off") {
    level = 0;
  } else if (raw == "strict") {
    level = 2;
  }
  if (profile->IsOffTheRecord() &&
      prefs->GetBoolean(kPrefPrivacyPrivateStrict) && level != 0) {
    level = 2;
  }
  return level;
}

std::string SerializeAllowlistLines(const PrefService* prefs) {
  if (!prefs) {
    return std::string();
  }
  const base::ListValue& items = prefs->GetList(kPrefPrivacyShieldAllowlist);
  if (items.empty()) {
    return std::string();
  }
  std::string joined;
  for (const base::Value& entry : items) {
    if (const std::string* host = entry.GetIfString(); host && !host->empty()) {
      if (!joined.empty()) {
        joined.push_back('\n');
      }
      joined.append(*host);
    }
  }
  return joined;
}

ShieldEvalConfig ReadShieldEvalConfig(const Profile* profile) {
  ShieldEvalConfig cfg;
  if (!profile) {
    return cfg;
  }
  const PrefService* prefs = profile->GetPrefs();
  cfg.level = ResolveShieldLevel(profile);
  cfg.strip_tracking =
      prefs ? prefs->GetBoolean(kPrefPrivacyStripTracking) : true;
  cfg.gpc_enabled = prefs ? prefs->GetBoolean(kPrefPrivacyGpc) : true;
  cfg.allowlist_lines = SerializeAllowlistLines(prefs);
  return cfg;
}

uint8_t EffectiveLevelForHost(const ShieldEvalConfig& cfg,
                              std::string_view first_party_host) {
  if (cfg.level == 0 || cfg.allowlist_lines.empty() ||
      first_party_host.empty()) {
    return cfg.level;
  }
  if (ass_perf_shield_is_allowlisted(
          first_party_host.data(), first_party_host.size(),
          cfg.allowlist_lines.data(), cfg.allowlist_lines.size())) {
    return 0;
  }
  return cfg.level;
}

uint8_t EvaluateShieldUrl(const ShieldEvalConfig& cfg,
                          const GURL& url,
                          std::string_view first_party_host,
                          uint8_t resource_type,
                          bool is_navigation,
                          bool has_request_body,
                          std::string_view method,
                          GURL* rewritten_url) {
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return 0;
  }
  const uint8_t effective_level = EffectiveLevelForHost(cfg, first_party_host);
  const bool allowlisted = (cfg.level != 0 && effective_level == 0);
  if (effective_level == 0 && !cfg.strip_tracking) {
    return 0;
  }
  const bool can_strip = cfg.strip_tracking && !allowlisted &&
                         !has_request_body && IsGetOrHeadMethod(method) &&
                         is_navigation;
  const std::string& url_spec = url.spec();
  ass_perf::ScopedRustBytes cleaned_bytes;
  const uint8_t decision = ass_perf_shield_evaluate(
      url_spec.data(), url_spec.size(), first_party_host.data(),
      first_party_host.size(), resource_type, effective_level, can_strip,
      cleaned_bytes.out_ptr(), cleaned_bytes.out_len());
  if (decision == 2 && rewritten_url && !cleaned_bytes.empty()) {
    GURL cleaned(cleaned_bytes.as_string_view());
    if (cleaned.is_valid() && cleaned != url && cleaned.SchemeIsHTTPOrHTTPS()) {
      *rewritten_url = std::move(cleaned);
    }
  }
  return decision;
}

void RecordBlockedOnUI(
    base::WeakPtr<content::WebContents> wc_weak,
    base::WeakPtr<AssShieldProfileStats> profile_stats_weak) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (wc_weak) {
    AssShieldTabStats::RecordBlocked(wc_weak.get());
  } else if (profile_stats_weak) {
    profile_stats_weak->IncrementBlocked();
  }
}

void PostOrRecordBlocked(
    const base::WeakPtr<content::WebContents>& wc_weak,
    const base::WeakPtr<AssShieldProfileStats>& profile_stats_weak) {
  if (content::BrowserThread::CurrentlyOn(content::BrowserThread::UI)) {
    RecordBlockedOnUI(wc_weak, profile_stats_weak);
  } else {
    content::GetUIThreadTaskRunner({})->PostTask(
        FROM_HERE,
        base::BindOnce(&RecordBlockedOnUI, wc_weak, profile_stats_weak));
  }
}

std::string TopFrameHostFromWebContents(content::WebContents* web_contents) {
  if (!web_contents) {
    return std::string();
  }
  const GURL& committed = web_contents->GetLastCommittedURL();
  const GURL& top_url =
      committed.is_valid() ? committed : web_contents->GetVisibleURL();
  if (top_url.is_valid() && top_url.has_host()) {
    return std::string(top_url.host());
  }
  return std::string();
}

std::unique_ptr<AssShieldThrottle> CreateFromContext(
    content::BrowserContext* browser_context,
    content::WebContents* web_contents,
    bool is_outermost_main_frame) {
  Profile* profile =
      browser_context ? Profile::FromBrowserContext(browser_context) : nullptr;
  if (!profile) {
    return nullptr;
  }
  ShieldEvalConfig cfg = ReadShieldEvalConfig(profile);
  if (cfg.level == 0 && !cfg.strip_tracking && !cfg.gpc_enabled) {
    return nullptr;
  }

  std::string top_frame_host;
  base::WeakPtr<content::WebContents> wc_weak;
  if (web_contents) {
    wc_weak = web_contents->GetWeakPtr();
    if (!is_outermost_main_frame) {
      top_frame_host = TopFrameHostFromWebContents(web_contents);
    }
  }

  AssShieldProfileStats* profile_stats =
      AssShieldProfileStats::GetOrCreateForProfile(profile);
  return std::make_unique<AssShieldThrottle>(
      cfg.level, cfg.strip_tracking, cfg.gpc_enabled, std::move(top_frame_host),
      std::move(cfg.allowlist_lines), std::move(wc_weak),
      profile_stats ? profile_stats->GetWeakPtr() : nullptr);
}

// Owns all active AssShieldProxyingURLLoaderFactory instances for a Profile so
// teardown at Profile destruction cleans up safely.
class ShieldProxyRegistry final : public base::SupportsUserData::Data {
 public:
  ShieldProxyRegistry() = default;
  ~ShieldProxyRegistry() override = default;

  ShieldProxyRegistry(const ShieldProxyRegistry&) = delete;
  ShieldProxyRegistry& operator=(const ShieldProxyRegistry&) = delete;

  static void StartProxying(
      Profile* profile,
      base::WeakPtr<content::WebContents> wc_weak,
      std::string factory_top_frame_host,
      std::string factory_initiator_host,
      network::URLLoaderFactoryBuilder& factory_builder) {
    auto* self = static_cast<ShieldProxyRegistry*>(
        profile->GetUserData(kAssShieldProxyRegistryKey));
    if (!self) {
      auto created = std::make_unique<ShieldProxyRegistry>();
      self = created.get();
      profile->SetUserData(kAssShieldProxyRegistryKey, std::move(created));
    }
    AssShieldProfileStats* stats =
        AssShieldProfileStats::GetOrCreateForProfile(profile);
    auto proxy = std::make_unique<AssShieldProxyingURLLoaderFactory>(
        profile->GetWeakPtr(), std::move(wc_weak),
        stats ? stats->GetWeakPtr() : nullptr,
        std::move(factory_top_frame_host), std::move(factory_initiator_host),
        factory_builder,
        base::BindOnce(&ShieldProxyRegistry::RemoveProxy,
                       self->weak_factory_.GetWeakPtr()));
    self->proxies_.emplace(std::move(proxy));
  }

 private:
  void RemoveProxy(AssShieldProxyingURLLoaderFactory* proxy) {
    auto it = proxies_.find(proxy);
    if (it != proxies_.end()) {
      proxies_.erase(it);
    }
  }

  std::set<std::unique_ptr<AssShieldProxyingURLLoaderFactory>,
           base::UniquePtrComparator>
      proxies_;
  base::WeakPtrFactory<ShieldProxyRegistry> weak_factory_{this};
};

}  // namespace

AssShieldProfileStats::AssShieldProfileStats() = default;
AssShieldProfileStats::~AssShieldProfileStats() = default;

// static
AssShieldProfileStats* AssShieldProfileStats::GetOrCreateForProfile(
    Profile* profile) {
  if (!profile) {
    return nullptr;
  }
  if (auto* existing = static_cast<AssShieldProfileStats*>(
          profile->GetUserData(kAssShieldProfileStatsKey))) {
    return existing;
  }
  auto created = std::make_unique<AssShieldProfileStats>();
  AssShieldProfileStats* raw = created.get();
  profile->SetUserData(kAssShieldProfileStatsKey, std::move(created));
  return raw;
}

// static
const AssShieldProfileStats* AssShieldProfileStats::FromProfile(
    const Profile* profile) {
  if (!profile) {
    return nullptr;
  }
  return static_cast<const AssShieldProfileStats*>(
      profile->GetUserData(kAssShieldProfileStatsKey));
}

void AssShieldProfileStats::AddObserver(Observer* obs) {
  observers_.AddObserver(obs);
}

void AssShieldProfileStats::RemoveObserver(Observer* obs) {
  observers_.RemoveObserver(obs);
}

void AssShieldProfileStats::IncrementBlocked() {
  ++total_blocked_;
  NotifyChanged();
}

void AssShieldProfileStats::NotifyChanged() {
  for (Observer& obs : observers_) {
    obs.OnShieldBlockedChanged();
  }
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(AssShieldTabStats);

AssShieldTabStats::AssShieldTabStats(content::WebContents* web_contents)
    : content::WebContentsUserData<AssShieldTabStats>(*web_contents),
      content::WebContentsObserver(web_contents) {}

AssShieldTabStats::~AssShieldTabStats() = default;

// static
int AssShieldTabStats::GetBlockedCount(content::WebContents* web_contents) {
  if (!web_contents) {
    return 0;
  }
  const AssShieldTabStats* stats = FromWebContents(web_contents);
  return stats ? stats->blocked_count() : 0;
}

// static
void AssShieldTabStats::RecordBlocked(content::WebContents* web_contents) {
  if (!web_contents) {
    return;
  }
  CreateForWebContents(web_contents);
  if (AssShieldTabStats* stats = FromWebContents(web_contents)) {
    ++stats->blocked_count_;
  }
  if (Profile* profile =
          Profile::FromBrowserContext(web_contents->GetBrowserContext())) {
    if (AssShieldProfileStats* profile_stats =
            AssShieldProfileStats::GetOrCreateForProfile(profile)) {
      profile_stats->IncrementBlocked();
    }
  }
}

void AssShieldTabStats::DidFinishNavigation(
    content::NavigationHandle* handle) {
  if (!handle || !handle->HasCommitted() || !handle->IsInPrimaryMainFrame() ||
      handle->IsSameDocument()) {
    return;
  }
  if (blocked_count_ == 0) {
    return;
  }
  blocked_count_ = 0;
  if (Profile* profile =
          Profile::FromBrowserContext(web_contents()->GetBrowserContext())) {
    if (AssShieldProfileStats* profile_stats =
            AssShieldProfileStats::GetOrCreateForProfile(profile)) {
      profile_stats->NotifyChanged();
    }
  }
}

// static
std::unique_ptr<AssShieldThrottle> AssShieldThrottle::MaybeCreate(
    content::BrowserContext* browser_context,
    const base::RepeatingCallback<content::WebContents*()>& wc_getter,
    content::FrameTreeNodeId frame_tree_node_id,
    const network::ResourceRequest& request) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!request.url.SchemeIsHTTPOrHTTPS()) {
    return nullptr;
  }
  content::WebContents* wc = wc_getter ? wc_getter.Run() : nullptr;
  if (!wc && frame_tree_node_id) {
    wc = content::WebContents::FromFrameTreeNodeId(frame_tree_node_id);
  }
  return CreateFromContext(browser_context, wc, request.is_outermost_main_frame);
}

// static
std::unique_ptr<AssShieldThrottle> AssShieldThrottle::MaybeCreateForKeepAlive(
    content::BrowserContext* browser_context,
    content::FrameTreeNodeId frame_tree_node_id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  content::WebContents* wc =
      frame_tree_node_id
          ? content::WebContents::FromFrameTreeNodeId(frame_tree_node_id)
          : nullptr;
  return CreateFromContext(browser_context, wc, /*is_outermost_main_frame=*/false);
}

AssShieldThrottle::AssShieldThrottle(
    uint8_t level,
    bool strip_tracking,
    bool gpc_enabled,
    std::string top_frame_host,
    std::string allowlist_lines,
    base::WeakPtr<content::WebContents> wc_weak,
    base::WeakPtr<AssShieldProfileStats> profile_stats_weak)
    : level_(level),
      strip_tracking_(strip_tracking),
      gpc_enabled_(gpc_enabled),
      top_frame_host_(std::move(top_frame_host)),
      allowlist_lines_(std::move(allowlist_lines)),
      wc_weak_(std::move(wc_weak)),
      profile_stats_weak_(std::move(profile_stats_weak)) {}

AssShieldThrottle::~AssShieldThrottle() = default;

void AssShieldThrottle::RecordBlocked() {
  PostOrRecordBlocked(wc_weak_, profile_stats_weak_);
}

void AssShieldThrottle::WillStartRequest(network::ResourceRequest* request,
                                         bool* defer) {
  (void)defer;
  if (!request || !request->url.is_valid() ||
      !request->url.SchemeIsHTTPOrHTTPS()) {
    return;
  }

  is_outermost_main_frame_ = request->is_outermost_main_frame;
  is_navigation_ = IsNavigationResourceType(request->resource_type);
  has_request_body_ = request->request_body != nullptr;
  resource_type_ =
      static_cast<uint8_t>(std::clamp(request->resource_type, 0, 255));

  std::string first_party_host;
  if (is_outermost_main_frame_) {
    first_party_host = request->url.host();
  } else if (!top_frame_host_.empty()) {
    first_party_host = top_frame_host_;
  } else if (request->trusted_params.has_value() &&
             request->trusted_params->isolation_info.top_frame_origin()
                 .has_value() &&
             !request->trusted_params->isolation_info.top_frame_origin()
                  ->opaque()) {
    first_party_host =
        request->trusted_params->isolation_info.top_frame_origin()->host();
  } else if (!request->site_for_cookies.IsNull()) {
    first_party_host = request->site_for_cookies.RepresentativeUrl().host();
  } else if (request->request_initiator.has_value() &&
             !request->request_initiator->opaque()) {
    first_party_host = request->request_initiator->host();
  }
  last_first_party_host_ = first_party_host;

  const ShieldEvalConfig cfg{level_, strip_tracking_, gpc_enabled_,
                             allowlist_lines_};
  GURL cleaned;
  const uint8_t decision = EvaluateShieldUrl(
      cfg, request->url, first_party_host, resource_type_, is_navigation_,
      has_request_body_, request->method, &cleaned);

  if (decision == 1) {
    RecordBlocked();
    if (delegate_) {
      delegate_->CancelWithError(net::ERR_BLOCKED_BY_CLIENT, "ass Shield");
    }
    return;
  }

  if (decision == 2 && cleaned.is_valid()) {
    request->url = std::move(cleaned);
  }
  if (gpc_enabled_) {
    request->cors_exempt_headers.SetHeaderIfMissing(
        net::HttpRequestHeaders::kSecGPC, "1");
  }
}

void AssShieldThrottle::WillRedirectRequest(
    net::RedirectInfo* redirect_info,
    const network::mojom::URLResponseHead&,
    bool* defer,
    network::HttpRequestHeadersUpdateParams* headers_update_params) {
  (void)defer;
  if (!redirect_info || !redirect_info->new_url.is_valid() ||
      !redirect_info->new_url.SchemeIsHTTPOrHTTPS()) {
    return;
  }

  std::string first_party_host;
  if (is_outermost_main_frame_) {
    first_party_host = redirect_info->new_url.host();
  } else if (!redirect_info->new_site_for_cookies.IsNull()) {
    first_party_host =
        redirect_info->new_site_for_cookies.RepresentativeUrl().host();
  } else if (!top_frame_host_.empty()) {
    first_party_host = top_frame_host_;
  } else if (!last_first_party_host_.empty()) {
    first_party_host = last_first_party_host_;
  } else if (redirect_info->original_initiator.has_value() &&
             !redirect_info->original_initiator->opaque()) {
    first_party_host = redirect_info->original_initiator->host();
  }

  const ShieldEvalConfig cfg{level_, strip_tracking_, gpc_enabled_,
                             allowlist_lines_};
  GURL cleaned;
  const uint8_t decision = EvaluateShieldUrl(
      cfg, redirect_info->new_url, first_party_host, resource_type_,
      is_navigation_, has_request_body_, redirect_info->new_method, &cleaned);

  if (decision == 1) {
    RecordBlocked();
    if (delegate_) {
      delegate_->CancelWithError(net::ERR_BLOCKED_BY_CLIENT, "ass Shield");
    }
    return;
  }

  // Per url_loader_throttle.h, redirect URL modifications must keep the same
  // origin.
  if (decision == 2 && cleaned.is_valid() &&
      url::IsSameOriginWith(cleaned, redirect_info->new_url)) {
    redirect_info->new_url = std::move(cleaned);
  }
  if (gpc_enabled_ && headers_update_params) {
    headers_update_params->modified_cors_exempt_headers.SetHeaderIfMissing(
        net::HttpRequestHeaders::kSecGPC, "1");
  }
}

class AssShieldProxyingURLLoaderFactory::InProgressSubresource final
    : public network::mojom::URLLoader,
      public network::mojom::URLLoaderClient {
 public:
  InProgressSubresource(
      AssShieldProxyingURLLoaderFactory* factory,
      mojo::PendingReceiver<network::mojom::URLLoader> loader_receiver,
      int32_t request_id,
      uint32_t options,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& traffic_annotation,
      std::string first_party_host,
      uint8_t resource_type)
      : factory_(factory),
        first_party_host_(std::move(first_party_host)),
        resource_type_(resource_type),
        target_client_(std::move(client)),
        loader_receiver_(this, std::move(loader_receiver)) {
    mojo::PendingRemote<network::mojom::URLLoaderClient> proxy_client =
        client_receiver_.BindNewPipeAndPassRemote();
    factory_->target_factory_->CreateLoaderAndStart(
        target_loader_.BindNewPipeAndPassReceiver(), request_id, options,
        request, std::move(proxy_client), traffic_annotation);

    base::RepeatingClosure closure = base::BarrierClosure(
        2, base::BindOnce(&InProgressSubresource::OnBindingsClosed,
                          base::Unretained(this)));
    loader_receiver_.set_disconnect_handler(closure);
    client_receiver_.set_disconnect_handler(closure);
  }

  ~InProgressSubresource() override = default;

  InProgressSubresource(const InProgressSubresource&) = delete;
  InProgressSubresource& operator=(const InProgressSubresource&) = delete;

  // network::mojom::URLLoader:
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams headers_update_params,
      const std::optional<GURL>& new_url) override {
    if (redirect_is_http_ && factory_ && factory_->profile_weak_) {
      if (ReadShieldEvalConfig(factory_->profile_weak_.get()).gpc_enabled) {
        headers_update_params.modified_cors_exempt_headers.SetHeaderIfMissing(
            net::HttpRequestHeaders::kSecGPC, "1");
      }
    }
    target_loader_->FollowRedirect(std::move(headers_update_params), new_url);
  }

  void SetPriority(net::RequestPriority priority,
                   int32_t intra_priority_value) override {
    target_loader_->SetPriority(priority, intra_priority_value);
  }

  // network::mojom::URLLoaderClient:
  void OnReceiveEarlyHints(network::mojom::EarlyHintsPtr early_hints) override {
    target_client_->OnReceiveEarlyHints(std::move(early_hints));
  }

  void OnReceiveResponse(
      network::mojom::URLResponseHeadPtr head,
      mojo::ScopedDataPipeConsumerHandle body,
      std::optional<mojo_base::BigBuffer> cached_metadata) override {
    target_client_->OnReceiveResponse(std::move(head), std::move(body),
                                      std::move(cached_metadata));
  }

  void OnReceiveRedirect(const net::RedirectInfo& redirect_info,
                         network::mojom::URLResponseHeadPtr head) override {
    redirect_is_http_ = redirect_info.new_url.is_valid() &&
                        redirect_info.new_url.SchemeIsHTTPOrHTTPS();
    if (redirect_is_http_) {
      const ShieldEvalConfig cfg =
          ReadShieldEvalConfig(factory_->profile_weak_.get());
      const std::string fp_host_storage =
          !redirect_info.new_site_for_cookies.IsNull()
              ? std::string(
                    redirect_info.new_site_for_cookies.RepresentativeUrl()
                        .host())
              : std::string();
      const std::string_view fp_host =
          !fp_host_storage.empty() ? std::string_view(fp_host_storage)
                                   : std::string_view(first_party_host_);
      if (EvaluateShieldUrl(cfg, redirect_info.new_url, fp_host, resource_type_,
                            /*is_navigation=*/false, /*has_request_body=*/false,
                            redirect_info.new_method, nullptr) == 1) {
        PostOrRecordBlocked(factory_->wc_weak_, factory_->profile_stats_weak_);
        target_client_->OnComplete(
            network::URLLoaderCompletionStatus(net::ERR_BLOCKED_BY_CLIENT));
        factory_->RemoveRequest(this);
        return;
      }
    }
    target_client_->OnReceiveRedirect(redirect_info, std::move(head));
  }

  void OnUploadProgress(int64_t current_position,
                        int64_t total_size,
                        OnUploadProgressCallback callback) override {
    target_client_->OnUploadProgress(current_position, total_size,
                                     std::move(callback));
  }

  void OnTransferSizeUpdated(int32_t transfer_size_diff) override {
    target_client_->OnTransferSizeUpdated(transfer_size_diff);
  }

  void OnComplete(const network::URLLoaderCompletionStatus& status) override {
    target_client_->OnComplete(status);
  }

 private:
  void OnBindingsClosed() { factory_->RemoveRequest(this); }

  const raw_ptr<AssShieldProxyingURLLoaderFactory> factory_;
  const std::string first_party_host_;
  const uint8_t resource_type_;
  bool redirect_is_http_ = false;

  mojo::Receiver<network::mojom::URLLoaderClient> client_receiver_{this};
  mojo::Remote<network::mojom::URLLoaderClient> target_client_;
  mojo::Receiver<network::mojom::URLLoader> loader_receiver_;
  mojo::Remote<network::mojom::URLLoader> target_loader_;
};

// static
void AssShieldProxyingURLLoaderFactory::MaybeProxyRequest(
    content::BrowserContext* browser_context,
    content::RenderFrameHost* frame,
    content::ContentBrowserClient::URLLoaderFactoryType type,
    const url::Origin& request_initiator,
    const net::IsolationInfo& isolation_info,
    network::URLLoaderFactoryBuilder& factory_builder) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  using FactoryType = content::ContentBrowserClient::URLLoaderFactoryType;
  if (type == FactoryType::kNavigation || type == FactoryType::kDevTools) {
    return;
  }
  Profile* profile =
      browser_context ? Profile::FromBrowserContext(browser_context) : nullptr;
  if (!profile) {
    return;
  }
  const ShieldEvalConfig initial_cfg = ReadShieldEvalConfig(profile);
  if (initial_cfg.level == 0 && !initial_cfg.strip_tracking &&
      !initial_cfg.gpc_enabled) {
    return;
  }

  std::string top_frame_host;
  if (isolation_info.top_frame_origin().has_value() &&
      !isolation_info.top_frame_origin()->opaque()) {
    const url::Origin& top = *isolation_info.top_frame_origin();
    if (IsInternalExemptScheme(top.scheme())) {
      return;
    }
    top_frame_host = top.host();
  }

  std::string initiator_host;
  if (!request_initiator.opaque()) {
    if (top_frame_host.empty() &&
        IsInternalExemptScheme(request_initiator.scheme())) {
      return;
    }
    initiator_host = request_initiator.host();
  }

  content::WebContents* wc =
      frame ? content::WebContents::FromRenderFrameHost(frame) : nullptr;
  base::WeakPtr<content::WebContents> wc_weak =
      wc ? wc->GetWeakPtr() : nullptr;
  if (top_frame_host.empty() && wc) {
    top_frame_host = TopFrameHostFromWebContents(wc);
  }

  ShieldProxyRegistry::StartProxying(profile, std::move(wc_weak),
                                     std::move(top_frame_host),
                                     std::move(initiator_host),
                                     factory_builder);
}

AssShieldProxyingURLLoaderFactory::AssShieldProxyingURLLoaderFactory(
    base::WeakPtr<Profile> profile_weak,
    base::WeakPtr<content::WebContents> wc_weak,
    base::WeakPtr<AssShieldProfileStats> profile_stats_weak,
    std::string factory_top_frame_host,
    std::string factory_initiator_host,
    network::URLLoaderFactoryBuilder& factory_builder,
    DisconnectCallback on_disconnect)
    : profile_weak_(std::move(profile_weak)),
      wc_weak_(std::move(wc_weak)),
      profile_stats_weak_(std::move(profile_stats_weak)),
      factory_top_frame_host_(std::move(factory_top_frame_host)),
      factory_initiator_host_(std::move(factory_initiator_host)),
      on_disconnect_(std::move(on_disconnect)) {
  auto [loader_receiver, target_factory] = factory_builder.Append();
  target_factory_.Bind(std::move(target_factory));
  target_factory_.set_disconnect_handler(
      base::BindOnce(&AssShieldProxyingURLLoaderFactory::OnTargetFactoryError,
                     base::Unretained(this)));
  proxy_receivers_.Add(this, std::move(loader_receiver));
  proxy_receivers_.set_disconnect_handler(base::BindRepeating(
      &AssShieldProxyingURLLoaderFactory::OnProxyBindingError,
      base::Unretained(this)));
}

AssShieldProxyingURLLoaderFactory::~AssShieldProxyingURLLoaderFactory() = default;

void AssShieldProxyingURLLoaderFactory::CreateLoaderAndStart(
    mojo::PendingReceiver<network::mojom::URLLoader> loader_receiver,
    int32_t request_id,
    uint32_t options,
    const network::ResourceRequest& request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client,
    const net::MutableNetworkTrafficAnnotationTag& traffic_annotation) {
  if (!request.url.is_valid() || !request.url.SchemeIsHTTPOrHTTPS() ||
      !target_factory_.is_bound()) {
    if (target_factory_.is_bound()) {
      target_factory_->CreateLoaderAndStart(
          std::move(loader_receiver), request_id, options, request,
          std::move(client), traffic_annotation);
    }
    return;
  }

  std::string first_party_host = factory_top_frame_host_;
  if (first_party_host.empty() && wc_weak_) {
    first_party_host = TopFrameHostFromWebContents(wc_weak_.get());
  }
  if (first_party_host.empty() && request.trusted_params.has_value() &&
      request.trusted_params->isolation_info.top_frame_origin().has_value() &&
      !request.trusted_params->isolation_info.top_frame_origin()->opaque()) {
    first_party_host =
        request.trusted_params->isolation_info.top_frame_origin()->host();
  }
  if (first_party_host.empty() && !request.site_for_cookies.IsNull()) {
    first_party_host = request.site_for_cookies.RepresentativeUrl().host();
  }
  if (first_party_host.empty() && request.request_initiator.has_value() &&
      !request.request_initiator->opaque()) {
    first_party_host = request.request_initiator->host();
  }
  if (first_party_host.empty()) {
    first_party_host = factory_initiator_host_;
  }

  const uint8_t resource_type =
      static_cast<uint8_t>(std::clamp(request.resource_type, 0, 255));
  // Structure-first `--ass-fast` mode (scoped strictly to `--ass-headless`
  // workers so normal desktop browsing is never affected).
  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  if (cmd && cmd->HasSwitch("ass-headless") && cmd->HasSwitch("ass-fast") &&
      request.url.SchemeIsHTTPOrHTTPS() &&
      (resource_type == 4 || resource_type == 5 || resource_type == 8)) {
    mojo::Remote<network::mojom::URLLoaderClient> client_remote(
        std::move(client));
    client_remote->OnComplete(
        network::URLLoaderCompletionStatus(net::ERR_BLOCKED_BY_CLIENT));
    return;
  }
  const ShieldEvalConfig cfg = ReadShieldEvalConfig(profile_weak_.get());
  GURL cleaned;
  const uint8_t decision = EvaluateShieldUrl(
      cfg, request.url, first_party_host, resource_type,
      IsNavigationResourceType(request.resource_type),
      request.request_body != nullptr, request.method, &cleaned);

  if (decision == 1) {
    PostOrRecordBlocked(wc_weak_, profile_stats_weak_);
    mojo::Remote<network::mojom::URLLoaderClient> client_remote(
        std::move(client));
    client_remote->OnComplete(
        network::URLLoaderCompletionStatus(net::ERR_BLOCKED_BY_CLIENT));
    return;
  }

  if ((decision == 2 && cleaned.is_valid()) || cfg.gpc_enabled) {
    network::ResourceRequest modified = request;
    if (decision == 2 && cleaned.is_valid()) {
      modified.url = std::move(cleaned);
    }
    if (cfg.gpc_enabled) {
      modified.cors_exempt_headers.SetHeaderIfMissing(
          net::HttpRequestHeaders::kSecGPC, "1");
    }
    requests_.insert(std::make_unique<InProgressSubresource>(
        this, std::move(loader_receiver), request_id, options, modified,
        std::move(client), traffic_annotation, std::move(first_party_host),
        resource_type));
    return;
  }

  requests_.insert(std::make_unique<InProgressSubresource>(
      this, std::move(loader_receiver), request_id, options, request,
      std::move(client), traffic_annotation, std::move(first_party_host),
      resource_type));
}

void AssShieldProxyingURLLoaderFactory::Clone(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> loader_receiver) {
  proxy_receivers_.Add(this, std::move(loader_receiver));
}

void AssShieldProxyingURLLoaderFactory::OnTargetFactoryError() {
  target_factory_.reset();
  proxy_receivers_.Clear();
  MaybeDestroySelf();
}

void AssShieldProxyingURLLoaderFactory::OnProxyBindingError() {
  if (proxy_receivers_.empty()) {
    target_factory_.reset();
  }
  MaybeDestroySelf();
}

void AssShieldProxyingURLLoaderFactory::RemoveRequest(
    InProgressSubresource* request) {
  auto it = requests_.find(request);
  if (it != requests_.end()) {
    requests_.erase(it);
  }
  MaybeDestroySelf();
}

void AssShieldProxyingURLLoaderFactory::MaybeDestroySelf() {
  if (target_factory_.is_bound() || !requests_.empty()) {
    return;
  }
  if (on_disconnect_) {
    std::move(on_disconnect_).Run(this);
  }
}

}  // namespace ass_webui
