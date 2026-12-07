//! Zero-network, compiled EasyList / EasyPrivacy Ad & Tracker Shield engine for ass
//! (Chromium 158 + Rust).
//!
//! Evaluates HTTP(S) network requests in `O(label-count * log N)` time with zero
//! heap allocations using compile-time sorted EasyList + EasyPrivacy suffix tables,
//! exception rules (`@@||`), resource-type masks, and third-party path/ping rules
//! while guaranteeing that internal schemes, loopback addresses, first-party requests,
//! main-frame navigations, and user-allowlisted sites are never broken.

use std::borrow::Cow;

use crate::easylist_compiled::{
    COMPILED_DOMAIN_RULES, COMPILED_FILTER_COUNT, COMPILED_PATH_RULES, EXCEPTION_DOMAINS,
    FLAG_IMAGE, FLAG_PING, FLAG_SCRIPT, FLAG_STRICT, FLAG_SUBFRAME, FLAG_XHR, RESOURCE_MASK,
};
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

    const fn flag_bit(self) -> u16 {
        match self {
            Self::Script => FLAG_SCRIPT,
            Self::Image => FLAG_IMAGE,
            Self::XhrOrFetch => FLAG_XHR,
            Self::SubFrame => FLAG_SUBFRAME,
            Self::Ping => FLAG_PING,
            _ => 0,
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

/// Total number of compiled Shield rules (EasyList + EasyPrivacy domains, exceptions, paths,
/// and subdomain prefixes).
#[must_use]
pub const fn rule_count() -> usize {
    COMPILED_FILTER_COUNT + TRACKER_SUBDOMAIN_PREFIXES.len()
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

/// Evaluates an HTTP(S) request against the compiled EasyList/EasyPrivacy Shield engine and
/// optional tracking-parameter stripper.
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

    // 0. Check compiled EasyList exception domains (`@@||domain^`) first so essential infra stays safe.
    if is_exception_domain(req_host) {
        return false;
    }

    // 1. O(label-count * log N) domain suffix lookup in compiled sorted EasyList + EasyPrivacy table.
    if let Some(flags) = lookup_compiled_domain_flags(req_host) {
        if (flags & FLAG_STRICT) != 0 && level != ShieldLevel::Strict {
            return false;
        }
        let rmask = flags & RESOURCE_MASK;
        if rmask == 0 || (rmask & kind.flag_bit()) != 0 {
            return true;
        }
        // A resource-scoped domain rule (e.g. `||youtube.com^$ping`) only blocks matching resource types.
        return false;
    }

    // 2. Always block third-party <a ping> / navigator.sendBeacon, and CSP reports in Strict.
    if kind == ResourceKind::Ping {
        return true;
    }
    if level == ShieldLevel::Strict && kind == ResourceKind::CspReport {
        return true;
    }

    // 3. Dedicated third-party tracker subdomain prefixes (non-navigation subresources).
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

    // 4. Compiled EasyList/EasyPrivacy tracker path / pixel / beacon rules.
    let pq_lower: Cow<'_, str> = if path_and_query.bytes().any(|b| b.is_ascii_uppercase()) {
        Cow::Owned(path_and_query.to_ascii_lowercase())
    } else {
        Cow::Borrowed(path_and_query)
    };
    let pq_no_frag = pq_lower.split('#').next().unwrap_or(&pq_lower);

    for &(needle, flags) in COMPILED_PATH_RULES {
        if pq_no_frag.contains(needle)
            && (level == ShieldLevel::Strict || (flags & FLAG_STRICT) == 0)
        {
            return true;
        }
    }

    false
}

fn is_exception_domain(host: &str) -> bool {
    let mut candidate = host;
    loop {
        if EXCEPTION_DOMAINS.binary_search(&candidate).is_ok() {
            return true;
        }
        let Some(dot) = candidate.find('.') else {
            return false;
        };
        candidate = &candidate[dot + 1..];
        if candidate.is_empty() {
            return false;
        }
    }
}

fn lookup_compiled_domain_flags(host: &str) -> Option<u16> {
    let mut candidate = host;
    loop {
        if let Ok(idx) = COMPILED_DOMAIN_RULES.binary_search_by_key(&candidate, |&(d, _)| d) {
            return Some(COMPILED_DOMAIN_RULES[idx].1);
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
        assert!(rule_count() >= 1400, "rule_count={}", rule_count());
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
        // Compiled EasyList domain not previously listed in legacy 130-entry array.
        assert_eq!(
            evaluate_request(
                "https://ad.linksynergy.com/fs-bin/show?id=123",
                "news.example.com",
                4, // Image
                ShieldLevel::Standard,
                false,
            ),
            ShieldDecision::Block
        );
        // Exception domain (`@@||fonts.gstatic.com^`) stays allowed even on Strict.
        assert_eq!(
            evaluate_request(
                "https://fonts.gstatic.com/s/inter/v18/font.woff2",
                "news.example.com",
                5, // Font
                ShieldLevel::Strict,
                false,
            ),
            ShieldDecision::Allow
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
