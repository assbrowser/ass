# Security Model and Reporting

We don't turn off Chromium's sandbox to make a UI trick or an agent feature work. Every security rule in Ass stays inside standard process isolation, signed macOS entitlements, and explicit human consent.

## Process and sandbox rules

Ass runs across Chromium's normal multi-process boundary. The main browser app (`ass.app/Contents/MacOS/ass`) owns windows, `TabStripModel`, profile prefs, Space storage, WebUI handlers, and `AssAgentService`. Helper apps inside `Contents/Frameworks/ass Framework.framework/Versions/Current/Helpers/` run under Chromium's macOS Seatbelt sandbox. Release builds block `--no-sandbox`, `--no-zygote`, `--single-process`, and `--disable-web-security`.

`chromium/sign-mac.sh` signs release bundles inside-out using Hardened Runtime and Developer ID timestamps. Only the Renderer and GPU helpers carry `chromium/entitlements/helper-jit.plist`. The main app binary never gets JIT or `disable-library-validation` entitlements.

At launch, `ChromeMainDelegate::BasicStartupComplete` sends `argv` through `crates/ass-perf/src/switches.rs`. `PolicyOptions::release()` runs a default-deny filter before Chromium reads any flags. It drops remote debug switches, `--use-mock-keychain`, `--headless`, `--disable-features`, `--load-extension`, and custom `--browser-subprocess-path` flags, then adds Ass's own de-bloat flags (`DEBLOAT_FLAGS` and `DEBLOAT_DISABLED_FEATURES`).

All `ass://*` and `chrome://ass-*` pages load under strict CSP in `ass_data_sources.cc`. We set `default-src 'none'`, `script-src 'self' chrome://ass-resources`, `style-src 'self' chrome://ass-resources`, `connect-src 'none'`, `object-src 'none'`, `frame-ancestors 'none'`, and `trusted-types 'none'`. On every CI push, `scripts/check-webui-tokens.py` scans WebUI HTML and SVG files and fails the build if it sees inline scripts, `style=` attributes, `<foreignObject>`, or `javascript:` links.

## Local agent socket (`agent.sock`) and MCP rules

Agent control starts off (`ass.agent.enabled = false`). When you enable `Agents > Allow Agents`, `AssAgentService` starts for that profile and opens a mode `0600` Unix socket named `agent.sock`. macOS limits `sockaddr_un::sun_path` to 103 bytes, so long profile paths fall back to a short `/tmp` socket path saved in `~/.config/ass/runtime.json` with `O_NOFOLLOW`, mode `0600`, and `flock`.

When a local tool connects to the socket, `AssAgentService` checks same-UID ownership with `getpeereid` and looks up the caller path via `LOCAL_PEERPID` and `proc_pidpath`. The sidebar approval prompt shows that cleaned binary path. One quirk to know: if you approve a shared runtime like `python` or `node`, other same-UID scripts run by that same binary share the in-memory grant until you click Stop All or quit Ass.

Agent tabs open inside a separate `ass-agent` storage partition by default. Calling `space_create` always creates a fresh `ass-agent` partition and blocks attempts to attach personal profiles or turn on `allow_agents` on other Spaces. Before network requests or 302 redirects go out, `AssAgentNavigationThrottle` checks scope (`this_tab`, `localhost`, or `full_session`) and per-client domain allowlists. Click occlusion checks, `tab_read` text pulls, and key guards run inside `Page.createIsolatedWorld`, so page scripts that rewrite DOM prototypes can't spoof them.

Password, OTP, payment, and `<input type="file">` fields fail closed and return `[the person fills this]`. Risky clicks, `submit: true` typing, Enter or Space submits, WebMCP calls, and `session_handoff_request` cookie moves wait behind a 500 ms Sidebar Approval Card (and fail closed in headless `--ass-headless` workers). When you approve a cookie move, C++ copies unpartitioned cookies straight through `StoragePartition::GetCookieManagerForBrowserProcess()`. Raw cookies never cross the socket and never enter `ass-agent-log.jsonl`.

Running `ass serve` binds strictly to `127.0.0.1`, never `0.0.0.0`. It checks a 256-bit `getentropy` bearer token in constant time, returns `403` if a request sends an `Origin` header or non-loopback `Host` header, caps open sockets at 16, and limits `/json/list` and `/cdp/<tab_id>` to approved Agent Space tabs. `tab_cdp` stays off on desktop by default and never runs on shared user tabs.

## Post-quantum transport, updates, and sync

Chromium 158 enables `X25519MLKEM768` out of the box, and `AssChromeMessageHandler` reads live `NavigationEntry::GetSSL()` data into the Site Popover so Key Exchange (`X25519MLKEM768` or `ML-KEM-1024`) shows up separately from Site Identity. When you switch on Strict Post-Quantum Mode in `ass://settings`, Ass doesn't strip classical curves out of the TLS `ClientHello` because doing that makes every strict browser stick out as a unique fingerprint target on the wire. Instead, `ClientHello` matches Chrome byte for byte, and `HttpNetworkTransaction::DoConnectedCallback()` kills non-PQ connections before a single HTTP byte leaves the socket. CNSA 2.0 prefers `ML-KEM-1024` and `AES-256-GCM`.

Checks against `updates.assbrowser.com` run only when you click Check for updates in `ass://settings`, never at launch. Update files must pass both BoringSSL `ML-DSA-87` (FIPS 204) and `SLH-DSA-SHAKE-256f` (FIPS 205) checks under context `ass-update-manifest-v1`, monotonic epoch anti-rollback, and matching SHA-256 hashes. While production offline root keys aren't pinned yet in `LoadActiveTrustRoot`, normal builds return `trust_root_unprovisioned` and fail closed rather than trusting unsigned data.

For self-hosted sync, `crates/ass-sync` encrypts browser state locally with ChaCha20-Poly1305. Browser Sync uses Vault v2 (a random 256-bit vault key sealed with 64 MiB Argon2id in AEAD AAD, plus QR and `ass-pair://v1` 6-digit SAS pairing), while the `ass_sync` CLI uses Vault v1 (`600,000` PBKDF2-HMAC-SHA256 rounds) over loopback HTTP.

## Reporting a bug

Report security bugs privately through GitHub Security Advisories on this repo instead of opening a public issue. Include the commit SHA, macOS version, steps or an `ASS_TEST_WINDOW=invisible` repro script, and the failing boundary (sandbox, `agent.sock`, CSP, or sync and update crypto). We keep reports private until a fix and signed build ship.
