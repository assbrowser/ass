// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_PQ_THROTTLE_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_PQ_THROTTLE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "components/security_interstitials/content/https_only_mode_blocking_page.h"
#include "content/public/browser/navigation_throttle.h"

class GURL;
class PrefService;

namespace content {
class NavigationThrottleRegistry;
class WebContents;
}  // namespace content

namespace security_interstitials {
class SecurityInterstitialControllerClient;
}  // namespace security_interstitials

namespace ass_webui {

// Normalizes a hostname for the Strict Post-Quantum per-site allowlist.
// Returns empty string if invalid.
std::string NormalizeStrictPqHost(std::string_view raw_host);

// Returns true if `host` is present in `kPrefPrivacyStrictPqAllowlist`.
bool IsHostInStrictPqAllowlist(const PrefService* prefs, std::string_view host);

// Adds `host` to `kPrefPrivacyStrictPqAllowlist` (deduplicated, capped).
bool AddHostToStrictPqAllowlist(PrefService* prefs, std::string_view host);

// Removes `host` from `kPrefPrivacyStrictPqAllowlist`.
bool RemoveHostFromStrictPqAllowlist(PrefService* prefs, std::string_view host);

// NavigationThrottle enforcing opt-in Strict Post-Quantum Mode:
// - Keeps TLS ClientHello identical to Chrome (zero fingerprinting).
// - Catches `net::ERR_SSL_OBSOLETE_CIPHER` emitted post-handshake in
//   `HttpNetworkTransaction::DoConnectedCallback()` before any HTTP request
//   bytes are transmitted, and intercepts cleartext `http://` main-frame
//   navigations when Strict PQ Mode is enabled for non-allowlisted hosts.
// - Presents an Ass monochrome interstitial with Go Back and per-site
//   classical allowlist override.
class AssStrictPqNavigationThrottle final : public content::NavigationThrottle {
 public:
  static void MaybeCreateAndAdd(content::NavigationThrottleRegistry& registry);

  explicit AssStrictPqNavigationThrottle(
      content::NavigationThrottleRegistry& registry);
  ~AssStrictPqNavigationThrottle() override;

  AssStrictPqNavigationThrottle(const AssStrictPqNavigationThrottle&) = delete;
  AssStrictPqNavigationThrottle& operator=(
      const AssStrictPqNavigationThrottle&) = delete;

  // content::NavigationThrottle:
  ThrottleCheckResult WillStartRequest() override;
  ThrottleCheckResult WillRedirectRequest() override;
  ThrottleCheckResult WillFailRequest() override;
  const char* GetNameForLogging() override;

 private:
  ThrottleCheckResult CheckCleartextHttpOrProceed();
  ThrottleCheckResult ShowInterstitial(uint16_t key_exchange_group,
                                       bool is_cleartext_http);
};

// Creates an Ass-branded monochrome HTTPS-Only / Unencrypted HTTP warning page
// replacing Chromium's default Material-Blue interstitial while preserving
// Chromium's allowlist, Proceed, and GoBack behavior.
std::unique_ptr<security_interstitials::HttpsOnlyModeBlockingPage>
CreateAssHttpsOnlyModeBlockingPage(
    content::WebContents* web_contents,
    const GURL& request_url,
    std::unique_ptr<security_interstitials::SecurityInterstitialControllerClient>
        controller_client,
    const security_interstitials::https_only_mode::HttpInterstitialState&
        interstitial_state,
    security_interstitials::HttpsOnlyModeBlockingPage::MetricsCallback
        metrics_callback);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_PQ_THROTTLE_H_
