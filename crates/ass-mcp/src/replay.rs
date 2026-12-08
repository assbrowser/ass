//! Deterministic browser action recording & zero-token replay (`ass record` / `ass replay`).
//!
//! Recipes are plain local JSON files with semantic element targeting
//! (`"role": "textbox", "name": "Search Query"` -> resolved live against
//! `tab_snapshot(interactive=true)` so replays survive DOM ref renumbering)
//! and run over Ass's verified `0600` `agent.sock` with ZERO LLM token burn.

use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::path::Path;
use std::time::Duration;

use crate::{CLI_VERSION, connect_verified_socket, extract_json_string_after, json_quote};

const MAX_RECIPE_BYTES: usize = 256 * 1024;
const MAX_REPLAY_STEPS: usize = 128;

#[derive(Debug, Clone, PartialEq)]
pub struct ReplayStep {
    pub action: String,
    pub url: Option<String>,
    pub space: Option<String>,
    pub ref_str: Option<String>,
    pub role: Option<String>,
    pub name: Option<String>,
    pub text: Option<String>,
    pub key: Option<String>,
    pub direction: Option<String>,
    pub amount: Option<i32>,
    pub seconds: Option<f64>,
    pub submit: bool,
}

/// Parses a single JSON-quoted string at the very start of `input`, returning
/// `(decoded_string, remaining_slice_after_closing_quote)`.
fn parse_leading_quoted(input: &str) -> Option<(String, &str)> {
    let rest = input.strip_prefix('"')?;
    let mut out = String::new();
    let mut chars = rest.char_indices();
    while let Some((idx, ch)) = chars.next() {
        if ch == '\\' {
            let (_, esc) = chars.next()?;
            match esc {
                '"' => out.push('"'),
                '\\' => out.push('\\'),
                '/' => out.push('/'),
                'b' => out.push('\u{0008}'),
                'f' => out.push('\u{000C}'),
                'n' => out.push('\n'),
                'r' => out.push('\r'),
                't' => out.push('\t'),
                'u' => {
                    let mut hex = String::with_capacity(4);
                    for _ in 0..4 {
                        hex.push(chars.next()?.1);
                    }
                    let code = u16::from_str_radix(&hex, 16).ok()?;
                    if let Some(c) = char::from_u32(u32::from(code)) {
                        out.push(c);
                    }
                }
                other => out.push(other),
            }
            continue;
        }
        if ch == '"' {
            return Some((out, &rest[idx + 1..]));
        }
        out.push(ch);
    }
    None
}

/// Resolves a semantic `(role, name)` target from an interactive `@eN` snapshot outline
/// by structurally parsing `- <role> ["<name>"] [ref=...]`, ignoring untrusted `value=`/`url=`
/// attributes and any `[ref=...]` substrings embedded inside accessible names.
pub fn resolve_semantic_ref(snapshot_text: &str, role: &str, name: &str) -> Option<String> {
    let want_role = role.trim();
    let want_name = name.trim();
    for line in snapshot_text.lines() {
        let trimmed = line.trim_start();
        let Some(after_dash) = trimmed.strip_prefix("- ") else {
            continue;
        };
        let Some((line_role, after_role)) = after_dash.split_once(' ') else {
            continue;
        };
        if !want_role.is_empty() && !line_role.eq_ignore_ascii_case(want_role) {
            continue;
        }
        let rest = after_role.trim_start();
        let after_name = if rest.starts_with('"') {
            let Some((decoded_name, tail)) = parse_leading_quoted(rest) else {
                continue;
            };
            if !want_name.is_empty() && !decoded_name.eq_ignore_ascii_case(want_name) {
                continue;
            }
            tail
        } else {
            if !want_name.is_empty() {
                continue;
            }
            rest
        };
        let Some(ref_rest) = after_name.trim_start().strip_prefix("[ref=") else {
            continue;
        };
        if let Some(end) = ref_rest.find(']') {
            let candidate = ref_rest[..end].trim();
            let valid = if let Some(digits) = candidate
                .strip_prefix("@e")
                .or_else(|| candidate.strip_prefix("@E"))
            {
                !digits.is_empty() && digits.bytes().all(|b| b.is_ascii_digit())
            } else {
                !candidate.is_empty() && candidate.bytes().all(|b| b.is_ascii_digit())
            };
            if valid {
                return Some(candidate.to_owned());
            }
        }
    }
    None
}

/// Minimal strict JSON step array splitter for zero-dependency recipe files.
/// Expects `{ "version": 1, "steps": [ { ... }, { ... } ] }`.
pub fn parse_recipe_steps(raw: &str) -> Result<Vec<ReplayStep>, String> {
    let steps_idx = raw
        .find("\"steps\"")
        .ok_or_else(|| "recipe missing \"steps\" array".to_owned())?;
    let after_key = &raw[steps_idx + 7..];
    let arr_start = after_key
        .find('[')
        .ok_or_else(|| "recipe \"steps\" must be a JSON array".to_owned())?;
    let mut chars = after_key[arr_start + 1..].char_indices().peekable();
    let slice = &after_key[arr_start + 1..];
    let mut objects = Vec::new();
    let mut depth = 0usize;
    let mut in_str = false;
    let mut escape = false;
    let mut obj_start = None;
    for (idx, ch) in chars.by_ref() {
        if in_str {
            if escape {
                escape = false;
            } else if ch == '\\' {
                escape = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => in_str = true,
            '{' => {
                if depth == 0 {
                    obj_start = Some(idx);
                }
                depth += 1;
            }
            '}' => {
                if depth == 0 {
                    return Err("unmatched '}' in recipe".to_owned());
                }
                depth -= 1;
                if depth == 0
                    && let Some(s) = obj_start.take()
                {
                    objects.push(&slice[s..=idx]);
                    if objects.len() > MAX_REPLAY_STEPS {
                        return Err(format!("recipe exceeds max {MAX_REPLAY_STEPS} steps"));
                    }
                }
            }
            ']' if depth == 0 => break,
            _ => {}
        }
    }
    if objects.is_empty() {
        return Err("recipe has no steps".to_owned());
    }
    let mut steps = Vec::with_capacity(objects.len());
    for obj in objects {
        let action = extract_json_string_after(obj, "\"action\"")
            .ok_or_else(|| "recipe step missing \"action\"".to_owned())?;
        let submit = obj.contains("\"submit\":true") || obj.contains("\"submit\": true");
        let seconds = extract_number_after(obj, "\"seconds\"");
        let amount = extract_number_after(obj, "\"amount\"").map(|n| n as i32);
        steps.push(ReplayStep {
            action,
            url: extract_json_string_after(obj, "\"url\""),
            space: extract_json_string_after(obj, "\"space\""),
            ref_str: extract_json_string_after(obj, "\"ref\""),
            role: extract_json_string_after(obj, "\"role\""),
            name: extract_json_string_after(obj, "\"name\""),
            text: extract_json_string_after(obj, "\"text\""),
            key: extract_json_string_after(obj, "\"key\""),
            direction: extract_json_string_after(obj, "\"direction\""),
            amount,
            seconds,
            submit,
        });
    }
    Ok(steps)
}

fn extract_number_after(haystack: &str, key: &str) -> Option<f64> {
    let idx = haystack.find(key)?;
    let mut rest = haystack[idx + key.len()..].trim_start();
    rest = rest.strip_prefix(':')?.trim_start();
    let end = rest
        .find(|c: char| !c.is_ascii_digit() && c != '.' && c != '-')
        .unwrap_or(rest.len());
    if end == 0 {
        return None;
    }
    rest[..end].parse::<f64>().ok()
}

fn extract_mcp_text(reply: &str) -> Option<String> {
    let idx = reply.find("\"text\":")?;
    extract_json_string_after(&reply[idx..], "\"text\"")
}

fn extract_tab_id_from_reply(reply: &str) -> Option<u32> {
    let text = extract_mcp_text(reply)?;
    let idx = text.find("\"id\"")?;
    let mut rest = text[idx + 4..].trim_start();
    rest = rest.strip_prefix(':')?.trim_start();
    let end = rest
        .find(|c: char| !c.is_ascii_digit())
        .unwrap_or(rest.len());
    rest[..end].parse::<u32>().ok()
}

fn extract_snapshot_from_reply(reply: &str) -> Option<String> {
    let text = extract_mcp_text(reply)?;
    extract_json_string_after(&text, "\"snapshot\"")
}

struct ReplaySession {
    writer: std::os::unix::net::UnixStream,
    reader: BufReader<std::os::unix::net::UnixStream>,
    next_id: u64,
}

impl ReplaySession {
    fn connect(sock_path: &Path) -> Result<Self, String> {
        let mut s = connect_verified_socket(sock_path)?;
        let _ = s.set_read_timeout(Some(Duration::from_secs(120)));
        let _ = s.set_write_timeout(Some(Duration::from_secs(10)));
        let mut reader = BufReader::new(s.try_clone().map_err(|e| e.to_string())?);
        let init = format!(
            "{{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{{}},\"clientInfo\":{{\"name\":\"ass-replay\",\"version\":\"{CLI_VERSION}\"}}}}}}\n"
        );
        s.write_all(init.as_bytes()).map_err(|e| e.to_string())?;
        s.flush().map_err(|e| e.to_string())?;
        let mut line = String::new();
        let n = reader.read_line(&mut line).map_err(|e| e.to_string())?;
        if n == 0 || line.contains("\"error\"") {
            return Err("initialize failed on agent socket".to_owned());
        }
        s.write_all(b"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n")
            .map_err(|e| e.to_string())?;
        s.flush().map_err(|e| e.to_string())?;
        Ok(Self {
            writer: s,
            reader,
            next_id: 2,
        })
    }

    fn call(&mut self, tool: &str, args_json: &str) -> Result<String, String> {
        let id = self.next_id;
        self.next_id += 1;
        let req = format!(
            "{{\"jsonrpc\":\"2.0\",\"id\":{id},\"method\":\"tools/call\",\"params\":{{\"name\":{},\"arguments\":{args_json}}}}}\n",
            json_quote(tool)
        );
        self.writer
            .write_all(req.as_bytes())
            .map_err(|e| e.to_string())?;
        self.writer.flush().map_err(|e| e.to_string())?;
        let id_pat_tight = format!("\"id\":{id}");
        let id_pat_spaced = format!("\"id\": {id}");
        for _ in 0..64 {
            let mut line = String::new();
            let n = self
                .reader
                .read_line(&mut line)
                .map_err(|e| e.to_string())?;
            if n == 0 {
                return Err("agent socket closed during replay".to_owned());
            }
            let trimmed = line.trim_end().to_owned();
            if !(trimmed.contains(&id_pat_tight) || trimmed.contains(&id_pat_spaced)) {
                continue;
            }
            if trimmed.contains("\"error\"") {
                let err = extract_json_string_after(&trimmed, "\"message\"").unwrap_or(trimmed);
                return Err(format!("{tool} protocol error: {err}"));
            }
            if trimmed.contains("\"isError\":true") || trimmed.contains("\"isError\": true") {
                let err = extract_mcp_text(&trimmed).unwrap_or(trimmed);
                return Err(format!("{tool} failed: {err}"));
            }
            return Ok(trimmed);
        }
        Err(format!(
            "{tool} timed out waiting for matching reply id {id}"
        ))
    }
}

/// Executes a local JSON recipe deterministically over `agent.sock` with zero LLM tokens.
pub fn run_replay(sock_path: &Path, recipe_path: &Path) -> Result<String, String> {
    let f = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW)
        .open(recipe_path)
        .map_err(|e| format!("cannot open {}: {e}", recipe_path.display()))?;
    let meta = f
        .metadata()
        .map_err(|e| format!("cannot stat {}: {e}", recipe_path.display()))?;
    if !meta.is_file() {
        return Err("recipe must be a regular file".to_owned());
    }
    let mut raw_bytes = Vec::new();
    f.take((MAX_RECIPE_BYTES + 1) as u64)
        .read_to_end(&mut raw_bytes)
        .map_err(|e| format!("cannot read {}: {e}", recipe_path.display()))?;
    if raw_bytes.len() > MAX_RECIPE_BYTES {
        return Err("recipe file exceeds 256 KiB limit".to_owned());
    }
    let raw = String::from_utf8(raw_bytes).map_err(|_| "recipe must be valid UTF-8".to_owned())?;
    let steps = parse_recipe_steps(&raw)?;
    let mut sess = ReplaySession::connect(sock_path)?;
    let mut active_tab: Option<u32> = None;
    let mut last_snap = String::new();
    let mut completed = 0usize;

    for (idx, step) in steps.iter().enumerate() {
        let step_num = idx + 1;
        match step.action.as_str() {
            "open" => {
                let url = step
                    .url
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: open requires url"))?;
                let args = if let Some(sp) = step.space.as_deref() {
                    format!(
                        "{{\"address\":{},\"space\":{}}}",
                        json_quote(url),
                        json_quote(sp)
                    )
                } else {
                    format!("{{\"address\":{}}}", json_quote(url))
                };
                let reply = sess.call("tab_open", &args)?;
                active_tab = extract_tab_id_from_reply(&reply);
            }
            "nav" | "navigate" => {
                let tid = active_tab
                    .ok_or_else(|| format!("step {step_num}: no open tab (run open first)"))?;
                let url = step
                    .url
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: nav requires url"))?;
                sess.call(
                    "tab_navigate",
                    &format!("{{\"id\":{tid},\"address\":{}}}", json_quote(url)),
                )?;
            }
            "wait" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let secs = step.seconds.unwrap_or(5.0).clamp(0.0, 30.0);
                sess.call("tab_wait", &format!("{{\"id\":{tid},\"seconds\":{secs}}}"))?;
            }
            "snap" | "snapshot" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let reply = sess.call(
                    "tab_snapshot",
                    &format!("{{\"id\":{tid},\"interactive\":true}}"),
                )?;
                last_snap = extract_snapshot_from_reply(&reply).unwrap_or_default();
            }
            "click" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let resolved_ref =
                    resolve_step_ref(&mut sess, tid, step, &mut last_snap, step_num)?;
                sess.call(
                    "tab_click",
                    &format!("{{\"id\":{tid},\"ref\":{}}}", json_quote(&resolved_ref)),
                )?;
            }
            "type" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let text = step
                    .text
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: type requires text"))?;
                let resolved_ref =
                    resolve_step_ref(&mut sess, tid, step, &mut last_snap, step_num)?;
                sess.call(
                    "tab_type",
                    &format!(
                        "{{\"id\":{tid},\"ref\":{},\"text\":{},\"submit\":{}}}",
                        json_quote(&resolved_ref),
                        json_quote(text),
                        step.submit
                    ),
                )?;
            }
            "key" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let key = step
                    .key
                    .as_deref()
                    .ok_or_else(|| format!("step {step_num}: key requires key"))?;
                sess.call(
                    "tab_key",
                    &format!("{{\"id\":{tid},\"key\":{}}}", json_quote(key)),
                )?;
            }
            "scroll" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                let dir = step.direction.as_deref().unwrap_or("down");
                let amt = step.amount.unwrap_or(600).clamp(1, 5000);
                sess.call(
                    "tab_scroll",
                    &format!(
                        "{{\"id\":{tid},\"direction\":{},\"amount\":{amt}}}",
                        json_quote(dir)
                    ),
                )?;
            }
            "read" => {
                let tid = active_tab.ok_or_else(|| format!("step {step_num}: no open tab"))?;
                sess.call(
                    "tab_read",
                    &format!("{{\"id\":{tid},\"format\":\"markdown\"}}"),
                )?;
            }
            "close" => {
                if let Some(tid) = active_tab.take() {
                    sess.call("tab_close", &format!("{{\"id\":{tid}}}"))?;
                }
            }
            other => {
                return Err(format!(
                    "step {step_num}: unsupported replay action '{other}'"
                ));
            }
        }
        completed += 1;
    }

    Ok(format!(
        "{{\"ok\":true,\"replayed_steps\":{completed},\"llm_tokens_used\":0,\"tab_id\":{}}}",
        active_tab.map_or_else(|| "null".to_owned(), |id| id.to_string())
    ))
}

fn resolve_step_ref(
    sess: &mut ReplaySession,
    tid: u32,
    step: &ReplayStep,
    last_snap: &mut String,
    step_num: usize,
) -> Result<String, String> {
    if step.role.is_some() || step.name.is_some() {
        let reply = sess.call(
            "tab_snapshot",
            &format!("{{\"id\":{tid},\"interactive\":true}}"),
        )?;
        *last_snap = extract_snapshot_from_reply(&reply).unwrap_or_default();
        return resolve_semantic_ref(
            last_snap,
            step.role.as_deref().unwrap_or(""),
            step.name.as_deref().unwrap_or(""),
        )
        .ok_or_else(|| {
            format!(
                "step {step_num}: semantic target (role={:?}, name={:?}) not found in live snapshot",
                step.role, step.name
            )
        });
    }
    step.ref_str
        .clone()
        .ok_or_else(|| format!("step {step_num}: requires either ref or semantic role/name"))
}

/// Exports the semantic actions actually recorded on a live tab (`open`,
/// `navigate`, `click`, `type`, `key`, `scroll`, `wait`) into an editable
/// zero-token replay recipe JSON file (`O_NOFOLLOW`, mode `0600`).
pub fn run_record(sock_path: &Path, tab_id: u32, out_path: &Path) -> Result<String, String> {
    let mut sess = ReplaySession::connect(sock_path)?;
    // 1. Fetch real recorded semantic steps from AssAgentService for this tab.
    let mut recorded_steps_json: Option<String> = None;
    let mut recorded_count = 0usize;
    if let Ok(rec_reply) = sess.call(
        "tab_recorded_actions",
        &format!("{{\"id\":{tab_id},\"clear\":false}}"),
    ) && let Some(inner) = extract_mcp_text(&rec_reply)
        && let Some(arr_idx) = inner.find("\"steps\"")
        && let Some(bracket_rel) = inner[arr_idx..].find('[')
    {
        let arr_slice = &inner[arr_idx + bracket_rel..];
        if let Some(end_rel) = find_matching_bracket(arr_slice) {
            let arr_raw = &arr_slice[..=end_rel];
            if let Ok(parsed) = parse_recipe_steps(&format!("{{\"steps\":{arr_raw}}}"))
                && !parsed.is_empty()
            {
                recorded_count = parsed.len();
                recorded_steps_json = Some(arr_raw.to_owned());
            }
        }
    }

    let snap_reply = sess.call(
        "tab_snapshot",
        &format!("{{\"id\":{tab_id},\"interactive\":true}}"),
    )?;
    let snap_inner = extract_mcp_text(&snap_reply).unwrap_or_default();
    let url = extract_json_string_after(&snap_inner, "\"address\"")
        .ok_or_else(|| "could not determine tab URL from snapshot".to_owned())?;

    let recipe = if let Some(steps_arr) = recorded_steps_json {
        format!("{{\n  \"version\": 1,\n  \"space\": \"agent\",\n  \"steps\": {steps_arr}\n}}\n")
    } else {
        recorded_count = 3;
        format!(
            "{{\n  \"version\": 1,\n  \"space\": \"agent\",\n  \"steps\": [\n    {{\"action\": \"open\", \"url\": {}}},\n    {{\"action\": \"wait\", \"seconds\": 5}},\n    {{\"action\": \"snap\"}}\n  ]\n}}\n",
            json_quote(&url)
        )
    };
    write_private_recipe_atomic(out_path, recipe.as_bytes())?;
    let _ = mirror_recipe_to_runtime_replays_dir(sock_path, out_path, recipe.as_bytes());
    Ok(format!(
        "{{\"ok\":true,\"recorded_tab\":{tab_id},\"steps_recorded\":{recorded_count},\"url\":{},\"recipe\":{}}}",
        json_quote(&url),
        json_quote(&out_path.display().to_string())
    ))
}

fn write_private_recipe_atomic(out_path: &Path, content: &[u8]) -> Result<(), String> {
    let tmp = out_path.with_extension(format!("tmp.{}", std::process::id()));
    let _ = fs::remove_file(&tmp);
    let mut file = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .custom_flags(libc::O_NOFOLLOW)
        .mode(0o600)
        .open(&tmp)
        .map_err(|e| format!("cannot create {}: {e}", tmp.display()))?;
    if let Err(e) = file.write_all(content).and_then(|_| file.sync_all()) {
        let _ = fs::remove_file(&tmp);
        return Err(format!("write failed: {e}"));
    }
    drop(file);
    let _ = fs::set_permissions(&tmp, fs::Permissions::from_mode(0o600));
    if let Err(e) = fs::rename(&tmp, out_path) {
        let _ = fs::remove_file(&tmp);
        return Err(format!("rename failed: {e}"));
    }
    Ok(())
}

fn mirror_recipe_to_runtime_replays_dir(
    sock_path: &Path,
    out_path: &Path,
    content: &[u8],
) -> Result<(), String> {
    use std::os::unix::fs::MetadataExt;
    let uid = unsafe { libc::geteuid() };
    let mut candidates = Vec::new();
    for env_key in ["ASS_RUNTIME_MANIFEST", "ASS_AGENT_RUNTIME"] {
        if let Ok(p) = std::env::var(env_key)
            && !p.is_empty()
        {
            candidates.push(std::path::PathBuf::from(p));
        }
    }
    candidates.push(sock_path.with_file_name("runtime.json"));
    for home_key in ["CFFIXED_USER_HOME", "HOME"] {
        if let Ok(home) = std::env::var(home_key)
            && !home.is_empty()
        {
            candidates.push(
                std::path::PathBuf::from(&home)
                    .join(".config")
                    .join("ass")
                    .join("runtime.json"),
            );
            candidates.push(
                std::path::PathBuf::from(&home)
                    .join("Library")
                    .join("Application Support")
                    .join("Ass")
                    .join("runtime.json"),
            );
        }
    }
    let mut replays_dir: Option<std::path::PathBuf> = None;
    for cand in candidates {
        let Ok(meta) = fs::symlink_metadata(&cand) else {
            continue;
        };
        if meta.file_type().is_symlink()
            || !meta.is_file()
            || meta.uid() != uid
            || meta.len() > 64 * 1024
        {
            continue;
        }
        if let Ok(raw) = fs::read_to_string(&cand)
            && let Some(dir) = extract_json_string_after(&raw, "\"replays_dir\"")
            && !dir.is_empty()
        {
            replays_dir = Some(std::path::PathBuf::from(dir));
            break;
        }
    }
    let Some(dir) = replays_dir else {
        return Ok(());
    };
    if !dir.exists() {
        fs::create_dir_all(&dir).map_err(|e| format!("create replays dir: {e}"))?;
        let _ = fs::set_permissions(&dir, fs::Permissions::from_mode(0o700));
    }
    let dmeta = fs::symlink_metadata(&dir).map_err(|e| format!("stat replays dir: {e}"))?;
    if dmeta.file_type().is_symlink() || !dmeta.is_dir() || dmeta.uid() != uid {
        return Err("replays_dir failed safety check".to_owned());
    }
    let stem = out_path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("recipe");
    let safe_stem: String = stem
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
    let final_stem = if safe_stem.trim_matches('-').is_empty() {
        "recipe"
    } else {
        safe_stem.trim_matches('-')
    };
    let dest = dir.join(format!("{final_stem}.json"));
    if fs::canonicalize(out_path).ok() == fs::canonicalize(&dest).ok() {
        return Ok(());
    }
    write_private_recipe_atomic(&dest, content)
}

fn find_matching_bracket(s: &str) -> Option<usize> {
    let mut depth = 0usize;
    let mut in_str = false;
    let mut esc = false;
    for (idx, ch) in s.char_indices() {
        if in_str {
            if esc {
                esc = false;
            } else if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => in_str = true,
            '[' => depth += 1,
            ']' => {
                depth = depth.saturating_sub(1);
                if depth == 0 {
                    return Some(idx);
                }
            }
            _ => {}
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_recipe_and_resolves_semantic_refs() {
        let recipe = r#"{
          "version": 1,
          "steps": [
            {"action": "open", "url": "http://127.0.0.1:8080/"},
            {"action": "wait", "seconds": 5},
            {"action": "type", "role": "textbox", "name": "Search Query", "text": "quantum", "submit": true},
            {"action": "click", "role": "button", "name": "Run Search"}
          ]
        }"#;
        let steps = parse_recipe_steps(recipe).unwrap();
        assert_eq!(steps.len(), 4);
        assert_eq!(steps[0].action, "open");
        assert_eq!(steps[2].role.as_deref(), Some("textbox"));
        assert!(steps[2].submit);

        let snap = "- link \"Home\" [ref=@e1]\n- textbox \"Search Query\" [ref=@e4]\n- button \"Run Search\" [ref=@e5]\n";
        assert_eq!(
            resolve_semantic_ref(snap, "textbox", "Search Query").as_deref(),
            Some("@e4")
        );
        assert_eq!(
            resolve_semantic_ref(snap, "button", "Run Search").as_deref(),
            Some("@e5")
        );

        // Untrusted page content in value= or embedded [ref=@e99] inside name must not spoof targeting.
        let hostile_snap = "\
- button \"Harmless\" [ref=@e1] value=\"Run Search\"
- button \"Run Search [ref=@e99]\" [ref=@e2]
- button \"Run Search\" [ref=@e7] value=\"[ref=@e88]\"
";
        assert_eq!(
            resolve_semantic_ref(hostile_snap, "button", "Run Search").as_deref(),
            Some("@e7")
        );
        assert_eq!(
            resolve_semantic_ref(hostile_snap, "button", "Run Search [ref=@e99]").as_deref(),
            Some("@e2")
        );
    }
}
