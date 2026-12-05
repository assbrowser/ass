#!/bin/sh
# The system's app list (LaunchServices): remove the entries of our own test copies, and only those.
#
# A copy of the app that was started is in that list afterwards, with helper apps of its own,
# under the installed app's own name and identifier. A folder named *.noindex keeps a copy out of
# Spotlight's FILE index, not out of this list. So after test runs the list holds many copies
# named like the installed app. scripts/install.sh runs this after it replaced the app in use.
#
# An entry is ours when its path is under this repository's target/ folder. The installed app
# (target/release/ass.app, and what is inside it) is never touched, and neither is a copy that a
# process runs from right now. Nothing but our own paths is printed.
#
#   scripts/ls-clean.sh            lists what it would remove and changes nothing
#   scripts/ls-clean.sh --remove   removes, then reads the list again and says what is left
#
# Reversible: starting a copy adds it again. Exit code 0 when nothing of ours is left but the
# installed app and the copies in use, 3 when something is, 1 on a usage or system error.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
T="$ROOT/target/"
KEEP="$ROOT/target/release/ass.app"
LS=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
MODE="${1:-}"
case "$MODE" in ""|--remove) ;; *) echo "usage: scripts/ls-clean.sh [--remove]" >&2; exit 1 ;; esac
[ -x "$LS" ] || { echo "ls-clean: lsregister is not at its usual place" >&2; exit 1; }
TMP="$(mktemp -d)" || exit 1
trap 'rm -rf "$TMP"' EXIT

# Our own paths in the list, the installed app's left out. The dump holds every program on the
# Mac: only the lines under our own folder leave this function.
ours() {
  "$LS" -dump 2>/dev/null | sed -n 's/^path: *\(.*\) (0x[0-9a-f]*)$/\1/p' | grep -F "$T" | sort -u > "$TMP/all"
  : > "$1"
  while IFS= read -r p; do
    case "$p" in "$KEEP"|"$KEEP"/*) continue ;; esac
    case "$p" in "$T"*) echo "$p" >> "$1" ;; esac
  done < "$TMP/all"
}

ours "$TMP/before"
# The copies in use: the process list is read for program paths under our own folder only.
ps -axo comm= | grep -F "$T" > "$TMP/running" || true
echo "ours in the app list: $(wc -l < "$TMP/before" | tr -d ' ') entries"
removed=0; skipped=0
while IFS= read -r p; do
  top="$(echo "$p" | sed 's#\.app/.*#.app#')"
  if grep -q -F "$top/" "$TMP/running"; then
    echo "in use, left alone: $p"; skipped=$((skipped + 1)); continue
  fi
  if [ "$MODE" = "--remove" ]; then
    "$LS" -u "$p" > /dev/null 2>&1
    removed=$((removed + 1))
  else
    echo "would remove: $p"
  fi
done < "$TMP/before"
[ "$MODE" = "--remove" ] || exit 0

ours "$TMP/after"
left=0
while IFS= read -r p; do
  top="$(echo "$p" | sed 's#\.app/.*#.app#')"
  grep -q -F "$top/" "$TMP/running" && continue
  left=$((left + 1))
  [ "$left" -le 40 ] && echo "STILL THERE: $p"
done < "$TMP/after"
kept="$(grep -c -F "$KEEP" "$TMP/all" || true)"
echo "asked to remove: $removed; in use and left alone: $skipped; still there: $left; the installed app's own entries: $kept"
[ "$left" = 0 ] || exit 3
