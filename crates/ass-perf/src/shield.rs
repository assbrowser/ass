//! Zero-network, compiled Ad & Tracker Shield engine for ass (Chromium 158 + Rust).
//!
//! Evaluates HTTP(S) network requests in O(label-count) time using a compiled
//! domain-suffix lookup table and third-party path/resource-type rules while
//! guaranteeing that internal schemes, loopback addresses, first-party requests,
//! main-frame navigations, and user-allowlisted sites are never broken.

use std::borrow::Cow;
use std::collections::HashMap;
use std::sync::LazyLock;

use crate::navigation::{self, clean_url};

/// Protection tier configured by the user (`ass.privacy.shield_level`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum ShieldLevel {
    /// Blocking disabled (tracking parameter stripping may still run separately).
    Off = 0,
    /// Blocks third-party ads, analytics, telemetry, fingerprinting, and beacons.
    Standard = 1,
    /// Standard rules plus aggressive third-party tracking paths, RUM, and ping beacons.
    Strict = 2,
}

impl ShieldLevel {
    /// Converts a raw C ABI level byte (`0 = off`, `1 = standard`, `2 = strict`).
    /// Unknown values fail safe to [`ShieldLevel::Standard`].
    #[must_use]
    pub const fn from_u8(raw: u8) -> Self {
        match raw {
            0 => Self::Off,
            2 => Self::Strict,
            _ => Self::Standard,
        }
    }
}

/// Subset of Chromium `blink::mojom::ResourceType` relevant to Shield decisions.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ResourceKind {
    MainFrame,
    SubFrame,
    Stylesheet,
    Script,
    Image,
    Font,
    SubResource,
    Object,
    Media,
    Worker,
    Prefetch,
    Favicon,
    XhrOrFetch,
    Ping,
    CspReport,
    Other,
}

impl ResourceKind {
    /// Maps Chromium `blink::mojom::ResourceType` integer values to [`ResourceKind`].
    #[must_use]
    pub const fn from_chromium_type(raw: u8) -> Self {
        match raw {
            0 | 19 => Self::MainFrame,
            1 | 20 => Self::SubFrame,
            2 => Self::Stylesheet,
            3 => Self::Script,
            4 => Self::Image,
            5 => Self::Font,
            6 => Self::SubResource,
            7 => Self::Object,
            8 => Self::Media,
            9 | 10 | 15 => Self::Worker,
            11 => Self::Prefetch,
            12 => Self::Favicon,
            13 | 21 => Self::XhrOrFetch,
            14 => Self::Ping,
            16 => Self::CspReport,
            _ => Self::Other,
        }
    }
}

/// Outcome returned by [`evaluate_request`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ShieldDecision {
    /// Allow request unmodified (`0`).
    Allow,
    /// Block tracker/ad request (`1`).
    Block,
    /// Rewrite URL with stripped tracking parameters (`2`).
    RewriteUrl(String),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum RuleTier {
    Standard,
    Strict,
}

struct PathRule {
    needle: &'static str,
    tier: RuleTier,
}

// Major third-party ad networks, analytics, session replay, fingerprinting, and beacons.
// All entries must be lowercase canonical domains without leading dots.
const STANDARD_TRACKER_DOMAINS: &[&str] = &[
    // Google Ads / DoubleClick / Analytics / Tag Manager
    "doubleclick.net",
    "googlesyndication.com",
    "googleadservices.com",
    "google-analytics.com",
    "googletagmanager.com",
    "googletagservices.com",
    "adservice.google.com",
    "pagead2.googlesyndication.com",
    "tpc.googlesyndication.com",
    "app-measurement.com",
    "crashlytics.com",
    "firebaseinstallations.googleapis.com",
    "firebaselogging-pa.googleapis.com",
    "fundingchoicesmessages.google.com",
    // Meta / Facebook / Instagram pixels & ad tech
    "connect.facebook.net",
    "pixel.facebook.com",
    "an.facebook.com",
    // Microsoft / Bing / LinkedIn / Clarity
    "bat.bing.com",
    "c.bing.com",
    "clarity.ms",
    "ads.linkedin.com",
    "px.ads.linkedin.com",
    "snap.licdn.com",
    "analytics.pointdrive.linkedin.com",
    // X / TikTok / Pinterest / Snap / Reddit trackers
    "ads-twitter.com",
    "static.ads-twitter.com",
    "analytics.twitter.com",
    "analytics.tiktok.com",
    "ads.tiktok.com",
    "ct.pinterest.com",
    "log.pinterest.com",
    "tr.snapchat.com",
    "sc-static.net",
    "alb.reddit.com",
    "pixel-config.reddit.com",
    "events.redditmedia.com",
    // Amazon / Yahoo / Verizon / AdTech
    "amazon-adsystem.com",
    "aax.amazon-adsystem.com",
    "fls-na.amazon.com",
    "analytics.yahoo.com",
    "ads.yahoo.com",
    "advertising.com",
    "adtech.de",
    // Major Ad Exchanges / SSPs / DSPs / Retargeting / Viewability
    "adnxs.com",
    "criteo.com",
    "criteo.net",
    "pubmatic.com",
    "rubiconproject.com",
    "openx.net",
    "casalemedia.com",
    "indexww.com",
    "adsrvr.org",
    "bidswitch.net",
    "smartadserver.com",
    "taboola.com",
    "outbrain.com",
    "mgid.com",
    "revcontent.com",
    "sharethrough.com",
    "triplelift.com",
    "3lift.com",
    "33across.com",
    "media.net",
    "sovrn.com",
    "lijit.com",
    "spotxchange.com",
    "teads.tv",
    "zemanta.com",
    "adform.net",
    "adroll.com",
    "rlcdn.com",
    "demdex.net",
    "omtrdc.net",
    "everesttech.net",
    "bluekai.com",
    "krxd.net",
    "exelator.com",
    "tapad.com",
    "agkn.com",
    "quantserve.com",
    "scorecardresearch.com",
    "comscore.com",
    "chartbeat.com",
    "chartbeat.net",
    "parsely.com",
    "imrworldwide.com",
    "nielsen.com",
    "moatads.com",
    "doubleverify.com",
    "adsafeprotected.com",
    "innovid.com",
    "sizmek.com",
    "flashtalking.com",
    "serving-sys.com",
    "yieldmo.com",
    "contextweb.com",
    "turn.com",
    "mathtag.com",
    "eyeota.net",
    "crwdcntrl.net",
    "lotame.com",
    "narrative.io",
    "liveramp.com",
    "id5-sync.com",
    "sonobi.com",
    "gumgum.com",
    "kargo.com",
    "undertone.com",
    "vibrantmedia.com",
    "nativo.com",
    "connatix.com",
    "dianomi.com",
    "yieldlab.net",
    "adition.com",
    "smaato.net",
    "inmobi.com",
    "mopub.com",
    "applovin.com",
    "unityads.unity3d.com",
    "vungle.com",
    "ironsrc.com",
    "chartboost.com",
    "adjust.com",
    "appsflyer.com",
    "metrics.branch.io",
    "api2.branch.io",
    "kochava.com",
    "singular.net",
    // Third-party Product Analytics / Session Replay / Marketing Automation
    "api.segment.io",
    "cdn.segment.com",
    "cdn.segment.io",
    "api.mixpanel.com",
    "api-js.mixpanel.com",
    "cdn.mxpnl.com",
    "api.amplitude.com",
    "api2.amplitude.com",
    "cdn.amplitude.com",
    "heapanalytics.com",
    "fullstory.com",
    "hotjar.com",
    "hotjar.io",
    "mouseflow.com",
    "crazyegg.com",
    "luckyorange.com",
    "inspectlet.com",
    "cdn.logrocket.io",
    "r.lr-ingest.io",
    "smartlook.com",
    "contentsquare.net",
    "quantummetric.com",
    "cdn.pendo.io",
    "data.pendo.io",
    "kissmetrics.com",
    // Fingerprinting & Ad-tech Behavioral Tracking
    "fpjs.io",
    "fingerprintjs.com",
    "openfpcdn.io",
    "iovation.com",
    "permutive.com",
    "permutive.app",
    "bounceexchange.com",
    "bouncex.net",
    "wunderkind.co",
    "js.hs-analytics.net",
    "js.hs-banner.com",
    "js.hsadspixel.net",
    "track.hubspot.com",
    "hs-analytics.net",
    "hsadspixel.net",
    "hscollectedforms.net",
    "munchkin.marketo.net",
    "mktoresp.com",
    "pi.pardot.com",
    "bizographics.com",
    "6sc.co",
    "tag.clearbitscripts.com",
    "ws.zoominfo.com",
    "tag.demandbase.com",
    "logx.optimizely.com",
    "dev.visualwebsiteoptimizer.com",
    "siteintercept.qualtrics.com",
    "bam.nr-data.net",
    "js-agent.newrelic.com",
    "nr-data.net",
];

// Additional telemetry / RUM / A-B testing / consent / metrics hosts blocked in Strict mode.
const STRICT_TRACKER_DOMAINS: &[&str] = &[
    "browser-intake-datadoghq.com",
    "rum.browser-intake-datadoghq.com",
    "browser.sentry-cdn.com",
    "ingest.sentry.io",
    "notify.bugsnag.com",
    "appdynamics.com",
    "dynatrace.com",
    "abtasty.com",
    "visualwebsiteoptimizer.com",
    "optimizely.com",
    "medallia.com",
    "confirmit.com",
    "matomo.cloud",
    "plausible.io",
    "app.posthog.com",
    "us.i.posthog.com",
    "eu.i.posthog.com",
    "fast.a.klaviyo.com",
    "a.klaviyo.com",
    "eloqua.com",
    "sift.com",
    "siftscience.com",
    "threatmetrix.com",
];

const PATH_RULES: &[PathRule] = &[
    PathRule {
        needle: "/gtag/js",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/gtm.js",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/fbevents.js",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/analytics.js",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/ga.js",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/g/collect",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/j/collect",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/pagead/",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/ads/ga-audiences",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/tr/?id=",
        tier: RuleTier::Standard,
    },
    PathRule {
        needle: "/pixel.gif",
        tier: RuleTier::Strict,
    },
    PathRule {
        needle: "/pixel.png",
        tier: RuleTier::Strict,
    },
    PathRule {
        needle: "/1x1.gif",
        tier: RuleTier::Strict,
    },
    PathRule {
        needle: "/telemetry/",
        tier: RuleTier::Strict,
    },
    PathRule {
        needle: "/beacon/",
        tier: RuleTier::Strict,
    },
];

const TRACKER_SUBDOMAIN_PREFIXES: &[&str] = &[
    "ads.",
    "adserver.",
    "adservice.",
    "analytics.",
    "pixel.",
    "telemetry.",
    "metrics.",
    "beacon.",
];

const MULTI_LABEL_PUBLIC_SUFFIXES: &[&str] = &[
    "co.uk",
    "org.uk",
    "ac.uk",
    "gov.uk",
    "com.au",
    "net.au",
    "org.au",
    "co.jp",
    "ne.jp",
    "or.jp",
    "co.nz",
    "co.kr",
    "com.br",
    "com.mx",
    "com.cn",
    "com.hk",
    "com.tw",
    "com.sg",
    "github.io",
    "gitlab.io",
    "netlify.app",
    "vercel.app",
    "pages.dev",
    "workers.dev",
    "appspot.com",
    "cloudfront.net",
    "amazonaws.com",
    "herokuapp.com",
];

struct CompiledEngine {
    domains: HashMap<&'static str, RuleTier>,
    total_rules: usize,
}

static ENGINE: LazyLock<CompiledEngine> = LazyLock::new(|| {
    let mut domains =
        HashMap::with_capacity(STANDARD_TRACKER_DOMAINS.len() + STRICT_TRACKER_DOMAINS.len());
    for &d in STANDARD_TRACKER_DOMAINS {
        domains.insert(d, RuleTier::Standard);
    }
    for &d in STRICT_TRACKER_DOMAINS {
        domains.entry(d).or_insert(RuleTier::Strict);
    }
    let total_rules = domains.len() + PATH_RULES.len() + TRACKER_SUBDOMAIN_PREFIXES.len();
    CompiledEngine {
        domains,
        total_rules,
    }
});

/// Total number of compiled Shield rules (domain, path, and subdomain rules).
#[must_use]
pub fn rule_count() -> usize {
    ENGINE.total_rules
}

/// Returns `true` if `host` is in `allowlist` (exact host or `*.domain` wildcard).
#[must_use]
pub fn is_allowlisted(host: &str, allowlist: &[&str]) -> bool {
    let norm = normalize_host(host);
    if norm.is_empty() {
        return false;
    }
    for &entry in allowlist {
        let pat = entry.trim().to_ascii_lowercase();
        let pat = pat.strip_suffix('.').unwrap_or(&pat);
        if pat.is_empty() {
            continue;
        }
        if let Some(base) = pat.strip_prefix("*.") {
            if norm.len() > base.len() + 1
                && norm.ends_with(base)
                && norm.as_bytes()[norm.len() - base.len() - 1] == b'.'
            {
                return true;
            }
        } else if norm == pat {
            return true;
        }
    }
    false
}

/// Evaluates an HTTP(S) request against the compiled Shield engine and optional tracking-parameter
/// stripper.
#[must_use]
pub fn evaluate_request(
    url: &str,
    first_party_host: &str,
    resource_type: u8,
    level: ShieldLevel,
    strip_tracking: bool,
) -> ShieldDecision {
    evaluate_request_with_allowlist(
        url,
        first_party_host,
        resource_type,
        level,
        strip_tracking,
        &[],
    )
}

/// Evaluates a request with an optional per-site allowlist.
#[must_use]
pub fn evaluate_request_with_allowlist(
    url: &str,
    first_party_host: &str,
    resource_type: u8,
    level: ShieldLevel,
    strip_tracking: bool,
    allowlist: &[&str],
) -> ShieldDecision {
    if url.is_empty() || url.bytes().any(|b| b < 0x20 || b == 0x7f) {
        return ShieldDecision::Allow;
    }

    // Only inspect HTTP/HTTPS requests; internal ass://, chrome://, file://, data:, etc. pass untouched.
    let Some((_, rest)) = navigation::split_http_scheme(url.trim()) else {
        return ShieldDecision::Allow;
    };

    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    if authority.is_empty() {
        return ShieldDecision::Allow;
    }
    let host_part = strip_authority_host(authority);
    let req_host = normalize_host(host_part);
    if req_host.is_empty() {
        return ShieldDecision::Allow;
    }

    // Never break loopback / local development targets.
    if is_loopback_or_local(&req_host) {
        if strip_tracking {
            let cleaned = clean_url(url);
            if cleaned.was_cleaned() {
                return ShieldDecision::RewriteUrl(cleaned.cleaned_url);
            }
        }
        return ShieldDecision::Allow;
    }

    let kind = ResourceKind::from_chromium_type(resource_type);
    let fp_host = normalize_host(strip_authority_host(first_party_host));
    let site_allowlisted = !fp_host.is_empty() && is_allowlisted(&fp_host, allowlist);
    let effective_level = if site_allowlisted {
        ShieldLevel::Off
    } else {
        level
    };

    // Never block top-level main-frame navigations.
    if effective_level != ShieldLevel::Off && kind != ResourceKind::MainFrame {
        let third_party = !fp_host.is_empty() && !is_same_site(&req_host, &fp_host);
        if third_party
            && should_block_third_party(&req_host, &rest[authority_end..], kind, effective_level)
        {
            return ShieldDecision::Block;
        }
    }

    if strip_tracking && !site_allowlisted {
        let cleaned = clean_url(url);
        if cleaned.was_cleaned() {
            return ShieldDecision::RewriteUrl(cleaned.cleaned_url);
        }
    }

    ShieldDecision::Allow
}

fn should_block_third_party(
    req_host: &str,
    path_and_query: &str,
    kind: ResourceKind,
    level: ShieldLevel,
) -> bool {
    if level == ShieldLevel::Off {
        return false;
    }

    // 1. O(label-count) domain suffix lookup in compiled HashMap.
    if let Some(tier) = lookup_domain_tier(req_host) {
        return match (level, tier) {
            (ShieldLevel::Standard, RuleTier::Standard) => true,
            (ShieldLevel::Standard, RuleTier::Strict) => false,
            (ShieldLevel::Strict, _) => true,
            (ShieldLevel::Off, _) => false,
        };
    }

    // 2. Always block third-party <a ping> / navigator.sendBeacon / CSP reports in Strict (and Ping in Standard).
    if kind == ResourceKind::Ping {
        return true;
    }
    if level == ShieldLevel::Strict && kind == ResourceKind::CspReport {
        return true;
    }

    // 3. Dedicated third-party tracker subdomain prefixes (only on non-navigation subresources).
    if matches!(
        kind,
        ResourceKind::Script
            | ResourceKind::Image
            | ResourceKind::XhrOrFetch
            | ResourceKind::SubResource
            | ResourceKind::Other
    ) && TRACKER_SUBDOMAIN_PREFIXES
        .iter()
        .any(|&prefix| req_host.starts_with(prefix))
    {
        return true;
    }

    // 4. Known third-party tracker script / pixel / beacon paths.
    let pq_lower: Cow<'_, str> = if path_and_query.bytes().any(|b| b.is_ascii_uppercase()) {
        Cow::Owned(path_and_query.to_ascii_lowercase())
    } else {
        Cow::Borrowed(path_and_query)
    };
    let pq_no_frag = pq_lower.split('#').next().unwrap_or(&pq_lower);

    for rule in PATH_RULES {
        if pq_no_frag.contains(rule.needle)
            && (level == ShieldLevel::Strict || rule.tier == RuleTier::Standard)
        {
            return true;
        }
    }

    false
}

fn lookup_domain_tier(host: &str) -> Option<RuleTier> {
    let domains = &ENGINE.domains;
    let mut candidate = host;
    loop {
        if let Some(&tier) = domains.get(candidate) {
            return Some(tier);
        }
        let dot = candidate.find('.')?;
        candidate = &candidate[dot + 1..];
        if candidate.is_empty() {
            return None;
        }
    }
}

fn strip_authority_host(authority: &str) -> &str {
    let without_userinfo = authority.rsplit_once('@').map_or(authority, |(_, hp)| hp);
    if let Some(after_open) = without_userinfo.strip_prefix('[') {
        if let Some(close) = after_open.find(']') {
            return &without_userinfo[..close + 2];
        }
        return without_userinfo;
    }
    match without_userinfo.rfind(':') {
        Some(colon) if !without_userinfo[..colon].contains(':') => &without_userinfo[..colon],
        _ => without_userinfo,
    }
}

fn normalize_host(raw: &str) -> Cow<'_, str> {
    let trimmed = raw.trim();
    let trimmed = trimmed.strip_suffix('.').unwrap_or(trimmed);
    if trimmed.bytes().any(|b| b.is_ascii_uppercase()) {
        Cow::Owned(trimmed.to_ascii_lowercase())
    } else {
        Cow::Borrowed(trimmed)
    }
}

fn is_loopback_or_local(host: &str) -> bool {
    host == "localhost"
        || host == "127.0.0.1"
        || host == "[::1]"
        || host == "::1"
        || host == "0.0.0.0"
        || host.ends_with(".localhost")
        || host.ends_with(".local")
}

fn is_same_site(a: &str, b: &str) -> bool {
    if a == b {
        return true;
    }
    if is_subdomain_of(a, b) || is_subdomain_of(b, a) {
        return true;
    }
    let reg_a = registrable_domain(a);
    let reg_b = registrable_domain(b);
    !reg_a.is_empty() && reg_a == reg_b
}

fn is_subdomain_of(child: &str, parent: &str) -> bool {
    child.len() > parent.len() + 1
        && child.ends_with(parent)
        && child.as_bytes()[child.len() - parent.len() - 1] == b'.'
}

fn registrable_domain(host: &str) -> &str {
    if host.starts_with('[') || host.bytes().all(|b| b.is_ascii_digit() || b == b'.') {
        return host;
    }
    let mut dots = host.rmatch_indices('.');
    let Some((last_dot, _)) = dots.next() else {
        return host;
    };
    let Some((second_dot, _)) = dots.next() else {
        return host;
    };
    let two_labels = &host[second_dot + 1..];
    if MULTI_LABEL_PUBLIC_SUFFIXES.contains(&two_labels) {
        if let Some((third_dot, _)) = dots.next() {
            return &host[third_dot + 1..];
        }
        return host;
    }
    let _ = last_dot;
    two_labels
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compiled_rule_count_is_populated() {
        assert!(rule_count() > 120);
    }

    #[test]
    fn blocks_third_party_ads_and_trackers_in_standard_and_strict() {
        assert_eq!(
            evaluate_request(
                "https://securepubads.g.doubleclick.net/tag/js/gpt.js",
                "nytimes.com",
                3, // Script
                ShieldLevel::Standard,
                true,
            ),
            ShieldDecision::Block
        );
        assert_eq!(
            evaluate_request(
                "https://www.google-analytics.com/g/collect?v=2",
                "example.org",
                13, // Xhr
                ShieldLevel::Standard,
                true,
            ),
            ShieldDecision::Block
        );
        assert_eq!(
            evaluate_request(
                "https://analytics.tiktok.com/i18n/pixel/events.js",
                "shop.example",
                3,
                ShieldLevel::Standard,
                false,
            ),
            ShieldDecision::Block
        );
        // Strict-tier domain allowed in Standard, blocked in Strict.
        assert_eq!(
            evaluate_request(
                "https://us.i.posthog.com/e/",
                "example.dev",
                13,
                ShieldLevel::Standard,
                false,
            ),
            ShieldDecision::Allow
        );
        assert_eq!(
            evaluate_request(
                "https://us.i.posthog.com/e/",
                "example.dev",
                13,
                ShieldLevel::Strict,
                false,
            ),
            ShieldDecision::Block
        );
    }

    #[test]
    fn never_blocks_main_frame_first_party_loopback_or_internal() {
        // Main frame navigation to tracker domain itself is not blocked.
        assert_eq!(
            evaluate_request(
                "https://doubleclick.net/",
                "doubleclick.net",
                0, // MainFrame
                ShieldLevel::Strict,
                true,
            ),
            ShieldDecision::Allow
        );
        // First-party subdomain requests are never blocked by third-party rules.
        assert_eq!(
            evaluate_request(
                "https://metrics.github.com/collect",
                "github.com",
                13,
                ShieldLevel::Strict,
                false,
            ),
            ShieldDecision::Allow
        );
        // Same registrable site (sibling subdomains) is first-party.
        assert_eq!(
            evaluate_request(
                "https://api.example.co.uk/v1/data",
                "www.example.co.uk",
                13,
                ShieldLevel::Strict,
                false,
            ),
            ShieldDecision::Allow
        );
        // Distinct tenants on shared public suffixes are third-party.
        assert_eq!(
            evaluate_request(
                "https://tracker.evil.github.io/pixel.gif",
                "docs.good.github.io",
                4,
                ShieldLevel::Strict,
                false,
            ),
            ShieldDecision::Block
        );
        // Loopback and internal schemes are always safe.
        for safe in [
            "http://127.0.0.1:8080/analytics.js",
            "http://localhost:3000/gtag/js",
            "http://[::1]:9000/pixel.gif",
            "ass://settings",
            "chrome://ass-chrome/",
            "data:text/plain,hello",
        ] {
            assert_eq!(
                evaluate_request(safe, "example.com", 3, ShieldLevel::Strict, true),
                ShieldDecision::Allow,
                "must allow {safe}"
            );
        }
    }

    #[test]
    fn strips_tracking_params_when_enabled_and_respects_allowlist() {
        assert_eq!(
            evaluate_request(
                "https://example.com/post?id=7&utm_source=x&fbclid=99#top",
                "example.com",
                0,
                ShieldLevel::Standard,
                true,
            ),
            ShieldDecision::RewriteUrl("https://example.com/post?id=7#top".to_owned())
        );
        // Off still strips tracking when strip_tracking=true, unless site allowlisted.
        assert_eq!(
            evaluate_request(
                "https://example.com/post?utm_medium=mail",
                "example.com",
                0,
                ShieldLevel::Off,
                true,
            ),
            ShieldDecision::RewriteUrl("https://example.com/post".to_owned())
        );
        assert_eq!(
            evaluate_request_with_allowlist(
                "https://www.google-analytics.com/analytics.js",
                "trusted.example.com",
                3,
                ShieldLevel::Strict,
                true,
                &["*.example.com"],
            ),
            ShieldDecision::Allow
        );
        assert!(is_allowlisted("Sub.Example.COM.", &["*.example.com"]));
        assert!(!is_allowlisted("evilexample.com", &["*.example.com"]));
    }

    #[test]
    fn blocks_third_party_ping_and_tracker_paths() {
        assert_eq!(
            evaluate_request(
                "https://cdn.other.example/gtm.js?id=GTM-123",
                "news.example",
                3,
                ShieldLevel::Standard,
                false,
            ),
            ShieldDecision::Block
        );
        assert_eq!(
            evaluate_request(
                "https://other.example/log",
                "news.example",
                14, // Ping
                ShieldLevel::Standard,
                false,
            ),
            ShieldDecision::Block
        );
    }
}
