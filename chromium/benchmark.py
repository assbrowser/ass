#!/usr/bin/env python3
"""Head-to-head browser benchmark: ass.app vs. baseline Chromium build.

Measures cold launch time to local 127.0.0.1 page load, total process count,
and RSS/memory footprint in isolated temporary profiles (zero real profile
access, loopback 127.0.0.1 traffic only).

Usage:
  python3 chromium/benchmark.py /path/to/AppA.app [/path/to/AppB.app]
"""

import http.server
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time


class QuietHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = (
            b"<!doctype html><html><head><title>ass bench</title></head>"
            b"<body><h1>ass benchmark</h1><p>Loopback page loaded.</p></body></html>"
        )
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        pass


def start_local_server():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), QuietHandler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, port


def find_executable(app_bundle: str) -> str:
    macos_dir = os.path.join(app_bundle, "Contents", "MacOS")
    for candidate in ("ass", "Chromium", "Google Chrome"):
        path = os.path.join(macos_dir, candidate)
        if os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    entries = [
        os.path.join(macos_dir, name)
        for name in os.listdir(macos_dir)
        if os.path.isfile(os.path.join(macos_dir, name))
        and os.access(os.path.join(macos_dir, name), os.X_OK)
    ]
    if not entries:
        raise FileNotFoundError(f"No executable found in {macos_dir}")
    return entries[0]


def collect_descendants(root_pid: int) -> list[tuple[int, int]]:
    """Return [(pid, rss_kb)] for root_pid and its children using safe ps columns only."""
    out = subprocess.check_output(["ps", "-axo", "pid=,ppid=,rss="], text=True)
    children: dict[int, list[int]] = {}
    rss: dict[int, int] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 3:
            continue
        pid, ppid, mem = int(parts[0]), int(parts[1]), int(parts[2])
        children.setdefault(ppid, []).append(pid)
        rss[pid] = mem
    seen = []
    stack = [root_pid]
    while stack:
        cur = stack.pop()
        if cur in rss:
            seen.append((cur, rss[cur]))
            stack.extend(children.get(cur, []))
    return seen


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def bench_app(app_bundle: str, url: str) -> dict:
    exe = find_executable(app_bundle)
    tmp = tempfile.mkdtemp(prefix="ass-bench.")
    profile = os.path.join(tmp, "profile")
    home = os.path.join(tmp, "home")
    chromium_tmp = os.path.join(tmp, "tmp")
    os.makedirs(profile)
    os.makedirs(home)
    os.makedirs(chromium_tmp)
    port = free_port()
    env = os.environ.copy()
    env["CFFIXED_USER_HOME"] = home
    env["MAC_CHROMIUM_TMPDIR"] = chromium_tmp
    env["ASS_PROFILE_DIR"] = profile
    env["ASS_TEST_WINDOW"] = "invisible"
    cmd = [
        exe,
        f"--user-data-dir={profile}",
        f"--remote-debugging-port={port}",
        "--use-mock-keychain",
        "--no-first-run",
        "--no-default-browser-check",
    ]
    if os.path.basename(exe) != "ass":
        cmd.append("--headless=new")
    cmd.append(url)
    t0 = time.monotonic()
    proc = subprocess.Popen(
        cmd,
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    ready_ms = None
    try:
        deadline = t0 + 20.0
        while time.monotonic() < deadline:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    ready_ms = (time.monotonic() - t0) * 1000.0
                    break
            except OSError:
                time.sleep(0.05)
        time.sleep(2.0)
        procs = collect_descendants(proc.pid)
        total_mb = sum(kb for _, kb in procs) / 1024.0
        return {
            "app": app_bundle,
            "ready_ms": round(ready_ms, 1) if ready_ms is not None else None,
            "processes": len(procs),
            "rss_mb": round(total_mb, 1),
        }
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    if len(sys.argv) < 2:
        print("Usage: python3 chromium/benchmark.py /path/to/App.app [...]", file=sys.stderr)
        sys.exit(2)
    srv, port = start_local_server()
    url = f"http://127.0.0.1:{port}/"
    try:
        for app in sys.argv[1:]:
            res = bench_app(app, url)
            print(
                f"{res['app']}: ready={res['ready_ms']}ms | "
                f"procs={res['processes']} | rss={res['rss_mb']} MB"
            )
    finally:
        srv.shutdown()


if __name__ == "__main__":
    main()
