#!/bin/sh
# Puts the release build where the app is opened from.
#
#   scripts/install.sh            # to target/release/ass.app
#   scripts/install.sh FOLDER     # to FOLDER/ass.app
#
# Builds live in target/<profile>/app.noindex/, which Spotlight does not list, and
# the tests run them from there. This is the only step that replaces the app in
# use. It refuses while that app runs, and it swaps the whole bundle with one
# rename, so a copy that fails leaves the old app as it was.
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${ASS_INSTALL_SRC:-$ROOT/target/release/app.noindex/ass.app}"
DEST="${1:-$ROOT/target/release}/ass.app"
LEGACY="$(dirname "$DEST")/Ass.app"
STAGE="$(dirname "$DEST")/.ass-install.noindex"

stop() { echo "install: $1" >&2; exit 1; }
# An install hold: while the file .install-hold is at the top of the repository, the app in use
# is not replaced. The file says why and what lifts it. An install into another FOLDER, as the
# tests make, is not held.
if [ -z "${1:-}" ] && [ -e "$ROOT/.install-hold" ]; then
  echo "install: refused: an install hold is in force. Nothing was changed." >&2
  cat "$ROOT/.install-hold" >&2
  exit 1
fi
inode() { stat -f '%d:%i' "$1" 2>/dev/null; }
sha() { shasum -a 256 "$1" | cut -c1-64; }
# True while any process runs from the app at $DEST; stops the script when it cannot
# tell. A path under $DEST counts as it is. Chromium also starts the app under other
# names for the same file, its clone of our own app, so a path under this
# repository's target/ or under a folder named dev.ass.browser.code_sign_clone is compared by device and inode with the main
# binary. No other program's path is looked at, and none is printed.
running() {
  want="$(inode "$DEST/Contents/MacOS/ass")"
  [ -z "$want" ] && [ -d "$LEGACY" ] && want="$(inode "$LEGACY/Contents/MacOS/Ass")"
  [ -n "$want" ] || return 1
  dest="$(cd "$(dirname "$DEST")" && pwd -P)/ass.app"
  legacy="$(cd "$(dirname "$DEST")" && pwd -P)/Ass.app"
  list="$(ps -axo comm=)" && [ -n "$list" ] || stop "the process list could not be read. Nothing was changed."
  found=1
  while IFS= read -r exe; do
    case "$exe" in
      "$DEST"/* | "$dest"/* | "$LEGACY"/* | "$legacy"/*) found=0 ;;
      "$ROOT"/target/* | */dev.ass.browser.code_sign_clone/*)
        got="$(inode "$exe")" || stop "a process of a build of ass could not be compared with $DEST. Nothing was changed."
        [ "$got" = "$want" ] && found=0 ;;
    esac
  done <<EOF
$list
EOF
  return $found
}

[ -x "$SRC/Contents/MacOS/ass" ] || stop "no release build at $SRC. Build Chromium 158 first (or set ASS_INSTALL_SRC to a Chromium 158 ass.app)"
[ -d "$(dirname "$DEST")" ] || stop "$(dirname "$DEST") is not a folder"
codesign --verify --deep --strict "$SRC" >/dev/null 2>&1 || stop "code signature verification failed for $SRC. Nothing was changed."
QUARANTINE="$(plutil -extract LSFileQuarantineEnabled raw "$SRC/Contents/Info.plist" 2>/dev/null || true)"
[ "$QUARANTINE" = "true" ] || stop "LSFileQuarantineEnabled is not true in $SRC/Contents/Info.plist (got '${QUARANTINE:-missing}'). Nothing was changed."
running && stop "ass is running from $DEST. Quit it first. Nothing was changed."

rm -rf "$STAGE"
mkdir "$STAGE"
trap 'rm -rf "$STAGE"' EXIT
ditto "$SRC" "$STAGE/ass.app"
[ "$(sha "$STAGE/ass.app/Contents/MacOS/ass")" = "$(sha "$SRC/Contents/MacOS/ass")" ] || stop "the copy differs from the build. Nothing was changed."
codesign --verify --deep --strict "$STAGE/ass.app" >/dev/null 2>&1 || stop "staged bundle failed code signature verification. Nothing was changed."

running && stop "ass was started from $DEST during the copy. Quit it first. Nothing was changed."
if [ -e "$DEST" ]; then
  mv "$DEST" "$STAGE/old.app"
elif [ -e "$LEGACY" ]; then
  mv "$LEGACY" "$STAGE/old.app"
fi
mv "$STAGE/ass.app" "$DEST"
# The copy keeps the build folder's dates, so without this the Finder shows the day the first
# build was made there, whatever is installed.
touch "$DEST"

echo "installed: $DEST"
echo "program:   sha256 $(sha "$DEST/Contents/MacOS/ass")"

# The swap puts a new folder under the old path, and the system's list of apps (LaunchServices)
# still describes the folder that was replaced. The entry of the app in use is renewed, so that
# the list and the file index name the same folder. An install into another FOLDER is not listed.
LS=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
if [ -z "${1:-}" ]; then
  "$LS" -f "$DEST" || echo "install: the app's entry in the system's list was not renewed." >&2
fi

# The system's list of apps (LaunchServices) holds every copy of the app that was started, the
# tests' copies included, under the installed app's own name. After an install of the app in use
# those copies are taken out of it (scripts/ls-clean.sh). An install into another FOLDER leaves
# the list alone. The install stands whatever this step says.
if [ -z "${1:-}" ]; then
  if out="$(sh "$ROOT/scripts/ls-clean.sh" --remove)"; then
    echo "app list:  $(echo "$out" | tail -n 1)"
  else
    echo "install: the system's app list was not cleaned of the test copies. Run scripts/ls-clean.sh --remove." >&2
    echo "$out" | tail -n 3 >&2
  fi
fi
