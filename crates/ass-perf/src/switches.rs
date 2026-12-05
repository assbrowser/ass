//! Strict Chromium release command-line switch allowlist & de-bloat policy.
//!
//! Enforces a default-deny allowlist on release command lines so local callers or
//! launcher wrappers cannot weaken sandboxing, TLS verification, origin isolation,
//! bundle identity, or unauthenticated remote debugging — while emitting ass's
//! verified de-bloat flags (telemetry, RLZ/first-run probing, Google promos, AI mode).

use serde::{Deserialize, Serialize};
use std::fmt;

/// Standalone Chromium switches emitted in every release build to remove telemetry,
/// first-run Initial Preferences lookups, Google promos, and background bloat.
///
/// Note on RLZ: compile-time `enable_rlz = false` (`chromium/args.gn`) plus empty
/// brand lookup removes RLZ code; `--no-first-run` and `--disable-background-networking`
/// block runtime startup probes without relying on non-existent RLZ switches.
pub const DEBLOAT_FLAGS: &[&str] = &[
    "--no-first-run",
    "--no-default-browser-check",
    "--no-pings",
    "--disable-background-networking",
    "--disable-domain-reliability",
    "--disable-sync",
    "--disable-default-apps",
    "--disable-component-extensions-with-background-pages",
    "--metrics-recording-only",
    "--disable-logging",
    "--disable-chrome-login-prompt",
];

/// Chromium `base::Feature` names disabled by default in release builds
/// (AI mode bloat, Google search preconnects, promos, ad auction APIs, bundle cloning).
pub const DEBLOAT_DISABLED_FEATURES: &[&str] = &[
    "AimEnabled",
    "PreconnectToSearch",
    "OptimizationHints",
    "OptimizationGuideModelDownloading",
    "LensOverlay",
    "WhatsNewUI",
    "ChromeTipsInMainMenu",
    "ShoppingList",
    "AutofillServerCommunication",
    "FencedFrames",
    "Fledge",
    "AdInterestGroupAPI",
    "BrowsingTopics",
    "ConversionMeasurement",
    "MacAppCodeSignClone",
    "BackoffInDownloading",
];

/// Blink runtime features disabled in release builds.
pub const DEBLOAT_DISABLED_BLINK_FEATURES: &[&str] = &["FencedFrames"];

/// Policy controls for switch validation.
///
/// [`PolicyOptions::default()`] enforces strict release mode: remote debugging and
/// test-only flags are rejected, and ass's de-bloat switches are emitted.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PolicyOptions {
    /// Allows `--remote-debugging-port`, `--remote-debugging-pipe`, loopback
    /// `--remote-debugging-address`, and restricted `--remote-allow-origins`.
    pub allow_remote_debugging: bool,
    /// Allows isolated test flags (`--use-mock-keychain`, `--headless`, `--mute-audio`, `--enable-logging`).
    pub allow_test_flags: bool,
    /// Emits ass's verified de-bloat switch set in [`SanitizeOutcome::final_argv`].
    pub emit_debloat_switches: bool,
}

impl Default for PolicyOptions {
    fn default() -> Self {
        Self::release()
    }
}

impl PolicyOptions {
    /// Strict release policy: rejects all dangerous/debug/test flags and emits de-bloat switches.
    #[must_use]
    pub const fn release() -> Self {
        Self {
            allow_remote_debugging: false,
            allow_test_flags: false,
            emit_debloat_switches: true,
        }
    }
}

/// Reason a command-line argument was rejected by the release switch policy.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum RejectReason {
    EmptyArgument,
    ControlCharacter,
    MalformedSwitch,
    DangerousFlag,
    OptInRequired,
    NotAllowlisted,
    MissingValue,
    UnexpectedValue,
    InvalidValue,
    DangerousValue,
    DangerousUrlScheme,
}

impl fmt::Display for RejectReason {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let msg = match self {
            Self::EmptyArgument => "empty argument",
            Self::ControlCharacter => "contains NUL or control character",
            Self::MalformedSwitch => "malformed switch syntax",
            Self::DangerousFlag => "dangerous security/isolation/policy flag forbidden in release",
            Self::OptInRequired => "requires explicit opt-in",
            Self::NotAllowlisted => "switch is not on the release allowlist",
            Self::MissingValue => "switch requires a non-empty value",
            Self::UnexpectedValue => "boolean switch does not accept a value",
            Self::InvalidValue => "invalid value for switch",
            Self::DangerousValue => "unsafe value rejected by release policy",
            Self::DangerousUrlScheme => "disallowed URL scheme",
        };
        f.write_str(msg)
    }
}

/// Single rejected argument recorded during argv validation/sanitization.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RejectedSwitch {
    pub raw: String,
    pub normalized_name: Option<String>,
    pub reason: RejectReason,
}

/// Result of sanitizing user argv alongside ass's de-bloat switches.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SanitizeOutcome {
    pub accepted_user_args: Vec<String>,
    pub rejected: Vec<RejectedSwitch>,
    pub final_argv: Vec<String>,
}

impl SanitizeOutcome {
    /// Returns `true` if every user argument passed the allowlist with zero rejections.
    #[must_use]
    pub fn is_clean(&self) -> bool {
        self.rejected.is_empty()
    }
}

/// Error returned by [`validate_argv`] and [`build_release_argv`] on any disallowed switch.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SwitchPolicyError {
    pub rejected: Vec<RejectedSwitch>,
}

impl fmt::Display for SwitchPolicyError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "release switch policy rejected {} argument(s)",
            self.rejected.len()
        )?;
        for item in &self.rejected {
            write!(f, "; {}: {}", item.raw, item.reason)?;
        }
        Ok(())
    }
}

impl std::error::Error for SwitchPolicyError {}

#[derive(Clone, Copy)]
enum ValueKind {
    None,
    NonEmptyText,
    DirectoryPath,
    ProxySpec,
    ProfileDirName,
    HttpsUrl,
    AppUrl,
    PositiveScale,
    Dimensions,
    Coordinates,
    Port,
    LoopbackAddress,
    LoopbackOrigins,
}

enum SwitchRule {
    Allow(ValueKind),
    Dangerous,
    OptInRemoteDebug(ValueKind),
    OptInTest(ValueKind),
    NotAllowlisted,
}

/// Emits ass's verified Chromium 158 de-bloat command-line switches.
#[must_use]
pub fn debloat_switches() -> Vec<String> {
    let mut out: Vec<String> = DEBLOAT_FLAGS.iter().map(|s| (*s).to_owned()).collect();
    out.push(format!(
        "--disable-blink-features={}",
        DEBLOAT_DISABLED_BLINK_FEATURES.join(",")
    ));
    out.push(format!(
        "--disable-features={}",
        DEBLOAT_DISABLED_FEATURES.join(",")
    ));
    out
}

/// Validates user `args` (excluding `argv[0]`) against `options` and returns only the
/// sanitized user arguments if all pass, or [`SwitchPolicyError`] naming all rejections.
pub fn validate_argv<S: AsRef<str>>(
    args: &[S],
    options: &PolicyOptions,
) -> Result<Vec<String>, SwitchPolicyError> {
    let outcome = sanitize_argv(args, options);
    if outcome.rejected.is_empty() {
        Ok(outcome.accepted_user_args)
    } else {
        Err(SwitchPolicyError {
            rejected: outcome.rejected,
        })
    }
}

/// Validates user `args` (excluding `argv[0]`) against `options` and returns the full
/// release argv (ass de-bloat switches first, followed by validated user args).
pub fn build_release_argv<S: AsRef<str>>(
    args: &[S],
    options: &PolicyOptions,
) -> Result<Vec<String>, SwitchPolicyError> {
    let outcome = sanitize_argv(args, options);
    if outcome.rejected.is_empty() {
        Ok(outcome.final_argv)
    } else {
        Err(SwitchPolicyError {
            rejected: outcome.rejected,
        })
    }
}

/// Evaluates arbitrary user `args` (excluding `argv[0]`), separating accepted arguments from
/// rejected ones, and builds `final_argv` with ass's de-bloat switches prepended when configured.
#[must_use]
pub fn sanitize_argv<S: AsRef<str>>(args: &[S], options: &PolicyOptions) -> SanitizeOutcome {
    let mut accepted_user_args = Vec::new();
    let mut rejected = Vec::new();
    let mut after_double_dash = false;
    let mut i = 0;

    while i < args.len() {
        let raw = args[i].as_ref();
        i += 1;

        if raw.is_empty() {
            rejected.push(reject(raw, None, RejectReason::EmptyArgument));
            continue;
        }
        if has_control_chars(raw) {
            rejected.push(reject(raw, None, RejectReason::ControlCharacter));
            continue;
        }

        if after_double_dash {
            match validate_positional(raw, true) {
                Ok(()) => accepted_user_args.push(raw.to_owned()),
                Err(reason) => rejected.push(reject(raw, None, reason)),
            }
            continue;
        }

        if raw == "--" {
            after_double_dash = true;
            accepted_user_args.push("--".to_owned());
            continue;
        }

        if !raw.starts_with('-') {
            match validate_positional(raw, false) {
                Ok(()) => accepted_user_args.push(raw.to_owned()),
                Err(reason) => rejected.push(reject(raw, None, reason)),
            }
            continue;
        }

        // Handle macOS LaunchServices Process Serial Number (`-psn_0_12345`) safely.
        if is_macos_psn(raw) {
            accepted_user_args.push(raw.to_owned());
            continue;
        }

        let Some((name, inline_value)) = parse_switch_token(raw) else {
            rejected.push(reject(raw, None, RejectReason::MalformedSwitch));
            continue;
        };

        let rule = classify_switch(&name);
        let (allowed, value_kind, deny_reason) = match rule {
            SwitchRule::Allow(kind) => (true, kind, RejectReason::NotAllowlisted),
            SwitchRule::Dangerous => (false, ValueKind::None, RejectReason::DangerousFlag),
            SwitchRule::OptInRemoteDebug(kind) => (
                options.allow_remote_debugging,
                kind,
                RejectReason::OptInRequired,
            ),
            SwitchRule::OptInTest(kind) => {
                (options.allow_test_flags, kind, RejectReason::OptInRequired)
            }
            SwitchRule::NotAllowlisted => (false, ValueKind::None, RejectReason::NotAllowlisted),
        };

        // Consume an immediately following non-flag value token for two-token switches
        // (e.g. `--remote-debugging-port 9222` or `--user-data-dir /tmp/profile`).
        let mut consumed_next: Option<&str> = None;
        let effective_value = match (inline_value, value_kind) {
            (Some(val), _) => Some(val),
            (None, ValueKind::None) => None,
            (None, _) => {
                if let Some(next) = args.get(i).map(AsRef::as_ref)
                    && !next.is_empty()
                    && !next.starts_with('-')
                    && next != "--"
                {
                    consumed_next = Some(next);
                    i += 1;
                    Some(next)
                } else {
                    None
                }
            }
        };

        let combined_raw = match consumed_next {
            Some(val) => format!("{raw} {val}"),
            None => raw.to_owned(),
        };

        if !allowed {
            rejected.push(reject(&combined_raw, Some(name), deny_reason));
            continue;
        }

        if let Some(val) = effective_value
            && has_control_chars(val)
        {
            rejected.push(reject(
                &combined_raw,
                Some(name),
                RejectReason::ControlCharacter,
            ));
            continue;
        }

        match validate_switch_value(value_kind, effective_value) {
            Ok(normalized_arg) => {
                let emitted = match normalized_arg {
                    Some(val) => format!("--{name}={val}"),
                    None => format!("--{name}"),
                };
                accepted_user_args.push(emitted);
            }
            Err(reason) => rejected.push(reject(&combined_raw, Some(name), reason)),
        }
    }

    let mut final_argv = if options.emit_debloat_switches {
        debloat_switches()
    } else {
        Vec::new()
    };
    final_argv.extend(accepted_user_args.iter().cloned());

    SanitizeOutcome {
        accepted_user_args,
        rejected,
        final_argv,
    }
}

fn reject(raw: &str, normalized_name: Option<String>, reason: RejectReason) -> RejectedSwitch {
    RejectedSwitch {
        raw: raw.to_owned(),
        normalized_name,
        reason,
    }
}

fn has_control_chars(s: &str) -> bool {
    s.bytes().any(|b| b < 0x20 || b == 0x7F)
}

fn is_macos_psn(raw: &str) -> bool {
    let Some(rest) = raw.strip_prefix("-psn_") else {
        return false;
    };
    !rest.is_empty() && rest.bytes().all(|b| b.is_ascii_digit() || b == b'_')
}

fn parse_switch_token(raw: &str) -> Option<(String, Option<&str>)> {
    if raw.starts_with("---") || raw == "-" || raw == "--" {
        return None;
    }
    let body = raw.strip_prefix("--").or_else(|| raw.strip_prefix('-'))?;
    if body.is_empty() || body.starts_with('=') {
        return None;
    }
    let (name_raw, value) = match body.split_once('=') {
        Some((k, v)) => (k, Some(v)),
        None => (body, None),
    };
    if name_raw.is_empty()
        || !name_raw
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
    {
        return None;
    }
    Some((name_raw.to_ascii_lowercase(), value))
}

fn classify_switch(name: &str) -> SwitchRule {
    match name {
        // Explicit dangerous security, sandbox, TLS, process-isolation, and policy flags.
        "no-sandbox"
        | "no-zygote"
        | "disable-setuid-sandbox"
        | "disable-seccomp-filter-sandbox"
        | "disable-namespace-sandbox"
        | "disable-gpu-sandbox"
        | "single-process"
        | "in-process-gpu"
        | "disable-site-isolation-trials"
        | "disable-site-isolation-for-policy"
        | "renderer-cmd-prefix"
        | "utility-cmd-prefix"
        | "gpu-launcher"
        | "browser-subprocess-path"
        | "js-flags"
        | "disable-web-security"
        | "allow-running-insecure-content"
        | "ignore-certificate-errors"
        | "ignore-certificate-errors-spki-list"
        | "ignore-ssl-errors"
        | "allow-insecure-localhost"
        | "unsafely-treat-insecure-origin-as-secure"
        | "allow-file-access-from-files"
        | "allow-universal-access-from-files"
        | "force-first-run"
        | "main-bundle-path"
        | "disable-prompt-on-repost"
        | "disable-best-effort-tasks"
        | "component-updater"
        | "load-extension"
        | "disable-extensions-except"
        | "enable-features"
        | "disable-features"
        | "enable-blink-features"
        | "disable-blink-features"
        | "enable-print-preview"
        | "optimization-guide-manifest-override"
        | "autofill-server-url"
        | "rlz-ping-delay"
        | "force-rlz" => SwitchRule::Dangerous,

        // Remote debugging flags: strictly forbidden unless explicitly opted in.
        "remote-debugging-port" => SwitchRule::OptInRemoteDebug(ValueKind::Port),
        "remote-debugging-pipe" => SwitchRule::OptInRemoteDebug(ValueKind::None),
        "remote-debugging-address" => SwitchRule::OptInRemoteDebug(ValueKind::LoopbackAddress),
        "remote-allow-origins" => SwitchRule::OptInRemoteDebug(ValueKind::LoopbackOrigins),

        // Isolated test harness flags: forbidden in release unless explicitly opted in.
        "use-mock-keychain" | "headless" | "mute-audio" | "enable-logging" => {
            SwitchRule::OptInTest(ValueKind::None)
        }

        // Strict release allowlist: boolean flags.
        "incognito"
        | "new-window"
        | "restore-last-session"
        | "start-maximized"
        | "start-fullscreen"
        | "force-dark-mode"
        | "force-renderer-accessibility"
        | "disable-renderer-accessibility"
        | "disable-gpu"
        | "disable-gpu-compositing"
        | "no-proxy-server"
        | "version"
        | "help" => SwitchRule::Allow(ValueKind::None),

        // Strict release allowlist: valued flags.
        "lang" => SwitchRule::Allow(ValueKind::NonEmptyText),
        "user-data-dir" => SwitchRule::Allow(ValueKind::DirectoryPath),
        "proxy-server" | "proxy-bypass-list" => SwitchRule::Allow(ValueKind::ProxySpec),
        "profile-directory" => SwitchRule::Allow(ValueKind::ProfileDirName),
        "app" => SwitchRule::Allow(ValueKind::AppUrl),
        "proxy-pac-url" => SwitchRule::Allow(ValueKind::HttpsUrl),
        "force-device-scale-factor" => SwitchRule::Allow(ValueKind::PositiveScale),
        "window-size" => SwitchRule::Allow(ValueKind::Dimensions),
        "window-position" => SwitchRule::Allow(ValueKind::Coordinates),

        // Default-deny everything else.
        _ => SwitchRule::NotAllowlisted,
    }
}

fn validate_positional(raw: &str, after_double_dash: bool) -> Result<(), RejectReason> {
    if raw.trim().is_empty() {
        return Err(RejectReason::EmptyArgument);
    }
    if has_control_chars(raw) {
        return Err(RejectReason::ControlCharacter);
    }
    if !after_double_dash && raw.trim_start().starts_with('-') {
        return Err(RejectReason::MalformedSwitch);
    }
    validate_web_url(raw, true, true, RejectReason::DangerousUrlScheme)
}

fn validate_web_url(
    raw: &str,
    allow_http_any: bool,
    allow_http_loopback: bool,
    bad_scheme_reason: RejectReason,
) -> Result<(), RejectReason> {
    if has_control_chars(raw) {
        return Err(RejectReason::ControlCharacter);
    }
    if raw.chars().any(char::is_whitespace) {
        return Err(RejectReason::DangerousValue);
    }

    let Some(scheme_end) = raw.find("://") else {
        return Err(bad_scheme_reason);
    };
    let scheme = &raw[..scheme_end];
    let rest = &raw[scheme_end + 3..];
    let is_https = if scheme.eq_ignore_ascii_case("https") {
        true
    } else if scheme.eq_ignore_ascii_case("http") {
        false
    } else {
        return Err(bad_scheme_reason);
    };

    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    let (host, _port) = parse_strict_authority(authority)?;

    if !is_https && !allow_http_any {
        if allow_http_loopback && is_loopback_host(&host) {
            return Ok(());
        }
        return Err(RejectReason::DangerousValue);
    }

    Ok(())
}

fn parse_strict_authority(authority: &str) -> Result<(String, Option<u16>), RejectReason> {
    if authority.is_empty()
        || authority.contains('@')
        || authority.contains('\\')
        || authority.contains('%')
        || authority.chars().any(char::is_whitespace)
    {
        return Err(RejectReason::DangerousValue);
    }

    if let Some(after_open) = authority.strip_prefix('[') {
        let Some(close) = after_open.find(']') else {
            return Err(RejectReason::DangerousValue);
        };
        let inner = &after_open[..close];
        let ipv6: std::net::Ipv6Addr = inner.parse().map_err(|_| RejectReason::DangerousValue)?;
        let tail = &after_open[close + 1..];
        let port = if tail.is_empty() {
            None
        } else {
            let port_str = tail.strip_prefix(':').ok_or(RejectReason::DangerousValue)?;
            Some(parse_strict_port(port_str)?)
        };
        return Ok((format!("[{ipv6}]"), port));
    }

    let (raw_host, port) = if let Some(colon) = authority.rfind(':') {
        let h = &authority[..colon];
        let port_str = &authority[colon + 1..];
        if h.is_empty() || h.contains(':') {
            return Err(RejectReason::DangerousValue);
        }
        (h, Some(parse_strict_port(port_str)?))
    } else {
        (authority, None)
    };

    let host_trimmed = raw_host.strip_suffix('.').unwrap_or(raw_host);
    if host_trimmed.is_empty()
        || host_trimmed.starts_with('.')
        || host_trimmed.ends_with('.')
        || host_trimmed.contains("..")
        || !host_trimmed
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.')
    {
        return Err(RejectReason::DangerousValue);
    }

    for label in host_trimmed.split('.') {
        if label.is_empty() || label.starts_with('-') || label.ends_with('-') {
            return Err(RejectReason::DangerousValue);
        }
    }

    Ok((host_trimmed.to_ascii_lowercase(), port))
}

fn parse_strict_port(port_str: &str) -> Result<u16, RejectReason> {
    if port_str.is_empty() || !port_str.bytes().all(|b| b.is_ascii_digit()) {
        return Err(RejectReason::InvalidValue);
    }
    let port: u16 = port_str.parse().map_err(|_| RejectReason::InvalidValue)?;
    if port == 0 {
        return Err(RejectReason::InvalidValue);
    }
    Ok(port)
}

fn is_loopback_host(canonical_host: &str) -> bool {
    canonical_host == "127.0.0.1" || canonical_host == "localhost" || canonical_host == "[::1]"
}

fn validate_loopback_origin(origin: &str) -> Result<String, RejectReason> {
    if origin.is_empty()
        || origin.contains('*')
        || has_control_chars(origin)
        || origin.chars().any(char::is_whitespace)
    {
        return Err(RejectReason::DangerousValue);
    }

    let Some(scheme_end) = origin.find("://") else {
        return Err(RejectReason::DangerousValue);
    };
    let scheme = &origin[..scheme_end];
    let rest = &origin[scheme_end + 3..];
    let scheme_lower = if scheme.eq_ignore_ascii_case("https") {
        "https"
    } else if scheme.eq_ignore_ascii_case("http") {
        "http"
    } else {
        return Err(RejectReason::DangerousValue);
    };

    // An origin must be strictly `scheme://host[:port]` with no path, query, or fragment.
    if rest.contains(['/', '?', '#']) {
        return Err(RejectReason::DangerousValue);
    }

    let (host, port) = parse_strict_authority(rest)?;
    if !is_loopback_host(&host) {
        return Err(RejectReason::DangerousValue);
    }

    match port {
        Some(p) => Ok(format!("{scheme_lower}://{host}:{p}")),
        None => Ok(format!("{scheme_lower}://{host}")),
    }
}

fn validate_switch_value(
    kind: ValueKind,
    value: Option<&str>,
) -> Result<Option<String>, RejectReason> {
    match kind {
        ValueKind::None => match value {
            None => Ok(None),
            Some(_) => Err(RejectReason::UnexpectedValue),
        },
        ValueKind::NonEmptyText => {
            let v = require_non_empty(value)?;
            Ok(Some(v.to_owned()))
        }
        ValueKind::DirectoryPath => {
            let v = require_non_empty(value)?;
            if has_control_chars(v) {
                return Err(RejectReason::ControlCharacter);
            }
            if v.split(['/', '\\']).any(|seg| seg == "..")
                || std::path::Path::new(v)
                    .components()
                    .any(|c| matches!(c, std::path::Component::ParentDir))
            {
                return Err(RejectReason::DangerousValue);
            }
            Ok(Some(v.to_owned()))
        }
        ValueKind::ProxySpec => {
            let v = require_non_empty(value)?;
            if has_control_chars(v) {
                return Err(RejectReason::ControlCharacter);
            }
            if v.chars().any(char::is_whitespace) {
                return Err(RejectReason::DangerousValue);
            }
            Ok(Some(v.to_owned()))
        }
        ValueKind::ProfileDirName => {
            let v = require_non_empty(value)?;
            if v == "." || v == ".." || v.contains('/') || v.contains('\\') {
                return Err(RejectReason::DangerousValue);
            }
            Ok(Some(v.to_owned()))
        }
        ValueKind::HttpsUrl => {
            let v = require_non_empty(value)?;
            validate_web_url(v, false, false, RejectReason::DangerousValue)?;
            Ok(Some(v.to_owned()))
        }
        ValueKind::AppUrl => {
            let v = require_non_empty(value)?;
            validate_web_url(v, false, true, RejectReason::DangerousValue)?;
            Ok(Some(v.to_owned()))
        }
        ValueKind::PositiveScale => {
            let v = require_non_empty(value)?;
            let parsed: f64 = v.parse().map_err(|_| RejectReason::InvalidValue)?;
            if !parsed.is_finite() || !(0.5..=8.0).contains(&parsed) {
                return Err(RejectReason::InvalidValue);
            }
            Ok(Some(v.to_owned()))
        }
        ValueKind::Dimensions => {
            let v = require_non_empty(value)?;
            let (w_raw, h_raw) = v.split_once(',').ok_or(RejectReason::InvalidValue)?;
            let w: u32 = w_raw.parse().map_err(|_| RejectReason::InvalidValue)?;
            let h: u32 = h_raw.parse().map_err(|_| RejectReason::InvalidValue)?;
            if w == 0 || h == 0 || w > 16_384 || h > 16_384 {
                return Err(RejectReason::InvalidValue);
            }
            Ok(Some(format!("{w},{h}")))
        }
        ValueKind::Coordinates => {
            let v = require_non_empty(value)?;
            let (x_raw, y_raw) = v.split_once(',').ok_or(RejectReason::InvalidValue)?;
            let x: i32 = x_raw.parse().map_err(|_| RejectReason::InvalidValue)?;
            let y: i32 = y_raw.parse().map_err(|_| RejectReason::InvalidValue)?;
            if !(-16_384..=16_384).contains(&x) || !(-16_384..=16_384).contains(&y) {
                return Err(RejectReason::InvalidValue);
            }
            Ok(Some(format!("{x},{y}")))
        }
        ValueKind::Port => {
            let v = require_non_empty(value)?;
            if !v.bytes().all(|b| b.is_ascii_digit()) {
                return Err(RejectReason::InvalidValue);
            }
            let port: u16 = v.parse().map_err(|_| RejectReason::InvalidValue)?;
            Ok(Some(port.to_string()))
        }
        ValueKind::LoopbackAddress => {
            let v = require_non_empty(value)?;
            if v.eq_ignore_ascii_case("127.0.0.1")
                || v == "::1"
                || v.eq_ignore_ascii_case("localhost")
            {
                Ok(Some(v.to_owned()))
            } else {
                Err(RejectReason::DangerousValue)
            }
        }
        ValueKind::LoopbackOrigins => {
            let v = require_non_empty(value)?;
            let mut cleaned = Vec::new();
            for item in v.split(',') {
                let origin = validate_loopback_origin(item.trim())?;
                cleaned.push(origin);
            }
            if cleaned.is_empty() {
                return Err(RejectReason::MissingValue);
            }
            Ok(Some(cleaned.join(",")))
        }
    }
}

fn require_non_empty(value: Option<&str>) -> Result<&str, RejectReason> {
    match value {
        Some(v) if !v.trim().is_empty() => Ok(v),
        _ => Err(RejectReason::MissingValue),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;

    #[test]
    fn rejects_all_explicit_dangerous_flags_in_release_builds() {
        let dangerous = [
            "--no-sandbox",
            "-no-sandbox",
            "--NO-SANDBOX",
            "--no-sandbox=1",
            "--disable-web-security",
            "--allow-running-insecure-content",
            "--ignore-certificate-errors",
            "--ignore-certificate-errors-spki-list=abc",
            "--remote-debugging-port=9222",
            "--remote-debugging-pipe",
            "--single-process",
            "--disable-site-isolation-trials",
            "--allow-file-access-from-files",
            "--allow-universal-access-from-files",
            "--force-first-run",
            "--main-bundle-path=/tmp/Evil.app",
            "--disable-prompt-on-repost",
            "--disable-best-effort-tasks",
            "--component-updater=url-source=https://evil.test",
            "--load-extension=/tmp/ext",
            "--disable-features=*MacAppCodeSignClone",
            "--enable-features=AimEnabled",
            "--js-flags=--expose-gc",
        ];

        let opts = PolicyOptions::release();
        for flag in dangerous {
            let err = validate_argv(&[flag], &opts)
                .expect_err(&format!("expected dangerous flag to be rejected: {flag}"));
            assert_eq!(err.rejected.len(), 1, "for {flag}");
            assert!(
                matches!(
                    err.rejected[0].reason,
                    RejectReason::DangerousFlag | RejectReason::OptInRequired
                ),
                "unexpected reason for {flag}: {:?}",
                err.rejected[0].reason
            );
        }
    }

    #[test]
    fn rejects_two_token_remote_debugging_unless_opted_in() {
        let args = ["--remote-debugging-port", "9222", "--incognito"];

        // Default release policy rejects remote-debugging-port.
        let strict = PolicyOptions::release();
        let err = validate_argv(&args, &strict).expect_err("must reject without opt-in");
        assert_eq!(err.rejected.len(), 1);
        assert_eq!(
            err.rejected[0].normalized_name.as_deref(),
            Some("remote-debugging-port")
        );
        assert_eq!(err.rejected[0].reason, RejectReason::OptInRequired);

        // Explicit opt-in accepts valid port and canonicalizes `--key=value`.
        let opted_in = PolicyOptions {
            allow_remote_debugging: true,
            ..PolicyOptions::release()
        };
        let accepted = validate_argv(&args, &opted_in).expect("must allow with opt-in");
        assert_eq!(
            accepted,
            vec!["--remote-debugging-port=9222", "--incognito"]
        );

        // Even with opt-in, invalid port, non-loopback bind, and wildcard origins are rejected.
        for bad in [
            "--remote-debugging-port=not-a-port",
            "--remote-debugging-port=70000",
            "--remote-debugging-address=0.0.0.0",
            "--remote-allow-origins=*",
        ] {
            assert!(
                validate_argv(&[bad], &opted_in).is_err(),
                "must still reject unsafe remote debugging option: {bad}"
            );
        }
    }

    #[test]
    fn two_token_missing_value_does_not_swallow_following_dangerous_flag() {
        let args = ["--user-data-dir", "--no-sandbox"];
        let err = validate_argv(&args, &PolicyOptions::release()).expect_err("must reject both");
        assert_eq!(err.rejected.len(), 2);
        assert_eq!(err.rejected[0].reason, RejectReason::MissingValue);
        assert_eq!(err.rejected[1].reason, RejectReason::DangerousFlag);
    }

    #[test]
    fn default_denies_unknown_switches_and_unsafe_values() {
        let cases = [
            vec!["--some-undocumented-chromium-flag"],
            vec!["--profile-directory=../OtherProfile"],
            vec!["--profile-directory=a/b"],
            vec!["--app=javascript:alert(1)"],
            vec!["--app=file:///etc/passwd"],
            vec!["javascript:alert(1)"],
            vec!["data:text/html,<script>alert(1)</script>"],
            vec!["---no-sandbox"],
            vec![" --no-sandbox"],
            vec!["--incognito=true"],
            vec!["--force-device-scale-factor=99"],
            vec!["--window-size=0,800"],
            vec!["--bad\0flag"],
            vec![""],
        ];

        let opts = PolicyOptions::release();
        for case in cases {
            assert!(
                validate_argv(&case, &opts).is_err(),
                "expected rejection for {case:?}"
            );
        }
    }

    #[test]
    fn accepts_allowlisted_user_switches_and_emits_debloat_set() {
        let args = [
            "--incognito",
            "--lang=en-US",
            "--user-data-dir",
            "/tmp/ass-profile",
            "--profile-directory=Work",
            "--window-size=1280,800",
            "-psn_0_123456",
            "https://example.com",
        ];

        let full =
            build_release_argv(&args, &PolicyOptions::release()).expect("valid release argv");

        for flag in DEBLOAT_FLAGS {
            assert!(
                full.iter().any(|item| item == flag),
                "missing debloat flag: {flag}"
            );
        }

        let disabled_features = full
            .iter()
            .find(|item| item.starts_with("--disable-features="))
            .expect("missing --disable-features");
        for feat in [
            "AimEnabled",
            "PreconnectToSearch",
            "OptimizationHints",
            "OptimizationGuideModelDownloading",
            "LensOverlay",
            "WhatsNewUI",
            "MacAppCodeSignClone",
        ] {
            assert!(
                disabled_features.contains(feat),
                "missing debloat feature {feat} in {disabled_features}"
            );
        }

        assert!(full.contains(&"--incognito".to_owned()));
        assert!(full.contains(&"--user-data-dir=/tmp/ass-profile".to_owned()));
        assert!(full.contains(&"--profile-directory=Work".to_owned()));
        assert!(full.contains(&"https://example.com".to_owned()));
    }

    #[test]
    fn emitted_debloat_switches_are_unique_and_contain_no_dangerous_flags() {
        let switches = debloat_switches();
        let unique: HashSet<&str> = switches.iter().map(String::as_str).collect();
        assert_eq!(unique.len(), switches.len());

        for sw in &switches {
            let (name, _) = parse_switch_token(sw).expect("valid debloat switch syntax");
            assert!(
                !matches!(
                    classify_switch(&name),
                    SwitchRule::OptInRemoteDebug(_) | SwitchRule::OptInTest(_)
                ),
                "debloat emitted opt-in flag: {sw}"
            );
            assert!(
                name != "no-sandbox"
                    && name != "disable-web-security"
                    && name != "ignore-certificate-errors"
                    && name != "allow-running-insecure-content",
                "debloat emitted security bypass: {sw}"
            );
        }
    }

    #[test]
    fn sanitize_argv_strips_bad_flags_and_preserves_double_dash_positionals() {
        let args = [
            "--no-sandbox",
            "--unknown-flag",
            "--incognito",
            "--",
            "https://example.com/--not-a-flag",
        ];
        let outcome = sanitize_argv(&args, &PolicyOptions::release());
        assert!(!outcome.is_clean());
        assert_eq!(outcome.rejected.len(), 2);
        assert_eq!(
            outcome.accepted_user_args,
            vec!["--incognito", "--", "https://example.com/--not-a-flag"]
        );
        assert!(outcome.final_argv.ends_with(&outcome.accepted_user_args));

        // Bare filenames and non-HTTP(S) URIs after `--` are rejected by the positional allowlist.
        for bad in [
            "--not-a-flag-filename.html",
            "/etc/passwd",
            "file:///etc/passwd",
            "chrome://settings",
        ] {
            let res = sanitize_argv(&["--", bad], &PolicyOptions::release());
            assert!(!res.is_clean(), "expected rejection after -- for {bad}");
            assert_eq!(res.accepted_user_args, vec!["--"]);
        }
    }

    #[test]
    fn positional_urls_enforce_strict_http_https_allowlist() {
        let opts = PolicyOptions::release();

        for ok in [
            "https://example.com",
            "https://example.com/path?q=1#frag",
            "http://127.0.0.1:8080/health",
            "http://[::1]:3000/",
        ] {
            assert_eq!(
                validate_argv(&[ok], &opts).expect("valid positional http(s) URL"),
                vec![ok]
            );
        }

        for bad in [
            "file:///etc/passwd",
            "chrome://settings",
            "ass://agents",
            "devtools://devtools/bundled/inspector.html",
            "javascript:alert(1)",
            "data:text/html,<script>alert(1)</script>",
            "vbscript:msgbox(1)",
            "https://user:pass@example.com/",
            "http://user@127.0.0.1/",
            "https://?",
            "https://",
            "https://example.com:/",
            "https://example.com/\nfoo",
            "https://example.com/\0foo",
            "https://example.com/has space",
            "relative/path.html",
        ] {
            assert!(
                validate_argv(&[bad], &opts).is_err(),
                "must reject unsafe positional URL: {bad}"
            );
        }
    }

    #[test]
    fn validates_user_data_dir_proxy_and_app_url_switches() {
        let opts = PolicyOptions::release();

        // Valid values pass.
        for ok in [
            "--user-data-dir=/tmp/ass-profile",
            "--proxy-server=http://127.0.0.1:8080",
            "--proxy-bypass-list=localhost;127.0.0.1",
            "--proxy-pac-url=https://proxy.example.com/auto.pac",
            "--app=https://app.example.com/board",
            "--app=http://127.0.0.1:3000/dev",
            "--app=http://localhost:8080/",
            "--app=http://[::1]:5173/app",
        ] {
            assert!(
                validate_argv(&[ok], &opts).is_ok(),
                "expected valid switch: {ok}"
            );
        }

        // Traversal, control chars, whitespace, cleartext PAC, non-loopback HTTP app, userinfo, malformed host.
        for bad in [
            "--user-data-dir=../../tmp/evil-profile",
            "--user-data-dir=/tmp/../etc",
            "--user-data-dir=..\\evil",
            "--user-data-dir=/tmp/bad\0dir",
            "--user-data-dir=/tmp/bad\ndir",
            "--proxy-server=",
            "--proxy-server=   ",
            "--proxy-server=http://127.0.0.1:8080 --no-sandbox",
            "--proxy-server=http://127.0.0.1:8080\r\n",
            "--proxy-bypass-list=",
            "--proxy-bypass-list=localhost 127.0.0.1",
            "--proxy-bypass-list=localhost\t127.0.0.1",
            "--proxy-pac-url=http://127.0.0.1/p.pac",
            "--proxy-pac-url=http://u:p@127.0.0.1/p.pac",
            "--proxy-pac-url=https://u:p@proxy.example/p.pac",
            "--proxy-pac-url=https://?",
            "--app=http://evil.example/app",
            "--app=http://user:pass@127.0.0.1:3000/",
            "--app=https://user:pass@example.com/",
            "--app=https://?",
            "--app=https://example.com:/",
        ] {
            assert!(
                validate_argv(&[bad], &opts).is_err(),
                "must reject unsafe switch value: {bad}"
            );
        }
    }

    #[test]
    fn remote_allow_origins_restricts_strictly_to_loopback_origins() {
        let opted_in = PolicyOptions {
            allow_remote_debugging: true,
            ..PolicyOptions::release()
        };

        for ok in [
            "--remote-allow-origins=http://127.0.0.1:9222",
            "--remote-allow-origins=https://localhost:8443",
            "--remote-allow-origins=http://[::1]:3000",
            "--remote-allow-origins=http://127.0.0.1,https://localhost:3000,http://[::1]",
        ] {
            assert!(
                validate_argv(&[ok], &opted_in).is_ok(),
                "expected loopback origin to pass: {ok}"
            );
        }

        for bad in [
            "--remote-allow-origins=*",
            "--remote-allow-origins=http://*",
            "--remote-allow-origins=https://*",
            "--remote-allow-origins=http://*:80",
            "--remote-allow-origins=https://evil.example",
            "--remote-allow-origins=https://evil.example,http://*:80",
            "--remote-allow-origins=http://127.0.0.1:9222,https://evil.example",
            "--remote-allow-origins=http://127.0.0.1.evil.example",
            "--remote-allow-origins=http://127.0.0.1:9222/path",
            "--remote-allow-origins=http://user@127.0.0.1:9222",
            "--remote-allow-origins=http://127.0.0.1:",
            "--remote-allow-origins=http://127.0.0.1:0",
            "--remote-allow-origins=ws://127.0.0.1:9222",
            "--remote-allow-origins=",
            "--remote-allow-origins=http://127.0.0.1,",
        ] {
            assert!(
                validate_argv(&[bad], &opted_in).is_err(),
                "must reject unsafe remote-allow-origins: {bad}"
            );
        }
    }

    #[test]
    fn test_only_flags_require_explicit_opt_in() {
        let args = ["--use-mock-keychain", "--headless"];
        assert!(validate_argv(&args, &PolicyOptions::release()).is_err());

        let test_opts = PolicyOptions {
            allow_test_flags: true,
            ..PolicyOptions::release()
        };
        assert_eq!(
            validate_argv(&args, &test_opts).expect("test flags allowed with opt-in"),
            vec!["--use-mock-keychain", "--headless"]
        );
    }

    #[test]
    fn policy_types_round_trip_json() {
        let outcome = sanitize_argv(&["--no-sandbox", "--incognito"], &PolicyOptions::release());
        let raw = serde_json::to_string(&outcome).expect("serialize SanitizeOutcome");
        let decoded: SanitizeOutcome =
            serde_json::from_str(&raw).expect("deserialize SanitizeOutcome");
        assert_eq!(decoded, outcome);
    }
}
