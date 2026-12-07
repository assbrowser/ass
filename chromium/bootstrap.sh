#!/bin/sh
# ass — External SSD Chromium Bootstrap & Build Script
#
# Usage:
#   chromium/bootstrap.sh /Volumes/YOUR_SSD/ass-chromium [--check | --fetch-only]
#
# Modes:
#   (default)     Pre-flight checks, fetch pinned Chromium 158, gn gen, release build.
#   --check       Run pre-flight checks only (Xcode.app, SDK, SSD & host disk space).
#   --fetch-only  Fetch pinned Chromium onto the SSD; skips hooks/gn if Xcode.app is not yet active.
#
# Safety guarantees:
# - Refuses to run unless the target path has at least 160 GB free (protects internal Mac SSD).
# - Refuses to run if internal Mac root volume has less than 10 GB free.
# - Verifies full Xcode.app (not CommandLineTools) before running gn gen or compiling.
# - Redirects TMPDIR and XDG_CACHE_HOME onto the external SSD so internal disk stays clean.
# - Installs depot_tools inside the SSD workspace (leaves host ~/ clean) with auto-update disabled.
# - Verifies $WORK_DIR is owned by the current user and not world-writable before cloning/building.
# - Fetches pinned Chromium tag from chromium/VERSION with --no-history (~40 GB smaller & faster)
#   and verifies HEAD matches the immutable commit SHA in chromium/COMMIT before running gclient hooks.
# - Applies chromium/args.gn and builds the release macOS arm64 app with CPU-safe job count.
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="$(tr -d ' \t\r\n' < "$ROOT/chromium/VERSION")"
CHROMIUM_COMMIT="$(tr -d ' \t\r\n' < "$ROOT/chromium/COMMIT")"
MIN_FREE_GB=160
MIN_ROOT_FREE_GB=10

case "$CHROMIUM_COMMIT" in
  "" | *[!0-9a-fA-F]*)
    echo "bootstrap: refused — chromium/COMMIT is missing or non-hex: '$CHROMIUM_COMMIT'" >&2
    exit 1
    ;;
esac
if [ "${#CHROMIUM_COMMIT}" -ne 40 ]; then
  echo "bootstrap: refused — chromium/COMMIT must be a 40-char SHA-1: '$CHROMIUM_COMMIT'" >&2
  exit 1
fi

usage() {
  echo "Usage: $0 /Volumes/<SSD>/ass-chromium [--check | --fetch-only]" >&2
  exit 2
}

[ $# -ge 1 ] || usage
WORK_DIR="$1"
MODE="build"
case "${2:-}" in
  "") ;;
  --check) MODE="check" ;;
  --fetch-only) MODE="fetch-only" ;;
  *) echo "bootstrap: unknown option: $2" >&2; usage ;;
esac

PARENT="$(dirname "$WORK_DIR")"
[ -d "$PARENT" ] || { echo "bootstrap: parent directory does not exist: $PARENT" >&2; exit 1; }

# 1. Enforce free disk space on the target volume AND protect the internal Mac root disk.
FREE_KB="$(df -k "$PARENT" | awk 'NR==2 {print $4}')"
FREE_GB=$((FREE_KB / 1024 / 1024))
if [ "$FREE_GB" -lt "$MIN_FREE_GB" ]; then
  echo "bootstrap: refused — only ${FREE_GB} GB free on $PARENT (need at least ${MIN_FREE_GB} GB for Chromium)." >&2
  exit 1
fi

ROOT_FREE_KB="$(df -k / | awk 'NR==2 {print $4}')"
ROOT_FREE_GB=$((ROOT_FREE_KB / 1024 / 1024))
if [ "$ROOT_FREE_GB" -lt "$MIN_ROOT_FREE_GB" ]; then
  echo "bootstrap: refused — internal Mac disk / only has ${ROOT_FREE_GB} GB free (need at least ${MIN_ROOT_FREE_GB} GB headroom)." >&2
  exit 1
fi
if [ "$ROOT_FREE_GB" -lt 15 ]; then
  echo "bootstrap: warning — internal Mac disk / has ${ROOT_FREE_GB} GB free; all temp/cache paths will be pinned to $WORK_DIR." >&2
fi

# 2. Verify full Xcode.app (required by Chromium macOS gn gen & compile; CommandLineTools is not enough).
XCODE_READY=0
DEV_DIR="$(xcode-select -p 2>/dev/null || true)"
if xcodebuild -version >/dev/null 2>&1 && xcrun --show-sdk-version >/dev/null 2>&1; then
  XCODE_VER="$(xcodebuild -version | head -n 1)"
  SDK_VER="$(xcrun --show-sdk-version)"
  XCODE_READY=1
  echo "bootstrap: Xcode OK ($XCODE_VER, macOS SDK $SDK_VER at $DEV_DIR)"
  if ! xcrun metal --version >/dev/null 2>&1; then
    echo "bootstrap: Metal Toolchain missing (required by ANGLE Metal shaders)." >&2
    echo "bootstrap: install via: xcodebuild -downloadComponent MetalToolchain" >&2
    if [ "$MODE" != "fetch-only" ]; then
      exit 1
    fi
  fi
else
  echo "bootstrap: full Xcode.app not active (xcode-select -p: ${DEV_DIR:-none})." >&2
  echo "bootstrap: Chromium macOS builds require full Xcode.app — unpack it on the external SSD to save internal disk:" >&2
  echo "  sudo xcode-select -s /Volumes/<SSD>/Xcode.app/Contents/Developer" >&2
  echo "  sudo xcodebuild -license accept" >&2
  if [ "$MODE" != "fetch-only" ]; then
    exit 1
  fi
  echo "bootstrap: continuing --fetch-only without Xcode (will skip gclient hooks and gn gen until Xcode is active)." >&2
fi

check_work_dir_safe() {
  _dir="$1"
  _me="$(id -u)"
  if [ -L "$_dir" ]; then
    echo "bootstrap: refused — $_dir must not be a symlink." >&2
    exit 1
  fi
  if [ -e "$_dir" ] && [ ! -d "$_dir" ]; then
    echo "bootstrap: refused — $_dir exists and is not a directory." >&2
    exit 1
  fi
  if [ -d "$_dir" ]; then
    _owner="$(stat -f '%u' "$_dir")"
    if [ "$_owner" != "$_me" ]; then
      echo "bootstrap: refused — $_dir is owned by uid $_owner, expected current user uid $_me." >&2
      exit 1
    fi
    _world_writable="$(find "$_dir" -prune -perm -0002 -print)"
    if [ -n "$_world_writable" ]; then
      echo "bootstrap: refused — $_dir is world-writable. Fix with: chmod o-w \"$_dir\"" >&2
      exit 1
    fi
  fi
}

check_work_dir_safe "$WORK_DIR"

echo "bootstrap: target $WORK_DIR has ${FREE_GB} GB free, internal / has ${ROOT_FREE_GB} GB free (pinned Chromium $VERSION @ $CHROMIUM_COMMIT)"

if [ "$MODE" = "check" ]; then
  echo "bootstrap: --check PASSED. Ready to run: $0 $WORK_DIR"
  exit 0
fi

# 3. Keep temp files, caches, and depot_tools strictly on the external SSD.
umask 022
mkdir -p "$WORK_DIR"
check_work_dir_safe "$WORK_DIR"
mkdir -p "$WORK_DIR/tmp" "$WORK_DIR/cache"
export TMPDIR="$WORK_DIR/tmp"
export XDG_CACHE_HOME="$WORK_DIR/cache"
export DEPOT_TOOLS_METRICS=0
export DEPOT_TOOLS_UPDATE=0

DEPOT_TOOLS="$WORK_DIR/depot_tools"
if [ ! -d "$DEPOT_TOOLS" ]; then
  echo "bootstrap: cloning depot_tools into $DEPOT_TOOLS..."
  git clone --depth=1 https://chromium.googlesource.com/chromium/tools/depot_tools.git "$DEPOT_TOOLS"
fi
export PATH="$DEPOT_TOOLS:$PATH"

SRC_ROOT="$WORK_DIR/chromium"
mkdir -p "$SRC_ROOT"
cd "$SRC_ROOT"

if [ ! -d "$SRC_ROOT/src" ]; then
  echo "bootstrap: fetching Chromium (--no-history)..."
  fetch --nohooks --no-history chromium
fi

cd "$SRC_ROOT/src"
CURRENT_TAG="$(git describe --tags --exact-match 2>/dev/null || true)"
if [ "$CURRENT_TAG" != "$VERSION" ]; then
  echo "bootstrap: checking out pinned tag $VERSION..."
  git fetch origin "refs/tags/$VERSION:refs/tags/$VERSION" --depth=1
  git checkout -f "tags/$VERSION"
else
  echo "bootstrap: already at pinned tag $VERSION"
fi

# Verify checked-out commit matches immutable chromium/COMMIT pin BEFORE running any gclient hooks.
ACTUAL_COMMIT="$(git rev-parse HEAD)"
if [ "$ACTUAL_COMMIT" != "$CHROMIUM_COMMIT" ]; then
  echo "bootstrap: refused — Chromium HEAD ($ACTUAL_COMMIT) does not match pinned chromium/COMMIT ($CHROMIUM_COMMIT) for tag $VERSION." >&2
  exit 1
fi
echo "bootstrap: verified Chromium commit $ACTUAL_COMMIT matches chromium/COMMIT"

if [ "$XCODE_READY" = 1 ]; then
  gclient sync -j 4 --no-history --reset --force
else
  gclient sync -j 4 --nohooks --no-history --reset --force
  echo "bootstrap: --fetch-only complete (hooks & gn gen deferred until Xcode.app is active)."
  echo "bootstrap: next -> activate Xcode.app on SSD, then re-run: $0 $WORK_DIR"
  exit 0
fi

mkdir -p out/Release
cp "$ROOT/chromium/args.gn" out/Release/args.gn
echo "bootstrap: running gn gen out/Release..."
gn gen out/Release

if [ "$MODE" = "fetch-only" ]; then
  echo "bootstrap: --fetch-only complete. Next steps:"
  echo "  1. $ROOT/chromium/patches/apply.sh $SRC_ROOT/src"
  echo "  2. python3 $ROOT/chromium/patches/wire_chromium.py $SRC_ROOT/src"
  echo "  3. autoninja -C $SRC_ROOT/src/out/Release chrome"
  exit 0
fi

# 4. Guard host load before starting compilation.
LOAD1="$(sysctl -n vm.loadavg | awk '{gsub(/[{}]/, ""); printf "%d", $1}')"
if [ "$LOAD1" -ge 30 ]; then
  echo "bootstrap: refused — Mac 1-min loadavg is ${LOAD1} (limit 30). Re-run when load drops." >&2
  exit 1
fi

# Leave headroom on the Mac while building.
CORES="$(sysctl -n hw.ncpu)"
JOBS=$((CORES > 4 ? CORES - 2 : CORES))
echo "bootstrap: building chrome with $JOBS jobs (TMPDIR=$TMPDIR)..."
autoninja -j "$JOBS" -C out/Release chrome

APP_PATH="$SRC_ROOT/src/out/Release/Chromium.app"
[ -d "$APP_PATH" ] || { echo "bootstrap: build finished but $APP_PATH not found" >&2; exit 1; }
echo "bootstrap: SUCCESS -> $APP_PATH"
echo "bootstrap: next -> python3 $ROOT/chromium/benchmark.py $ROOT/target/release/ass.app $APP_PATH"
echo "bootstrap: then -> $ROOT/chromium/patches/apply.sh $SRC_ROOT/src && python3 $ROOT/chromium/patches/wire_chromium.py $SRC_ROOT/src"
