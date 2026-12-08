//! Standalone browser agent core for ass (Chromium 158 + Rust).
//!
//! Provides:
//! - [`protocol`]: Full JSON-RPC 2.0 MCP state machine (`2024-11-05`..`2025-11-25`) for all 30 tools.
//! - [`snapshot`]: Accessibility tree outline builder and password/payment/file/picker/frame guards.
//! - [`audit`]: Crash-safe `0600` append-only JSONL audit logger with control-char sanitization.
//! - [`server`]: Multi-connection `0600` Unix domain socket MCP server compatible with `ass_mcp`.
//! - [`PermissionScope`]: Scoped access control (`ThisTab`, `LocalhostOnly`, `FullSession`).
//! - [`BrowserBackend`] & [`AgentController`]: Engine-agnostic tab/DOM/DevTools interface + human takeover/stop.

pub mod audit;
pub mod ffi;
pub mod protocol;
pub mod replay;
pub mod server;
pub mod snapshot;

use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::{HashMap, HashSet};
use std::net::{Ipv4Addr, Ipv6Addr};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

pub use protocol::validate_web_url;

/// Maximum characters returned per `tab_read` / `tab_snapshot` call (long-context ready).
pub const MAX_TEXT_CHARS: usize = protocol::MAX_TEXT_CHARS;
pub const DEFAULT_READ_CHARS: usize = protocol::READ_CHARS;
pub const MAX_TABS_PER_AGENT: usize = protocol::MAX_TABS;
pub const DEFAULT_DEVTOOLS_LIMIT: usize = protocol::DEFAULT_DEVTOOLS_LIMIT;
pub const MAX_DEVTOOLS_LIMIT: usize = protocol::MAX_DEVTOOLS_LIMIT;

/// Scoped permission tier assigned to an approved MCP agent connection.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum PermissionScope {
    /// Restricts the agent to a single tab ID (blocks `tab_open` and all other tabs).
    ThisTab(u64),
    /// Restricts navigation and DOM/DevTools actions strictly to loopback origins
    /// (`127.0.0.1`, `localhost`, `[::1]`).
    LocalhostOnly,
    /// Allows multi-tab workflows across regular `http://` and `https://` sites.
    #[default]
    FullSession,
}

/// Returns `true` strictly for `http://` or `https://` URLs targeting loopback origins
/// (`127.0.0.1`, `localhost`, `[::1]`) with no embedded credentials.
#[must_use]
pub fn is_loopback_url(raw: &str) -> bool {
    let Ok(parsed) = protocol::parse_web_url(raw) else {
        return false;
    };
    match parsed.host {
        protocol::WebHost::Domain(domain) => domain == "localhost",
        protocol::WebHost::Ipv4(ip) => ip == Ipv4Addr::LOCALHOST,
        protocol::WebHost::Ipv6(ip) => ip == Ipv6Addr::LOCALHOST,
    }
}

fn de_u64_lenient<'de, D>(deserializer: D) -> Result<u64, D::Error>
where
    D: serde::Deserializer<'de>,
{
    let val = Value::deserialize(deserializer)?;
    if let Some(u) = val.as_u64() {
        return Ok(u);
    }
    if let Some(f) = val.as_f64()
        && f.is_finite()
        && f >= 0.0
        && f <= (u64::MAX as f64)
    {
        return Ok(f as u64);
    }
    Err(serde::de::Error::custom("expected non-negative integer"))
}

/// Raw console entry supplied by a [`BrowserBackend`] before redaction and capping.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ConsoleEntry {
    pub level: String,
    pub message: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub line: Option<u32>,
    #[serde(default, deserialize_with = "de_u64_lenient")]
    pub timestamp_ms: u64,
}

/// Secret-safe, length-capped console entry returned by `tab_console`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SanitizedConsoleEntry {
    pub level: String,
    pub message: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub line: Option<u32>,
    pub timestamp_ms: u64,
}

/// Raw HTTP request/response metadata supplied by a [`BrowserBackend`].
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct NetworkEntry {
    pub method: String,
    pub url: String,
    pub status: u16,
    #[serde(default, deserialize_with = "de_u64_lenient")]
    pub duration_ms: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub resource_type: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub headers: Vec<(String, String)>,
}

/// Secret-safe HTTP metadata returned by `tab_network`.
///
/// Strictly strips `Authorization`, `Cookie`, `Set-Cookie`, non-allowlisted headers,
/// embedded URL credentials, and sensitive query parameters.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SanitizedNetworkEntry {
    pub method: String,
    pub status: u16,
    pub host: String,
    pub path: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub query: Option<String>,
    pub duration_ms: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub resource_type: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub headers: Vec<(String, String)>,
}

const SAFE_NETWORK_HEADERS: &[&str] = &[
    "accept",
    "cache-control",
    "content-encoding",
    "content-length",
    "content-type",
    "etag",
    "vary",
    "x-request-id",
];

const MAX_REDACT_DEPTH: u8 = 2;
const MAX_RAW_CONSOLE_SCAN_BYTES: usize = protocol::MAX_CONSOLE_MESSAGE_CHARS * 4;
const MAX_RAW_URL_SCAN_BYTES: usize = protocol::MAX_ADDRESS_BYTES;

fn truncate_bytes(s: &str, max_bytes: usize) -> &str {
    if s.len() <= max_bytes {
        return s;
    }
    let mut end = max_bytes;
    while end > 0 && !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

fn normalize_key_name(key: &str) -> String {
    key.bytes()
        .filter(|&b| b != b'_' && b != b'-')
        .map(|b| b.to_ascii_lowercase() as char)
        .collect()
}

fn is_sensitive_query_key(key: &str) -> bool {
    let lower = key.trim().to_ascii_lowercase();
    if lower.is_empty() {
        return false;
    }
    let normalized = normalize_key_name(&lower);
    const EXACT: &[&str] = &[
        "key",
        "pwd",
        "sid",
        "sig",
        "code",
        "xamzsignature",
        "xamzsecuritytoken",
        "xamzcredential",
        "xgoogsignature",
        "xgoogcredential",
    ];
    if EXACT.iter().any(|&k| k == normalized) {
        return true;
    }
    const SUBSTRINGS: &[&str] = &[
        "token",
        "secret",
        "password",
        "passwd",
        "auth",
        "apikey",
        "session",
        "cookie",
        "jwt",
        "bearer",
        "credential",
        "signature",
        "privatekey",
        "csrf",
        "xsrf",
    ];
    SUBSTRINGS.iter().any(|&needle| normalized.contains(needle))
}

fn starts_with_web_or_ws_scheme(s: &str) -> Option<&'static str> {
    const SCHEMES: &[&str] = &["https://", "http://", "wss://", "ws://"];
    for &scheme in SCHEMES {
        if s.len() >= scheme.len()
            && s.is_char_boundary(scheme.len())
            && s[..scheme.len()].eq_ignore_ascii_case(scheme)
        {
            return Some(scheme);
        }
    }
    None
}

fn strip_url_non_recursive(raw: &str) -> String {
    let trimmed = truncate_bytes(raw.trim(), MAX_RAW_URL_SCAN_BYTES);
    let Some((scheme, rest)) = trimmed.split_once("://") else {
        return "[redacted]".to_owned();
    };
    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    let suffix = &rest[authority_end..];
    let host_port = authority.rsplit_once('@').map_or(authority, |(_, hp)| hp);
    let host = cap_chars(&audit::sanitize(&host_port.to_ascii_lowercase()), 255);
    let without_frag = suffix.split_once('#').map_or(suffix, |(before, _)| before);
    let (raw_path, raw_query) = without_frag
        .split_once('?')
        .map_or((without_frag, None), |(p, q)| (p, Some(q)));
    let path_str = if raw_path.is_empty() { "/" } else { raw_path };
    let path = redact_url_path(path_str);
    let scheme_lower = scheme.to_ascii_lowercase();
    if raw_query.is_some() {
        format!("{scheme_lower}://{host}{path}?[redacted]")
    } else {
        format!("{scheme_lower}://{host}{path}")
    }
}

fn redact_url_path(raw_path: &str) -> String {
    let cleaned = audit::sanitize(raw_path);
    let mut out = String::with_capacity(cleaned.len());
    for (idx, seg) in cleaned.split('/').enumerate() {
        if idx > 0 {
            out.push('/');
        }
        if !seg.is_empty() && match_standalone_secret_token(seg) == Some(seg.len()) {
            out.push_str("[redacted]");
        } else {
            out.push_str(seg);
        }
    }
    cap_chars(&out, protocol::MAX_NETWORK_PATH_CHARS)
}

fn cap_chars(text: &str, max: usize) -> String {
    let mut chars = text.chars();
    let kept: String = chars.by_ref().take(max).collect();
    if chars.next().is_some() {
        format!("{kept}…")
    } else {
        kept
    }
}

fn percent_decode_form(raw: &str) -> String {
    let bytes = raw.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        match bytes[i] {
            b'+' => {
                out.push(b' ');
                i += 1;
            }
            b'%' if i + 2 < bytes.len() => {
                if let (Some(hi), Some(lo)) = (
                    (bytes[i + 1] as char).to_digit(16),
                    (bytes[i + 2] as char).to_digit(16),
                ) {
                    out.push(((hi << 4) | lo) as u8);
                    i += 3;
                } else {
                    out.push(b'%');
                    i += 1;
                }
            }
            b => {
                out.push(b);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Parses a URL into `(host, path, sanitized_query)` while stripping embedded credentials
/// and sensitive query parameters.
#[must_use]
pub fn sanitize_network_url(raw: &str) -> (String, String, Option<String>) {
    sanitize_network_url_inner(raw, 0)
}

fn sanitize_network_url_inner(raw: &str, depth: u8) -> (String, String, Option<String>) {
    let raw = truncate_bytes(raw, MAX_RAW_URL_SCAN_BYTES);
    let Some((scheme, rest)) = raw.split_once("://") else {
        return (String::new(), "<invalid-url>".to_owned(), None);
    };
    if scheme.is_empty()
        || !scheme.as_bytes()[0].is_ascii_alphabetic()
        || !scheme
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'+' | b'-' | b'.'))
    {
        return (String::new(), "<invalid-url>".to_owned(), None);
    }

    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    let suffix = &rest[authority_end..];
    // Strip any embedded `user:pass@` before exposing the host.
    let host_port = authority.rsplit_once('@').map_or(authority, |(_, hp)| hp);
    let host_normalized = if host_port.starts_with('[') {
        host_port.to_ascii_lowercase()
    } else {
        match host_port.split_once(':') {
            Some((h, p)) => {
                let default_port = if scheme.eq_ignore_ascii_case("http")
                    || scheme.eq_ignore_ascii_case("ws")
                {
                    Some("80")
                } else if scheme.eq_ignore_ascii_case("https") || scheme.eq_ignore_ascii_case("wss")
                {
                    Some("443")
                } else {
                    None
                };
                let hl = h.to_ascii_lowercase();
                if default_port == Some(p) {
                    hl
                } else {
                    format!("{hl}:{p}")
                }
            }
            None => host_port.to_ascii_lowercase(),
        }
    };
    let host = cap_chars(&audit::sanitize(&host_normalized), 255);

    let without_frag = suffix.split_once('#').map_or(suffix, |(before, _)| before);
    let (raw_path, raw_query) = without_frag
        .split_once('?')
        .map_or((without_frag, None), |(p, q)| (p, Some(q)));
    let path_str = if raw_path.is_empty() { "/" } else { raw_path };
    let path = redact_url_path(path_str);

    let mut kept_pairs = Vec::new();
    let mut kept_len = 0usize;
    if let Some(q) = raw_query {
        let next_depth = depth.saturating_add(1);
        for pair in q.split('&') {
            if pair.is_empty() {
                continue;
            }
            let (raw_k, raw_v) = pair.split_once('=').unwrap_or((pair, ""));
            let k = percent_decode_form(raw_k);
            if is_sensitive_query_key(&k) {
                continue;
            }
            let v = percent_decode_form(raw_v);
            let k_clean = audit::sanitize(&k);
            let v_clean = redact_console_message_inner(&v, next_depth);
            let formatted = if v_clean.is_empty() {
                k_clean
            } else {
                format!("{k_clean}={v_clean}")
            };
            kept_len = kept_len.saturating_add(formatted.len() + 1);
            kept_pairs.push(formatted);
            if kept_len > 1024 {
                break;
            }
        }
    }

    let query = if kept_pairs.is_empty() {
        None
    } else {
        Some(cap_chars(&kept_pairs.join("&"), 512))
    };

    (host, path, query)
}

fn sanitize_source_url(raw: &str) -> String {
    sanitize_source_url_inner(raw, 0)
}

fn sanitize_source_url_inner(raw: &str, depth: u8) -> String {
    let trimmed = truncate_bytes(raw.trim(), MAX_RAW_URL_SCAN_BYTES);
    if let Some(scheme_sep) = starts_with_web_or_ws_scheme(trimmed) {
        if depth >= MAX_REDACT_DEPTH {
            return strip_url_non_recursive(trimmed);
        }
        let (host, path, query) = sanitize_network_url_inner(trimmed, depth);
        let scheme = scheme_sep.trim_end_matches("://");
        let base = format!("{scheme}://{host}{path}");
        match query {
            Some(q) => format!("{base}?{q}"),
            None => base,
        }
    } else {
        cap_chars(
            &redact_console_message_inner(trimmed, depth.saturating_add(1)),
            256,
        )
    }
}

/// Sanitizes and redacts likely credentials, headers (`Authorization`, `Cookie`),
/// key=value secrets, and token prefixes from console messages.
#[must_use]
pub fn redact_console_message(raw: &str) -> String {
    redact_console_message_inner(raw, 0)
}

fn is_ident_char(c: char) -> bool {
    c.is_ascii_alphanumeric() || c == '_' || c == '-'
}

fn find_closing_quote(tail: &str, quote: char) -> usize {
    let mut escaped = false;
    for (idx, ch) in tail.char_indices() {
        if escaped {
            escaped = false;
            continue;
        }
        if ch == '\\' {
            escaped = true;
            continue;
        }
        if ch == quote {
            return idx;
        }
    }
    tail.len()
}

fn redact_console_message_inner(raw: &str, depth: u8) -> String {
    let bounded = truncate_bytes(raw, MAX_RAW_CONSOLE_SCAN_BYTES);
    let sanitized = audit::sanitize(bounded);
    let mut out = String::with_capacity(sanitized.len());
    let mut rest = sanitized.as_str();
    let mut at_boundary = true;

    while !rest.is_empty() {
        // 1. Embedded URLs (case-insensitive http/https/ws/wss): strip creds & secret queries.
        if starts_with_web_or_ws_scheme(rest).is_some() {
            let end = rest
                .find(|c: char| c.is_whitespace() || matches!(c, '"' | '\'' | ')' | ']' | '>'))
                .unwrap_or(rest.len());
            let url_slice = &rest[..end];
            if depth < MAX_REDACT_DEPTH {
                out.push_str(&sanitize_source_url_inner(url_slice, depth + 1));
            } else {
                out.push_str(&strip_url_non_recursive(url_slice));
            }
            rest = &rest[end..];
            at_boundary = true;
            continue;
        }

        // 2. Authorization / Cookie / X-Api-Key header patterns (unquoted or JSON-quoted).
        if let Some((prefix_len, value_end)) = match_header_secret(rest, at_boundary) {
            out.push_str(&rest[..prefix_len]);
            out.push_str("[redacted]");
            rest = &rest[value_end..];
            at_boundary = true;
            continue;
        }

        // 3. Bearer / Basic auth tokens (single or multiple spaces).
        if at_boundary && let Some((scheme_len, token_end)) = match_auth_scheme_token(rest) {
            out.push_str(&rest[..scheme_len]);
            out.push_str("[redacted]");
            rest = &rest[token_end..];
            at_boundary = true;
            continue;
        }

        // 4. Key/value secret assignments (`token=...`, `"accessToken": "..."`, `"api-key": "..."`).
        if let Some((prefix_len, value_end)) = match_kv_secret(rest, at_boundary) {
            out.push_str(&rest[..prefix_len]);
            out.push_str("[redacted]");
            rest = &rest[value_end..];
            at_boundary = true;
            continue;
        }

        // 5. Well-known standalone secret token prefixes & 3-part JWTs.
        if at_boundary && let Some(token_len) = match_standalone_secret_token(rest) {
            out.push_str("[redacted]");
            rest = &rest[token_len..];
            at_boundary = true;
            continue;
        }

        let ch = rest.chars().next().unwrap();
        out.push(ch);
        rest = &rest[ch.len_utf8()..];
        at_boundary = !is_ident_char(ch);
    }

    cap_chars(&out, protocol::MAX_CONSOLE_MESSAGE_CHARS)
}

fn match_header_secret(s: &str, at_boundary: bool) -> Option<(usize, usize)> {
    const HEADERS: &[&str] = &[
        "proxy-authorization",
        "authorization",
        "set-cookie",
        "cookie",
        "x-api-key",
        "x-auth-token",
    ];
    let (quote, after_open) = if let Some(stripped) = s.strip_prefix('"') {
        (Some('"'), stripped)
    } else if let Some(stripped) = s.strip_prefix('\'') {
        (Some('\''), stripped)
    } else {
        if !at_boundary {
            return None;
        }
        (None, s)
    };
    let key_len = after_open
        .bytes()
        .take(32)
        .take_while(|b| b.is_ascii_alphanumeric() || *b == b'-' || *b == b'_')
        .count();
    if key_len == 0 {
        return None;
    }
    let candidate = after_open[..key_len].to_ascii_lowercase();
    if !HEADERS.contains(&candidate.as_str()) {
        return None;
    }
    let mut idx = usize::from(quote.is_some()) + key_len;
    if let Some(q) = quote {
        if !s[idx..].starts_with(q) {
            return None;
        }
        idx += 1;
    }
    while s[idx..].starts_with(' ') || s[idx..].starts_with('\t') {
        idx += 1;
    }
    if !s[idx..].starts_with(':') {
        return None;
    }
    idx += 1;
    while s[idx..].starts_with(' ') || s[idx..].starts_with('\t') {
        idx += 1;
    }
    if let Some(first) = s[idx..].chars().next()
        && (first == '"' || first == '\'')
    {
        idx += 1;
        let tail = &s[idx..];
        let val_len = find_closing_quote(tail, first);
        if val_len > 0 && &tail[..val_len] != "[redacted]" {
            return Some((idx, idx + val_len));
        }
        return None;
    }
    let tail = &s[idx..];
    // Never prematurely stop at `,` inside header values (e.g. Set-Cookie Expires dates
    // or Authorization: Digest comma-delimited parameters).
    let val_len = tail.find(['\n', '\r', '}', ']']).unwrap_or(tail.len());
    if val_len > 0 && &tail[..val_len] != "[redacted]" {
        return Some((idx, idx + val_len));
    }
    None
}

fn match_auth_scheme_token(s: &str) -> Option<(usize, usize)> {
    let lower: String = s.chars().take(8).collect::<String>().to_ascii_lowercase();
    let mut scheme_len = if lower.starts_with("bearer ") || lower.starts_with("bearer\t") {
        7
    } else if lower.starts_with("basic ") || lower.starts_with("basic\t") {
        6
    } else {
        return None;
    };
    while s[scheme_len..].starts_with(' ') || s[scheme_len..].starts_with('\t') {
        scheme_len += 1;
    }
    let tail = &s[scheme_len..];
    let tok_len = tail
        .find(|c: char| c.is_whitespace() || matches!(c, '"' | '\'' | ',' | ';' | '}' | ')'))
        .unwrap_or(tail.len());
    (tok_len > 0 && &tail[..tok_len] != "[redacted]").then_some((scheme_len, scheme_len + tok_len))
}

fn is_sensitive_kv_key(normalized: &str) -> bool {
    const EXACT: &[&str] = &[
        "accesstoken",
        "refreshtoken",
        "idtoken",
        "authtoken",
        "xauthtoken",
        "clientsecret",
        "privatekey",
        "sessionid",
        "password",
        "passwd",
        "pwd",
        "apikey",
        "xapikey",
        "secret",
        "token",
        "cookie",
        "setcookie",
        "authorization",
        "proxyauthorization",
        "sid",
    ];
    if EXACT.contains(&normalized) {
        return true;
    }
    const SUFFIXES: &[&str] = &["token", "secret", "password", "apikey", "privatekey"];
    SUFFIXES.iter().any(|&suf| normalized.ends_with(suf))
}

fn match_kv_secret(s: &str, at_boundary: bool) -> Option<(usize, usize)> {
    let (quote, after_open) = if let Some(stripped) = s.strip_prefix('"') {
        (Some('"'), stripped)
    } else if let Some(stripped) = s.strip_prefix('\'') {
        (Some('\''), stripped)
    } else {
        if !at_boundary {
            return None;
        }
        (None, s)
    };
    let key_len = after_open
        .bytes()
        .take(40)
        .take_while(|b| b.is_ascii_alphanumeric() || *b == b'_' || *b == b'-')
        .count();
    if key_len == 0 {
        return None;
    }
    let normalized = normalize_key_name(&after_open[..key_len]);
    if !is_sensitive_kv_key(&normalized) {
        return None;
    }
    let mut idx = usize::from(quote.is_some()) + key_len;
    if let Some(q) = quote {
        if !s[idx..].starts_with(q) {
            return None;
        }
        idx += 1;
    }
    while s[idx..].starts_with(' ') || s[idx..].starts_with('\t') {
        idx += 1;
    }
    let sep = s[idx..].chars().next()?;
    if sep != '=' && sep != ':' {
        return None;
    }
    idx += 1;
    while s[idx..].starts_with(' ') || s[idx..].starts_with('\t') {
        idx += 1;
    }
    if let Some(first) = s[idx..].chars().next()
        && (first == '"' || first == '\'')
    {
        idx += 1;
        let tail = &s[idx..];
        let val_len = find_closing_quote(tail, first);
        if val_len > 0 && &tail[..val_len] != "[redacted]" {
            return Some((idx, idx + val_len));
        }
        return None;
    }
    let tail = &s[idx..];
    let val_len = tail
        .find(|c: char| {
            c.is_whitespace() || matches!(c, '&' | ';' | ',' | '}' | ']' | ')' | '"' | '\'')
        })
        .unwrap_or(tail.len());
    if val_len > 0 && &tail[..val_len] != "[redacted]" {
        return Some((idx, idx + val_len));
    }
    None
}

fn match_standalone_secret_token(s: &str) -> Option<usize> {
    const PREFIXES: &[&str] = &[
        "github_pat_",
        "ghp_",
        "gho_",
        "xoxb-",
        "xoxp-",
        "AKIA",
        "AIza",
        "sk-",
    ];
    let tok_len = s
        .find(|c: char| c.is_whitespace() || matches!(c, '"' | '\'' | ',' | ';' | '}' | ')' | '&'))
        .unwrap_or(s.len());
    let tok = &s[..tok_len];
    if PREFIXES
        .iter()
        .any(|&p| tok.starts_with(p) && tok.len() >= p.len() + 8)
    {
        return Some(tok_len);
    }
    // Detect 3-segment JWT (`eyJ... . ... . ...`).
    if tok.starts_with("eyJ") && tok.len() >= 24 && tok.split('.').count() == 3 {
        return Some(tok_len);
    }
    None
}

fn normalize_console_level(raw: &str) -> String {
    match raw.trim().to_ascii_lowercase().as_str() {
        "warning" | "warn" => "warn".to_owned(),
        "error" | "err" => "error".to_owned(),
        "info" => "info".to_owned(),
        "debug" | "verbose" => "debug".to_owned(),
        _ => "log".to_owned(),
    }
}

/// Filters, caps, and secret-redacts console entries (keeping the most recent `limit` matches).
#[must_use]
pub fn sanitize_console_entries(
    entries: &[ConsoleEntry],
    level_filter: Option<&str>,
    limit: usize,
) -> (Vec<SanitizedConsoleEntry>, usize, bool) {
    let capped_limit = limit.clamp(1, MAX_DEVTOOLS_LIMIT);
    let filtered: Vec<&ConsoleEntry> = entries
        .iter()
        .filter(|e| level_filter.is_none_or(|want| normalize_console_level(&e.level) == want))
        .collect();
    let total = filtered.len();
    let truncated = total > capped_limit;
    let start = total.saturating_sub(capped_limit);
    let sanitized = filtered[start..]
        .iter()
        .map(|e| SanitizedConsoleEntry {
            level: normalize_console_level(&e.level),
            message: redact_console_message(&e.message),
            source: e
                .source
                .as_deref()
                .map(sanitize_source_url)
                .filter(|s| !s.is_empty()),
            line: e.line,
            timestamp_ms: e.timestamp_ms,
        })
        .collect();
    (sanitized, total, truncated)
}

/// Filters, caps, and secret-strips HTTP network entries (keeping the most recent `limit` matches).
#[must_use]
pub fn sanitize_network_entries(
    entries: &[NetworkEntry],
    limit: usize,
    failed_only: bool,
) -> (Vec<SanitizedNetworkEntry>, usize, bool) {
    let capped_limit = limit.clamp(1, MAX_DEVTOOLS_LIMIT);
    let filtered: Vec<&NetworkEntry> = entries
        .iter()
        .filter(|e| !failed_only || e.status == 0 || e.status >= 400)
        .collect();
    let total = filtered.len();
    let truncated = total > capped_limit;
    let start = total.saturating_sub(capped_limit);
    let sanitized = filtered[start..]
        .iter()
        .map(|e| {
            let (host, path, query) = sanitize_network_url(&e.url);
            let method = cap_chars(&audit::sanitize(&e.method).to_ascii_uppercase(), 16);
            let resource_type = e
                .resource_type
                .as_deref()
                .map(|r| cap_chars(&audit::sanitize(r), 32))
                .filter(|s| !s.is_empty());
            let headers = e
                .headers
                .iter()
                .filter_map(|(k, v)| {
                    let key_lower = k.trim().to_ascii_lowercase();
                    if SAFE_NETWORK_HEADERS.contains(&key_lower.as_str()) {
                        let clean_val = cap_chars(&redact_console_message(v), 200);
                        Some((key_lower, clean_val))
                    } else {
                        None
                    }
                })
                .collect();
            SanitizedNetworkEntry {
                method,
                status: e.status,
                host,
                path,
                query,
                duration_ms: e.duration_ms,
                resource_type,
                headers,
            }
        })
        .collect();
    (sanitized, total, truncated)
}

/// Snapshot of one browser tab visible to an agent connection.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TabInfo {
    pub id: u32,
    pub address: String,
    pub title: String,
    pub loading: bool,
    pub seen_on_screen: bool,
}

/// Result of `BrowserBackend::wait_settled`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WaitOutcome {
    pub loading: bool,
}

/// Metadata for a single ref from `tab_snapshot` used for input validation and audit logging.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct SnapshotElement {
    pub role: String,
    pub name: String,
    pub field: snapshot::Field,
    pub disabled: bool,
    pub takes_text: bool,
}

/// Accessibility outline and element refs captured by `BrowserBackend::snapshot`.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SnapshotData {
    pub address: String,
    pub title: String,
    pub text: String,
    pub elements: HashMap<i32, SnapshotElement>,
}

impl SnapshotData {
    /// Builds `SnapshotData` from a DevTools accessibility tree and field kind map.
    ///
    /// Fails closed: embedded frame roles map to [`snapshot::Field::Frame`], native picker
    /// roles map to at least [`snapshot::Field::Picker`], and any control requiring DOM
    /// classification (form fields, editable nodes, buttons/file inputs, pickers) that is
    /// absent from `kinds` maps to [`snapshot::Field::Unclassified`] rather than `Plain`.
    pub fn from_tree(
        address: impl Into<String>,
        title: impl Into<String>,
        tree: &snapshot::Tree,
        kinds: &HashMap<i32, snapshot::Field>,
    ) -> Self {
        let out = snapshot::outline(tree, kinds);
        let mut elements = HashMap::with_capacity(out.refs.len());
        for (id, elem) in out.refs {
            let node = tree.of(id);
            let field = match node {
                Some(n) if snapshot::is_frame_role(n.role()) => snapshot::Field::Frame,
                Some(n) if snapshot::is_picker_role(n.role()) => match kinds.get(&id).copied() {
                    Some(
                        kind @ (snapshot::Field::File
                        | snapshot::Field::Frame
                        | snapshot::Field::Password
                        | snapshot::Field::Payment),
                    ) => kind,
                    _ => snapshot::Field::Picker,
                },
                Some(n) if snapshot::needs_classification(n) => kinds
                    .get(&id)
                    .copied()
                    .unwrap_or(snapshot::Field::Unclassified),
                Some(_) => kinds.get(&id).copied().unwrap_or(snapshot::Field::Plain),
                None => kinds
                    .get(&id)
                    .copied()
                    .unwrap_or(snapshot::Field::Unclassified),
            };
            elements.insert(
                id,
                SnapshotElement {
                    role: elem.role,
                    name: elem.name,
                    field,
                    disabled: node.is_some_and(snapshot::disabled),
                    takes_text: node.is_some_and(snapshot::takes_text),
                },
            );
        }
        Self {
            address: address.into(),
            title: title.into(),
            text: out.text,
            elements,
        }
    }
}

/// Element summary returned by click/type actions for audit logging.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ActionElement {
    pub role: String,
    pub name: String,
}

/// Result of `BrowserBackend::click`.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClickOutcome {
    pub loading: bool,
    pub refused_new_tab: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub element: Option<ActionElement>,
}

/// Result of `BrowserBackend::type_text`.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TypeOutcome {
    pub loading: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub element: Option<ActionElement>,
}

/// Engine-agnostic browser backend implemented by Chromium 158 via C ABI FFI (or a mock in tests).
pub trait BrowserBackend {
    fn open_tab(&mut self, agent_id: u64, url: &str) -> Result<u32, String>;
    fn navigate(&mut self, agent_id: u64, tab_id: u32, url: &str) -> Result<(), String>;
    fn wait_settled(
        &mut self,
        agent_id: u64,
        tab_id: u32,
        seconds: f64,
    ) -> Result<WaitOutcome, String>;
    fn list_tabs(&self, agent_id: u64) -> Vec<TabInfo>;
    fn close_tab(&mut self, agent_id: u64, tab_id: u32) -> Result<(), String>;
    fn read_text(&mut self, agent_id: u64, tab_id: u32) -> Result<String, String>;
    fn snapshot(&mut self, agent_id: u64, tab_id: u32) -> Result<SnapshotData, String>;
    fn capture_screenshot_jpeg(
        &mut self,
        agent_id: u64,
        tab_id: u32,
        quality: u8,
    ) -> Result<String, String>;
    fn click(
        &mut self,
        agent_id: u64,
        tab_id: u32,
        element_ref: i32,
    ) -> Result<ClickOutcome, String>;
    fn type_text(
        &mut self,
        agent_id: u64,
        tab_id: u32,
        element_ref: i32,
        text: &str,
        submit: bool,
    ) -> Result<TypeOutcome, String>;

    fn read_console(&mut self, _agent_id: u64, _tab_id: u32) -> Result<Vec<ConsoleEntry>, String> {
        Ok(Vec::new())
    }

    fn read_network(&mut self, _agent_id: u64, _tab_id: u32) -> Result<Vec<NetworkEntry>, String> {
        Ok(Vec::new())
    }

    fn scroll(
        &mut self,
        _agent_id: u64,
        _tab_id: u32,
        _direction: &str,
        _amount: i32,
        _element_ref: Option<i32>,
    ) -> Result<(), String> {
        Ok(())
    }

    fn press_key(&mut self, _agent_id: u64, _tab_id: u32, _key: &str) -> Result<(), String> {
        Ok(())
    }
}

/// Tracks active agent connections, scoped permissions, human takeover of agent tabs,
/// and instant stop.
#[derive(Default, Debug)]
pub struct AgentController {
    global_enabled: bool,
    approved_agents: HashMap<u64, PermissionScope>,
    /// Tabs the human clicked "Take over" on — agent loses all access immediately.
    taken_over_tabs: HashSet<u32>,
    /// Recent human-readable action log per agent for live sidebar visibility.
    activity: HashMap<u64, Vec<String>>,
}

impl AgentController {
    pub fn set_enabled(&mut self, on: bool) {
        self.global_enabled = on;
        if !on {
            self.approved_agents.clear();
        }
    }

    pub fn is_enabled(&self) -> bool {
        self.global_enabled
    }

    /// Approves an agent with [`PermissionScope::FullSession`] (backwards-compatible default).
    pub fn approve(&mut self, agent_id: u64) -> bool {
        self.approve_with_scope(agent_id, PermissionScope::FullSession)
    }

    /// Approves an agent with an explicit [`PermissionScope`].
    pub fn approve_with_scope(&mut self, agent_id: u64, scope: PermissionScope) -> bool {
        if !self.global_enabled {
            return false;
        }
        self.approved_agents.insert(agent_id, scope);
        true
    }

    /// Updates the [`PermissionScope`] for an already-approved agent.
    pub fn set_scope(&mut self, agent_id: u64, scope: PermissionScope) -> bool {
        if !self.global_enabled || !self.approved_agents.contains_key(&agent_id) {
            return false;
        }
        self.approved_agents.insert(agent_id, scope);
        true
    }

    /// Returns the active [`PermissionScope`] for an approved agent.
    pub fn scope(&self, agent_id: u64) -> Option<PermissionScope> {
        if !self.global_enabled {
            return None;
        }
        self.approved_agents.get(&agent_id).copied()
    }

    pub fn is_approved(&self, agent_id: u64) -> bool {
        self.global_enabled && self.approved_agents.contains_key(&agent_id)
    }

    pub fn approved_ids(&self) -> Vec<u64> {
        self.approved_agents.keys().copied().collect()
    }

    /// Instant "Stop agent" button: revokes approval so all further calls fail immediately.
    pub fn stop_agent(&mut self, agent_id: u64) {
        self.approved_agents.remove(&agent_id);
        self.record(agent_id, "stopped by user");
    }

    /// Instant "Take over tab" button: transfers tab ownership permanently to the human.
    pub fn take_over_tab(&mut self, tab_id: u32) {
        self.taken_over_tabs.insert(tab_id);
    }

    pub fn is_taken_over(&self, tab_id: u32) -> bool {
        self.taken_over_tabs.contains(&tab_id)
    }

    pub fn check_access(&self, agent_id: u64, tab_id: Option<u32>) -> Result<(), &'static str> {
        let Some(&scope) = self
            .global_enabled
            .then(|| self.approved_agents.get(&agent_id))
            .flatten()
        else {
            return Err(protocol::NOT_ALLOWED);
        };
        if let Some(id) = tab_id {
            if self.taken_over_tabs.contains(&id) {
                return Err(protocol::TAKEN_OVER);
            }
            if let PermissionScope::ThisTab(allowed) = scope
                && u64::from(id) != allowed
            {
                return Err(protocol::SCOPE_DENIED);
            }
        }
        Ok(())
    }

    /// Enforces global opt-in, human takeover, and [`PermissionScope`] before any navigation
    /// or DOM/DevTools action.
    pub fn check_scope(
        &self,
        agent_id: u64,
        tab_id: Option<u32>,
        target_url: Option<&str>,
        is_open_tab: bool,
    ) -> Result<(), &'static str> {
        self.check_access(agent_id, tab_id)?;
        let Some(scope) = self.scope(agent_id) else {
            return Err(protocol::NOT_ALLOWED);
        };
        match scope {
            PermissionScope::ThisTab(allowed) => {
                if is_open_tab {
                    return Err(protocol::SCOPE_DENIED);
                }
                if let Some(id) = tab_id
                    && u64::from(id) != allowed
                {
                    return Err(protocol::SCOPE_DENIED);
                }
            }
            PermissionScope::LocalhostOnly => {
                if (tab_id.is_some() || is_open_tab)
                    && target_url.is_none_or(|url| !is_loopback_url(url))
                {
                    return Err(protocol::SCOPE_DENIED);
                }
                if let Some(url) = target_url
                    && !is_loopback_url(url)
                {
                    return Err(protocol::SCOPE_DENIED);
                }
            }
            PermissionScope::FullSession => {}
        }
        Ok(())
    }

    /// Returns whether `tab` should be visible to `agent_id` in `tab_list`.
    pub fn tab_visible(&self, agent_id: u64, tab: &TabInfo) -> bool {
        if self.taken_over_tabs.contains(&tab.id) {
            return false;
        }
        match self.scope(agent_id) {
            Some(PermissionScope::ThisTab(allowed)) => u64::from(tab.id) == allowed,
            Some(PermissionScope::LocalhostOnly) => is_loopback_url(&tab.address),
            Some(PermissionScope::FullSession) => true,
            None => false,
        }
    }

    pub fn record(&mut self, agent_id: u64, action: impl Into<String>) {
        let log = self.activity.entry(agent_id).or_default();
        if log.len() >= 100 {
            log.remove(0);
        }
        log.push(action.into());
    }

    pub fn recent_activity(&self, agent_id: u64) -> &[String] {
        self.activity.get(&agent_id).map_or(&[], Vec::as_slice)
    }
}

/// Result produced by executing a validated MCP tool call.
#[derive(Debug, Clone, PartialEq)]
pub enum ToolReply {
    Text(Value),
    Image {
        data: String,
        mime: &'static str,
        meta: Value,
    },
}

/// Stateful runtime tying together [`AgentController`], [`BrowserBackend`], snapshot cache,
/// and optional [`audit::AuditLogger`].
///
/// The [`BrowserBackend`] is stored behind its own `Arc<Mutex<B>>` so blocking backend calls
/// (such as `tab_wait`, `tab_read`, `tab_snapshot`, or `tab_screenshot`) never hold the outer
/// `AgentRuntime` lock used by host revocation controls (`stop_agent`, `take_over_tab`,
/// `set_scope`, `set_enabled`).
pub struct AgentRuntime<B: BrowserBackend> {
    pub controller: AgentController,
    backend: Arc<Mutex<B>>,
    pub audit: Option<audit::AuditLogger>,
    snapshots: HashMap<(u64, u32), SnapshotData>,
}

#[derive(Default)]
struct AuditFields {
    tab: Option<u32>,
    address: Option<String>,
    element: Option<ActionElement>,
    typed: Option<usize>,
    submit: Option<bool>,
}

enum PreparedAction {
    Immediate(ToolReply),
    Open {
        url: String,
    },
    Navigate {
        id: u32,
        url: String,
    },
    Wait {
        id: u32,
        seconds: f64,
    },
    Read {
        id: u32,
        start: usize,
        max: usize,
        pre_tab: Option<TabInfo>,
    },
    Snapshot {
        id: u32,
        start: usize,
        max: usize,
    },
    Screenshot {
        id: u32,
        quality: u8,
        pre_tab: Option<TabInfo>,
    },
    Click {
        id: u32,
        element: i32,
        snap_address: String,
    },
    Type {
        id: u32,
        element: i32,
        text: String,
        submit: bool,
        count: usize,
        snap_address: String,
    },
    Scroll {
        id: u32,
        direction: String,
        amount: i32,
        element: Option<i32>,
    },
    Key {
        id: u32,
        key: String,
    },
    List,
    Close {
        id: u32,
    },
    Console {
        id: u32,
        level: Option<String>,
        limit: usize,
    },
    Network {
        id: u32,
        limit: usize,
        failed_only: bool,
    },
}

enum BackendOutcome {
    Open {
        id: u32,
        url: String,
    },
    Navigate {
        id: u32,
        url: String,
    },
    Wait {
        id: u32,
        outcome: WaitOutcome,
        post_tab: Option<TabInfo>,
    },
    Read {
        id: u32,
        start: usize,
        max: usize,
        text: String,
        pre_tab: Option<TabInfo>,
        post_tab: Option<TabInfo>,
    },
    Snapshot {
        id: u32,
        start: usize,
        max: usize,
        snap: SnapshotData,
        post_tab: Option<TabInfo>,
    },
    Screenshot {
        id: u32,
        quality: u8,
        data: String,
        pre_tab: Option<TabInfo>,
        post_tab: Option<TabInfo>,
    },
    Click {
        id: u32,
        element: i32,
        snap_address: String,
        outcome: ClickOutcome,
        post_tab: Option<TabInfo>,
    },
    Type {
        id: u32,
        element: i32,
        count: usize,
        snap_address: String,
        outcome: TypeOutcome,
        post_tab: Option<TabInfo>,
    },
    Scroll {
        id: u32,
        direction: String,
        amount: i32,
    },
    Key {
        id: u32,
        key: String,
    },
    List {
        tabs: Vec<TabInfo>,
    },
    Close {
        id: u32,
    },
    Console {
        id: u32,
        level: Option<String>,
        limit: usize,
        raw: Vec<ConsoleEntry>,
        post_tab: Option<TabInfo>,
    },
    Network {
        id: u32,
        limit: usize,
        failed_only: bool,
        raw: Vec<NetworkEntry>,
        post_tab: Option<TabInfo>,
    },
}

fn find_tab<B: BrowserBackend>(backend: &B, agent_id: u64, tab_id: u32) -> Option<TabInfo> {
    backend
        .list_tabs(agent_id)
        .into_iter()
        .find(|t| t.id == tab_id)
}

fn execute_backend_action<B: BrowserBackend>(
    backend: &mut B,
    agent_id: u64,
    action: PreparedAction,
) -> Result<BackendOutcome, String> {
    match action {
        PreparedAction::Immediate(_) => unreachable!("immediate actions do not hit backend"),
        PreparedAction::Open { url } => {
            if backend.list_tabs(agent_id).len() >= MAX_TABS_PER_AGENT {
                return Err(protocol::TOO_MANY_TABS.to_owned());
            }
            let id = backend.open_tab(agent_id, &url)?;
            Ok(BackendOutcome::Open { id, url })
        }
        PreparedAction::Navigate { id, url } => {
            backend.navigate(agent_id, id, &url)?;
            Ok(BackendOutcome::Navigate { id, url })
        }
        PreparedAction::Wait { id, seconds } => {
            let outcome = backend.wait_settled(agent_id, id, seconds)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Wait {
                id,
                outcome,
                post_tab,
            })
        }
        PreparedAction::Read {
            id,
            start,
            max,
            pre_tab,
        } => {
            let text = backend.read_text(agent_id, id)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Read {
                id,
                start,
                max,
                text,
                pre_tab,
                post_tab,
            })
        }
        PreparedAction::Snapshot { id, start, max } => {
            let snap = backend.snapshot(agent_id, id)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Snapshot {
                id,
                start,
                max,
                snap,
                post_tab,
            })
        }
        PreparedAction::Screenshot {
            id,
            quality,
            pre_tab,
        } => {
            let data = backend.capture_screenshot_jpeg(agent_id, id, quality)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Screenshot {
                id,
                quality,
                data,
                pre_tab,
                post_tab,
            })
        }
        PreparedAction::Click {
            id,
            element,
            snap_address,
        } => {
            let outcome = backend.click(agent_id, id, element)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Click {
                id,
                element,
                snap_address,
                outcome,
                post_tab,
            })
        }
        PreparedAction::Type {
            id,
            element,
            text,
            submit,
            count,
            snap_address,
        } => {
            let outcome = backend.type_text(agent_id, id, element, &text, submit)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Type {
                id,
                element,
                count,
                snap_address,
                outcome,
                post_tab,
            })
        }
        PreparedAction::Scroll {
            id,
            direction,
            amount,
            element,
        } => {
            backend.scroll(agent_id, id, &direction, amount, element)?;
            Ok(BackendOutcome::Scroll {
                id,
                direction,
                amount,
            })
        }
        PreparedAction::Key { id, key } => {
            backend.press_key(agent_id, id, &key)?;
            Ok(BackendOutcome::Key { id, key })
        }
        PreparedAction::List => Ok(BackendOutcome::List {
            tabs: backend.list_tabs(agent_id),
        }),
        PreparedAction::Close { id } => {
            backend.close_tab(agent_id, id)?;
            Ok(BackendOutcome::Close { id })
        }
        PreparedAction::Console { id, level, limit } => {
            let raw = backend.read_console(agent_id, id)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Console {
                id,
                level,
                limit,
                raw,
                post_tab,
            })
        }
        PreparedAction::Network {
            id,
            limit,
            failed_only,
        } => {
            let raw = backend.read_network(agent_id, id)?;
            let post_tab = find_tab(backend, agent_id, id);
            Ok(BackendOutcome::Network {
                id,
                limit,
                failed_only,
                raw,
                post_tab,
            })
        }
    }
}

fn write_audit_with_logger(
    logger: Option<&audit::AuditLogger>,
    agent_id: u64,
    client: &str,
    tool: &str,
    fields: &AuditFields,
    error: Option<&str>,
) -> Result<(), String> {
    let Some(logger) = logger else {
        return Ok(());
    };
    let entry = audit::Entry {
        connection: agent_id,
        client,
        tool,
        tab: fields.tab,
        address: fields.address.as_deref(),
        element: fields.element.as_ref().map(|el| audit::Element {
            role: &el.role,
            name: &el.name,
        }),
        typed: fields.typed,
        submit: fields.submit,
        error,
    };
    logger
        .append(&entry)
        .map_err(|_| "audit log write failed".to_owned())
}

impl<B: BrowserBackend> AgentRuntime<B> {
    pub fn new(backend: B) -> Self {
        Self {
            controller: AgentController::default(),
            backend: Arc::new(Mutex::new(backend)),
            audit: None,
            snapshots: HashMap::new(),
        }
    }

    pub fn with_audit(mut self, audit: audit::AuditLogger) -> Self {
        self.audit = Some(audit);
        self
    }

    /// Returns a handle to the independently locked [`BrowserBackend`].
    pub fn backend(&self) -> &Arc<Mutex<B>> {
        &self.backend
    }

    /// Acquires the [`BrowserBackend`] lock directly (primarily for host wiring and tests).
    pub fn backend_lock(&self) -> MutexGuard<'_, B> {
        self.backend.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn clear_agent_snapshots(&mut self, agent_id: u64) {
        self.snapshots.retain(|(aid, _), _| *aid != agent_id);
    }

    /// Executes a validated [`protocol::Tool`] under controller guards and writes an audit line.
    pub fn execute_tool(
        &mut self,
        agent_id: u64,
        client: &str,
        tool: &protocol::Tool,
    ) -> Result<ToolReply, String> {
        let tab_id = tool.tab();
        let mut fields = AuditFields {
            tab: tab_id,
            ..AuditFields::default()
        };

        if let Err(err) = self.controller.check_access(agent_id, tab_id) {
            write_audit_with_logger(
                self.audit.as_ref(),
                agent_id,
                client,
                tool.name(),
                &fields,
                Some(err),
            )?;
            return Err(err.to_owned());
        }

        let pre_tab = tab_id.and_then(|id| {
            let guard = self.backend.lock().unwrap_or_else(PoisonError::into_inner);
            find_tab(&*guard, agent_id, id)
        });

        let prepared = self.prepare_tool(agent_id, tool, pre_tab, &mut fields);
        let outcome = match prepared {
            Ok(PreparedAction::Immediate(reply)) => Ok(reply),
            Ok(action) => {
                let backend_res = {
                    let mut guard = self.backend.lock().unwrap_or_else(PoisonError::into_inner);
                    execute_backend_action(&mut *guard, agent_id, action)
                };
                match backend_res {
                    Ok(done) => self.finish_tool(agent_id, done, &mut fields),
                    Err(err) => Err(err),
                }
            }
            Err(err) => Err(err),
        };

        let err_str = outcome.as_ref().err().map(String::as_str);
        write_audit_with_logger(
            self.audit.as_ref(),
            agent_id,
            client,
            tool.name(),
            &fields,
            err_str,
        )?;
        outcome
    }

    /// Executes a validated [`protocol::Tool`] against a shared `Arc<Mutex<AgentRuntime<B>>>`
    /// without holding the `AgentRuntime` lock during blocking [`BrowserBackend`] calls or audit
    /// file I/O. Host revocation (`stop_agent`, `take_over_tab`, `set_scope`, `set_enabled`)
    /// therefore takes effect immediately and causes post-call guards to refuse returning data.
    pub fn execute_tool_shared(
        runtime: &Arc<Mutex<Self>>,
        agent_id: u64,
        client: &str,
        tool: &protocol::Tool,
    ) -> Result<ToolReply, String> {
        let tab_id = tool.tab();
        let mut fields = AuditFields {
            tab: tab_id,
            ..AuditFields::default()
        };

        // Step 1: fast controller check + clone backend & audit handles (microseconds).
        let (backend, audit_logger) = {
            let rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
            if let Err(err) = rt.controller.check_access(agent_id, tab_id) {
                let logger = rt.audit.clone();
                drop(rt);
                write_audit_with_logger(
                    logger.as_ref(),
                    agent_id,
                    client,
                    tool.name(),
                    &fields,
                    Some(err),
                )?;
                return Err(err.to_owned());
            }
            (Arc::clone(&rt.backend), rt.audit.clone())
        };

        // Step 2: fetch pre-call tab metadata under backend lock ONLY (runtime lock NOT held).
        let pre_tab = tab_id.and_then(|id| {
            let guard = backend.lock().unwrap_or_else(PoisonError::into_inner);
            find_tab(&*guard, agent_id, id)
        });

        // Step 3: validate scope, snapshot freshness, field guards, and seen_on_screen (runtime lock).
        let prepared = {
            let mut rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
            rt.prepare_tool(agent_id, tool, pre_tab, &mut fields)
        };

        // Step 4: execute blocking backend call WITHOUT holding runtime lock!
        let outcome = match prepared {
            Ok(PreparedAction::Immediate(reply)) => Ok(reply),
            Ok(action) => {
                let backend_res = {
                    let mut guard = backend.lock().unwrap_or_else(PoisonError::into_inner);
                    execute_backend_action(&mut *guard, agent_id, action)
                };
                // Step 5: post-call revocation/scope check + snapshot cache update (runtime lock).
                match backend_res {
                    Ok(done) => {
                        let mut rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
                        rt.finish_tool(agent_id, done, &mut fields)
                    }
                    Err(err) => Err(err),
                }
            }
            Err(err) => Err(err),
        };

        // Step 6: write audit log WITHOUT holding runtime lock.
        let err_str = outcome.as_ref().err().map(String::as_str);
        write_audit_with_logger(
            audit_logger.as_ref(),
            agent_id,
            client,
            tool.name(),
            &fields,
            err_str,
        )?;
        outcome
    }

    fn prepare_tool(
        &mut self,
        agent_id: u64,
        tool: &protocol::Tool,
        pre_tab: Option<TabInfo>,
        fields: &mut AuditFields,
    ) -> Result<PreparedAction, String> {
        let tab_id = tool.tab();
        fields.address = pre_tab.as_ref().map(|t| t.address.clone());

        // For Tool::Open, validate URL first so LocalhostOnly checks the target URL (fail-closed).
        if let protocol::Tool::Open { address, .. } = tool {
            let url = validate_web_url(address).map_err(str::to_owned)?;
            fields.address = Some(url.clone());
            self.controller
                .check_scope(agent_id, None, Some(&url), true)
                .map_err(str::to_owned)?;
            return Ok(PreparedAction::Open { url });
        }

        // Enforce permission scope on the target tab's current origin before any action.
        self.controller
            .check_scope(agent_id, tab_id, fields.address.as_deref(), false)
            .map_err(str::to_owned)?;

        match tool {
            protocol::Tool::Open { .. } => unreachable!("handled above"),
            protocol::Tool::Navigate { id, address } => {
                let url = validate_web_url(address).map_err(str::to_owned)?;
                fields.address = Some(url.clone());
                self.controller
                    .check_scope(agent_id, Some(*id), Some(&url), false)
                    .map_err(str::to_owned)?;
                self.snapshots.remove(&(agent_id, *id));
                Ok(PreparedAction::Navigate { id: *id, url })
            }
            protocol::Tool::Wait { id, seconds } => Ok(PreparedAction::Wait {
                id: *id,
                seconds: *seconds,
            }),
            protocol::Tool::Read { id, start, max, .. } => Ok(PreparedAction::Read {
                id: *id,
                start: *start,
                max: *max,
                pre_tab,
            }),
            protocol::Tool::Snapshot { id, start, max, .. } => {
                if *start == 0 {
                    return Ok(PreparedAction::Snapshot {
                        id: *id,
                        start: *start,
                        max: *max,
                    });
                }
                let snap = self
                    .snapshots
                    .get(&(agent_id, *id))
                    .ok_or_else(|| protocol::NO_SNAPSHOT.to_owned())?;
                // Re-verify scope on BOTH cached snap.address and live tab_address (already checked above).
                if let Err(err) =
                    self.controller
                        .check_scope(agent_id, Some(*id), Some(&snap.address), false)
                {
                    self.snapshots.remove(&(agent_id, *id));
                    return Err(err.to_owned());
                }
                let capped = (*max).min(MAX_TEXT_CHARS);
                let (slice, total, next) = snapshot::piece(&snap.text, *start, capped);
                let address = snap.address.clone();
                let title = snap.title.clone();
                fields.address = Some(address.clone());
                self.controller.record(
                    agent_id,
                    format!("snapshot tab {id} ({} chars)", slice.chars().count()),
                );
                Ok(PreparedAction::Immediate(ToolReply::Text(json!({
                    "id": id,
                    "address": address,
                    "title": title,
                    "snapshot": slice,
                    "start": start,
                    "total": total,
                    "more": next < total,
                    "next": next,
                }))))
            }
            protocol::Tool::Screenshot { id, quality } => Ok(PreparedAction::Screenshot {
                id: *id,
                quality: *quality,
                pre_tab,
            }),
            protocol::Tool::Click {
                id,
                element,
                ref_is_alias,
            } => {
                if *ref_is_alias {
                    return Err(protocol::NO_ELEMENT.to_owned());
                }
                let live_addr = pre_tab.as_ref().map(|t| t.address.as_str());
                let (elem, snap_address) =
                    self.lookup_snapshot_element(agent_id, *id, *element, live_addr)?;
                fields.element = Some(ActionElement {
                    role: elem.role.clone(),
                    name: elem.name.clone(),
                });
                if let Some(reason) = snapshot::click_refusal(elem.field) {
                    return Err(reason.to_owned());
                }
                if elem.disabled {
                    return Err(protocol::DISABLED.to_owned());
                }
                if !pre_tab.as_ref().is_some_and(|t| t.seen_on_screen) {
                    return Err(protocol::NOT_SEEN.to_owned());
                }
                Ok(PreparedAction::Click {
                    id: *id,
                    element: *element,
                    snap_address,
                })
            }
            protocol::Tool::Type {
                id,
                element,
                ref_is_alias,
                text,
                submit,
            } => {
                if *ref_is_alias {
                    return Err(protocol::NO_ELEMENT.to_owned());
                }
                let count = text.chars().count();
                fields.typed = Some(count);
                fields.submit = Some(*submit);
                if count > protocol::MAX_TYPED_CHARS {
                    return Err(protocol::INVALID_ARGUMENTS.to_owned());
                }
                let live_addr = pre_tab.as_ref().map(|t| t.address.as_str());
                let (elem, snap_address) =
                    self.lookup_snapshot_element(agent_id, *id, *element, live_addr)?;
                fields.element = Some(ActionElement {
                    role: elem.role.clone(),
                    name: elem.name.clone(),
                });
                if let Some(reason) = snapshot::typing_refusal(elem.field) {
                    return Err(reason.to_owned());
                }
                if elem.disabled {
                    return Err(protocol::DISABLED.to_owned());
                }
                if !elem.takes_text {
                    return Err(protocol::NOT_TEXT.to_owned());
                }
                if *submit && !pre_tab.as_ref().is_some_and(|t| t.seen_on_screen) {
                    return Err(protocol::NOT_SEEN.to_owned());
                }
                Ok(PreparedAction::Type {
                    id: *id,
                    element: *element,
                    text: text.clone(),
                    submit: *submit,
                    count,
                    snap_address,
                })
            }
            protocol::Tool::Scroll {
                id,
                direction,
                amount,
                element,
                ref_is_alias,
            } => {
                if *ref_is_alias && element.is_some() {
                    return Err(protocol::NO_ELEMENT.to_owned());
                }
                Ok(PreparedAction::Scroll {
                    id: *id,
                    direction: direction.clone(),
                    amount: *amount,
                    element: *element,
                })
            }
            protocol::Tool::Key { id, key } => Ok(PreparedAction::Key {
                id: *id,
                key: key.clone(),
            }),
            protocol::Tool::List => Ok(PreparedAction::List),
            protocol::Tool::Close { id } => {
                self.snapshots.remove(&(agent_id, *id));
                Ok(PreparedAction::Close { id: *id })
            }
            protocol::Tool::Console { id, level, limit } => Ok(PreparedAction::Console {
                id: *id,
                level: level.clone(),
                limit: *limit,
            }),
            protocol::Tool::Network {
                id,
                limit,
                failed_only,
            } => Ok(PreparedAction::Network {
                id: *id,
                limit: *limit,
                failed_only: *failed_only,
            }),
            protocol::Tool::SpaceList
            | protocol::Tool::SpaceCreate { .. }
            | protocol::Tool::SpaceUpdate { .. }
            | protocol::Tool::SpaceSwitch { .. }
            | protocol::Tool::TabMoveToSpace { .. }
            | protocol::Tool::TabPin { .. }
            | protocol::Tool::TabSplit { .. }
            | protocol::Tool::HistoryQuery { .. }
            | protocol::Tool::BookmarksQuery { .. }
            | protocol::Tool::DownloadsList { .. }
            | protocol::Tool::BrowserMetrics
            | protocol::Tool::SessionHandoff { .. }
            | protocol::Tool::WebMcpList { .. }
            | protocol::Tool::WebMcpCall { .. }
            | protocol::Tool::TabRecordedActions { .. }
            | protocol::Tool::TabCdp { .. } => Err(
                "that browser-native tool is handled by the Chromium AssAgentService".to_owned(),
            ),
        }
    }

    fn finish_tool(
        &mut self,
        agent_id: u64,
        done: BackendOutcome,
        fields: &mut AuditFields,
    ) -> Result<ToolReply, String> {
        match done {
            BackendOutcome::Open { id, url } => {
                fields.tab = Some(id);
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller.record(
                    agent_id,
                    format!("opened tab {id}: {}", audit::sanitize_url(&url)),
                );
                Ok(ToolReply::Text(json!({ "id": id })))
            }
            BackendOutcome::Navigate { id, url } => {
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller.record(
                    agent_id,
                    format!("navigated tab {id}: {}", audit::sanitize_url(&url)),
                );
                Ok(ToolReply::Text(json!({ "id": id })))
            }
            BackendOutcome::Wait {
                id,
                outcome,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if let Some(a) = post_addr {
                    fields.address = Some(a.to_owned());
                }
                // Evict cached snapshot if tab navigated or disappeared while waiting.
                if let Some(snap) = self.snapshots.get(&(agent_id, id))
                    && post_addr != Some(snap.address.as_str())
                {
                    self.snapshots.remove(&(agent_id, id));
                }
                self.controller
                    .check_scope(agent_id, Some(id), post_addr, false)
                    .map_err(str::to_owned)?;
                self.controller.record(
                    agent_id,
                    format!("waited tab {id} (loading={})", outcome.loading),
                );
                Ok(ToolReply::Text(
                    json!({ "id": id, "loading": outcome.loading }),
                ))
            }
            BackendOutcome::Read {
                id,
                start,
                max,
                text,
                pre_tab,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if let Some(a) = post_addr {
                    fields.address = Some(a.to_owned());
                }
                self.controller
                    .check_scope(agent_id, Some(id), post_addr, false)
                    .map_err(str::to_owned)?;
                let capped = max.min(MAX_TEXT_CHARS);
                let (slice, total, next) = snapshot::piece(&text, start, capped);
                let (address, title) = post_tab
                    .or(pre_tab)
                    .map(|t| (t.address, t.title))
                    .unwrap_or_default();
                fields.address = Some(address.clone());
                self.controller.record(
                    agent_id,
                    format!("read tab {id} ({} chars)", slice.chars().count()),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "address": address,
                    "title": title,
                    "text": slice,
                    "start": start,
                    "total": total,
                    "more": next < total,
                    "next": next,
                })))
            }
            BackendOutcome::Snapshot {
                id,
                start,
                max,
                snap,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                fields.address = Some(snap.address.clone());
                if let Err(err) = self
                    .controller
                    .check_scope(agent_id, Some(id), Some(&snap.address), false)
                    .and_then(|()| {
                        self.controller
                            .check_scope(agent_id, Some(id), post_addr, false)
                    })
                {
                    self.snapshots.remove(&(agent_id, id));
                    return Err(err.to_owned());
                }
                let capped = max.min(MAX_TEXT_CHARS);
                let (slice, total, next) = snapshot::piece(&snap.text, start, capped);
                let address = snap.address.clone();
                let title = snap.title.clone();
                self.snapshots.insert((agent_id, id), snap);
                self.controller.record(
                    agent_id,
                    format!("snapshot tab {id} ({} chars)", slice.chars().count()),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "address": address,
                    "title": title,
                    "snapshot": slice,
                    "start": start,
                    "total": total,
                    "more": next < total,
                    "next": next,
                })))
            }
            BackendOutcome::Screenshot {
                id,
                quality,
                data,
                pre_tab,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if let Some(a) = post_addr {
                    fields.address = Some(a.to_owned());
                }
                self.controller
                    .check_scope(agent_id, Some(id), post_addr, false)
                    .map_err(str::to_owned)?;
                let (address, title) = post_tab
                    .or(pre_tab)
                    .map(|t| (t.address, t.title))
                    .unwrap_or_default();
                fields.address = Some(address.clone());
                self.controller
                    .record(agent_id, format!("screenshot tab {id} (q={quality})"));
                Ok(ToolReply::Image {
                    data,
                    mime: "image/jpeg",
                    meta: json!({
                        "id": id,
                        "address": address,
                        "title": title,
                        "format": "jpeg",
                        "quality": quality,
                    }),
                })
            }
            BackendOutcome::Click {
                id,
                element,
                snap_address,
                outcome,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if outcome.loading || post_addr != Some(snap_address.as_str()) {
                    self.snapshots.remove(&(agent_id, id));
                }
                if let Some(el) = outcome.element {
                    fields.element = Some(el);
                }
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller
                    .record(agent_id, format!("clicked ref={element} on tab {id}"));
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "loading": outcome.loading,
                    "refusedNewTab": outcome.refused_new_tab,
                })))
            }
            BackendOutcome::Type {
                id,
                element,
                count,
                snap_address,
                outcome,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if outcome.loading || post_addr != Some(snap_address.as_str()) {
                    self.snapshots.remove(&(agent_id, id));
                }
                if let Some(el) = outcome.element {
                    fields.element = Some(el);
                }
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller.record(
                    agent_id,
                    format!("typed {count} chars into ref={element} on tab {id}"),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "loading": outcome.loading,
                    "typed": count,
                })))
            }
            BackendOutcome::Scroll {
                id,
                direction,
                amount,
            } => {
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller.record(
                    agent_id,
                    format!("scrolled {direction} {amount}px on tab {id}"),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "direction": direction,
                    "amount": amount,
                })))
            }
            BackendOutcome::Key { id, key } => {
                self.controller
                    .check_access(agent_id, Some(id))
                    .map_err(str::to_owned)?;
                self.controller
                    .record(agent_id, format!("pressed {key} on tab {id}"));
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "key": key,
                })))
            }
            BackendOutcome::List { tabs } => {
                self.controller
                    .check_access(agent_id, None)
                    .map_err(str::to_owned)?;
                let visible: Vec<Value> = tabs
                    .into_iter()
                    .filter(|t| self.controller.tab_visible(agent_id, t))
                    .map(|t| {
                        json!({
                            "id": t.id,
                            "address": t.address,
                            "title": t.title,
                            "loading": t.loading,
                        })
                    })
                    .collect();
                Ok(ToolReply::Text(json!({ "tabs": visible })))
            }
            BackendOutcome::Close { id } => {
                self.controller.record(agent_id, format!("closed tab {id}"));
                Ok(ToolReply::Text(json!({ "id": id })))
            }
            BackendOutcome::Console {
                id,
                level,
                limit,
                raw,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if let Some(a) = post_addr {
                    fields.address = Some(a.to_owned());
                }
                self.controller
                    .check_scope(agent_id, Some(id), post_addr, false)
                    .map_err(str::to_owned)?;
                let (entries, total, truncated) =
                    sanitize_console_entries(&raw, level.as_deref(), limit);
                self.controller.record(
                    agent_id,
                    format!("read console on tab {id} ({} entries)", entries.len()),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "entries": entries,
                    "total": total,
                    "truncated": truncated,
                })))
            }
            BackendOutcome::Network {
                id,
                limit,
                failed_only,
                raw,
                post_tab,
            } => {
                let post_addr = post_tab.as_ref().map(|t| t.address.as_str());
                if let Some(a) = post_addr {
                    fields.address = Some(a.to_owned());
                }
                self.controller
                    .check_scope(agent_id, Some(id), post_addr, false)
                    .map_err(str::to_owned)?;
                let (entries, total, truncated) =
                    sanitize_network_entries(&raw, limit, failed_only);
                self.controller.record(
                    agent_id,
                    format!("read network on tab {id} ({} entries)", entries.len()),
                );
                Ok(ToolReply::Text(json!({
                    "id": id,
                    "entries": entries,
                    "total": total,
                    "truncated": truncated,
                })))
            }
        }
    }

    fn lookup_snapshot_element(
        &mut self,
        agent_id: u64,
        tab_id: u32,
        element_ref: i32,
        live_address: Option<&str>,
    ) -> Result<(SnapshotElement, String), String> {
        let Some(snap) = self.snapshots.get(&(agent_id, tab_id)) else {
            return Err(protocol::NO_ELEMENT.to_owned());
        };
        if live_address != Some(snap.address.as_str()) {
            self.snapshots.remove(&(agent_id, tab_id));
            return Err(protocol::CHANGED.to_owned());
        }
        let elem = snap
            .elements
            .get(&element_ref)
            .cloned()
            .ok_or_else(|| protocol::NO_ELEMENT.to_owned())?;
        Ok((elem, snap.address.clone()))
    }

    pub fn record_refused_audit(
        &self,
        agent_id: u64,
        client: &str,
        tool: &str,
        tab: Option<u32>,
        error: &str,
    ) -> Result<(), String> {
        let fields = AuditFields {
            tab,
            ..AuditFields::default()
        };
        write_audit_with_logger(
            self.audit.as_ref(),
            agent_id,
            client,
            tool,
            &fields,
            Some(error),
        )
    }
}

/// Dispatches one tool call directly against `AgentController` + `BrowserBackend`.
pub fn dispatch_tool(
    controller: &mut AgentController,
    backend: &mut impl BrowserBackend,
    agent_id: u64,
    tool: &str,
    args: &Value,
) -> Result<Value, String> {
    let tab_id = args
        .get("id")
        .and_then(Value::as_u64)
        .and_then(|v| u32::try_from(v).ok());
    let pre_tab = tab_id.and_then(|id| find_tab(backend, agent_id, id));
    let pre_target_url: Option<String> = if tool == "tab_open" {
        args.get("address")
            .and_then(Value::as_str)
            .and_then(|raw| validate_web_url(raw).ok())
    } else {
        pre_tab.as_ref().map(|t| t.address.clone())
    };
    controller
        .check_scope(
            agent_id,
            tab_id,
            pre_target_url.as_deref(),
            tool == "tab_open",
        )
        .map_err(str::to_owned)?;

    match tool {
        "tab_open" => {
            if backend.list_tabs(agent_id).len() >= MAX_TABS_PER_AGENT {
                return Err(protocol::TOO_MANY_TABS.into());
            }
            let raw = args
                .get("address")
                .and_then(Value::as_str)
                .ok_or_else(|| "missing address".to_owned())?;
            let url = validate_web_url(raw).map_err(str::to_owned)?;
            controller
                .check_scope(agent_id, None, Some(&url), true)
                .map_err(str::to_owned)?;
            let id = backend.open_tab(agent_id, &url)?;
            controller.record(
                agent_id,
                format!("opened tab {id}: {}", audit::sanitize_url(&url)),
            );
            Ok(json!({ "id": id }))
        }
        "tab_navigate" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let raw = args
                .get("address")
                .and_then(Value::as_str)
                .ok_or_else(|| "missing address".to_owned())?;
            let url = validate_web_url(raw).map_err(str::to_owned)?;
            controller
                .check_scope(agent_id, Some(id), Some(&url), false)
                .map_err(str::to_owned)?;
            backend.navigate(agent_id, id, &url)?;
            controller.record(
                agent_id,
                format!("navigated tab {id}: {}", audit::sanitize_url(&url)),
            );
            Ok(json!({ "id": id }))
        }
        "tab_wait" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let seconds = args
                .get("seconds")
                .and_then(Value::as_f64)
                .filter(|s| s.is_finite() && (0.0..=protocol::MAX_WAIT_SECONDS).contains(s))
                .ok_or_else(|| "invalid seconds".to_owned())?;
            let outcome = backend.wait_settled(agent_id, id, seconds)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                .map_err(str::to_owned)?;
            controller.record(
                agent_id,
                format!("waited tab {id} (loading={})", outcome.loading),
            );
            Ok(json!({ "id": id, "loading": outcome.loading }))
        }
        "tab_list" => {
            let tabs: Vec<TabInfo> = backend
                .list_tabs(agent_id)
                .into_iter()
                .filter(|t| controller.tab_visible(agent_id, t))
                .collect();
            Ok(json!({ "tabs": tabs }))
        }
        "tab_close" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            backend.close_tab(agent_id, id)?;
            controller.record(agent_id, format!("closed tab {id}"));
            Ok(json!({ "id": id }))
        }
        "tab_read" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let start = args
                .get("start")
                .and_then(Value::as_u64)
                .map_or(0usize, |v| v as usize);
            let max = args
                .get("max")
                .and_then(Value::as_u64)
                .map_or(DEFAULT_READ_CHARS, |v| (v as usize).min(MAX_TEXT_CHARS));
            let text = backend.read_text(agent_id, id)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                .map_err(str::to_owned)?;
            let (cut, total, next) = snapshot::piece(&text, start, max);
            controller.record(
                agent_id,
                format!("read tab {id} ({} chars)", cut.chars().count()),
            );
            Ok(json!({
                "id": id,
                "text": cut,
                "start": start,
                "total": total,
                "more": next < total,
                "next": next,
            }))
        }
        "tab_snapshot" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let start = args
                .get("start")
                .and_then(Value::as_u64)
                .map_or(0usize, |v| v as usize);
            let max = args
                .get("max")
                .and_then(Value::as_u64)
                .map_or(DEFAULT_READ_CHARS, |v| (v as usize).min(MAX_TEXT_CHARS));
            let snap = backend.snapshot(agent_id, id)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), Some(&snap.address), false)
                .and_then(|()| {
                    controller.check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                })
                .map_err(str::to_owned)?;
            let (cut, total, next) = snapshot::piece(&snap.text, start, max);
            controller.record(
                agent_id,
                format!("snapshot tab {id} ({} chars)", cut.chars().count()),
            );
            Ok(json!({
                "id": id,
                "address": snap.address,
                "title": snap.title,
                "snapshot": cut,
                "start": start,
                "total": total,
                "more": next < total,
                "next": next,
            }))
        }
        "tab_screenshot" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let quality = args
                .get("quality")
                .and_then(Value::as_u64)
                .map_or(80u8, |v| v.clamp(1, 100) as u8);
            let data = backend.capture_screenshot_jpeg(agent_id, id, quality)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                .map_err(str::to_owned)?;
            controller.record(agent_id, format!("screenshot tab {id} (q={quality})"));
            Ok(json!({ "type": "image", "mimeType": "image/jpeg", "data": data, "id": id }))
        }
        "tab_click" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let element_ref = args
                .get("ref")
                .and_then(Value::as_i64)
                .and_then(|v| i32::try_from(v).ok())
                .filter(|&v| v >= 1)
                .ok_or_else(|| "missing ref".to_owned())?;
            if !pre_tab.as_ref().is_some_and(|t| t.seen_on_screen) {
                return Err(protocol::NOT_SEEN.to_owned());
            }
            let outcome = backend.click(agent_id, id, element_ref)?;
            controller.record(agent_id, format!("clicked ref={element_ref} on tab {id}"));
            Ok(json!({
                "id": id,
                "loading": outcome.loading,
                "refusedNewTab": outcome.refused_new_tab,
            }))
        }
        "tab_type" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let element_ref = args
                .get("ref")
                .and_then(Value::as_i64)
                .and_then(|v| i32::try_from(v).ok())
                .filter(|&v| v >= 1)
                .ok_or_else(|| "missing ref".to_owned())?;
            let text = args
                .get("text")
                .and_then(Value::as_str)
                .ok_or_else(|| "missing text".to_owned())?;
            let typed = text.chars().count();
            if typed > protocol::MAX_TYPED_CHARS {
                return Err(protocol::INVALID_ARGUMENTS.to_owned());
            }
            let submit = args.get("submit").and_then(Value::as_bool).unwrap_or(false);
            if submit && !pre_tab.as_ref().is_some_and(|t| t.seen_on_screen) {
                return Err(protocol::NOT_SEEN.to_owned());
            }
            let outcome = backend.type_text(agent_id, id, element_ref, text, submit)?;
            controller.record(
                agent_id,
                format!("typed {typed} chars into ref={element_ref} on tab {id}"),
            );
            Ok(json!({ "id": id, "loading": outcome.loading, "typed": typed }))
        }
        "tab_console" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let level = match args.get("level").and_then(Value::as_str) {
                None => None,
                Some(raw) => {
                    let lower = raw.trim().to_ascii_lowercase();
                    match lower.as_str() {
                        "all" => None,
                        "log" | "info" | "warn" | "error" | "debug" => Some(lower),
                        _ => return Err(protocol::INVALID_ARGUMENTS.to_owned()),
                    }
                }
            };
            let limit = args
                .get("limit")
                .and_then(Value::as_u64)
                .map_or(DEFAULT_DEVTOOLS_LIMIT, |v| {
                    (v as usize).clamp(1, MAX_DEVTOOLS_LIMIT)
                });
            let raw = backend.read_console(agent_id, id)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                .map_err(str::to_owned)?;
            let (entries, total, truncated) =
                sanitize_console_entries(&raw, level.as_deref(), limit);
            controller.record(
                agent_id,
                format!("read console on tab {id} ({} entries)", entries.len()),
            );
            Ok(json!({
                "id": id,
                "entries": entries,
                "total": total,
                "truncated": truncated,
            }))
        }
        "tab_network" => {
            let id = tab_id.ok_or_else(|| "missing id".to_owned())?;
            let limit = args
                .get("limit")
                .and_then(Value::as_u64)
                .map_or(DEFAULT_DEVTOOLS_LIMIT, |v| {
                    (v as usize).clamp(1, MAX_DEVTOOLS_LIMIT)
                });
            let failed_only = args
                .get("failed_only")
                .and_then(Value::as_bool)
                .unwrap_or(false);
            let raw = backend.read_network(agent_id, id)?;
            let post_addr = find_tab(backend, agent_id, id).map(|t| t.address);
            controller
                .check_scope(agent_id, Some(id), post_addr.as_deref(), false)
                .map_err(str::to_owned)?;
            let (entries, total, truncated) = sanitize_network_entries(&raw, limit, failed_only);
            controller.record(
                agent_id,
                format!("read network on tab {id} ({} entries)", entries.len()),
            );
            Ok(json!({
                "id": id,
                "entries": entries,
                "total": total,
                "truncated": truncated,
            }))
        }
        _ => Err(format!("unknown tool: {tool}")),
    }
}

/// Normalizes an accessible name or tool identifier by stripping invisible
/// Unicode, splitting camelCase, and folding `_`, `-`, `.`, and all Unicode
/// whitespace (including NBSP) into single ASCII spaces.
fn normalize_action_label(raw: &str) -> String {
    let scrubbed = snapshot::strip_invisible_unicode(raw);
    let mut out = String::with_capacity(scrubbed.len() + 8);
    let mut prev_lower = false;
    let mut prev_space = true;
    for ch in scrubbed.chars() {
        if ch.is_whitespace() || matches!(ch, '_' | '-' | '.' | '/' | ':') {
            if !prev_space {
                out.push(' ');
                prev_space = true;
            }
            prev_lower = false;
            continue;
        }
        if ch.is_ascii_uppercase() && prev_lower && !prev_space {
            out.push(' ');
        }
        for lc in ch.to_lowercase() {
            out.push(lc);
        }
        prev_lower = ch.is_ascii_lowercase();
        prev_space = false;
    }
    out.trim().to_owned()
}

fn has_word_sequence(haystack: &str, phrase: &str) -> bool {
    if phrase.is_empty() || haystack.len() < phrase.len() {
        return false;
    }
    let bytes = haystack.as_bytes();
    let p_len = phrase.len();
    let mut start = 0usize;
    while let Some(rel) = haystack[start..].find(phrase) {
        let pos = start + rel;
        let before_ok = pos == 0 || !bytes[pos - 1].is_ascii_alphanumeric();
        let after_pos = pos + p_len;
        let after_ok = after_pos == bytes.len() || !bytes[after_pos].is_ascii_alphanumeric();
        if before_ok && after_ok {
            return true;
        }
        start = pos + 1;
    }
    false
}

fn is_sensitive_action_url(url: &str) -> bool {
    let lower = url.to_ascii_lowercase();
    const SENSITIVE_HINTS: &[&str] = &[
        "/checkout",
        "/payment",
        "/payments",
        "/billing",
        "/pay",
        "/cart",
        "/order",
        "/buy",
        "/purchase",
        "/transfer",
        "/wire",
        "/send",
        "/compose",
        "/oauth",
        "/authorize",
        "/consent",
        "/delete",
        "/close-account",
        "/deactivate",
        "/settings/security",
        "/settings/tokens",
        "/account/security",
        "/admin",
        "/bank",
        "checkout.",
        "pay.",
        "billing.",
    ];
    SENSITIVE_HINTS.iter().any(|h| lower.contains(h))
}

/// Returns a human-readable reason when an element click, keyboard activation,
/// form submit, or WebMCP tool represents a consequential high-risk action
/// requiring explicit HITL approval.
pub fn is_consequential_action(role: &str, name: &str, url: &str) -> Option<&'static str> {
    let lower_role = role.trim().to_ascii_lowercase();
    let lower_name = normalize_action_label(name);
    let sensitive_url = is_sensitive_action_url(url);
    let is_activating_role = matches!(
        lower_role.as_str(),
        "" | "button" | "submit" | "menuitem" | "form_submit" | "key_activate" | "webmcp"
    );

    // Unlabeled / icon-only activating controls on sensitive checkout/auth/account pages.
    if lower_name.is_empty() {
        if (is_activating_role || lower_role == "link") && sensitive_url {
            return Some("unlabeled action on sensitive page");
        }
        return None;
    }

    // Benign read/navigation views must not trigger false-positive checkout gates.
    const BENIGN_VIEW_PHRASES: &[&str] = &[
        "purchase history",
        "order history",
        "billing history",
        "payment history",
        "payment methods",
        "my orders",
        "past orders",
        "view order",
        "view orders",
        "track order",
        "track package",
        "order details",
    ];
    if BENIGN_VIEW_PHRASES
        .iter()
        .any(|kw| has_word_sequence(&lower_name, kw))
    {
        return None;
    }

    const FINANCIAL_PHRASES: &[&str] = &[
        "buy now",
        "buy",
        "place order",
        "place your order",
        "complete purchase",
        "complete order",
        "confirm order",
        "confirm and pay",
        "pay now",
        "pay",
        "confirm payment",
        "submit payment",
        "checkout",
        "check out",
        "proceed to checkout",
        "wire transfer",
        "send money",
        "transfer funds",
        "transfer",
        "purchase",
        "subscribe",
        "subscribe now",
        "donate",
        "donate now",
        "charge",
    ];
    if FINANCIAL_PHRASES
        .iter()
        .any(|kw| has_word_sequence(&lower_name, kw))
        && (is_activating_role || lower_role == "link")
    {
        return Some("financial or checkout action");
    }

    const DESTRUCTIVE_PHRASES: &[&str] = &[
        "delete account",
        "close account",
        "permanently delete",
        "delete repository",
        "delete project",
        "delete",
        "remove account",
        "deactivate account",
        "erase all",
        "erase",
        "destroy",
        "terminate",
        "reset password",
        "change password",
        "revoke token",
        "revoke access",
        "revoke",
        "authorize app",
        "authorize",
        "grant access",
        "allow access",
    ];
    if DESTRUCTIVE_PHRASES
        .iter()
        .any(|kw| has_word_sequence(&lower_name, kw))
        && (is_activating_role || lower_role == "link")
    {
        return Some("account or destructive action");
    }

    const EXTERNAL_SEND_PHRASES: &[&str] = &[
        "send email",
        "send message",
        "send",
        "post publicly",
        "publish post",
        "publish",
        "submit application",
        "post",
    ];
    if EXTERNAL_SEND_PHRASES
        .iter()
        .any(|kw| has_word_sequence(&lower_name, kw))
        && (is_activating_role || lower_role == "link")
    {
        return Some("external send or publish action");
    }

    // Form submit / Enter / generic "Confirm"/"Continue"/"Submit" on sensitive pages.
    if (is_activating_role || lower_role == "link") && sensitive_url {
        const SENSITIVE_CONFIRM: &[&str] = &[
            "confirm", "submit", "continue", "complete", "approve", "accept", "finish", "ok",
        ];
        if SENSITIVE_CONFIRM
            .iter()
            .any(|kw| has_word_sequence(&lower_name, kw))
        {
            return Some("confirmation on sensitive page");
        }
    }
    None
}

/// Evaluates whether a web URL matches a newline- or comma-separated per-client
/// domain allowlist (`localhost`, `127.0.0.1`, `example.com`, `*.example.com`).
/// An empty allowlist returns `true` (governed by the global permission scope).
pub fn host_matches_allowlist(url: &str, allowlist_rules: &str) -> bool {
    let rules: Vec<&str> = allowlist_rules
        .split(['\n', ',', ';', ' '])
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .collect();
    if rules.is_empty() {
        return true;
    }
    let Ok(parsed) = protocol::parse_web_url(url) else {
        return false;
    };
    let host = match parsed.host {
        protocol::WebHost::Domain(d) => d.to_ascii_lowercase(),
        protocol::WebHost::Ipv4(ip) => ip.to_string(),
        protocol::WebHost::Ipv6(ip) => ip.to_string(),
    };
    for raw_rule in rules {
        let rule = raw_rule.to_ascii_lowercase();
        if let Some(base) = rule.strip_prefix("*.") {
            // Require at least two labels (e.g. `*.example.com`, never `*.com`).
            if base.contains('.')
                && !base.starts_with('.')
                && !base.ends_with('.')
                && (host == base || host.ends_with(&format!(".{base}")))
            {
                return true;
            }
        } else if host == rule {
            return true;
        }
    }
    false
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Default)]
    struct MockChromium {
        next: u32,
        tabs: HashMap<u32, TabInfo>,
        typed_values: HashMap<(u32, i32), String>,
        clicked_refs: Vec<(u32, i32)>,
        console_logs: HashMap<u32, Vec<ConsoleEntry>>,
        network_logs: HashMap<u32, Vec<NetworkEntry>>,
    }

    impl BrowserBackend for MockChromium {
        fn open_tab(&mut self, _agent_id: u64, url: &str) -> Result<u32, String> {
            self.next += 1;
            let id = self.next;
            self.tabs.insert(
                id,
                TabInfo {
                    id,
                    address: url.into(),
                    title: "Page".into(),
                    loading: false,
                    seen_on_screen: true,
                },
            );
            Ok(id)
        }

        fn navigate(&mut self, _agent_id: u64, tab_id: u32, url: &str) -> Result<(), String> {
            self.tabs.get_mut(&tab_id).ok_or("no such tab")?.address = url.into();
            Ok(())
        }

        fn wait_settled(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            _seconds: f64,
        ) -> Result<WaitOutcome, String> {
            let tab = self.tabs.get(&tab_id).ok_or("no such tab")?;
            Ok(WaitOutcome {
                loading: tab.loading,
            })
        }

        fn list_tabs(&self, _agent_id: u64) -> Vec<TabInfo> {
            self.tabs.values().cloned().collect()
        }

        fn close_tab(&mut self, _agent_id: u64, tab_id: u32) -> Result<(), String> {
            self.tabs.remove(&tab_id).ok_or("no such tab")?;
            Ok(())
        }

        fn read_text(&mut self, _agent_id: u64, tab_id: u32) -> Result<String, String> {
            let t = self.tabs.get(&tab_id).ok_or("no such tab")?;
            Ok(format!("content of {}", t.address))
        }

        fn snapshot(&mut self, _agent_id: u64, tab_id: u32) -> Result<SnapshotData, String> {
            let t = self.tabs.get(&tab_id).ok_or("no such tab")?;
            let ax = json!({
                "nodes": [
                    { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3", "4"] },
                    { "nodeId": "2", "role": { "value": "textbox" }, "name": { "value": "Search" }, "backendDOMNodeId": 10 },
                    { "nodeId": "3", "role": { "value": "textbox" }, "name": { "value": "Password" }, "value": { "value": "secret" }, "backendDOMNodeId": 11 },
                    { "nodeId": "4", "role": { "value": "button" }, "name": { "value": "Go" }, "backendDOMNodeId": 12 }
                ]
            });
            let tree = snapshot::Tree::parse(&ax);
            let mut kinds = HashMap::new();
            kinds.insert(10, snapshot::Field::Plain);
            kinds.insert(11, snapshot::Field::Password);
            kinds.insert(12, snapshot::Field::Plain);
            Ok(SnapshotData::from_tree(&t.address, &t.title, &tree, &kinds))
        }

        fn capture_screenshot_jpeg(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            _quality: u8,
        ) -> Result<String, String> {
            self.tabs.get(&tab_id).ok_or("no such tab")?;
            Ok("AAAA".into())
        }

        fn click(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            element_ref: i32,
        ) -> Result<ClickOutcome, String> {
            self.tabs.get(&tab_id).ok_or("no such tab")?;
            self.clicked_refs.push((tab_id, element_ref));
            Ok(ClickOutcome {
                loading: false,
                refused_new_tab: false,
                element: None,
            })
        }

        fn type_text(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            element_ref: i32,
            text: &str,
            _submit: bool,
        ) -> Result<TypeOutcome, String> {
            self.tabs.get(&tab_id).ok_or("no such tab")?;
            self.typed_values
                .insert((tab_id, element_ref), text.to_owned());
            Ok(TypeOutcome {
                loading: false,
                element: None,
            })
        }

        fn read_console(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
        ) -> Result<Vec<ConsoleEntry>, String> {
            self.tabs.get(&tab_id).ok_or("no such tab")?;
            Ok(self.console_logs.get(&tab_id).cloned().unwrap_or_default())
        }

        fn read_network(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
        ) -> Result<Vec<NetworkEntry>, String> {
            self.tabs.get(&tab_id).ok_or("no such tab")?;
            Ok(self.network_logs.get(&tab_id).cloned().unwrap_or_default())
        }
    }

    #[test]
    fn agent_opt_in_takeover_stop_and_screenshot_work_end_to_end() {
        let mut ctrl = AgentController::default();
        let mut chrome = MockChromium::default();

        // Refused before global enable & approval.
        assert!(dispatch_tool(&mut ctrl, &mut chrome, 1, "tab_list", &json!({})).is_err());

        ctrl.set_enabled(true);
        assert!(ctrl.approve(1));

        // Open, read, screenshot succeed.
        let opened = dispatch_tool(
            &mut ctrl,
            &mut chrome,
            1,
            "tab_open",
            &json!({ "address": "https://example.org/docs" }),
        )
        .unwrap();
        let id = opened["id"].as_u64().unwrap() as u32;
        assert_eq!(id, 1);

        let shot = dispatch_tool(
            &mut ctrl,
            &mut chrome,
            1,
            "tab_screenshot",
            &json!({ "id": 1, "quality": 85 }),
        )
        .unwrap();
        assert_eq!(shot["mimeType"], "image/jpeg");
        assert_eq!(shot["data"], "AAAA");

        // Rejects non-web URLs.
        assert!(
            dispatch_tool(
                &mut ctrl,
                &mut chrome,
                1,
                "tab_open",
                &json!({ "address": "file:///etc/passwd" }),
            )
            .is_err()
        );

        // Human clicks "Take over" -> agent loses access to tab 1 immediately.
        ctrl.take_over_tab(1);
        assert!(dispatch_tool(&mut ctrl, &mut chrome, 1, "tab_read", &json!({ "id": 1 })).is_err());

        // Human clicks "Stop agent" -> all subsequent calls fail.
        ctrl.stop_agent(1);
        assert!(dispatch_tool(&mut ctrl, &mut chrome, 1, "tab_list", &json!({})).is_err());
        assert!(!ctrl.recent_activity(1).is_empty());
    }

    #[test]
    fn runtime_blocks_password_typing_and_redacts_snapshot() {
        let mut rt = AgentRuntime::new(MockChromium::default());
        rt.controller.set_enabled(true);
        assert!(rt.controller.approve(1));

        let open = rt
            .execute_tool(
                1,
                "TestClient",
                &protocol::Tool::Open {
                    address: "https://example.com/".into(),
                    space: None,
                },
            )
            .unwrap();
        let ToolReply::Text(open_val) = open else {
            panic!("expected text");
        };
        let tab_id = open_val["id"].as_u64().unwrap() as u32;

        let snap = rt
            .execute_tool(
                1,
                "TestClient",
                &protocol::Tool::Snapshot {
                    id: tab_id,
                    start: 0,
                    max: 20_000,
                    interactive: false,
                    diff: false,
                },
            )
            .unwrap();
        let ToolReply::Text(snap_val) = snap else {
            panic!("expected text");
        };
        let outline = snap_val["snapshot"].as_str().unwrap();
        assert!(outline.contains("[the person fills this]"));
        assert!(!outline.contains("secret"));

        // Password ref=11 is refused before touching backend.type_text.
        let err = rt
            .execute_tool(
                1,
                "TestClient",
                &protocol::Tool::Type {
                    id: tab_id,
                    element: 11,
                    text: "hunter2".into(),
                    submit: false,
                    ref_is_alias: false,
                },
            )
            .unwrap_err();
        assert_eq!(err, protocol::PASSWORD);
    }

    #[test]
    fn loopback_url_check_enforces_strict_loopback_origins() {
        for ok in [
            "http://127.0.0.1:3000/app",
            "https://127.0.0.1/",
            "http://localhost:8080/api",
            "https://LOCALHOST/test",
            "http://[::1]:5173/",
            "http://[::1]/health",
        ] {
            assert!(is_loopback_url(ok), "expected loopback: {ok}");
        }

        for bad in [
            "https://example.com/",
            "http://localhost.evil.com/",
            "http://127.0.0.1.nip.io/",
            "http://0.0.0.0:3000/",
            "http://[::ffff:127.0.0.1]/",
            "http://user:pass@localhost:3000/",
            "http://localhost@evil.com/",
            "file:///localhost/etc/passwd",
            "ass://settings",
            "not-a-url",
        ] {
            assert!(!is_loopback_url(bad), "expected non-loopback: {bad}");
        }
    }

    #[test]
    fn permission_scope_localhost_only_blocks_external_nav_and_dom_actions() {
        let mut rt = AgentRuntime::new(MockChromium::default());
        rt.controller.set_enabled(true);
        assert!(
            rt.controller
                .approve_with_scope(1, PermissionScope::FullSession)
        );
        assert!(
            rt.controller
                .approve_with_scope(2, PermissionScope::LocalhostOnly)
        );

        // Agent 1 (FullSession) opens an external tab (id=1) and a loopback tab (id=2).
        let _ = rt
            .execute_tool(
                1,
                "FullAgent",
                &protocol::Tool::Open {
                    address: "https://example.com/private".into(),
                    space: None,
                },
            )
            .unwrap();
        let _ = rt
            .execute_tool(
                1,
                "FullAgent",
                &protocol::Tool::Open {
                    address: "http://127.0.0.1:3000/dashboard".into(),
                    space: None,
                },
            )
            .unwrap();

        // Agent 2 (LocalhostOnly) cannot open external URLs.
        let err = rt
            .execute_tool(
                2,
                "LocalAgent",
                &protocol::Tool::Open {
                    address: "https://example.com/".into(),
                    space: None,
                },
            )
            .unwrap_err();
        assert_eq!(err, protocol::SCOPE_DENIED);

        // Agent 2 CAN open localhost, 127.0.0.1, and [::1].
        let opened_v6 = rt
            .execute_tool(
                2,
                "LocalAgent",
                &protocol::Tool::Open {
                    address: "http://[::1]:5173/".into(),
                    space: None,
                },
            )
            .unwrap();
        let ToolReply::Text(v6_val) = opened_v6 else {
            panic!("expected text");
        };
        let v6_tab = v6_val["id"].as_u64().unwrap() as u32;

        // Agent 2 cannot navigate its loopback tab to an external origin.
        let nav_err = rt
            .execute_tool(
                2,
                "LocalAgent",
                &protocol::Tool::Navigate {
                    id: v6_tab,
                    address: "https://evil.example/".into(),
                },
            )
            .unwrap_err();
        assert_eq!(nav_err, protocol::SCOPE_DENIED);

        // Agent 2 cannot read, snapshot, click, console, or network on external tab 1.
        for tool in [
            protocol::Tool::Read {
                id: 1,
                start: 0,
                max: 1000,
                format: "markdown".to_owned(),
            },
            protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 1000,
                interactive: false,
                diff: false,
            },
            protocol::Tool::Console {
                id: 1,
                level: None,
                limit: 10,
            },
            protocol::Tool::Network {
                id: 1,
                limit: 10,
                failed_only: false,
            },
        ] {
            let err = rt.execute_tool(2, "LocalAgent", &tool).unwrap_err();
            assert_eq!(err, protocol::SCOPE_DENIED);
        }

        // Agent 2 CAN read loopback tab 2, and tab_list hides external tab 1.
        assert!(
            rt.execute_tool(
                2,
                "LocalAgent",
                &protocol::Tool::Read {
                    id: 2,
                    start: 0,
                    max: 1000,
                    format: "markdown".to_owned()
                },
            )
            .is_ok()
        );
        let ToolReply::Text(listed) = rt
            .execute_tool(2, "LocalAgent", &protocol::Tool::List)
            .unwrap()
        else {
            panic!("expected text");
        };
        let ids: Vec<u64> = listed["tabs"]
            .as_array()
            .unwrap()
            .iter()
            .map(|t| t["id"].as_u64().unwrap())
            .collect();
        assert!(!ids.contains(&1));
        assert!(ids.contains(&2));
        assert!(ids.contains(&u64::from(v6_tab)));
    }

    #[test]
    fn permission_scope_this_tab_strictly_isolates_single_tab() {
        let mut rt = AgentRuntime::new(MockChromium::default());
        rt.controller.set_enabled(true);
        assert!(
            rt.controller
                .approve_with_scope(1, PermissionScope::FullSession)
        );

        // Create two tabs (id=1 and id=2).
        let _ = rt
            .execute_tool(
                1,
                "Seed",
                &protocol::Tool::Open {
                    address: "https://example.com/a".into(),
                    space: None,
                },
            )
            .unwrap();
        let _ = rt
            .execute_tool(
                1,
                "Seed",
                &protocol::Tool::Open {
                    address: "https://example.com/b".into(),
                    space: None,
                },
            )
            .unwrap();

        // Agent 2 is locked strictly to tab 2.
        assert!(
            rt.controller
                .approve_with_scope(2, PermissionScope::ThisTab(2))
        );

        // Cannot open new tabs.
        assert_eq!(
            rt.execute_tool(
                2,
                "TabAgent",
                &protocol::Tool::Open {
                    address: "https://example.com/c".into(),
                    space: None
                },
            )
            .unwrap_err(),
            protocol::SCOPE_DENIED
        );

        // Cannot touch tab 1.
        for tool in [
            protocol::Tool::Read {
                id: 1,
                start: 0,
                max: 500,
                format: "markdown".to_owned(),
            },
            protocol::Tool::Navigate {
                id: 1,
                address: "https://example.com/x".into(),
            },
            protocol::Tool::Close { id: 1 },
            protocol::Tool::Console {
                id: 1,
                level: None,
                limit: 10,
            },
        ] {
            assert_eq!(
                rt.execute_tool(2, "TabAgent", &tool).unwrap_err(),
                protocol::SCOPE_DENIED
            );
        }

        // Can read and navigate tab 2.
        assert!(
            rt.execute_tool(
                2,
                "TabAgent",
                &protocol::Tool::Read {
                    id: 2,
                    start: 0,
                    max: 500,
                    format: "markdown".to_owned()
                },
            )
            .is_ok()
        );
        assert!(
            rt.execute_tool(
                2,
                "TabAgent",
                &protocol::Tool::Navigate {
                    id: 2,
                    address: "https://example.com/b2".into(),
                },
            )
            .is_ok()
        );

        // tab_list returns ONLY tab 2.
        let ToolReply::Text(listed) = rt
            .execute_tool(2, "TabAgent", &protocol::Tool::List)
            .unwrap()
        else {
            panic!("expected text");
        };
        let tabs = listed["tabs"].as_array().unwrap();
        assert_eq!(tabs.len(), 1);
        assert_eq!(tabs[0]["id"], 2);
    }

    #[test]
    fn tab_console_and_tab_network_strip_secrets_and_cap_entries() {
        let mut rt = AgentRuntime::new(MockChromium::default());
        rt.controller.set_enabled(true);
        assert!(rt.controller.approve(1));

        let ToolReply::Text(opened) = rt
            .execute_tool(
                1,
                "DevAgent",
                &protocol::Tool::Open {
                    address: "http://127.0.0.1:3000/app".into(),
                    space: None,
                },
            )
            .unwrap()
        else {
            panic!("expected text");
        };
        let tab_id = opened["id"].as_u64().unwrap() as u32;

        rt.backend_lock().console_logs.insert(
            tab_id,
            vec![
                ConsoleEntry {
                    level: "info".into(),
                    message: "Boot complete".into(),
                    source: Some("http://127.0.0.1:3000/app.js?token=TOPSECRET&v=2".into()),
                    line: Some(12),
                    timestamp_ms: 100,
                },
                ConsoleEntry {
                    level: "error".into(),
                    message: "Auth failed: Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.signature123 Cookie: sid=xyz123 password=hunter2 sk-live1234567890\n\u{202E}bidi".into(),
                    source: Some("http://user:pass@127.0.0.1:3000/auth.js?api_key=SECRETKEY".into()),
                    line: Some(44),
                    timestamp_ms: 200,
                },
            ],
        );

        let ToolReply::Text(console_val) = rt
            .execute_tool(
                1,
                "DevAgent",
                &protocol::Tool::Console {
                    id: tab_id,
                    level: Some("error".into()),
                    limit: 10,
                },
            )
            .unwrap()
        else {
            panic!("expected text");
        };
        let console_str = console_val.to_string();
        assert_eq!(console_val["total"], 1);
        assert_eq!(console_val["truncated"], false);
        assert!(!console_str.contains("eyJhbGciOiJIUzI1NiJ9"));
        assert!(!console_str.contains("xyz123"));
        assert!(!console_str.contains("hunter2"));
        assert!(!console_str.contains("sk-live1234567890"));
        assert!(!console_str.contains("SECRETKEY"));
        assert!(!console_str.contains("user:pass"));
        assert!(!console_str.contains('\u{202E}'));

        rt.backend_lock().network_logs.insert(
            tab_id,
            vec![
                NetworkEntry {
                    method: "get".into(),
                    url: "https://user:pass@api.example.com:8443/v1/items?page=2&token=SECRET_TOK&api_key=SECRET_KEY&sort=asc".into(),
                    status: 200,
                    duration_ms: 42,
                    resource_type: Some("fetch".into()),
                    headers: vec![
                        ("Authorization".into(), "Bearer supersecret".into()),
                        ("Cookie".into(), "session=secretcookie".into()),
                        ("Set-Cookie".into(), "session=newsecret".into()),
                        ("X-Api-Key".into(), "sk-secret-key".into()),
                        ("Content-Type".into(), "application/json".into()),
                    ],
                },
                NetworkEntry {
                    method: "post".into(),
                    url: "https://api.example.com/v1/login?code=OAUTH_CODE_99&redirect=home".into(),
                    status: 500,
                    duration_ms: 120,
                    resource_type: Some("xhr".into()),
                    headers: vec![("X-Request-Id".into(), "req-789".into())],
                },
            ],
        );

        let ToolReply::Text(net_val) = rt
            .execute_tool(
                1,
                "DevAgent",
                &protocol::Tool::Network {
                    id: tab_id,
                    limit: 50,
                    failed_only: false,
                },
            )
            .unwrap()
        else {
            panic!("expected text");
        };
        let net_str = net_val.to_string();
        assert_eq!(net_val["total"], 2);
        assert_eq!(net_val["entries"][0]["method"], "GET");
        assert_eq!(net_val["entries"][0]["host"], "api.example.com:8443");
        assert_eq!(net_val["entries"][0]["path"], "/v1/items");
        assert_eq!(net_val["entries"][0]["query"], "page=2&sort=asc");
        assert_eq!(net_val["entries"][0]["duration_ms"], 42);
        // Secrets strictly stripped.
        assert!(!net_str.contains("supersecret"));
        assert!(!net_str.contains("secretcookie"));
        assert!(!net_str.contains("newsecret"));
        assert!(!net_str.contains("sk-secret-key"));
        assert!(!net_str.contains("SECRET_TOK"));
        assert!(!net_str.contains("SECRET_KEY"));
        assert!(!net_str.contains("OAUTH_CODE_99"));
        assert!(!net_str.contains("user:pass"));
        assert!(!net_str.to_ascii_lowercase().contains("authorization"));
        assert!(!net_str.to_ascii_lowercase().contains("cookie"));
        // Safe header kept.
        assert!(net_str.contains("application/json"));

        // failed_only filters to 500/0 status codes.
        let ToolReply::Text(failed_val) = rt
            .execute_tool(
                1,
                "DevAgent",
                &protocol::Tool::Network {
                    id: tab_id,
                    limit: 50,
                    failed_only: true,
                },
            )
            .unwrap()
        else {
            panic!("expected text");
        };
        assert_eq!(failed_val["total"], 1);
        assert_eq!(failed_val["entries"][0]["status"], 500);
        assert_eq!(failed_val["entries"][0]["query"], "redirect=home");
    }

    #[test]
    fn field_guards_fail_closed_past_200_and_for_files_pickers_editable_and_frames() {
        let mut nodes = Vec::new();
        let mut root_children = Vec::new();
        for i in 1..=400 {
            let nid = format!("tb_{i}");
            root_children.push(json!(nid));
            nodes.push(json!({
                "nodeId": nid,
                "role": { "value": "textbox" },
                "name": { "value": format!("Field {i}") },
                "backendDOMNodeId": i
            }));
        }
        for (nid, role, name, backend, extra_props, child_ids) in [
            ("pw_401", "textbox", "Password", 401, vec![], vec![]),
            ("file_501", "button", "Choose File", 501, vec![], vec![]),
            ("color_502", "ColorWell", "Color", 502, vec![], vec![]),
            ("popup_503", "PopUpButton", "Country", 503, vec![], vec![]),
            ("date_506", "Date", "Birthday", 506, vec![], vec![]),
            ("dt_507", "DateTime", "Appt", 507, vec![], vec![]),
            ("time_508", "InputTime", "Alarm", 508, vec![], vec![]),
            (
                "edit_504",
                "group",
                "Card",
                504,
                vec![json!({ "name": "editable", "value": { "value": "plaintext" } })],
                vec!["edit_304_text"],
            ),
            (
                "edit_509",
                "generic",
                "",
                509,
                vec![json!({ "name": "editable", "value": { "value": "richtext" } })],
                vec!["edit_309_text"],
            ),
            ("embed_505", "EmbeddedObject", "Embed", 505, vec![], vec![]),
            ("plugin_510", "PluginObject", "Plugin", 510, vec![], vec![]),
            ("fenced_511", "FencedFrame", "Fenced", 511, vec![], vec![]),
        ] {
            root_children.push(json!(nid));
            nodes.push(json!({
                "nodeId": nid,
                "role": { "value": role },
                "name": { "value": name },
                "properties": extra_props,
                "childIds": child_ids,
                "backendDOMNodeId": backend
            }));
        }
        nodes.push(json!({
            "nodeId": "edit_304_text",
            "role": { "value": "StaticText" },
            "name": { "value": "4111-1111-1111-1234" }
        }));
        nodes.push(json!({
            "nodeId": "edit_309_text",
            "role": { "value": "StaticText" },
            "name": { "value": "secret-otp-9999" }
        }));
        nodes.insert(
            0,
            json!({
                "nodeId": "root",
                "role": { "value": "RootWebArea" },
                "childIds": root_children
            }),
        );

        let tree = snapshot::Tree::parse(&json!({ "nodes": nodes }));
        let fields = tree.fields();
        assert!(fields.len() > snapshot::MAX_FIELDS);
        for must_include in [1, 400, 401, 501, 502, 503, 504, 506, 507, 508, 509] {
            assert!(
                fields.contains(&must_include),
                "Tree::fields() must include ref {must_include}"
            );
        }

        // Case 1: kinds populated from tree.fields() (realistic backend).
        let mut classified = HashMap::new();
        for &id in &fields {
            let kind = match id {
                401 => snapshot::Field::Password,
                501 => snapshot::Field::File,
                502 | 503 | 506 | 507 | 508 => snapshot::Field::Picker,
                504 => snapshot::Field::Payment,
                _ => snapshot::Field::Plain,
            };
            classified.insert(id, kind);
        }
        let snap_classified =
            SnapshotData::from_tree("https://shop.example/", "Shop", &tree, &classified);
        // Editable child StaticText MUST be redacted even for Plain editable nodes.
        assert!(!snap_classified.text.contains("4111-1111-1111-1234"));
        assert!(!snap_classified.text.contains("secret-otp-9999"));
        // EmbeddedObject / PluginObject / FencedFrame must never emit interactive refs.
        assert!(!snap_classified.elements.contains_key(&505));
        assert!(!snap_classified.elements.contains_key(&510));
        assert!(!snap_classified.elements.contains_key(&511));
        assert_eq!(
            snapshot::typing_refusal(snap_classified.elements[&401].field),
            Some(protocol::PASSWORD)
        );
        assert_eq!(
            snapshot::click_refusal(snap_classified.elements[&501].field),
            Some(protocol::FILE_INPUT)
        );
        for picker_ref in [502, 503, 506, 507, 508] {
            assert_eq!(
                snapshot::click_refusal(snap_classified.elements[&picker_ref].field),
                Some(protocol::PICKER)
            );
        }
        assert_eq!(
            snapshot::typing_refusal(snap_classified.elements[&504].field),
            Some(protocol::PAYMENT)
        );

        // Case 2: empty/incomplete kinds map -> MUST fail closed, never Field::Plain!
        let empty_kinds = HashMap::new();
        let snap_unclassified =
            SnapshotData::from_tree("https://shop.example/", "Shop", &tree, &empty_kinds);
        assert!(!snap_unclassified.text.contains("4111-1111-1111-1234"));
        assert!(!snap_unclassified.text.contains("secret-otp-9999"));
        assert_eq!(
            snap_unclassified.elements[&401].field,
            snapshot::Field::Unclassified
        );
        assert_eq!(
            snap_unclassified.elements[&501].field,
            snapshot::Field::Unclassified
        );
        assert_eq!(
            snap_unclassified.elements[&502].field,
            snapshot::Field::Picker
        );
        assert_eq!(
            snap_unclassified.elements[&503].field,
            snapshot::Field::Picker
        );
        assert_eq!(
            snap_unclassified.elements[&504].field,
            snapshot::Field::Unclassified
        );
        assert_eq!(
            snap_unclassified.elements[&509].field,
            snapshot::Field::Unclassified
        );
        assert!(snapshot::typing_refusal(snap_unclassified.elements[&401].field).is_some());
        assert!(snapshot::click_refusal(snap_unclassified.elements[&501].field).is_some());
        assert!(snapshot::click_refusal(snap_unclassified.elements[&502].field).is_some());
        assert!(snapshot::click_refusal(snap_unclassified.elements[&303].field).is_some());
        assert!(snapshot::typing_refusal(snap_unclassified.elements[&304].field).is_some());
        assert!(snapshot::typing_refusal(snap_unclassified.elements[&309].field).is_some());
    }

    #[test]
    fn stale_snapshot_refs_evicted_and_seen_on_screen_enforced() {
        struct NavBackend {
            tab: TabInfo,
            click_loading: bool,
            type_loading: bool,
            navigate_on_wait_to: Option<String>,
            clicks: usize,
            types: usize,
        }

        impl Default for NavBackend {
            fn default() -> Self {
                Self {
                    tab: TabInfo {
                        id: 0,
                        address: String::new(),
                        title: String::new(),
                        loading: false,
                        seen_on_screen: false,
                    },
                    click_loading: false,
                    type_loading: false,
                    navigate_on_wait_to: None,
                    clicks: 0,
                    types: 0,
                }
            }
        }

        impl BrowserBackend for NavBackend {
            fn open_tab(&mut self, _agent_id: u64, url: &str) -> Result<u32, String> {
                self.tab = TabInfo {
                    id: 1,
                    address: url.to_owned(),
                    title: "Step".to_owned(),
                    loading: false,
                    seen_on_screen: false,
                };
                Ok(1)
            }
            fn navigate(&mut self, _agent_id: u64, _tab_id: u32, url: &str) -> Result<(), String> {
                self.tab.address = url.to_owned();
                Ok(())
            }
            fn wait_settled(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _seconds: f64,
            ) -> Result<WaitOutcome, String> {
                if let Some(next_url) = self.navigate_on_wait_to.take() {
                    self.tab.address = next_url;
                }
                Ok(WaitOutcome { loading: false })
            }
            fn list_tabs(&self, _agent_id: u64) -> Vec<TabInfo> {
                vec![self.tab.clone()]
            }
            fn close_tab(&mut self, _agent_id: u64, _tab_id: u32) -> Result<(), String> {
                Ok(())
            }
            fn read_text(&mut self, _agent_id: u64, _tab_id: u32) -> Result<String, String> {
                Ok("ok".to_owned())
            }
            fn snapshot(&mut self, _agent_id: u64, _tab_id: u32) -> Result<SnapshotData, String> {
                let ax = json!({
                    "nodes": [
                        { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3"] },
                        { "nodeId": "2", "role": { "value": "textbox" }, "name": { "value": "Input" }, "backendDOMNodeId": 10 },
                        { "nodeId": "3", "role": { "value": "button" }, "name": { "value": "Next" }, "backendDOMNodeId": 12 }
                    ]
                });
                let tree = snapshot::Tree::parse(&ax);
                let mut kinds = HashMap::new();
                kinds.insert(10, snapshot::Field::Plain);
                kinds.insert(12, snapshot::Field::Plain);
                Ok(SnapshotData::from_tree(
                    &self.tab.address,
                    &self.tab.title,
                    &tree,
                    &kinds,
                ))
            }
            fn capture_screenshot_jpeg(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _quality: u8,
            ) -> Result<String, String> {
                Ok("AAAA".to_owned())
            }
            fn click(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
            ) -> Result<ClickOutcome, String> {
                self.clicks += 1;
                Ok(ClickOutcome {
                    loading: self.click_loading,
                    refused_new_tab: false,
                    element: None,
                })
            }
            fn type_text(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
                _text: &str,
                _submit: bool,
            ) -> Result<TypeOutcome, String> {
                self.types += 1;
                Ok(TypeOutcome {
                    loading: self.type_loading,
                    element: None,
                })
            }
        }

        let mut rt = AgentRuntime::new(NavBackend::default());
        rt.controller.set_enabled(true);
        assert!(rt.controller.approve(1));

        rt.execute_tool(
            1,
            "Client",
            &protocol::Tool::Open {
                address: "https://a.example/step1".into(),
                space: None,
            },
        )
        .unwrap();
        rt.execute_tool(
            1,
            "Client",
            &protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 20_000,
                interactive: false,
                diff: false,
            },
        )
        .unwrap();

        // Background tab (seen_on_screen == false): Click and Type(submit=true) MUST be refused.
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Click {
                    id: 1,
                    element: 12,
                    ref_is_alias: false
                }
            )
            .unwrap_err(),
            protocol::NOT_SEEN
        );
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Type {
                    id: 1,
                    element: 10,
                    text: "hello".into(),
                    submit: true,
                    ref_is_alias: false
                },
            )
            .unwrap_err(),
            protocol::NOT_SEEN
        );
        assert_eq!(rt.backend_lock().clicks, 0);
        assert_eq!(rt.backend_lock().types, 0);

        // Non-submit typing works on unseen tab.
        assert!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Type {
                    id: 1,
                    element: 10,
                    text: "draft".into(),
                    submit: false,
                    ref_is_alias: false
                },
            )
            .is_ok()
        );
        assert_eq!(rt.backend_lock().types, 1);

        // User brings tab forward, then page redirects out-of-band -> stale ref returns CHANGED.
        rt.backend_lock().tab.seen_on_screen = true;
        rt.backend_lock().tab.address = "https://b.example/login".to_owned();
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Click {
                    id: 1,
                    element: 12,
                    ref_is_alias: false
                }
            )
            .unwrap_err(),
            protocol::CHANGED
        );
        assert_eq!(rt.backend_lock().clicks, 0);

        // Re-snapshot on Page B, click with loading=true -> evicts snapshot.
        rt.execute_tool(
            1,
            "Client",
            &protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 20_000,
                interactive: false,
                diff: false,
            },
        )
        .unwrap();
        rt.backend_lock().click_loading = true;
        assert!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Click {
                    id: 1,
                    element: 12,
                    ref_is_alias: false
                }
            )
            .is_ok()
        );
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Type {
                    id: 1,
                    element: 10,
                    text: "stale".into(),
                    submit: false,
                    ref_is_alias: false
                },
            )
            .unwrap_err(),
            protocol::NO_ELEMENT
        );

        // Re-snapshot, then Type with loading=true -> evicts snapshot.
        rt.execute_tool(
            1,
            "Client",
            &protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 20_000,
                interactive: false,
                diff: false,
            },
        )
        .unwrap();
        rt.backend_lock().type_loading = true;
        assert!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Type {
                    id: 1,
                    element: 10,
                    text: "go".into(),
                    submit: true,
                    ref_is_alias: false
                },
            )
            .is_ok()
        );
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Click {
                    id: 1,
                    element: 12,
                    ref_is_alias: false
                }
            )
            .unwrap_err(),
            protocol::NO_ELEMENT
        );

        // Re-snapshot, then Wait where URL changes -> evicts snapshot.
        rt.execute_tool(
            1,
            "Client",
            &protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 20_000,
                interactive: false,
                diff: false,
            },
        )
        .unwrap();
        rt.backend_lock().navigate_on_wait_to = Some("https://c.example/done".to_owned());
        assert!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Wait {
                    id: 1,
                    seconds: 0.1,
                },
            )
            .is_ok()
        );
        assert_eq!(
            rt.execute_tool(
                1,
                "Client",
                &protocol::Tool::Click {
                    id: 1,
                    element: 12,
                    ref_is_alias: false
                }
            )
            .unwrap_err(),
            protocol::NO_ELEMENT
        );
    }

    #[test]
    fn localhost_only_scope_fails_closed_on_none_redirects_and_cached_snapshots() {
        struct RedirectBackend {
            tabs: HashMap<u32, TabInfo>,
            redirect_to: Option<String>,
            unlisted_secret_tab: u32,
        }

        impl BrowserBackend for RedirectBackend {
            fn open_tab(&mut self, _agent_id: u64, url: &str) -> Result<u32, String> {
                let id = (self.tabs.len() as u32) + 1;
                self.tabs.insert(
                    id,
                    TabInfo {
                        id,
                        address: url.to_owned(),
                        title: "Tab".to_owned(),
                        loading: false,
                        seen_on_screen: true,
                    },
                );
                Ok(id)
            }
            fn navigate(&mut self, _agent_id: u64, tab_id: u32, url: &str) -> Result<(), String> {
                self.tabs.get_mut(&tab_id).ok_or("no such tab")?.address = url.to_owned();
                Ok(())
            }
            fn wait_settled(
                &mut self,
                _agent_id: u64,
                tab_id: u32,
                _seconds: f64,
            ) -> Result<WaitOutcome, String> {
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                Ok(WaitOutcome { loading: false })
            }
            fn list_tabs(&self, _agent_id: u64) -> Vec<TabInfo> {
                self.tabs.values().cloned().collect()
            }
            fn close_tab(&mut self, _agent_id: u64, _tab_id: u32) -> Result<(), String> {
                Ok(())
            }
            fn read_text(&mut self, _agent_id: u64, tab_id: u32) -> Result<String, String> {
                if tab_id == self.unlisted_secret_tab {
                    return Ok("UNLISTED_EXTERNAL_SECRET".to_owned());
                }
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                Ok("EXTERNAL_BANK_TEXT".to_owned())
            }
            fn snapshot(&mut self, _agent_id: u64, tab_id: u32) -> Result<SnapshotData, String> {
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                let addr = self
                    .tabs
                    .get(&tab_id)
                    .map(|t| t.address.clone())
                    .unwrap_or_default();
                Ok(SnapshotData {
                    address: addr,
                    title: "Snap".to_owned(),
                    text: "0123456789PRIVATE_EXTERNAL_TAIL".to_owned(),
                    elements: HashMap::new(),
                })
            }
            fn capture_screenshot_jpeg(
                &mut self,
                _agent_id: u64,
                tab_id: u32,
                _quality: u8,
            ) -> Result<String, String> {
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                Ok("EXTERNAL_JPEG_B64".to_owned())
            }
            fn click(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
            ) -> Result<ClickOutcome, String> {
                Ok(ClickOutcome::default())
            }
            fn type_text(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
                _text: &str,
                _submit: bool,
            ) -> Result<TypeOutcome, String> {
                Ok(TypeOutcome::default())
            }
            fn read_console(
                &mut self,
                _agent_id: u64,
                tab_id: u32,
            ) -> Result<Vec<ConsoleEntry>, String> {
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                Ok(vec![ConsoleEntry {
                    level: "log".to_owned(),
                    message: "external console entry".to_owned(),
                    source: None,
                    line: None,
                    timestamp_ms: 1,
                }])
            }
            fn read_network(
                &mut self,
                _agent_id: u64,
                tab_id: u32,
            ) -> Result<Vec<NetworkEntry>, String> {
                if let Some(target) = self.redirect_to.clone()
                    && let Some(t) = self.tabs.get_mut(&tab_id)
                {
                    t.address = target;
                }
                Ok(vec![NetworkEntry {
                    method: "GET".to_owned(),
                    url: "https://external.example/api".to_owned(),
                    status: 200,
                    duration_ms: 1,
                    resource_type: None,
                    headers: vec![],
                }])
            }
        }

        let mut rt = AgentRuntime::new(RedirectBackend {
            tabs: HashMap::new(),
            redirect_to: None,
            unlisted_secret_tab: 99,
        });
        rt.controller.set_enabled(true);
        assert!(
            rt.controller
                .approve_with_scope(1, PermissionScope::LocalhostOnly)
        );

        // Vector 1: None target_url under LocalhostOnly MUST fail closed!
        assert_eq!(
            rt.controller.check_scope(1, Some(99), None, false),
            Err(protocol::SCOPE_DENIED)
        );
        assert_eq!(
            rt.controller.check_scope(1, None, None, true),
            Err(protocol::SCOPE_DENIED)
        );
        assert_eq!(
            rt.execute_tool(
                1,
                "LocalAgent",
                &protocol::Tool::Read {
                    id: 99,
                    start: 0,
                    max: 100,
                    format: "markdown".to_owned()
                },
            )
            .unwrap_err(),
            protocol::SCOPE_DENIED
        );

        // Vector 2: Mid-call redirects off loopback MUST be refused (and not cached).
        rt.execute_tool(
            1,
            "LocalAgent",
            &protocol::Tool::Open {
                address: "http://127.0.0.1:3000/".into(),
                space: None,
            },
        )
        .unwrap();
        for tool in [
            protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 100,
                interactive: false,
                diff: false,
            },
            protocol::Tool::Read {
                id: 1,
                start: 0,
                max: 100,
                format: "markdown".to_owned(),
            },
            protocol::Tool::Screenshot { id: 1, quality: 80 },
            protocol::Tool::Console {
                id: 1,
                level: None,
                limit: 10,
            },
            protocol::Tool::Network {
                id: 1,
                limit: 10,
                failed_only: false,
            },
            protocol::Tool::Wait {
                id: 1,
                seconds: 0.1,
            },
        ] {
            rt.backend_lock().tabs.get_mut(&1).unwrap().address =
                "http://127.0.0.1:3000/".to_owned();
            rt.backend_lock().redirect_to = Some("https://external.example/".to_owned());
            assert_eq!(
                rt.execute_tool(1, "LocalAgent", &tool).unwrap_err(),
                protocol::SCOPE_DENIED,
                "expected mid-call redirect to be refused for {tool:?}"
            );
        }
        // Snapshot from redirected call must NOT have been cached.
        rt.backend_lock().tabs.get_mut(&1).unwrap().address = "http://127.0.0.1:3000/".to_owned();
        rt.backend_lock().redirect_to = None;
        assert_eq!(
            rt.execute_tool(
                1,
                "LocalAgent",
                &protocol::Tool::Snapshot {
                    id: 1,
                    start: 5,
                    max: 100,
                    interactive: false,
                    diff: false
                },
            )
            .unwrap_err(),
            protocol::NO_SNAPSHOT
        );

        // Vector 3: Cached external snapshot from before scope downgrade MUST be refused on start > 0.
        assert!(rt.controller.set_scope(1, PermissionScope::FullSession));
        rt.backend_lock().tabs.get_mut(&1).unwrap().address =
            "https://external.example/private".to_owned();
        rt.execute_tool(
            1,
            "LocalAgent",
            &protocol::Tool::Snapshot {
                id: 1,
                start: 0,
                max: 10,
                interactive: false,
                diff: false,
            },
        )
        .unwrap();
        assert!(rt.controller.set_scope(1, PermissionScope::LocalhostOnly));
        rt.backend_lock().tabs.get_mut(&1).unwrap().address = "http://127.0.0.1:3000/".to_owned();
        assert_eq!(
            rt.execute_tool(
                1,
                "LocalAgent",
                &protocol::Tool::Snapshot {
                    id: 1,
                    start: 10,
                    max: 100,
                    interactive: false,
                    diff: false
                },
            )
            .unwrap_err(),
            protocol::SCOPE_DENIED
        );
    }

    #[test]
    fn nested_url_redaction_bounded_on_2mib_thread_stack() {
        let payload = "http://a/?x=".repeat(4000);
        let payload_net = payload.clone();
        let handle = std::thread::Builder::new()
            .name("ass-agent-2mib-recursion-test".to_owned())
            .stack_size(2 * 1024 * 1024)
            .spawn(move || {
                let start = std::time::Instant::now();
                let console_out = redact_console_message(&payload);
                let (host, path, query) = sanitize_network_url(&payload_net);
                let elapsed = start.elapsed();
                assert!(!console_out.is_empty());
                assert!(console_out.chars().count() <= protocol::MAX_CONSOLE_MESSAGE_CHARS + 1);
                assert_eq!(host, "a");
                assert_eq!(path, "/");
                assert!(query.is_some());
                assert!(
                    elapsed < std::time::Duration::from_millis(250),
                    "redaction took too long: {elapsed:?}"
                );
            })
            .expect("spawn 2 MiB thread");
        handle.join().expect("2 MiB thread must not overflow stack");
    }

    #[test]
    fn secret_redaction_blocks_all_six_bypass_classes() {
        let cases = [
            (
                "HTTPS://alice:s3cr3t@api.example.com/v1?code=OAUTH99&sid=SESS1",
                &["alice", "s3cr3t", "OAUTH99", "SESS1"][..],
            ),
            (
                "wss://alice:s3cr3t@api.example.com/ws?code=OAUTH99&sid=SESS1",
                &["alice", "s3cr3t", "OAUTH99", "SESS1"][..],
            ),
            (
                "WS://bob:wssecret@local/stream?token=WSTOK99",
                &["bob", "wssecret", "WSTOK99"][..],
            ),
            (
                r#"{"Cookie": "sid=SESS1", "Set-Cookie": "a=1; Expires=Thu, 01 Jan 2026 00:00:00 GMT, sid=SESS3", "X-Api-Key": "KEY99", "Proxy-Authorization": "Basic PCRED99", "Authorization": "Token AUTH_TOK99", "accessToken": "ATOK99", "refreshToken": "RTOK99", "idToken": "ITOK99", "clientSecret": "CSEC99", "sessionId": "SID99", "privateKey": "PKEY99", "api-key": "HYPHEN_KEY99", "x-api-key": "XHYPHEN99", "access-token": "ATOKHYP99", "auth-token": "AUTHHYP99"}"#,
                &[
                    "SESS1",
                    "SESS3",
                    "KEY99",
                    "PCRED99",
                    "AUTH_TOK99",
                    "ATOK99",
                    "RTOK99",
                    "ITOK99",
                    "CSEC99",
                    "SID99",
                    "PKEY99",
                    "HYPHEN_KEY99",
                    "XHYPHEN99",
                    "ATOKHYP99",
                    "AUTHHYP99",
                ][..],
            ),
            (
                "Bearer  DOUBLE_SPACE_TOK and Basic  ZG91YmxlOnNwYWNl",
                &["DOUBLE_SPACE_TOK", "ZG91YmxlOnNwYWNl"][..],
            ),
            (
                "Set-Cookie: a=1; Expires=Thu, 01 Jan 2026 00:00:00 GMT, sid=SESS2",
                &["a=1", "SESS2"][..],
            ),
            (
                r#"Authorization: Digest username="alice", response="DIGEST_HASH_99""#,
                &["alice", "DIGEST_HASH_99"][..],
            ),
        ];

        for (raw, forbidden) in cases {
            let redacted = redact_console_message(raw);
            for secret in forbidden {
                assert!(
                    !redacted.contains(secret),
                    "secret `{secret}` leaked in redacted output `{redacted}` for input `{raw}`"
                );
            }
        }

        // Also check sanitize_source_url directly for uppercase HTTPS and wss://.
        let src_https =
            sanitize_source_url("HTTPS://alice:s3cr3t@api.example.com/v1?code=OAUTH99&sid=SESS1");
        assert_eq!(src_https, "https://api.example.com/v1");
        let src_wss =
            sanitize_source_url("wss://alice:s3cr3t@api.example.com/ws?code=OAUTH99&sid=SESS1");
        assert_eq!(src_wss, "wss://api.example.com/ws");

        // Also check nested uppercase URL and multi-space Bearer inside sanitize_network_entries.
        let (net, _, _) = sanitize_network_entries(
            &[NetworkEntry {
                method: "GET".to_owned(),
                url: "https://api.example.com/v1?next=HTTPS://alice:s3cr3t@api.example.com/?code=OAUTH99"
                    .to_owned(),
                status: 200,
                duration_ms: 5,
                resource_type: None,
                headers: vec![(
                    "x-request-id".to_owned(),
                    "Bearer  NET_DOUBLE_SPACE_TOK".to_owned(),
                )],
            }],
            10,
            false,
        );
        let serialized = serde_json::to_string(&net).unwrap();
        assert!(!serialized.contains("s3cr3t"));
        assert!(!serialized.contains("OAUTH99"));
        assert!(!serialized.contains("NET_DOUBLE_SPACE_TOK"));
    }

    #[test]
    fn consequential_action_classifier_handles_real_labels_and_avoids_benign_views() {
        assert!(
            is_consequential_action("button", "Place your order", "https://shop.example/")
                .is_some()
        );
        assert!(is_consequential_action("button", "Pay", "https://shop.example/").is_some());
        assert!(is_consequential_action("button", "Buy", "https://shop.example/").is_some());
        assert!(is_consequential_action("button", "Send", "https://mail.example/").is_some());
        assert!(is_consequential_action("button", "Delete", "https://app.example/").is_some());
        assert!(is_consequential_action("button", "", "https://shop.example/checkout").is_some());
        assert!(
            is_consequential_action("form_submit", "Confirm", "https://bank.example/transfer")
                .is_some()
        );

        // Benign read/search views must NOT false-positive.
        assert!(
            is_consequential_action("link", "Purchase history", "https://shop.example/account")
                .is_none()
        );
        assert!(
            is_consequential_action("link", "Order history", "https://shop.example/account")
                .is_none()
        );
        assert!(
            is_consequential_action("button", "Search", "https://example.com/search").is_none()
        );
        assert!(is_consequential_action("button", "", "https://example.com/blog").is_none());
    }

    #[test]
    fn diff_outlines_ignores_ref_renumbering_when_element_inserted() {
        let prev = "- button \"Home\" [ref=@e1]\n- button \"Docs\" [ref=@e2]\n- button \"About\" [ref=@e3]\n";
        let curr = "- button \"New Banner\" [ref=@e1]\n- button \"Home\" [ref=@e2]\n- button \"Docs\" [ref=@e3]\n- button \"About\" [ref=@e4]\n";
        let diff = snapshot::diff_outlines(prev, curr);
        assert!(!diff.unchanged);
        assert_eq!(diff.removed, 0);
        assert_eq!(diff.added, 1);
        assert!(diff.text.contains("New Banner"));
        assert!(!diff.text.contains("Docs"));
    }
}
