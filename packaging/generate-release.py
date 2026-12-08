#!/usr/bin/env python3
"""Local-only release packaging generator for Ass (DMG, .zip, SHA256SUMS, Cask, unsigned manifest).

Never pushes, uploads, or deploys anything.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import plistlib
import re
import subprocess
import sys


CASK_TEMPLATE = """cask "ass" do
  arch arm: "arm64"

  version "{version}"
  sha256 "{dmg_sha256}"

  url "{base_url}/v#{{version}}/Ass-#{{version}}-#{{arch}}.dmg",
      verified: "{verified_host}/"
  name "ass"
  desc "Fast, private macOS browser built on Chromium and Rust for humans and AI agents"
  homepage "https://assbrowser.com/"

  livecheck do
    url "{base_url}/manifest.json"
    strategy :json do |json|
      json.dig("payload", "app_version") || json["app_version"]
    end
  end

  depends_on macos: ">= :sonoma"

  app "ass.app"
  binary "#{{appdir}}/ass.app/Contents/Helpers/ass", target: "ass"

  zap trash: [
    "~/Library/Application Support/Ass",
    "~/Library/Caches/Ass",
    "~/Library/Preferences/dev.ass.browser.plist",
    "~/Library/Saved Application State/dev.ass.browser.savedState",
  ]
end
"""


def sha256_file(path: pathlib.Path) -> tuple[str, int]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def read_app_version(app_path: pathlib.Path) -> str:
    plist_path = app_path / "Contents" / "Info.plist"
    with plist_path.open("rb") as f:
        plist = plistlib.load(f)
    ver = str(plist.get("CFBundleShortVersionString", "")).strip()
    if not ver:
        raise RuntimeError(f"missing CFBundleShortVersionString in {plist_path}")
    return ver


def main() -> int:
    repo = pathlib.Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", type=pathlib.Path, default=repo / "target/release/app.noindex/ass.app")
    ap.add_argument("--dmg", type=pathlib.Path, required=True)
    ap.add_argument("--out-dir", type=pathlib.Path, required=True)
    ap.add_argument("--version", default="")
    ap.add_argument("--epoch", type=int, default=1)
    ap.add_argument("--base-url", default="https://updates.assbrowser.com")
    ap.add_argument("--cask-out", type=pathlib.Path, default=repo / "packaging/homebrew/Casks/ass.rb")
    ap.add_argument("--sign-bin", type=pathlib.Path, default=None)
    ap.add_argument("--private-key-json", type=pathlib.Path, default=None)
    ap.add_argument("--expires-days", type=int, default=180)
    args = ap.parse_args()

    app_path = args.app.resolve()
    dmg_path = args.dmg.resolve()
    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    if not app_path.is_dir():
        raise SystemExit(f"missing app bundle: {app_path}")
    if not dmg_path.is_file():
        raise SystemExit(f"missing DMG file: {dmg_path}")

    version = args.version.strip() or read_app_version(app_path)
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise SystemExit(f"unsupported semver '{version}'")

    base_url = args.base_url.rstrip("/")
    verified_host = re.sub(r"^https?://", "", base_url).split("/", 1)[0]

    zip_name = f"Ass-{version}-mac-arm64.zip"
    zip_path = out_dir / zip_name
    if zip_path.exists():
        zip_path.unlink()
    subprocess.run(
        ["/usr/bin/ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", str(app_path), str(zip_path)],
        check=True,
    )

    dmg_sha, dmg_size = sha256_file(dmg_path)
    zip_sha, zip_size = sha256_file(zip_path)

    sums_path = out_dir / "SHA256SUMS.txt"
    sums_path.write_text(
        f"{dmg_sha}  {dmg_path.name}\n{zip_sha}  {zip_path.name}\n",
        encoding="utf-8",
    )

    import time

    now_unix = int(time.time())
    payload = {
        "schema": "ass-update-manifest-v1",
        "channel": "official",
        "epoch": args.epoch,
        "expires_at_unix": now_unix + max(1, args.expires_days) * 86400,
        "published_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now_unix)),
        "artifacts": {
            "app_release_mac_arm64": {
                "version": version,
                "url": f"{base_url}/v{version}/{zip_name}",
                "sha256": zip_sha,
                "size_bytes": zip_size,
            },
            "dmg_mac_arm64": {
                "version": version,
                "url": f"{base_url}/v{version}/{dmg_path.name}",
                "sha256": dmg_sha,
                "size_bytes": dmg_size,
            },
        },
    }
    unsigned_path = out_dir / "manifest.unsigned.json"
    unsigned_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    if args.sign_bin and args.private_key_json:
        signed_path = out_dir / "manifest.json"
        subprocess.run(
            [
                str(args.sign_bin),
                "sign",
                str(args.private_key_json),
                str(unsigned_path),
                str(signed_path),
            ],
            check=True,
        )

    cask_text = CASK_TEMPLATE.format(
        version=version,
        dmg_sha256=dmg_sha,
        base_url=base_url,
        verified_host=verified_host,
    )
    args.cask_out.parent.mkdir(parents=True, exist_ok=True)
    args.cask_out.write_text(cask_text, encoding="utf-8")

    print(
        json.dumps(
            {
                "ok": True,
                "version": version,
                "dmg": str(dmg_path),
                "dmg_sha256": dmg_sha,
                "dmg_size_bytes": dmg_size,
                "zip": str(zip_path),
                "zip_sha256": zip_sha,
                "zip_size_bytes": zip_size,
                "checksums": str(sums_path),
                "manifest_unsigned": str(unsigned_path),
                "cask": str(args.cask_out),
            },
            indent=2,
        )
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
