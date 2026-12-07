// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_SHIELD_THROTTLE_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_SHIELD_THROTTLE_H_

#include <cstdint>
#include <memory>
#include <set>
#include <string>

#include "base/containers/unique_ptr_adapters.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/supports_user_data.h"
#include "content/public/browser/content_browser_client.h"
#include "content/public/browser/frame_tree_node_id.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/cpp/url_loader_factory_builder.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/loader/url_loader_throttle.h"

class Profile;

namespace content {
class BrowserContext;
class NavigationHandle;
class RenderFrameHost;
class WebContents;
}  // namespace content

namespace net {
class IsolationInfo;
struct MutableNetworkTrafficAnnotationTag;
}  // namespace net

namespace network {
struct ResourceRequest;
}  // namespace network

namespace url {
class Origin;
}  // namespace url

namespace ass_webui {

// Profile-level tracker blocking statistics & observer notifications for live
// WebUI/Popover updates.
class AssShieldProfileStats : public base::SupportsUserData::Data {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnShieldBlockedChanged() {}
  };

  AssShieldProfileStats();
  ~AssShieldProfileStats() override;

  static AssShieldProfileStats* GetOrCreateForProfile(Profile* profile);
  static const AssShieldProfileStats* FromProfile(const Profile* profile);

  void AddObserver(Observer* obs);
  void RemoveObserver(Observer* obs);

  int total_blocked() const { return total_blocked_; }
  void IncrementBlocked();
  void NotifyChanged();

  base::WeakPtr<AssShieldProfileStats> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }

 private:
  int total_blocked_ = 0;
  base::ObserverList<Observer> observers_;
  base::WeakPtrFactory<AssShieldProfileStats> weak_factory_{this};
};

// Per-tab tracker blocking counter automatically reset when a primary
// main-frame navigation commits.
class AssShieldTabStats : public content::WebContentsUserData<AssShieldTabStats>,
                          public content::WebContentsObserver {
 public:
  ~AssShieldTabStats() override;

  static int GetBlockedCount(content::WebContents* web_contents);
  static void RecordBlocked(content::WebContents* web_contents);

  int blocked_count() const { return blocked_count_; }

  // content::WebContentsObserver:
  void DidFinishNavigation(content::NavigationHandle* handle) override;

 private:
  explicit AssShieldTabStats(content::WebContents* web_contents);
  friend class content::WebContentsUserData<AssShieldTabStats>;

  int blocked_count_ = 0;
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

// URLLoaderThrottle powered by `crates/ass-perf` (`ass_perf_shield_evaluate`)
// enforcing Privacy Shield tracker blocking and tracking-parameter stripping
// on navigations and keepalive requests.
class AssShieldThrottle final : public blink::URLLoaderThrottle {
 public:
  static std::unique_ptr<AssShieldThrottle> MaybeCreate(
      content::BrowserContext* browser_context,
      const base::RepeatingCallback<content::WebContents*()>& wc_getter,
      content::FrameTreeNodeId frame_tree_node_id,
      const network::ResourceRequest& request);

  static std::unique_ptr<AssShieldThrottle> MaybeCreateForKeepAlive(
      content::BrowserContext* browser_context,
      content::FrameTreeNodeId frame_tree_node_id);

  AssShieldThrottle(uint8_t level,
                    bool strip_tracking,
                    bool gpc_enabled,
                    std::string top_frame_host,
                    std::string allowlist_lines,
                    base::WeakPtr<content::WebContents> wc_weak,
                    base::WeakPtr<AssShieldProfileStats> profile_stats_weak);
  ~AssShieldThrottle() override;

  AssShieldThrottle(const AssShieldThrottle&) = delete;
  AssShieldThrottle& operator=(const AssShieldThrottle&) = delete;

  // blink::URLLoaderThrottle:
  void WillStartRequest(network::ResourceRequest* request,
                        bool* defer) override;
  void WillRedirectRequest(
      net::RedirectInfo* redirect_info,
      const network::mojom::URLResponseHead& response_head,
      bool* defer,
      network::HttpRequestHeadersUpdateParams* headers_update_params) override;

 private:
  void RecordBlocked();

  const uint8_t level_;
  const bool strip_tracking_;
  const bool gpc_enabled_;
  const std::string top_frame_host_;
  const std::string allowlist_lines_;
  const base::WeakPtr<content::WebContents> wc_weak_;
  const base::WeakPtr<AssShieldProfileStats> profile_stats_weak_;

  bool is_navigation_ = false;
  bool is_outermost_main_frame_ = false;
  bool has_request_body_ = false;
  uint8_t resource_type_ = 0;
  std::string last_first_party_host_;
};

// Browser-side proxying URLLoaderFactory enforcing Privacy Shield on renderer
// subresource requests (fetch, XHR, scripts, images, beacons, workers) and
// their redirects in `WillCreateURLLoaderFactory`.
class AssShieldProxyingURLLoaderFactory final
    : public network::mojom::URLLoaderFactory {
 public:
  using DisconnectCallback =
      base::OnceCallback<void(AssShieldProxyingURLLoaderFactory*)>;

  static void MaybeProxyRequest(
      content::BrowserContext* browser_context,
      content::RenderFrameHost* frame,
      content::ContentBrowserClient::URLLoaderFactoryType type,
      const url::Origin& request_initiator,
      const net::IsolationInfo& isolation_info,
      network::URLLoaderFactoryBuilder& factory_builder);

  AssShieldProxyingURLLoaderFactory(
      base::WeakPtr<Profile> profile_weak,
      base::WeakPtr<content::WebContents> wc_weak,
      base::WeakPtr<AssShieldProfileStats> profile_stats_weak,
      std::string factory_top_frame_host,
      std::string factory_initiator_host,
      network::URLLoaderFactoryBuilder& factory_builder,
      DisconnectCallback on_disconnect);
  ~AssShieldProxyingURLLoaderFactory() override;

  AssShieldProxyingURLLoaderFactory(const AssShieldProxyingURLLoaderFactory&) =
      delete;
  AssShieldProxyingURLLoaderFactory& operator=(
      const AssShieldProxyingURLLoaderFactory&) = delete;

  // network::mojom::URLLoaderFactory:
  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader_receiver,
      int32_t request_id,
      uint32_t options,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& traffic_annotation)
      override;
  void Clone(mojo::PendingReceiver<network::mojom::URLLoaderFactory>
                 loader_receiver) override;

 private:
  class InProgressSubresource;

  void OnTargetFactoryError();
  void OnProxyBindingError();
  void RemoveRequest(InProgressSubresource* request);
  void MaybeDestroySelf();

  base::WeakPtr<Profile> profile_weak_;
  base::WeakPtr<content::WebContents> wc_weak_;
  base::WeakPtr<AssShieldProfileStats> profile_stats_weak_;
  std::string factory_top_frame_host_;
  std::string factory_initiator_host_;

  mojo::ReceiverSet<network::mojom::URLLoaderFactory> proxy_receivers_;
  std::set<std::unique_ptr<InProgressSubresource>, base::UniquePtrComparator>
      requests_;
  mojo::Remote<network::mojom::URLLoaderFactory> target_factory_;
  DisconnectCallback on_disconnect_;
};

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_SHIELD_THROTTLE_H_
