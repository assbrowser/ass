#!/bin/sh
# ass — Idempotent Chromium 158 Patch Installer
#
# Usage:
#   chromium/patches/apply.sh [--dry-run] /path/to/chromium/src
#
# Copies:
#   chromium/patches/ass_agent   -> <src>/chrome/browser/ass_agent
#   chromium/patches/ass_sidebar -> <src>/chrome/browser/ass_sidebar
#   chromium/patches/ass_webui   -> <src>/chrome/browser/ass_webui
#
# Symlinks:
#   crates/ass-agent  -> <src>/ass/crates/ass-agent
#   crates/ass-sync   -> <src>/ass/crates/ass-sync
#   crates/ass-perf   -> <src>/ass/crates/ass-perf
#   design/tokens.css -> <src>/ass/design/tokens.css
#   webui             -> <src>/ass/webui
#   webui             -> <src>/chrome/browser/resources/ass
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
PATCH_ROOT="$REPO_ROOT/chromium/patches"

DRY_RUN=0
CHROMIUM_SRC=""

usage() {
  echo "Usage: $0 [--dry-run] /path/to/chromium/src" >&2
  exit 2
}

for arg in "$@"; do
  case "$arg" in
    -n|--dry-run)
      DRY_RUN=1
      ;;
    -h|--help)
      usage
      ;;
    -*)
      echo "apply.sh: unknown option: $arg" >&2
      usage
      ;;
    *)
      if [ -n "$CHROMIUM_SRC" ]; then
        echo "apply.sh: unexpected extra argument: $arg" >&2
        usage
      fi
      CHROMIUM_SRC="$arg"
      ;;
  esac
done

[ -n "$CHROMIUM_SRC" ] || usage

# Normalize trailing slash without requiring CHROMIUM_SRC to exist in --dry-run.
CHROMIUM_SRC="${CHROMIUM_SRC%/}"
if [ -d "$CHROMIUM_SRC" ]; then
  CHROMIUM_SRC="$(cd "$CHROMIUM_SRC" && pwd)"
fi

# Validate all expected source files inside the ass repo before touching target.
EXPECTED_SOURCES="
  $PATCH_ROOT/ass_agent/BUILD.gn
  $PATCH_ROOT/ass_agent/ass_agent_bridge.h
  $PATCH_ROOT/ass_agent/ass_agent_bridge.cc
  $PATCH_ROOT/ass_agent/ass_agent_ffi.h
  $PATCH_ROOT/ass_agent/ass_agent_service.h
  $PATCH_ROOT/ass_agent/ass_agent_service.cc
  $PATCH_ROOT/ass_agent/ass_perf_ffi.h
  $PATCH_ROOT/ass_sidebar/BUILD.gn
  $PATCH_ROOT/ass_sidebar/ass_agent_overlay_widget.h
  $PATCH_ROOT/ass_sidebar/ass_agent_overlay_widget.cc
  $PATCH_ROOT/ass_sidebar/ass_chrome_web_delegate.h
  $PATCH_ROOT/ass_sidebar/ass_chrome_web_delegate.cc
  $PATCH_ROOT/ass_sidebar/ass_extension_bridge.h
  $PATCH_ROOT/ass_sidebar/ass_extension_bridge.cc
  $PATCH_ROOT/ass_sidebar/ass_cmdk_widget.h
  $PATCH_ROOT/ass_sidebar/ass_cmdk_widget.cc
  $PATCH_ROOT/ass_sidebar/ass_library_view.h
  $PATCH_ROOT/ass_sidebar/ass_library_view.cc
  $PATCH_ROOT/ass_sidebar/ass_modal_widget.h
  $PATCH_ROOT/ass_sidebar/ass_modal_widget.cc
  $PATCH_ROOT/ass_sidebar/ass_popover_widget.h
  $PATCH_ROOT/ass_sidebar/ass_popover_widget.cc
  $PATCH_ROOT/ass_sidebar/ass_sidebar_view.h
  $PATCH_ROOT/ass_sidebar/ass_sidebar_view.cc
  $PATCH_ROOT/ass_sidebar/ass_peek_mac.h
  $PATCH_ROOT/ass_sidebar/ass_peek_mac.mm
  $PATCH_ROOT/ass_sidebar/ass_peek_widget.h
  $PATCH_ROOT/ass_sidebar/ass_peek_widget.cc
  $PATCH_ROOT/ass_sidebar/ass_popup_helpers.h
  $PATCH_ROOT/ass_sidebar/ass_popup_helpers.cc
  $PATCH_ROOT/ass_sidebar/ass_wheel_monitor_mac.h
  $PATCH_ROOT/ass_sidebar/ass_wheel_monitor_mac.mm
  $PATCH_ROOT/ass_sidebar/ass_zoom_hud_widget.h
  $PATCH_ROOT/ass_sidebar/ass_zoom_hud_widget.cc
  $PATCH_ROOT/ass_webui/BUILD.gn
  $PATCH_ROOT/ass_webui/gen_assets.py
  $PATCH_ROOT/ass_webui/ass_chrome_handler.h
  $PATCH_ROOT/ass_webui/ass_chrome_handler.cc
  $PATCH_ROOT/ass_webui/ass_data_sources.h
  $PATCH_ROOT/ass_webui/ass_data_sources.cc
  $PATCH_ROOT/ass_webui/ass_importer.h
  $PATCH_ROOT/ass_webui/ass_importer.cc
  $PATCH_ROOT/ass_webui/ass_importer_mac.mm
  $PATCH_ROOT/ass_webui/ass_menu_mac.h
  $PATCH_ROOT/ass_webui/ass_menu_mac.mm
  $PATCH_ROOT/ass_webui/ass_pages_handler.h
  $PATCH_ROOT/ass_webui/ass_pages_handler.cc
  $PATCH_ROOT/ass_webui/ass_pq_sign_main.cc
  $PATCH_ROOT/ass_webui/ass_pq_throttle.h
  $PATCH_ROOT/ass_webui/ass_pq_throttle.cc
  $PATCH_ROOT/ass_webui/ass_pq_updater.h
  $PATCH_ROOT/ass_webui/ass_pq_updater.cc
  $PATCH_ROOT/ass_webui/ass_pq_updater_unittest_main.cc
  $PATCH_ROOT/ass_webui/ass_pq_verify.h
  $PATCH_ROOT/ass_webui/ass_pq_verify.cc
  $PATCH_ROOT/ass_webui/ass_session_snapshot.h
  $PATCH_ROOT/ass_webui/ass_session_snapshot.cc
  $PATCH_ROOT/ass_webui/ass_shield_throttle.h
  $PATCH_ROOT/ass_webui/ass_shield_throttle.cc
  $PATCH_ROOT/ass_webui/ass_spaces_menu_mac.h
  $PATCH_ROOT/ass_webui/ass_spaces_menu_mac.mm
  $PATCH_ROOT/ass_webui/ass_spaces_store.h
  $PATCH_ROOT/ass_webui/ass_spaces_store.cc
  $PATCH_ROOT/ass_webui/ass_sync_service.h
  $PATCH_ROOT/ass_webui/ass_sync_service.cc
  $PATCH_ROOT/ass_webui/ass_theme_manager.h
  $PATCH_ROOT/ass_webui/ass_theme_manager.cc
  $PATCH_ROOT/ass_webui/ass_webui_common.h
  $PATCH_ROOT/ass_webui/ass_webui_common.cc
  $PATCH_ROOT/ass_webui/ass_webui_controller.h
  $PATCH_ROOT/ass_webui/ass_webui_controller.cc
  $REPO_ROOT/webui/tokens.css
  $REPO_ROOT/webui/border-beam.css
  $REPO_ROOT/webui/dot-art.js
  $REPO_ROOT/webui/thinking-orb.js
  $REPO_ROOT/webui/apply.js
  $REPO_ROOT/webui/color-picker.css
  $REPO_ROOT/webui/color-picker.js
  $REPO_ROOT/webui/kubai-icons.css
  $REPO_ROOT/webui/kubai-icons.js
  $REPO_ROOT/webui/motion.css
  $REPO_ROOT/webui/motion.js
  $REPO_ROOT/webui/icons/chrome.svg
  $REPO_ROOT/webui/icons/safari.svg
  $REPO_ROOT/webui/icons/dia.svg
  $REPO_ROOT/webui/icons/arc.svg
  $REPO_ROOT/webui/icons/zen.svg
  $REPO_ROOT/webui/icons/claude.svg
  $REPO_ROOT/webui/icons/cursor.svg
  $REPO_ROOT/webui/icons/openai.svg
  $REPO_ROOT/webui/icons/gemini.svg
  $REPO_ROOT/webui/icons/antigravity.svg
  $REPO_ROOT/webui/icons/mcp.svg
  $REPO_ROOT/webui/start/index.html
  $REPO_ROOT/webui/start/start.css
  $REPO_ROOT/webui/start/start.js
  $REPO_ROOT/webui/theme/index.html
  $REPO_ROOT/webui/theme/theme.css
  $REPO_ROOT/webui/theme/theme.js
  $REPO_ROOT/webui/settings/index.html
  $REPO_ROOT/webui/settings/settings.css
  $REPO_ROOT/webui/settings/settings.js
  $REPO_ROOT/webui/agents/index.html
  $REPO_ROOT/webui/agents/agents.css
  $REPO_ROOT/webui/agents/agents.js
  $REPO_ROOT/webui/welcome/index.html
  $REPO_ROOT/webui/welcome/welcome.css
  $REPO_ROOT/webui/welcome/welcome.js
  $REPO_ROOT/webui/about/index.html
  $REPO_ROOT/webui/about/about.css
  $REPO_ROOT/webui/about/about.js
  $REPO_ROOT/webui/chrome/index.html
  $REPO_ROOT/webui/chrome/chrome.css
  $REPO_ROOT/webui/chrome/chrome.js
  $REPO_ROOT/webui/cmdk/index.html
  $REPO_ROOT/webui/cmdk/cmdk.css
  $REPO_ROOT/webui/cmdk/cmdk.js
  $REPO_ROOT/webui/extensions/index.html
  $REPO_ROOT/webui/extensions/extensions.css
  $REPO_ROOT/webui/extensions/extensions.js
  $REPO_ROOT/webui/history/index.html
  $REPO_ROOT/webui/history/history.css
  $REPO_ROOT/webui/history/history.js
  $REPO_ROOT/webui/downloads/index.html
  $REPO_ROOT/webui/downloads/downloads.css
  $REPO_ROOT/webui/downloads/downloads.js
  $REPO_ROOT/webui/library/index.html
  $REPO_ROOT/webui/library/library.css
  $REPO_ROOT/webui/library/library.js
  $REPO_ROOT/webui/popover/index.html
  $REPO_ROOT/webui/popover/popover.css
  $REPO_ROOT/webui/popover/popover.js
  $REPO_ROOT/webui/agent-overlay/index.html
  $REPO_ROOT/webui/agent-overlay/agent-overlay.css
  $REPO_ROOT/webui/agent-overlay/agent-overlay.js
  $REPO_ROOT/crates/ass-agent/src/lib.rs
  $REPO_ROOT/crates/ass-sync/src/lib.rs
  $REPO_ROOT/crates/ass-perf/src/lib.rs
  $REPO_ROOT/crates/ass-perf/src/ffi.rs
  $REPO_ROOT/crates/ass-perf/src/importer.rs
  $REPO_ROOT/crates/ass-perf/src/navigation.rs
  $REPO_ROOT/crates/ass-perf/src/search.rs
  $REPO_ROOT/crates/ass-perf/src/shield.rs
  $REPO_ROOT/crates/ass-perf/src/sleeper.rs
  $REPO_ROOT/crates/ass-perf/src/switches.rs
  $REPO_ROOT/design/tokens.css
"

for src_file in $EXPECTED_SOURCES; do
  if [ ! -f "$src_file" ]; then
    echo "apply.sh: missing expected repo file: $src_file" >&2
    exit 1
  fi
done

copy_tree() {
  src="$1"
  dst="$2"
  if [ "$DRY_RUN" = 1 ]; then
    echo "[dry-run] copy $src -> $dst"
    return 0
  fi
  rm -rf "$dst"
  mkdir -p "$dst"
  cp -R "$src/." "$dst/"
}

ensure_symlink() {
  target="$1"
  link_path="$2"
  if [ "$DRY_RUN" = 1 ]; then
    echo "[dry-run] symlink $link_path -> $target"
    return 0
  fi
  if [ -e "$link_path" ] && [ ! -L "$link_path" ]; then
    echo "apply.sh: refusing to overwrite non-symlink at $link_path" >&2
    exit 1
  fi
  mkdir -p "$(dirname "$link_path")"
  ln -sfn "$target" "$link_path"
}

if [ "$DRY_RUN" = 0 ] && [ ! -d "$CHROMIUM_SRC/chrome/browser" ]; then
  echo "apply.sh: target is not a Chromium src checkout (missing $CHROMIUM_SRC/chrome/browser)" >&2
  exit 1
fi

if [ "$DRY_RUN" = 1 ] && [ ! -d "$CHROMIUM_SRC/chrome/browser" ]; then
  echo "[dry-run] note: $CHROMIUM_SRC/chrome/browser does not exist yet (would require checkout before real apply)"
fi

# 1. Copy chrome/browser integration modules.
copy_tree "$PATCH_ROOT/ass_agent" "$CHROMIUM_SRC/chrome/browser/ass_agent"
copy_tree "$PATCH_ROOT/ass_sidebar" "$CHROMIUM_SRC/chrome/browser/ass_sidebar"
copy_tree "$PATCH_ROOT/ass_webui" "$CHROMIUM_SRC/chrome/browser/ass_webui"

# 2. Symlink Rust crates, canonical design tokens, and unified WebUI package.
ensure_symlink "$REPO_ROOT/crates/ass-agent" "$CHROMIUM_SRC/ass/crates/ass-agent"
ensure_symlink "$REPO_ROOT/crates/ass-sync" "$CHROMIUM_SRC/ass/crates/ass-sync"
ensure_symlink "$REPO_ROOT/crates/ass-perf" "$CHROMIUM_SRC/ass/crates/ass-perf"
ensure_symlink "$REPO_ROOT/design/tokens.css" "$CHROMIUM_SRC/ass/design/tokens.css"
ensure_symlink "$REPO_ROOT/webui" "$CHROMIUM_SRC/ass/webui"
ensure_symlink "$REPO_ROOT/webui" "$CHROMIUM_SRC/chrome/browser/resources/ass"

if [ "$DRY_RUN" = 1 ]; then
  echo "[dry-run] verified all $(printf '%s\n' "$EXPECTED_SOURCES" | grep -c '[^[:space:]]') repo source files; no target changes made."
  exit 0
fi

# 3. Validate every expected destination file and symlink inside CHROMIUM_SRC.
EXPECTED_DESTS="
  $CHROMIUM_SRC/chrome/browser/ass_agent/BUILD.gn
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_agent_bridge.h
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_agent_bridge.cc
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_agent_ffi.h
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_agent_service.h
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_agent_service.cc
  $CHROMIUM_SRC/chrome/browser/ass_agent/ass_perf_ffi.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/BUILD.gn
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_agent_overlay_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_agent_overlay_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_chrome_web_delegate.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_chrome_web_delegate.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_extension_bridge.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_extension_bridge.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_cmdk_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_cmdk_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_library_view.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_library_view.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_modal_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_modal_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_popover_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_popover_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_sidebar_view.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_sidebar_view.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_peek_mac.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_peek_mac.mm
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_peek_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_peek_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_popup_helpers.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_popup_helpers.cc
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_wheel_monitor_mac.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_wheel_monitor_mac.mm
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_zoom_hud_widget.h
  $CHROMIUM_SRC/chrome/browser/ass_sidebar/ass_zoom_hud_widget.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/BUILD.gn
  $CHROMIUM_SRC/chrome/browser/ass_webui/gen_assets.py
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_chrome_handler.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_chrome_handler.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_data_sources.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_data_sources.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_importer.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_importer.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_importer_mac.mm
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_menu_mac.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_menu_mac.mm
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pages_handler.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pages_handler.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_sign_main.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_throttle.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_throttle.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_updater.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_updater.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_updater_unittest_main.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_verify.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_pq_verify.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_session_snapshot.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_session_snapshot.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_shield_throttle.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_shield_throttle.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_spaces_menu_mac.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_spaces_menu_mac.mm
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_spaces_store.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_spaces_store.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_sync_service.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_sync_service.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_theme_manager.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_theme_manager.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_webui_common.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_webui_common.cc
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_webui_controller.h
  $CHROMIUM_SRC/chrome/browser/ass_webui/ass_webui_controller.cc
  $CHROMIUM_SRC/chrome/browser/resources/ass/tokens.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/border-beam.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/color-picker.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/color-picker.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/kubai-icons.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/kubai-icons.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/motion.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/motion.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/dot-art.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/thinking-orb.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/apply.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/chrome.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/safari.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/dia.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/arc.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/zen.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/claude.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/cursor.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/openai.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/gemini.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/antigravity.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/icons/mcp.svg
  $CHROMIUM_SRC/chrome/browser/resources/ass/start/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/start/start.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/start/start.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/theme/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/theme/theme.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/theme/theme.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/settings/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/settings/settings.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/settings/settings.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/agents/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/agents/agents.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/agents/agents.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/welcome/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/welcome/welcome.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/welcome/welcome.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/about/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/about/about.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/about/about.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/chrome/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/chrome/chrome.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/chrome/chrome.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/cmdk/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/cmdk/cmdk.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/cmdk/cmdk.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/extensions/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/extensions/extensions.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/extensions/extensions.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/history/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/history/history.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/history/history.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/downloads/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/downloads/downloads.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/downloads/downloads.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/library/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/library/library.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/library/library.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/popover/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/popover/popover.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/popover/popover.js
  $CHROMIUM_SRC/chrome/browser/resources/ass/agent-overlay/index.html
  $CHROMIUM_SRC/chrome/browser/resources/ass/agent-overlay/agent-overlay.css
  $CHROMIUM_SRC/chrome/browser/resources/ass/agent-overlay/agent-overlay.js
  $CHROMIUM_SRC/ass/crates/ass-agent/Cargo.toml
  $CHROMIUM_SRC/ass/crates/ass-agent/src/lib.rs
  $CHROMIUM_SRC/ass/crates/ass-sync/Cargo.toml
  $CHROMIUM_SRC/ass/crates/ass-sync/src/lib.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/Cargo.toml
  $CHROMIUM_SRC/ass/crates/ass-perf/src/lib.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/ffi.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/importer.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/navigation.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/search.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/shield.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/sleeper.rs
  $CHROMIUM_SRC/ass/crates/ass-perf/src/switches.rs
  $CHROMIUM_SRC/ass/design/tokens.css
  $CHROMIUM_SRC/ass/webui/tokens.css
  $CHROMIUM_SRC/ass/webui/dot-art.js
"

for dst_file in $EXPECTED_DESTS; do
  if [ ! -f "$dst_file" ]; then
    echo "apply.sh: validation failed — missing $dst_file" >&2
    exit 1
  fi
done

echo "apply.sh: OK — installed ass_agent, ass_sidebar, ass_webui, chrome/browser/resources/ass, and //ass/ symlinks into $CHROMIUM_SRC"
