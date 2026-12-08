#!/usr/bin/env python3
"""Open reproducible macOS multi-browser + AI agent benchmark suite for Ass.

Compares Ass against up to 12 macOS browsers (Google Chrome, Safari, Brave,
Dia, Zen, Orion, Vivaldi, Ardia, Helium, Cra, Crest, BrowserOS) on local
127.0.0.1 workloads:
  - Cold & Warm startup latency (spawn -> first rAF beacon)
  - Speedometer 3.1 & JetStream 2.2
  - True Activity Monitor memory (proc_pid_rusage ri_phys_footprint) at 1 / 10 / 25 tabs
  - 30s idle CPU, interrupt wakeups/s, and billed energy delta
  - Bundle + core arm64 footprint
  - Zero-phone-home idle network audit behind an isolated 127.0.0.1 proxy
  - Autonomous agent runtime & token efficiency (scripts/bench-agent.py)

Absent browsers are skipped cleanly as `not_installed` without fabrication.
Every test browser runs in an isolated temporary profile/home/tmpdir and only
touches 127.0.0.1 loopback endpoints.
"""

from __future__ import annotations

import argparse
import base64
import ctypes
import datetime
import hashlib
import http.server
import json
import math
import os
import pathlib
import plistlib
import shutil
import socket
import socketserver
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent

MIME_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".htm": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".mjs": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".gif": "image/gif",
    ".webp": "image/webp",
    ".woff": "font/woff",
    ".woff2": "font/woff2",
    ".ttf": "font/ttf",
    ".wasm": "application/wasm",
    ".ico": "image/x-icon",
    ".txt": "text/plain; charset=utf-8",
    ".xml": "application/xml",
}


# ---------------------------------------------------------------------------
# macOS Process-Tree Rusage (ri_phys_footprint / wakeups / energy)
# ---------------------------------------------------------------------------

_LIBSYSTEM = ctypes.CDLL("/usr/lib/libSystem.B.dylib")


class _MachTimebaseInfo(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


class _RusageInfoV4(ctypes.Structure):
    _fields_ = [
        ("ri_uuid", ctypes.c_uint8 * 16),
        ("ri_user_time", ctypes.c_uint64),
        ("ri_system_time", ctypes.c_uint64),
        ("ri_pkg_idle_wkups", ctypes.c_uint64),
        ("ri_interrupt_wkups", ctypes.c_uint64),
        ("ri_pageins", ctypes.c_uint64),
        ("ri_wired_size", ctypes.c_uint64),
        ("ri_resident_size", ctypes.c_uint64),
        ("ri_phys_footprint", ctypes.c_uint64),
        ("ri_proc_start_abstime", ctypes.c_uint64),
        ("ri_proc_exit_abstime", ctypes.c_uint64),
        ("ri_child_user_time", ctypes.c_uint64),
        ("ri_child_system_time", ctypes.c_uint64),
        ("ri_child_pkg_idle_wkups", ctypes.c_uint64),
        ("ri_child_interrupt_wkups", ctypes.c_uint64),
        ("ri_child_pageins", ctypes.c_uint64),
        ("ri_child_elapsed_abstime", ctypes.c_uint64),
        ("ri_diskio_bytesread", ctypes.c_uint64),
        ("ri_diskio_byteswritten", ctypes.c_uint64),
        ("ri_cpu_time_qos_default", ctypes.c_uint64),
        ("ri_cpu_time_qos_maintenance", ctypes.c_uint64),
        ("ri_cpu_time_qos_background", ctypes.c_uint64),
        ("ri_cpu_time_qos_utility", ctypes.c_uint64),
        ("ri_cpu_time_qos_legacy", ctypes.c_uint64),
        ("ri_cpu_time_qos_user_initiated", ctypes.c_uint64),
        ("ri_cpu_time_qos_user_interactive", ctypes.c_uint64),
        ("ri_billed_system_time", ctypes.c_uint64),
        ("ri_serviced_system_time", ctypes.c_uint64),
        ("ri_logical_writes", ctypes.c_uint64),
        ("ri_lifetime_max_phys_footprint", ctypes.c_uint64),
        ("ri_instructions", ctypes.c_uint64),
        ("ri_cycles", ctypes.c_uint64),
        ("ri_billed_energy", ctypes.c_uint64),
        ("ri_serviced_energy", ctypes.c_uint64),
        ("ri_interval_max_phys_footprint", ctypes.c_uint64),
        ("ri_runnable_time", ctypes.c_uint64),
    ]


_TB = _MachTimebaseInfo()
_LIBSYSTEM.mach_timebase_info(ctypes.byref(_TB))
TICK_TO_MS = (_TB.numer / _TB.denom) / 1e6
RUSAGE_INFO_V4 = 4


def get_tree_pids(root_pid: int) -> list[int]:
    out = subprocess.check_output(["ps", "-axo", "pid=,ppid="], text=True)
    children: dict[int, list[int]] = {}
    all_pids: set[int] = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 2:
            continue
        p, pp = int(parts[0]), int(parts[1])
        all_pids.add(p)
        children.setdefault(pp, []).append(p)
    if root_pid not in all_pids:
        return []
    tree: list[int] = []
    seen: set[int] = set()
    stack = [root_pid]
    while stack:
        cur = stack.pop()
        if cur in seen:
            continue
        seen.add(cur)
        tree.append(cur)
        stack.extend(children.get(cur, []))
    return tree


def snapshot_pids(pids: list[int]) -> dict:
    phys = rss = user_t = sys_t = intr_w = pkg_w = energy = measured = 0
    per_proc: dict[int, dict[str, int]] = {}
    for pid in pids:
        info = _RusageInfoV4()
        if _LIBSYSTEM.proc_pid_rusage(pid, RUSAGE_INFO_V4, ctypes.byref(info)) != 0:
            continue
        measured += 1
        phys += info.ri_phys_footprint
        rss += info.ri_resident_size
        user_t += info.ri_user_time
        sys_t += info.ri_system_time
        intr_w += info.ri_interrupt_wkups
        pkg_w += info.ri_pkg_idle_wkups
        energy += info.ri_billed_energy
        per_proc[pid] = {
            "user_ticks": info.ri_user_time,
            "sys_ticks": info.ri_system_time,
            "intr_wkups": info.ri_interrupt_wkups,
            "pkg_wkups": info.ri_pkg_idle_wkups,
            "energy": info.ri_billed_energy,
        }
    return {
        "proc_count": measured,
        "phys_footprint_mb": round(phys / (1024 * 1024), 2),
        "rss_mb": round(rss / (1024 * 1024), 2),
        "cpu_total_ms": round((user_t + sys_t) * TICK_TO_MS, 2),
        "interrupt_wkups": intr_w,
        "pkg_idle_wkups": pkg_w,
        "billed_energy": energy,
        "per_proc": per_proc,
    }


def snapshot_tree(root_pid: int) -> dict:
    s = snapshot_pids(get_tree_pids(root_pid))
    s.pop("per_proc", None)
    return s


def measure_idle_delta(root_pid: int, duration_sec: float = 30.0) -> dict:
    t0 = time.monotonic()
    s0 = snapshot_pids(get_tree_pids(root_pid))
    samples_phys = [s0["phys_footprint_mb"]]
    last_proc = dict(s0["per_proc"])
    cpu_delta_ticks = 0
    intr_delta = 0
    pkg_delta = 0
    energy_delta = 0
    seen_dead: set[int] = set()
    end_t = t0 + duration_sec

    while True:
        now = time.monotonic()
        if now >= end_t:
            break
        time.sleep(min(1.0, end_t - now))
        cur = snapshot_pids(get_tree_pids(root_pid))
        samples_phys.append(cur["phys_footprint_mb"])
        for pid, c in cur["per_proc"].items():
            prev = last_proc.get(pid)
            if prev is None:
                cpu_delta_ticks += c["user_ticks"] + c["sys_ticks"]
                intr_delta += c["intr_wkups"]
                pkg_delta += c["pkg_wkups"]
                energy_delta += c["energy"]
            else:
                if c["user_ticks"] >= prev["user_ticks"]:
                    cpu_delta_ticks += c["user_ticks"] - prev["user_ticks"]
                if c["sys_ticks"] >= prev["sys_ticks"]:
                    cpu_delta_ticks += c["sys_ticks"] - prev["sys_ticks"]
                if c["intr_wkups"] >= prev["intr_wkups"]:
                    intr_delta += c["intr_wkups"] - prev["intr_wkups"]
                if c["pkg_wkups"] >= prev["pkg_wkups"]:
                    pkg_delta += c["pkg_wkups"] - prev["pkg_wkups"]
                if c["energy"] >= prev["energy"]:
                    energy_delta += c["energy"] - prev["energy"]
            last_proc[pid] = c
        for pid in list(last_proc.keys()):
            if pid not in cur["per_proc"] and pid not in seen_dead:
                seen_dead.add(pid)
                last_proc.pop(pid, None)

    elapsed = time.monotonic() - t0
    cpu_ms = cpu_delta_ticks * TICK_TO_MS
    sorted_phys = sorted(samples_phys)
    return {
        "duration_sec": round(elapsed, 2),
        "cpu_ms_burned": round(cpu_ms, 2),
        "avg_cpu_pct": round((cpu_ms / (elapsed * 1000.0)) * 100.0, 3) if elapsed > 0 else 0.0,
        "interrupt_wkups_delta": intr_delta,
        "pkg_idle_wkups_delta": pkg_delta,
        "wkups_per_sec": round(intr_delta / elapsed, 2) if elapsed > 0 else 0.0,
        "billed_energy_delta": energy_delta,
        "median_phys_footprint_mb": round(sorted_phys[len(sorted_phys) // 2], 2),
        "end_phys_footprint_mb": samples_phys[-1],
    }


# ---------------------------------------------------------------------------
# Pure-Stdlib WebSocket / CDP / BiDi Client
# ---------------------------------------------------------------------------


class _RawWebSocket:
    def __init__(self, ws_url: str, timeout: float = 20.0):
        parsed = urllib.parse.urlparse(ws_url)
        host = parsed.hostname or "127.0.0.1"
        port = parsed.port or 80
        path = parsed.path or "/"
        if parsed.query:
            path += "?" + parsed.query
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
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
                raise ConnectionError("WebSocket handshake closed")
            buf += chunk
        hdr, rest = buf.split(b"\r\n\r\n", 1)
        if b"101" not in hdr.splitlines()[0]:
            raise ConnectionError(f"WebSocket handshake failed: {hdr[:120]!r}")
        self.extra = rest
        self.msg_id = 0

    def _recv_exact(self, n: int) -> bytes:
        while len(self.extra) < n:
            chunk = self.sock.recv(max(4096, n - len(self.extra)))
            if not chunk:
                raise EOFError("WebSocket closed")
            self.extra += chunk
        out, self.extra = self.extra[:n], self.extra[n:]
        return out

    def _send_frame(self, payload: bytes, opcode: int = 0x1) -> None:
        mask = os.urandom(4)
        hdr = bytearray([0x80 | opcode])
        n = len(payload)
        if n < 126:
            hdr.append(0x80 | n)
        elif n < 65536:
            hdr.append(0x80 | 126)
            hdr.extend(n.to_bytes(2, "big"))
        else:
            hdr.append(0x80 | 127)
            hdr.extend(n.to_bytes(8, "big"))
        hdr.extend(mask)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(bytes(hdr) + masked)

    def _recv_text(self) -> str:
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
            data = self._recv_exact(length)
            if mask is not None:
                data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
            if opcode == 0x8:
                raise EOFError("WebSocket closed")
            if opcode == 0x9:
                self._send_frame(data, opcode=0xA)
                continue
            if opcode in (0x1, 0x2):
                return data.decode("utf-8", errors="replace")

    def send(self, method: str, params: dict | None = None, session_id: str | None = None) -> dict:
        self.msg_id += 1
        cid = self.msg_id
        msg: dict = {"id": cid, "method": method, "params": params or {}}
        if session_id:
            msg["sessionId"] = session_id
        self._send_frame(json.dumps(msg).encode())
        while True:
            obj = json.loads(self._recv_text())
            if obj.get("id") == cid:
                if "error" in obj:
                    raise RuntimeError(f"Protocol error on {method}: {obj['error']}")
                if obj.get("type") == "error":
                    raise RuntimeError(f"BiDi error on {method}: {obj.get('message')}")
                return obj.get("result", {})

    def close(self) -> None:
        try:
            self.sock.close()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# Local Loopback HTTP Workload Server & Idle Privacy Proxy
# ---------------------------------------------------------------------------


def _render_workload_page(idx: int) -> bytes:
    kinds = ["dashboard", "docs", "feed", "code", "analytics", "canvas", "table", "article"]
    kind = kinds[idx % len(kinds)]
    seed = (idx + 1) * 2654435761
    rows = "".join(
        f"<div class='row'><span>Record {i} (#{idx})</span><span>{(seed ^ (i * 97)) % 997}</span></div>"
        for i in range(300)
    )
    html = f"""<!doctype html><html lang="en"><head><meta charset="utf-8">
<title>Workload {kind} #{idx}</title>
<style>
  body {{ margin:0; font:14px/1.4 -apple-system,sans-serif; background:#0f1115; color:#e8ecf1; padding:20px; }}
  .row {{ display:flex; justify-content:space-between; padding:4px 8px; border-bottom:1px solid #262b36; }}
  canvas, svg {{ display:block; width:100%; height:220px; background:#12151c; margin-bottom:12px; }}
</style></head><body>
<h1>Workload: {kind} (Tab #{idx})</h1>
<canvas id="cv" width="900" height="220"></canvas>
<svg id="sv" viewBox="0 0 900 220"></svg>
<div id="rows">{rows}</div>
<script>
(() => {{
  let s = {seed} >>> 0;
  const rand = () => {{ s = (s * 1664525 + 1013904223) >>> 0; return s / 4294967296; }};
  window.__appState = {{
    tabId: {idx},
    records: Array.from({{length: 1600}}, (_, i) => ({{
      id: "rec_{idx}_" + i,
      v: [rand()*100, rand()*500, rand()*1000],
      text: "State payload for tab {idx} item " + i + " ".repeat(4),
    }})),
    buf: new Float64Array(65536).map((_, i) => Math.sin(i * 0.01 + {idx})),
  }};
  const cv = document.getElementById("cv").getContext("2d");
  for (let i = 0; i < 160; i++) {{
    cv.fillStyle = "hsl(" + ((i * 11 + {idx} * 37) % 360) + ", 65%, 55%)";
    cv.fillRect(i * 5, 20, 4, 20 + rand() * 180);
  }}
  const sv = document.getElementById("sv");
  const ns = "http://www.w3.org/2000/svg";
  for (let i = 0; i < 240; i++) {{
    const c = document.createElementNS(ns, "circle");
    c.setAttribute("cx", (rand()*900).toFixed(1));
    c.setAttribute("cy", (rand()*220).toFixed(1));
    c.setAttribute("r", (2 + rand()*6).toFixed(1));
    c.setAttribute("fill", "#66aaff88");
    sv.appendChild(c);
  }}
  document.title = "READY:{idx}";
}})();
</script></body></html>"""
    return html.encode("utf-8")


class _BenchServer:
    def __init__(self, suites_dir: pathlib.Path | None):
        self.suites_dir = suites_dir.resolve() if suites_dir else None
        self.beacon_lock = threading.Lock()
        self.beacons: dict[str, float] = {}
        self.beacon_events: dict[str, threading.Event] = {}
        parent = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                parsed = urllib.parse.urlparse(self.path)
                path = urllib.parse.unquote(parsed.path)
                qs = urllib.parse.parse_qs(parsed.query)
                if path == "/beacon":
                    bid = (qs.get("id") or [""])[0]
                    if bid:
                        now = time.perf_counter()
                        with parent.beacon_lock:
                            parent.beacons[bid] = now
                            ev = parent.beacon_events.get(bid)
                            if ev:
                                ev.set()
                    self.send_response(204)
                    self.send_header("Access-Control-Allow-Origin", "*")
                    self.end_headers()
                    return
                if path == "/idle":
                    body = (
                        b'<!doctype html><html><head><meta charset="utf-8"><title>IDLE</title></head>'
                        b'<body style="margin:0;background:#111;color:#eee">'
                        b'<script>requestAnimationFrame(()=>{fetch("/beacon?id='
                        b'"+encodeURIComponent(new URLSearchParams(location.search).get("id")||"0")).catch(()=>{});});</script>'
                        b"</body></html>"
                    )
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Cache-Control", "no-store")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if path.startswith("/workload/"):
                    idx = int((qs.get("i") or ["0"])[0])
                    body = _render_workload_page(idx)
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Cache-Control", "no-store")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if path.startswith("/suites/") and parent.suites_dir:
                    rel = path[len("/suites/") :].lstrip("/")
                    full = (parent.suites_dir / rel).resolve()
                    try:
                        full.relative_to(parent.suites_dir)
                    except ValueError:
                        self.send_response(403)
                        self.end_headers()
                        return
                    if full.is_dir():
                        full = full / "index.html"
                    if not full.is_file():
                        self.send_response(404)
                        self.end_headers()
                        return
                    data = full.read_bytes()
                    ctype = MIME_TYPES.get(full.suffix.lower(), "application/octet-stream")
                    self.send_response(200)
                    self.send_header("Content-Type", ctype)
                    self.send_header("Cache-Control", "no-cache")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                self.send_response(404)
                self.end_headers()

            def log_message(self, *args):
                pass

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def register_beacon(self, bid: str) -> threading.Event:
        ev = threading.Event()
        with self.beacon_lock:
            self.beacons.pop(bid, None)
            self.beacon_events[bid] = ev
        return ev

    def pop_beacon(self, bid: str) -> float | None:
        with self.beacon_lock:
            self.beacon_events.pop(bid, None)
            return self.beacons.pop(bid, None)

    def close(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()


class _PrivacyAuditProxy:
    def __init__(self):
        self.lock = threading.Lock()
        self.by_host: dict[str, int] = {}
        parent = self

        class ProxyHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                host = self.headers.get("Host") or self.path
                with parent.lock:
                    parent.by_host[host] = parent.by_host.get(host, 0) + 1
                body = b"blocked-by-audit-proxy"
                self.send_response(502)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            do_POST = do_HEAD = do_PUT = do_DELETE = do_OPTIONS = do_GET

            def do_CONNECT(self):
                host = self.path or "unknown"
                with parent.lock:
                    parent.by_host[host] = parent.by_host.get(host, 0) + 1
                self.send_response(502)
                self.end_headers()

            def log_message(self, *args):
                pass

        self.httpd = socketserver.ThreadingTCPServer(("127.0.0.1", 0), ProxyHandler)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def summary(self) -> dict:
        with self.lock:
            return {
                "unique_hosts": sorted(self.by_host.keys()),
                "total_requests": sum(self.by_host.values()),
                "by_host": dict(sorted(self.by_host.items())),
            }

    def close(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()


# ---------------------------------------------------------------------------
# Browser Registry (Ass + 12 Competitors)
# ---------------------------------------------------------------------------


def _resolve_ass_app(explicit: str | None) -> pathlib.Path:
    candidates = []
    if explicit:
        candidates.append(pathlib.Path(explicit))
    candidates.extend([
        REPO_ROOT / "target" / "release" / "app.noindex" / "ass.app",
        REPO_ROOT / "target" / "release" / "ass.app",
        pathlib.Path("/Applications/Ass.app"),
    ])
    for cand in candidates:
        if (cand / "Contents" / "MacOS" / "ass").is_file():
            return cand
    return candidates[0]


def _find_app(*names: str) -> pathlib.Path:
    search_roots = [pathlib.Path("/Applications"), pathlib.Path.home() / "Applications"]
    for name in names:
        for root in search_roots:
            p = root / f"{name}.app"
            if p.is_dir():
                return p
    return pathlib.Path("/Applications") / f"{names[0]}.app"


def build_browser_specs(ass_app_arg: str | None) -> dict[str, dict]:
    ass_app = _resolve_ass_app(ass_app_arg)
    specs = {
        "ass": {
            "id": "ass",
            "label": "Ass",
            "engine": "Chromium 158 + Rust (PGO+LTO+Order)",
            "protocol": "cdp",
            "app": str(ass_app),
            "bin": str(ass_app / "Contents/MacOS/ass"),
            "core_rel": "Contents/Frameworks/ass Framework.framework/Versions/Current/ass Framework",
        },
        "chrome": {
            "id": "chrome",
            "label": "Google Chrome",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Google Chrome")),
            "bin": str(_find_app("Google Chrome") / "Contents/MacOS/Google Chrome"),
            "core_rel": "Contents/Frameworks/Google Chrome Framework.framework/Versions/Current/Google Chrome Framework",
        },
        "safari": {
            "id": "safari",
            "label": "Safari",
            "engine": "WebKit (JavaScriptCore)",
            "protocol": "webdriver",
            "app": "/Applications/Safari.app",
            "bin": "/System/Cryptexes/App/usr/bin/safaridriver",
            "core_rel": None,
        },
        "brave": {
            "id": "brave",
            "label": "Brave Browser",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Brave Browser")),
            "bin": str(_find_app("Brave Browser") / "Contents/MacOS/Brave Browser"),
            "core_rel": "Contents/Frameworks/Brave Browser Framework.framework/Versions/Current/Brave Browser Framework",
        },
        "dia": {
            "id": "dia",
            "label": "Dia",
            "engine": "Chromium (ArcCore + Swift)",
            "protocol": "cdp",
            "app": str(_find_app("Dia")),
            "bin": str(_find_app("Dia") / "Contents/MacOS/Dia"),
            "core_rel": "Contents/Frameworks/ArcCore.framework/Versions/Current/ArcCore",
        },
        "arc": {
            "id": "arc",
            "label": "Arc",
            "engine": "Chromium (ArcCore + Swift)",
            "protocol": "cdp",
            "app": str(_find_app("Arc")),
            "bin": str(_find_app("Arc") / "Contents/MacOS/Arc"),
            "core_rel": "Contents/Frameworks/ArcCore.framework/Versions/Current/ArcCore",
        },
        "firefox": {
            "id": "firefox",
            "label": "Firefox",
            "engine": "Gecko (SpiderMonkey)",
            "protocol": "bidi",
            "app": str(_find_app("Firefox")),
            "bin": str(_find_app("Firefox") / "Contents/MacOS/firefox"),
            "core_rel": "Contents/MacOS/XUL",
        },
        "zen": {
            "id": "zen",
            "label": "Zen Browser",
            "engine": "Gecko (SpiderMonkey)",
            "protocol": "bidi",
            "app": str(_find_app("Zen", "Zen Browser")),
            "bin": str(_find_app("Zen", "Zen Browser") / "Contents/MacOS/zen"),
            "core_rel": "Contents/MacOS/XUL",
        },
        "orion": {
            "id": "orion",
            "label": "Orion",
            "engine": "WebKit (JavaScriptCore)",
            "protocol": "unsupported",
            "app": str(_find_app("Orion")),
            "bin": str(_find_app("Orion") / "Contents/MacOS/Orion"),
            "core_rel": None,
        },
        "vivaldi": {
            "id": "vivaldi",
            "label": "Vivaldi",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Vivaldi")),
            "bin": str(_find_app("Vivaldi") / "Contents/MacOS/Vivaldi"),
            "core_rel": "Contents/Frameworks/Vivaldi Framework.framework/Versions/Current/Vivaldi Framework",
        },
        "ardia": {
            "id": "ardia",
            "label": "Ardia",
            "engine": "Chromium",
            "protocol": "cdp",
            "app": str(_find_app("Ardia")),
            "bin": str(_find_app("Ardia") / "Contents/MacOS/Ardia"),
            "core_rel": None,
        },
        "helium": {
            "id": "helium",
            "label": "Helium",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Helium")),
            "bin": str(_find_app("Helium") / "Contents/MacOS/Helium"),
            "core_rel": "Contents/Frameworks/Chromium Framework.framework/Versions/Current/Chromium Framework",
        },
        "cra": {
            "id": "cra",
            "label": "Cra",
            "engine": "Chromium",
            "protocol": "cdp",
            "app": str(_find_app("Cra")),
            "bin": str(_find_app("Cra") / "Contents/MacOS/Cra"),
            "core_rel": None,
        },
        "crest": {
            "id": "crest",
            "label": "Crest",
            "engine": "Chromium",
            "protocol": "cdp",
            "app": str(_find_app("Crest")),
            "bin": str(_find_app("Crest") / "Contents/MacOS/Crest"),
            "core_rel": None,
        },
        "browseros": {
            "id": "browseros",
            "label": "BrowserOS",
            "engine": "Chromium",
            "protocol": "cdp",
            "app": str(_find_app("BrowserOS")),
            "bin": str(_find_app("BrowserOS") / "Contents/MacOS/BrowserOS"),
            "core_rel": None,
        },
        "edge": {
            "id": "edge",
            "label": "Microsoft Edge",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Microsoft Edge")),
            "bin": str(_find_app("Microsoft Edge") / "Contents/MacOS/Microsoft Edge"),
            "core_rel": "Contents/Frameworks/Microsoft Edge Framework.framework/Versions/Current/Microsoft Edge Framework",
        },
        "opera": {
            "id": "opera",
            "label": "Opera",
            "engine": "Chromium (Blink/V8)",
            "protocol": "cdp",
            "app": str(_find_app("Opera")),
            "bin": str(_find_app("Opera") / "Contents/MacOS/Opera"),
            "core_rel": "Contents/Frameworks/Opera Framework.framework/Versions/Current/Opera Framework",
        },
    }
    return specs


# ---------------------------------------------------------------------------
# Helpers & Protocol Sessions
# ---------------------------------------------------------------------------


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def summarize(values: list[float]) -> dict | None:
    if not values:
        return None
    mean = statistics.mean(values)
    sd = statistics.pstdev(values) if len(values) > 1 else 0.0
    return {
        "median": round(statistics.median(values), 2),
        "mean": round(mean, 2),
        "min": round(min(values), 2),
        "max": round(max(values), 2),
        "rsd_pct": round((sd / mean) * 100.0, 2) if mean else 0.0,
        "samples": [round(x, 2) for x in values],
    }


def kill_tree(proc: subprocess.Popen | None) -> None:
    if not proc or proc.poll() is not None:
        return
    pids = get_tree_pids(proc.pid)
    try:
        proc.terminate()
        proc.wait(timeout=3.0)
    except Exception:
        pass
    for pid in reversed(pids):
        try:
            os.kill(pid, 9)
        except OSError:
            pass
    time.sleep(0.2)


def get_system_env() -> dict:
    loadavg = subprocess.check_output(["sysctl", "-n", "vm.loadavg"], text=True).strip()
    model = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    cores = int(subprocess.check_output(["sysctl", "-n", "hw.ncpu"], text=True).strip())
    ram_gb = round(int(subprocess.check_output(["sysctl", "-n", "hw.memsize"], text=True).strip()) / (1024**3))
    os_ver = subprocess.check_output(["sw_vers", "-productVersion"], text=True).strip()
    os_build = subprocess.check_output(["sw_vers", "-buildVersion"], text=True).strip()
    try:
        commit = subprocess.check_output(["git", "-C", str(REPO_ROOT), "rev-parse", "--short", "HEAD"], text=True).strip()
    except Exception:
        commit = "unknown"
    return {
        "model": model,
        "cores": cores,
        "ram_gb": ram_gb,
        "macos": f"{os_ver} ({os_build})",
        "loadavg": loadavg,
        "commit": commit,
    }


def wait_for_quiet_system(max_load: float = 8.0, max_wait_s: float = 120.0) -> None:
    deadline = time.monotonic() + max_wait_s
    while time.monotonic() < deadline:
        ps_out = subprocess.check_output(["ps", "-axo", "pcpu,ucomm"], text=True)
        busy = False
        for line in ps_out.splitlines()[1:]:
            parts = line.split(None, 1)
            if len(parts) == 2:
                try:
                    cpu = float(parts[0])
                except ValueError:
                    continue
                if cpu > 4.0 and any(k in parts[1].lower() for k in ("clang", "lld", "rustc", "cargo", "siso", "ninja")):
                    busy = True
                    break
        load_str = subprocess.check_output(["sysctl", "-n", "vm.loadavg"], text=True).strip()
        try:
            load1 = float(load_str.strip("{} ").split()[0])
        except Exception:
            load1 = 0.0
        if not busy and load1 <= max_load:
            return
        time.sleep(3.0)


def collect_meta(spec: dict) -> dict:
    app = pathlib.Path(spec["app"])
    if not app.is_dir():
        return {"installed": False}
    info_plist = app / "Contents" / "Info.plist"
    version = "unknown"
    build = ""
    if info_plist.is_file():
        with open(info_plist, "rb") as f:
            pl = plistlib.load(f)
        version = str(pl.get("CFBundleShortVersionString") or pl.get("CFBundleVersion") or "unknown")
        build = str(pl.get("CFBundleVersion") or "")
    du_kb = int(subprocess.check_output(["du", "-sk", str(app)], text=True).split()[0])
    core_mb = None
    core_arch = None
    if spec.get("core_rel"):
        cp = (app / spec["core_rel"]).resolve()
        if cp.is_file():
            core_mb = round(cp.stat().st_size / (1024 * 1024), 1)
            try:
                lipo = subprocess.check_output(["lipo", "-info", str(cp)], text=True)
                if "arm64" in lipo and "x86_64" in lipo:
                    core_arch = "arm64+x86_64"
                elif "arm64" in lipo:
                    core_arch = "arm64"
            except Exception:
                pass
    return {
        "installed": True,
        "version": version,
        "build": build,
        "app_bundle_mb": round(du_kb / 1024.0, 1),
        "core_mb": core_mb,
        "core_arch": core_arch,
    }


def _decode_bidi(v: dict | None):
    if not v or v.get("type") in ("undefined", "null"):
        return None
    t = v.get("type")
    if t in ("string", "number", "boolean"):
        return v.get("value")
    if t == "array":
        return [_decode_bidi(x) for x in v.get("value", [])]
    if t == "object":
        return {k: _decode_bidi(val) for k, val in v.get("value", [])}
    return v.get("value")


class _Session:
    def __init__(self, spec: dict, initial_url: str, tmp_root: str | None = None):
        self.spec = spec
        self.tmp_root = tmp_root or tempfile.mkdtemp(prefix=f"ass-bench-{spec['id']}-")
        self._owns_tmp = tmp_root is None
        self.prof = os.path.join(self.tmp_root, "prof")
        self.home = os.path.join(self.tmp_root, "home")
        self.ctmp = os.path.join(self.tmp_root, "tmp")
        os.makedirs(self.prof, exist_ok=True)
        os.makedirs(self.home, exist_ok=True)
        os.makedirs(self.ctmp, exist_ok=True)
        self.port = free_port()
        self.proc: subprocess.Popen | None = None
        self.ws: _RawWebSocket | None = None
        self.session_id: str | None = None
        self.bidi_ctx: str | None = None
        self.wd_sid: str | None = None

        proto = spec["protocol"]
        env = os.environ.copy()
        if proto != "webdriver":
            env["CFFIXED_USER_HOME"] = self.home
            env["MAC_CHROMIUM_TMPDIR"] = self.ctmp
            env["NO_PROXY"] = "127.0.0.1"
            if spec["id"] == "ass":
                env["ASS_TEST_WINDOW"] = "invisible"
                env["ASS_PROFILE_DIR"] = self.prof

        if proto == "cdp":
            args = [
                spec["bin"],
                "--headless=new",
                f"--user-data-dir={self.prof}",
                f"--remote-debugging-port={self.port}",
                "--no-first-run",
                "--no-default-browser-check",
                "--use-mock-keychain",
                "--window-size=1280,800",
                "about:blank",
            ]
        elif proto == "bidi":
            env["MOZ_HEADLESS"] = "1"
            env["MOZ_HEADLESS_WIDTH"] = "1280"
            env["MOZ_HEADLESS_HEIGHT"] = "800"
            with open(os.path.join(self.prof, "user.js"), "w") as f:
                f.write(
                    'user_pref("browser.shell.checkDefaultBrowser", false);\n'
                    'user_pref("browser.startup.homepage_override.mstone", "ignore");\n'
                    'user_pref("trailhead.firstrun.didSeeAboutWelcome", true);\n'
                    'user_pref("zen.welcome-screen.seen", true);\n'
                )
            args = [
                spec["bin"],
                "--headless",
                "-no-remote",
                "-profile",
                self.prof,
                f"--remote-debugging-port={self.port}",
                "about:blank",
            ]
        elif proto == "webdriver":
            args = [spec["bin"], "-p", str(self.port)]
        else:
            raise RuntimeError(f"Unsupported automation protocol: {proto}")

        self.proc = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.monotonic() + 25.0

        if proto == "cdp":
            ws_url = None
            while time.monotonic() < deadline:
                if self.proc.poll() is not None:
                    raise RuntimeError(f"{spec['id']} exited early ({self.proc.returncode})")
                try:
                    info = json.loads(urllib.request.urlopen(f"http://127.0.0.1:{self.port}/json/version", timeout=0.8).read())
                    ws_url = info.get("webSocketDebuggerUrl")
                    if ws_url:
                        break
                except Exception:
                    time.sleep(0.15)
            if not ws_url:
                self.close()
                raise RuntimeError(f"{spec['id']} CDP timeout")
            self.ws = _RawWebSocket(ws_url, timeout=25.0)
            target_id = self.ws.send("Target.createTarget", {"url": initial_url})["targetId"]
            self.session_id = self.ws.send("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]
            self.ws.send("Page.enable", {}, self.session_id)
            self.ws.send("Runtime.enable", {}, self.session_id)
            self.ws.send("Page.bringToFront", {}, self.session_id)
            self.ws.send(
                "Emulation.setDeviceMetricsOverride",
                {"width": 1280, "height": 800, "deviceScaleFactor": 2, "mobile": False},
                self.session_id,
            )
            for t in self.ws.send("Target.getTargets").get("targetInfos", []):
                if (
                    t.get("type") == "page"
                    and t.get("targetId") != target_id
                    and not str(t.get("url", "")).startswith(("devtools://", "ass://chrome", "chrome://ass-chrome"))
                ):
                    try:
                        self.ws.send("Target.closeTarget", {"targetId": t["targetId"]})
                    except Exception:
                        pass
        elif proto == "bidi":
            while time.monotonic() < deadline:
                if self.proc.poll() is not None:
                    raise RuntimeError(f"{spec['id']} exited early ({self.proc.returncode})")
                try:
                    self.ws = _RawWebSocket(f"ws://127.0.0.1:{self.port}/session", timeout=25.0)
                    self.ws.send("session.new", {"capabilities": {}})
                    self.bidi_ctx = self.ws.send("browsingContext.create", {"type": "tab"})["context"]
                    self.ws.send("browsingContext.activate", {"context": self.bidi_ctx})
                    self.ws.send("browsingContext.navigate", {"context": self.bidi_ctx, "url": initial_url, "wait": "complete"})
                    for c in self.ws.send("browsingContext.getTree", {}).get("contexts", []):
                        if c.get("context") != self.bidi_ctx:
                            try:
                                self.ws.send("browsingContext.close", {"context": c["context"]})
                            except Exception:
                                pass
                    break
                except Exception:
                    if self.ws:
                        self.ws.close()
                        self.ws = None
                    time.sleep(0.25)
            if not self.ws or not self.bidi_ctx:
                self.close()
                raise RuntimeError(f"{spec['id']} BiDi timeout")
        elif proto == "webdriver":
            while time.monotonic() < deadline:
                try:
                    res = self._wd("POST", "/session", {"capabilities": {"alwaysMatch": {"browserName": "safari"}}})
                    self.wd_sid = res["sessionId"]
                    break
                except Exception as e:
                    if "Allow remote automation" in str(e):
                        self.close()
                        raise
                    time.sleep(0.25)
            if not self.wd_sid:
                self.close()
                raise RuntimeError("safaridriver timeout")
            self._wd("POST", f"/session/{self.wd_sid}/window/rect", {"width": 1280, "height": 800, "x": 40, "y": 40})
            self._wd("POST", f"/session/{self.wd_sid}/url", {"url": initial_url})

    def _wd(self, method: str, path: str, body: dict | None = None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(
            f"http://127.0.0.1:{self.port}{path}",
            data=data,
            method=method,
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req, timeout=20.0) as resp:
            obj = json.loads(resp.read())
        val = obj.get("value")
        if isinstance(val, dict) and val.get("error"):
            raise RuntimeError(val.get("message") or val.get("error"))
        return val

    def eval_js(self, expr: str):
        proto = self.spec["protocol"]
        if proto == "cdp":
            assert self.ws is not None
            r = self.ws.send(
                "Runtime.evaluate",
                {"expression": expr, "returnByValue": True, "awaitPromise": True},
                self.session_id,
            )
            if "exceptionDetails" in r:
                raise RuntimeError(r["exceptionDetails"].get("text", "eval error"))
            return r.get("result", {}).get("value")
        if proto == "bidi":
            assert self.ws is not None
            r = self.ws.send(
                "script.evaluate",
                {
                    "expression": expr,
                    "target": {"context": self.bidi_ctx},
                    "awaitPromise": True,
                    "resultOwnership": "none",
                },
            )
            if r.get("type") == "exception":
                raise RuntimeError(r.get("exceptionDetails", {}).get("text", "bidi exception"))
            return _decode_bidi(r.get("result"))
        return self._wd("POST", f"/session/{self.wd_sid}/execute/sync", {"script": f"return ({expr});", "args": []})

    def open_tab(self, url: str) -> None:
        proto = self.spec["protocol"]
        if proto == "cdp":
            assert self.ws is not None
            self.ws.send("Target.createTarget", {"url": url})
        elif proto == "bidi":
            assert self.ws is not None
            ctx = self.ws.send("browsingContext.create", {"type": "tab"})["context"]
            self.ws.send("browsingContext.navigate", {"context": ctx, "url": url, "wait": "complete"})
        else:
            handle = self._wd("POST", f"/session/{self.wd_sid}/window/new", {"type": "tab"})["handle"]
            self._wd("POST", f"/session/{self.wd_sid}/window", {"handle": handle})
            self._wd("POST", f"/session/{self.wd_sid}/url", {"url": url})

    def close(self) -> None:
        if self.wd_sid:
            try:
                self._wd("DELETE", f"/session/{self.wd_sid}")
            except Exception:
                pass
        if self.ws:
            self.ws.close()
        kill_tree(self.proc)
        if self._owns_tmp:
            shutil.rmtree(self.tmp_root, ignore_errors=True)


# ---------------------------------------------------------------------------
# Benchmark Suites
# ---------------------------------------------------------------------------


def run_launch_suite(spec: dict, server: _BenchServer) -> dict:
    if spec["protocol"] not in ("cdp", "bidi"):
        return {"skipped": f"Launch spawn benchmark unsupported for protocol={spec['protocol']}"}

    def measure_once(tmp_dir: str, tag: str) -> float | None:
        prof = os.path.join(tmp_dir, "prof")
        home = os.path.join(tmp_dir, "home")
        ctmp = os.path.join(tmp_dir, "tmp")
        os.makedirs(prof, exist_ok=True)
        os.makedirs(home, exist_ok=True)
        os.makedirs(ctmp, exist_ok=True)
        bid = f"{spec['id']}-{tag}-{int(time.time() * 1000)}"
        url = f"http://127.0.0.1:{server.port}/idle?id={bid}"
        ev = server.register_beacon(bid)
        env = os.environ.copy()
        env["CFFIXED_USER_HOME"] = home
        env["MAC_CHROMIUM_TMPDIR"] = ctmp
        env["NO_PROXY"] = "127.0.0.1"
        if spec["id"] == "ass":
            env["ASS_TEST_WINDOW"] = "invisible"
            env["ASS_PROFILE_DIR"] = prof
        if spec["protocol"] == "cdp":
            args = [
                spec["bin"],
                "--headless=new",
                f"--user-data-dir={prof}",
                "--no-first-run",
                "--no-default-browser-check",
                "--use-mock-keychain",
                url,
            ]
        else:
            env["MOZ_HEADLESS"] = "1"
            user_js = os.path.join(prof, "user.js")
            if not os.path.exists(user_js):
                with open(user_js, "w") as f:
                    f.write('user_pref("browser.shell.checkDefaultBrowser", false);\nuser_pref("zen.welcome-screen.seen", true);\n')
            args = [spec["bin"], "--headless", "-no-remote", "-profile", prof, url]
        t0 = time.perf_counter()
        proc = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ev.wait(timeout=20.0)
        t_done = server.pop_beacon(bid)
        kill_tree(proc)
        return (t_done - t0) * 1000.0 if t_done else None

    cold: list[float] = []
    for i in range(5):
        td = tempfile.mkdtemp(prefix=f"ass-cold-{spec['id']}-")
        try:
            ms = measure_once(td, f"cold{i}")
            if ms is not None:
                cold.append(ms)
        finally:
            shutil.rmtree(td, ignore_errors=True)

    warm_dir = tempfile.mkdtemp(prefix=f"ass-warm-{spec['id']}-")
    warm: list[float] = []
    try:
        measure_once(warm_dir, "warmup")
        for i in range(5):
            ms = measure_once(warm_dir, f"warm{i}")
            if ms is not None:
                warm.append(ms)
    finally:
        shutil.rmtree(warm_dir, ignore_errors=True)

    return {"cold_ms": summarize(cold), "warm_ms": summarize(warm)}


def run_privacy_suite(spec: dict, server: _BenchServer) -> dict:
    if spec["protocol"] not in ("cdp", "bidi"):
        return {"skipped": f"Proxy idle audit unsupported for protocol={spec['protocol']}"}
    proxy = _PrivacyAuditProxy()
    td = tempfile.mkdtemp(prefix=f"ass-priv-{spec['id']}-")
    prof = os.path.join(td, "prof")
    home = os.path.join(td, "home")
    ctmp = os.path.join(td, "tmp")
    os.makedirs(prof, exist_ok=True)
    os.makedirs(home, exist_ok=True)
    os.makedirs(ctmp, exist_ok=True)
    url = f"http://127.0.0.1:{server.port}/idle?id=priv-{spec['id']}"
    env = os.environ.copy()
    env["CFFIXED_USER_HOME"] = home
    env["MAC_CHROMIUM_TMPDIR"] = ctmp
    env["NO_PROXY"] = "127.0.0.1"
    if spec["id"] == "ass":
        env["ASS_TEST_WINDOW"] = "invisible"
        env["ASS_PROFILE_DIR"] = prof
    if spec["protocol"] == "cdp":
        args = [
            spec["bin"],
            "--headless=new",
            f"--user-data-dir={prof}",
            "--no-first-run",
            "--no-default-browser-check",
            "--use-mock-keychain",
            f"--proxy-server=http://127.0.0.1:{proxy.port}",
            "--proxy-bypass-list=127.0.0.1",
            url,
        ]
    else:
        env["MOZ_HEADLESS"] = "1"
        with open(os.path.join(prof, "user.js"), "w") as f:
            f.write(
                'user_pref("browser.shell.checkDefaultBrowser", false);\n'
                'user_pref("zen.welcome-screen.seen", true);\n'
                'user_pref("network.proxy.type", 1);\n'
                'user_pref("network.proxy.http", "127.0.0.1");\n'
                f'user_pref("network.proxy.http_port", {proxy.port});\n'
                'user_pref("network.proxy.ssl", "127.0.0.1");\n'
                f'user_pref("network.proxy.ssl_port", {proxy.port});\n'
                'user_pref("network.proxy.no_proxies_on", "127.0.0.1, localhost");\n'
            )
        args = [spec["bin"], "--headless", "-no-remote", "-profile", prof, url]
    proc = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(20.0)
    finally:
        kill_tree(proc)
        summary = proxy.summary()
        proxy.close()
        shutil.rmtree(td, ignore_errors=True)
    return {"observe_sec": 20, **summary}


def run_memory_suite(spec: dict, server: _BenchServer) -> dict:
    if spec["protocol"] == "webdriver":
        return {"skipped": "Safari WebKit XPC processes run under launchd outside safaridriver PID tree"}
    sess = _Session(spec, f"http://127.0.0.1:{server.port}/idle?id=mem1")
    try:
        assert sess.proc is not None
        time.sleep(8.0)
        snap1 = snapshot_tree(sess.proc.pid)

        for i in range(9):
            sess.open_tab(f"http://127.0.0.1:{server.port}/workload/{i}?i={i}")
            time.sleep(0.25)
        time.sleep(8.0)
        snap10 = snapshot_tree(sess.proc.pid)

        for i in range(9, 24):
            sess.open_tab(f"http://127.0.0.1:{server.port}/workload/{i}?i={i}")
            time.sleep(0.25)
        time.sleep(10.0)
        snap25 = snapshot_tree(sess.proc.pid)

        return {
            "tab_1": snap1,
            "tab_10": snap10,
            "tab_25": snap25,
            "phys_mb_per_extra_tab": round((snap25["phys_footprint_mb"] - snap1["phys_footprint_mb"]) / 24.0, 2),
        }
    finally:
        sess.close()


def run_idle_suite(spec: dict, server: _BenchServer) -> dict:
    if spec["protocol"] == "webdriver":
        return {"skipped": "Safari WebKit XPC processes run under launchd outside safaridriver PID tree"}
    sess = _Session(spec, f"http://127.0.0.1:{server.port}/idle?id=idle30")
    try:
        assert sess.proc is not None
        time.sleep(10.0)
        return measure_idle_delta(sess.proc.pid, 30.0)
    finally:
        sess.close()


def run_speedometer_suite(spec: dict, server: _BenchServer, trials: int) -> dict:
    if not server.suites_dir or not (server.suites_dir / "Speedometer").is_dir():
        return {"skipped": "Speedometer suite directory not configured (--suites-dir)"}
    scores: list[float] = []
    for t in range(trials):
        wait_for_quiet_system()
        url = f"http://127.0.0.1:{server.port}/suites/Speedometer/index.html?startAutomatically=true"
        sess = _Session(spec, url)
        try:
            deadline = time.monotonic() + 180.0
            res = None
            while time.monotonic() < deadline:
                time.sleep(1.5)
                val = sess.eval_js("""(() => {
                    const el = document.getElementById('result-number');
                    const num = el ? parseFloat(el.textContent.trim()) : NaN;
                    if (!Number.isFinite(num) || num <= 0) return null;
                    const conf = (document.getElementById('confidence-number')?.textContent || '').trim();
                    return { score: num, confidence: conf };
                })()""")
                if val and val.get("score"):
                    res = val
                    break
            if res:
                scores.append(float(res["score"]))
                print(f"  [{spec['id']}] Speedometer 3.1 {t+1}/{trials}: {res['score']} {res['confidence']}", flush=True)
        finally:
            sess.close()
    return {"suite": "Speedometer 3.1", "score": summarize(scores)}


def run_jetstream_suite(spec: dict, server: _BenchServer, trials: int) -> dict:
    if not server.suites_dir or not (server.suites_dir / "JetStream").is_dir():
        return {"skipped": "JetStream suite directory not configured (--suites-dir)"}
    scores: list[float] = []
    for t in range(trials):
        wait_for_quiet_system()
        url = f"http://127.0.0.1:{server.port}/suites/JetStream/index.html"
        sess = _Session(spec, url)
        try:
            deadline = time.monotonic() + 240.0
            started = False
            res = None
            while time.monotonic() < deadline:
                time.sleep(1.5)
                if not started:
                    started = bool(sess.eval_js("""(() => {
                        const btn = document.querySelector('#status a.button');
                        if (btn && typeof JetStream !== 'undefined') { JetStream.start(); return true; }
                        return false;
                    })()"""))
                    continue
                val = sess.eval_js("""(() => {
                    const el = document.querySelector('#result-summary .score');
                    if (!el) return null;
                    const num = parseFloat(el.textContent.trim());
                    return (Number.isFinite(num) && num > 0) ? { score: num } : null;
                })()""")
                if val and val.get("score"):
                    res = val
                    break
            if res:
                scores.append(float(res["score"]))
                print(f"  [{spec['id']}] JetStream 2.2 {t+1}/{trials}: {res['score']}", flush=True)
        finally:
            sess.close()
    return {"suite": "JetStream 2.2", "score": summarize(scores)}


def run_agent_suite(spec: dict) -> dict | None:
    script = REPO_ROOT / "scripts" / "bench-agent.py"
    if not script.is_file():
        return None
    cli_bin = pathlib.Path(spec["app"]) / "Contents" / "Helpers" / "ass"
    if not cli_bin.is_file():
        cli_bin = REPO_ROOT / "target" / "release" / "ass"
    if not cli_bin.is_file():
        return {"error": f"Missing ass CLI helper at {cli_bin}"}
    out = subprocess.check_output(
        [sys.executable, "-I", "-B", str(script), spec["bin"], str(cli_bin)],
        text=True,
        timeout=120,
    )
    return json.loads(out)


# ---------------------------------------------------------------------------
# Markdown Report Rendering
# ---------------------------------------------------------------------------


def _fmt(v, suffix: str = "") -> str:
    if v is None:
        return "—"
    return f"{v}{suffix}"


def write_results_markdown(report: dict, out_path: pathlib.Path) -> None:
    sys_info = report["system"]
    lines = [
        "# Ass Reproducible Browser & Agent Benchmark Results",
        "",
        f"- **Measured at:** {report['generated_at']}",
        f"- **Machine:** {sys_info['model']} · {sys_info['cores']} cores · {sys_info['ram_gb']} GB RAM · macOS {sys_info['macos']}",
        f"- **Repo Commit:** `{sys_info['commit']}`",
        "- **Isolation:** Local `127.0.0.1` suites, isolated temp profiles, `proc_pid_rusage(RUSAGE_INFO_V4)` physical footprint. Absent browsers are reported transparently as `not_installed` (zero mocking).",
        "",
        "## Cross-Browser Comparison",
        "",
        "| Browser | Cold Launch | Warm Launch | Speedometer 3.1 | JetStream 2.2 | 1-Tab RAM | 25-Tab RAM | 30s Idle Wakeups | Bundle | Idle Network |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]

    skipped = []
    for bid, row in report["browsers"].items():
        if not row.get("installed"):
            skipped.append(f"- **{row['label']}** (`{bid}`): `not_installed` ({row['expected_app']})")
            continue
        l = row.get("launch") or {}
        sp = (row.get("speedometer") or {}).get("score") or {}
        js = (row.get("jetstream") or {}).get("score") or {}
        m = row.get("memory") or {}
        idle = row.get("idle") or {}
        meta = row.get("meta") or {}
        priv = row.get("privacy") or {}
        cold_s = _fmt((l.get("cold_ms") or {}).get("median"), " ms")
        warm_s = _fmt((l.get("warm_ms") or {}).get("median"), " ms")
        sp_s = _fmt(sp.get("median"))
        js_s = _fmt(js.get("median"))
        t1_s = _fmt((m.get("tab_1") or {}).get("phys_footprint_mb"), " MB")
        t25_s = _fmt((m.get("tab_25") or {}).get("phys_footprint_mb"), " MB")
        wk_s = _fmt(idle.get("wkups_per_sec"), "/s")
        bnd_val = meta.get("app_bundle_mb")
        bnd_s = "OS-bundled" if (bid == "safari" and (bnd_val is None or bnd_val == 0)) else _fmt(bnd_val, " MB")
        priv_s = (
            f"{len(priv.get('unique_hosts', []))}/{priv.get('total_requests')}"
            if "unique_hosts" in priv
            else _fmt(None)
        )
        lines.append(
            f"| **{row['label']}** | {cold_s} | {warm_s} | {sp_s} | {js_s} | {t1_s} | {t25_s} | {wk_s} | {bnd_s} | {priv_s} |"
        )

    ass_idle = (report.get("browsers", {}).get("ass") or {}).get("idle") or {}
    dur_s = float(ass_idle.get("duration_sec") or 0.0)
    pkg_delta = ass_idle.get("pkg_idle_wkups_delta")
    ass_pkg_wk = round(pkg_delta / dur_s, 2) if (pkg_delta is not None and dur_s > 0) else None
    ass_cpu_pct = ass_idle.get("avg_cpu_pct")
    notes = [
        "- **Safari:** `safaridriver` launches WebKit XPC processes under `launchd` outside the driver PID tree, and `/Applications/Safari.app` is a macOS Cryptex symlink (`OS-bundled`), so PID-tree RAM/wakeups and standalone bundle size are omitted (`—`).",
        "- **Arc:** Refuses headless CDP connections on this build; bundle size and idle proxy network traffic are still measured.",
    ]
    if ass_pkg_wk is not None:
        cpu_note = f" at `{ass_cpu_pct}%` avg CPU" if ass_cpu_pct is not None else ""
        notes.append(
            f"- **Idle Wakeups:** Table reports `ri_interrupt_wkups/s` across each browser's full PID tree for strict parity; Ass `ri_pkg_idle_wkups` is `{ass_pkg_wk}/s`{cpu_note}."
        )
    lines.extend(["", "### Measurement Notes", ""] + notes)

    if skipped:
        lines.extend(["", "### Skipped / Not Installed Browsers", ""])
        lines.extend(skipped)

    agent = report.get("agent")
    if agent and isinstance(agent.get("results"), list):
        lines.extend(
            [
                "",
                "## Ass Agent Benchmark (`scripts/bench-agent.py`)",
                "",
                "| Mode | Cold Socket Ready | SPA Task | Tree RSS | `-i` Snapshot Tokens | `--diff` Tokens | Hidden Prompt Injection Blocked |",
                "| --- | ---: | ---: | ---: | ---: | ---: | :---: |",
            ]
        )
        for r in agent["results"]:
            tok = r.get("tokens") or {}
            lines.append(
                f"| `{r['mode']}` | {r['cold_start_ms']} ms | {r['spa_task_ms']} ms | {r['tree_rss_mb']} MB | "
                f"{tok.get('snap_interactive', '—')} | {tok.get('snap_diff', '—')} | "
                f"{'YES' if r.get('hidden_injection_blocked') else 'NO'} |"
            )

    lines.append("")
    out_path.write_text("\n".join(lines), encoding="utf-8")


# ---------------------------------------------------------------------------
# Main CLI
# ---------------------------------------------------------------------------


def main() -> int:
    parser = argparse.ArgumentParser(description="Open reproducible Ass & cross-browser macOS benchmark runner")
    parser.add_argument("--ass-app", default=None, help="Path to ass.app bundle")
    parser.add_argument(
        "--suites-dir",
        default=os.environ.get("ASS_BENCH_SUITES_DIR"),
        help="Directory containing Speedometer/ and JetStream/ suites",
    )
    parser.add_argument(
        "--browsers",
        default="ass,chrome,safari,brave,arc,dia,firefox,zen,orion,vivaldi,edge,opera,ardia,helium,cra,crest,browseros",
        help="Comma-separated browser IDs",
    )
    parser.add_argument(
        "--suites",
        default="meta,launch,privacy,memory,idle,speedometer,jetstream,agent",
        help="Comma-separated suites",
    )
    parser.add_argument("--sp-trials", type=int, default=3)
    parser.add_argument("--js-trials", type=int, default=2)
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "benchmarks"))
    args = parser.parse_args()

    out_dir = pathlib.Path(args.out_dir)
    results_dir = out_dir / "results"
    results_dir.mkdir(parents=True, exist_ok=True)
    suites_dir = pathlib.Path(args.suites_dir) if args.suites_dir else (out_dir / "suites")
    if not suites_dir.is_dir():
        suites_dir = None

    specs = build_browser_specs(args.ass_app)
    selected_browsers = [b.strip() for b in args.browsers.split(",") if b.strip()]
    selected_suites = [s.strip() for s in args.suites.split(",") if s.strip()]

    server = _BenchServer(suites_dir)
    report: dict = {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "system": get_system_env(),
        "browsers": {},
        "agent": None,
    }

    try:
        for bid in selected_browsers:
            spec = specs.get(bid)
            if not spec:
                print(f"[skip] Unknown browser ID: {bid}", file=sys.stderr)
                continue
            app_path = pathlib.Path(spec["app"])
            bin_path = pathlib.Path(spec["bin"])
            if not app_path.exists() or not bin_path.exists():
                print(f"[skip] {spec['label']} ({bid}): not installed at {app_path}", flush=True)
                report["browsers"][bid] = {
                    "id": bid,
                    "label": spec["label"],
                    "installed": False,
                    "expected_app": str(app_path),
                }
                continue

            print(f"\n=== Benchmarking {spec['label']} ({bid}) ===", flush=True)
            row: dict = {
                "id": bid,
                "label": spec["label"],
                "engine": spec["engine"],
                "installed": True,
            }

            def run_safe(suite_name: str, fn):
                try:
                    return fn()
                except Exception as exc:
                    print(f"  [{bid}] {suite_name} failed: {exc}", file=sys.stderr, flush=True)
                    return {"error": str(exc)}

            if "meta" in selected_suites:
                row["meta"] = run_safe("meta", lambda: collect_meta(spec))
            if "launch" in selected_suites:
                row["launch"] = run_safe("launch", lambda: run_launch_suite(spec, server))
            if "privacy" in selected_suites:
                row["privacy"] = run_safe("privacy", lambda: run_privacy_suite(spec, server))
            if "memory" in selected_suites:
                row["memory"] = run_safe("memory", lambda: run_memory_suite(spec, server))
            if "idle" in selected_suites:
                row["idle"] = run_safe("idle", lambda: run_idle_suite(spec, server))
            if "speedometer" in selected_suites:
                row["speedometer"] = run_safe("speedometer", lambda: run_speedometer_suite(spec, server, args.sp_trials))
            if "jetstream" in selected_suites:
                row["jetstream"] = run_safe("jetstream", lambda: run_jetstream_suite(spec, server, args.js_trials))

            report["browsers"][bid] = row
            (results_dir / f"{bid}.json").write_text(json.dumps(row, indent=2), encoding="utf-8")

        if "agent" in selected_suites and report["browsers"].get("ass", {}).get("installed"):
            print("\n=== Benchmarking Ass Agent (scripts/bench-agent.py) ===", flush=True)
            try:
                report["agent"] = run_agent_suite(specs["ass"])
            except Exception as exc:
                report["agent"] = {"error": str(exc)}
    finally:
        server.close()

    (results_dir / "latest.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    write_results_markdown(report, out_dir / "RESULTS.md")
    print(f"\nWrote {results_dir / 'latest.json'} and {out_dir / 'RESULTS.md'}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
