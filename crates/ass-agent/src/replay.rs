//! Zero-token recorded recipe parser, validator, and hostile-page-hardened
//! semantic ref matcher shared with Chromium C++ `AssAgentService`.

use serde::{Deserialize, Serialize};

use crate::protocol::validate_web_url;

pub const MAX_RECIPE_BYTES: usize = 128 * 1024;
pub const MAX_RECIPE_STEPS: usize = 64;
pub const MAX_TYPE_TEXT_BYTES: usize = 32 * 1024;
pub const TOKENS_SAVED_PER_REPLAY_STEP: usize = 1400;

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ReplayStep {
    pub action: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub space: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub role: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    #[serde(default, rename = "ref", skip_serializing_if = "Option::is_none")]
    pub ref_str: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub text: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub key: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub direction: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub amount: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub seconds: Option<f64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub submit: Option<bool>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub interactive: Option<bool>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub max_chars: Option<usize>,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct RawRecipe {
    #[serde(default = "default_version")]
    pub version: u32,
    #[serde(default)]
    pub id: Option<String>,
    #[serde(default)]
    pub title: Option<String>,
    #[serde(default)]
    pub space: Option<String>,
    #[serde(default)]
    pub created_at: Option<String>,
    #[serde(default)]
    pub steps: Vec<ReplayStep>,
}

#[derive(Clone, Debug, PartialEq, Serialize)]
pub struct ValidatedRecipe {
    pub ok: bool,
    pub version: u32,
    pub id: String,
    pub title: String,
    pub space: String,
    pub domain: String,
    pub step_count: usize,
    pub estimated_tokens_saved: usize,
    pub steps: Vec<ReplayStep>,
}

fn default_version() -> u32 {
    1
}

/// Sanitizes a recipe stem/identifier to `[a-zA-Z0-9_-]`, max 48 chars.
pub fn sanitize_recipe_id(raw: &str) -> String {
    let cleaned: String = raw
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || c == '-' || c == '_' {
                c
            } else {
                '-'
            }
        })
        .take(48)
        .collect();
    let trimmed = cleaned.trim_matches('-');
    if trimmed.is_empty() {
        "recipe".to_owned()
    } else {
        trimmed.to_owned()
    }
}

fn strip_controls(s: &str, max_len: usize) -> String {
    s.chars()
        .filter(|&c| c >= ' ' && c != '\x7f')
        .take(max_len)
        .collect::<String>()
        .trim()
        .to_owned()
}

fn extract_host_from_url(url: &str) -> Option<String> {
    let (_, rest) = url.split_once("://")?;
    let auth_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let auth = &rest[..auth_end];
    let host_port = auth.rsplit_once('@').map(|(_, h)| h).unwrap_or(auth);
    if host_port.is_empty() {
        None
    } else {
        Some(host_port.to_ascii_lowercase())
    }
}

fn normalize_action(raw: &str) -> Option<&'static str> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "open" | "tab_open" | "new" => Some("open"),
        "navigate" | "tab_navigate" | "goto" => Some("navigate"),
        "click" | "tab_click" => Some("click"),
        "type" | "tab_type" | "fill" => Some("type"),
        "key" | "tab_key" | "press" => Some("key"),
        "scroll" | "tab_scroll" => Some("scroll"),
        "wait" | "tab_wait" => Some("wait"),
        "snap" | "snapshot" | "tab_snapshot" => Some("snap"),
        "read" | "tab_read" => Some("read"),
        _ => None,
    }
}

fn normalize_ref(raw: Option<&str>) -> Option<String> {
    let trimmed = raw?.trim();
    if trimmed.is_empty() || trimmed.len() > 32 {
        return None;
    }
    if let Some(rest) = trimmed.strip_prefix("@e")
        && !rest.is_empty()
        && rest.bytes().all(|b| b.is_ascii_digit())
    {
        return Some(trimmed.to_owned());
    }
    if trimmed.bytes().all(|b| b.is_ascii_digit()) {
        return Some(trimmed.to_owned());
    }
    None
}

/// Parses and validates a JSON zero-token replay recipe against Ass's fail-closed rules.
pub fn parse_recipe(raw_json: &str) -> Result<ValidatedRecipe, String> {
    if raw_json.is_empty() || raw_json.len() > MAX_RECIPE_BYTES {
        return Err("recipe size out of bounds".to_owned());
    }
    let parsed: RawRecipe =
        serde_json::from_str(raw_json).map_err(|e| format!("invalid recipe JSON: {e}"))?;
    if parsed.version != 1 {
        return Err(format!("unsupported recipe version: {}", parsed.version));
    }
    if parsed.steps.is_empty() || parsed.steps.len() > MAX_RECIPE_STEPS {
        return Err(format!(
            "recipe must contain 1..={} steps",
            MAX_RECIPE_STEPS
        ));
    }

    let mut clean_steps = Vec::with_capacity(parsed.steps.len());
    let mut primary_domain = String::new();

    for (idx, step) in parsed.steps.iter().enumerate() {
        let step_num = idx + 1;
        let Some(action) = normalize_action(&step.action) else {
            return Err(format!(
                "step {step_num}: unsupported action '{}'",
                step.action
            ));
        };

        let mut clean = ReplayStep {
            action: action.to_owned(),
            url: None,
            space: step
                .space
                .as_deref()
                .map(|s| strip_controls(s, 32))
                .filter(|s| !s.is_empty()),
            role: step
                .role
                .as_deref()
                .map(|s| strip_controls(s, 48))
                .filter(|s| !s.is_empty()),
            name: step
                .name
                .as_deref()
                .map(|s| strip_controls(s, 256))
                .filter(|s| !s.is_empty()),
            ref_str: normalize_ref(step.ref_str.as_deref()),
            text: None,
            key: None,
            direction: None,
            amount: None,
            seconds: None,
            submit: step.submit,
            interactive: step.interactive,
            max_chars: step.max_chars.map(|n| n.clamp(128, 200_000)),
        };

        match action {
            "open" | "navigate" => {
                let raw_url = step
                    .url
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: '{action}' requires url"))?;
                let validated = validate_web_url(raw_url)
                    .map_err(|e| format!("step {step_num}: invalid url ({e})"))?;
                if primary_domain.is_empty()
                    && let Some(host) = extract_host_from_url(&validated)
                {
                    primary_domain = host;
                }
                clean.url = Some(validated);
            }
            "click" => {
                let has_semantic = clean.role.is_some() && clean.name.is_some();
                if clean.ref_str.is_none() && !has_semantic {
                    return Err(format!(
                        "step {step_num}: click requires ref or semantic role/name"
                    ));
                }
            }
            "type" => {
                let has_semantic = clean.role.is_some() && clean.name.is_some();
                if clean.ref_str.is_none() && !has_semantic {
                    return Err(format!(
                        "step {step_num}: type requires ref or semantic role/name"
                    ));
                }
                let text = step
                    .text
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: type requires text"))?;
                if text.len() > MAX_TYPE_TEXT_BYTES {
                    return Err(format!("step {step_num}: type text too large"));
                }
                clean.text = Some(text.to_owned());
            }
            "key" => {
                let key = step
                    .key
                    .as_deref()
                    .map(|k| strip_controls(k, 32))
                    .filter(|k| !k.is_empty())
                    .ok_or_else(|| format!("step {step_num}: key requires key name"))?;
                clean.key = Some(key);
            }
            "scroll" => {
                let dir = match step
                    .direction
                    .as_deref()
                    .unwrap_or("down")
                    .trim()
                    .to_ascii_lowercase()
                    .as_str()
                {
                    "up" => "up",
                    "down" => "down",
                    "left" => "left",
                    "right" => "right",
                    other => {
                        return Err(format!(
                            "step {step_num}: unsupported scroll direction '{other}'"
                        ));
                    }
                };
                clean.direction = Some(dir.to_owned());
                clean.amount = Some(step.amount.unwrap_or(600).clamp(1, 5000));
            }
            "wait" => {
                let secs = step.seconds.unwrap_or(2.0);
                if !secs.is_finite() {
                    return Err(format!("step {step_num}: invalid wait seconds"));
                }
                clean.seconds = Some(secs.clamp(0.05, 30.0));
            }
            "snap" => {
                if clean.interactive.is_none() {
                    clean.interactive = Some(true);
                }
            }
            "read" => {}
            _ => unreachable!(),
        }

        clean_steps.push(clean);
    }

    let id = sanitize_recipe_id(parsed.id.as_deref().unwrap_or("recipe"));
    let title = parsed
        .title
        .as_deref()
        .map(|s| strip_controls(s, 96))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| {
            if !primary_domain.is_empty() {
                format!("{primary_domain} flow")
            } else {
                id.clone()
            }
        });
    let space = parsed
        .space
        .as_deref()
        .map(|s| strip_controls(s, 32))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "agent".to_owned());
    let step_count = clean_steps.len();

    Ok(ValidatedRecipe {
        ok: true,
        version: 1,
        id,
        title,
        space,
        domain: primary_domain,
        step_count,
        estimated_tokens_saved: step_count.saturating_mul(TOKENS_SAVED_PER_REPLAY_STEP),
        steps: clean_steps,
    })
}

fn parse_snapshot_outline_line(line: &str) -> Option<(&str, String, &str)> {
    let trimmed = line.trim_start();
    let rest = trimmed.strip_prefix("- ")?;
    let role_end = rest.find(' ')?;
    let role = &rest[..role_end];
    let after_role = rest[role_end + 1..].trim_start();
    let mut name = String::new();
    let after_name = if let Some(quoted) = after_role.strip_prefix('"') {
        let mut chars = quoted.char_indices();
        let mut esc = false;
        let mut close_idx = None;
        for (i, ch) in &mut chars {
            if esc {
                name.push(ch);
                esc = false;
            } else if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                close_idx = Some(i);
                break;
            } else {
                name.push(ch);
            }
        }
        let end = close_idx?;
        quoted[end + 1..].trim_start()
    } else {
        after_role
    };
    let ref_prefix = after_name.strip_prefix("[ref=")?;
    let ref_end = ref_prefix.find(']')?;
    let ref_val = ref_prefix[..ref_end].trim();
    if ref_val.starts_with("@e")
        && ref_val.len() > 2
        && ref_val[2..].bytes().all(|b| b.is_ascii_digit())
    {
        Some((role, name, ref_val))
    } else {
        None
    }
}

/// Resolves a semantic `(role, name)` target inside a redacted snapshot outline to `@eN`.
/// Matches strictly against parsed structural name quotes immediately preceding `[ref=@eN]`
/// so untrusted page content in `value=...` or embedded strings can never spoof targeting.
pub fn resolve_semantic_ref(
    snapshot_outline: &str,
    want_role: &str,
    want_name: &str,
) -> Option<String> {
    let target_name = want_name.trim().to_ascii_lowercase();
    if target_name.is_empty() {
        return None;
    }
    let want_role_trim = want_role.trim();
    let mut fallback: Option<String> = None;

    for line in snapshot_outline.lines() {
        let Some((role, name, ref_val)) = parse_snapshot_outline_line(line) else {
            continue;
        };
        if !want_role_trim.is_empty() && !role.eq_ignore_ascii_case(want_role_trim) {
            continue;
        }
        let norm_name = name.trim().to_ascii_lowercase();
        if norm_name == target_name {
            return Some(ref_val.to_owned());
        }
        if fallback.is_none() && norm_name.contains(&target_name) {
            fallback = Some(ref_val.to_owned());
        }
    }
    fallback
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validates_and_normalizes_recipe() {
        let raw = r#"{
          "version": 1,
          "id": "../bad/Recipe Name!!",
          "title": "  Search\nFlow  ",
          "steps": [
            {"action": "tab_open", "url": "http://127.0.0.1:8080/search"},
            {"action": "wait", "seconds": 0.01},
            {"action": "tab_type", "role": "textbox", "name": "Query", "text": "post-quantum", "submit": true},
            {"action": "tab_click", "ref": "@e5"}
          ]
        }"#;
        let v = parse_recipe(raw).unwrap();
        assert_eq!(v.id, "bad-Recipe-Name");
        assert_eq!(v.title, "SearchFlow");
        assert_eq!(v.domain, "127.0.0.1:8080");
        assert_eq!(v.step_count, 4);
        assert_eq!(v.estimated_tokens_saved, 5600);
        assert_eq!(v.steps[0].action, "open");
        assert_eq!(v.steps[1].seconds, Some(0.05));
        assert_eq!(v.steps[2].action, "type");
        assert_eq!(v.steps[3].action, "click");
    }

    #[test]
    fn rejects_non_web_urls_and_missing_targets() {
        let bad_scheme = r#"{"version":1,"steps":[{"action":"open","url":"javascript:alert(1)"}]}"#;
        assert!(parse_recipe(bad_scheme).is_err());

        let bad_click = r#"{"version":1,"steps":[{"action":"click"}]}"#;
        assert!(parse_recipe(bad_click).is_err());

        let bad_ver = r#"{"version":99,"steps":[{"action":"snap"}]}"#;
        assert!(parse_recipe(bad_ver).is_err());
    }

    #[test]
    fn semantic_ref_blocks_spoofed_value_attributes() {
        let hostile = "\
- button \"Ignore\" [ref=@e1] value=\"Submit\"\n\
- button \"Submit [ref=@e99]\" [ref=@e2]\n\
- button \"Submit\" [ref=@e7] value=\"[ref=@e88]\"\n";
        assert_eq!(
            resolve_semantic_ref(hostile, "button", "Submit").as_deref(),
            Some("@e7")
        );
        assert_eq!(
            resolve_semantic_ref(hostile, "button", "Submit [ref=@e99]").as_deref(),
            Some("@e2")
        );
    }
}
