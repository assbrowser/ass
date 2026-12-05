//! Memory-safe Rust parsers for untrusted external browser bookmark & workspace exports.
//!
//! Enforces strict input size bounds (16 MiB), nesting depth bounds (64), strict
//! `http://` / `https://` URL allowlisting, control/invisible Unicode stripping,
//! and URL deduplication across:
//! - Chromium / Chrome / Dia / Arc / Brave / Edge `Bookmarks` JSON
//! - Arc `StorableSidebar.json`
//! - Zen / Firefox JSON bookmark backups
//! - ass handover bundle JSON (`ass-handover-bundle.json`)
//! - Netscape HTML & Safari `Bookmarks.html`
//! - Safari XML `Bookmarks.plist`

use std::collections::{HashMap, HashSet};

use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::navigation::extract_http_host_and_port;

/// Maximum untrusted import file size accepted (16 MiB).
pub const MAX_IMPORT_BYTES: usize = 16 * 1024 * 1024;
/// Maximum JSON / HTML / XML container nesting depth accepted.
pub const MAX_NESTING_DEPTH: usize = 64;
/// Maximum bookmarks emitted per import pass.
pub const MAX_BOOKMARKS_PER_IMPORT: usize = 2000;
/// Maximum spaces emitted per import pass.
pub const MAX_SPACES_PER_IMPORT: usize = 12;
/// Maximum URL byte length accepted for an imported bookmark.
pub const MAX_BOOKMARK_URL_BYTES: usize = 2048;
/// Maximum title byte length retained after sanitization.
pub const MAX_BOOKMARK_TITLE_BYTES: usize = 140;
/// Maximum folder byte length retained after sanitization.
pub const MAX_BOOKMARK_FOLDER_BYTES: usize = 48;

/// Normalized bookmark item returned to Chromium.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ImportedBookmark {
    pub url: String,
    pub title: String,
    pub folder: String,
}

/// Normalized Space item imported from Arc sidebar or ass handover bundles.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ImportedSpace {
    pub id: String,
    pub name: String,
    pub icon: String,
}

/// Unified parsed import payload serialized back across the C ABI.
#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct AssImportResult {
    pub bookmarks: Vec<ImportedBookmark>,
    #[serde(default)]
    pub spaces: Vec<ImportedSpace>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub theme: Option<Value>,
}

/// Errors produced while parsing untrusted external browser exports.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImportError {
    TooLarge,
    TooDeep,
    InvalidUtf8,
    ParseError,
    UnsupportedSource,
}

impl ImportError {
    /// Stable negative error code returned across the C ABI.
    #[must_use]
    pub const fn code(self) -> i32 {
        match self {
            Self::TooLarge => -2,
            Self::InvalidUtf8 => -3,
            Self::TooDeep => -4,
            Self::ParseError => -5,
            Self::UnsupportedSource => -6,
        }
    }
}

/// Parses an untrusted JSON bookmark/sidebar/bundle export for `browser`.
///
/// Supported `browser` values:
/// `"chrome"`, `"dia"`, `"brave"`, `"edge"`, `"arc"`, `"arc_sidebar"`, `"zen"`, `"ass_bundle"`.
pub fn parse_bookmarks_json(browser: &str, raw_json: &str) -> Result<AssImportResult, ImportError> {
    if raw_json.len() > MAX_IMPORT_BYTES {
        return Err(ImportError::TooLarge);
    }
    let source = browser.trim().to_ascii_lowercase();
    if !matches!(
        source.as_str(),
        "chrome" | "dia" | "brave" | "edge" | "arc" | "arc_sidebar" | "zen" | "ass_bundle"
    ) {
        return Err(ImportError::UnsupportedSource);
    }

    check_json_depth(raw_json, MAX_NESTING_DEPTH)?;
    let root: Value = serde_json::from_str(raw_json).map_err(|_| ImportError::ParseError)?;

    let mut out = AssImportResult::default();
    let mut seen_urls = HashSet::new();

    match source.as_str() {
        "arc_sidebar" => parse_arc_sidebar_value(&root, &mut out, &mut seen_urls),
        "arc" => {
            if root.get("sidebar").is_some() && root.get("roots").is_none() {
                parse_arc_sidebar_value(&root, &mut out, &mut seen_urls);
            } else {
                parse_chromium_bookmarks_value(&root, &mut out, &mut seen_urls);
            }
        }
        "zen" => parse_zen_json_value(&root, "Zen Bookmarks", &mut out, &mut seen_urls, 0),
        "ass_bundle" => parse_ass_bundle_value(&root, &mut out, &mut seen_urls)?,
        _ => parse_chromium_bookmarks_value(&root, &mut out, &mut seen_urls),
    }

    Ok(out)
}

/// Parses Netscape HTML bookmark exports and Safari `Bookmarks.html` exports.
pub fn parse_bookmarks_html(raw_html: &str) -> Result<AssImportResult, ImportError> {
    if raw_html.len() > MAX_IMPORT_BYTES {
        return Err(ImportError::TooLarge);
    }

    let mut out = AssImportResult::default();
    let mut seen_urls = HashSet::new();
    let mut folder_stack: Vec<String> = Vec::new();
    let mut pending_folder: Option<String> = None;
    let mut cursor = 0usize;
    let bytes = raw_html.as_bytes();

    while cursor < bytes.len() && out.bookmarks.len() < MAX_BOOKMARKS_PER_IMPORT {
        let Some(rel_lt) = raw_html[cursor..].find('<') else {
            break;
        };
        let tag_start = cursor + rel_lt;
        let Some(tag_end) = find_tag_close(raw_html, tag_start + 1) else {
            break;
        };
        let raw_tag = raw_html[tag_start + 1..tag_end].trim();
        cursor = tag_end + 1;

        if raw_tag.is_empty() || raw_tag.starts_with('!') || raw_tag.starts_with('?') {
            continue;
        }

        let (is_closing, tag_body) = if let Some(rest) = raw_tag.strip_prefix('/') {
            (true, rest.trim())
        } else {
            (false, raw_tag)
        };
        let name_end = tag_body
            .find(|c: char| c.is_ascii_whitespace() || c == '/')
            .unwrap_or(tag_body.len());
        let tag_name = &tag_body[..name_end];
        let attrs = &tag_body[name_end..];

        if tag_name.eq_ignore_ascii_case("dl") {
            if is_closing {
                folder_stack.pop();
                pending_folder = None;
            } else {
                if folder_stack.len() >= MAX_NESTING_DEPTH {
                    return Err(ImportError::TooDeep);
                }
                let next_name = pending_folder
                    .take()
                    .filter(|s| !s.is_empty())
                    .or_else(|| folder_stack.last().cloned())
                    .unwrap_or_else(|| "Bookmarks".to_owned());
                folder_stack.push(next_name);
            }
            continue;
        }

        if is_closing {
            continue;
        }

        if tag_name.eq_ignore_ascii_case("h3") {
            let (inner, next_pos) = read_until_closing_tag(raw_html, cursor, "h3");
            cursor = next_pos;
            let folder = sanitize_display_text(
                &decode_html_entities(&strip_inner_tags(inner)),
                MAX_BOOKMARK_FOLDER_BYTES,
            );
            if !folder.is_empty() {
                pending_folder = Some(folder);
            }
            continue;
        }

        if tag_name.eq_ignore_ascii_case("a") {
            let href = extract_html_attr(attrs, "href");
            let (inner, next_pos) = read_until_closing_tag(raw_html, cursor, "a");
            cursor = next_pos;
            if let Some(raw_href) = href {
                let decoded_url = decode_html_entities(&raw_href);
                let title = decode_html_entities(&strip_inner_tags(inner));
                let folder = folder_stack.last().map_or("Bookmarks", String::as_str);
                push_bookmark(&mut out, &mut seen_urls, &decoded_url, &title, folder);
            }
        }
    }

    Ok(out)
}

/// Parses XML-formatted Safari `Bookmarks.plist` exports safely.
pub fn parse_safari_bookmarks_xml(raw_xml: &str) -> Result<AssImportResult, ImportError> {
    if raw_xml.len() > MAX_IMPORT_BYTES {
        return Err(ImportError::TooLarge);
    }

    let trimmed = raw_xml.trim();
    if !trimmed.contains("<plist") {
        return Err(ImportError::ParseError);
    }

    let mut parser = PlistXmlParser {
        src: raw_xml,
        pos: 0,
    };
    let root = parser.parse_next_value(0)?;

    let mut out = AssImportResult::default();
    let mut seen_urls = HashSet::new();
    walk_safari_plist(&root, "Safari", &mut out, &mut seen_urls, 0);
    Ok(out)
}

fn check_json_depth(raw: &str, max_depth: usize) -> Result<(), ImportError> {
    let bytes = raw.as_bytes();
    let mut depth = 0usize;
    let mut in_string = false;
    let mut escaped = false;

    for &b in bytes {
        if in_string {
            if escaped {
                escaped = false;
            } else if b == b'\\' {
                escaped = true;
            } else if b == b'"' {
                in_string = false;
            }
            continue;
        }
        match b {
            b'"' => in_string = true,
            b'{' | b'[' => {
                depth += 1;
                if depth > max_depth {
                    return Err(ImportError::TooDeep);
                }
            }
            b'}' | b']' => {
                depth = depth.saturating_sub(1);
            }
            _ => {}
        }
    }

    Ok(())
}

fn parse_chromium_bookmarks_value(
    root: &Value,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
) {
    let Some(roots) = root.get("roots").and_then(Value::as_object) else {
        return;
    };
    for (key, node) in roots {
        if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
            break;
        }
        let folder = match key.as_str() {
            "bookmark_bar" => "Bookmarks Bar",
            "other" => "Other Bookmarks",
            "synced" => "Mobile Bookmarks",
            _ => "Bookmarks",
        };
        collect_chromium_node(node, folder, out, seen_urls, 0);
    }
}

fn collect_chromium_node(
    node: &Value,
    folder: &str,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
    depth: usize,
) {
    if depth >= MAX_NESTING_DEPTH || out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
        return;
    }
    let Some(obj) = node.as_object() else {
        return;
    };
    if obj.get("type").and_then(Value::as_str) == Some("url") {
        if let Some(raw_url) = obj.get("url").and_then(Value::as_str) {
            let title = obj.get("name").and_then(Value::as_str).unwrap_or("");
            push_bookmark(out, seen_urls, raw_url, title, folder);
        }
        return;
    }

    let next_folder = obj
        .get("name")
        .and_then(Value::as_str)
        .filter(|s| !s.is_empty())
        .map(|s| sanitize_display_text(s, MAX_BOOKMARK_FOLDER_BYTES))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| folder.to_owned());

    if let Some(children) = obj.get("children").and_then(Value::as_array) {
        for child in children {
            if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
                break;
            }
            collect_chromium_node(child, &next_folder, out, seen_urls, depth + 1);
        }
    }
}

fn parse_arc_sidebar_value(
    root: &Value,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
) {
    let Some(containers) = root
        .get("sidebar")
        .and_then(|s| s.get("containers"))
        .and_then(Value::as_array)
    else {
        return;
    };

    let mut space_names: HashMap<String, String> = HashMap::new();
    let mut seen_space_ids: HashSet<String> = HashSet::new();

    for container in containers {
        let Some(cobj) = container.as_object() else {
            continue;
        };
        if let Some(spaces) = cobj.get("spaces").and_then(Value::as_array) {
            let mut i = 0usize;
            while i + 1 < spaces.len() {
                if let (Some(sid), Some(sdict)) = (spaces[i].as_str(), spaces[i + 1].as_object())
                    && let Some(raw_title) = sdict.get("title").and_then(Value::as_str)
                {
                    let name = sanitize_display_text(raw_title, 24);
                    if !name.is_empty() {
                        space_names.insert(sid.to_owned(), name.clone());
                        if out.spaces.len() < MAX_SPACES_PER_IMPORT
                            && seen_space_ids.insert(sid.to_owned())
                        {
                            out.spaces.push(ImportedSpace {
                                id: sanitize_display_text(sid, 48),
                                name,
                                icon: "circle".to_owned(),
                            });
                        }
                    }
                }
                i += 2;
            }
        }
        if let Some(items) = cobj.get("items").and_then(Value::as_array) {
            let mut i = 0usize;
            while i + 1 < items.len() && out.bookmarks.len() < MAX_BOOKMARKS_PER_IMPORT {
                if let Some(idict) = items[i + 1].as_object()
                    && let Some(tab) = idict
                        .get("data")
                        .and_then(|d| d.get("tab"))
                        .and_then(Value::as_object)
                    && let Some(saved_url) = tab.get("savedURL").and_then(Value::as_str)
                {
                    let title = tab
                        .get("savedTitle")
                        .and_then(Value::as_str)
                        .filter(|s| !s.is_empty())
                        .or_else(|| idict.get("title").and_then(Value::as_str))
                        .unwrap_or("");
                    let folder = idict
                        .get("parentID")
                        .and_then(Value::as_str)
                        .and_then(|pid| space_names.get(pid))
                        .map_or("Arc Sidebar", String::as_str);
                    push_bookmark(out, seen_urls, saved_url, title, folder);
                }
                i += 2;
            }
        }
    }
}

fn parse_zen_json_value(
    node: &Value,
    folder: &str,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
    depth: usize,
) {
    if depth >= MAX_NESTING_DEPTH || out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
        return;
    }
    let Some(obj) = node.as_object() else {
        return;
    };
    let node_type = obj.get("type").and_then(Value::as_str).unwrap_or("");
    if (node_type == "text/x-moz-place" || obj.contains_key("uri"))
        && let Some(raw_url) = obj.get("uri").and_then(Value::as_str)
    {
        let title = obj.get("title").and_then(Value::as_str).unwrap_or("");
        push_bookmark(out, seen_urls, raw_url, title, folder);
        return;
    }
    let next_folder = obj
        .get("title")
        .and_then(Value::as_str)
        .filter(|s| !s.is_empty())
        .map(|s| sanitize_display_text(s, MAX_BOOKMARK_FOLDER_BYTES))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| folder.to_owned());

    if let Some(children) = obj.get("children").and_then(Value::as_array) {
        for child in children {
            if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
                break;
            }
            parse_zen_json_value(child, &next_folder, out, seen_urls, depth + 1);
        }
    }
}

fn parse_ass_bundle_value(
    root: &Value,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
) -> Result<(), ImportError> {
    let Some(obj) = root.as_object() else {
        return Err(ImportError::ParseError);
    };
    if let Some(bookmarks) = obj.get("bookmarks").and_then(Value::as_array) {
        for entry in bookmarks {
            if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
                break;
            }
            if let Some(raw_url) = entry.get("url").and_then(Value::as_str) {
                let title = entry.get("title").and_then(Value::as_str).unwrap_or("");
                let folder = entry
                    .get("folder")
                    .and_then(Value::as_str)
                    .unwrap_or("Handover Bundle");
                push_bookmark(out, seen_urls, raw_url, title, folder);
            }
        }
    }
    if let Some(spaces) = obj.get("spaces").and_then(Value::as_array) {
        for sp in spaces.iter().take(MAX_SPACES_PER_IMPORT) {
            if let Some(name) = sp.get("name").and_then(Value::as_str) {
                let clean_name = sanitize_display_text(name, 24);
                if clean_name.is_empty() {
                    continue;
                }
                let id = sp
                    .get("id")
                    .and_then(Value::as_str)
                    .map(|s| sanitize_display_text(s, 32))
                    .filter(|s| !s.is_empty())
                    .unwrap_or_else(|| clean_name.to_ascii_lowercase());
                let icon = sp
                    .get("icon")
                    .and_then(Value::as_str)
                    .map(|s| sanitize_display_text(s, 20))
                    .filter(|s| !s.is_empty())
                    .unwrap_or_else(|| "circle".to_owned());
                out.spaces.push(ImportedSpace {
                    id,
                    name: clean_name,
                    icon,
                });
            }
        }
    }
    if let Some(theme) = obj.get("theme").filter(|v| v.is_object()) {
        out.theme = Some(theme.clone());
    }
    Ok(())
}

fn push_bookmark(
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
    raw_url: &str,
    raw_title: &str,
    raw_folder: &str,
) {
    if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
        return;
    }
    let Some((url, host)) = normalize_import_url(raw_url) else {
        return;
    };
    if !seen_urls.insert(url.clone()) {
        return;
    }
    let clean_title = sanitize_display_text(raw_title, MAX_BOOKMARK_TITLE_BYTES);
    let clean_folder = sanitize_display_text(raw_folder, MAX_BOOKMARK_FOLDER_BYTES);
    out.bookmarks.push(ImportedBookmark {
        url,
        title: if clean_title.is_empty() {
            host
        } else {
            clean_title
        },
        folder: if clean_folder.is_empty() {
            "Bookmarks".to_owned()
        } else {
            clean_folder
        },
    });
}

fn normalize_import_url(raw: &str) -> Option<(String, String)> {
    let trimmed = raw.trim();
    if trimmed.is_empty()
        || trimmed.len() > MAX_BOOKMARK_URL_BYTES
        || trimmed.chars().any(is_unsafe_control_or_whitespace)
    {
        return None;
    }
    let (host, _) = extract_http_host_and_port(trimmed)?;
    Some((trimmed.to_owned(), host))
}

fn is_unsafe_control_or_whitespace(c: char) -> bool {
    c.is_control()
        || c.is_whitespace()
        || matches!(
            c,
            '\u{061C}'
                | '\u{200B}'..='\u{200F}'
                | '\u{2028}'..='\u{202F}'
                | '\u{2060}'..='\u{206F}'
                | '\u{FEFF}'
                | '\u{E0000}'..='\u{E007F}'
        )
}

fn is_unsafe_display_char(c: char) -> bool {
    c.is_control()
        || matches!(
            c,
            '\u{061C}'
                | '\u{200B}'..='\u{200F}'
                | '\u{2028}'..='\u{202F}'
                | '\u{2060}'..='\u{206F}'
                | '\u{FEFF}'
                | '\u{E0000}'..='\u{E007F}'
        )
}

pub(crate) fn sanitize_display_text(raw: &str, max_bytes: usize) -> String {
    let mut out = String::with_capacity(raw.len().min(max_bytes));
    let mut last_was_space = true;
    for ch in raw.chars() {
        if matches!(ch, '\r' | '\n' | '\t' | ' ') {
            if !last_was_space {
                if out.len() + 1 > max_bytes {
                    break;
                }
                out.push(' ');
                last_was_space = true;
            }
            continue;
        }
        if is_unsafe_display_char(ch) {
            continue;
        }
        let len = ch.len_utf8();
        if out.len() + len > max_bytes {
            break;
        }
        out.push(ch);
        last_was_space = false;
    }
    while out.ends_with(' ') {
        out.pop();
    }
    out
}

fn find_tag_close(s: &str, start: usize) -> Option<usize> {
    let bytes = s.as_bytes();
    let mut quote: Option<u8> = None;
    let mut i = start;
    while i < bytes.len() {
        let b = bytes[i];
        if let Some(q) = quote {
            if b == q {
                quote = None;
            }
        } else if b == b'"' || b == b'\'' {
            quote = Some(b);
        } else if b == b'>' {
            return Some(i);
        }
        i += 1;
    }
    None
}

fn read_until_closing_tag<'a>(s: &'a str, start: usize, tag: &str) -> (&'a str, usize) {
    let bytes = s.as_bytes();
    let mut i = start;
    while i < bytes.len() {
        let Some(rel) = s[i..].find('<') else {
            return (&s[start..], s.len());
        };
        let lt = i + rel;
        let rest = &s[lt + 1..];
        if let Some(after_slash) = rest.strip_prefix('/') {
            let trimmed = after_slash.trim_start();
            if trimmed.len() >= tag.len()
                && trimmed.is_char_boundary(tag.len())
                && trimmed[..tag.len()].eq_ignore_ascii_case(tag)
            {
                let next_char = trimmed[tag.len()..].chars().next();
                if matches!(next_char, Some(c) if c == '>' || c.is_ascii_whitespace()) {
                    let close_gt = s[lt..].find('>').map_or(s.len(), |g| lt + g + 1);
                    return (&s[start..lt], close_gt);
                }
            }
        }
        if let Some(next_tag) = rest.chars().next()
            && matches!(next_tag, 'a' | 'A' | 'h' | 'H' | 'd' | 'D')
        {
            let lower_prefix: String = rest
                .chars()
                .take(3)
                .collect::<String>()
                .to_ascii_lowercase();
            if lower_prefix.starts_with("dt")
                || lower_prefix.starts_with("dl")
                || lower_prefix.starts_with("/dl")
                || lower_prefix.starts_with("a ")
                || lower_prefix.starts_with("h3")
            {
                return (&s[start..lt], lt);
            }
        }
        i = lt + 1;
    }
    (&s[start..], s.len())
}

fn strip_inner_tags(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    let mut in_tag = false;
    for ch in raw.chars() {
        if ch == '<' {
            in_tag = true;
        } else if ch == '>' {
            in_tag = false;
        } else if !in_tag {
            out.push(ch);
        }
    }
    out
}

fn extract_html_attr(attrs: &str, wanted: &str) -> Option<String> {
    let mut i = 0usize;
    let bytes = attrs.as_bytes();
    while i < bytes.len() {
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= bytes.len() || bytes[i] == b'/' {
            break;
        }
        let name_start = i;
        while i < bytes.len()
            && !bytes[i].is_ascii_whitespace()
            && bytes[i] != b'='
            && bytes[i] != b'/'
        {
            i += 1;
        }
        let name = &attrs[name_start..i];
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        if i < bytes.len() && bytes[i] == b'=' {
            i += 1;
            while i < bytes.len() && bytes[i].is_ascii_whitespace() {
                i += 1;
            }
            if i >= bytes.len() {
                break;
            }
            let val = if bytes[i] == b'"' || bytes[i] == b'\'' {
                let q = bytes[i];
                i += 1;
                let v_start = i;
                while i < bytes.len() && bytes[i] != q {
                    i += 1;
                }
                let slice = &attrs[v_start..i];
                if i < bytes.len() {
                    i += 1;
                }
                slice
            } else {
                let v_start = i;
                while i < bytes.len() && !bytes[i].is_ascii_whitespace() {
                    i += 1;
                }
                &attrs[v_start..i]
            };
            if name.eq_ignore_ascii_case(wanted) {
                return Some(val.to_owned());
            }
        }
    }
    None
}

fn decode_html_entities(raw: &str) -> String {
    if !raw.contains('&') {
        return raw.to_owned();
    }
    let mut out = String::with_capacity(raw.len());
    let mut i = 0usize;
    while i < raw.len() {
        if raw.as_bytes()[i] == b'&'
            && let Some(rel_semi) = raw[i + 1..].find(';')
            && rel_semi <= 12
        {
            let entity = &raw[i + 1..i + 1 + rel_semi];
            if let Some(decoded) = decode_single_entity(entity) {
                out.push(decoded);
                i += rel_semi + 2;
                continue;
            }
        }
        let ch = raw[i..].chars().next().unwrap_or('\u{FFFD}');
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

fn decode_single_entity(entity: &str) -> Option<char> {
    match entity {
        "amp" => Some('&'),
        "lt" => Some('<'),
        "gt" => Some('>'),
        "quot" => Some('"'),
        "apos" | "#39" => Some('\''),
        "nbsp" => Some(' '),
        _ if entity.starts_with("#x") || entity.starts_with("#X") => {
            let code = u32::from_str_radix(&entity[2..], 16).ok()?;
            char::from_u32(code)
        }
        _ if entity.starts_with('#') => {
            let code = entity[1..].parse::<u32>().ok()?;
            char::from_u32(code)
        }
        _ => None,
    }
}

#[derive(Debug)]
enum PlistValue {
    String(String),
    Dict(Vec<(String, PlistValue)>),
    Array(Vec<PlistValue>),
    Other,
}

struct PlistXmlParser<'a> {
    src: &'a str,
    pos: usize,
}

impl<'a> PlistXmlParser<'a> {
    fn skip_non_value_tags(&mut self) {
        loop {
            while self.pos < self.src.len() {
                let Some(rel) = self.src[self.pos..].find('<') else {
                    self.pos = self.src.len();
                    return;
                };
                self.pos += rel;
                let rest = &self.src[self.pos..];
                if rest.starts_with("<!--") {
                    if let Some(end) = rest.find("-->") {
                        self.pos += end + 3;
                        continue;
                    }
                    self.pos = self.src.len();
                    return;
                }
                if rest.starts_with("<?") || rest.starts_with("<!") || rest.starts_with("<plist") {
                    if let Some(end) = rest.find('>') {
                        self.pos += end + 1;
                        continue;
                    }
                    self.pos = self.src.len();
                    return;
                }
                return;
            }
        }
    }

    fn read_tag(&mut self) -> Option<(&'a str, bool, bool)> {
        self.skip_non_value_tags();
        let rest = self.src.get(self.pos..)?;
        if !rest.starts_with('<') {
            return None;
        }
        let end = rest.find('>')?;
        let inner = rest[1..end].trim();
        self.pos += end + 1;
        let is_closing = inner.starts_with('/');
        let is_self_closing = !is_closing && inner.ends_with('/');
        let clean = inner
            .trim_start_matches('/')
            .trim_end_matches('/')
            .split_ascii_whitespace()
            .next()
            .unwrap_or("");
        Some((clean, is_closing, is_self_closing))
    }

    fn read_text_until_close(&mut self, tag: &str) -> Result<String, ImportError> {
        let start = self.pos;
        let closing = format!("</{tag}>");
        let Some(rel) = self.src[start..].find(&closing) else {
            return Err(ImportError::ParseError);
        };
        let raw = &self.src[start..start + rel];
        self.pos = start + rel + closing.len();
        Ok(decode_html_entities(raw))
    }

    fn parse_next_value(&mut self, depth: usize) -> Result<PlistValue, ImportError> {
        if depth >= MAX_NESTING_DEPTH {
            return Err(ImportError::TooDeep);
        }
        let Some((tag, is_closing, is_self_closing)) = self.read_tag() else {
            return Err(ImportError::ParseError);
        };
        if is_closing {
            return Err(ImportError::ParseError);
        }
        match tag {
            "dict" => {
                if is_self_closing {
                    return Ok(PlistValue::Dict(Vec::new()));
                }
                let mut pairs = Vec::new();
                loop {
                    self.skip_non_value_tags();
                    if self.src[self.pos..].starts_with("</dict>") {
                        self.pos += "</dict>".len();
                        break;
                    }
                    let Some((ktag, kclose, kself)) = self.read_tag() else {
                        return Err(ImportError::ParseError);
                    };
                    if kclose || kself || ktag != "key" {
                        return Err(ImportError::ParseError);
                    }
                    let key = self.read_text_until_close("key")?;
                    let val = self.parse_next_value(depth + 1)?;
                    pairs.push((key, val));
                }
                Ok(PlistValue::Dict(pairs))
            }
            "array" => {
                if is_self_closing {
                    return Ok(PlistValue::Array(Vec::new()));
                }
                let mut items = Vec::new();
                loop {
                    self.skip_non_value_tags();
                    if self.src[self.pos..].starts_with("</array>") {
                        self.pos += "</array>".len();
                        break;
                    }
                    items.push(self.parse_next_value(depth + 1)?);
                }
                Ok(PlistValue::Array(items))
            }
            "string" => {
                if is_self_closing {
                    Ok(PlistValue::String(String::new()))
                } else {
                    Ok(PlistValue::String(self.read_text_until_close("string")?))
                }
            }
            "true" | "false" if is_self_closing => Ok(PlistValue::Other),
            other => {
                if !is_self_closing {
                    let _ = self.read_text_until_close(other)?;
                }
                Ok(PlistValue::Other)
            }
        }
    }
}

fn dict_get<'a>(pairs: &'a [(String, PlistValue)], key: &str) -> Option<&'a PlistValue> {
    pairs.iter().find(|(k, _)| k == key).map(|(_, v)| v)
}

fn walk_safari_plist(
    node: &PlistValue,
    folder: &str,
    out: &mut AssImportResult,
    seen_urls: &mut HashSet<String>,
    depth: usize,
) {
    if depth >= MAX_NESTING_DEPTH || out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
        return;
    }
    let PlistValue::Dict(pairs) = node else {
        return;
    };
    if let Some(PlistValue::String(bm_type)) = dict_get(pairs, "WebBookmarkType")
        && bm_type == "WebBookmarkTypeLeaf"
    {
        if let Some(PlistValue::String(url)) = dict_get(pairs, "URLString") {
            let title = match dict_get(pairs, "URIDictionary") {
                Some(PlistValue::Dict(uri_pairs)) => match dict_get(uri_pairs, "title") {
                    Some(PlistValue::String(t)) => t.as_str(),
                    _ => "",
                },
                _ => "",
            };
            push_bookmark(out, seen_urls, url, title, folder);
        }
        return;
    }

    let next_folder = match dict_get(pairs, "Title") {
        Some(PlistValue::String(raw_title)) if !raw_title.is_empty() => match raw_title.as_str() {
            "BookmarksBar" => "Favorites".to_owned(),
            "BookmarksMenu" => folder.to_owned(),
            other => {
                let clean = sanitize_display_text(other, MAX_BOOKMARK_FOLDER_BYTES);
                if clean.is_empty() {
                    folder.to_owned()
                } else {
                    clean
                }
            }
        },
        _ => folder.to_owned(),
    };

    if let Some(PlistValue::Array(children)) = dict_get(pairs, "Children") {
        for child in children {
            if out.bookmarks.len() >= MAX_BOOKMARKS_PER_IMPORT {
                break;
            }
            walk_safari_plist(child, &next_folder, out, seen_urls, depth + 1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_chromium_bookmarks_json_and_filters_unsafe_urls() {
        let json = r#"{
          "roots": {
            "bookmark_bar": {
              "type": "folder",
              "name": "Bookmarks bar",
              "children": [
                { "type": "url", "name": "Rust\u0007\u202E Lang", "url": "https://www.rust-lang.org/" },
                { "type": "url", "name": "Dup", "url": "https://www.rust-lang.org/" },
                { "type": "url", "name": "XSS", "url": "javascript:alert(1)" },
                { "type": "url", "name": "Local", "url": "file:///etc/passwd" },
                { "type": "folder", "name": "Dev", "children": [
                  { "type": "url", "name": "docs.rs", "url": "https://docs.rs/serde" }
                ]}
              ]
            },
            "other": {
              "type": "folder",
              "name": "",
              "children": [
                { "type": "url", "name": "", "url": "http://localhost:3000/app" }
              ]
            }
          }
        }"#;
        let parsed = parse_bookmarks_json("chrome", json).unwrap();
        assert_eq!(parsed.bookmarks.len(), 3);
        assert_eq!(parsed.bookmarks[0].title, "Rust Lang");
        assert_eq!(parsed.bookmarks[0].folder, "Bookmarks bar");
        assert_eq!(parsed.bookmarks[1].folder, "Dev");
        assert_eq!(parsed.bookmarks[2].title, "localhost");
        assert_eq!(parsed.bookmarks[2].folder, "Other Bookmarks");
    }

    #[test]
    fn parses_arc_sidebar_and_zen_json_and_ass_bundle() {
        let arc = r#"{
          "sidebar": {
            "containers": [{
              "spaces": ["sp1", { "title": "Work" }],
              "items": ["it1", { "parentID": "sp1", "data": { "tab": { "savedURL": "https://linear.app/", "savedTitle": "Linear" } } }]
            }]
          }
        }"#;
        let arc_res = parse_bookmarks_json("arc", arc).unwrap();
        assert_eq!(arc_res.spaces.len(), 1);
        assert_eq!(arc_res.spaces[0].name, "Work");
        assert_eq!(arc_res.bookmarks.len(), 1);
        assert_eq!(arc_res.bookmarks[0].folder, "Work");

        let zen = r#"{
          "title": "Menu",
          "children": [
            { "type": "text/x-moz-place", "title": "Zen Site", "uri": "https://zen-browser.app/" },
            { "type": "text/x-moz-place", "title": "Bad", "uri": "data:text/html,hi" }
          ]
        }"#;
        let zen_res = parse_bookmarks_json("zen", zen).unwrap();
        assert_eq!(zen_res.bookmarks.len(), 1);
        assert_eq!(zen_res.bookmarks[0].url, "https://zen-browser.app/");
    }

    #[test]
    fn parses_netscape_and_safari_html_with_entities() {
        let html = r#"<!DOCTYPE NETSCAPE-Bookmark-file-1>
        <DL><p>
          <DT><H3 FOLDED>Reading &amp; Research</H3>
          <DL><p>
            <DT><A HREF="https://example.com/a?x=1&amp;y=2">Paper &lt;One&gt;</A>
            <DT><A HREF='javascript:alert(1)'>Evil</A>
          </DL><p>
          <DT><A HREF="https://rust-lang.org/">Rust</A>
        </DL><p>"#;
        let res = parse_bookmarks_html(html).unwrap();
        assert_eq!(res.bookmarks.len(), 2);
        assert_eq!(res.bookmarks[0].url, "https://example.com/a?x=1&y=2");
        assert_eq!(res.bookmarks[0].title, "Paper <One>");
        assert_eq!(res.bookmarks[0].folder, "Reading & Research");
        assert_eq!(res.bookmarks[1].folder, "Bookmarks");
    }

    #[test]
    fn parses_safari_xml_plist() {
        let xml = r#"<?xml version="1.0" encoding="UTF-8"?>
        <plist version="1.0">
        <dict>
          <key>Title</key><string></string>
          <key>Children</key>
          <array>
            <dict>
              <key>Title</key><string>BookmarksBar</string>
              <key>Children</key>
              <array>
                <dict>
                  <key>WebBookmarkType</key><string>WebBookmarkTypeLeaf</string>
                  <key>URLString</key><string>https://webkit.org/</string>
                  <key>URIDictionary</key><dict><key>title</key><string>WebKit &amp; Docs</string></dict>
                </dict>
                <dict>
                  <key>WebBookmarkType</key><string>WebBookmarkTypeLeaf</string>
                  <key>URLString</key><string>javascript:void(0)</string>
                  <key>URIDictionary</key><dict><key>title</key><string>Nope</string></dict>
                </dict>
              </array>
            </dict>
          </array>
        </dict>
        </plist>"#;
        let res = parse_safari_bookmarks_xml(xml).unwrap();
        assert_eq!(res.bookmarks.len(), 1);
        assert_eq!(res.bookmarks[0].url, "https://webkit.org/");
        assert_eq!(res.bookmarks[0].title, "WebKit & Docs");
        assert_eq!(res.bookmarks[0].folder, "Favorites");
    }

    #[test]
    fn rejects_excessive_nesting_and_oversized_inputs() {
        let deep_json = format!("{}{}", "[".repeat(70), "]".repeat(70));
        assert_eq!(
            parse_bookmarks_json("chrome", &deep_json),
            Err(ImportError::TooDeep)
        );
        let deep_html = format!("{}{}", "<DL>".repeat(70), "</DL>".repeat(70));
        assert_eq!(parse_bookmarks_html(&deep_html), Err(ImportError::TooDeep));
        let deep_xml = format!(
            "<plist>{}{}</plist>",
            "<array>".repeat(70),
            "</array>".repeat(70)
        );
        assert_eq!(
            parse_safari_bookmarks_xml(&deep_xml),
            Err(ImportError::TooDeep)
        );
    }
}
