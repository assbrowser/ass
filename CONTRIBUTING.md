# Contributing to Ass

Most browser regressions come from two habits: testing against your personal profile where stale preferences hide bugs, and calling a UI change done because an element appeared in the DOM without checking native AppKit state or WindowServer pixels. Our workflow exists to stop both before a commit lands.

Ass targets Apple Silicon (`arm64`) on macOS. You can run Rust checks and WebUI lint on Linux, which is what `.github/workflows/ci.yml` executes on `ubuntu-latest`, while Chromium builds and visual locking happen on macOS.

## Setting up a local Chromium 158 tree

Chromium `158.0.8127.109` (`6794c5eca2c577a2a8105e641fd90a474e3259ff`) stays on an external APFS SSD so hundreds of gigabytes of build output don't fill your Mac's internal drive. Before running bootstrap, make sure you have an external SSD with at least 160 GB free (`chromium/bootstrap.sh` refuses anything smaller), 10 GB free on `/`, full `Xcode.app` selected via `xcode-select -p`, the Metal Toolchain installed (`xcodebuild -downloadComponent MetalToolchain`), and Rust `1.96.0` as pinned in `rust-toolchain.toml`. Command Line Tools alone fail during `gn gen`.

Check prerequisites without downloading anything:

```sh
chromium/bootstrap.sh /Volumes/<SSD>/ass-chromium --check
```

Then fetch the pinned checkout and build the baseline tree:

```sh
chromium/bootstrap.sh /Volumes/<SSD>/ass-chromium
```

`bootstrap.sh` verifies that `HEAD` matches `chromium/COMMIT` before running `gclient sync`, pins `TMPDIR` and `XDG_CACHE_HOME` onto the SSD, and reads `sysctl -n vm.loadavg` so a build won't start on a saturated Mac.

## Daily patch and rebuild loop

When you edit C++, Objective-C++, Rust, or `webui/` assets in this repository, sync the patches into your Chromium checkout first:

```sh
./chromium/patches/apply.sh /Volumes/<SSD>/ass-chromium/chromium/src
```

`apply.sh` copies `ass_agent`, `ass_sidebar`, and `ass_webui` into `chrome/browser/` and symlinks `crates/ass-*`, `design/tokens.css`, and `webui/` into the source tree. If you edited `chromium/patches/wire_chromium.py`, re-run it as well:

```sh
python3 chromium/patches/wire_chromium.py /Volumes/<SSD>/ass-chromium/chromium/src
```

Next, build the standalone Rust binaries (`ass` and `ass_mcp`) because `sign-mac.sh` copies `target/release/ass` into `ass.app/Contents/Helpers/ass`:

```sh
cargo build --release --locked --bins
```

Then compile Chromium (`out/Release` for daily development with `chromium/args.gn`, or `out/Official` when testing PGO + ThinLTO with `chromium/args.official.gn`), copy the bundle into `target/release/app.noindex/ass.app`, sign it, and install:

```sh
PATH="/Volumes/<SSD>/ass-chromium/depot_tools:$PATH" autoninja -C /Volumes/<SSD>/ass-chromium/chromium/src/out/Release chrome
rm -rf target/release/app.noindex/ass.app
ditto /Volumes/<SSD>/ass-chromium/chromium/src/out/Release/ass.app target/release/app.noindex/ass.app
./chromium/sign-mac.sh target/release/app.noindex/ass.app
./scripts/install.sh
```

Local builds sign ad-hoc (`-`) without `--options runtime`, because macOS Hardened Runtime Library Validation refuses to load `ass Framework.framework` without an Apple Team ID. Shipping builds pass `--release` with `ASS_SIGN_IDENTITY`. `scripts/install.sh` refuses to overwrite `target/release/ass.app` if any process is running from it, and respects a `.install-hold` file at the repo root if you need a pinned app kept untouched.

## Coupled files and invariants

Read [docs/CODEBASE_MAP.md](docs/CODEBASE_MAP.md) before changing any shared surface. The polarity cutoff (`0.4`), the four Space palette roles, `design/tokens.css` parity with `webui/tokens.css`, and Compact Hover bounds span JavaScript, CSS, C++, and Objective-C++ together. Changing one side without its partner breaks contracts or breaks renders.

## Verification gates

Every PR must pass the offline verification script cleanly:

```sh
./scripts/verify-all.sh
```

That runs eight checks: `fmt`, `clippy --all-targets -- -D warnings`, locked tests, and release builds across all four Rust crates, `git diff --check` and metadata hygiene checks, `sh`/`bash -n` and `node --check`, Python compile and JSON checks, `python3 -I -B scripts/check-webui-tokens.py`, `apply.sh --dry-run`, and offline tests for `install.sh`, `guard.py`, and `appprobe.swift`.

Before shipping UI, native views, or agent changes on macOS, also run the baseline lock gate against the installed `ass.app`:

```sh
./scripts/verify-baseline.sh
```

`verify-baseline.sh` checks C++ handler and WebUI IPC parity (`check_contracts.py`), compares 52 Light, Dark, and Private WindowServer/CDP surfaces against golden baselines (`check_visual_lock.py`), and runs six interactive suites including `scripts/verify-agent-e2e.py`. If you meant to change a surface visually, pass `--update-baseline` against a local golden directory and inspect the 2x Light and Dark renders yourself.

## Test isolation rules

Automated tests can't touch your real profile in `~/Library/Application Support/ass` or inspect unrelated host processes. Any new Python or shell runner that launches `ass.app` must set `ASS_TEST_WINDOW=invisible`, pass `--use-mock-keychain`, point `ASS_PROFILE_DIR`, `CFFIXED_USER_HOME`, and `MAC_CHROMIUM_TMPDIR` at temporary folders cleaned up on exit, talk strictly to `127.0.0.1` loopback fixtures (bypassing sink proxies with `--noproxy 127.0.0.1`, never `*`), and terminate the child app by PID through AppKit rather than bundle ID. `scripts/baseline/common.py` already implements this pattern.

Contributions land under BSD 3-Clause ([LICENSE](LICENSE)). Keep commits focused, update [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) when patch boundaries or IPC rules change, and verify `git diff --check` is clean.
