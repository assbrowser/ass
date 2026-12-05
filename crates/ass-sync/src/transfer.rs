//! Portable Import & Export for browser handover.
//!
//! - Export/Import ass portable JSON bundles (`SyncState` + `WorkspaceRegistry`).
//! - Import standard Netscape Bookmarks HTML (exported by Chrome, Safari, Firefox, Zen, Arc).
//! - Import Chromium `Bookmarks` JSON directly (`roots.{bookmark_bar,other,synced}`).

use crate::spaces::WorkspaceRegistry;
use crate::state::{STATE_FORMAT, Stamp, SyncState, SyncedTab, is_web_url};
use serde::{Deserialize, Serialize};

/// Complete portable ass transfer bundle.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ExportBundle {
    pub format: u32,
    pub exported_ms: u64,
    pub state: SyncState,
    pub workspaces: WorkspaceRegistry,
}

impl ExportBundle {
    pub fn to_json(&self) -> Result<String, String> {
        serde_json::to_string_pretty(self).map_err(|e| e.to_string())
    }

    pub fn from_json(raw: &str) -> Result<Self, String> {
        let bundle: Self = serde_json::from_str(raw).map_err(|e| e.to_string())?;
        if bundle.format != STATE_FORMAT {
            return Err(format!("unsupported bundle format: {}", bundle.format));
        }
        bundle.state.validate()?;
        bundle.workspaces.validate()?;
        Ok(bundle)
    }
}

/// One imported bookmark/link item.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImportedLink {
    pub url: String,
    pub title: String,
    pub folder: String,
}

/// Parses a Chromium `Bookmarks` JSON file (`roots.bookmark_bar`, `roots.other`, `roots.synced`).
pub fn import_chromium_bookmarks_json(raw: &str) -> Result<Vec<ImportedLink>, String> {
    let root: serde_json::Value = serde_json::from_str(raw).map_err(|e| e.to_string())?;
    let mut out = Vec::new();
    if let Some(roots) = root.get("roots").and_then(|v| v.as_object()) {
        for (name, node) in roots {
            collect_chromium_node(node, name, &mut out);
        }
    }
    Ok(out)
}

fn collect_chromium_node(node: &serde_json::Value, folder: &str, out: &mut Vec<ImportedLink>) {
    let kind = node.get("type").and_then(|v| v.as_str()).unwrap_or("");
    if kind == "url" {
        if let Some(url) = node.get("url").and_then(|v| v.as_str())
            && is_web_url(url)
        {
            let title = node
                .get("name")
                .and_then(|v| v.as_str())
                .unwrap_or(url)
                .to_owned();
            out.push(ImportedLink {
                url: url.to_owned(),
                title,
                folder: folder.to_owned(),
            });
        }
        return;
    }
    let next_folder = node
        .get("name")
        .and_then(|v| v.as_str())
        .filter(|s| !s.is_empty())
        .unwrap_or(folder);
    if let Some(children) = node.get("children").and_then(|v| v.as_array()) {
        for child in children {
            collect_chromium_node(child, next_folder, out);
        }
    }
}

/// Parses a standard Netscape Bookmarks HTML file (Chrome / Safari / Zen / Firefox export).
pub fn import_netscape_bookmarks_html(html: &str) -> Vec<ImportedLink> {
    let mut out = Vec::new();
    let lower = html.to_ascii_lowercase();
    let mut pos = 0;
    while let Some(rel) = lower[pos..].find("<a ") {
        let start = pos + rel;
        let Some(tag_end_rel) = lower[start..].find('>') else {
            break;
        };
        let tag_end = start + tag_end_rel;
        let tag = &html[start..tag_end];
        let tag_lower = &lower[start..tag_end];

        let href = extract_attr(tag, tag_lower, "href=").map(|u| decode_html_entities(&u));
        let close_start = tag_end + 1;
        let Some(close_rel) = lower[close_start..].find("</a>") else {
            pos = close_start;
            continue;
        };
        let title = decode_html_entities(html[close_start..close_start + close_rel].trim());
        if let Some(url) = href
            && is_web_url(&url)
        {
            out.push(ImportedLink {
                title: if title.is_empty() { url.clone() } else { title },
                url,
                folder: "Imported".into(),
            });
        }
        pos = close_start + close_rel + 4;
    }
    out
}

/// Matches a whole attribute name (preceded by ASCII whitespace) rather than substrings like `data-href=`.
fn extract_attr(orig: &str, lower: &str, key: &str) -> Option<String> {
    let bytes = lower.as_bytes();
    let mut search_from = 0;
    while let Some(rel) = lower[search_from..].find(key) {
        let pos = search_from + rel;
        let preceded_by_ws = pos > 0 && bytes[pos - 1].is_ascii_whitespace();
        if !preceded_by_ws {
            search_from = pos + 1;
            continue;
        }
        let idx = pos + key.len();
        let rest = &orig[idx..];
        let mut chars = rest.chars();
        let quote = chars.next()?;
        if quote == '"' || quote == '\'' {
            let inner = &rest[1..];
            let end = inner.find(quote)?;
            return Some(inner[..end].to_owned());
        } else {
            let end = rest.find(char::is_whitespace).unwrap_or(rest.len());
            return Some(rest[..end].to_owned());
        }
    }
    None
}

fn decode_html_entities(input: &str) -> String {
    if !input.contains('&') {
        return input.to_owned();
    }
    let mut out = String::with_capacity(input.len());
    let mut rest = input;
    while let Some(amp) = rest.find('&') {
        out.push_str(&rest[..amp]);
        let after = &rest[amp..];
        if let Some(rem) = after.strip_prefix("&amp;") {
            out.push('&');
            rest = rem;
        } else if let Some(rem) = after.strip_prefix("&lt;") {
            out.push('<');
            rest = rem;
        } else if let Some(rem) = after.strip_prefix("&gt;") {
            out.push('>');
            rest = rem;
        } else if let Some(rem) = after.strip_prefix("&quot;") {
            out.push('"');
            rest = rem;
        } else if let Some(rem) = after.strip_prefix("&#39;") {
            out.push('\'');
            rest = rem;
        } else if let Some(rem) = after.strip_prefix("&apos;") {
            out.push('\'');
            rest = rem;
        } else {
            out.push('&');
            rest = &after[1..];
        }
    }
    out.push_str(rest);
    out
}

/// Converts imported links into pinned `SyncedTab` entries inside a `SyncState`.
pub fn apply_imports_to_state(
    state: &mut SyncState,
    links: &[ImportedLink],
    workspace: &str,
    device_id: &str,
    now_ms: u64,
) -> usize {
    let mut added = 0;
    for (idx, link) in links.iter().enumerate() {
        if !is_web_url(&link.url) {
            continue;
        }
        let id = format!("import-{now_ms}-{idx}");
        state.upsert_tab(SyncedTab {
            id,
            url: link.url.clone(),
            title: link.title.clone(),
            pinned: true,
            workspace: workspace.to_owned(),
            order: idx as u32,
            deleted: false,
            stamp: Stamp::new(now_ms, device_id),
        });
        added += 1;
    }
    added
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::spaces::ProfileConfig;
    use crate::state::ThemeState;

    #[test]
    fn chromium_json_and_netscape_html_import_plus_bundle_round_trip() {
        let chrome_json = r#"{
          "roots": {
            "bookmark_bar": {
              "type": "folder",
              "name": "Bookmarks Bar",
              "children": [
                {"type": "url", "name": "Notes", "url": "https://example.org/notes"},
                {"type": "url", "name": "Bad", "url": "javascript:alert(1)"},
                {"type": "url", "name": "UserInfo", "url": "http://user:pass@/\r\n"}
              ]
            }
          }
        }"#;
        let from_chrome = import_chromium_bookmarks_json(chrome_json).unwrap();
        assert_eq!(from_chrome.len(), 1);
        assert_eq!(from_chrome[0].url, "https://example.org/notes");

        let netscape = r#"<!DOCTYPE NETSCAPE-Bookmark-file-1>
          <DL><p><DT><A DATA-HREF="https://spoof.example" HREF="https://example.org/ass?a=1&amp;b=2">ass &amp; repo</A>
          <DT><A HREF="file:///etc/passwd">Ignore local</A></DL>"#;
        let from_html = import_netscape_bookmarks_html(netscape);
        assert_eq!(from_html.len(), 1);
        assert_eq!(from_html[0].url, "https://example.org/ass?a=1&b=2");
        assert_eq!(from_html[0].title, "ass & repo");

        let mut state = SyncState::new();
        assert_eq!(
            apply_imports_to_state(&mut state, &from_chrome, "default", "mac-1", 500),
            1
        );
        let bundle = ExportBundle {
            format: STATE_FORMAT,
            exported_ms: 500,
            state,
            workspaces: WorkspaceRegistry::with_default("mac-1", 500),
        };
        let encoded = bundle.to_json().unwrap();
        let decoded = ExportBundle::from_json(&encoded).unwrap();
        assert_eq!(decoded, bundle);
    }

    #[test]
    fn export_bundle_rejects_bad_urls_profile_traversal_bad_format_and_css_theme() {
        let valid_bundle = ExportBundle {
            format: STATE_FORMAT,
            exported_ms: 500,
            state: SyncState::new(),
            workspaces: WorkspaceRegistry::with_default("mac-1", 500),
        };

        // 1. Bad tab URL (javascript:)
        let mut bad_url = valid_bundle.clone();
        bad_url.state.tabs.insert(
            "t1".into(),
            SyncedTab {
                id: "t1".into(),
                url: "javascript:alert(1)".into(),
                title: "XSS".into(),
                pinned: false,
                workspace: "default".into(),
                order: 0,
                deleted: false,
                stamp: Stamp::new(1, "dev"),
            },
        );
        assert!(ExportBundle::from_json(&bad_url.to_json().unwrap()).is_err());

        // 2. Profile directory path traversal
        let mut bad_dir = valid_bundle.clone();
        bad_dir.workspaces.profiles.insert(
            "p2".into(),
            ProfileConfig {
                id: "p2".into(),
                name: "Escaped".into(),
                directory: "../../escaped".into(),
                deleted: false,
                stamp: Stamp::new(1, "dev"),
            },
        );
        assert!(ExportBundle::from_json(&bad_dir.to_json().unwrap()).is_err());

        // 3. Invalid inner state.format
        let mut bad_fmt = valid_bundle.clone();
        bad_fmt.state.format = 999;
        assert!(ExportBundle::from_json(&bad_fmt.to_json().unwrap()).is_err());

        // 4. CSS/ANSI injection in ThemeState
        let mut bad_theme = valid_bundle;
        bad_theme.state.theme = Some(ThemeState {
            ink: "#000; } body { display:none }".into(),
            ground: "\x1b[31mred\x1b[0m".into(),
            radius: 10,
            pattern: "honeycomb".into(),
            shape: "round".into(),
            density: 11,
            stamp: Stamp::new(1, "dev"),
        });
        assert!(ExportBundle::from_json(&bad_theme.to_json().unwrap()).is_err());
    }
}
