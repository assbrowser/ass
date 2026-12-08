#!/bin/sh
# ass — Unified repo verification (no visible browser windows, no target/release/ass.app).
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

TMP_VERIFY="$(mktemp -d /tmp/ass-verify.XXXXXX)"
trap 'rm -rf "$TMP_VERIFY"' EXIT

echo "[1/8] Checking crates/ass-mcp (cargo fmt, clippy, test, release build)..."
cargo fmt --check
cargo clippy --all-targets -- -D warnings
cargo test --locked
cargo build --release --locked --bins

echo "[2/8] Checking crates/ass-sync (cargo fmt, clippy, test)..."
(
  cd "$ROOT/crates/ass-sync"
  cargo fmt --check
  cargo clippy --all-targets -- -D warnings
  cargo test --locked
)

echo "[3/8] Checking crates/ass-agent (cargo fmt, clippy, test)..."
(
  cd "$ROOT/crates/ass-agent"
  cargo fmt --check
  cargo clippy --all-targets -- -D warnings
  cargo test --locked
)

echo "[4/8] Checking crates/ass-perf (cargo fmt, clippy, test)..."
(
  cd "$ROOT/crates/ass-perf"
  cargo fmt --check
  cargo clippy --all-targets -- -D warnings
  cargo test --locked
)

echo "[5/8] Checking tracked file hygiene, shell scripts (sh/bash -n), and patch dry-run..."
git diff --check
git diff --check "$(git hash-object -t tree /dev/null)" HEAD -- \
  .github .gitignore CONTRIBUTING.md Cargo.lock Cargo.toml LICENSE README.md SECURITY.md \
  chromium crates deploy design/app-icon design/chrome-spec.html \
  design/shell-prototype.html design/tokens.css docs/ARCHITECTURE.md \
  docs/CODEBASE_MAP.md docs/DESIGN.md docs/SELF_HOSTING.md \
  packaging resources rust-toolchain.toml scripts webui
BAD_TRACKED="$(git ls-files -- ':(glob)**/.DS_Store' ':(glob)**/*.pyc' ':(glob)**/__pycache__/**')"
if [ -n "$BAD_TRACKED" ]; then
  printf '%s\n' "$BAD_TRACKED" >&2
  echo "verify-all: forbidden metadata or bytecode files are tracked!" >&2
  exit 1
fi
git ls-files -- '*.sh' | while IFS= read -r script; do
  case "$(head -n 1 "$script")" in
    *bash*) bash -n "$script" ;;
    *) sh -n "$script" ;;
  esac
done
if command -v node >/dev/null 2>&1; then
  git ls-files -z -- '*.js' '*.mjs' | xargs -0 -n 1 node --check >/dev/null
fi
sh "$ROOT/chromium/patches/apply.sh" --dry-run "$TMP_VERIFY/chromium-src" >/dev/null

echo "[6/8] Checking all tracked Python (.py) and JSON (.json) files..."
git ls-files -z -- '*.py' | xargs -0 python3 -I -B -W error::SyntaxWarning -c '
import sys
for path in sys.argv[1:]:
    with open(path, "rb") as f:
        compile(f.read(), path, "exec")
print("compiled", len(sys.argv) - 1, "python files cleanly")
'
git ls-files -z -- '*.json' | xargs -0 python3 -I -B -c '
import json, sys
for path in sys.argv[1:]:
    with open(path, "rb") as f:
        json.load(f)
print("loaded", len(sys.argv) - 1, "json files cleanly")
'

echo "[7/8] Checking WebUI tokens, CSS colors, CSP hygiene, and JS syntax..."
python3 -I -B "$ROOT/scripts/check-webui-tokens.py"

echo "[8/8] Running offline script tests (install_test.py, guard_test.py, appprobe_test.py)..."
if [ "$(uname -s)" = "Darwin" ]; then
  python3 -I -B "$ROOT/scripts/install_test.py"
  python3 -I -B "$ROOT/scripts/guard_test.py"
  swiftc -O -o "$TMP_VERIFY/appprobe" "$ROOT/scripts/appprobe.swift"
  python3 -I -B "$ROOT/scripts/appprobe_test.py" "$TMP_VERIFY/appprobe"
else
  echo "skipping macOS-only offline tests on $(uname -s)"
fi

echo "verify-all: ALL CHECKS PASSED."
