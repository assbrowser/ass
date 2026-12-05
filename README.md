# ass

Most Chromium-based browsers wrap Chromium in Electron or CEF. That saves a couple of weeks at the start, then costs years fighting sandboxing, extension popups, Touch ID passkeys, and macOS menus from outside the process model. Ass patches Chromium 158 (`158.0.8127.109`, commit `6794c5ec`) straight in C++, Objective-C++, and Rust on Apple Silicon (`arm64`), and pairs it with a self-hostable sync server.

We capitalize **Ass** in UI chrome and prose, and keep lowercase `ass` for CLI commands (`ass`, `ass_mcp`), paths, and `ass://` pages.

## What ships inside `ass.app`

Chrome's Blink, V8, media codecs, extensions, and Seatbelt sandbox stay upstream. Our patches sit under `chromium/patches/`, `webui/`, and four crates in `crates/`.

Every internal UI surface (`ass://start`, `ass://settings`, `ass://theme`, `ass://library`, `ass://agents`, `ass://about`) runs under `trusted-types 'none'` with zero remote fonts or external requests. All colors, borders, hovers, and shadows derive from two stored Space colors, `--ink` and `--ground`, locked to a 7.5:1 contrast floor by `scripts/check-webui-tokens.py`.

On the native side, `AssSidebarView` renders the vertical, right, top-bar, or Compact Hover sidebar (`chrome://ass-chrome/`). On macOS 26 and newer, popovers, modals, Link Peek, the `Cmd+K` Command Bar, and the Compact Hover overlay sit on `NSGlassEffectView`, falling back to `NSVisualEffectView` on macOS 13 through 15. Trackpad horizontal swipes drive a 120 Hz Space carousel while blending Space palettes in OKLab without dropping frames.

Spaces and Profiles map to separate Chromium `StoragePartition` domains in `AssSpacesStore`. Pinned tabs stay dormant in `ass.tabs.pinned` with zero background renderer memory until clicked, while `AssChromeMessageHandler` reads live TLS and QUIC parameters (`X25519MLKEM768`, `ML-KEM-1024`, certificate identity) straight from `NavigationEntry::GetSSL()`.

For automation, flipping `Agents > Allow Agents` in the menu bar spins up `AssAgentService` linked to `crates/ass-agent` over a 15-function C ABI. It listens on a mode `0600` Unix socket (`agent.sock`) and exposes 30 MCP `2025-11-25` tools over async UI-thread CDP. Agent tabs run inside an isolated `ass-agent` partition, password/payment/file controls stay redacted, and risky clicks or cross-Space cookie handoffs wait on a 500 ms dead-time approval card. Outside the app bundle, the `ass` CLI handles `ass mcp`, headless `ass worker` pools, localhost `ass serve` HTTP/CDP proxies, and zero-token `ass replay` scripts.

Two more Rust crates round out the stack. `crates/ass-perf` filters command-line switches at `ChromeMainDelegate::BasicStartupComplete`, runs bang/clean-URL rules, and governs tab discarding. `crates/ass-sync` encrypts Spaces, pins, and themes locally with ChaCha20-Poly1305 (Argon2id 64 MiB key wrapping in Vault v2, or 600,000-round PBKDF2 in the standalone CLI) for self-hosting with `ass_sync_server` under `deploy/`.

## Building and verifying on macOS arm64

To build the browser, you need an external APFS SSD with at least 160 GB free, 10 GB free on your boot volume, and full `Xcode.app` (Command Line Tools alone won't pass `gn gen`).

Fetch pinned Chromium `158.0.8127.109` onto the SSD:

```sh
chromium/bootstrap.sh /Volumes/<SSD>/ass-chromium
```

Apply the patches and compile the standalone `ass` and `ass_mcp` Rust binaries first (the signing script bundles `target/release/ass` inside `ass.app/Contents/Helpers/ass`):

```sh
chromium/patches/apply.sh /Volumes/<SSD>/ass-chromium/chromium/src
python3 chromium/patches/wire_chromium.py /Volumes/<SSD>/ass-chromium/chromium/src
cargo build --release --locked --bins
```

Compile Chromium, sign the bundle, and install to `target/release/ass.app`:

```sh
PATH="/Volumes/<SSD>/ass-chromium/depot_tools:$PATH" autoninja -C /Volumes/<SSD>/ass-chromium/chromium/src/out/Release chrome
chromium/sign-mac.sh /Volumes/<SSD>/ass-chromium/chromium/src/out/Release/ass.app
ASS_INSTALL_SRC=/Volumes/<SSD>/ass-chromium/chromium/src/out/Release/ass.app ./scripts/install.sh
```

Run the eight-stage offline gate (Rust `fmt`, `clippy -D warnings`, locked tests across all four crates, syntax/JSON checks, WebUI token/CSP validation, patch dry-run, and Swift/Python script tests):

```sh
./scripts/verify-all.sh
```

Once `target/release/ass.app` is installed, `./scripts/verify-baseline.sh` checks DOM/IPC parity, locks 52 Light/Dark/Private WindowServer and CDP renders, and runs six interactive browser suites.

## Docs and license

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for process boundaries, Liquid Glass, Compact Hover, Space blending, and the agent stack, [docs/DESIGN.md](docs/DESIGN.md) for the two-color token math and dot-art engine, and [docs/SELF_HOSTING.md](docs/SELF_HOSTING.md) plus [deploy/](deploy/) for sync server setup. Contributor workflow lives in [CONTRIBUTING.md](CONTRIBUTING.md), security boundaries and disclosure live in [SECURITY.md](SECURITY.md), and the codebase is licensed under BSD 3-Clause ([LICENSE](LICENSE)). Upstream Chromium code keeps its own licenses.
