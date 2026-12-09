#!/usr/bin/env python3
"""Contract lock for WebUI DOM hooks, copy labels, C++ IPC parity, CSP, and 2-color tokens."""

from __future__ import annotations

import os
import pathlib
import re
import subprocess
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import common  # noqa: E402

ROOT = pathlib.Path(common.REPO_ROOT)

# Required data-* attributes, IDs, and labels per shipped WebUI file.
SURFACE_CONTRACTS: dict[str, list[str]] = {
    "webui/chrome/index.html": [
        'data-mode="sidebar"',
        'data-private="false"',
        'data-fullscreen="false"',
        'data-agent="idle"',
        'data-nav="back"',
        'data-nav="forward"',
        'data-nav="reload"',
        "data-toggle-sidebar",
        "data-site-controls",
        "data-addr",
        "data-addr-input",
        "data-copy-clean",
        "data-copy-ai",
        "data-open-library",
        "data-space-new",
        "data-ram-pill",
        "data-open-extensions",
        'data-open-page="agents"',
        'data-open-page="theme"',
        'data-open-page="settings"',
        "data-whisper-pause",
        "data-whisper-takeover",
        "data-whisper-stop",
        'data-approve="false"',
        'data-approve="true"',
        "Show sidebar",
        "Copy clean URL",
        "Copy for AI",
        "New Space",
        "Nothing is kept",
        "Pause",
        "Take Over",
        "Stop",
    ],
    "webui/settings/index.html": [
        'data-surface="neutral"',
        'data-pane="general"',
        'data-pane="appearance"',
        'data-pane="tabs"',
        'data-pane="search"',
        'data-pane="downloads"',
        'data-pane="privacy"',
        'data-pane="permissions"',
        'data-pane="passwords"',
        'data-pane="accessibility"',
        'data-pane="profiles"',
        'data-pane="agents"',
        'data-pane="import"',
        'data-pane="shortcuts"',
        'data-pane="advanced"',
        'data-layout-preset="left"',
        'data-layout-preset="right"',
        'data-layout-preset="top"',
        'data-layout-preset="compact"',
        'data-open-page="theme"',
        'data-open-page="extensions"',
        'id="settings-search"',
        'id="default-browser-btn"',
        "Ass is not your default browser",
        "Set as default",
        "Open Theme",
        "Vertical sidebar",
        "Tabs on top",
        "Compact Hover",
        'data-key="ctrl_tab_mru"',
        'id="atc-rules-list"',
        'id="atc-editor"',
        'id="atc-test-url"',
        'data-key="allow_mv2_extensions"',
    ],
    "webui/library/index.html": [
        'data-surface="neutral"',
        'data-tab="spaces"',
        'data-tab="history"',
        'data-tab="bookmarks"',
        'data-tab="downloads"',
        'data-tab="routing"',
        'data-tab="extensions"',
        'id="tab-routing"',
        'id="history-tools-open"',
        'id="history-views"',
        'id="history-sort"',
        'id="history-scope"',
        'id="history-clear-open"',
        'id="routing-default-target"',
        'id="space-new"',
        'id="space-create"',
        'id="extensions-store"',
        "New Space",
        "Create Space",
        "Clear history…",
        "Browse Web Store",
        "Filter",
    ],
    "webui/theme/index.html": [
        'data-surface="neutral"',
        'id="theme-scope-label"',
        'data-pattern="honeycomb"',
        'data-pattern="matrix"',
        'data-pattern="spiral"',
        'id="shape"',
        'id="density"',
        'id="radius"',
        'id="reset"',
        'id="start-page"',
        'id="picture-mode"',
        'id="art-motion"',
        'id="show-clock"',
        'id="show-shortcuts"',
        "Applying to the current Space",
        "Reset to default",
        "Dot style",
        "As is",
    ],
    "webui/start/index.html": [
        'id="hero"',
        'id="field"',
        'id="ask"',
        'id="q"',
        'id="cmdk"',
        'id="extras"',
        'data-page="theme"',
        'data-page="settings"',
        'data-page="agents"',
        "AI Agents",
    ],
    "webui/agents/index.html": [
        'data-surface="neutral"',
        'data-pane="overview"',
        'data-pane="spaces"',
        'data-pane="live"',
        'data-client="claude-desktop"',
        'data-client="cursor"',
        'data-client="codex"',
        'data-client="gemini"',
        'data-client="antigravity"',
        'data-cap="control"',
        'data-cap="spaces"',
        'data-cap="workers"',
        'data-cap="replay"',
        'data-cap="protocols"',
        'data-cap="safety"',
        'data-scope-val="this_tab"',
        'data-scope-val="localhost"',
        'data-scope-val="full_session"',
        'id="master"',
        'id="stop-all"',
        'id="install-cli"',
        'data-action="open-agent-space"',
        "Spaces &amp; Rules",
        "Install ass CLI",
        "Open Agent Space",
        "Stop All",
        "Pause All",
    ],
    "webui/cmdk/index.html": [
        'data-surface="neutral"',
        "data-scrim",
        "data-input",
        "data-list",
        "data-mode-badge",
        'id="cmdk-list"',
    ],
    "webui/popover/index.html": [
        'data-surface="neutral"',
        'class="pop"',
    ],
    "webui/popover/popover.js": [
        "Tracking Protection",
        "Site Permissions",
        "Main page connection",
        "Site identity",
        "Tab memory",
        "Connection lock",
    ],
    "webui/chrome/chrome.js": [
        "Show in Finder",
        "pane.dataset.spaceId",
        "body.dataset.compactOverlay",
        "body.dataset.compactHover",
        "pin-placeholder",
        "is-pin-preview",
        "is-unpin-preview",
        "is-blending",
        "pin-folders",
        "pin-folder-head",
        "archived-box",
        "Archive Tab",
        "startDownloadDrag",
    ],
    "webui/library/library.js": [
        "Show in Finder",
        "lib-pin-folders",
        "ass.library.restoreArchivedTab",
        "ass.library.restoreAllArchivedTabs",
    ],
    "webui/extensions/index.html": [
        'id="mv2-bar"',
        'id="mv2-toggle"',
        "Allow legacy Manifest V2 extensions",
    ],
    "webui/cmdk/cmdk.js": [
        "Open Little Window",
        "ass-mru-step",
        "ass.chrome.cmdkCommitMru",
    ],
}

KNOWN_DOWNLOAD_OPS = (
    "list",
    "open",
    "reveal",
    "pause",
    "resume",
    "cancel",
    "remove",
    "clearCompleted",
    "deleteFile",
    "removeMissing",
)


def check_tokens_and_csp() -> None:
    subprocess.check_call([sys.executable, "-I", "-B", str(ROOT / "scripts" / "check-webui-tokens.py")])

    ds_path = ROOT / "chromium" / "patches" / "ass_webui" / "ass_data_sources.cc"
    ds_text = ds_path.read_text(encoding="utf-8")
    required_csp = [
        "default-src 'none';",
        "script-src 'self' chrome://ass-resources;",
        "style-src 'self' chrome://ass-resources;",
        "connect-src 'none';",
        "object-src 'none';",
        "frame-ancestors 'none';",
        "trusted-types 'none';",
    ]
    missing = [d for d in required_csp if d not in ds_text]
    if missing:
        raise AssertionError(f"ass_data_sources.cc missing strict CSP directives: {missing}")


def check_ipc_parity() -> tuple[int, int]:
    cpp_handlers: set[str] = set()
    for rel in (
        "chromium/patches/ass_webui/ass_chrome_handler.cc",
        "chromium/patches/ass_webui/ass_pages_handler.cc",
    ):
        txt = (ROOT / rel).read_text(encoding="utf-8")
        cpp_handlers.update(re.findall(r'RegisterMessageCallback\(\s*"([^"]+)"', txt))
        cpp_handlers.update(re.findall(r'\{\s*"([^"]+)"\s*,\s*&AssChromeMessageHandler::', txt))

    if len(cpp_handlers) < 100:
        raise AssertionError(f"Unexpectedly few C++ WebUI handlers parsed: {len(cpp_handlers)}")

    call_re = re.compile(r'(?:chrome\.send|sendWithPromise|send)\(\s*[\'"](ass\.[^\'"]*)[\'"]')
    static_calls = 0
    missing: list[tuple[str, str]] = []
    for js_path in sorted((ROOT / "webui").rglob("*.js")):
        txt = js_path.read_text(encoding="utf-8")
        rel = str(js_path.relative_to(ROOT))
        for m in call_re.finditer(txt):
            method = m.group(1)
            if method == "ass.downloads.":
                for op in KNOWN_DOWNLOAD_OPS:
                    full = method + op
                    static_calls += 1
                    if full not in cpp_handlers:
                        missing.append((rel, full))
                continue
            static_calls += 1
            if method not in cpp_handlers:
                missing.append((rel, method))

    if missing:
        raise AssertionError(f"WebUI IPC calls missing C++ registration: {missing}")
    return len(cpp_handlers), static_calls


def check_surface_contracts() -> int:
    total_checks = 0
    for rel, required in SURFACE_CONTRACTS.items():
        path = ROOT / rel
        if not path.is_file():
            raise AssertionError(f"Missing contract file: {rel}")
        text = path.read_text(encoding="utf-8")
        missing = [item for item in required if item not in text]
        if missing:
            raise AssertionError(f"Surface contract drift in {rel}: missing {missing}")
        total_checks += len(required)
    return total_checks


def main() -> int:
    check_tokens_and_csp()
    handlers, ipc_calls = check_ipc_parity()
    hooks = check_surface_contracts()
    print(
        f"check_contracts: PASS (2-color tokens + CSP strict, "
        f"{handlers} C++ handlers matched {ipc_calls} WebUI IPC calls, "
        f"{hooks} DOM/copy hooks verified)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
