#!/bin/sh
# Inside-out macOS signing for Chromium 158 ass.app.
# Requires a real Apple Developer ID identity (`ASS_SIGN_IDENTITY`) with
# Hardened Runtime (`--options runtime`) + timestamp for release builds
# (`--release` or `ASS_REQUIRE_DEVELOPER_ID=1`). Local dev builds fall back to
# ad-hoc signing (`-`, without `--options runtime` since ad-hoc has no Team ID).
set -eu

REQUIRE_DEV_ID="${ASS_REQUIRE_DEVELOPER_ID:-0}"
if [ "${1:-}" = "--release" ]; then
    REQUIRE_DEV_ID=1
    shift
fi

if [ "$#" -lt 1 ]; then
    echo "usage: $0 [--release] <path/to/ass.app>" >&2
    exit 2
fi

APP="$1"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
APP_ENT="$ROOT/chromium/entitlements/app.plist"
JIT_ENT="$ROOT/chromium/entitlements/helper-jit.plist"
PROV_PROFILE="${ASS_PROVISION_PROFILE:-$ROOT/chromium/entitlements/embedded.provisionprofile}"
IDENTITY="${ASS_SIGN_IDENTITY:--}"
TMP_APP_ENT=""

cleanup_sign_tmp() {
    if [ -n "$TMP_APP_ENT" ] && [ -f "$TMP_APP_ENT" ]; then
        rm -f "$TMP_APP_ENT"
    fi
}
trap cleanup_sign_tmp EXIT INT TERM

if [ "$REQUIRE_DEV_ID" = "1" ] && [ "$IDENTITY" = "-" ]; then
    echo "sign-mac: refusing ad-hoc signature for release build (set ASS_SIGN_IDENTITY)" >&2
    exit 1
fi

if [ ! -d "$APP/Contents/Frameworks" ]; then
    echo "sign-mac: missing $APP/Contents/Frameworks" >&2
    exit 1
fi

# Optional Apple Developer ID provisioning profile enables restricted macOS
# Touch ID & iCloud Keychain Passkey entitlements without AMFI SIGKILL.
SIGN_APP_ENT="$APP_ENT"
if [ "$IDENTITY" != "-" ] && [ -f "$PROV_PROFILE" ]; then
    cp "$PROV_PROFILE" "$APP/Contents/embedded.provisionprofile"
    TMP_APP_ENT="$(mktemp -t ass-app-ent.XXXXXX.plist)"
    python3 - "$APP_ENT" "$PROV_PROFILE" "$TMP_APP_ENT" <<'PY'
import plistlib, subprocess, sys
base_path, prof_path, out_path = sys.argv[1], sys.argv[2], sys.argv[3]
with open(base_path, "rb") as f:
    ent = plistlib.load(f)
cms = subprocess.check_output(["/usr/bin/security", "cms", "-D", "-i", prof_path])
prof = plistlib.loads(cms)
pent = prof.get("Entitlements", {})
for key in (
    "com.apple.application-identifier",
    "com.apple.developer.team-identifier",
    "com.apple.developer.web-browser.public-key-credential",
):
    if key in pent:
        ent[key] = pent[key]
team = pent.get("com.apple.developer.team-identifier", "")
if "keychain-access-groups" in pent and team:
    ent["keychain-access-groups"] = [
        f"{team}.dev.ass.browser.webauthn",
        f"{team}.dev.ass.browser.webauthn-uvk",
        f"{team}.dev.ass.browser.unexportable-keys",
        f"{team}.dev.ass.browser",
    ]
with open(out_path, "wb") as f:
    plistlib.dump(ent, f)
PY
    SIGN_APP_ENT="$TMP_APP_ENT"
    echo "sign-mac: embedded provisioning profile + macOS Passkey/Keychain entitlements from $PROV_PROFILE"
fi

sign_item() {
    target="$1"
    ent="${2:-}"
    if [ "$IDENTITY" = "-" ]; then
        # Ad-hoc signatures have no Apple Team ID, so macOS Hardened Runtime
        # Library Validation rejects loading ass Framework.framework by Team ID.
        # Local ad-hoc builds keep strict entitlements without --options runtime;
        # setting ASS_SIGN_IDENTITY enables full Hardened Runtime + Library Validation.
        if [ -n "$ent" ]; then
            /usr/bin/codesign --force --entitlements "$ent" --sign - "$target"
        else
            /usr/bin/codesign --force --sign - "$target"
        fi
    else
        if [ -n "$ent" ]; then
            /usr/bin/codesign --force --options runtime --timestamp --entitlements "$ent" --sign "$IDENTITY" "$target"
        else
            /usr/bin/codesign --force --options runtime --timestamp --sign "$IDENTITY" "$target"
        fi
    fi
}

FW_VER="$APP/Contents/Frameworks/ass Framework.framework/Versions/Current"
if [ ! -d "$FW_VER" ]; then
    echo "sign-mac: missing $FW_VER" >&2
    exit 1
fi

# 1. Sign nested dylibs & standalone helper executables first.
if [ -d "$FW_VER/Libraries" ]; then
    for lib in "$FW_VER/Libraries"/*.dylib "$FW_VER/Libraries"/*.so; do
        [ -e "$lib" ] || continue
        sign_item "$lib"
    done
fi
for bin in "$FW_VER/Helpers"/*; do
    [ -f "$bin" ] && [ -x "$bin" ] || continue
    sign_item "$bin"
done
# Bundle the unified Rust `ass` CLI (`ass mcp` + shell commands + `ass skill install`)
# inside Ass.app/Contents/Helpers/ass before signing. Fail loudly if missing so
# we never ship a bundle without its CLI.
if [ ! -x "$ROOT/target/release/ass" ]; then
    echo "sign-mac: missing $ROOT/target/release/ass — build crates/ass-mcp (--release) first" >&2
    exit 1
fi
mkdir -p "$APP/Contents/Helpers"
cp -f "$ROOT/target/release/ass" "$APP/Contents/Helpers/ass"
chmod 0755 "$APP/Contents/Helpers/ass"
if [ -d "$APP/Contents/Helpers" ]; then
    for bin in "$APP/Contents/Helpers"/*; do
        [ -f "$bin" ] && [ -x "$bin" ] || continue
        sign_item "$bin"
    done
fi

# 2. Sign helper .app bundles with least-privilege entitlements (JIT only on Renderer & GPU).
for helper in "$FW_VER/Helpers"/*.app; do
    [ -d "$helper" ] || continue
    case "$(basename "$helper")" in
        *"(Renderer).app"|*"(Aperitif Renderer).app"|*"(GPU).app"|*"(Aperitif GPU).app")
            sign_item "$helper" "$JIT_ENT"
            ;;
        *)
            sign_item "$helper"
            ;;
    esac
done

# 3. Sign framework and main app bundle (no JIT / no disable-library-validation on browser).
sign_item "$APP/Contents/Frameworks/ass Framework.framework"
sign_item "$APP" "$SIGN_APP_ENT"

# 4. Verify deep + strict signature integrity.
/usr/bin/codesign --verify --deep --strict "$APP"
if [ "$IDENTITY" = "-" ]; then
    echo "sign-mac: OK — ad-hoc signed with strict entitlements and verified $APP (set ASS_SIGN_IDENTITY for Hardened Runtime + notarization)"
else
    echo "sign-mac: OK — signed with Hardened Runtime + timestamp (identity: $IDENTITY) and verified $APP"
fi
