// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pq_throttle.h"

#include <memory>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/escape.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/security_interstitials/content/security_interstitial_controller_client.h"
#include "components/security_interstitials/content/security_interstitial_page.h"
#include "components/security_interstitials/content/security_interstitial_tab_helper.h"
#include "components/security_interstitials/content/settings_page_helper.h"
#include "components/security_interstitials/core/metrics_helper.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/web_contents.h"
#include "net/base/net_errors.h"
#include "net/ssl/ssl_info.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

constexpr size_t kMaxStrictPqAllowlistEntries = 500;

std::string DescribeBlockedKex(uint16_t group_id, bool is_cleartext_http) {
  if (is_cleartext_http) {
    return "Unencrypted HTTP (no encryption)";
  }
  if (group_id != 0) {
    if (const char* name = SSL_get_group_name(group_id); name && *name) {
      return std::string("Older encryption (") + name + ")";
    }
  }
  return "Older encryption (not quantum-safe)";
}

struct AssInterstitialCopy {
  std::string page_title;
  std::string kicker;
  std::string heading;
  std::string lead;
  std::string why_one;
  std::string why_two;
  std::string host;
  std::string tech_connection;
  std::string tech_policy;
  std::string back_label;
  std::string proceed_label;
};

// Shared monochrome Ass-branded warning page (used for both unencrypted HTTP
// warnings and Quantum-Safe Browsing blocks). Zero Chrome/Material Blue styling.
std::string BuildAssWarningHtml(const AssInterstitialCopy& copy) {
  const std::string host = base::EscapeForHTML(copy.host);
  const std::string page_title = base::EscapeForHTML(copy.page_title);
  const std::string kicker = base::EscapeForHTML(copy.kicker);
  const std::string heading = base::EscapeForHTML(copy.heading);
  const std::string lead = base::EscapeForHTML(copy.lead);
  const std::string why_one = base::EscapeForHTML(copy.why_one);
  const std::string why_two = base::EscapeForHTML(copy.why_two);
  const std::string tech_conn = base::EscapeForHTML(copy.tech_connection);
  const std::string tech_pol = base::EscapeForHTML(copy.tech_policy);
  const std::string back_label = base::EscapeForHTML(copy.back_label);
  const std::string proceed_label = base::EscapeForHTML(copy.proceed_label);

  return R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="color-scheme" content="light dark">
<title>)HTML" + page_title + R"HTML(</title>
<style>
  :root {
    --ground: #fbfaf7;
    --card: #ffffff;
    --subtle: #f3f1ec;
    --ink: #0a0a0a;
    --muted: #5a5955;
    --line: rgba(10, 10, 10, 0.11);
    --hover: rgba(10, 10, 10, 0.05);
    --shadow:
      0 0 0 1px rgba(10, 10, 10, 0.06),
      0 12px 36px -14px rgba(10, 10, 10, 0.14);
    --ease-out: cubic-bezier(0.23, 1, 0.32, 1);
  }
  @media (prefers-color-scheme: dark) {
    :root {
      --ground: #0a0a0a;
      --card: #141415;
      --subtle: #1c1c1e;
      --ink: #f5f5f3;
      --muted: #9b9b96;
      --line: rgba(245, 245, 243, 0.12);
      --hover: rgba(245, 245, 243, 0.07);
      --shadow: 0 0 0 1px rgba(245, 245, 243, 0.1);
    }
  }
  * { box-sizing: border-box; }
  html, body {
    margin: 0;
    min-height: 100%;
    background: var(--ground);
    color: var(--ink);
    font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", system-ui, sans-serif;
    -webkit-font-smoothing: antialiased;
  }
  body {
    display: grid;
    place-items: center;
    padding: 36px 20px;
  }
  @keyframes assEnter {
    from { opacity: 0; transform: translateY(6px) scale(0.985); }
    to { opacity: 1; transform: none; }
  }
  main {
    width: min(520px, 100%);
    background: var(--card);
    border-radius: 16px;
    box-shadow: var(--shadow);
    padding: 28px 28px 24px;
    animation: assEnter 220ms var(--ease-out) both;
  }
  .brand {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    margin-bottom: 20px;
  }
  .brand-left {
    display: inline-flex;
    align-items: center;
    gap: 8px;
    font-size: 13px;
    font-weight: 650;
    letter-spacing: -0.02em;
  }
  .mark {
    width: 22px;
    height: 19px;
    display: block;
    fill: var(--ink);
  }
  .kicker {
    display: inline-flex;
    align-items: center;
    height: 22px;
    padding: 0 9px;
    border-radius: 999px;
    background: var(--subtle);
    border: 1px solid var(--line);
    font-size: 11px;
    font-weight: 550;
    color: var(--muted);
  }
  h1 {
    margin: 0 0 8px;
    font-size: 21px;
    font-weight: 650;
    letter-spacing: -0.03em;
    line-height: 1.22;
    text-wrap: balance;
  }
  .lead {
    margin: 0 0 18px;
    font-size: 13.5px;
    line-height: 1.55;
    color: var(--muted);
    text-wrap: pretty;
  }
  .why {
    background: var(--subtle);
    border: 1px solid var(--line);
    border-radius: 12px;
    padding: 14px 16px;
    margin: 0 0 20px;
  }
  .why-title {
    font-size: 11.5px;
    font-weight: 600;
    letter-spacing: -0.01em;
    color: var(--ink);
    margin: 0 0 8px;
  }
  .why ul {
    margin: 0;
    padding: 0 0 0 16px;
    display: grid;
    gap: 6px;
    font-size: 12.5px;
    line-height: 1.5;
    color: var(--muted);
  }
  .actions {
    display: flex;
    flex-wrap: wrap;
    gap: 10px;
    align-items: center;
  }
  button {
    appearance: none;
    height: 36px;
    padding: 0 16px;
    border-radius: 9px;
    font: inherit;
    font-size: 13px;
    font-weight: 550;
    cursor: pointer;
    border: 1px solid var(--line);
    background: transparent;
    color: var(--ink);
    transition:
      background-color 140ms ease-out,
      opacity 140ms ease-out,
      transform 120ms var(--ease-out);
  }
  button:hover { background: var(--hover); }
  button:active { transform: scale(0.97); }
  button.primary {
    background: var(--ink);
    color: var(--ground);
    border-color: var(--ink);
  }
  button.primary:hover { opacity: 0.88; background: var(--ink); }
  button:focus-visible, summary:focus-visible, a:focus-visible {
    outline: 2px solid var(--ink);
    outline-offset: 2px;
  }
  details {
    margin-top: 18px;
    padding-top: 14px;
    border-top: 1px solid var(--line);
  }
  summary {
    list-style: none;
    cursor: pointer;
    font-size: 12px;
    font-weight: 550;
    color: var(--muted);
    display: inline-flex;
    align-items: center;
    gap: 6px;
    user-select: none;
  }
  summary::-webkit-details-marker { display: none; }
  summary:hover { color: var(--ink); }
  .tech {
    margin-top: 10px;
    display: grid;
    gap: 6px;
    font-size: 12px;
  }
  .tech-row {
    display: flex;
    justify-content: space-between;
    gap: 12px;
  }
  .tech-lab { color: var(--muted); }
  .tech-val {
    color: var(--ink);
    font-family: ui-monospace, "SF Mono", Menlo, monospace;
    font-size: 11.5px;
    text-align: right;
    word-break: break-word;
  }
  .learn {
    display: inline-block;
    margin-top: 8px;
    font-size: 11.5px;
    color: var(--muted);
    text-decoration: underline;
    text-underline-offset: 2px;
  }
  .learn:hover { color: var(--ink); }
  @media (prefers-reduced-motion: reduce) {
    main { animation: none; }
    button:active { transform: none; }
  }
</style>
</head>
<body>
  <main role="main" aria-labelledby="ass-warn-title">
    <div class="brand">
      <span class="brand-left">
        <svg class="mark" viewBox="0 0 28 24" aria-hidden="true">
          <path d="M14 2C7.4 2 2.4 5.9 2.4 12.1c0 5.3 2.5 9.8 6.4 9.8 2.2 0 3.7-1.1 5.2-2.7 1.5 1.6 3 2.7 5.2 2.7 3.9 0 6.4-4.5 6.4-9.8C25.6 5.9 20.6 2 14 2Z"/>
        </svg>
        <span>ass</span>
      </span>
      <span class="kicker">)HTML" + kicker + R"HTML(</span>
    </div>
    <h1 id="ass-warn-title">)HTML" + heading + R"HTML(</h1>
    <p class="lead">)HTML" + lead + R"HTML(</p>
    <div class="why">
      <div class="why-title">Why this matters</div>
      <ul>
        <li>)HTML" + why_one + R"HTML(</li>
        <li>)HTML" + why_two + R"HTML(</li>
      </ul>
    </div>
    <div class="actions">
      <button type="button" class="primary" id="pq-back">)HTML" + back_label + R"HTML(</button>
      <button type="button" id="pq-proceed">)HTML" + proceed_label + R"HTML(</button>
    </div>
    <details>
      <summary>Technical details</summary>
      <div class="tech">
        <div class="tech-row"><span class="tech-lab">Site</span><span class="tech-val" id="pq-host">)HTML" + host + R"HTML(</span></div>
        <div class="tech-row"><span class="tech-lab">Connection</span><span class="tech-val" id="pq-kex">)HTML" + tech_conn + R"HTML(</span></div>
        <div class="tech-row"><span class="tech-lab">Protection</span><span class="tech-val">)HTML" + tech_pol + R"HTML(</span></div>
      </div>
      <a class="learn" href="https://assbrowser.com/docs/security" target="_blank" rel="noopener">Learn more about connection security</a>
    </details>
  </main>
  <script>
    document.getElementById('pq-back').addEventListener('click', function() {
      if (window.certificateErrorPageController) {
        window.certificateErrorPageController.dontProceed();
      } else {
        history.back();
      }
    });
    document.getElementById('pq-proceed').addEventListener('click', function() {
      if (window.certificateErrorPageController) {
        window.certificateErrorPageController.proceed();
      }
    });
  </script>
</body>
</html>)HTML";
}

class AssHttpsOnlyModeBlockingPage final
    : public security_interstitials::HttpsOnlyModeBlockingPage {
 public:
  using security_interstitials::HttpsOnlyModeBlockingPage::
      HttpsOnlyModeBlockingPage;

  std::string GetHTMLContents() override {
    const std::string host = request_url().GetHost().empty()
                                 ? request_url().spec()
                                 : std::string(request_url().GetHost());
    AssInterstitialCopy copy;
    copy.page_title = "This site isn't encrypted";
    copy.kicker = "Unencrypted site";
    copy.heading = "This site isn’t encrypted";
    copy.lead = "Anyone on your Wi-Fi or internet provider can read pages, "
                "passwords, or forms you send to " + host + ".";
    copy.why_one =
        "Modern websites lock your connection automatically. This site still "
        "uses plain HTTP with no encryption.";
    copy.why_two =
        "Avoid typing passwords, payment details, or private information here, "
        "especially on public Wi-Fi.";
    copy.host = host;
    copy.tech_connection = "Unencrypted HTTP (no TLS)";
    copy.tech_policy = "HTTPS-First warning";
    copy.back_label = "Go back safely";
    copy.proceed_label = "Continue anyway";
    return BuildAssWarningHtml(copy);
  }
};

static PrefService* SafePrefsForWebContents(content::WebContents* wc) {
  Profile* profile =
      (wc && wc->GetBrowserContext())
          ? Profile::FromBrowserContext(wc->GetBrowserContext())
          : nullptr;
  return profile ? profile->GetPrefs() : nullptr;
}

class AssStrictPqBlockingPage final
    : public security_interstitials::SecurityInterstitialPage {
 public:
  AssStrictPqBlockingPage(content::WebContents* web_contents,
                          const GURL& request_url,
                          uint16_t key_exchange_group,
                          bool is_cleartext_http)
      : security_interstitials::SecurityInterstitialPage(
            web_contents,
            request_url,
            std::make_unique<
                security_interstitials::SecurityInterstitialControllerClient>(
                web_contents,
                /*metrics_helper=*/nullptr,
                SafePrefsForWebContents(web_contents),
                g_browser_process ? g_browser_process->GetApplicationLocale()
                                  : "en-US",
                GURL("chrome://ass-start/"),
                /*settings_page_helper=*/nullptr)),
        key_exchange_group_(key_exchange_group),
        is_cleartext_http_(is_cleartext_http) {}

  ~AssStrictPqBlockingPage() override = default;

  std::string GetHTMLContents() override {
    const std::string host = request_url().GetHost().empty()
                                 ? request_url().spec()
                                 : std::string(request_url().GetHost());
    AssInterstitialCopy copy;
    copy.host = host;
    copy.kicker = "Quantum-Safe Browsing";
    copy.back_label = "Go back safely";
    copy.proceed_label = "Allow this site";
    copy.tech_connection =
        DescribeBlockedKex(key_exchange_group_, is_cleartext_http_);
    if (is_cleartext_http_) {
      copy.page_title = "This site isn't encrypted";
      copy.heading = "This site isn’t encrypted";
      copy.lead = "ass stopped before connecting because " + host +
                  " sends everything in plain text with no encryption.";
      copy.why_one =
          "Anyone on your Wi-Fi or internet provider can read or alter pages "
          "sent over plain HTTP.";
      copy.why_two =
          "Because Quantum-Safe Browsing is on, ass blocked this page before "
          "sending any cookies or URLs.";
      copy.tech_policy = "Quantum-Safe Browsing (Strict PQ)";
    } else {
      copy.page_title = "This site uses an older lock";
      copy.heading = "This site uses an older lock";
      copy.lead = "ass stopped before sending any data because " + host +
                  " doesn’t support quantum-safe encryption yet.";
      copy.why_one =
          "Traffic sent over older encryption can be recorded today and "
          "unlocked by future quantum computers.";
      copy.why_two =
          "Because Quantum-Safe Browsing is on, ass paused before sending "
          "cookies or page requests. You can allow just this site below.";
      copy.tech_policy = "Required: X25519MLKEM768 or ML-KEM-1024";
    }
    return BuildAssWarningHtml(copy);
  }

  void OnInterstitialClosing() override {}

  void CommandReceived(const std::string& command) override {
    if (command == "0") {
      controller()->GoBackAfterNavigationCommitted();
      return;
    }
    if (command == "1") {
      PrefService* prefs = controller()->GetPrefService();
      if (prefs) {
        AddHostToStrictPqAllowlist(prefs, request_url().GetHost());
      }
      // Give the async SSLConfigOverlay -> NetworkService Mojo update a brief
      // moment to land and flush idle sockets before reloading the URL.
      base::WeakPtr<content::WebContents> wc_weak =
          web_contents() ? web_contents()->GetWeakPtr() : nullptr;
      const GURL target_url = request_url();
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<content::WebContents> wc, GURL url) {
                if (!wc) {
                  return;
                }
                content::NavigationController::LoadURLParams params(url);
                params.transition_type = ui::PAGE_TRANSITION_RELOAD;
                wc->GetController().LoadURLWithParams(params);
              },
              wc_weak, target_url),
          base::Milliseconds(60));
    }
  }

 protected:
  void PopulateInterstitialStrings(base::DictValue& load_time_data) override {}

 private:
  const uint16_t key_exchange_group_;
  const bool is_cleartext_http_;
};

}  // namespace

std::string NormalizeStrictPqHost(std::string_view raw_host) {
  std::string trimmed(base::TrimWhitespaceASCII(raw_host, base::TRIM_ALL));
  if (trimmed.empty() || trimmed.size() > 255) {
    return {};
  }
  for (unsigned char c : trimmed) {
    if (c <= 0x20 || c >= 0x7f || c == '/' || c == '\\' || c == '?' ||
        c == '#' || c == '@') {
      return {};
    }
  }
  return base::ToLowerASCII(trimmed);
}

bool IsHostInStrictPqAllowlist(const PrefService* prefs,
                               std::string_view host) {
  if (!prefs) {
    return false;
  }
  const std::string norm = NormalizeStrictPqHost(host);
  if (norm.empty()) {
    return false;
  }
  const base::ListValue& list = prefs->GetList(kPrefPrivacyStrictPqAllowlist);
  for (const base::Value& entry : list) {
    if (entry.is_string() &&
        NormalizeStrictPqHost(entry.GetString()) == norm) {
      return true;
    }
  }
  return false;
}

bool AddHostToStrictPqAllowlist(PrefService* prefs, std::string_view host) {
  if (!prefs) {
    return false;
  }
  const std::string norm = NormalizeStrictPqHost(host);
  if (norm.empty()) {
    return false;
  }
  ScopedListPrefUpdate update(prefs, kPrefPrivacyStrictPqAllowlist);
  base::ListValue& list = update.Get();
  for (const base::Value& entry : list) {
    if (entry.is_string() &&
        NormalizeStrictPqHost(entry.GetString()) == norm) {
      return true;
    }
  }
  if (list.size() >= kMaxStrictPqAllowlistEntries) {
    list.erase(list.begin());
  }
  list.Append(norm);
  return true;
}

bool RemoveHostFromStrictPqAllowlist(PrefService* prefs,
                                     std::string_view host) {
  if (!prefs) {
    return false;
  }
  const std::string norm = NormalizeStrictPqHost(host);
  if (norm.empty()) {
    return false;
  }
  ScopedListPrefUpdate update(prefs, kPrefPrivacyStrictPqAllowlist);
  base::ListValue& list = update.Get();
  const size_t before = list.size();
  list.EraseIf([&](const base::Value& entry) {
    return entry.is_string() &&
           NormalizeStrictPqHost(entry.GetString()) == norm;
  });
  return list.size() != before;
}

// static
void AssStrictPqNavigationThrottle::MaybeCreateAndAdd(
    content::NavigationThrottleRegistry& registry) {
  content::NavigationHandle& handle = registry.GetNavigationHandle();
  if (!handle.IsInPrimaryMainFrame() || handle.IsSameDocument()) {
    return;
  }
  if (!handle.GetURL().SchemeIsHTTPOrHTTPS()) {
    return;
  }
  registry.AddThrottle(
      std::make_unique<AssStrictPqNavigationThrottle>(registry));
}

AssStrictPqNavigationThrottle::AssStrictPqNavigationThrottle(
    content::NavigationThrottleRegistry& registry)
    : content::NavigationThrottle(registry) {}

AssStrictPqNavigationThrottle::~AssStrictPqNavigationThrottle() = default;

content::NavigationThrottle::ThrottleCheckResult
AssStrictPqNavigationThrottle::CheckCleartextHttpOrProceed() {
  content::NavigationHandle* handle = navigation_handle();
  if (!handle->IsInPrimaryMainFrame() || handle->IsSameDocument()) {
    return PROCEED;
  }
  const GURL& url = handle->GetURL();
  if (!url.SchemeIs("http")) {
    return PROCEED;
  }
  content::WebContents* wc = handle->GetWebContents();
  Profile* profile =
      (wc && wc->GetBrowserContext())
          ? Profile::FromBrowserContext(wc->GetBrowserContext())
          : nullptr;
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->GetBoolean(kPrefPrivacyStrictPqMode)) {
    return PROCEED;
  }
  if (IsHostInStrictPqAllowlist(prefs, url.GetHost())) {
    return PROCEED;
  }
  return ShowInterstitial(/*key_exchange_group=*/0, /*is_cleartext_http=*/true);
}

content::NavigationThrottle::ThrottleCheckResult
AssStrictPqNavigationThrottle::WillStartRequest() {
  return CheckCleartextHttpOrProceed();
}

content::NavigationThrottle::ThrottleCheckResult
AssStrictPqNavigationThrottle::WillRedirectRequest() {
  return CheckCleartextHttpOrProceed();
}

content::NavigationThrottle::ThrottleCheckResult
AssStrictPqNavigationThrottle::WillFailRequest() {
  content::NavigationHandle* handle = navigation_handle();
  if (!handle->IsInPrimaryMainFrame() || handle->IsSameDocument()) {
    return PROCEED;
  }
  if (handle->GetNetErrorCode() != net::ERR_SSL_OBSOLETE_CIPHER) {
    return PROCEED;
  }
  content::WebContents* wc = handle->GetWebContents();
  Profile* profile =
      wc ? Profile::FromBrowserContext(wc->GetBrowserContext()) : nullptr;
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->GetBoolean(kPrefPrivacyStrictPqMode)) {
    return PROCEED;
  }
  uint16_t group_id = 0;
  if (const std::optional<net::SSLInfo>& ssl_info = handle->GetSSLInfo();
      ssl_info.has_value()) {
    group_id = ssl_info->key_exchange_group;
  }
  return ShowInterstitial(group_id, /*is_cleartext_http=*/false);
}

const char* AssStrictPqNavigationThrottle::GetNameForLogging() {
  return "AssStrictPqNavigationThrottle";
}

content::NavigationThrottle::ThrottleCheckResult
AssStrictPqNavigationThrottle::ShowInterstitial(uint16_t key_exchange_group,
                                                bool is_cleartext_http) {
  content::NavigationHandle* handle = navigation_handle();
  content::WebContents* wc = handle->GetWebContents();
  if (!wc) {
    return PROCEED;
  }
  auto blocking_page = std::make_unique<AssStrictPqBlockingPage>(
      wc, handle->GetURL(), key_exchange_group, is_cleartext_http);
  std::string html = blocking_page->GetHTMLContents();
  security_interstitials::SecurityInterstitialTabHelper::AssociateBlockingPage(
      handle, std::move(blocking_page));
  return ThrottleCheckResult(CANCEL, net::ERR_SSL_OBSOLETE_CIPHER,
                             std::move(html));
}

std::unique_ptr<security_interstitials::HttpsOnlyModeBlockingPage>
CreateAssHttpsOnlyModeBlockingPage(
    content::WebContents* web_contents,
    const GURL& request_url,
    std::unique_ptr<security_interstitials::SecurityInterstitialControllerClient>
        controller_client,
    const security_interstitials::https_only_mode::HttpInterstitialState&
        interstitial_state,
    security_interstitials::HttpsOnlyModeBlockingPage::MetricsCallback
        metrics_callback) {
  return std::make_unique<AssHttpsOnlyModeBlockingPage>(
      web_contents, request_url, std::move(controller_client),
      interstitial_state, std::move(metrics_callback));
}

}  // namespace ass_webui
