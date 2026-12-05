//! Deterministic tab-discard and sleeping governor for ass.
//!
//! Computes which background tabs to sleep/discard to stay within target memory
//! budgets and idle-age limits without ever interrupting the active tab,
//! audio playback, or agent-driven tabs.

use serde::{Deserialize, Serialize};
use std::cmp::Ordering;

/// Per-tab runtime metrics inspected by the sleeping governor.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct TabMetrics {
    pub id: u32,
    pub last_active_ms: u64,
    pub rss_mb: u64,
    pub pinned: bool,
    pub active: bool,
    pub playing_audio: bool,
    pub has_unsaved_form: bool,
    pub agent_driven: bool,
    pub sleeping: bool,
}

/// User-selectable or profile-configured tab sleeping aggressiveness.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum SleepPolicy {
    Aggressive,
    #[default]
    Balanced,
    Conservative,
}

/// Host memory pressure signal (mirrors macOS / Chromium memory pressure levels).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum MemoryPressure {
    #[default]
    Normal,
    Warning,
    Critical,
}

/// Budget and idle-age thresholds for a `(SleepPolicy, MemoryPressure)` pair.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SleepBudget {
    /// Target maximum live RSS (in MiB) across all non-sleeping tabs.
    pub target_rss_mb: u64,
    /// Idle age (in milliseconds) after which eligible tabs sleep even under budget.
    pub idle_timeout_ms: u64,
}

/// Deterministic sleeping plan with memory accounting for diagnostics/telemetry.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SleepPlan {
    pub evict_ids: Vec<u32>,
    pub live_rss_before_mb: u64,
    pub live_rss_after_mb: u64,
    pub estimated_freed_mb: u64,
    pub target_budget_mb: u64,
}

const MINUTE_MS: u64 = 60_000;

/// Returns the default `(target_rss_mb, idle_timeout_ms)` budget for a policy and pressure.
#[must_use]
pub const fn policy_budget(policy: SleepPolicy, pressure: MemoryPressure) -> SleepBudget {
    match (policy, pressure) {
        (SleepPolicy::Aggressive, MemoryPressure::Normal) => SleepBudget {
            target_rss_mb: 768,
            idle_timeout_ms: 5 * MINUTE_MS,
        },
        (SleepPolicy::Aggressive, MemoryPressure::Warning) => SleepBudget {
            target_rss_mb: 384,
            idle_timeout_ms: MINUTE_MS,
        },
        (SleepPolicy::Balanced, MemoryPressure::Normal) => SleepBudget {
            target_rss_mb: 1_536,
            idle_timeout_ms: 15 * MINUTE_MS,
        },
        (SleepPolicy::Balanced, MemoryPressure::Warning) => SleepBudget {
            target_rss_mb: 768,
            idle_timeout_ms: 3 * MINUTE_MS,
        },
        (SleepPolicy::Conservative, MemoryPressure::Normal) => SleepBudget {
            target_rss_mb: 3_072,
            idle_timeout_ms: 60 * MINUTE_MS,
        },
        (SleepPolicy::Conservative, MemoryPressure::Warning) => SleepBudget {
            target_rss_mb: 1_536,
            idle_timeout_ms: 10 * MINUTE_MS,
        },
        // Under Critical pressure, recover all non-protected background memory immediately.
        (_, MemoryPressure::Critical) => SleepBudget {
            target_rss_mb: 0,
            idle_timeout_ms: 0,
        },
    }
}

/// Computes non-negative staleness in milliseconds (`now_ms - last_active_ms`, clamped at `0`).
#[must_use]
pub const fn staleness_score(tab: &TabMetrics, now_ms: u64) -> u64 {
    now_ms.saturating_sub(tab.last_active_ms)
}

/// Returns `true` if `tab` is eligible for sleeping under `pressure`.
///
/// Hard invariants:
/// - Already sleeping, active, audio-playing, and agent-driven tabs are NEVER evicted.
/// - `Normal` pressure protects both `pinned` and `has_unsaved_form` tabs.
/// - `Warning` pressure protects `has_unsaved_form` tabs while allowing `pinned` tabs if needed.
/// - `Critical` pressure lifts `pinned` and `has_unsaved_form` protections to prevent OOM.
#[must_use]
pub const fn is_evictable(tab: &TabMetrics, pressure: MemoryPressure) -> bool {
    if tab.sleeping || tab.active || tab.playing_audio || tab.agent_driven {
        return false;
    }
    match pressure {
        MemoryPressure::Normal => !tab.pinned && !tab.has_unsaved_form,
        MemoryPressure::Warning => !tab.has_unsaved_form,
        MemoryPressure::Critical => true,
    }
}

#[derive(Clone, Copy)]
struct RankedCandidate {
    id: u32,
    staleness_score: u64,
    rss_mb: u64,
}

impl RankedCandidate {
    fn cmp_eviction_order(&self, other: &Self) -> Ordering {
        other
            .staleness_score
            .cmp(&self.staleness_score)
            .then_with(|| other.rss_mb.cmp(&self.rss_mb))
            .then_with(|| self.id.cmp(&other.id))
    }
}

/// Selects tab IDs to sleep/discard deterministically in `(staleness_score DESC, rss_mb DESC, id ASC)`
/// order using the default budget for `(policy, pressure)`.
#[must_use]
pub fn select_candidates(
    tabs: &[TabMetrics],
    now_ms: u64,
    policy: SleepPolicy,
    pressure: MemoryPressure,
) -> Vec<u32> {
    plan_sleep(tabs, now_ms, policy, pressure).evict_ids
}

/// Selects tab IDs to sleep/discard against an explicit `target_rss_mb` budget while
/// preserving `policy`'s idle timeout and `pressure` protection rules.
#[must_use]
pub fn select_candidates_with_budget(
    tabs: &[TabMetrics],
    now_ms: u64,
    policy: SleepPolicy,
    pressure: MemoryPressure,
    target_rss_mb: u64,
) -> Vec<u32> {
    let mut budget = policy_budget(policy, pressure);
    budget.target_rss_mb = target_rss_mb;
    plan_sleep_with_budget(tabs, now_ms, pressure, budget).evict_ids
}

/// Computes a full deterministic [`SleepPlan`] using the default `(policy, pressure)` budget.
#[must_use]
pub fn plan_sleep(
    tabs: &[TabMetrics],
    now_ms: u64,
    policy: SleepPolicy,
    pressure: MemoryPressure,
) -> SleepPlan {
    plan_sleep_with_budget(tabs, now_ms, pressure, policy_budget(policy, pressure))
}

/// Computes a full deterministic [`SleepPlan`] using an explicit [`SleepBudget`].
#[must_use]
pub fn plan_sleep_with_budget(
    tabs: &[TabMetrics],
    now_ms: u64,
    pressure: MemoryPressure,
    budget: SleepBudget,
) -> SleepPlan {
    let live_rss_before_u128: u128 = tabs
        .iter()
        .filter(|tab| !tab.sleeping)
        .map(|tab| u128::from(tab.rss_mb))
        .sum();

    let mut ranked: Vec<RankedCandidate> = tabs
        .iter()
        .filter(|tab| is_evictable(tab, pressure))
        .map(|tab| RankedCandidate {
            id: tab.id,
            staleness_score: staleness_score(tab, now_ms),
            rss_mb: tab.rss_mb,
        })
        .collect();

    ranked.sort_by(RankedCandidate::cmp_eviction_order);

    let target_u128 = u128::from(budget.target_rss_mb);
    let mut remaining_rss_u128 = live_rss_before_u128;
    let mut evict_ids = Vec::new();

    for candidate in ranked {
        let over_budget = remaining_rss_u128 > target_u128;
        let past_idle_timeout = candidate.staleness_score >= budget.idle_timeout_ms;
        if !over_budget && !past_idle_timeout {
            // Candidates are sorted by staleness_score descending, so no subsequent tab
            // can exceed idle_timeout_ms once we are already within budget.
            break;
        }
        evict_ids.push(candidate.id);
        remaining_rss_u128 = remaining_rss_u128.saturating_sub(u128::from(candidate.rss_mb));
    }

    let freed_u128 = live_rss_before_u128.saturating_sub(remaining_rss_u128);
    SleepPlan {
        evict_ids,
        live_rss_before_mb: u64::try_from(live_rss_before_u128).unwrap_or(u64::MAX),
        live_rss_after_mb: u64::try_from(remaining_rss_u128).unwrap_or(u64::MAX),
        estimated_freed_mb: u64::try_from(freed_u128).unwrap_or(u64::MAX),
        target_budget_mb: budget.target_rss_mb,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tab(id: u32, last_active_ms: u64, rss_mb: u64) -> TabMetrics {
        TabMetrics {
            id,
            last_active_ms,
            rss_mb,
            ..Default::default()
        }
    }

    #[test]
    fn never_evicts_active_audio_agent_or_already_sleeping_even_under_critical() {
        let now_ms = 10_000_000;
        let tabs = vec![
            TabMetrics {
                active: true,
                ..tab(1, 0, 900)
            },
            TabMetrics {
                playing_audio: true,
                ..tab(2, 0, 800)
            },
            TabMetrics {
                agent_driven: true,
                ..tab(3, 0, 700)
            },
            TabMetrics {
                sleeping: true,
                ..tab(4, 0, 600)
            },
            tab(5, now_ms - 1_000, 50),
        ];

        for policy in [
            SleepPolicy::Aggressive,
            SleepPolicy::Balanced,
            SleepPolicy::Conservative,
        ] {
            for pressure in [
                MemoryPressure::Normal,
                MemoryPressure::Warning,
                MemoryPressure::Critical,
            ] {
                let chosen = select_candidates(&tabs, now_ms, policy, pressure);
                assert!(
                    !chosen.contains(&1)
                        && !chosen.contains(&2)
                        && !chosen.contains(&3)
                        && !chosen.contains(&4),
                    "protected tab evicted under {policy:?}/{pressure:?}: {chosen:?}"
                );
            }
        }

        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Balanced,
                MemoryPressure::Critical
            ),
            vec![5]
        );
    }

    #[test]
    fn protects_pinned_and_unsaved_form_under_normal_pressure() {
        let now_ms = 7_200_000;
        let tabs = vec![
            TabMetrics {
                pinned: true,
                ..tab(10, 0, 1_200)
            },
            TabMetrics {
                has_unsaved_form: true,
                ..tab(11, 0, 1_200)
            },
            tab(12, 0, 400),
        ];

        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Aggressive,
                MemoryPressure::Normal
            ),
            vec![12]
        );

        // Warning unlocks pinned tabs while still protecting unsaved forms.
        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Balanced,
                MemoryPressure::Warning
            ),
            vec![10, 12]
        );

        // Critical recovers both pinned and unsaved-form tabs when OOM looms.
        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Balanced,
                MemoryPressure::Critical
            ),
            vec![10, 11, 12]
        );
    }

    #[test]
    fn orders_deterministically_by_staleness_then_rss_then_id() {
        let now_ms = 5_000_000;
        let tabs = vec![
            tab(40, now_ms - 1_000_000, 300), // stalest: 1_000_000, rss 300
            tab(30, now_ms - 2_000_000, 100), // stalest: 2_000_000, rss 100
            tab(20, now_ms - 2_000_000, 500), // stalest: 2_000_000, rss 500
            tab(25, now_ms - 2_000_000, 500), // tie with 20, higher id
            tab(15, now_ms - 3_000_000, 50),  // most stale overall
        ];

        let expected = vec![15, 20, 25, 30, 40];
        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Aggressive,
                MemoryPressure::Normal
            ),
            expected
        );

        // Reversed input order must yield identical eviction order.
        let reversed: Vec<TabMetrics> = tabs.into_iter().rev().collect();
        assert_eq!(
            select_candidates(
                &reversed,
                now_ms,
                SleepPolicy::Aggressive,
                MemoryPressure::Normal
            ),
            expected
        );
    }

    #[test]
    fn stops_once_target_memory_budget_is_satisfied_for_fresh_tabs() {
        let now_ms = 1_000_000;
        let tabs = vec![
            TabMetrics {
                active: true,
                ..tab(1, now_ms, 500)
            },
            tab(2, now_ms - 60_000, 600), // stalest: 60s
            tab(3, now_ms - 40_000, 700), // next: 40s
            tab(4, now_ms - 20_000, 400), // next: 20s
            tab(5, now_ms - 10_000, 200), // freshest: 10s
        ];
        // Live RSS = 2400 MiB. Target budget = 1536 MiB (Balanced + Normal).
        // Evicting tab 2 (-600 -> 1800) then tab 3 (-700 -> 1100 <= 1536) meets budget.
        let plan = plan_sleep(&tabs, now_ms, SleepPolicy::Balanced, MemoryPressure::Normal);
        assert_eq!(plan.evict_ids, vec![2, 3]);
        assert_eq!(plan.live_rss_before_mb, 2_400);
        assert_eq!(plan.live_rss_after_mb, 1_100);
        assert_eq!(plan.estimated_freed_mb, 1_300);
        assert_eq!(plan.target_budget_mb, 1_536);
    }

    #[test]
    fn policy_tiers_differ_on_idle_threshold_and_budget() {
        let now_ms = 2_000_000;
        // 8 minutes idle, 400 MiB total (under all Normal budgets, but past Aggressive 5m).
        let tabs = vec![
            TabMetrics {
                active: true,
                ..tab(1, now_ms, 200)
            },
            tab(2, now_ms - 8 * MINUTE_MS, 200),
        ];

        assert_eq!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Aggressive,
                MemoryPressure::Normal
            ),
            vec![2]
        );
        assert!(
            select_candidates(&tabs, now_ms, SleepPolicy::Balanced, MemoryPressure::Normal)
                .is_empty()
        );
        assert!(
            select_candidates(
                &tabs,
                now_ms,
                SleepPolicy::Conservative,
                MemoryPressure::Normal
            )
            .is_empty()
        );

        // Custom tight budget overrides default threshold.
        assert_eq!(
            select_candidates_with_budget(
                &tabs,
                now_ms,
                SleepPolicy::Conservative,
                MemoryPressure::Normal,
                250
            ),
            vec![2]
        );
    }

    #[test]
    fn handles_clock_skew_zero_tabs_and_overflow_safely() {
        assert!(
            select_candidates(&[], 0, SleepPolicy::Balanced, MemoryPressure::Normal).is_empty()
        );

        let tabs = vec![
            TabMetrics {
                last_active_ms: 5_000,
                rss_mb: u64::MAX,
                id: 7,
                ..Default::default()
            },
            tab(8, 2_000, 2_000),
        ];
        // `now_ms < last_active_ms` must saturate to staleness 0 rather than underflow,
        // and internal u128 RSS accounting keeps Tab 8 over the 1536 MiB budget after Tab 7.
        assert_eq!(staleness_score(&tabs[0], 1_000), 0);
        let plan = plan_sleep(&tabs, 1_000, SleepPolicy::Balanced, MemoryPressure::Normal);
        assert_eq!(plan.live_rss_before_mb, u64::MAX);
        assert_eq!(plan.live_rss_after_mb, 0);
        assert_eq!(plan.evict_ids, vec![7, 8]);
    }

    #[test]
    fn sleep_plan_round_trips_json() {
        let plan = SleepPlan {
            evict_ids: vec![3, 7],
            live_rss_before_mb: 2_000,
            live_rss_after_mb: 900,
            estimated_freed_mb: 1_100,
            target_budget_mb: 1_536,
        };
        let raw = serde_json::to_string(&plan).expect("serialize SleepPlan");
        let parsed: SleepPlan = serde_json::from_str(&raw).expect("deserialize SleepPlan");
        assert_eq!(parsed, plan);
    }
}
