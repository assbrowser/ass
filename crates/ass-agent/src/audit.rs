//! Crash-safe JSONL append-only audit logger for agent actions.
//!
//! Writes one JSON object per line to `<dir>/ass-agent-log.jsonl` with Unix mode `0600`,
//! never follows symlinks (`O_NOFOLLOW`), never blocks on FIFOs (`O_NONBLOCK`),
//! sanitizes control/bidirectional characters, rotates atomically over `MAX_BYTES`,
//! and never records typed text or secret values.

use serde::Serialize;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, PoisonError};
use std::time::{SystemTime, UNIX_EPOCH};

/// Default JSONL audit log filename inside the profile/state directory.
pub const FILE_NAME: &str = "ass-agent-log.jsonl";

/// Maximum audit log size before atomic rotation trims to newest half.
pub const MAX_BYTES: u64 = 1024 * 1024;

/// Maximum characters kept for an element's accessible name in a log line.
pub const ELEMENT_NAME_CHARS: usize = 100;

static WRITER: Mutex<()> = Mutex::new(());
static TEMPORARY_COUNT: AtomicU64 = AtomicU64::new(0);

/// Crash-safe, append-only `0600` JSONL audit logger bound to a directory.
#[derive(Clone, Debug)]
pub struct AuditLogger {
    dir: PathBuf,
    file_name: String,
}

impl AuditLogger {
    pub fn new(dir: impl Into<PathBuf>) -> Self {
        Self {
            dir: dir.into(),
            file_name: FILE_NAME.to_owned(),
        }
    }

    pub fn with_file_name(dir: impl Into<PathBuf>, file_name: impl Into<String>) -> Self {
        Self {
            dir: dir.into(),
            file_name: file_name.into(),
        }
    }

    pub fn path(&self) -> PathBuf {
        self.dir.join(&self.file_name)
    }

    pub fn append(&self, entry: &Entry) -> io::Result<()> {
        add_line(&self.dir, &self.file_name, line(entry, SystemTime::now()))
    }

    pub fn append_connected(&self, connection: u64, programs: &[Process]) -> io::Result<()> {
        add_line(
            &self.dir,
            &self.file_name,
            connected_line(connection, programs, SystemTime::now()),
        )
    }
}

/// One tool call audit entry. Never holds typed text or secret field values.
pub struct Entry<'a> {
    pub connection: u64,
    pub client: &'a str,
    pub tool: &'a str,
    pub tab: Option<u32>,
    pub address: Option<&'a str>,
    pub element: Option<Element<'a>>,
    /// Character count typed by `tab_type`, never the typed string itself.
    pub typed: Option<usize>,
    pub submit: Option<bool>,
    pub error: Option<&'a str>,
}

#[derive(Serialize, Clone, Copy, Debug)]
pub struct Element<'a> {
    pub role: &'a str,
    pub name: &'a str,
}

#[derive(Serialize)]
struct Line<'a> {
    time: &'a str,
    connection: u64,
    client: &'a str,
    tool: &'a str,
    tab: Option<u32>,
    address: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    element: Option<Element<'a>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    typed: Option<usize>,
    #[serde(skip_serializing_if = "Option::is_none")]
    submit: Option<bool>,
    ok: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    error: Option<&'a str>,
}

/// Formats one sanitized JSONL tool-call record (without trailing newline).
pub fn line(entry: &Entry, now: SystemTime) -> String {
    let time = format_time(now);
    let client = sanitize(entry.client);
    let tool = sanitize(entry.tool);
    let address = entry.address.map(sanitize_url);
    let error = entry.error.map(sanitize);
    let element = entry.element.map(|el| {
        (
            sanitize(el.role),
            sanitize(&cut(el.name, ELEMENT_NAME_CHARS)),
        )
    });
    let record = Line {
        time: &time,
        connection: entry.connection,
        client: &client,
        tool: &tool,
        tab: entry.tab,
        address: address.as_deref(),
        element: element.as_ref().map(|(role, name)| Element { role, name }),
        typed: entry.typed,
        submit: entry.submit,
        ok: entry.error.is_none(),
        error: error.as_deref(),
    };
    serde_json::to_string(&record).unwrap_or_default()
}

#[derive(Serialize, Clone, Copy, Debug)]
pub struct Process<'a> {
    pub pid: i32,
    pub path: Option<&'a str>,
}

#[derive(Serialize)]
struct Connected<'a> {
    time: &'a str,
    connection: u64,
    programs: Vec<OwnedProcess>,
}

#[derive(Serialize)]
struct OwnedProcess {
    pid: i32,
    path: Option<String>,
}

/// Formats one sanitized JSONL peer-connection record (without trailing newline).
pub fn connected_line(connection: u64, programs: &[Process], now: SystemTime) -> String {
    let time = format_time(now);
    let owned = programs
        .iter()
        .map(|p| OwnedProcess {
            pid: p.pid,
            path: p.path.map(sanitize),
        })
        .collect();
    let record = Connected {
        time: &time,
        connection,
        programs: owned,
    };
    serde_json::to_string(&record).unwrap_or_default()
}

/// Strips embedded credentials, query string, fragment, and control/bidi characters from an
/// audited URL so OAuth codes, tokens, and session parameters are never written to disk or UI logs.
pub fn sanitize_url(raw: &str) -> String {
    let without_qf = raw.split(['?', '#']).next().unwrap_or("");
    let cleaned = if let Some((scheme, rest)) = without_qf.split_once("://") {
        let authority_end = rest.find('/').unwrap_or(rest.len());
        let authority = &rest[..authority_end];
        let path = &rest[authority_end..];
        let host_port = authority.rsplit_once('@').map_or(authority, |(_, hp)| hp);
        format!("{scheme}://{host_port}{path}")
    } else {
        without_qf.to_owned()
    };
    sanitize(&cleaned)
}

/// Strips ASCII/Unicode control characters and directional spoofing marks so log lines stay
/// single-line and visually faithful.
pub fn sanitize(text: &str) -> String {
    text.chars()
        .filter_map(|c| match c {
            '\u{2028}' | '\u{2029}' | '\r' | '\n' | '\t' => Some(' '),
            '\u{061c}'
            | '\u{200e}'
            | '\u{200f}'
            | '\u{202a}'..='\u{202e}'
            | '\u{2066}'..='\u{2069}' => None,
            c if c.is_control() => None,
            c => Some(c),
        })
        .collect()
}

fn cut(text: &str, most: usize) -> String {
    text.chars().take(most).collect()
}

fn format_time(now: SystemTime) -> String {
    let since = now.duration_since(UNIX_EPOCH).unwrap_or_default();
    let seconds = since.as_secs();
    let (year, month, day) = civil_date(seconds / 86_400);
    let of_day = seconds % 86_400;
    format!(
        "{year:04}-{month:02}-{day:02}T{:02}:{:02}:{:02}.{:03}Z",
        of_day / 3600,
        of_day % 3600 / 60,
        of_day % 60,
        since.subsec_millis()
    )
}

fn civil_date(days: u64) -> (u64, u64, u64) {
    let shifted = days + 719_468;
    let era = shifted / 146_097;
    let day_of_era = shifted % 146_097;
    let year_of_era =
        (day_of_era - day_of_era / 1460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let month_from_march = (5 * day_of_year + 2) / 153;
    let day = day_of_year - (153 * month_from_march + 2) / 5 + 1;
    let month = if month_from_march < 10 {
        month_from_march + 3
    } else {
        month_from_march - 9
    };
    let year = year_of_era + era * 400 + u64::from(month <= 2);
    (year, month, day)
}

/// Appends `entry` to `<dir>/<FILE_NAME>`.
pub fn append(dir: &Path, entry: &Entry) -> io::Result<()> {
    add_line(dir, FILE_NAME, line(entry, SystemTime::now()))
}

fn add_line(dir: &Path, file_name: &str, mut text: String) -> io::Result<()> {
    text.push('\n');
    if text.len() as u64 > MAX_BYTES / 2 {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    let _writer = WRITER.lock().unwrap_or_else(PoisonError::into_inner);
    fs::create_dir_all(dir)?;
    let path = dir.join(file_name);
    let mut file = OpenOptions::new()
        .read(true)
        .append(true)
        .create(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(&path)?;
    let metadata = file.metadata()?;
    if !metadata.file_type().is_file() {
        return Err(io::ErrorKind::InvalidData.into());
    }
    let length = metadata.len();
    let private = metadata.nlink() == 1 && metadata.mode() & 0o077 == 0;
    if private && length.saturating_add(text.len() as u64) <= MAX_BYTES {
        return file.write_all(text.as_bytes());
    }
    let mut kept = newest_lines(&file, length)?;
    drop(file);
    kept.extend_from_slice(text.as_bytes());
    replace(dir, file_name, &path, &kept)
}

fn newest_lines(file: &File, length: u64) -> io::Result<Vec<u8>> {
    let window = length.saturating_sub(MAX_BYTES / 2);
    let from = window.saturating_sub(1);
    let mut bytes = vec![0; (length - from) as usize];
    file.read_exact_at(&mut bytes, from)?;
    let start = if window == 0 {
        0
    } else {
        bytes
            .iter()
            .position(|&byte| byte == b'\n')
            .map_or(bytes.len(), |end| end + 1)
    };
    let end = bytes
        .iter()
        .rposition(|&byte| byte == b'\n')
        .map_or(0, |end| end + 1);
    if start >= end {
        return Ok(Vec::new());
    }
    bytes.truncate(end);
    bytes.drain(..start);
    Ok(bytes)
}

fn replace(dir: &Path, file_name: &str, path: &Path, bytes: &[u8]) -> io::Result<()> {
    let count = TEMPORARY_COUNT.fetch_add(1, Ordering::Relaxed);
    let temporary = dir.join(format!("{file_name}.{}.{count}.tmp", std::process::id()));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW)
        .open(&temporary)?;
    let result = file
        .write_all(bytes)
        .and_then(|()| file.sync_data())
        .and_then(|()| fs::rename(&temporary, path));
    drop(file);
    if result.is_err() {
        let _ = fs::remove_file(&temporary);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::{PermissionsExt, symlink};
    use std::time::Duration;

    struct Scratch(PathBuf);

    impl Scratch {
        fn new() -> Self {
            let unique = format!(
                "ass-audit-{}-{}",
                std::process::id(),
                TEMPORARY_COUNT.fetch_add(1, Ordering::Relaxed)
            );
            let path = std::env::temp_dir().join(unique);
            fs::create_dir(&path).expect("scratch dir");
            Self(path)
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn writes_0600_jsonl_and_sanitizes_control_chars_without_secrets() {
        let dir = Scratch::new();
        let logger = AuditLogger::new(&dir.0);
        let entry = Entry {
            connection: 1,
            client: "Agent\x00Client\n\u{202E}Evil",
            tool: "tab_type",
            tab: Some(2),
            address: Some("https://example.com/\u{2028}path"),
            element: Some(Element {
                role: "textbox",
                name: "Search\x07\tBox",
            }),
            typed: Some(12),
            submit: Some(true),
            error: None,
        };
        logger.append(&entry).unwrap();

        let meta = fs::symlink_metadata(logger.path()).unwrap();
        assert_eq!(meta.mode() & 0o777, 0o600);

        let content = fs::read_to_string(logger.path()).unwrap();
        let lines: Vec<&str> = content.lines().collect();
        assert_eq!(lines.len(), 1);
        let parsed: serde_json::Value = serde_json::from_str(lines[0]).unwrap();
        assert_eq!(parsed["client"], "AgentClient Evil");
        assert_eq!(parsed["address"], "https://example.com/ path");
        assert_eq!(parsed["element"]["name"], "Search Box");
        assert_eq!(parsed["typed"], 12);
        assert_eq!(parsed["submit"], true);
        assert_eq!(parsed["ok"], true);
        assert!(parsed.get("text").is_none());
    }

    #[test]
    fn refuses_symlink_and_replaces_world_readable_log() {
        let dir = Scratch::new();
        let target = dir.0.join("secret.txt");
        fs::write(&target, b"untouched").unwrap();
        let log_path = dir.0.join(FILE_NAME);
        symlink(&target, &log_path).unwrap();

        let logger = AuditLogger::new(&dir.0);
        let entry = Entry {
            connection: 1,
            client: "Test",
            tool: "tab_list",
            tab: None,
            address: None,
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        assert!(logger.append(&entry).is_err());
        assert_eq!(fs::read(&target).unwrap(), b"untouched");

        fs::remove_file(&log_path).unwrap();
        fs::write(&log_path, b"old\n").unwrap();
        fs::set_permissions(&log_path, fs::Permissions::from_mode(0o644)).unwrap();

        logger.append(&entry).unwrap();
        let meta = fs::symlink_metadata(&log_path).unwrap();
        assert_eq!(meta.mode() & 0o777, 0o600);
    }

    #[test]
    fn formats_rfc3339_utc_timestamp() {
        let ts = UNIX_EPOCH + Duration::from_millis(1_700_000_000_123);
        let formatted = format_time(ts);
        assert!(formatted.ends_with(".123Z"));
        assert!(formatted.starts_with("2023-11-14T"));
    }

    #[test]
    fn rotates_over_max_bytes_and_replaces_hardlinks() {
        let dir = Scratch::new();
        let logger = AuditLogger::new(&dir.0);

        // Hard link causes replacement so new entries never leak to alias.
        let entry = Entry {
            connection: 1,
            client: "Test",
            tool: "tab_list",
            tab: None,
            address: None,
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        logger.append(&entry).unwrap();
        let alias = dir.0.join("alias.jsonl");
        fs::hard_link(logger.path(), &alias).unwrap();
        assert_eq!(fs::symlink_metadata(logger.path()).unwrap().nlink(), 2);

        let entry2 = Entry {
            connection: 2,
            client: "Test2",
            tool: "tab_open",
            tab: Some(1),
            address: Some("https://example.com/"),
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        logger.append(&entry2).unwrap();
        assert_eq!(fs::symlink_metadata(logger.path()).unwrap().nlink(), 1);
        assert!(!fs::read_to_string(&alias).unwrap().contains("Test2"));

        // Rotation keeps newest whole lines under MAX_BYTES.
        let pad = "a".repeat(400);
        let big = Entry {
            connection: 3,
            client: "Rotator",
            tool: "tab_navigate",
            tab: Some(1),
            address: Some(&format!("https://example.com/{pad}")),
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        // Seed file just below MAX_BYTES.
        let line_bytes = format!("{}\n", line(&big, UNIX_EPOCH)).into_bytes();
        let count = (MAX_BYTES as usize / line_bytes.len()) + 5;
        let mut seed = Vec::with_capacity(count * line_bytes.len());
        for _ in 0..count {
            seed.extend_from_slice(&line_bytes);
        }
        fs::write(logger.path(), &seed).unwrap();
        fs::set_permissions(logger.path(), fs::Permissions::from_mode(0o600)).unwrap();

        let last = Entry {
            connection: 99,
            client: "Newest",
            tool: "tab_close",
            tab: Some(1),
            address: None,
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        logger.append(&last).unwrap();

        let meta = fs::symlink_metadata(logger.path()).unwrap();
        assert!(meta.len() <= MAX_BYTES);
        assert_eq!(meta.mode() & 0o777, 0o600);
        let contents = fs::read_to_string(logger.path()).unwrap();
        assert!(contents.contains("\"connection\":99"));
        for l in contents.lines() {
            let _: serde_json::Value = serde_json::from_str(l).unwrap();
        }
    }

    #[test]
    fn strips_query_fragment_and_userinfo_from_audited_urls() {
        let entry = Entry {
            connection: 7,
            client: "AuditCheck",
            tool: "tab_open",
            tab: Some(1),
            address: Some(
                "https://alice:s3cr3t@app.example.com/callback?code=OAUTH99&token=TOK1#access_token=FRAG2",
            ),
            element: None,
            typed: None,
            submit: None,
            error: None,
        };
        let rendered = line(&entry, UNIX_EPOCH);
        let parsed: serde_json::Value = serde_json::from_str(&rendered).unwrap();
        assert_eq!(parsed["address"], "https://app.example.com/callback");
        assert!(!rendered.contains("s3cr3t"));
        assert!(!rendered.contains("OAUTH99"));
        assert!(!rendered.contains("TOK1"));
        assert!(!rendered.contains("FRAG2"));
    }
}
