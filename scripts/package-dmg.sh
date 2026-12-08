#!/usr/bin/env bash
# Ass — Build, sign, notarize, and verify the branded monochrome DMG locally.
# Usage: scripts/package-dmg.sh [--release] [--notarize] [--app <ass.app>] [--out <Ass.dmg>] [--no-finder]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP_PATH="$ROOT/target/release/app.noindex/ass.app"
OUT_DMG=""
VERSION=""
RELEASE=0
NOTARIZE=0
USE_FINDER=1
BG_PREVIEW_PNG=""
NOTARY_PROFILE="${ASS_NOTARY_PROFILE:-ass-notary}"
SIGN_IDENTITY="${ASS_SIGN_IDENTITY:-}"
VOL_NAME="ass"

while [ $# -gt 0 ]; do
  case "$1" in
    --release)
      RELEASE=1
      shift
      ;;
    --notarize)
      NOTARIZE=1
      shift
      ;;
    --no-finder)
      USE_FINDER=0
      shift
      ;;
    --app)
      APP_PATH="$2"
      shift 2
      ;;
    --out)
      OUT_DMG="$2"
      shift 2
      ;;
    --version)
      VERSION="$2"
      shift 2
      ;;
    --bg-preview)
      BG_PREVIEW_PNG="$2"
      shift 2
      ;;
    *)
      echo "package-dmg.sh: unknown option '$1'" >&2
      exit 2
      ;;
  esac
done

if [ "$RELEASE" = "1" ] && [ -z "$SIGN_IDENTITY" ]; then
  SIGN_IDENTITY="Developer ID Application: UNRLZD Limited (GHRAWHF7DJ)"
fi

if [ ! -d "$APP_PATH" ] || [ -L "$APP_PATH" ]; then
  echo "package-dmg.sh: missing non-symlink app bundle at $APP_PATH" >&2
  exit 1
fi
PLIST="$APP_PATH/Contents/Info.plist"
if [ ! -f "$PLIST" ]; then
  echo "package-dmg.sh: missing $PLIST" >&2
  exit 1
fi
if [ -z "$VERSION" ]; then
  VERSION="$(/usr/bin/plutil -extract CFBundleShortVersionString raw "$PLIST")"
fi
if [ -z "$OUT_DMG" ]; then
  OUT_DMG="$ROOT/target/release/app.noindex/Ass-${VERSION}-arm64.dmg"
fi

BUNDLE_ID="$(/usr/bin/plutil -extract CFBundleIdentifier raw "$PLIST")"
QUARANTINE_FLAG="$(/usr/bin/plutil -extract LSFileQuarantineEnabled raw "$PLIST" 2>/dev/null || true)"
if [ "$BUNDLE_ID" != "dev.ass.browser" ] || [ "$QUARANTINE_FLAG" != "true" ]; then
  echo "package-dmg.sh: Info.plist check failed (bundle=$BUNDLE_ID quarantine=$QUARANTINE_FLAG)" >&2
  exit 1
fi

echo "==> Verifying source bundle ($APP_PATH)..."
/usr/bin/codesign --verify --deep --strict "$APP_PATH"
if [ "$RELEASE" = "1" ]; then
  /usr/sbin/spctl -a -vvv -t exec "$APP_PATH"
fi

TMP_WORK="$(mktemp -d /tmp/ass-dmg.XXXXXX)"
RW_DEV=""
VERIFY_DEV=""
cleanup() {
  if [ -n "$RW_DEV" ]; then
    /usr/bin/hdiutil detach "$RW_DEV" -quiet >/dev/null 2>&1 || /usr/bin/hdiutil detach -force "$RW_DEV" -quiet >/dev/null 2>&1 || true
  fi
  if [ -n "$VERIFY_DEV" ]; then
    /usr/bin/hdiutil detach "$VERIFY_DEV" -quiet >/dev/null 2>&1 || /usr/bin/hdiutil detach -force "$VERIFY_DEV" -quiet >/dev/null 2>&1 || true
  fi
  rm -rf "$TMP_WORK"
}
trap cleanup EXIT

STAGING="$TMP_WORK/stage"
mkdir -p "$STAGING/.background"
echo "==> Copying app bundle and generating monochrome HiDPI DMG artwork..."
/usr/bin/ditto "$APP_PATH" "$STAGING/ass.app"
ln -s /Applications "$STAGING/Applications"

BG_BIN="$TMP_WORK/dmg-bg"
/usr/bin/swiftc -O -framework AppKit -o "$BG_BIN" "$ROOT/scripts/dmg-bg.swift"
BG_ARGS=(--out "$STAGING/.background/dmg-bg.tiff" --version "$VERSION")
if [ -n "$BG_PREVIEW_PNG" ]; then
  BG_ARGS+=(--preview-png "$BG_PREVIEW_PNG")
fi
"$BG_BIN" "${BG_ARGS[@]}"
/usr/bin/chflags hidden "$STAGING/.background"

RW_DMG="$TMP_WORK/Ass-rw.dmg"
echo "==> Creating read/write DMG container..."
/usr/bin/hdiutil create -quiet \
  -srcfolder "$STAGING" \
  -volname "$VOL_NAME" \
  -fs HFS+ \
  -fsargs "-c c=64,a=16,e=16" \
  -format UDRW \
  "$RW_DMG"

ATTACH_OUT="$(/usr/bin/hdiutil attach -readwrite -noverify -noautoopen "$RW_DMG")"
RW_DEV="$(printf '%s\n' "$ATTACH_OUT" | /usr/bin/awk '/^\/dev\// { print $1; exit }')"
MNT_RW="$(printf '%s\n' "$ATTACH_OUT" | /usr/bin/awk -F'\t' '/\/Volumes\// { print $NF; exit }')"
if [ -z "$RW_DEV" ] || [ -z "$MNT_RW" ]; then
  echo "package-dmg.sh: could not determine attached device/volume for $RW_DMG" >&2
  exit 1
fi
MOUNTED_VOL_NAME="$(basename "$MNT_RW")"

if [ "$USE_FINDER" = "1" ] && /usr/bin/pgrep -x Finder >/dev/null 2>&1; then
  echo "==> Applying Finder icon layout and monochrome background ($MOUNTED_VOL_NAME)..."
  /usr/bin/osascript <<OSA
with timeout of 30 seconds
  tell application "Finder"
    tell disk "$MOUNTED_VOL_NAME"
      open
      set current view of container window to icon view
      set toolbar visible of container window to false
      set statusbar visible of container window to false
      set bounds of container window to {140, 120, 860, 608}
      set opts to icon view options of container window
      set arrangement of opts to not arranged
      set icon size of opts to 104
      set text size of opts to 13
      set background picture of opts to file ".background:dmg-bg.tiff"
      set position of item "ass.app" of container window to {200, 221}
      set position of item "Applications" of container window to {520, 221}
      try
        set position of item ".background" of container window to {360, 860}
      end try
      try
        set position of item ".fseventsd" of container window to {520, 860}
      end try
      close
      open
      update without registering applications
      delay 1
      close
    end tell
  end tell
end timeout
OSA
  if [ ! -f "$MNT_RW/.DS_Store" ]; then
    echo "package-dmg.sh: Finder layout failed to write .DS_Store" >&2
    exit 1
  fi
fi

# Remove macOS metadata dirs before converting to read-only DMG so dotfiles
# like .fseventsd do not clutter the window even when Cmd+Shift+. is enabled.
rm -rf "$MNT_RW/.fseventsd" "$MNT_RW/.Trashes" "$MNT_RW/.Spotlight-V100" >/dev/null 2>&1 || true
/usr/bin/chflags hidden "$MNT_RW/.background" >/dev/null 2>&1 || true

sync
/bin/sleep 1
/usr/bin/hdiutil detach "$RW_DEV" -quiet
RW_DEV=""

mkdir -p "$(dirname "$OUT_DMG")"
rm -f "$OUT_DMG"
echo "==> Compressing read-only UDZO image ($OUT_DMG)..."
/usr/bin/hdiutil convert -quiet "$RW_DMG" -format UDZO -imagekey zlib-level=9 -o "$OUT_DMG"
/usr/bin/xattr -c "$OUT_DMG" >/dev/null 2>&1 || true

if [ -n "$SIGN_IDENTITY" ]; then
  echo "==> Signing DMG with $SIGN_IDENTITY..."
  /usr/bin/codesign --force --sign "$SIGN_IDENTITY" --timestamp "$OUT_DMG"
  /usr/bin/codesign --verify --strict --verbose=2 "$OUT_DMG"
fi

if [ "$NOTARIZE" = "1" ]; then
  echo "==> Submitting DMG for Apple notarization (profile=$NOTARY_PROFILE)..."
  /usr/bin/xcrun notarytool submit "$OUT_DMG" --keychain-profile "$NOTARY_PROFILE" --wait
  /usr/bin/xcrun stapler staple "$OUT_DMG"
  /usr/bin/xcrun stapler validate "$OUT_DMG"
  /usr/sbin/spctl -a -vvv -t open --context context:primary-signature "$OUT_DMG"
fi

echo "==> Verifying compressed DMG integrity and mounted app signature..."
/usr/bin/hdiutil verify "$OUT_DMG"
MNT_VERIFY="$TMP_WORK/mnt-verify"
mkdir -p "$MNT_VERIFY"
VERIFY_ATTACH="$(/usr/bin/hdiutil attach -readonly -noverify -noautoopen -nobrowse -mountpoint "$MNT_VERIFY" "$OUT_DMG")"
VERIFY_DEV="$(printf '%s\n' "$VERIFY_ATTACH" | /usr/bin/awk '/^\/dev\// { print $1; exit }')"
if [ ! -d "$MNT_VERIFY/ass.app" ] || [ -L "$MNT_VERIFY/ass.app" ] || [ ! -L "$MNT_VERIFY/Applications" ]; then
  echo "package-dmg.sh: mounted DMG missing ass.app or Applications symlink" >&2
  exit 1
fi
/usr/bin/codesign --verify --deep --strict "$MNT_VERIFY/ass.app"
if [ "$RELEASE" = "1" ]; then
  /usr/sbin/spctl -a -vvv -t exec "$MNT_VERIFY/ass.app"
fi
/usr/bin/hdiutil detach "$VERIFY_DEV" -quiet
VERIFY_DEV=""

SHA256="$(/usr/bin/shasum -a 256 "$OUT_DMG" | /usr/bin/awk '{print $1}')"
SIZE_BYTES="$(/usr/bin/stat -f%z "$OUT_DMG")"
echo "DMG READY: $OUT_DMG"
echo "  version: $VERSION"
echo "  size:    $SIZE_BYTES bytes"
echo "  sha256:  $SHA256"
