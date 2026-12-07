//! Portable memory/tab-sleeping governor, compiled privacy shield,
//! memory-safe external browser importer parsers, sub-millisecond search ranker,
//! and Chromium release command-line switch allowlist for ass (Chromium 158 + Rust).
//!
//! Designed to compile cleanly both standalone and inside Chromium 158 via
//! `rust_static_library("ass_perf_rs")`.

pub mod ffi;
pub mod importer;
pub mod navigation;
pub mod search;
pub mod shield;
pub mod sleeper;
pub mod switches;

mod easylist_compiled;

pub use importer::{
    AssImportResult, ImportError, ImportedBookmark, ImportedSpace, parse_bookmarks_html,
    parse_bookmarks_json, parse_safari_bookmarks_xml,
};
pub use navigation::{
    AiClipboardPayload, AiContextCandidate, AiContextKind, BangDefinition, BangResolution,
    CleanUrlResult, SpaceRouteRule, ai_context_candidates, builtin_bangs, clean_url,
    format_ai_clipboard_payload, percent_encode, resolve_bang, route_space,
};
pub use search::{
    CandidateKind, RankedMatch, SearchCandidate, SearchError, rank_candidates, rank_candidates_json,
};
pub use shield::{
    ResourceKind, ShieldDecision, ShieldLevel, evaluate_request, evaluate_request_with_allowlist,
    is_allowlisted, rule_count,
};
pub use sleeper::{
    MemoryPressure, SleepBudget, SleepPlan, SleepPolicy, TabMetrics, is_evictable, plan_sleep,
    plan_sleep_with_budget, policy_budget, select_candidates, select_candidates_with_budget,
    staleness_score,
};
pub use switches::{
    DEBLOAT_DISABLED_BLINK_FEATURES, DEBLOAT_DISABLED_FEATURES, DEBLOAT_FLAGS, PolicyOptions,
    RejectReason, RejectedSwitch, SanitizeOutcome, SwitchPolicyError, build_release_argv,
    debloat_switches, sanitize_argv, validate_argv,
};
