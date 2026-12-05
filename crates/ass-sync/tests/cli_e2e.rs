use ass_sync::client::{CIPHER_NAME, envelope_aad};
use ass_sync::crypto::{b64_encode, derive_key, random_bytes, seal};
use ass_sync::server::SyncServer;
use ass_sync::state::{Stamp, SyncState, SyncedTab, ThemeState};
use ass_sync::transfer::ExportBundle;
use ass_sync::vault::{PutRequest, VAULT_FORMAT, VaultEnvelope, VaultStore};
use std::fs;
use std::io::{BufRead, BufReader};
use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::thread;

const ASS_SYNC_BIN: &str = env!("CARGO_BIN_EXE_ass_sync");
const ASS_SYNC_SERVER_BIN: &str = env!("CARGO_BIN_EXE_ass_sync_server");
const TEST_TOKEN: &str = "e2e-test-sync-token-2026";
const TEST_PASS: &str = "correct-horse-battery-staple-2026";
const TEST_409_SALT: &str = "e2e-test-409-salt-2026";

static TEST_SEQ: AtomicU64 = AtomicU64::new(0);

struct TempDir {
    path: PathBuf,
}

impl TempDir {
    fn new(prefix: &str) -> Self {
        let seq = TEST_SEQ.fetch_add(1, Ordering::Relaxed);
        let path = std::env::temp_dir().join(format!("{prefix}-{}-{seq}", std::process::id()));
        let _ = fs::remove_dir_all(&path);
        fs::create_dir_all(&path).unwrap();
        Self { path }
    }

    fn path(&self) -> &Path {
        &self.path
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.path);
    }
}

struct ServerGuard {
    child: Child,
    addr: String,
    _drain: Option<thread::JoinHandle<()>>,
}

impl ServerGuard {
    fn spawn(vault_dir: &Path, token: &str) -> Self {
        let mut child = Command::new(ASS_SYNC_SERVER_BIN)
            .args(["--bind", "127.0.0.1:0", "--data"])
            .arg(vault_dir)
            .env("ASS_SYNC_TOKEN", token)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .spawn()
            .expect("spawn ass_sync_server");

        let stderr = child.stderr.take().expect("server stderr");
        let mut reader = BufReader::new(stderr);
        let mut line = String::new();
        reader.read_line(&mut line).expect("read server bind line");

        let prefix = "ass_sync_server: listening on http://";
        let rest = line
            .strip_prefix(prefix)
            .unwrap_or_else(|| panic!("unexpected server startup output: {line:?}"));
        let addr = rest
            .split_whitespace()
            .next()
            .expect("bound address")
            .to_owned();

        let drain = thread::spawn(move || {
            let mut sink = String::new();
            let _ = std::io::Read::read_to_string(&mut reader, &mut sink);
        });

        Self {
            child,
            addr,
            _drain: Some(drain),
        }
    }
}

impl Drop for ServerGuard {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        if let Some(h) = self._drain.take() {
            let _ = h.join();
        }
    }
}

fn run_cli(args: &[&str], envs: &[(&str, &str)]) -> Output {
    let mut cmd = Command::new(ASS_SYNC_BIN);
    cmd.args(args);
    cmd.env_remove("ASS_SYNC_TOKEN");
    cmd.env_remove("ASS_SYNC_PASSPHRASE");
    cmd.env_remove("ASS_SYNC_SALT");
    for &(k, v) in envs {
        cmd.env(k, v);
    }
    cmd.output().expect("execute ass_sync")
}

#[cfg(unix)]
fn assert_mode_0600(path: &Path) {
    use std::os::unix::fs::PermissionsExt;
    let mode = fs::metadata(path).unwrap().permissions().mode() & 0o777;
    assert_eq!(mode, 0o600, "expected 0600 on {}", path.display());
}

#[test]
fn two_device_cli_import_sync_status_and_export_e2e() {
    let tmp = TempDir::new("ass-sync-cli-e2e");
    let vault_dir = tmp.path().join("vault");
    let server = ServerGuard::spawn(&vault_dir, TEST_TOKEN);

    let bookmarks_json = tmp.path().join("Bookmarks.json");
    fs::write(
        &bookmarks_json,
        r#"{
          "roots": {
            "bookmark_bar": {
              "type": "folder",
              "name": "Bookmarks Bar",
              "children": [
                {"type": "url", "name": "Example Chrome", "url": "https://example.org/chrome-bookmark"},
                {"type": "url", "name": "Docs RS", "url": "https://docs.rs/ass-browser"},
                {"type": "url", "name": "Ignore JS", "url": "javascript:alert(1)"}
              ]
            }
          }
        }"#,
    )
    .unwrap();

    let dev1_state = tmp.path().join("device1").join("state.json");
    let out = run_cli(
        &[
            "import-chrome",
            "--bookmarks",
            bookmarks_json.to_str().unwrap(),
            "--state",
            dev1_state.to_str().unwrap(),
            "--workspace",
            "work",
        ],
        &[],
    );
    assert!(
        out.status.success(),
        "import-chrome failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("imported 2 bookmark(s)"));
    assert!(stdout.contains("workspace 'work'"));
    #[cfg(unix)]
    assert_mode_0600(&dev1_state);

    let out = run_cli(&["status", "--state", dev1_state.to_str().unwrap()], &[]);
    assert!(out.status.success());
    let status1 = String::from_utf8_lossy(&out.stdout);
    assert!(status1.contains("tabs: 2 (pinned: 2)"), "{status1}");
    assert!(status1.contains("spaces: work"), "{status1}");
    assert!(status1.contains("theme: unset"), "{status1}");

    // Device 1 syncs to server -> revision 1.
    let out = run_cli(
        &[
            "sync",
            "--server",
            &server.addr,
            "--state",
            dev1_state.to_str().unwrap(),
            "--device",
            "mac-1",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
        ],
    );
    assert!(
        out.status.success(),
        "device 1 sync failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).contains("synced revision 1"));

    // Vault on disk must contain zero plaintext URLs, titles, or workspace names.
    let vault_path = vault_dir.join("vault.json");
    #[cfg(unix)]
    assert_mode_0600(&vault_path);
    let vault_disk = fs::read_to_string(&vault_path).unwrap();
    assert!(vault_disk.contains("chacha20-poly1305-rfc8439"));
    assert!(
        vault_disk.contains("\"salt_b64\""),
        "new vault must persist per-vault random salt_b64: {vault_disk}"
    );
    assert!(
        vault_disk.contains("\"kdf_iterations\":600000"),
        "new vault must persist kdf_iterations=600000: {vault_disk}"
    );
    for secret_str in [
        "example.org",
        "chrome-bookmark",
        "docs.rs",
        "Example Chrome",
    ] {
        assert!(
            !vault_disk.contains(secret_str),
            "vault leaked plaintext {secret_str}: {vault_disk}"
        );
    }

    // Device 2 imports Netscape HTML bookmarks and sets a 2-color monochrome theme.
    let bookmarks_html = tmp.path().join("bookmarks.html");
    fs::write(
        &bookmarks_html,
        r#"<!DOCTYPE NETSCAPE-Bookmark-file-1>
        <DL><p>
          <DT><A HREF="https://news.ycombinator.com/">Hacker News</A>
          <DT><A HREF="file:///etc/passwd">Local File</A>
        </DL>"#,
    )
    .unwrap();

    let dev2_state = tmp.path().join("device2").join("state.json");
    let out = run_cli(
        &[
            "import-html",
            "--file",
            bookmarks_html.to_str().unwrap(),
            "--state",
            dev2_state.to_str().unwrap(),
            "--workspace",
            "reading",
        ],
        &[],
    );
    assert!(
        out.status.success(),
        "import-html failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).contains("imported 1 bookmark(s)"));
    #[cfg(unix)]
    assert_mode_0600(&dev2_state);

    let mut st2: SyncState = serde_json::from_slice(&fs::read(&dev2_state).unwrap()).unwrap();
    st2.theme = Some(ThemeState {
        ink: "#ffffff".into(),
        ground: "#000000".into(),
        radius: 10,
        pattern: "honeycomb".into(),
        shape: "round".into(),
        density: 11,
        stamp: Stamp::new(9_000_000_000_000, "mac-2"),
    });
    fs::write(&dev2_state, serde_json::to_vec_pretty(&st2).unwrap()).unwrap();

    // Device 2 syncs -> pulls Device 1, merges, pushes revision 2.
    let out = run_cli(
        &[
            "sync",
            "--server",
            &server.addr,
            "--state",
            dev2_state.to_str().unwrap(),
            "--device",
            "mac-2",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
        ],
    );
    assert!(
        out.status.success(),
        "device 2 sync failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).contains("synced revision 2"));
    #[cfg(unix)]
    assert_mode_0600(&dev2_state);

    let vault_disk_2 = fs::read_to_string(&vault_path).unwrap();
    for secret_str in [
        "example.org",
        "news.ycombinator.com",
        "Hacker News",
        "#ffffff",
        "#000000",
    ] {
        assert!(
            !vault_disk_2.contains(secret_str),
            "vault leaked plaintext {secret_str}: {vault_disk_2}"
        );
    }

    let out = run_cli(&["status", "--state", dev2_state.to_str().unwrap()], &[]);
    assert!(out.status.success());
    let status2 = String::from_utf8_lossy(&out.stdout);
    assert!(status2.contains("tabs: 3 (pinned: 3)"), "{status2}");
    assert!(status2.contains("spaces: reading, work"), "{status2}");
    assert!(
        status2.contains("theme: ink=#ffffff ground=#000000"),
        "{status2}"
    );

    // Device 1 syncs again -> pulls Device 2's bookmark and theme.
    let out = run_cli(
        &[
            "sync",
            "--server",
            &server.addr,
            "--state",
            dev1_state.to_str().unwrap(),
            "--device",
            "mac-1",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
        ],
    );
    assert!(out.status.success());
    assert!(String::from_utf8_lossy(&out.stdout).contains("synced revision 3"));

    let out = run_cli(&["status", "--state", dev1_state.to_str().unwrap()], &[]);
    assert!(out.status.success());
    let status1_after = String::from_utf8_lossy(&out.stdout);
    assert!(
        status1_after.contains("tabs: 3 (pinned: 3)"),
        "{status1_after}"
    );
    assert!(
        status1_after.contains("spaces: reading, work"),
        "{status1_after}"
    );
    assert!(
        status1_after.contains("theme: ink=#ffffff ground=#000000"),
        "{status1_after}"
    );

    // Export portable bundle and validate contents.
    let bundle_path = tmp.path().join("bundle.json");
    let out = run_cli(
        &[
            "export",
            "--state",
            dev1_state.to_str().unwrap(),
            "--out",
            bundle_path.to_str().unwrap(),
        ],
        &[],
    );
    assert!(
        out.status.success(),
        "export failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    #[cfg(unix)]
    assert_mode_0600(&bundle_path);

    let bundle = ExportBundle::from_json(&fs::read_to_string(&bundle_path).unwrap()).unwrap();
    assert_eq!(bundle.state.live_tabs().len(), 3);
    assert!(bundle.workspaces.spaces.contains_key("work"));
    assert!(bundle.workspaces.spaces.contains_key("reading"));

    // Wrong passphrase must fail decryption and not write local state.
    let bad_state = tmp.path().join("bad_device.json");
    let out = run_cli(
        &[
            "sync",
            "--server",
            &server.addr,
            "--state",
            bad_state.to_str().unwrap(),
            "--device",
            "mac-evil",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", "wrong-passphrase"),
        ],
    );
    assert!(!out.status.success());
    assert!(!bad_state.exists());
}

#[test]
fn sync_resolves_409_conflict_automatically() {
    let tmp = TempDir::new("ass-sync-cli-409");
    let vault_dir = tmp.path().join("vault");
    let store = VaultStore::new(&vault_dir).unwrap();
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let server = Arc::new(SyncServer::new(store, TEST_TOKEN.into()));
    let srv = Arc::clone(&server);

    // Pre-compute the concurrent racer's rev-1 envelope BEFORE starting the CLI so debug-mode
    // PBKDF2 derivation never causes a socket timeout between GET #1 and PUT #1.
    let key = derive_key(TEST_PASS.as_bytes(), TEST_409_SALT.as_bytes(), 600_000);
    let mut racer_state = SyncState::new();
    racer_state.upsert_tab(SyncedTab {
        id: "racer-tab".into(),
        url: "https://concurrent-device.test".into(),
        title: "Concurrent".into(),
        pinned: true,
        workspace: "default".into(),
        order: 0,
        deleted: false,
        stamp: Stamp::new(100, "mac-racer"),
    });
    let nonce = random_bytes::<12>().unwrap();
    let pt = serde_json::to_vec(&racer_state).unwrap();
    let mut racer_env = VaultEnvelope {
        format: VAULT_FORMAT,
        revision: 1,
        updated_ms: 100,
        device_id: "mac-racer".into(),
        cipher: CIPHER_NAME.into(),
        salt_b64: Some(b64_encode(TEST_409_SALT.as_bytes())),
        kdf_iterations: Some(600_000),
        kdf: None,
        kdf_memory_kib: None,
        kdf_parallelism: None,
        wrapped_key_nonce_b64: None,
        wrapped_key_b64: None,
        nonce_b64: b64_encode(&nonce),
        ciphertext_b64: String::new(),
    };
    let aad = envelope_aad(&racer_env);
    racer_env.ciphertext_b64 = b64_encode(&seal(&key, &nonce, &aad, &pt));

    // Intercept the sync sequence deterministically:
    // 1. CLI sends GET /v1/vault -> gets 404 (expected_revision = 0).
    // 2. Concurrent client writes revision 1 before CLI's first PUT arrives.
    // 3. CLI sends PUT (expected_revision = 0) -> receives 409 Conflict.
    // 4. CLI sends GET /v1/vault -> pulls revision 1 and merges.
    // 5. CLI sends PUT (expected_revision = 1) -> receives 200 OK (revision 2).
    let srv_vault = vault_dir.clone();
    let handle = thread::spawn(move || {
        // 1. Initial GET from CLI (returns 404).
        let (stream, _) = listener.accept().unwrap();
        srv.handle(stream).unwrap();

        // 2. Concurrent device writes revision 1 directly to VaultStore before CLI's PUT is accepted.
        let racer_store = VaultStore::new(&srv_vault).unwrap();
        let stored = racer_store
            .put(PutRequest {
                expected_revision: 0,
                envelope: racer_env,
            })
            .unwrap();
        assert_eq!(stored.revision, 1);

        // 3-5. CLI PUT (409) -> GET (200 rev 1) -> PUT (200 rev 2).
        for _ in 0..3 {
            let (s, _) = listener.accept().unwrap();
            srv.handle(s).unwrap();
        }
    });

    let dev_state = tmp.path().join("cli-device.json");
    let mut local = SyncState::new();
    local.upsert_tab(SyncedTab {
        id: "cli-tab".into(),
        url: "https://cli-device.test".into(),
        title: "CLI".into(),
        pinned: true,
        workspace: "work".into(),
        order: 0,
        deleted: false,
        stamp: Stamp::new(200, "mac-cli"),
    });
    fs::write(&dev_state, serde_json::to_vec_pretty(&local).unwrap()).unwrap();

    let out = run_cli(
        &[
            "sync",
            "--server",
            &addr.to_string(),
            "--state",
            dev_state.to_str().unwrap(),
            "--device",
            "mac-cli",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
            ("ASS_SYNC_SALT", TEST_409_SALT),
        ],
    );
    handle.join().unwrap();

    assert!(
        out.status.success(),
        "409 conflict sync failed: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("synced revision 2"), "{stdout}");
    assert!(stdout.contains("2 live tab(s)"), "{stdout}");

    let status_out = run_cli(&["status", "--state", dev_state.to_str().unwrap()], &[]);
    assert!(status_out.status.success());
    let status = String::from_utf8_lossy(&status_out.stdout);
    assert!(status.contains("tabs: 2 (pinned: 2)"), "{status}");
    assert!(status.contains("spaces: default, work"), "{status}");
}

#[test]
fn cli_rejects_missing_secrets_and_missing_state_files() {
    let tmp = TempDir::new("ass-sync-cli-err");
    let missing = tmp.path().join("missing.json");

    let out = run_cli(&["status", "--state", missing.to_str().unwrap()], &[]);
    assert!(!out.status.success());

    let out = run_cli(
        &[
            "sync",
            "--server",
            "127.0.0.1:8787",
            "--state",
            missing.to_str().unwrap(),
            "--device",
            "mac-1",
        ],
        &[("ASS_SYNC_TOKEN", TEST_TOKEN)],
    );
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("ASS_SYNC_PASSPHRASE"));
}

#[test]
fn server_healthcheck_passes_when_running_and_fails_when_closed() {
    let tmp = TempDir::new("ass-sync-healthcheck");
    let vault_dir = tmp.path().join("vault");
    let server = ServerGuard::spawn(&vault_dir, TEST_TOKEN);

    let ok = Command::new(ASS_SYNC_SERVER_BIN)
        .args(["--healthcheck", "--bind", &server.addr])
        .output()
        .expect("run ass_sync_server --healthcheck");
    assert!(
        ok.status.success(),
        "healthcheck failed against {}: {}",
        server.addr,
        String::from_utf8_lossy(&ok.stderr)
    );

    let addr = server.addr.clone();
    drop(server);

    let fail = Command::new(ASS_SYNC_SERVER_BIN)
        .args(["--healthcheck", "--bind", &addr])
        .output()
        .expect("run ass_sync_server --healthcheck on closed port");
    assert!(!fail.status.success());

    // CLI --token flag on ass_sync_server must be rejected.
    let bad_cli = Command::new(ASS_SYNC_SERVER_BIN)
        .args(["--token", "secret-token-should-be-rejected"])
        .output()
        .expect("run ass_sync_server --token");
    assert!(!bad_cli.status.success());
    assert!(String::from_utf8_lossy(&bad_cli.stderr).contains("ASS_SYNC_TOKEN"));
}

#[test]
fn independent_vaults_generate_unique_per_vault_random_salts() {
    let tmp = TempDir::new("ass-sync-unique-salt");
    let v1 = tmp.path().join("vault1");
    let v2 = tmp.path().join("vault2");
    let s1 = ServerGuard::spawn(&v1, TEST_TOKEN);
    let s2 = ServerGuard::spawn(&v2, TEST_TOKEN);

    let st1 = tmp.path().join("s1.json");
    let st2 = tmp.path().join("s2.json");

    let out1 = run_cli(
        &[
            "sync",
            "--server",
            &s1.addr,
            "--state",
            st1.to_str().unwrap(),
            "--device",
            "dev-1",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
        ],
    );
    assert!(
        out1.status.success(),
        "vault 1 sync failed: {}",
        String::from_utf8_lossy(&out1.stderr)
    );

    let out2 = run_cli(
        &[
            "sync",
            "--server",
            &s2.addr,
            "--state",
            st2.to_str().unwrap(),
            "--device",
            "dev-2",
        ],
        &[
            ("ASS_SYNC_TOKEN", TEST_TOKEN),
            ("ASS_SYNC_PASSPHRASE", TEST_PASS),
        ],
    );
    assert!(
        out2.status.success(),
        "vault 2 sync failed: {}",
        String::from_utf8_lossy(&out2.stderr)
    );

    let env1: VaultEnvelope =
        serde_json::from_slice(&fs::read(v1.join("vault.json")).unwrap()).unwrap();
    let env2: VaultEnvelope =
        serde_json::from_slice(&fs::read(v2.join("vault.json")).unwrap()).unwrap();
    assert!(env1.salt_b64.is_some());
    assert!(env2.salt_b64.is_some());
    assert_ne!(
        env1.salt_b64, env2.salt_b64,
        "independent vaults must not share a static salt"
    );
    assert_eq!(env1.kdf_iterations, Some(600_000));
    assert_eq!(env2.kdf_iterations, Some(600_000));
}
