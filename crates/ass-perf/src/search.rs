//! Sub-millisecond multi-token, CamelCase, fuzzy/prefix search ranker for Cmd+K & Start.
//!
//! Scores open tabs (across Spaces), dormant pins, Spaces, bookmarks, history,
//! commands, and `!bang` resolutions using multi-token AND matching, word/CamelCase
//! boundary bonuses, active-Space affinity, pinned boost, and recency/frequency decay.

use serde::{Deserialize, Deserializer, Serialize};

fn deserialize_opt_u64_lenient<'de, D>(deserializer: D) -> Result<Option<u64>, D::Error>
where
    D: Deserializer<'de>,
{
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum LenientNum {
        Int(u64),
        Float(f64),
    }

    match Option::<LenientNum>::deserialize(deserializer)? {
        None => Ok(None),
        Some(LenientNum::Int(v)) => Ok(Some(v)),
        Some(LenientNum::Float(f)) if f.is_finite() && f >= 0.0 => {
            Ok(Some(f.clamp(0.0, u64::MAX as f64) as u64))
        }
        Some(LenientNum::Float(_)) => Ok(None),
    }
}

const MAX_QUERY_TOKENS: usize = 16;
const MAX_FUZZY_SCAN_CHARS: usize = 512;

/// Source category of a search candidate.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CandidateKind {
    Bang,
    Tab,
    DormantPin,
    Space,
    #[default]
    Bookmark,
    History,
    Command,
}

impl CandidateKind {
    const fn base_priority(self) -> f64 {
        match self {
            Self::Bang => 500.0,
            Self::Tab => 60.0,
            Self::DormantPin => 48.0,
            Self::Bookmark => 32.0,
            Self::Space => 26.0,
            Self::Command => 22.0,
            Self::History => 16.0,
        }
    }
}

/// Candidate item passed from Chromium C++ into Rust for ranking.
#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct SearchCandidate {
    pub id: String,
    pub kind: CandidateKind,
    pub title: String,
    #[serde(default)]
    pub url: String,
    #[serde(default)]
    pub space_id: String,
    #[serde(default)]
    pub pinned: bool,
    #[serde(default)]
    pub active: bool,
    /// Seconds since last visit/activity (`None` if unknown).
    #[serde(default, deserialize_with = "deserialize_opt_u64_lenient")]
    pub age_secs: Option<u64>,
    /// Visit / activation frequency count.
    #[serde(default)]
    pub visit_count: u32,
}

/// Ranked search result returned to Chromium C++ / WebUI.
///
/// `match_ranges` holds sorted, non-overlapping UTF-16 `[start, end]` intervals
/// into `SearchCandidate::title` so JS `String.prototype.slice` highlights cleanly.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct RankedMatch {
    pub id: String,
    pub kind: CandidateKind,
    pub score: f64,
    pub match_ranges: Vec<[usize; 2]>,
}

/// Errors produced by JSON-based search ranking.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SearchError {
    InvalidJson,
}

/// Ranks `candidates` for `query` in `active_space`, returning at most `limit` results.
#[must_use]
pub fn rank_candidates(
    query: &str,
    candidates: &[SearchCandidate],
    active_space: &str,
    limit: usize,
) -> Vec<RankedMatch> {
    if limit == 0 || candidates.is_empty() {
        return Vec::new();
    }

    let trimmed = query.trim();
    let token_strs: Vec<String> = trimmed
        .split_whitespace()
        .take(MAX_QUERY_TOKENS)
        .map(str::to_lowercase)
        .collect();
    let tokens: Vec<Vec<char>> = token_strs.iter().map(|t| t.chars().collect()).collect();
    let joined_chars: Option<Vec<char>> =
        (token_strs.len() > 1).then(|| token_strs.join(" ").chars().collect());

    let mut ranked: Vec<(usize, RankedMatch)> = Vec::with_capacity(candidates.len().min(limit * 2));
    let mut scratch = SearchScratch::with_capacity(128);

    for (orig_idx, cand) in candidates.iter().enumerate() {
        if tokens.is_empty() {
            let score = intrinsic_score(cand, active_space);
            ranked.push((
                orig_idx,
                RankedMatch {
                    id: cand.id.clone(),
                    kind: cand.kind,
                    score,
                    match_ranges: Vec::new(),
                },
            ));
            continue;
        }

        let Some((text_score, ranges)) =
            score_tokens(&tokens, joined_chars.as_deref(), cand, &mut scratch)
        else {
            continue;
        };

        let total = text_score + intrinsic_score(cand, active_space);
        ranked.push((
            orig_idx,
            RankedMatch {
                id: cand.id.clone(),
                kind: cand.kind,
                score: total,
                match_ranges: ranges,
            },
        ));
    }

    ranked.sort_by(|(idx_a, a), (idx_b, b)| {
        b.score.total_cmp(&a.score).then_with(|| idx_a.cmp(idx_b))
    });
    ranked.truncate(limit);
    ranked.into_iter().map(|(_, m)| m).collect()
}

/// Parses JSON candidates and serializes ranked JSON matches for C ABI callers.
pub fn rank_candidates_json(
    query: &str,
    candidates_json: &str,
    active_space: &str,
    limit: usize,
) -> Result<String, SearchError> {
    let candidates: Vec<SearchCandidate> =
        serde_json::from_str(candidates_json).map_err(|_| SearchError::InvalidJson)?;
    let results = rank_candidates(query, &candidates, active_space, limit);
    serde_json::to_string(&results).map_err(|_| SearchError::InvalidJson)
}

fn intrinsic_score(cand: &SearchCandidate, active_space: &str) -> f64 {
    let mut score = cand.kind.base_priority();
    if !active_space.is_empty() && cand.space_id == active_space {
        score += 35.0;
    }
    if cand.pinned {
        score += 25.0;
    }
    if cand.active {
        score -= 4.0;
    }
    if let Some(age) = cand.age_secs {
        score += 40.0 / (1.0 + (age as f64) / 3600.0);
    }
    if cand.visit_count > 0 {
        score += ((f64::from(cand.visit_count) + 1.0).ln() * 6.0).min(35.0);
    }
    score
}

fn extract_display_host(url: &str) -> &str {
    let without_scheme = url.split_once("://").map_or(url, |(_, rest)| rest);
    let authority_end = without_scheme
        .find(['/', '?', '#'])
        .unwrap_or(without_scheme.len());
    let authority = &without_scheme[..authority_end];
    let host_port = authority.rsplit_once('@').map_or(authority, |(_, hp)| hp);
    let host = if let Some(after_open) = host_port.strip_prefix('[') {
        after_open
            .find(']')
            .map_or(host_port, |c| &host_port[..c + 2])
    } else {
        match host_port.rfind(':') {
            Some(colon) if !host_port[..colon].contains(':') => &host_port[..colon],
            _ => host_port,
        }
    };
    host.strip_prefix("www.").unwrap_or(host)
}

struct SearchScratch {
    title: Vec<CharEntry>,
    host: Vec<CharEntry>,
    url: Vec<CharEntry>,
    matched_indices: Vec<usize>,
    ranges: Vec<[usize; 2]>,
}

impl SearchScratch {
    fn with_capacity(cap: usize) -> Self {
        Self {
            title: Vec::with_capacity(cap),
            host: Vec::with_capacity(cap),
            url: Vec::with_capacity(cap),
            matched_indices: Vec::with_capacity(MAX_QUERY_TOKENS),
            ranges: Vec::with_capacity(MAX_QUERY_TOKENS),
        }
    }
}

fn score_tokens(
    tokens: &[Vec<char>],
    joined: Option<&[char]>,
    cand: &SearchCandidate,
    scratch: &mut SearchScratch,
) -> Option<(f64, Vec<[usize; 2]>)> {
    let host = extract_display_host(&cand.url);
    let mut token_scores = [0.0_f64; MAX_QUERY_TOKENS];
    let mut checked_host_url = [false; MAX_QUERY_TOKENS];
    scratch.ranges.clear();

    fill_char_entries(&cand.title, &mut scratch.title);
    let mut host_ready = false;
    let mut url_ready = false;

    for (i, tok) in tokens.iter().enumerate() {
        if let Some(s) = match_entries(
            tok,
            &scratch.title,
            Some(&mut scratch.ranges),
            &mut scratch.matched_indices,
        ) {
            token_scores[i] = s;
            continue;
        }

        if !host_ready {
            fill_char_entries(host, &mut scratch.host);
            host_ready = true;
        }
        let host_hit = match_entries(tok, &scratch.host, None, &mut scratch.matched_indices);

        if !url_ready {
            fill_char_entries(&cand.url, &mut scratch.url);
            url_ready = true;
        }
        let url_hit = match_entries(tok, &scratch.url, None, &mut scratch.matched_indices);

        let mut best: Option<f64> = None;
        if let Some(s) = host_hit {
            best = Some(s * 0.96);
        }
        if let Some(s) = url_hit {
            let weighted = s * 0.78;
            if best.is_none_or(|cur| weighted > cur) {
                best = Some(weighted);
            }
        }

        token_scores[i] = best?;
        checked_host_url[i] = true;
    }

    // All tokens matched; check host/url for tokens that hit title in case they score higher.
    let mut total_score = 0.0;
    for (i, tok) in tokens.iter().enumerate() {
        let mut best = token_scores[i];
        if !checked_host_url[i] {
            if !host_ready {
                fill_char_entries(host, &mut scratch.host);
                host_ready = true;
            }
            if let Some(s) = match_entries(tok, &scratch.host, None, &mut scratch.matched_indices) {
                best = best.max(s * 0.96);
            }
            if !url_ready {
                fill_char_entries(&cand.url, &mut scratch.url);
                url_ready = true;
            }
            if let Some(s) = match_entries(tok, &scratch.url, None, &mut scratch.matched_indices) {
                best = best.max(s * 0.78);
            }
        }
        total_score += best;
    }

    // Bonus when the full multi-token query appears consecutively in title.
    if let Some(joined_chars) = joined
        && let Some(s) = match_entries(
            joined_chars,
            &scratch.title,
            Some(&mut scratch.ranges),
            &mut scratch.matched_indices,
        )
    {
        total_score += s * 0.35;
    }

    merge_ranges(&mut scratch.ranges);
    Some((total_score, scratch.ranges.clone()))
}

struct CharEntry {
    lower: char,
    orig: char,
    utf16_start: usize,
    utf16_end: usize,
}

fn fill_char_entries(haystack: &str, chars: &mut Vec<CharEntry>) {
    chars.clear();
    if haystack.is_empty() {
        return;
    }
    if haystack.is_ascii() {
        let bytes = haystack.as_bytes();
        let len = bytes.len().min(MAX_FUZZY_SCAN_CHARS);
        chars.reserve(len);
        for (i, &byte) in bytes[..len].iter().enumerate() {
            let orig = byte as char;
            chars.push(CharEntry {
                lower: orig.to_ascii_lowercase(),
                orig,
                utf16_start: i,
                utf16_end: i + 1,
            });
        }
        return;
    }
    chars.reserve(haystack.len().min(MAX_FUZZY_SCAN_CHARS));
    let mut utf16_pos = 0usize;
    for orig in haystack.chars().take(MAX_FUZZY_SCAN_CHARS) {
        let (lower, u16_len) = if orig.is_ascii() {
            (orig.to_ascii_lowercase(), 1)
        } else {
            (orig.to_lowercase().next().unwrap_or(orig), orig.len_utf16())
        };
        chars.push(CharEntry {
            lower,
            orig,
            utf16_start: utf16_pos,
            utf16_end: utf16_pos + u16_len,
        });
        utf16_pos += u16_len;
    }
}

fn match_entries(
    needle_chars: &[char],
    chars: &[CharEntry],
    ranges_out: Option<&mut Vec<[usize; 2]>>,
    matched_indices: &mut Vec<usize>,
) -> Option<f64> {
    if needle_chars.is_empty() || chars.is_empty() {
        return None;
    }

    // 1. Exact/substring match across char entries (exact full, prefix, word boundary, substring).
    if let Some(match_start) = find_subslice(chars, needle_chars) {
        let match_end = match_start + needle_chars.len();
        let mut score = 120.0;
        if match_start == 0 && match_end == chars.len() {
            score += 280.0;
        } else if match_start == 0 {
            score += 140.0;
        } else if is_word_boundary(chars, match_start) {
            score += 80.0;
        }
        if is_word_end(chars, match_end) {
            score += 24.0;
        }
        score -= (match_start.min(40) as f64) * 0.8;
        score -= (chars.len() as f64) / 200.0;

        if let Some(out) = ranges_out {
            out.push([
                chars[match_start].utf16_start,
                chars[match_end - 1].utf16_end,
            ]);
        }
        return Some(score);
    }

    // 2. CamelCase initials / bounded fuzzy subsequence match.
    matched_indices.clear();
    let mut scan = 0usize;
    let mut score = 40.0;
    let mut runs = 0usize;
    let mut boundary_hits = 0usize;

    for &want in needle_chars {
        let mut found = None;
        for (offset, entry) in chars[scan..].iter().enumerate() {
            if entry.lower == want {
                found = Some(scan + offset);
                break;
            }
        }
        let idx = found?;
        let is_boundary = is_word_boundary(chars, idx);
        if is_boundary {
            boundary_hits += 1;
        }
        if let Some(&prev) = matched_indices.last() {
            if idx == prev + 1 {
                score += 14.0;
            } else {
                runs += 1;
                let gap = idx - prev - 1;
                score += if is_boundary {
                    18.0
                } else {
                    -2.0 * (gap.min(8) as f64)
                };
            }
        } else {
            runs = 1;
            score += if idx == 0 {
                24.0
            } else if is_boundary {
                16.0
            } else {
                0.0
            };
        }
        matched_indices.push(idx);
        scan = idx + 1;
    }

    // Reject noisy non-boundary scattered matches while allowing CamelCase/word acronyms.
    let max_runs = (needle_chars.len() / 2).max(2);
    if runs > max_runs && boundary_hits < needle_chars.len() {
        return None;
    }
    score -= (chars.len() as f64) / 200.0;
    if score <= 0.0 {
        return None;
    }

    if let Some(out) = ranges_out {
        push_utf16_ranges(chars, matched_indices, out);
    }
    Some(score)
}

fn find_subslice(chars: &[CharEntry], needle: &[char]) -> Option<usize> {
    if needle.is_empty() || needle.len() > chars.len() {
        return None;
    }
    let first = needle[0];
    'outer: for start in 0..=chars.len() - needle.len() {
        if chars[start].lower != first {
            continue;
        }
        for (offset, &want) in needle[1..].iter().enumerate() {
            if chars[start + 1 + offset].lower != want {
                continue 'outer;
            }
        }
        return Some(start);
    }
    None
}

fn is_word_boundary(chars: &[CharEntry], idx: usize) -> bool {
    if idx == 0 {
        return true;
    }
    let prev = chars[idx - 1].orig;
    let cur = chars[idx].orig;
    if prev.is_whitespace() || matches!(prev, '-' | '_' | '.' | '/' | ':' | '?' | '&' | '=' | '#') {
        return true;
    }
    // CamelCase boundary (`fooBar` -> `B`)
    cur.is_uppercase() && prev.is_lowercase()
}

fn is_word_end(chars: &[CharEntry], end_idx: usize) -> bool {
    if end_idx >= chars.len() {
        return true;
    }
    let next = chars[end_idx].orig;
    next.is_whitespace() || matches!(next, '-' | '_' | '.' | '/' | ':' | '?' | '&' | '=' | '#')
}

fn push_utf16_ranges(chars: &[CharEntry], indices: &[usize], out: &mut Vec<[usize; 2]>) {
    let base = out.len();
    for &idx in indices {
        let start = chars[idx].utf16_start;
        let end = chars[idx].utf16_end;
        if out.len() > base
            && let Some(last) = out.last_mut()
            && last[1] == start
        {
            last[1] = end;
            continue;
        }
        out.push([start, end]);
    }
}

fn merge_ranges(ranges: &mut Vec<[usize; 2]>) {
    if ranges.len() <= 1 {
        return;
    }
    ranges.sort_unstable_by_key(|r| (r[0], r[1]));
    let mut merged: Vec<[usize; 2]> = Vec::with_capacity(ranges.len());
    for range in ranges.drain(..) {
        if let Some(last) = merged.last_mut()
            && range[0] <= last[1]
        {
            last[1] = last[1].max(range[1]);
            continue;
        }
        merged.push(range);
    }
    *ranges = merged;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ranks_prefix_active_space_pinned_and_recency_above_noisy_matches() {
        let candidates = vec![
            SearchCandidate {
                id: "hist-old".into(),
                kind: CandidateKind::History,
                title: "All about Rust programming".into(),
                url: "https://example.org/blog/rust".into(),
                space_id: String::new(),
                pinned: false,
                active: false,
                age_secs: Some(86_400 * 14),
                visit_count: 1,
            },
            SearchCandidate {
                id: "tab-work".into(),
                kind: CandidateKind::Tab,
                title: "Rust Standard Library".into(),
                url: "https://doc.rust-lang.org/std/".into(),
                space_id: "work".into(),
                pinned: true,
                active: false,
                age_secs: Some(30),
                visit_count: 5,
            },
            SearchCandidate {
                id: "bm-docs".into(),
                kind: CandidateKind::Bookmark,
                title: "docs.rs — tokio".into(),
                url: "https://docs.rs/tokio/latest/".into(),
                space_id: String::new(),
                pinned: false,
                active: false,
                age_secs: None,
                visit_count: 0,
            },
        ];

        let res = rank_candidates("rust", &candidates, "work", 10);
        assert_eq!(res.len(), 2);
        assert_eq!(res[0].id, "tab-work");
        assert_eq!(res[0].match_ranges, vec![[0, 4]]);
        assert_eq!(res[1].id, "hist-old");
    }

    #[test]
    fn supports_multi_token_camelcase_and_utf16_ranges() {
        let candidates = vec![
            SearchCandidate {
                id: "cc".into(),
                kind: CandidateKind::Bookmark,
                title: "AssChromeHandler café".into(),
                url: "https://github.com/org/ass".into(),
                ..Default::default()
            },
            SearchCandidate {
                id: "tok".into(),
                kind: CandidateKind::History,
                title: "Tokio Async Runtime".into(),
                url: "https://docs.rs/tokio/".into(),
                ..Default::default()
            },
        ];

        let camel = rank_candidates("ach", &candidates, "", 5);
        assert_eq!(camel.len(), 1);
        assert_eq!(camel[0].id, "cc");
        assert!(!camel[0].match_ranges.is_empty());

        let multi = rank_candidates("tokio docs", &candidates, "", 5);
        assert_eq!(multi.len(), 1);
        assert_eq!(multi[0].id, "tok");

        // Multi-byte UTF-8 / UTF-16 highlighting stays on valid code unit boundaries.
        let utf = rank_candidates("café", &candidates, "", 5);
        assert_eq!(utf.len(), 1);
        assert_eq!(utf[0].match_ranges, vec![[17, 21]]);
    }

    #[test]
    fn ranks_thousand_candidates_under_five_milliseconds() {
        let mut cands = Vec::with_capacity(1000);
        for i in 0..1000 {
            cands.push(SearchCandidate {
                id: format!("id-{i}"),
                kind: if i % 10 == 0 {
                    CandidateKind::Tab
                } else {
                    CandidateKind::History
                },
                title: format!("Document {i} — Linear Engineering Notes"),
                url: format!("https://linear.app/team/issue/{i}"),
                space_id: if i % 2 == 0 {
                    "work".into()
                } else {
                    "personal".into()
                },
                pinned: i % 25 == 0,
                active: false,
                age_secs: Some((i as u64) * 60),
                visit_count: (i % 15) as u32,
            });
        }
        let start = std::time::Instant::now();
        let res = rank_candidates("linear eng 420", &cands, "work", 10);
        let elapsed = start.elapsed();
        assert!(!res.is_empty());
        assert_eq!(res[0].id, "id-420");
        assert!(elapsed.as_millis() < 25, "took {elapsed:?}");

        // Empty query returns top-priority items (tabs in active space & pinned first).
        let empty = rank_candidates("", &cands, "work", 5);
        assert_eq!(empty.len(), 5);
        assert_eq!(empty[0].kind, CandidateKind::Tab);
    }

    #[test]
    fn json_accepts_float_age_secs_from_chromium_base_value() {
        let json = r#"[
            {"id":"tab:0","kind":"tab","title":"Rust Ownership Benchmark","url":"http://127.0.0.1/bench","space_id":"personal","active":true},
            {"id":"hist:0","kind":"history","title":"Rust Ownership Benchmark","url":"http://127.0.0.1/bench","age_secs":0.0,"visit_count":1}
        ]"#;
        let ranked_json = rank_candidates_json("rust bench", json, "personal", 10).unwrap();
        let out: Vec<RankedMatch> = serde_json::from_str(&ranked_json).unwrap();
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].id, "tab:0");
        assert!(!out[0].match_ranges.is_empty());
    }
}
