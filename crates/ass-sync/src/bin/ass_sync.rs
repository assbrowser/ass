//! Standalone CLI for self-hosted E2EE sync and cross-browser migration.
//!
//! Subcommands:
//!   ass_sync export --state <file> --out <bundle.json>
//!   ass_sync import-chrome --bookmarks <Bookmarks.json> --state <file> [--workspace <name>]
//!   ass_sync import-html --file <bookmarks.html> --state <file> [--workspace <name>]
//!   ass_sync sync --server <host:port> --state <file> --device <id> [--insecure-allow-plaintext-http]
//!   ass_sync status --state <file>

use ass_sync::client::{SyncClient, SyncError, is_loopback_addr};
use ass_sync::crypto::{b64_decode, b64_encode, derive_key, random_bytes, zeroize_bytes};
use ass_sync::spaces::{SpaceConfig, WorkspaceRegistry};
use ass_sync::state::{STATE_FORMAT, Stamp, SyncState};
use ass_sync::transfer::{
    ExportBundle, apply_imports_to_state, import_chromium_bookmarks_json,
    import_netscape_bookmarks_html,
};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::env;
use std::fs::{self, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

const DEFAULT_WORKSPACE: &str = "default";
const DEFAULT_DEVICE_ID: &str = "local";
const DEFAULT_PBKDF2_ITERATIONS: u32 = 600_000;
const MIN_PBKDF2_ITERATIONS: u32 = 100_000;
const MAX_PBKDF2_ITERATIONS: u32 = 5_000_000;

static TMP_SEQ: AtomicU64 = AtomicU64::new(0);

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
struct LocalSyncMeta {
    last_seen_revision: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    salt_b64: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    kdf_iterations: Option<u32>,
}

#[derive(Debug, PartialEq, Eq)]
enum Command {
    Help,
    Version,
    Export {
        state: PathBuf,
        out: PathBuf,
        device: String,
    },
    ImportChrome {
        bookmarks: PathBuf,
        state: PathBuf,
        workspace: String,
        device: String,
    },
    ImportHtml {
        file: PathBuf,
        state: PathBuf,
        workspace: String,
        device: String,
    },
    Sync {
        server: String,
        state: PathBuf,
        device: String,
        allow_insecure_plaintext: bool,
    },
    Status {
        state: PathBuf,
    },
}

fn usage() -> &'static str {
    "\
ass_sync - self-hosted encrypted sync and browser migration CLI

USAGE:
  ass_sync export --state <file> --out <bundle.json>
  ass_sync import-chrome --bookmarks <Bookmarks.json> --state <file> [--workspace <name>]
  ass_sync import-html --file <bookmarks.html> --state <file> [--workspace <name>]
  ass_sync sync --server <host:port> --state <file> --device <id> [--insecure-allow-plaintext-http]
  ass_sync status --state <file>

ENVIRONMENT (for `sync`):
  ASS_SYNC_TOKEN       Bearer token for the sync server (required)
  ASS_SYNC_PASSPHRASE  Vault encryption passphrase (required)
  ASS_SYNC_SALT        Optional explicit KDF salt override (default: random 16-byte per-vault CSPRNG salt)

TRANSPORT:
  Cleartext HTTP is restricted to loopback addresses (127.0.0.1, [::1], localhost) by default.
  For remote servers, tunnel through SSH, WireGuard, or a local TLS proxy, or pass
  --insecure-allow-plaintext-http explicitly if operating on an already-encrypted private network.
"
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().skip(1).collect();
    let cmd = match parse_args(&args) {
        Ok(c) => c,
        Err(msg) => {
            eprintln!("ass_sync: {msg}\n\n{}", usage());
            return ExitCode::FAILURE;
        }
    };

    match run(cmd) {
        Ok(out) => {
            if !out.is_empty() {
                println!("{out}");
            }
            ExitCode::SUCCESS
        }
        Err(err) => {
            eprintln!("ass_sync: {err}");
            ExitCode::FAILURE
        }
    }
}

fn parse_args(args: &[String]) -> Result<Command, String> {
    let Some(first) = args.first() else {
        return Err("missing subcommand".into());
    };

    match first.as_str() {
        "-h" | "--help" | "help" => Ok(Command::Help),
        "-V" | "--version" => Ok(Command::Version),
        "export" => parse_export(&args[1..]),
        "import-chrome" => parse_import_chrome(&args[1..]),
        "import-html" => parse_import_html(&args[1..]),
        "sync" => parse_sync(&args[1..]),
        "status" => parse_status(&args[1..]),
        other => Err(format!("unknown subcommand: {other}")),
    }
}

fn take_flags(args: &[String]) -> Result<Vec<(&str, &str)>, String> {
    let mut pairs = Vec::new();
    let mut i = 0;
    while i < args.len() {
        let arg = args[i].as_str();
        if arg == "-h" || arg == "--help" {
            return Err("help requested".into());
        }
        if let Some((k, v)) = arg.split_once('=') {
            if !k.starts_with("--") || v.is_empty() {
                return Err(format!("invalid argument: {arg}"));
            }
            pairs.push((k, v));
            i += 1;
            continue;
        }
        if !arg.starts_with("--") {
            return Err(format!("unexpected argument: {arg}"));
        }
        let val = args
            .get(i + 1)
            .ok_or_else(|| format!("missing value for {arg}"))?;
        pairs.push((arg, val.as_str()));
        i += 2;
    }
    Ok(pairs)
}

fn parse_export(args: &[String]) -> Result<Command, String> {
    if args.iter().any(|a| a == "-h" || a == "--help") {
        return Ok(Command::Help);
    }
    let mut state: Option<PathBuf> = None;
    let mut out: Option<PathBuf> = None;
    let mut device = String::from(DEFAULT_DEVICE_ID);
    for (k, v) in take_flags(args)? {
        match k {
            "--state" => state = Some(PathBuf::from(v)),
            "--out" => out = Some(PathBuf::from(v)),
            "--device" => device = validate_device_id(v)?,
            other => return Err(format!("unknown flag for export: {other}")),
        }
    }
    Ok(Command::Export {
        state: state.ok_or("export requires --state <file>")?,
        out: out.ok_or("export requires --out <bundle.json>")?,
        device,
    })
}

fn parse_import_chrome(args: &[String]) -> Result<Command, String> {
    if args.iter().any(|a| a == "-h" || a == "--help") {
        return Ok(Command::Help);
    }
    let mut bookmarks: Option<PathBuf> = None;
    let mut state: Option<PathBuf> = None;
    let mut workspace = String::from(DEFAULT_WORKSPACE);
    let mut device = String::from(DEFAULT_DEVICE_ID);
    for (k, v) in take_flags(args)? {
        match k {
            "--bookmarks" => bookmarks = Some(PathBuf::from(v)),
            "--state" => state = Some(PathBuf::from(v)),
            "--workspace" => workspace = validate_non_empty(v, "workspace")?,
            "--device" => device = validate_device_id(v)?,
            other => return Err(format!("unknown flag for import-chrome: {other}")),
        }
    }
    Ok(Command::ImportChrome {
        bookmarks: bookmarks.ok_or("import-chrome requires --bookmarks <Bookmarks.json>")?,
        state: state.ok_or("import-chrome requires --state <file>")?,
        workspace,
        device,
    })
}

fn parse_import_html(args: &[String]) -> Result<Command, String> {
    if args.iter().any(|a| a == "-h" || a == "--help") {
        return Ok(Command::Help);
    }
    let mut file: Option<PathBuf> = None;
    let mut state: Option<PathBuf> = None;
    let mut workspace = String::from(DEFAULT_WORKSPACE);
    let mut device = String::from(DEFAULT_DEVICE_ID);
    for (k, v) in take_flags(args)? {
        match k {
            "--file" => file = Some(PathBuf::from(v)),
            "--state" => state = Some(PathBuf::from(v)),
            "--workspace" => workspace = validate_non_empty(v, "workspace")?,
            "--device" => device = validate_device_id(v)?,
            other => return Err(format!("unknown flag for import-html: {other}")),
        }
    }
    Ok(Command::ImportHtml {
        file: file.ok_or("import-html requires --file <bookmarks.html>")?,
        state: state.ok_or("import-html requires --state <file>")?,
        workspace,
        device,
    })
}

fn parse_sync(args: &[String]) -> Result<Command, String> {
    if args.iter().any(|a| a == "-h" || a == "--help") {
        return Ok(Command::Help);
    }
    let mut server: Option<String> = None;
    let mut state: Option<PathBuf> = None;
    let mut device: Option<String> = None;
    let mut allow_insecure_plaintext = false;

    let mut value_args = Vec::with_capacity(args.len());
    for arg in args {
        if arg == "--insecure-allow-plaintext-http" {
            allow_insecure_plaintext = true;
        } else {
            value_args.push(arg.clone());
        }
    }

    for (k, v) in take_flags(&value_args)? {
        match k {
            "--server" => server = Some(normalize_server_addr(v)?),
            "--state" => state = Some(PathBuf::from(v)),
            "--device" => device = Some(validate_device_id(v)?),
            "--token" | "--passphrase" => {
                return Err(format!(
                    "{k} is not accepted on the CLI; pass ASS_SYNC_TOKEN and ASS_SYNC_PASSPHRASE via environment variables"
                ));
            }
            other => return Err(format!("unknown flag for sync: {other}")),
        }
    }

    let server = server.ok_or("sync requires --server <host:port>")?;
    if !allow_insecure_plaintext && !is_loopback_addr(&server) {
        return Err(format!(
            "refusing cleartext HTTP to non-loopback server '{server}'; tunnel via SSH/WireGuard/local TLS proxy or pass --insecure-allow-plaintext-http"
        ));
    }

    Ok(Command::Sync {
        server,
        state: state.ok_or("sync requires --state <file>")?,
        device: device.ok_or("sync requires --device <id>")?,
        allow_insecure_plaintext,
    })
}

fn parse_status(args: &[String]) -> Result<Command, String> {
    if args.iter().any(|a| a == "-h" || a == "--help") {
        return Ok(Command::Help);
    }
    let mut state: Option<PathBuf> = None;
    for (k, v) in take_flags(args)? {
        match k {
            "--state" => state = Some(PathBuf::from(v)),
            other => return Err(format!("unknown flag for status: {other}")),
        }
    }
    Ok(Command::Status {
        state: state.ok_or("status requires --state <file>")?,
    })
}

fn validate_non_empty(value: &str, name: &str) -> Result<String, String> {
    let trimmed = value.trim();
    if trimmed.is_empty() || trimmed.len() > 128 || trimmed.chars().any(char::is_control) {
        return Err(format!(
            "{name} must be 1..=128 bytes without control characters"
        ));
    }
    Ok(trimmed.to_owned())
}

fn validate_device_id(value: &str) -> Result<String, String> {
    let trimmed = value.trim();
    if trimmed.is_empty() || trimmed.len() > 128 || trimmed.chars().any(char::is_control) {
        return Err("device id must be 1..=128 bytes without control characters".into());
    }
    Ok(trimmed.to_owned())
}

fn normalize_server_addr(raw: &str) -> Result<String, String> {
    let trimmed = raw.trim();
    if trimmed.starts_with("https://") {
        return Err(
            "https:// URLs are not supported natively yet; tunnel via SSH, WireGuard, or a local loopback TLS proxy and pass its loopback host:port".into(),
        );
    }
    let addr = trimmed
        .strip_prefix("http://")
        .unwrap_or(trimmed)
        .trim_end_matches('/');
    if addr.is_empty()
        || addr.contains('/')
        || addr.chars().any(|c| c.is_whitespace() || c.is_control())
        || !addr.contains(':')
    {
        return Err(format!(
            "invalid server address (expected host:port): {raw}"
        ));
    }
    Ok(addr.to_owned())
}

fn run(cmd: Command) -> Result<String, String> {
    match cmd {
        Command::Help => Ok(usage().trim_end().to_owned()),
        Command::Version => Ok(format!("ass_sync {}", env!("CARGO_PKG_VERSION"))),
        Command::Export { state, out, device } => cmd_export(&state, &out, &device),
        Command::ImportChrome {
            bookmarks,
            state,
            workspace,
            device,
        } => cmd_import_chrome(&bookmarks, &state, &workspace, &device),
        Command::ImportHtml {
            file,
            state,
            workspace,
            device,
        } => cmd_import_html(&file, &state, &workspace, &device),
        Command::Sync {
            server,
            state,
            device,
            allow_insecure_plaintext,
        } => cmd_sync(&server, &state, &device, allow_insecure_plaintext),
        Command::Status { state } => cmd_status(&state),
    }
}

fn cmd_export(state_path: &Path, out_path: &Path, device: &str) -> Result<String, String> {
    let state = load_existing_state(state_path)?;
    let exported_ms = now_unix_ms();
    let workspaces = build_workspace_registry(&state, device, exported_ms);
    let live = state.live_tabs();
    let space_count = workspaces.live_spaces().len();
    let tab_count = live.len();

    let bundle = ExportBundle {
        format: STATE_FORMAT,
        exported_ms,
        state,
        workspaces,
    };
    let json = bundle.to_json()?;
    write_bytes_atomic_0600(out_path, json.as_bytes())?;
    Ok(format!(
        "exported {tab_count} tab(s), {space_count} space(s) -> {}",
        out_path.display()
    ))
}

fn cmd_import_chrome(
    bookmarks_path: &Path,
    state_path: &Path,
    workspace: &str,
    device: &str,
) -> Result<String, String> {
    let raw = fs::read_to_string(bookmarks_path)
        .map_err(|e| format!("failed to read {}: {e}", bookmarks_path.display()))?;
    let links = import_chromium_bookmarks_json(&raw)
        .map_err(|e| format!("invalid Chromium bookmarks JSON: {e}"))?;
    import_links_into_state_file(state_path, &links, workspace, device)
}

fn cmd_import_html(
    html_path: &Path,
    state_path: &Path,
    workspace: &str,
    device: &str,
) -> Result<String, String> {
    let bytes =
        fs::read(html_path).map_err(|e| format!("failed to read {}: {e}", html_path.display()))?;
    let html = String::from_utf8_lossy(&bytes);
    let links = import_netscape_bookmarks_html(&html);
    import_links_into_state_file(state_path, &links, workspace, device)
}

fn import_links_into_state_file(
    state_path: &Path,
    links: &[ass_sync::transfer::ImportedLink],
    workspace: &str,
    device: &str,
) -> Result<String, String> {
    let mut state = load_state_or_new(state_path)?;
    let now_ms = next_stamp_ms(&state);
    let added = apply_imports_to_state(&mut state, links, workspace, device, now_ms);
    write_state_atomic(state_path, &state)?;
    let total = state.live_tabs().len();
    Ok(format!(
        "imported {added} bookmark(s) into workspace '{workspace}' ({total} live tab(s) -> {})",
        state_path.display()
    ))
}

fn cmd_sync(
    server: &str,
    state_path: &Path,
    device: &str,
    allow_insecure_plaintext: bool,
) -> Result<String, String> {
    let mut token = env::var("ASS_SYNC_TOKEN")
        .map_err(|_| "ASS_SYNC_TOKEN environment variable is required".to_owned())?;
    if token.is_empty()
        || token.contains('\r')
        || token.contains('\n')
        || token.contains('\0')
        || token.chars().any(char::is_whitespace)
    {
        return Err("ASS_SYNC_TOKEN must be non-empty without whitespace or control chars".into());
    }
    let mut passphrase = env::var("ASS_SYNC_PASSPHRASE")
        .map_err(|_| "ASS_SYNC_PASSPHRASE environment variable is required".to_owned())?;
    if passphrase.is_empty() {
        return Err("ASS_SYNC_PASSPHRASE must not be empty".into());
    }
    let salt_env = env::var("ASS_SYNC_SALT").ok().filter(|s| !s.is_empty());

    let local = load_state_or_new(state_path)?;
    let meta_path = sync_meta_path(state_path);
    let mut meta = load_sync_meta_or_default(&meta_path)?;

    // Fetch raw remote envelope once so we can discover per-vault KDF salt/iterations
    // before deriving the key (without extra round trips).
    let prefetched = SyncClient::fetch_raw_envelope(server, &token, allow_insecure_plaintext)
        .map_err(format_sync_error)?;

    let (salt_bytes, salt_b64, iterations) = if let Some(ref custom_salt) = salt_env {
        let bytes = custom_salt.as_bytes().to_vec();
        let b64 = b64_encode(&bytes);
        let iters = match prefetched.as_ref().and_then(|e| e.kdf_iterations) {
            Some(it) => validate_kdf_iterations(it)?,
            None => meta.kdf_iterations.unwrap_or(DEFAULT_PBKDF2_ITERATIONS),
        };
        (bytes, b64, iters)
    } else if let Some(ref env) = prefetched {
        let remote_salt_b64 = env.salt_b64.clone().ok_or_else(|| {
            "remote vault is missing kdf salt_b64 metadata; set ASS_SYNC_SALT explicitly for legacy vaults".to_owned()
        })?;
        if let Some(ref local_salt) = meta.salt_b64
            && local_salt != &remote_salt_b64
        {
            return Err("remote vault salt_b64 does not match locally pinned vault salt".into());
        }
        let bytes = b64_decode(&remote_salt_b64)
            .map_err(|e| format!("invalid remote vault salt_b64: {e}"))?;
        if bytes.len() < 8 {
            return Err("remote vault salt is shorter than 8 bytes".into());
        }
        let iters = validate_kdf_iterations(
            env.kdf_iterations
                .ok_or_else(|| "remote vault is missing kdf_iterations metadata".to_owned())?,
        )?;
        (bytes, remote_salt_b64, iters)
    } else if let Some(ref local_salt_b64) = meta.salt_b64 {
        let bytes =
            b64_decode(local_salt_b64).map_err(|e| format!("invalid local vault salt_b64: {e}"))?;
        let iters =
            validate_kdf_iterations(meta.kdf_iterations.unwrap_or(DEFAULT_PBKDF2_ITERATIONS))?;
        (bytes, local_salt_b64.clone(), iters)
    } else {
        let fresh = random_bytes::<16>()
            .map_err(|e| format!("failed to generate CSPRNG vault salt: {e}"))?;
        let b64 = b64_encode(&fresh);
        (fresh.to_vec(), b64, DEFAULT_PBKDF2_ITERATIONS)
    };

    let mut key = derive_key(passphrase.as_bytes(), &salt_bytes, iterations);
    let mut pass_bytes = std::mem::take(&mut passphrase).into_bytes();
    zeroize_bytes(&mut pass_bytes);

    let mut client = SyncClient::new_with_options(
        server,
        std::mem::take(&mut token),
        device,
        key,
        allow_insecure_plaintext,
    )
    .map_err(format_sync_error)?;
    zeroize_bytes(&mut key);

    client.set_kdf_metadata(Some(salt_b64.clone()), Some(iterations));
    client.set_last_seen_revision(meta.last_seen_revision);

    let (rev, merged) = client
        .sync_with_prefetched(local, prefetched)
        .map_err(format_sync_error)?;
    write_state_atomic(state_path, &merged)?;

    meta.last_seen_revision = rev;
    meta.salt_b64 = Some(salt_b64);
    meta.kdf_iterations = Some(iterations);
    let meta_json = serde_json::to_vec_pretty(&meta)
        .map_err(|e| format!("failed to serialize sync metadata: {e}"))?;
    write_bytes_atomic_0600(&meta_path, &meta_json)?;

    let live = merged.live_tabs();
    let pinned = live.iter().filter(|t| t.pinned).count();
    Ok(format!(
        "synced revision {rev}: {} live tab(s) ({pinned} pinned) -> {}",
        live.len(),
        state_path.display()
    ))
}

fn validate_kdf_iterations(iters: u32) -> Result<u32, String> {
    if !(MIN_PBKDF2_ITERATIONS..=MAX_PBKDF2_ITERATIONS).contains(&iters) {
        return Err(format!(
            "kdf_iterations {iters} outside safe range {MIN_PBKDF2_ITERATIONS}..={MAX_PBKDF2_ITERATIONS}"
        ));
    }
    Ok(iters)
}

fn sync_meta_path(state_path: &Path) -> PathBuf {
    let name = state_path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("state.json");
    state_path.with_file_name(format!(".{name}.syncmeta.json"))
}

fn load_sync_meta_or_default(path: &Path) -> Result<LocalSyncMeta, String> {
    match fs::read(path) {
        Ok(bytes) => serde_json::from_slice(&bytes)
            .map_err(|e| format!("invalid sync metadata in {}: {e}", path.display())),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(LocalSyncMeta::default()),
        Err(e) => Err(format!("failed to read {}: {e}", path.display())),
    }
}

fn cmd_status(state_path: &Path) -> Result<String, String> {
    let state = load_existing_state(state_path)?;
    Ok(format_status(state_path, &state))
}

/// Strips ANSI escape sequences (CSI/OSC) and ASCII/Unicode control characters before terminal display.
fn sanitize_terminal_text(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let mut chars = input.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\x1b' {
            match chars.peek().copied() {
                Some('[') => {
                    let _ = chars.next();
                    // Skip CSI parameter & intermediate bytes until final byte 0x40..=0x7E.
                    for ch in chars.by_ref() {
                        if ('@'..='~').contains(&ch) {
                            break;
                        }
                    }
                }
                Some(']') => {
                    let _ = chars.next();
                    // Skip OSC until BEL or ST (ESC \).
                    while let Some(ch) = chars.next() {
                        if ch == '\x07' {
                            break;
                        }
                        if ch == '\x1b' && chars.peek() == Some(&'\\') {
                            let _ = chars.next();
                            break;
                        }
                    }
                }
                _ => {}
            }
            continue;
        }
        if !c.is_control() {
            out.push(c);
        }
    }
    out
}

fn format_status(state_path: &Path, state: &SyncState) -> String {
    let live = state.live_tabs();
    let tabs = live.len();
    let pinned = live.iter().filter(|t| t.pinned).count();
    let spaces: BTreeSet<String> = live
        .iter()
        .map(|t| sanitize_terminal_text(&t.workspace))
        .collect();
    let spaces_str = if spaces.is_empty() {
        String::from("none")
    } else {
        spaces.into_iter().collect::<Vec<_>>().join(", ")
    };
    let theme_str = match &state.theme {
        Some(t) => format!(
            "ink={} ground={}",
            sanitize_terminal_text(&t.ink),
            sanitize_terminal_text(&t.ground)
        ),
        None => String::from("unset"),
    };
    format!(
        "state: {}\ntabs: {tabs} (pinned: {pinned})\nspaces: {spaces_str}\ntheme: {theme_str}",
        sanitize_terminal_text(&state_path.display().to_string())
    )
}

fn build_workspace_registry(state: &SyncState, device: &str, now_ms: u64) -> WorkspaceRegistry {
    let mut reg = WorkspaceRegistry::with_default(device, now_ms);
    let names: BTreeSet<&str> = state
        .live_tabs()
        .iter()
        .map(|t| t.workspace.as_str())
        .collect();
    let mut order = 1u32;
    for ws in names {
        if ws == DEFAULT_WORKSPACE {
            continue;
        }
        reg.upsert_space(SpaceConfig {
            id: ws.to_owned(),
            name: ws.to_owned(),
            profile_id: DEFAULT_WORKSPACE.to_owned(),
            order,
            theme: None,
            deleted: false,
            stamp: Stamp::new(now_ms, device),
        });
        order = order.saturating_add(1);
    }
    reg
}

fn load_existing_state(path: &Path) -> Result<SyncState, String> {
    let bytes = fs::read(path).map_err(|e| format!("failed to read {}: {e}", path.display()))?;
    parse_state(&bytes, path)
}

fn load_state_or_new(path: &Path) -> Result<SyncState, String> {
    match fs::read(path) {
        Ok(bytes) => parse_state(&bytes, path),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(SyncState::new()),
        Err(e) => Err(format!("failed to read {}: {e}", path.display())),
    }
}

fn parse_state(bytes: &[u8], path: &Path) -> Result<SyncState, String> {
    let state: SyncState = serde_json::from_slice(bytes)
        .map_err(|e| format!("invalid state JSON in {}: {e}", path.display()))?;
    state
        .validate()
        .map_err(|e| format!("invalid state in {}: {e}", path.display()))?;
    Ok(state)
}

fn write_state_atomic(path: &Path, state: &SyncState) -> Result<(), String> {
    let json =
        serde_json::to_vec_pretty(state).map_err(|e| format!("failed to serialize state: {e}"))?;
    write_bytes_atomic_0600(path, &json)
}

fn ensure_parent_dir_0700(parent: &Path) -> io::Result<()> {
    if parent.exists() {
        return Ok(());
    }
    let mut missing = Vec::new();
    let mut cur = Some(parent);
    while let Some(p) = cur {
        if p.as_os_str().is_empty() || p.exists() {
            break;
        }
        missing.push(p.to_path_buf());
        cur = p.parent();
    }
    missing.reverse();
    for dir in missing {
        match fs::create_dir(&dir) {
            Ok(()) => {
                #[cfg(unix)]
                {
                    use std::os::unix::fs::PermissionsExt;
                    fs::set_permissions(&dir, fs::Permissions::from_mode(0o700))?;
                }
            }
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

fn write_bytes_atomic_0600(path: &Path, bytes: &[u8]) -> Result<(), String> {
    if let Some(parent) = path.parent()
        && !parent.as_os_str().is_empty()
    {
        ensure_parent_dir_0700(parent)
            .map_err(|e| format!("failed to create directory {}: {e}", parent.display()))?;
    }
    let name = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("state.json");
    let seq = TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let rand =
        random_bytes::<8>().map_err(|e| format!("failed to generate temp file suffix: {e}"))?;
    let mut hex = String::with_capacity(16);
    for b in rand {
        use std::fmt::Write as _;
        let _ = write!(&mut hex, "{b:02x}");
    }
    let tmp = path.with_file_name(format!(".{name}.tmp.{}.{seq}.{hex}", std::process::id()));

    let mut opts = OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
    }

    let write_res = (|| -> io::Result<()> {
        let mut file = opts.open(&tmp)?;
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            file.set_permissions(fs::Permissions::from_mode(0o600))?;
        }
        file.write_all(bytes)?;
        file.sync_all()?;
        drop(file);
        fs::rename(&tmp, path)?;
        Ok(())
    })();

    if let Err(err) = write_res {
        let _ = fs::remove_file(&tmp);
        return Err(format!("failed to write {}: {err}", path.display()));
    }
    Ok(())
}

fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

fn next_stamp_ms(state: &SyncState) -> u64 {
    let max_existing = state
        .tabs
        .values()
        .map(|t| t.stamp.updated_ms)
        .chain(state.theme.iter().map(|th| th.stamp.updated_ms))
        .max()
        .unwrap_or(0);
    now_unix_ms().max(max_existing.saturating_add(1))
}

fn format_sync_error(err: SyncError) -> String {
    match err {
        SyncError::Io(e) => format!("network/IO error: {e}"),
        SyncError::Http(code, body) => format!("server returned HTTP {code}: {body}"),
        SyncError::Crypto(msg) => format!("decryption/authentication error: {msg}"),
        SyncError::Codec(msg) => format!("protocol codec error: {msg}"),
        SyncError::InvalidConfig(msg) => format!("configuration error: {msg}"),
        SyncError::Rollback { seen, got } => {
            format!("rollback detected: server returned revision {got}, expected >= {seen}")
        }
        SyncError::TooManyConflicts => {
            "sync aborted after repeated 409 conflicts; retry sync".into()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ass_sync::state::{SyncedTab, ThemeState};

    fn args(items: &[&str]) -> Vec<String> {
        items.iter().map(|s| (*s).to_owned()).collect()
    }

    #[test]
    fn parses_all_subcommands_and_rejects_cli_secrets_and_non_loopback_plaintext() {
        assert_eq!(
            parse_args(&args(&["export", "--state", "s.json", "--out", "b.json"])).unwrap(),
            Command::Export {
                state: PathBuf::from("s.json"),
                out: PathBuf::from("b.json"),
                device: "local".into(),
            }
        );
        // Export validates --device too.
        assert!(
            parse_args(&args(&[
                "export", "--state", "s.json", "--out", "b.json", "--device", "   "
            ]))
            .is_err()
        );
        assert_eq!(
            parse_args(&args(&[
                "import-chrome",
                "--bookmarks",
                "Bookmarks",
                "--state",
                "s.json",
                "--workspace",
                "work"
            ]))
            .unwrap(),
            Command::ImportChrome {
                bookmarks: PathBuf::from("Bookmarks"),
                state: PathBuf::from("s.json"),
                workspace: "work".into(),
                device: "local".into(),
            }
        );
        assert_eq!(
            parse_args(&args(&[
                "import-html",
                "--file",
                "bm.html",
                "--state",
                "s.json"
            ]))
            .unwrap(),
            Command::ImportHtml {
                file: PathBuf::from("bm.html"),
                state: PathBuf::from("s.json"),
                workspace: "default".into(),
                device: "local".into(),
            }
        );
        assert_eq!(
            parse_args(&args(&[
                "sync",
                "--server",
                "http://127.0.0.1:8787/",
                "--state",
                "s.json",
                "--device",
                "mac-1"
            ]))
            .unwrap(),
            Command::Sync {
                server: "127.0.0.1:8787".into(),
                state: PathBuf::from("s.json"),
                device: "mac-1".into(),
                allow_insecure_plaintext: false,
            }
        );
        // Non-loopback cleartext HTTP is rejected by default.
        assert!(
            parse_args(&args(&[
                "sync",
                "--server",
                "http://sync.example.com:8787",
                "--state",
                "s.json",
                "--device",
                "mac-1"
            ]))
            .is_err()
        );
        // Non-loopback cleartext HTTP works only with explicit opt-in flag.
        assert_eq!(
            parse_args(&args(&[
                "sync",
                "--server",
                "http://sync.example.com:8787",
                "--state",
                "s.json",
                "--device",
                "mac-1",
                "--insecure-allow-plaintext-http"
            ]))
            .unwrap(),
            Command::Sync {
                server: "sync.example.com:8787".into(),
                state: PathBuf::from("s.json"),
                device: "mac-1".into(),
                allow_insecure_plaintext: true,
            }
        );
        assert_eq!(
            parse_args(&args(&["status", "--state", "s.json"])).unwrap(),
            Command::Status {
                state: PathBuf::from("s.json"),
            }
        );
        assert!(
            parse_args(&args(&[
                "sync",
                "--server",
                "127.0.0.1:8787",
                "--state",
                "s.json",
                "--device",
                "mac-1",
                "--token",
                "leak"
            ]))
            .is_err()
        );
        assert!(
            parse_args(&args(&[
                "sync",
                "--server",
                "https://sync.example.com",
                "--state",
                "s.json",
                "--device",
                "mac-1"
            ]))
            .is_err()
        );
    }

    #[test]
    fn status_summary_sanitizes_ansi_and_atomic_0600_write_creates_0700_dir() {
        let dir = env::temp_dir().join(format!("ass-sync-cli-unit-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let state_path = dir.join("nested").join("state.json");

        let mut state = SyncState::new();
        state.theme = Some(ThemeState {
            ink: "#ffffff".into(),
            ground: "#000000".into(),
            radius: 10,
            pattern: "honeycomb".into(),
            shape: "round".into(),
            density: 11,
            stamp: Stamp::new(10, "mac-1"),
        });
        state.upsert_tab(SyncedTab {
            id: "t1".into(),
            url: "https://example.com".into(),
            title: "Example".into(),
            pinned: true,
            workspace: "work".into(),
            order: 0,
            deleted: false,
            stamp: Stamp::new(10, "mac-1"),
        });
        state.upsert_tab(SyncedTab {
            id: "t2".into(),
            url: "https://example.org".into(),
            title: "Deleted".into(),
            pinned: true,
            workspace: "archive".into(),
            order: 1,
            deleted: true,
            stamp: Stamp::new(11, "mac-1"),
        });

        write_state_atomic(&state_path, &state).unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = fs::metadata(&state_path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
            let dir_mode = fs::metadata(state_path.parent().unwrap())
                .unwrap()
                .permissions()
                .mode()
                & 0o777;
            assert_eq!(dir_mode, 0o700);
        }

        let summary = format_status(&state_path, &state);
        assert!(summary.contains("tabs: 1 (pinned: 1)"));
        assert!(summary.contains("spaces: work"));
        assert!(!summary.contains("archive"));
        assert!(summary.contains("ink=#ffffff ground=#000000"));

        // Sanitizer strips ANSI CSI/OSC and control characters.
        assert_eq!(sanitize_terminal_text("\x1b[31mred\x1b[0m\r\nok"), "redok");

        let _ = fs::remove_dir_all(&dir);
    }
}
