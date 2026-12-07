# ass — Direct Chromium 158 + Rust Architecture Plan

## Overview

Rather than wrapping Chromium in an external embedder layer, ass patches Chromium 158 directly (`enable_rust = true`) so Chromium owns standard browser mechanics (extensions, codecs, passkeys, autofill, DevTools, multi-window, private browsing, Seatbelt sandboxing) while native C++, Objective-C++, and Rust modules implement everything uniquely ass.

## Native Module Split

1. **In-Process Rust MCP Agent Core** (`chromium/patches/ass_agent/` + `crates/ass-agent/` + `crates/ass-mcp/`):
   - Links the pure-Rust MCP server directly into the browser process over FFI, driving `TabStripModel` and in-process `content::DevToolsAgentHost` with opt-in toggle (`ass > Allow Agents`), per-connection approval card, and `0600` JSONL audit log (`ass-agent-log.jsonl`).
   - `crates/ass-mcp` compiles the standalone `ass_mcp` stdio-to-Unix-socket bridge.
2. **Self-Hosted Encrypted Sync & Performance Primitives** (`crates/ass-sync/`, `crates/ass-perf/`):
   - RFC 8439 ChaCha20-Poly1305 LWW vault sync, tab-sleeping governor, compiled privacy shield, bang resolver, clean-URL formatting, and release switch allowlist.
3. **Brand, Design Tokens & WebUI** (`design/tokens.css`, `design/app-icon/`, `webui/`):
   - Served natively via Chromium WebUI (`ass://start`, `ass://theme`, `ass://settings`, `ass://library`, `ass://about`, `ass://agents`, `ass://welcome`, `chrome://ass-chrome/`, `chrome://ass-cmdk/`, `chrome://ass-popover/`) using `design/tokens.css`.

## Six Targeted Chromium 158 Patch Points

1. **De-bloat & Brand (`chrome/app/`, `chromium/args.gn`)**:
   - Bundle name `ass`, bundle identifier `dev.ass.browser`, `Ass.icns` (`app.icns`), `CrProductDirName=ass`, proprietary codecs + Chrome Web Store extensions ON, Google telemetry/RLZ/Lens/Shopping/promos OFF.
2. **Native Vertical & Horizontal Chrome (`chromium/patches/ass_sidebar/`)**:
   - Native Views/AppKit sidebar and full-browser Library view (`AssSidebarView`, `AssLibraryView`) hosting `chrome://ass-chrome/` and `chrome://ass-library/` (`Cmd+S` collapse, resizable width, left/right/top/compact modes).
3. **Floating `Cmd+K` / `Cmd+T` Command Bar (`AssCommandBarWidget`)**:
   - Styled to `design/tokens.css`, searching open tabs, bookmarks, history, bangs, and browser commands.
4. **Native Start Page, Theme & Settings WebUI (`chromium/patches/ass_webui/`)**:
   - Serves `ass://start`, 2-color customizable `ass://theme` synced to `ThemeService` (`ink` + `ground`), `ass://settings`, and cross-browser import/handover.
5. **In-Process Rust MCP Agent Host (`chromium/patches/ass_agent/`)**:
   - Exposes `agent.sock` (`0600`) with human approval, sensitivity guards, and `tab_open` / `tab_navigate` / `tab_read` / `tab_snapshot` / `tab_screenshot` / `tab_click` / `tab_type` / `tab_list` / `tab_close`.
6. **Tab Sleeping & Link Peek (`AssPeekWidget`, `crates/ass-perf`)**:
   - Deterministic memory saver / tab discarding + Option+Click Link Peek card.

## SSD Execution Checklist
1. Ensure external SSD has >= 160 GB free.
2. Run `chromium/bootstrap.sh /Volumes/<SSD>/ass-chromium`.
3. Apply patches: `chromium/patches/apply.sh /Volumes/<SSD>/ass-chromium/chromium/src` and `python3 chromium/patches/wire_chromium.py /Volumes/<SSD>/ass-chromium/chromium/src`.
4. Build & sign: `autoninja -C ... chrome`, `chromium/sign-mac.sh .../ass.app`, `ASS_INSTALL_SRC=.../ass.app ./scripts/install.sh`.
5. Run `python3 chromium/benchmark.py target/release/ass.app .../Chromium.app`.
