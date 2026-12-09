// Offline atomic bundle swap and automatic launch-failure rollback helper
// invoked out-of-process as `ass update-apply` / `ass update-rollback`.
// Zero external crate dependencies (std + libc only).

use std::collections::BTreeMap;
use std::env;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode, Stdio};
use std::thread;
use std::time::{Duration, Instant};

#[derive(Clone, Debug, PartialEq, Eq)]
enum JsonVal {
    Str(String),
    Int(i64),
    Bool(bool),
    Null,
}

type JsonMap = BTreeMap<String, JsonVal>;

fn unescape_json_str(s: &str) -> Result<String, String> {
    let mut out = String::with_capacity(s.len());
    let mut chars = s.chars();
    while let Some(c) = chars.next() {
        if c != '\\' {
            out.push(c);
            continue;
        }
        let esc = chars
            .next()
            .ok_or_else(|| "truncated string escape".to_string())?;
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
                    hex.push(
                        chars
                            .next()
                            .ok_or_else(|| "truncated \\u escape".to_string())?,
                    );
                }
                let cp = u32::from_str_radix(&hex, 16)
                    .map_err(|_| "invalid \\u hex escape".to_string())?;
                let ch =
                    char::from_u32(cp).ok_or_else(|| "invalid unicode code point".to_string())?;
                out.push(ch);
            }
            _ => return Err(format!("unsupported escape \\{esc}")),
        }
    }
    Ok(out)
}

fn parse_flat_json_object(raw: &str) -> Result<JsonMap, String> {
    let bytes = raw.as_bytes();
    let mut i = 0usize;
    let skip_ws = |idx: &mut usize| {
        while *idx < bytes.len() && bytes[*idx].is_ascii_whitespace() {
            *idx += 1;
        }
    };
    let read_str = |idx: &mut usize| -> Result<String, String> {
        if *idx >= bytes.len() || bytes[*idx] != b'"' {
            return Err("expected '\"'".to_string());
        }
        *idx += 1;
        let start = *idx;
        let mut escaped = false;
        while *idx < bytes.len() {
            let b = bytes[*idx];
            if escaped {
                escaped = false;
                *idx += 1;
                continue;
            }
            if b == b'\\' {
                escaped = true;
                *idx += 1;
                continue;
            }
            if b == b'"' {
                let slice = std::str::from_utf8(&bytes[start..*idx])
                    .map_err(|_| "invalid UTF-8 in JSON string".to_string())?;
                *idx += 1;
                return unescape_json_str(slice);
            }
            *idx += 1;
        }
        Err("unterminated JSON string".to_string())
    };

    skip_ws(&mut i);
    if i >= bytes.len() || bytes[i] != b'{' {
        return Err("expected JSON object".to_string());
    }
    i += 1;
    let mut map = JsonMap::new();
    skip_ws(&mut i);
    if i < bytes.len() && bytes[i] == b'}' {
        return Ok(map);
    }
    loop {
        skip_ws(&mut i);
        let key = read_str(&mut i)?;
        skip_ws(&mut i);
        if i >= bytes.len() || bytes[i] != b':' {
            return Err("expected ':' after key".to_string());
        }
        i += 1;
        skip_ws(&mut i);
        if i >= bytes.len() {
            return Err("unexpected EOF reading value".to_string());
        }
        let val = match bytes[i] {
            b'"' => JsonVal::Str(read_str(&mut i)?),
            b't' if bytes[i..].starts_with(b"true") => {
                i += 4;
                JsonVal::Bool(true)
            }
            b'f' if bytes[i..].starts_with(b"false") => {
                i += 5;
                JsonVal::Bool(false)
            }
            b'n' if bytes[i..].starts_with(b"null") => {
                i += 4;
                JsonVal::Null
            }
            b'-' | b'0'..=b'9' => {
                let start = i;
                if bytes[i] == b'-' {
                    i += 1;
                }
                while i < bytes.len() && bytes[i].is_ascii_digit() {
                    i += 1;
                }
                let num_str = std::str::from_utf8(&bytes[start..i])
                    .map_err(|_| "invalid integer".to_string())?;
                let parsed = num_str
                    .parse::<i64>()
                    .map_err(|_| format!("invalid i64 value: {num_str}"))?;
                JsonVal::Int(parsed)
            }
            _ => return Err("unsupported JSON value type".to_string()),
        };
        map.insert(key, val);
        skip_ws(&mut i);
        if i >= bytes.len() {
            return Err("unexpected EOF in object".to_string());
        }
        if bytes[i] == b',' {
            i += 1;
            continue;
        }
        if bytes[i] == b'}' {
            break;
        }
        return Err("expected ',' or '}'".to_string());
    }
    Ok(map)
}

fn escape_json_str(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {
                out.push_str(&format!("\\u{:04x}", c as u32));
            }
            _ => out.push(c),
        }
    }
    out.push('"');
    out
}

fn format_flat_json_object(map: &JsonMap) -> String {
    let mut out = String::from("{\n");
    let len = map.len();
    for (idx, (k, v)) in map.iter().enumerate() {
        out.push_str("  ");
        out.push_str(&escape_json_str(k));
        out.push_str(": ");
        match v {
            JsonVal::Str(s) => out.push_str(&escape_json_str(s)),
            JsonVal::Int(n) => out.push_str(&n.to_string()),
            JsonVal::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
            JsonVal::Null => out.push_str("null"),
        }
        if idx + 1 < len {
            out.push(',');
        }
        out.push('\n');
    }
    out.push_str("}\n");
    out
}

fn map_get_str<'a>(map: &'a JsonMap, key: &str) -> Option<&'a str> {
    match map.get(key) {
        Some(JsonVal::Str(s)) => Some(s.as_str()),
        _ => None,
    }
}

fn ensure_not_symlink(path: &Path) -> Result<fs::Metadata, String> {
    let meta =
        fs::symlink_metadata(path).map_err(|e| format!("cannot stat {}: {e}", path.display()))?;
    if meta.file_type().is_symlink() {
        return Err(format!("refusing symlink path: {}", path.display()));
    }
    Ok(meta)
}

fn read_state_file(state_path: &Path) -> Result<JsonMap, String> {
    let meta = ensure_not_symlink(state_path)?;
    if !meta.is_file() || meta.len() > 64 * 1024 {
        return Err("invalid state file type or size".to_string());
    }
    let raw = fs::read_to_string(state_path)
        .map_err(|e| format!("failed reading {}: {e}", state_path.display()))?;
    parse_flat_json_object(&raw)
}

fn write_state_atomically(state_path: &Path, map: &JsonMap) -> Result<(), String> {
    let parent = state_path
        .parent()
        .ok_or_else(|| "state path has no parent".to_string())?;
    let parent_meta = ensure_not_symlink(parent)?;
    if !parent_meta.is_dir() {
        return Err("state parent is not a directory".to_string());
    }
    let fname = state_path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| "invalid state file name".to_string())?;
    let tmp_path = parent.join(format!(".{fname}.tmp.{}", std::process::id()));
    let _ = fs::remove_file(&tmp_path);
    let body = format_flat_json_object(map);
    {
        let mut f = OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW)
            .open(&tmp_path)
            .map_err(|e| format!("failed creating temp state file: {e}"))?;
        f.write_all(body.as_bytes())
            .map_err(|e| format!("failed writing state file: {e}"))?;
        let _ = f.sync_all();
    }
    if let Err(e) = fs::rename(&tmp_path, state_path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("failed atomic state rename: {e}"));
    }
    Ok(())
}

fn wait_for_pid_exit(pid: i32, timeout_ms: u64) -> Result<(), String> {
    if pid <= 1 || pid == std::process::id() as i32 {
        return Ok(());
    }
    let deadline = Instant::now() + Duration::from_millis(timeout_ms);
    loop {
        let rc = unsafe { libc::kill(pid, 0) };
        if rc == -1 {
            let err = std::io::Error::last_os_error();
            if err.raw_os_error() == Some(libc::ESRCH) {
                return Ok(());
            }
        }
        if Instant::now() >= deadline {
            return Err(format!("timed out waiting for PID {pid} to exit"));
        }
        thread::sleep(Duration::from_millis(40));
    }
}

fn extract_team_identifier(bundle: &Path) -> Option<String> {
    let out = Command::new("/usr/bin/codesign")
        .args(["-dvv"])
        .arg(bundle)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .ok()?;
    let combined = format!(
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    for line in combined.lines() {
        if let Some(rest) = line.strip_prefix("TeamIdentifier=") {
            let trimmed = rest.trim();
            if !trimmed.is_empty() && trimmed != "not set" {
                return Some(trimmed.to_string());
            }
            return None;
        }
    }
    None
}

fn verify_bundle_signature(bundle: &Path, required_team: Option<&str>) -> Result<(), String> {
    let meta = ensure_not_symlink(bundle)?;
    if !meta.is_dir() {
        return Err(format!("bundle is not a directory: {}", bundle.display()));
    }
    let exe = bundle.join("Contents").join("MacOS").join("ass");
    let exe_meta = ensure_not_symlink(&exe)?;
    if !exe_meta.is_file() {
        return Err(format!("missing bundle executable: {}", exe.display()));
    }
    let status = Command::new("/usr/bin/codesign")
        .args(["--verify", "--deep", "--strict"])
        .arg(bundle)
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .status()
        .map_err(|e| format!("failed spawning codesign: {e}"))?;
    if !status.success() {
        return Err(format!(
            "codesign --verify --deep --strict failed for {}",
            bundle.display()
        ));
    }
    if let Some(req) = required_team {
        let actual = extract_team_identifier(bundle);
        if actual.as_deref() != Some(req) {
            return Err(format!(
                "TeamIdentifier mismatch on {}: expected {req}, got {}",
                bundle.display(),
                actual.as_deref().unwrap_or("none")
            ));
        }
    }
    Ok(())
}

fn copy_bundle_via_ditto(src: &Path, dst: &Path) -> Result<(), String> {
    #[cfg(target_os = "macos")]
    let (tool, args): (&str, Vec<&std::ffi::OsStr>) =
        ("/usr/bin/ditto", vec![src.as_os_str(), dst.as_os_str()]);
    #[cfg(not(target_os = "macos"))]
    let (tool, args): (&str, Vec<&std::ffi::OsStr>) = (
        "cp",
        vec![std::ffi::OsStr::new("-a"), src.as_os_str(), dst.as_os_str()],
    );
    let status = Command::new(tool)
        .args(&args)
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .status()
        .map_err(|e| format!("failed spawning {tool}: {e}"))?;
    if !status.success() {
        return Err(format!(
            "{tool} failed copying {} -> {}",
            src.display(),
            dst.display()
        ));
    }
    Ok(())
}

fn relaunch_app_exe(
    target_app: &Path,
    launch_args: &[String],
) -> Result<std::process::Child, String> {
    let exe = target_app.join("Contents").join("MacOS").join("ass");
    ensure_not_symlink(&exe)?;
    let mut cmd = Command::new(&exe);
    cmd.args(launch_args);
    cmd.stdin(Stdio::null());
    cmd.stdout(Stdio::null());
    cmd.stderr(Stdio::null());
    cmd.spawn()
        .map_err(|e| format!("failed relaunching {}: {e}", exe.display()))
}

struct UpdaterCliArgs {
    state_path: PathBuf,
    wait_pid: Option<i32>,
    relaunch: bool,
    relaunch_on_rollback: bool,
    launch_args: Vec<String>,
    skip_codesign_for_test: bool,
}

fn parse_cli_args(args: &[String]) -> Result<UpdaterCliArgs, String> {
    let mut state_path: Option<PathBuf> = None;
    let mut wait_pid: Option<i32> = None;
    let mut relaunch = false;
    let mut relaunch_on_rollback = false;
    let mut launch_args = Vec::new();
    let mut skip_codesign_for_test = false;

    let mut idx = 0usize;
    while idx < args.len() {
        match args[idx].as_str() {
            "--state" => {
                idx += 1;
                if idx >= args.len() {
                    return Err("missing path after --state".to_string());
                }
                state_path = Some(PathBuf::from(&args[idx]));
            }
            "--wait-pid" => {
                idx += 1;
                if idx >= args.len() {
                    return Err("missing PID after --wait-pid".to_string());
                }
                let pid = args[idx]
                    .parse::<i32>()
                    .map_err(|_| "invalid PID after --wait-pid".to_string())?;
                wait_pid = Some(pid);
            }
            "--relaunch" => relaunch = true,
            "--relaunch-on-rollback" => relaunch_on_rollback = true,
            "--launch-arg" => {
                idx += 1;
                if idx >= args.len() {
                    return Err("missing value after --launch-arg".to_string());
                }
                if args[idx].contains('\0') {
                    return Err("NUL byte in --launch-arg".to_string());
                }
                launch_args.push(args[idx].clone());
            }
            "--no-codesign-verify-for-test" => {
                if env::var("ASS_UPDATER_ALLOW_UNSIGNED_TEST").as_deref() == Ok("1") {
                    skip_codesign_for_test = true;
                } else {
                    return Err("unsupported test-only flag".to_string());
                }
            }
            other => return Err(format!("unknown argument: {other}")),
        }
        idx += 1;
    }

    let state_path = state_path.ok_or_else(|| "--state <path> is required".to_string())?;
    Ok(UpdaterCliArgs {
        state_path,
        wait_pid,
        relaunch,
        relaunch_on_rollback,
        launch_args,
        skip_codesign_for_test,
    })
}

fn posix_shell_quote(s: &str) -> Result<String, String> {
    if s.is_empty() || s.bytes().any(|b| b == 0 || b == b'\n' || b == b'\r') {
        return Err("refusing control character in privileged swap path".to_string());
    }
    let mut out = String::with_capacity(s.len() + 2);
    out.push('\'');
    for ch in s.chars() {
        if ch == '\'' {
            out.push_str("'\\''");
        } else {
            out.push(ch);
        }
    }
    out.push('\'');
    Ok(out)
}

fn can_prompt_admin_for_applications(parent: &Path) -> bool {
    parent == Path::new("/Applications")
        && env::var("ASS_TEST_WINDOW").as_deref() != Ok("invisible")
}

fn run_privileged_shell(script: &str) -> Result<(), String> {
    let apple_escaped = script.replace('\\', "\\\\").replace('"', "\\\"");
    let expr = format!("do shell script \"{apple_escaped}\" with administrator privileges");
    let out = Command::new("/usr/bin/osascript")
        .args(["-e", &expr])
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("failed spawning osascript for admin authorization: {e}"))?;
    if !out.status.success() {
        let stderr = String::from_utf8_lossy(&out.stderr);
        return Err(format!(
            "administrator authorization failed: {}",
            stderr.trim()
        ));
    }
    Ok(())
}

fn elevated_applications_swap(
    staged_app: &Path,
    target_app: &Path,
    work_dir: &Path,
    new_app: &Path,
    backup_app: &Path,
) -> Result<(), String> {
    let q_staged = posix_shell_quote(&staged_app.to_string_lossy())?;
    let q_target = posix_shell_quote(&target_app.to_string_lossy())?;
    let q_work = posix_shell_quote(&work_dir.to_string_lossy())?;
    let q_new = posix_shell_quote(&new_app.to_string_lossy())?;
    let q_backup = posix_shell_quote(&backup_app.to_string_lossy())?;
    let script = format!(
        "set -e; rm -rf {q_work} {q_backup}; mkdir -m 700 {q_work}; \
         /usr/bin/ditto {q_staged} {q_new}; \
         /usr/bin/codesign --verify --deep --strict {q_new}; \
         mv {q_target} {q_backup}; \
         if ! mv {q_new} {q_target}; then mv {q_backup} {q_target} || true; rm -rf {q_work}; exit 1; fi; \
         rm -rf {q_work}"
    );
    run_privileged_shell(&script)
}

fn elevated_applications_rollback(
    target_app: &Path,
    backup_app: &Path,
    failed_tmp: &Path,
) -> Result<(), String> {
    let q_target = posix_shell_quote(&target_app.to_string_lossy())?;
    let q_backup = posix_shell_quote(&backup_app.to_string_lossy())?;
    let q_failed = posix_shell_quote(&failed_tmp.to_string_lossy())?;
    let script = format!(
        "set -e; rm -rf {q_failed}; \
         if [ -e {q_target} ]; then mv {q_target} {q_failed}; fi; \
         if ! mv {q_backup} {q_target}; then if [ -e {q_failed} ]; then mv {q_failed} {q_target} || true; fi; exit 1; fi; \
         rm -rf {q_failed}"
    );
    run_privileged_shell(&script)
}

fn rollback_from_state(
    state_path: &Path,
    reason: &str,
    skip_codesign: bool,
    relaunch: bool,
    launch_args: &[String],
) -> Result<(), String> {
    let mut map = read_state_file(state_path)?;
    let target_app = PathBuf::from(
        map_get_str(&map, "target_app").ok_or_else(|| "missing target_app in state".to_string())?,
    );
    let backup_app = PathBuf::from(
        map_get_str(&map, "backup_app").ok_or_else(|| "missing backup_app in state".to_string())?,
    );

    if !skip_codesign {
        verify_bundle_signature(&backup_app, None)?;
    } else {
        let exe = backup_app.join("Contents").join("MacOS").join("ass");
        ensure_not_symlink(&backup_app)?;
        ensure_not_symlink(&exe)?;
    }

    let parent = target_app
        .parent()
        .ok_or_else(|| "target_app has no parent".to_string())?;
    ensure_not_symlink(parent)?;

    let failed_tmp = parent.join(format!(".ass-update-failed-{}.noindex", std::process::id()));
    let _ = fs::remove_dir_all(&failed_tmp);

    let moved_target = if target_app.exists() {
        ensure_not_symlink(&target_app)?;
        match fs::rename(&target_app, &failed_tmp) {
            Ok(()) => true,
            Err(e)
                if e.kind() == std::io::ErrorKind::PermissionDenied
                    && can_prompt_admin_for_applications(parent) =>
            {
                elevated_applications_rollback(&target_app, &backup_app, &failed_tmp)?;
                map.insert("state".to_string(), JsonVal::Str("rolled_back".to_string()));
                map.insert(
                    "rollback_reason".to_string(),
                    JsonVal::Str(reason.to_string()),
                );
                map.insert("launch_attempts".to_string(), JsonVal::Int(0));
                map.remove("backup_app");
                write_state_atomically(state_path, &map)?;
                if relaunch {
                    let _ = relaunch_app_exe(&target_app, launch_args)?;
                }
                return Ok(());
            }
            Err(e) => return Err(format!("failed moving failed bundle aside: {e}")),
        }
    } else {
        false
    };

    if let Err(e) = fs::rename(&backup_app, &target_app) {
        if moved_target {
            let _ = fs::rename(&failed_tmp, &target_app);
        }
        map.insert(
            "state".to_string(),
            JsonVal::Str("rollback_failed".to_string()),
        );
        map.insert(
            "rollback_reason".to_string(),
            JsonVal::Str(format!("Rollback restore failed: {e}")),
        );
        let _ = write_state_atomically(state_path, &map);
        return Err(format!("failed restoring backup bundle: {e}"));
    }

    if moved_target {
        let _ = fs::remove_dir_all(&failed_tmp);
    }

    map.insert("state".to_string(), JsonVal::Str("rolled_back".to_string()));
    map.insert(
        "rollback_reason".to_string(),
        JsonVal::Str(reason.to_string()),
    );
    map.insert("launch_attempts".to_string(), JsonVal::Int(0));
    map.remove("backup_app");
    write_state_atomically(state_path, &map)?;

    if relaunch {
        let _ = relaunch_app_exe(&target_app, launch_args)?;
    }
    Ok(())
}

fn verify_window_duration() -> Duration {
    if let Ok(raw) = env::var("ASS_UPDATER_VERIFY_WINDOW_MS")
        && let Ok(ms) = raw.parse::<u64>()
    {
        return Duration::from_millis(ms.clamp(100, 15_000));
    }
    Duration::from_millis(2_200)
}

fn execute_apply(cli: &UpdaterCliArgs, verify_window: Duration) -> Result<(), String> {
    let mut map = read_state_file(&cli.state_path)?;
    let state_str = map_get_str(&map, "state").unwrap_or("");
    if state_str != "staged" && state_str != "applying" {
        return Err(format!("state '{state_str}' cannot be applied"));
    }
    let staged_app = PathBuf::from(
        map_get_str(&map, "staged_app").ok_or_else(|| "missing staged_app in state".to_string())?,
    );
    let target_app = PathBuf::from(
        map_get_str(&map, "target_app").ok_or_else(|| "missing target_app in state".to_string())?,
    );

    let target_team = if cli.skip_codesign_for_test {
        None
    } else {
        extract_team_identifier(&target_app)
    };
    if !cli.skip_codesign_for_test {
        verify_bundle_signature(&staged_app, target_team.as_deref())?;
    } else {
        let exe = staged_app.join("Contents").join("MacOS").join("ass");
        ensure_not_symlink(&staged_app)?;
        ensure_not_symlink(&exe)?;
    }

    if let Some(pid) = cli.wait_pid {
        wait_for_pid_exit(pid, 25_000)?;
    }

    let parent = target_app
        .parent()
        .ok_or_else(|| "target_app has no parent directory".to_string())?;
    ensure_not_symlink(parent)?;
    ensure_not_symlink(&target_app)?;

    let pid = std::process::id();
    let work_dir = parent.join(format!(".ass-update-work-{pid}.noindex"));
    let backup_app = parent.join(format!(".ass-update-backup-{pid}.noindex"));
    let new_app = work_dir.join("new.app");
    let _ = fs::remove_dir_all(&work_dir);

    match fs::create_dir(&work_dir) {
        Ok(()) => {
            let _ = fs::set_permissions(&work_dir, fs::Permissions::from_mode(0o700));
            if let Err(e) = copy_bundle_via_ditto(&staged_app, &new_app) {
                let _ = fs::remove_dir_all(&work_dir);
                return Err(e);
            }
            if !cli.skip_codesign_for_test
                && let Err(e) = verify_bundle_signature(&new_app, target_team.as_deref())
            {
                let _ = fs::remove_dir_all(&work_dir);
                return Err(e);
            }
            let _ = fs::remove_dir_all(&backup_app);
            if let Err(e) = fs::rename(&target_app, &backup_app) {
                let _ = fs::remove_dir_all(&work_dir);
                return Err(format!("failed moving current bundle to backup: {e}"));
            }
            if let Err(e) = fs::rename(&new_app, &target_app) {
                let _ = fs::rename(&backup_app, &target_app);
                let _ = fs::remove_dir_all(&work_dir);
                return Err(format!("failed swapping staged bundle into place: {e}"));
            }
            let _ = fs::remove_dir_all(&work_dir);
        }
        Err(e)
            if e.kind() == std::io::ErrorKind::PermissionDenied
                && !cli.skip_codesign_for_test
                && can_prompt_admin_for_applications(parent) =>
        {
            elevated_applications_swap(&staged_app, &target_app, &work_dir, &new_app, &backup_app)?;
            verify_bundle_signature(&target_app, target_team.as_deref())?;
        }
        Err(e) => {
            return Err(format!(
                "failed creating update work dir in {}: {e}",
                parent.display()
            ));
        }
    }

    map.insert(
        "state".to_string(),
        JsonVal::Str("verifying_launch".to_string()),
    );
    map.insert(
        "backup_app".to_string(),
        JsonVal::Str(backup_app.to_string_lossy().into_owned()),
    );
    map.insert("launch_attempts".to_string(), JsonVal::Int(0));
    map.insert("rollback_reason".to_string(), JsonVal::Str(String::new()));
    write_state_atomically(&cli.state_path, &map)?;

    if !cli.relaunch {
        return Ok(());
    }

    let mut child = match relaunch_app_exe(&target_app, &cli.launch_args) {
        Ok(c) => c,
        Err(e) => {
            let _ = rollback_from_state(
                &cli.state_path,
                &format!("Relaunch failed: {e}"),
                cli.skip_codesign_for_test,
                cli.relaunch_on_rollback,
                &cli.launch_args,
            );
            return Err(e);
        }
    };

    let deadline = Instant::now() + verify_window;
    loop {
        match child.try_wait() {
            Ok(Some(status)) => {
                if status.success() {
                    return Ok(());
                }
                let latest_state = read_state_file(&cli.state_path).ok();
                let st_str = latest_state
                    .as_ref()
                    .and_then(|m| map_get_str(m, "state"))
                    .unwrap_or("");
                if st_str == "healthy" || st_str == "rolled_back" {
                    return Ok(());
                }
                let reason = format!(
                    "Updated bundle exited prematurely ({status}) during launch verification."
                );
                rollback_from_state(
                    &cli.state_path,
                    &reason,
                    cli.skip_codesign_for_test,
                    cli.relaunch_on_rollback,
                    &cli.launch_args,
                )?;
                return Err(reason);
            }
            Ok(None) => {
                if Instant::now() >= deadline {
                    return Ok(());
                }
                thread::sleep(Duration::from_millis(40));
            }
            Err(e) => {
                return Err(format!("wait error monitoring relaunched app: {e}"));
            }
        }
    }
}

fn append_updater_log(state_path: &Path, line: &str) {
    let Some(parent) = state_path.parent() else {
        return;
    };
    if ensure_not_symlink(parent).is_err() {
        return;
    }
    let log_path = parent.join("updater.log");
    if let Ok(meta) = fs::symlink_metadata(&log_path)
        && meta.file_type().is_symlink()
    {
        return;
    }
    if let Ok(mut f) = OpenOptions::new()
        .create(true)
        .append(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW)
        .open(&log_path)
    {
        let _ = writeln!(f, "{line}");
    }
}

pub fn run_update_apply(args: &[String]) -> ExitCode {
    let cli = match parse_cli_args(args) {
        Ok(c) => c,
        Err(msg) => {
            eprintln!("ass update-apply: {msg}");
            return ExitCode::FAILURE;
        }
    };
    match execute_apply(&cli, verify_window_duration()) {
        Ok(()) => ExitCode::SUCCESS,
        Err(msg) => {
            append_updater_log(&cli.state_path, &format!("update-apply error: {msg}"));
            eprintln!("ass update-apply: {msg}");
            ExitCode::FAILURE
        }
    }
}

pub fn run_update_rollback(args: &[String]) -> ExitCode {
    let cli = match parse_cli_args(args) {
        Ok(c) => c,
        Err(msg) => {
            eprintln!("ass update-rollback: {msg}");
            return ExitCode::FAILURE;
        }
    };
    if let Some(pid) = cli.wait_pid
        && let Err(msg) = wait_for_pid_exit(pid, 25_000)
    {
        append_updater_log(
            &cli.state_path,
            &format!("update-rollback wait error: {msg}"),
        );
        eprintln!("ass update-rollback: {msg}");
        return ExitCode::FAILURE;
    }
    let existing_reason = read_state_file(&cli.state_path)
        .ok()
        .and_then(|m| map_get_str(&m, "rollback_reason").map(str::to_string))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| {
            "Automatically rolled back after swapped version failed startup verification."
                .to_string()
        });
    match rollback_from_state(
        &cli.state_path,
        &existing_reason,
        cli.skip_codesign_for_test,
        cli.relaunch,
        &cli.launch_args,
    ) {
        Ok(()) => ExitCode::SUCCESS,
        Err(msg) => {
            append_updater_log(&cli.state_path, &format!("update-rollback error: {msg}"));
            eprintln!("ass update-rollback: {msg}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};

    static TEST_SEQ: AtomicU64 = AtomicU64::new(1);

    fn make_temp_dir(name: &str) -> PathBuf {
        let seq = TEST_SEQ.fetch_add(1, Ordering::Relaxed);
        let dir = env::temp_dir().join(format!(
            "ass_updater_unit_{}_{}_{}",
            name,
            std::process::id(),
            seq
        ));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn write_fake_bundle(root: &Path, marker: &str, exit_code: i32) {
        let macos = root.join("Contents").join("MacOS");
        fs::create_dir_all(&macos).unwrap();
        fs::write(root.join("Contents").join("marker.txt"), marker).unwrap();
        let exe = macos.join("ass");
        let script = format!("#!/bin/sh\nexit {exit_code}\n");
        fs::write(&exe, script).unwrap();
        fs::set_permissions(&exe, fs::Permissions::from_mode(0o755)).unwrap();
    }

    #[test]
    fn json_roundtrip_handles_escapes() {
        let mut map = JsonMap::new();
        map.insert(
            "schema".to_string(),
            JsonVal::Str("ass-pending-update-v1".to_string()),
        );
        map.insert("state".to_string(), JsonVal::Str("staged".to_string()));
        map.insert("epoch".to_string(), JsonVal::Int(42));
        map.insert(
            "message".to_string(),
            JsonVal::Str("line1\n\"quoted\"\\path".to_string()),
        );
        let encoded = format_flat_json_object(&map);
        let decoded = parse_flat_json_object(&encoded).unwrap();
        assert_eq!(decoded, map);
    }

    #[test]
    fn atomic_swap_marks_verifying_and_preserves_backup() {
        let dir = make_temp_dir("swap_ok");
        let apps = dir.join("Apps");
        let updates = dir.join("Updates");
        fs::create_dir_all(&apps).unwrap();
        fs::create_dir_all(&updates).unwrap();

        let target_app = apps.join("ass.app");
        let staged_app = updates.join("staged").join("ass.app");
        write_fake_bundle(&target_app, "v0.1.0", 0);
        write_fake_bundle(&staged_app, "v0.1.1", 0);

        let state_path = updates.join("pending_update.json");
        let mut init = JsonMap::new();
        init.insert("state".to_string(), JsonVal::Str("staged".to_string()));
        init.insert(
            "target_app".to_string(),
            JsonVal::Str(target_app.to_string_lossy().into_owned()),
        );
        init.insert(
            "staged_app".to_string(),
            JsonVal::Str(staged_app.to_string_lossy().into_owned()),
        );
        init.insert("to_version".to_string(), JsonVal::Str("0.1.1".to_string()));
        write_state_atomically(&state_path, &init).unwrap();

        let cli = UpdaterCliArgs {
            state_path: state_path.clone(),
            wait_pid: None,
            relaunch: false,
            relaunch_on_rollback: false,
            launch_args: Vec::new(),
            skip_codesign_for_test: true,
        };
        execute_apply(&cli, Duration::from_millis(2000)).unwrap();

        let marker = fs::read_to_string(target_app.join("Contents").join("marker.txt")).unwrap();
        assert_eq!(marker, "v0.1.1");

        let post = read_state_file(&state_path).unwrap();
        assert_eq!(map_get_str(&post, "state"), Some("verifying_launch"));
        let backup = PathBuf::from(map_get_str(&post, "backup_app").unwrap());
        assert_eq!(
            fs::read_to_string(backup.join("Contents").join("marker.txt")).unwrap(),
            "v0.1.0"
        );

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn early_crash_triggers_automatic_rollback_and_relaunch() {
        let dir = make_temp_dir("crash_rollback");
        let apps = dir.join("Apps");
        let updates = dir.join("Updates");
        fs::create_dir_all(&apps).unwrap();
        fs::create_dir_all(&updates).unwrap();

        let target_app = apps.join("ass.app");
        let staged_app = updates.join("staged").join("ass.app");
        let sentinel = dir.join("relaunch_ok.txt");
        write_fake_bundle(&target_app, "v0.1.0", 0);
        // Replace target's executable with one that records successful rollback relaunch.
        let good_exe = target_app.join("Contents").join("MacOS").join("ass");
        fs::write(
            &good_exe,
            format!("#!/bin/sh\necho ok > '{}'\nexit 0\n", sentinel.display()),
        )
        .unwrap();
        fs::set_permissions(&good_exe, fs::Permissions::from_mode(0o755)).unwrap();

        // Staged broken bundle crashes with exit 42.
        write_fake_bundle(&staged_app, "v0.1.1-broken", 42);

        let state_path = updates.join("pending_update.json");
        let mut init = JsonMap::new();
        init.insert("state".to_string(), JsonVal::Str("staged".to_string()));
        init.insert(
            "target_app".to_string(),
            JsonVal::Str(target_app.to_string_lossy().into_owned()),
        );
        init.insert(
            "staged_app".to_string(),
            JsonVal::Str(staged_app.to_string_lossy().into_owned()),
        );
        write_state_atomically(&state_path, &init).unwrap();

        let cli = UpdaterCliArgs {
            state_path: state_path.clone(),
            wait_pid: None,
            relaunch: true,
            relaunch_on_rollback: true,
            launch_args: Vec::new(),
            skip_codesign_for_test: true,
        };
        let res = execute_apply(&cli, Duration::from_millis(800));
        assert!(res.is_err());

        // Original v0.1.0 bundle must be restored in place and state marked rolled_back.
        let marker = fs::read_to_string(target_app.join("Contents").join("marker.txt")).unwrap();
        assert_eq!(marker, "v0.1.0");
        let post = read_state_file(&state_path).unwrap();
        assert_eq!(map_get_str(&post, "state"), Some("rolled_back"));
        assert!(
            map_get_str(&post, "rollback_reason")
                .unwrap()
                .contains("exited prematurely")
        );

        // Wait briefly for detached rollback relaunch sentinel.
        for _ in 0..30 {
            if sentinel.exists() {
                break;
            }
            thread::sleep(Duration::from_millis(25));
        }
        assert!(sentinel.exists());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn explicit_update_rollback_restores_backup_from_state() {
        let dir = make_temp_dir("explicit_rollback");
        let apps = dir.join("Apps");
        let updates = dir.join("Updates");
        fs::create_dir_all(&apps).unwrap();
        fs::create_dir_all(&updates).unwrap();

        let target_app = apps.join("ass.app");
        let backup_app = apps.join(".ass-update-backup-123.noindex");
        write_fake_bundle(&target_app, "v0.1.1-bad", 0);
        write_fake_bundle(&backup_app, "v0.1.0-good", 0);

        let state_path = updates.join("pending_update.json");
        let mut init = JsonMap::new();
        init.insert(
            "state".to_string(),
            JsonVal::Str("verifying_launch".to_string()),
        );
        init.insert(
            "target_app".to_string(),
            JsonVal::Str(target_app.to_string_lossy().into_owned()),
        );
        init.insert(
            "backup_app".to_string(),
            JsonVal::Str(backup_app.to_string_lossy().into_owned()),
        );
        write_state_atomically(&state_path, &init).unwrap();

        rollback_from_state(&state_path, "Launch failed twice", true, false, &[]).unwrap();

        assert_eq!(
            fs::read_to_string(target_app.join("Contents").join("marker.txt")).unwrap(),
            "v0.1.0-good"
        );
        assert!(!backup_app.exists());
        let post = read_state_file(&state_path).unwrap();
        assert_eq!(map_get_str(&post, "state"), Some("rolled_back"));
        assert_eq!(
            map_get_str(&post, "rollback_reason"),
            Some("Launch failed twice")
        );
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn admin_elevation_guards_and_shell_quoting() {
        assert_eq!(
            posix_shell_quote("/Applications/ass.app").unwrap(),
            "'/Applications/ass.app'"
        );
        assert_eq!(
            posix_shell_quote("/tmp/a'b/ass.app").unwrap(),
            "'/tmp/a'\\''b/ass.app'"
        );
        assert!(posix_shell_quote("/Applications/bad\nname").is_err());
        assert!(!can_prompt_admin_for_applications(Path::new("/tmp")));
        assert!(!can_prompt_admin_for_applications(Path::new(
            "/Users/test/Applications"
        )));
    }
}
