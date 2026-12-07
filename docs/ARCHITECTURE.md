# ass Architecture and Codebase Map

Wrapping Chromium in an out-of-process shell leaves you fighting focus, sandboxing, extensions, and macOS menus from the outside. Patching Chromium directly hurts during upstream rebases, and fixes almost everything else. Ass builds straight onto Chromium `158.0.8127.109` (commit `6794c5ec`, macOS `arm64`) with C++, Objective-C++, and four Rust crates.

## Process and sandbox layout

The main browser app (`ass.app/Contents/MacOS/ass`) runs unsandboxed by OS design. It owns window chrome, `TabStripModel`, Spaces and Pins state, WebUI handlers, prefs, and `AssAgentService` (`agent.sock`). Helper bundles inside `ass Framework.framework/Versions/Current/Helpers/` run Blink and V8 renderers, GPU compositing, Network Service, and Storage Service inside Chromium's Seatbelt sandbox. Outside the bundle, `ass` and `ass_mcp` (`crates/ass-mcp`) connect stdio MCP clients, headless workers, and loopback HTTP proxies to `agent.sock`.

Release builds never pass `--no-sandbox`. Every `chrome://ass-*` and `ass://*` origin sets `default-src 'none'`, `script-src 'self' chrome://ass-resources`, `style-src 'self' chrome://ass-resources`, `connect-src 'none'`, `object-src 'none'`, `frame-ancestors 'none'`, and `trusted-types 'none'`.

## Chromium 158 patch points (`chromium/`)

`chromium/bootstrap.sh` clones the pinned Chromium 158 tag onto an external APFS SSD and checks `HEAD` against `chromium/COMMIT` before running hooks. `chromium/args.gn` covers local builds, while `chromium/args.official.gn` turns on Clang PGO and ThinLTO. Both leave `enable_rust = true`, `proprietary_codecs = true`, and `enable_extensions = true` active while stripping Google API keys, RLZ, remoting, and reporting.

`chromium/patches/apply.sh` copies `ass_agent`, `ass_sidebar`, and `ass_webui` into `chrome/browser/`, then symlinks `crates/ass-*`, `design/tokens.css`, and `webui/` into the Chromium tree. `chromium/patches/wire_chromium.py` patches stock Chromium 158 files idempotently:
- `HandleAssURLRewrite` and `HandleAssURLReverse` wire `ass://` routes (`start`, `chrome`, `cmdk`, `library`, `settings`, `theme`, `about`, `agents`, `welcome`, `extensions`, `history`, `downloads`, `popover`).
- `BrowserView` and `BrowserViewTabbedLayoutImpl` mount `AssSidebarView` (left, right, top bar, or Compact Hover), push-sliding `AssLibraryView`, and inset 10 px rounded `MultiContentsView` viewports.
- `SessionServiceBase` skips pinned tabs (`ass.tabs.pinned`) and shifts `selected_tab_index` so pins stay dormant with zero renderer memory until you click them. `SpaceTabUserData` tags normal tabs with `ass.space` in SNSS session files.
- Startup crash guards protect stripped stock views (`AppMenuButton::GetAnchor()` null and drawn checks, disabled `SessionCrashedBubble`, `RelaunchRecommendedBubbleView`, and `ScheduledRestartBubbleView`), while lowercase `ass` strings replace Chrome branding across menus and locale files.

`chromium/sign-mac.sh` signs libraries, helper executables, `Contents/Helpers/ass`, and helper `.app` bundles inside-out. Only Renderer and GPU helpers take `helper-jit.plist`. Passing `--release` requires Developer ID timestamps and Hardened Runtime.

## Native macOS shell, Liquid Glass, and Compact Hover (`chromium/patches/ass_sidebar/`)

`AssSidebarView` loads `chrome://ass-chrome/`, wires keyboard shortcuts, owns `CompactHoverOverlay`, and opens `AssLibraryView` (either a 384 px drawer for History, Bookmarks, Downloads, and Extensions, or the full-width Spaces board, leaving the top-left 38 px traffic-light drag zone free and closing on `Esc`).

Floating panels (`AssModalWidget`, `AssPopoverWidget`, `AssCommandBarWidget`, `AssPeekWidget`, `AssZoomHudWidget`, and `CompactHoverOverlay`) call `InstallMacLiquidGlass` in `ass_peek_mac.mm`. On macOS 26 and newer, it mounts an `NSGlassEffectView` (`NSGlassEffectViewStyleRegular`, with `effectIsInteractive = NO` on macOS 27+), drops AppKit's square `NSWindow` shadow (`[nsw setHasShadow:NO]`), and keeps `appearance` and `tintColor` synced with Space polarity. On macOS 13 through 15, it falls back to `NSVisualEffectView` (`HUDWindow` dark or `Popover` light) with a 1 px border. Every browser-anchored popup holds `parent_widget->LockPaintAsActive()`, so `BrowserView` never dims the active frame when a sheet opens.

Compact Hover ran into a surprise early on: `ui::Layer` transforms desynced `NativeViewHostMac` hitboxes when sliding the sidebar out. So `CompactHoverOverlay` pre-warms a hidden `NSWindow` (keeping `WebContents` hidden when collapsed and transparent across `RenderViewReady` and `DidFinishNavigation`) and animates its screen frame and alpha straight through AppKit's `SetWindowFrameAndAlphaMac` instead. Its outer gutter leaves 26 px horizontally and 34 px at the bottom so drop shadows reach alpha 0 with zero clipping. Auto-hide pauses whenever `IsLeftMouseButtonPressedMac()` or `OverlayResizeHandleView::is_dragging()` is true.

## Space color bridge, WebUI handlers, and dot art (`chromium/patches/ass_webui/` and `webui/`)

`design/tokens.css` (identical byte-for-byte with `webui/tokens.css`) computes every UI color from `--ink` and `--ground`, rejecting pairs below `7.5:1` contrast and switching light vs dark polarity at `0.4` luminance. `AddAssColorMixer` and `GetAssSpaceThemeSupplier` replace Chromium's Material blue across native prompts, permissions, WebAuthn modals, and toolbars. Private windows read only `kPrefPrivateTheme*` prefs defaulting to `#ffffff` on `#09090b`, keeping normal Space themes out.

During 120 Hz trackpad swipes (`AssWheelMonitorMac` to `onNativeWheelPhase` in `webui/chrome/chrome.js`), `webui/apply.js` blends adjacent Space colors in OKLab (`blendPalettes`) with a parity contrast guard around `lum = 0.17912878`. It toggles `.is-blending` to pause CSS color transitions and updates dot-art canvases in place via `setInk()` without rebuilding DOM nodes or forcing layout. Each `.space-pane` owns its own `.pinned-grid` and `.side-ext-bar`. Calling `ExtensionRegistrar` synchronously inside `SwitchBrowserToSpace` hitched the swipe thread, so `SwitchBrowserToSpace` reads embedded `pinnedExtensions` in 0 ms and pushes `ExtensionRegistrar` enable/disable onto a post-settle 220 ms `OneShotTimer`.

`AssChromeMessageHandler` watches `TabStripModel`, Split View, audio, downloads, RAM, and `ActiveTabSecurityObserver` (`NavigationEntry::GetSSL()`). `AssPagesMessageHandler` serves `ass://start`, `ass://settings`, `ass://theme`, `ass://about`, `ass://library`, `ass://agents`, and `ass://welcome`, always finishing callbacks before closing modals. `webui/dot-art.js` renders the cushion-lit turned mark, 8-second idle Start scenes, and `image_grid` dot conversions capped at `STIP_CAP = 65536` (`startArt.imageDataUrl` capped at 750,000 chars and left out of sidebar pushes).

## Agent-Native Rust FFI platform (`chromium/patches/ass_agent/`, `crates/ass-agent/`, `crates/ass-mcp/`)

`crates/ass-agent` exports a 15-function C ABI (`ass_agent_ffi.h`) linked straight into `AssAgentService`. It owns JSON-RPC schemas for 30 MCP `2025-11-25` tools, `@eN` interactive and diff snapshots (`ass_agent_build_snapshot_ex`, `ass_agent_diff_snapshots`), password/payment/file/occlusion checks, consequential-action detection, domain allowlist matching, and invisible-Unicode scrubbing (`U+200B`, bidi marks, `U+E0000..E007F`).

`AssAgentServiceFactory` opens `agent.sock` (mode `0600`, same-UID `getpeereid`, `LOCAL_PEERPID` and `proc_pidpath`, `<95B` short-path fallback plus `0600` `runtime.json`) only when `Agents > Allow Agents` is turned on. It drives tabs with non-blocking UI-thread `content::DevToolsAgentHost` callbacks and writes scrubbed entries to `ass-agent-log.jsonl` (`0600`). Session grants stick to `peer_program` in memory until Stop All or browser quit. Agent tabs land in an `ass-agent` `StoragePartition`, `AssAgentNavigationThrottle` blocks out-of-scope navigations and 302 redirects before network dispatch, and click, `tab_read`, and key guards run inside `Page.createIsolatedWorld`. Risky actions and `session_handoff_request` (direct C++ `CookieManager` copy with zero cookies on the socket) gate behind a 500 ms Sidebar Approval Card, while `Pause` kills running action chains right away.

`crates/ass-mcp` compiles the `ass` and `ass_mcp` CLI: stdio `ass mcp`, one-shot shell commands, dockless `--ass-headless` and `--ass-fast` workers (`ass worker` with `.ass-worker-nonce` and default-profile lockout), `127.0.0.1` CSPRNG-bearer Streamable HTTP plus tab-scoped CDP (`ass serve`), and zero-token action replay (`ass record` and `ass replay`).

## Post-quantum inspection, sync, and release policy (`crates/ass-perf/`, `crates/ass-sync/`)

`AssChromeMessageHandler` splits BoringSSL key exchange (`X25519MLKEM768`, `ML-KEM-1024`) from certificate identity inside the Site Popover. `AssStrictPqNavigationThrottle` and `HttpNetworkTransaction::DoConnectedCallback()` enforce Strict PQ Mode post-handshake before HTTP bytes touch the wire without touching the `ClientHello`. `ass_pq_updater` and offline `ass_pq_sign` verify both `ML-DSA-87` and `SLH-DSA-SHAKE-256f` signatures, monotonic epochs, and SHA-256 artifact hashes from `updates.assbrowser.com` (manual-only, returning `trust_root_unprovisioned` until production offline keys are pinned).

`crates/ass-perf` runs the release switch allowlist at `BasicStartupComplete`, bang and clean-URL rules, and tab discarding. `crates/ass-sync` adds Vault v2 (64 MiB Argon2id plus ChaCha20-Poly1305 and `ass-pair://v1` SAS pairing) in-browser alongside Vault v1 in `ass_sync` and `ass_sync_server` (`deploy/`).

## Permanent verification and baseline lock gate

Offline CI and local verification run `./scripts/verify-all.sh` across all four crates, tracked hygiene, syntax checks, `scripts/check-webui-tokens.py`, `apply.sh --dry-run`, and Swift/Python script tests. On macOS with an installed `ass.app`, `./scripts/verify-baseline.sh` runs three permanent lock checks under `scripts/baseline/`: `check_contracts.py` (tokens, CSP, C++ handler vs WebUI IPC parity, DOM hooks), `check_visual_lock.py` (52 Light, Dark, and Private WindowServer/CDP golden PNG checks), and `check_interactions.py` (Compact Hover blend sync and geometry, baseline UI wiring, `NSGlassEffectView` windowing, Space and pin drag physics, and `scripts/verify-agent-e2e.py`).
