#!/bin/sh
# ass — Permanent automated baseline lock gate (contracts, golden visuals, interactions).
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

UPDATE=0
GOLDEN_ARG=""
APP_ARG=""
ONLY=""

usage() {
  echo "Usage: $0 [--update-baseline] [--golden-dir DIR] [--app BUNDLE] [--only contracts|visual|interactions]" >&2
  exit 2
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --update-baseline)
      UPDATE=1
      shift
      ;;
    --golden-dir)
      [ "$#" -ge 2 ] || usage
      GOLDEN_ARG="$2"
      shift 2
      ;;
    --app)
      [ "$#" -ge 2 ] || usage
      APP_ARG="$2"
      shift 2
      ;;
    --only)
      [ "$#" -ge 2 ] || usage
      ONLY="$2"
      shift 2
      ;;
    -h|--help)
      usage
      ;;
    *)
      echo "verify-baseline: unknown option: $1" >&2
      usage
      ;;
  esac
done

case "$ONLY" in
  ""|contracts|visual|interactions) ;;
  *)
    echo "verify-baseline: invalid --only value: $ONLY" >&2
    usage
    ;;
esac

if [ "$(uname -s)" != "Darwin" ]; then
  if [ "$ONLY" = "" ] || [ "$ONLY" = "contracts" ]; then
    echo "[1/1] Running contracts check on $(uname -s)..."
    python3 -I -B "$ROOT/scripts/baseline/check_contracts.py"
    exit 0
  fi
  echo "verify-baseline: live macOS WindowServer/AppKit suites skipped on $(uname -s)"
  exit 0
fi

# Resolve golden directory via explicit flag, env var, or local git configuration.
if [ -n "$GOLDEN_ARG" ]; then
  GOLDEN_DIR="$GOLDEN_ARG"
elif [ -n "${ASS_BASELINE_GOLDEN:-}" ]; then
  GOLDEN_DIR="$ASS_BASELINE_GOLDEN"
else
  CFG_DIR="$(git -C "$ROOT" config --get ass.baseline-golden 2>/dev/null || true)"
  if [ -n "$CFG_DIR" ]; then
    GOLDEN_DIR="$CFG_DIR"
  else
    GOLDEN_DIR="$ROOT/target/baseline-golden"
  fi
fi
case "$GOLDEN_DIR" in
  /*) ;;
  *) GOLDEN_DIR="$ROOT/$GOLDEN_DIR" ;;
esac

if [ "$UPDATE" != "1" ] && { [ -z "$ONLY" ] || [ "$ONLY" = "visual" ]; }; then
  if [ ! -d "$GOLDEN_DIR" ] || [ -z "$(find "$GOLDEN_DIR" -maxdepth 1 -name '*.png' -print -quit 2>/dev/null)" ]; then
    echo "verify-baseline: FAIL — golden baseline PNGs missing in $GOLDEN_DIR (pass --update-baseline to initialize)" >&2
    exit 1
  fi
fi

if [ -z "$ONLY" ] || [ "$ONLY" = "contracts" ]; then
  echo "[1/3] Locking DOM hooks, copy labels, C++ IPC parity, CSP & 2-color tokens..."
  python3 -I -B "$ROOT/scripts/baseline/check_contracts.py"
fi

if [ -z "$ONLY" ] || [ "$ONLY" = "visual" ]; then
  echo "[2/3] Locking WindowServer + CDP pixel & geometry baselines ($GOLDEN_DIR)..."
  set -- --golden-dir "$GOLDEN_DIR"
  [ "$UPDATE" = "1" ] && set -- "$@" --update-baseline
  [ -n "$APP_ARG" ] && set -- "$@" --app "$APP_ARG"
  python3 -I -B "$ROOT/scripts/baseline/check_visual_lock.py" "$@"
fi

if [ -z "$ONLY" ] || [ "$ONLY" = "interactions" ]; then
  echo "[3/3] Verifying interactive wiring, motion physics, glass corners & agent E2E..."
  set --
  [ -n "$APP_ARG" ] && set -- "$@" --app "$APP_ARG"
  python3 -I -B "$ROOT/scripts/baseline/check_interactions.py" "$@"
fi

echo "verify-baseline: ALL BASELINE LOCK CHECKS PASSED."
