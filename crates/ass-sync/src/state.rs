//! Portable browser state model and deterministic Last-Write-Wins (LWW) merge.
//!
//! Every mutable record carries a `(updated_ms, device_id)` stamp so merges across
//! devices are strictly commutative, associative, and idempotent. Deletions are
//! represented as tombstones (`deleted: true`) so a closed tab or unpinned item
//! never resurrects when an older device reconnects.

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::net::Ipv6Addr;

/// Schema version for portable `SyncState` snapshots.
pub const STATE_FORMAT: u32 = 1;

/// Maximum URL length accepted in synced tab state and bookmark imports.
const MAX_URL_BYTES: usize = 8192;

/// Strict HTTP(S) web URL validator: requires `http://` or `https://`, a non-empty
/// valid host (no `@` userinfo), optional valid port, and zero ASCII control chars
/// or whitespace.
pub fn is_web_url(url: &str) -> bool {
    if url.is_empty() || url.len() > MAX_URL_BYTES {
        return false;
    }
    if url
        .chars()
        .any(|c| c.is_ascii_control() || c.is_whitespace())
    {
        return false;
    }
    let rest = if let Some(r) = url.strip_prefix("https://") {
        r
    } else if let Some(r) = url.strip_prefix("http://") {
        r
    } else {
        return false;
    };
    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    if authority.is_empty() || authority.contains('@') {
        return false;
    }
    if let Some(after_open) = authority.strip_prefix('[') {
        let Some((ipv6_str, tail)) = after_open.split_once(']') else {
            return false;
        };
        if ipv6_str.parse::<Ipv6Addr>().is_err() {
            return false;
        }
        if tail.is_empty() {
            return true;
        }
        let Some(port_str) = tail.strip_prefix(':') else {
            return false;
        };
        return is_valid_port(port_str);
    }

    let (host, port_opt) = match authority.split_once(':') {
        Some((h, p)) => (h, Some(p)),
        None => (authority, None),
    };
    if let Some(port_str) = port_opt
        && !is_valid_port(port_str)
    {
        return false;
    }
    is_valid_host(host)
}

fn is_valid_port(port: &str) -> bool {
    !port.is_empty()
        && port.bytes().all(|b| b.is_ascii_digit())
        && port.parse::<u16>().is_ok_and(|p| p > 0)
}

fn is_valid_host(host: &str) -> bool {
    if host.is_empty() || host.len() > 253 {
        return false;
    }
    if host.starts_with('.') || host.contains("..") {
        return false;
    }
    let mut has_alnum = false;
    for b in host.bytes() {
        if b.is_ascii_alphanumeric() {
            has_alnum = true;
        } else if !matches!(b, b'.' | b'-') {
            return false;
        }
    }
    has_alnum
}

/// Validates `#RGB` or `#RRGGBB` CSS hex color tokens.
pub fn is_valid_hex_color(color: &str) -> bool {
    let Some(hex) = color.strip_prefix('#') else {
        return false;
    };
    (hex.len() == 3 || hex.len() == 6) && hex.bytes().all(|b| b.is_ascii_hexdigit())
}

/// Validates a safe CSS/UI identifier token (`[A-Za-z0-9_-]`, 1..=32 bytes).
pub fn is_safe_token(token: &str) -> bool {
    !token.is_empty()
        && token.len() <= 32
        && token
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-'))
}

fn has_control(s: &str) -> bool {
    s.chars().any(char::is_control)
}

/// Monotonic tie-broken timestamp for conflict-free LWW merges.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
pub struct Stamp {
    pub updated_ms: u64,
    pub device_id: String,
}

impl Stamp {
    pub fn new(updated_ms: u64, device_id: impl Into<String>) -> Self {
        Self {
            updated_ms,
            device_id: device_id.into(),
        }
    }

    pub fn validate(&self) -> Result<(), String> {
        if self.device_id.trim().is_empty()
            || self.device_id.len() > 128
            || has_control(&self.device_id)
        {
            return Err("invalid stamp device_id".into());
        }
        Ok(())
    }
}

/// Two-color monochrome-first theme configuration (mirrors `docs/DESIGN.md`).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ThemeState {
    pub ink: String,
    pub ground: String,
    pub radius: u8,
    pub pattern: String,
    pub shape: String,
    pub density: u8,
    pub stamp: Stamp,
}

impl ThemeState {
    pub fn validate(&self) -> Result<(), String> {
        if !is_valid_hex_color(&self.ink) {
            return Err(format!("invalid theme ink color: {:?}", self.ink));
        }
        if !is_valid_hex_color(&self.ground) {
            return Err(format!("invalid theme ground color: {:?}", self.ground));
        }
        if !is_safe_token(&self.pattern) {
            return Err(format!("invalid theme pattern token: {:?}", self.pattern));
        }
        if !is_safe_token(&self.shape) {
            return Err(format!("invalid theme shape token: {:?}", self.shape));
        }
        self.stamp.validate()
    }
}

/// One synced tab or pinned item (tombstoned via `deleted: true` when removed).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SyncedTab {
    pub id: String,
    pub url: String,
    pub title: String,
    pub pinned: bool,
    pub workspace: String,
    pub order: u32,
    pub deleted: bool,
    pub stamp: Stamp,
}

impl SyncedTab {
    pub fn validate(&self) -> Result<(), String> {
        if self.id.trim().is_empty() || self.id.len() > 256 || has_control(&self.id) {
            return Err("invalid tab id".into());
        }
        if !is_web_url(&self.url) {
            return Err(format!("invalid tab URL: {:?}", self.url));
        }
        if self.workspace.trim().is_empty()
            || self.workspace.len() > 128
            || has_control(&self.workspace)
        {
            return Err("invalid tab workspace".into());
        }
        self.stamp.validate()
    }
}

/// Hierarchical pinned folder record (tombstoned via `deleted: true` when removed).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SyncedPinnedFolder {
    pub id: String,
    pub title: String,
    pub workspace: String,
    #[serde(default)]
    pub parent_id: String,
    pub order: u32,
    #[serde(default = "default_expanded")]
    pub expanded: bool,
    pub deleted: bool,
    pub stamp: Stamp,
}

const fn default_expanded() -> bool {
    true
}

impl SyncedPinnedFolder {
    pub fn validate(&self) -> Result<(), String> {
        if self.id.trim().is_empty() || self.id.len() > 256 || has_control(&self.id) {
            return Err("invalid pinned folder id".into());
        }
        if has_control(&self.title) || self.title.len() > 160 {
            return Err("invalid pinned folder title".into());
        }
        if self.workspace.trim().is_empty()
            || self.workspace.len() > 128
            || has_control(&self.workspace)
        {
            return Err("invalid pinned folder workspace".into());
        }
        if self.parent_id == self.id || self.parent_id.len() > 256 || has_control(&self.parent_id) {
            return Err("invalid pinned folder parent_id".into());
        }
        self.stamp.validate()
    }
}

/// Parent folder binding + position for a synced pinned tab (backward-compatible extension).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SyncedPinnedParent {
    pub id: String,
    #[serde(default)]
    pub parent_id: String,
    pub order: u32,
    pub stamp: Stamp,
}

impl SyncedPinnedParent {
    pub fn validate(&self) -> Result<(), String> {
        if self.id.trim().is_empty() || self.id.len() > 256 || has_control(&self.id) {
            return Err("invalid pinned parent id".into());
        }
        if self.parent_id == self.id || self.parent_id.len() > 256 || has_control(&self.parent_id) {
            return Err("invalid pinned parent_id".into());
        }
        self.stamp.validate()
    }
}

/// Portable cross-device browser snapshot.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SyncState {
    pub format: u32,
    pub theme: Option<ThemeState>,
    pub tabs: BTreeMap<String, SyncedTab>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub pinned_folders: BTreeMap<String, SyncedPinnedFolder>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub pinned_parents: BTreeMap<String, SyncedPinnedParent>,
}

impl Default for SyncState {
    fn default() -> Self {
        Self::new()
    }
}

impl SyncState {
    pub fn new() -> Self {
        Self {
            format: STATE_FORMAT,
            theme: None,
            tabs: BTreeMap::new(),
            pinned_folders: BTreeMap::new(),
            pinned_parents: BTreeMap::new(),
        }
    }

    /// Validates schema version, theme tokens, tab URLs, and map key-to-id invariants.
    pub fn validate(&self) -> Result<(), String> {
        if self.format != STATE_FORMAT {
            return Err(format!("unsupported state format: {}", self.format));
        }
        if let Some(ref theme) = self.theme {
            theme.validate()?;
        }
        for (key, tab) in &self.tabs {
            if key != &tab.id {
                return Err(format!(
                    "tab map key {:?} does not match id {:?}",
                    key, tab.id
                ));
            }
            tab.validate()?;
        }
        for (key, folder) in &self.pinned_folders {
            if key != &folder.id {
                return Err(format!(
                    "folder map key {:?} does not match id {:?}",
                    key, folder.id
                ));
            }
            folder.validate()?;
        }
        for (key, parent) in &self.pinned_parents {
            if key != &parent.id {
                return Err(format!(
                    "parent map key {:?} does not match id {:?}",
                    key, parent.id
                ));
            }
            parent.validate()?;
        }
        Ok(())
    }

    /// Inserts or updates a tab using LWW semantics. Drops tabs with invalid URLs or metadata.
    pub fn upsert_tab(&mut self, incoming: SyncedTab) {
        if incoming.validate().is_err() {
            return;
        }
        match self.tabs.get(&incoming.id) {
            Some(current) if current.stamp >= incoming.stamp => {}
            _ => {
                self.tabs.insert(incoming.id.clone(), incoming);
            }
        }
    }

    /// Inserts or updates a pinned folder using LWW semantics and guards against parent cycles.
    pub fn upsert_pinned_folder(&mut self, mut incoming: SyncedPinnedFolder) {
        if incoming.validate().is_err() {
            return;
        }
        if self.would_cycle_folder(&incoming.id, &incoming.parent_id) {
            incoming.parent_id.clear();
        }
        match self.pinned_folders.get(&incoming.id) {
            Some(current) if current.stamp >= incoming.stamp => {}
            _ => {
                self.pinned_folders.insert(incoming.id.clone(), incoming);
            }
        }
    }

    /// Inserts or updates a pinned tab's folder placement using LWW semantics.
    pub fn upsert_pinned_parent(&mut self, incoming: SyncedPinnedParent) {
        if incoming.validate().is_err() {
            return;
        }
        match self.pinned_parents.get(&incoming.id) {
            Some(current) if current.stamp >= incoming.stamp => {}
            _ => {
                self.pinned_parents.insert(incoming.id.clone(), incoming);
            }
        }
    }

    fn would_cycle_folder(&self, folder_id: &str, candidate_parent: &str) -> bool {
        let mut cur = candidate_parent;
        let mut depth = 0usize;
        while !cur.is_empty() {
            if cur == folder_id || depth >= 8 {
                return true;
            }
            cur = self
                .pinned_folders
                .get(cur)
                .map_or("", |f| f.parent_id.as_str());
            depth += 1;
        }
        false
    }

    /// Deterministic merge of `other` into `self` (commutative, associative, idempotent).
    pub fn merge(&mut self, other: &Self) {
        if let Some(incoming_theme) = &other.theme
            && incoming_theme.validate().is_ok()
        {
            let take = match &self.theme {
                None => true,
                Some(current) => incoming_theme.stamp > current.stamp,
            };
            if take {
                self.theme = Some(incoming_theme.clone());
            }
        }
        for tab in other.tabs.values() {
            self.upsert_tab(tab.clone());
        }
        for folder in other.pinned_folders.values() {
            self.upsert_pinned_folder(folder.clone());
        }
        for parent in other.pinned_parents.values() {
            self.upsert_pinned_parent(parent.clone());
        }
    }

    /// Returns live (non-deleted) pinned folders ordered by `(order asc, id asc)`.
    pub fn live_pinned_folders(&self) -> Vec<&SyncedPinnedFolder> {
        let mut live: Vec<&SyncedPinnedFolder> = self
            .pinned_folders
            .values()
            .filter(|f| !f.deleted)
            .collect();
        live.sort_by(|a, b| a.order.cmp(&b.order).then_with(|| a.id.cmp(&b.id)));
        live
    }

    /// Returns live (non-deleted) tabs ordered by `(pinned desc, order asc, id asc)`.
    pub fn live_tabs(&self) -> Vec<&SyncedTab> {
        let mut live: Vec<&SyncedTab> = self.tabs.values().filter(|t| !t.deleted).collect();
        live.sort_by(|a, b| {
            b.pinned
                .cmp(&a.pinned)
                .then_with(|| a.order.cmp(&b.order))
                .then_with(|| a.id.cmp(&b.id))
        });
        live
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tab(id: &str, url: &str, pinned: bool, deleted: bool, ms: u64, dev: &str) -> SyncedTab {
        SyncedTab {
            id: id.into(),
            url: url.into(),
            title: id.into(),
            pinned,
            workspace: "default".into(),
            order: 0,
            deleted,
            stamp: Stamp::new(ms, dev),
        }
    }

    fn theme(ink: &str, ground: &str, ms: u64, dev: &str) -> ThemeState {
        ThemeState {
            ink: ink.into(),
            ground: ground.into(),
            radius: 10,
            pattern: "honeycomb".into(),
            shape: "round".into(),
            density: 11,
            stamp: Stamp::new(ms, dev),
        }
    }

    #[test]
    fn merge_is_commutative_associative_and_idempotent() {
        let mut a = SyncState::new();
        a.theme = Some(theme("#ffffff", "#000000", 100, "mac-a"));
        a.upsert_tab(tab("t1", "https://x.com", true, false, 100, "mac-a"));
        a.upsert_tab(tab("t2", "https://google.com", false, false, 200, "mac-a"));

        let mut b = SyncState::new();
        b.theme = Some(theme("#000000", "#ffffff", 150, "mac-b"));
        b.upsert_tab(tab("t2", "https://google.com", false, true, 250, "mac-b"));
        b.upsert_tab(tab("t3", "https://github.com", false, false, 120, "mac-b"));

        let mut c = SyncState::new();
        c.upsert_tab(tab("t1", "https://x.com/home", true, false, 100, "mac-c"));

        // Commutativity: merge(a, b) == merge(b, a)
        let mut ab = a.clone();
        ab.merge(&b);
        let mut ba = b.clone();
        ba.merge(&a);
        assert_eq!(ab, ba);

        // Associativity: (a ∪ b) ∪ c == a ∪ (b ∪ c)
        let mut ab_c = ab.clone();
        ab_c.merge(&c);
        let mut bc = b.clone();
        bc.merge(&c);
        let mut a_bc = a.clone();
        a_bc.merge(&bc);
        assert_eq!(ab_c, a_bc);

        // Idempotency: x ∪ x == x
        let before = ab_c.clone();
        ab_c.merge(&before);
        assert_eq!(ab_c, before);

        // Tombstone wins over older live tab t2, and live_tabs orders pinned first.
        let live: Vec<&str> = ab_c.live_tabs().iter().map(|t| t.id.as_str()).collect();
        assert_eq!(live, vec!["t1", "t3"]);
        assert_eq!(ab_c.tabs["t1"].url, "https://x.com/home");
        assert_eq!(ab_c.theme.as_ref().unwrap().ink, "#000000");
    }

    #[test]
    fn url_theme_and_merge_reject_unsafe_inputs() {
        assert!(is_web_url("https://example.com/path?a=1#frag"));
        assert!(is_web_url("http://127.0.0.1:8787/healthz"));
        assert!(is_web_url("http://[::1]:8080/"));
        assert!(!is_web_url("javascript:alert(1)"));
        assert!(!is_web_url("file:///etc/passwd"));
        assert!(!is_web_url("chrome://settings"));
        assert!(!is_web_url("http://user:pass@example.com/"));
        assert!(!is_web_url("http://user:pass@/\r\n"));
        assert!(!is_web_url("https://?"));
        assert!(!is_web_url("https://"));
        assert!(!is_web_url("https://example.com/\r\nX-Inject: 1"));

        let mut st = SyncState::new();
        st.upsert_tab(tab("bad1", "javascript:alert(1)", false, false, 10, "dev"));
        st.upsert_tab(tab("bad2", "file:///etc/passwd", false, false, 10, "dev"));
        assert!(st.tabs.is_empty());

        let mut evil = SyncState::new();
        evil.theme = Some(theme(
            "#000; } body { display:none }",
            "\x1b[31mred",
            999,
            "dev",
        ));
        evil.tabs.insert(
            "js".into(),
            tab("js", "javascript:alert(1)", false, false, 999, "dev"),
        );
        assert!(evil.validate().is_err());

        st.merge(&evil);
        assert!(st.theme.is_none());
        assert!(st.tabs.is_empty());
    }

    #[test]
    fn nested_pinned_folders_merge_and_reject_cycles() {
        let mut a = SyncState::new();
        a.upsert_pinned_folder(SyncedPinnedFolder {
            id: "f-work".into(),
            title: "Work".into(),
            workspace: "personal".into(),
            parent_id: "".into(),
            order: 0,
            expanded: true,
            deleted: false,
            stamp: Stamp::new(100, "mac-a"),
        });
        a.upsert_pinned_folder(SyncedPinnedFolder {
            id: "f-pr".into(),
            title: "Reviews".into(),
            workspace: "personal".into(),
            parent_id: "f-work".into(),
            order: 1,
            expanded: false,
            deleted: false,
            stamp: Stamp::new(100, "mac-a"),
        });
        a.upsert_pinned_parent(SyncedPinnedParent {
            id: "pin-1".into(),
            parent_id: "f-pr".into(),
            order: 0,
            stamp: Stamp::new(100, "mac-a"),
        });

        let mut b = SyncState::new();
        b.merge(&a);
        assert_eq!(b.live_pinned_folders().len(), 2);
        assert_eq!(b.pinned_parents["pin-1"].parent_id, "f-pr");

        // Backward-compat: legacy SyncState JSON without pinned_folders/parents still parses.
        let legacy_json = r#"{"format":1,"theme":null,"tabs":{}}"#;
        let legacy: SyncState = serde_json::from_str(legacy_json).unwrap();
        assert!(legacy.pinned_folders.is_empty());
        assert!(legacy.pinned_parents.is_empty());
    }
}
