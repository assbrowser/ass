#!/usr/bin/env python3
"""Shared isolation, CDP, WindowServer, and Swift image helpers for baseline checks."""

from __future__ import annotations

import atexit
import base64
import contextlib
import json
import os
import shutil
import socket
import subprocess
import tempfile
import time
import urllib.request

_HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(_HERE))

_SWIFT_TOOL_SRC = r'''
import AppKit
import CoreGraphics
import Foundation

func fail(_ msg: String) -> Never {
    fputs(msg + "\n", stderr)
    exit(1)
}

func loadCG(_ path: String) -> (CGImage, Double) {
    guard let img = NSImage(contentsOfFile: path),
          let rep = img.representations.first,
          let cg = img.cgImage(forProposedRect: nil, context: nil, hints: nil) else {
        fail("Failed to load image: \(path)")
    }
    let scale = img.size.width > 0 ? Double(rep.pixelsWide) / Double(img.size.width) : 1.0
    return (cg, scale)
}

func rgbaBytes(_ cg: CGImage) -> [UInt8] {
    let w = cg.width
    let h = cg.height
    var buf = [UInt8](repeating: 0, count: w * h * 4)
    let cs = CGColorSpaceCreateDeviceRGB()
    let info = CGImageAlphaInfo.premultipliedLast.rawValue
    guard let ctx = CGContext(data: &buf, width: w, height: h, bitsPerComponent: 8,
                              bytesPerRow: w * 4, space: cs, bitmapInfo: info) else {
        fail("Failed to create CGContext")
    }
    ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h))
    return buf
}

func cmdWindows(_ pidStr: String) {
    guard let pid = Int(pidStr) else { fail("Invalid pid: \(pidStr)") }
    let list = CGWindowListCopyWindowInfo([.optionAll], kCGNullWindowID) as? [[String: Any]] ?? []
    var out: [[String: Any]] = []
    for w in list {
        if let p = w[kCGWindowOwnerPID as String] as? Int, p == pid,
           let b = w[kCGWindowBounds as String] as? [String: Any] {
            out.append([
                "id": (w[kCGWindowNumber as String] as? Int) ?? 0,
                "layer": (w[kCGWindowLayer as String] as? Int) ?? 0,
                "alpha": (w[kCGWindowAlpha as String] as? Double) ?? 1.0,
                "onscreen": (w[kCGWindowIsOnscreen as String] as? Bool) ?? false,
                "x": Int((b["X"] as? Double) ?? 0),
                "y": Int((b["Y"] as? Double) ?? 0),
                "w": Int((b["Width"] as? Double) ?? 0),
                "h": Int((b["Height"] as? Double) ?? 0),
            ])
        }
    }
    let data = try! JSONSerialization.data(withJSONObject: out)
    print(String(data: data, encoding: .utf8)!)
}

func cmdDiff(_ goldPath: String, _ actualPath: String, _ tolStr: String) {
    let tol = Int(tolStr) ?? 2
    let (cgG, _) = loadCG(goldPath)
    let (cgA, _) = loadCG(actualPath)
    let gw = cgG.width, gh = cgG.height
    let aw = cgA.width, ah = cgA.height
    if gw != aw || gh != ah {
        let out: [String: Any] = [
            "sameSize": false, "goldW": gw, "goldH": gh,
            "actualW": aw, "actualH": ah, "diffPx": gw * gh,
            "diffPct": 100.0, "maxDelta": 255
        ]
        let data = try! JSONSerialization.data(withJSONObject: out)
        print(String(data: data, encoding: .utf8)!)
        return
    }
    let bG = rgbaBytes(cgG)
    let bA = rgbaBytes(cgA)
    var diffPx = 0
    var maxDelta = 0
    var i = 0
    let total = gw * gh
    while i < bG.count {
        let dr = abs(Int(bG[i]) - Int(bA[i]))
        let dg = abs(Int(bG[i+1]) - Int(bA[i+1]))
        let db = abs(Int(bG[i+2]) - Int(bA[i+2]))
        let da = abs(Int(bG[i+3]) - Int(bA[i+3]))
        let d = max(max(dr, dg), max(db, da))
        if d > tol { diffPx += 1 }
        if d > maxDelta { maxDelta = d }
        i += 4
    }
    let pct = total > 0 ? (Double(diffPx) * 100.0 / Double(total)) : 0.0
    let out: [String: Any] = [
        "sameSize": true, "goldW": gw, "goldH": gh,
        "actualW": aw, "actualH": ah, "diffPx": diffPx,
        "diffPct": pct, "maxDelta": maxDelta
    ]
    let data = try! JSONSerialization.data(withJSONObject: out)
    print(String(data: data, encoding: .utf8)!)
}

func px(_ buf: [UInt8], _ w: Int, _ h: Int, _ x: Int, _ y: Int) -> (Int, Int, Int, Int) {
    let cx = max(0, min(w - 1, x))
    let cy = max(0, min(h - 1, y))
    let idx = (cy * w + cx) * 4
    return (Int(buf[idx]), Int(buf[idx+1]), Int(buf[idx+2]), Int(buf[idx+3]))
}

func pxDiff(_ a: (Int, Int, Int, Int), _ b: (Int, Int, Int, Int)) -> Int {
    return max(max(abs(a.0 - b.0), abs(a.1 - b.1)), max(abs(a.2 - b.2), abs(a.3 - b.3)))
}

func cmdCheckCorners(_ args: [String]) {
    let path = args[0]
    let (cg, scale) = loadCG(path)
    let w = cg.width, h = cg.height
    let buf = rgbaBytes(cg)
    let outerCorners = [
        px(buf, w, h, 0, 0).3,
        px(buf, w, h, w - 1, 0).3,
        px(buf, w, h, 0, h - 1).3,
        px(buf, w, h, w - 1, h - 1).3,
    ]
    var maxEdgeStep = 0
    var maxCornerStep = 0
    if args.count >= 5 {
        let sx = Int((Double(args[1]) ?? 0) * scale)
        let sy = Int((Double(args[2]) ?? 0) * scale)
        let sw = Int((Double(args[3]) ?? 0) * scale)
        let sh = Int((Double(args[4]) ?? 0) * scale)
        let margin = Int(3.0 * scale)
        let inset = Int(1.0 * scale)
        // Corner pairs: just inside vs just outside window rect when inside main bounds.
        let cornerPairs: [(Int, Int, Int, Int)] = [
            (sx + inset, sy + inset, sx - margin, sy + inset),
            (sx + sw - 1 - inset, sy + inset, sx + sw - 1 + margin, sy + inset),
            (sx + inset, sy + sh - 1 - inset, sx - margin, sy + sh - 1 - inset),
            (sx + sw - 1 - inset, sy + sh - 1 - inset, sx + sw - 1 + margin, sy + sh - 1 - inset),
        ]
        for (ix, iy, ox, oy) in cornerPairs {
            if ix >= 0 && ix < w && iy >= 0 && iy < h && ox >= 0 && ox < w && oy >= 0 && oy < h {
                let d = pxDiff(px(buf, w, h, ix, iy), px(buf, w, h, ox, oy))
                if d > maxCornerStep { maxCornerStep = d }
            }
        }
        // Edge samples: verify shadow fades to 0 before window boundary (zero continuous clip).
        let edgeBands: [[(Int, Int, Int, Int)]] = [
            [-40, -20, 0, 20, 40].map { o in (sx + sw / 2 + o, sy + inset, sx + sw / 2 + o, sy - margin) },
            [-40, -20, 0, 20, 40].map { o in (sx + sw / 2 + o, sy + sh - 1 - inset, sx + sw / 2 + o, sy + sh - 1 + margin) },
            [-40, -20, 0, 20, 40].map { o in (sx + inset, sy + sh / 2 + o, sx - margin, sy + sh / 2 + o) },
            [-40, -20, 0, 20, 40].map { o in (sx + sw - 1 - inset, sy + sh / 2 + o, sx + sw - 1 + margin, sy + sh / 2 + o) },
        ]
        for band in edgeBands {
            var bandMin = Int.max
            for (ix, iy, ox, oy) in band {
                if ix >= 0 && ix < w && iy >= 0 && iy < h && ox >= 0 && ox < w && oy >= 0 && oy < h {
                    let d = pxDiff(px(buf, w, h, ix, iy), px(buf, w, h, ox, oy))
                    if d < bandMin { bandMin = d }
                }
            }
            if bandMin != Int.max && bandMin > maxEdgeStep { maxEdgeStep = bandMin }
        }
    }
    let out: [String: Any] = [
        "w": w, "h": h, "scale": scale,
        "outerCornerAlphas": outerCorners,
        "maxCornerStep": maxCornerStep,
        "maxEdgeStep": maxEdgeStep,
    ]
    let data = try! JSONSerialization.data(withJSONObject: out)
    print(String(data: data, encoding: .utf8)!)
}

func cmdCompositeCrop(_ args: [String]) {
    let mainPath = args[0], ovPath = args[1]
    let dx = Double(args[2]) ?? 0, dy = Double(args[3]) ?? 0
    let outFull = args[4], outTl = args[5], outBl = args[6]
    guard let mainImg = NSImage(contentsOfFile: mainPath),
          let ovImg = NSImage(contentsOfFile: ovPath),
          let mRep = mainImg.representations.first as? NSBitmapImageRep else {
        fail("Failed to load composite inputs")
    }
    let scale = Double(mRep.pixelsWide) / Double(mainImg.size.width)
    let mw = mainImg.size.width
    let mh = mainImg.size.height
    guard let canvas = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: mRep.pixelsWide,
        pixelsHigh: mRep.pixelsHigh,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .deviceRGB,
        bytesPerRow: 0,
        bitsPerPixel: 0
    ) else {
        fail("Failed to create bitmap canvas")
    }
    canvas.size = NSSize(width: mw, height: mh)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: canvas)
    mainImg.draw(in: NSRect(x: 0, y: 0, width: mw, height: mh))
    let ovYBottom = mh - dy - ovImg.size.height
    ovImg.draw(in: NSRect(x: dx, y: ovYBottom, width: ovImg.size.width, height: ovImg.size.height),
               from: .zero, operation: .sourceOver, fraction: 1.0)
    NSGraphicsContext.restoreGraphicsState()
    try! canvas.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: outFull))

    func crop(_ xDip: Double, _ yTopDip: Double, _ wDip: Double, _ hDip: Double, _ dest: String) {
        let rect = CGRect(x: Int(xDip * scale), y: Int(yTopDip * scale),
                          width: Int(wDip * scale), height: Int(hDip * scale))
        let cg = canvas.cgImage!.cropping(to: rect)!
        let rep = NSBitmapImageRep(cgImage: cg)
        try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: dest))
    }
    crop(0, 0, 320, 220, outTl)
    crop(0, mh - 200, 320, 200, outBl)
    let out: [String: Any] = ["scale": scale, "mainW": Int(mw), "mainH": Int(mh),
                              "ovW": Int(ovImg.size.width), "ovH": Int(ovImg.size.height)]
    print(String(data: try! JSONSerialization.data(withJSONObject: out), encoding: .utf8)!)
}

let args = Array(CommandLine.arguments.dropFirst())
guard let cmd = args.first else { fail("Missing command") }
switch cmd {
case "windows":
    guard args.count >= 2 else { fail("windows <pid>") }
    cmdWindows(args[1])
case "diff":
    guard args.count >= 4 else { fail("diff <gold> <actual> <tol>") }
    cmdDiff(args[1], args[2], args[3])
case "corners":
    guard args.count >= 2 else { fail("corners <png> [sx sy sw sh]") }
    cmdCheckCorners(Array(args.dropFirst()))
case "composite":
    guard args.count >= 8 else { fail("composite <main> <ov> <dx> <dy> <full> <tl> <bl>") }
    cmdCompositeCrop(Array(args.dropFirst()))
default:
    fail("Unknown command: \(cmd)")
}
'''

_TOOL_DIR: str | None = None
_TOOL_BIN: str | None = None


def get_swift_tool() -> str:
    global _TOOL_DIR, _TOOL_BIN
    if _TOOL_BIN and os.path.isfile(_TOOL_BIN):
        return _TOOL_BIN
    _TOOL_DIR = tempfile.mkdtemp(prefix="ass-baseline-tool-")
    atexit.register(lambda d=_TOOL_DIR: shutil.rmtree(d, ignore_errors=True))
    src = os.path.join(_TOOL_DIR, "tool.swift")
    bin_path = os.path.join(_TOOL_DIR, "tool")
    with open(src, "w", encoding="utf-8") as f:
        f.write(_SWIFT_TOOL_SRC)
    subprocess.check_call(["swiftc", "-O", "-o", bin_path, src])
    _TOOL_BIN = bin_path
    return bin_path


def run_swift_tool(*args: str) -> dict | list:
    bin_path = get_swift_tool()
    raw = subprocess.check_output([bin_path, *args], text=True)
    return json.loads(raw)


def resolve_app_bundle(explicit: str | None = None) -> tuple[str, str, str]:
    candidates = []
    if explicit:
        candidates.append(explicit)
    env_bundle = os.environ.get("ASS_APP_BUNDLE")
    if env_bundle:
        candidates.append(env_bundle)
    candidates.append(os.path.join(REPO_ROOT, "target", "release", "app.noindex", "ass.app"))
    candidates.append(os.path.join(REPO_ROOT, "target", "release", "ass.app"))

    bundle = None
    for cand in candidates:
        if cand and os.path.isdir(cand):
            bundle = os.path.abspath(cand)
            break
    if not bundle:
        raise FileNotFoundError(
            "No built ass.app bundle found under target/release/app.noindex/ or target/release/"
        )
    app_bin = os.path.join(bundle, "Contents", "MacOS", "ass")
    cli_bin = os.path.join(bundle, "Contents", "Helpers", "ass")
    if not os.path.isfile(app_bin) or not os.access(app_bin, os.X_OK):
        raise FileNotFoundError(f"Missing app executable: {app_bin}")
    if not os.path.isfile(cli_bin) or not os.access(cli_bin, os.X_OK):
        raise FileNotFoundError(f"Missing bundled CLI: {cli_bin}")
    subprocess.check_call(
        ["codesign", "--verify", "--deep", "--strict", bundle],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return bundle, app_bin, cli_bin


def resolve_golden_dir(explicit: str | None = None) -> str:
    if explicit:
        path = explicit
    elif os.environ.get("ASS_BASELINE_GOLDEN"):
        path = os.environ["ASS_BASELINE_GOLDEN"]
    else:
        path = ""
        try:
            out = subprocess.check_output(
                ["git", "-C", REPO_ROOT, "config", "--get", "ass.baseline-golden"],
                text=True,
                stderr=subprocess.DEVNULL,
            ).strip()
            if out:
                path = out
        except Exception:
            pass
        if not path:
            try:
                git_common = subprocess.check_output(
                    ["git", "-C", REPO_ROOT, "rev-parse", "--git-common-dir"],
                    text=True,
                    stderr=subprocess.DEVNULL,
                ).strip()
                ptr = os.path.join(
                    git_common if os.path.isabs(git_common) else os.path.join(REPO_ROOT, git_common),
                    "ass-baseline-golden",
                )
                if os.path.isfile(ptr):
                    path = open(ptr, encoding="utf-8").read().strip()
            except Exception:
                pass
        if not path:
            path = os.path.join(REPO_ROOT, "target", "baseline-golden")
    if not os.path.isabs(path):
        path = os.path.abspath(os.path.join(REPO_ROOT, path))
    return path


def check_machine_health(max_load: float = 30.0) -> float:
    raw = subprocess.check_output(["sysctl", "-n", "vm.loadavg"], text=True).strip()
    parts = raw.strip("{} ").split()
    load_1m = float(parts[0])
    if load_1m >= max_load:
        raise RuntimeError(f"System loadavg too high ({load_1m:.2f} >= {max_load}); skipping app launch")
    return load_1m


def pick_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def http_get_json(url: str):
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(url, timeout=5) as r:
        return json.loads(r.read().decode("utf-8"))


def list_targets(port: int) -> list[dict]:
    return http_get_json(f"http://127.0.0.1:{port}/json/list")


def wait_target(port: int, pred, timeout: float = 20.0) -> dict:
    deadline = time.time() + timeout
    last: list[dict] = []
    while time.time() < deadline:
        try:
            last = list_targets(port)
            for t in last:
                if pred(t):
                    return t
        except Exception:
            pass
        time.sleep(0.15)
    raise TimeoutError(f"Timed out waiting for CDP target; urls={[t.get('url') for t in last]}")


def list_pid_windows(pid: int) -> list[dict]:
    res = run_swift_tool("windows", str(pid))
    assert isinstance(res, list)
    return res


def screencapture_window(wid: int, out_path: str) -> None:
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    subprocess.check_call(["screencapture", "-x", "-o", "-l", str(wid), out_path])


class SimpleCDP:
    def __init__(self, ws_url: str) -> None:
        rest = ws_url[5:]
        hostport, path = rest.split("/", 1)
        host, port = hostport.split(":")
        self.sock = socket.create_connection((host, int(port)), timeout=20)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET /{path} HTTP/1.1\r\n"
            f"Host: {hostport}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("CDP handshake failed")
            buf += chunk
        self.extra = buf.split(b"\r\n\r\n", 1)[1]
        self.msg_id = 0

    def _recv_exact(self, n: int) -> bytes:
        while len(self.extra) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise EOFError("CDP socket closed")
            self.extra += chunk
        out, self.extra = self.extra[:n], self.extra[n:]
        return out

    def _recv_frame(self) -> str:
        while True:
            hdr = self._recv_exact(2)
            opcode = hdr[0] & 0x0F
            masked = (hdr[1] & 0x80) != 0
            length = hdr[1] & 0x7F
            if length == 126:
                length = int.from_bytes(self._recv_exact(2), "big")
            elif length == 127:
                length = int.from_bytes(self._recv_exact(8), "big")
            mask = self._recv_exact(4) if masked else None
            payload = self._recv_exact(length)
            if masked and mask is not None:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            if opcode == 0x8:
                raise EOFError("WS closed")
            if opcode == 0x9:
                self._send_frame(payload, opcode=0xA)
                continue
            if opcode in (0x1, 0x2):
                return payload.decode("utf-8", errors="replace")

    def _send_frame(self, data: bytes, opcode: int = 0x1) -> None:
        mask = os.urandom(4)
        header = bytearray([0x80 | opcode])
        n = len(data)
        if n < 126:
            header.append(0x80 | n)
        elif n < 65536:
            header.append(0x80 | 126)
            header.extend(n.to_bytes(2, "big"))
        else:
            header.append(0x80 | 127)
            header.extend(n.to_bytes(8, "big"))
        header.extend(mask)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        self.sock.sendall(bytes(header) + masked)

    def send(self, method: str, params: dict | None = None) -> dict:
        self.msg_id += 1
        cid = self.msg_id
        msg = json.dumps({"id": cid, "method": method, "params": params or {}}).encode()
        self._send_frame(msg)
        while True:
            obj = json.loads(self._recv_frame())
            if obj.get("id") == cid:
                if "error" in obj:
                    raise RuntimeError(f"CDP error on {method}: {obj['error']}")
                return obj.get("result", {})

    def eval(self, expr: str, await_promise: bool = True):
        res = self.send(
            "Runtime.evaluate",
            {"expression": expr, "returnByValue": True, "awaitPromise": await_promise},
        )
        if "exceptionDetails" in res:
            raise RuntimeError(f"JS exception: {res['exceptionDetails']}")
        return res.get("result", {}).get("value")

    def screenshot(self, path: str, clip: dict | None = None) -> None:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        params: dict = {"format": "png", "fromSurface": True}
        if clip:
            params["clip"] = {**clip, "scale": 2}
        res = self.send("Page.captureScreenshot", params)
        with open(path, "wb") as f:
            f.write(base64.b64decode(res["data"]))

    def close(self) -> None:
        try:
            self.sock.close()
        except Exception:
            pass


def quit_pid(proc: subprocess.Popen) -> None:
    if proc.poll() is not None:
        return
    try:
        subprocess.run(
            [
                "osascript",
                "-e",
                f'tell application "System Events" to set p to first process whose unix id is {proc.pid}',
                "-e",
                "tell p to quit",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=5,
        )
    except Exception:
        pass
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.terminate()
        try:
            proc.wait(timeout=4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)


@contextlib.contextmanager
def isolated_app(
    app_bin: str,
    extra_args: list[str] | None = None,
    prefs: dict | None = None,
    enable_debug_port: bool = True,
    extra_env: dict[str, str] | None = None,
):
    check_machine_health()
    tmp_root = tempfile.mkdtemp(prefix="ass-baseline-")
    profile_dir = os.path.join(tmp_root, "profile")
    home_dir = os.path.join(tmp_root, "home")
    chromium_tmp = os.path.join(tmp_root, "ctmp")
    os.makedirs(os.path.join(profile_dir, "Default"), mode=0o700, exist_ok=True)
    os.makedirs(home_dir, mode=0o700, exist_ok=True)
    os.makedirs(chromium_tmp, mode=0o700, exist_ok=True)
    if prefs is not None:
        with open(os.path.join(profile_dir, "Default", "Preferences"), "w", encoding="utf-8") as f:
            json.dump(prefs, f)

    port = pick_port() if enable_debug_port else 0
    env = os.environ.copy()
    env["ASS_TEST_WINDOW"] = "invisible"
    env["ASS_PROFILE_DIR"] = profile_dir
    env["CFFIXED_USER_HOME"] = home_dir
    env["HOME"] = home_dir
    env["MAC_CHROMIUM_TMPDIR"] = chromium_tmp
    env["NO_PROXY"] = "127.0.0.1"
    if extra_env:
        env.update(extra_env)

    cmd = [
        app_bin,
        f"--user-data-dir={profile_dir}",
        "--use-mock-keychain",
        "--no-first-run",
        "--no-default-browser-check",
    ]
    if enable_debug_port:
        cmd.append(f"--remote-debugging-port={port}")
    if extra_args:
        cmd.extend(extra_args)

    proc = subprocess.Popen(
        cmd,
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        yield proc, port, tmp_root, env
    finally:
        quit_pid(proc)
        shutil.rmtree(tmp_root, ignore_errors=True)
