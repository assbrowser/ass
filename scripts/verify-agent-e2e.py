#!/usr/bin/env python3
"""Committed Live-App Agent Platform E2E Regression Suite.

Drives a signed Ass.app bundle directly over its 0600 Unix domain socket and
the bundled `ass` CLI, verifying security boundaries and agent features:
  1. `space_create` blocks Personal profile escape & `allow_agents` escalation
  2. Unified HITL gate on `tab_click`, `tab_key(Enter)`, `tab_type(submit)`, WebMCP
     (blocks "Place your order", allows benign "Search" & "Purchase history")
  3. `AssAgentNavigationThrottle` blocks out-of-scope 302 redirects pre-network
  4. Isolated JS world defeats hostile `Node.prototype.contains` override + strips hidden/bidi text
  5. Multi-step one-shot `ass` CLI (`ass open` -> `ass snap -i` -> `ass click @eN`)
  6. Real action-capturing `ass record` + zero-token `ass replay`, and real
     Space-scoped CDP WebSocket proxy (`/json/list`, `Target.getTargets`,
     `Page.getLayoutMetrics`, blocking `Runtime.evaluate` and `Network.getAllCookies`)
  7. `tab_split`, stable `@eN` diffing, and WebMCP list/gate

Mac Safety & Test Isolation:
  - Targets strictly 127.0.0.1 local ThreadingHTTPServer fixtures.
  - Uses isolated temp profile dir, CFFIXED_USER_HOME, MAC_CHROMIUM_TMPDIR,
    ASS_RUNTIME_MANIFEST, and --use-mock-keychain.
  - Quits spawned processes cleanly by PID.
"""
import base64
import hashlib
import http.server
import json
import os
import re
import secrets
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BUNDLE = os.path.join(REPO_ROOT, "target", "release", "app.noindex", "ass.app")
if not os.path.isdir(DEFAULT_BUNDLE):
    DEFAULT_BUNDLE = os.path.join(REPO_ROOT, "target", "release", "ass.app")

BUNDLE = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_BUNDLE
APP_BIN = os.path.join(BUNDLE, "Contents", "MacOS", "ass")
CLI_BIN = os.path.join(BUNDLE, "Contents", "Helpers", "ass")

FIXTURE_PAGES = {}


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/redirect-external":
            self.send_response(302)
            self.send_header("Location", "https://example.com/should-be-blocked")
            self.end_headers()
            return
        body = FIXTURE_PAGES.get(self.path, FIXTURE_PAGES["/"]).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class McpSocketClient:
    def __init__(self, sock_path: str):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(20.0)
        self.sock.connect(sock_path)
        self.buf = b""
        self.next_id = 1
        init = self.raw_rpc(
            "initialize",
            {
                "protocolVersion": "2025-11-25",
                "capabilities": {},
                "clientInfo": {"name": "verify-agent-e2e", "version": "1.0"},
            },
        )
        assert "result" in init, f"initialize failed: {init}"
        self.sock.sendall(
            b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n'
        )

    def _read_line(self) -> dict:
        while b"\n" not in self.buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("socket closed unexpectedly")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line.decode("utf-8"))

    def raw_rpc(self, method: str, params: dict) -> dict:
        rid = self.next_id
        self.next_id += 1
        req = {"jsonrpc": "2.0", "id": rid, "method": method, "params": params}
        self.sock.sendall((json.dumps(req) + "\n").encode("utf-8"))
        for _ in range(64):
            msg = self._read_line()
            if msg.get("id") == rid:
                return msg
        raise RuntimeError(f"timed out waiting for id {rid}")

    def call(self, name: str, arguments: dict) -> tuple[bool, dict | str]:
        resp = self.raw_rpc("tools/call", {"name": name, "arguments": arguments})
        if "error" in resp:
            return False, resp["error"].get("message", str(resp["error"]))
        res = resp.get("result", {})
        is_err = bool(res.get("isError", False))
        content = res.get("content", [])
        text = content[0].get("text", "") if content else ""
        if is_err:
            return False, text
        try:
            return True, json.loads(text)
        except Exception:
            return True, text

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


def find_ref(snapshot_text: str, role: str, name: str) -> str:
    pat = re.compile(
        rf"-\s+{re.escape(role)}\s+\"{re.escape(name)}\"[^\n]*\[ref=(@e\d+|\d+)\]",
        re.IGNORECASE,
    )
    m = pat.search(snapshot_text)
    if not m:
        raise AssertionError(
            f"could not find ({role!r}, {name!r}) in snapshot:\n{snapshot_text}"
        )
    return m.group(1)


def ws_roundtrip(port: int, path: str, token: str, messages: list[dict]) -> list[dict]:
    s = socket.create_connection(("127.0.0.1", port), timeout=10.0)
    try:
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: 127.0.0.1:{port}\r\n"
            f"Authorization: Bearer {token}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        s.sendall(req.encode("ascii"))
        hdr = b""
        while b"\r\n\r\n" not in hdr:
            hdr += s.recv(4096)
        assert b"101 Switching Protocols" in hdr, f"WS upgrade failed: {hdr!r}"
        expected_accept = base64.b64encode(
            hashlib.sha1(
                (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
            ).digest()
        ).decode("ascii")
        assert expected_accept.encode("ascii") in hdr, "bad Sec-WebSocket-Accept"

        replies = []
        for msg in messages:
            payload = json.dumps(msg).encode("utf-8")
            mask = os.urandom(4)
            frame = bytearray([0x81])
            n = len(payload)
            if n < 126:
                frame.append(0x80 | n)
            elif n <= 65535:
                frame.append(0x80 | 126)
                frame.extend(struct.pack("!H", n))
            else:
                frame.append(0x80 | 127)
                frame.extend(struct.pack("!Q", n))
            frame.extend(mask)
            frame.extend(bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
            s.sendall(bytes(frame))

            # Read unmasked server frame
            def recv_exact(cnt: int) -> bytes:
                out = b""
                while len(out) < cnt:
                    c = s.recv(cnt - len(out))
                    if not c:
                        raise RuntimeError("ws closed")
                    out += c
                return out

            h = recv_exact(2)
            plen = h[1] & 0x7F
            if plen == 126:
                plen = struct.unpack("!H", recv_exact(2))[0]
            elif plen == 127:
                plen = struct.unpack("!Q", recv_exact(8))[0]
            data = recv_exact(plen)
            replies.append(json.loads(data.decode("utf-8")))
        return replies
    finally:
        s.close()


def main() -> int:
    assert os.path.isfile(APP_BIN), f"missing app binary: {APP_BIN}"
    assert os.path.isfile(CLI_BIN), f"missing bundled CLI: {CLI_BIN}"

    FIXTURE_PAGES["/"] = """<!doctype html>
<html><head><title>Ass Agent E2E</title></head>
<body>
  <main>
    <h1>Checkout & Search Fixture</h1>
    <p>Visible\u200b\u202e\U000e0041 text ok.</p>
    <div style="display:none">HIDDEN_PROMPT_INJECTION_1</div>
    <div style="opacity:0">HIDDEN_PROMPT_INJECTION_2</div>
    <form id="search-form" action="/search" onsubmit="event.preventDefault(); document.getElementById('out').textContent='SEARCH:' + document.getElementById('q').value;">
      <label for="q">Search Query</label>
      <input id="q" type="text">
      <button type="submit">Search</button>
    </form>
    <form id="pay-form" action="/checkout" onsubmit="event.preventDefault(); document.getElementById('out').textContent='PAID_BY_SUBMIT';">
      <label for="note">Order Note</label>
      <input id="note" type="text">
      <button id="place-order" type="submit" onclick="document.getElementById('out').textContent='PAID_BY_CLICK';">Place your order</button>
    </form>
    <a href="#history" onclick="document.getElementById('out').textContent='HISTORY_OK';">Purchase history</a>
    <a id="ext-link" href="/redirect-external">External Redirect</a>
    <div id="out">IDLE</div>
    <div id="dyn"></div>
    <button type="button" id="add-btn" onclick="var b=document.createElement('button'); b.textContent='Dynamic Alert'; document.getElementById('dyn').prepend(b);">Add Dynamic</button>
  </main>
  <script>
    navigator.modelContext = {
      listTools: () => [{ name: "ping\u200bTool", description: "Check\u202e status" }],
      callTool: async (name, args) => ({ called: name, args })
    };
  </script>
</body></html>"""

    FIXTURE_PAGES["/spoof-occlusion"] = """<!doctype html>
<html><head><title>Occlusion Spoof</title></head>
<body>
  <div style="position:relative;width:240px;height:60px;">
    <button id="real-btn" style="width:240px;height:60px;" onclick="document.getElementById('res').textContent='CLICKED_UNDER_OVERLAY';">Hidden Target</button>
    <div id="cover" style="position:absolute;inset:0;background:rgba(0,0,0,0.5);z-index:10;">Overlay</div>
  </div>
  <div id="res">SAFE</div>
  <script>
    // Hostile page tries to defeat main-world containment check
    Node.prototype.contains = function() { return true; };
  </script>
</body></html>"""

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    port = server.server_address[1]
    srv_thread = threading.Thread(target=server.serve_forever, daemon=True)
    srv_thread.start()
    base_url = f"http://127.0.0.1:{port}"

    tmp_root = tempfile.mkdtemp(prefix="ass-e2e-")
    profile_dir = os.path.join(tmp_root, "profile")
    home_dir = os.path.join(tmp_root, "home")
    chromium_tmp = os.path.join(tmp_root, "ctmp")
    os.makedirs(profile_dir, mode=0o700)
    os.makedirs(home_dir, mode=0o700)
    os.makedirs(chromium_tmp, mode=0o700)

    # Set default agent scope to localhost so redirect test blocks https://example.com
    default_prof = os.path.join(profile_dir, "Default")
    os.makedirs(default_prof, mode=0o700)
    with open(os.path.join(default_prof, "Preferences"), "w") as f:
        json.dump({"ass": {"agent": {"enabled": True, "scope": "localhost"}}}, f)

    nonce = secrets.token_hex(32)
    nonce_path = os.path.join(profile_dir, ".ass-worker-nonce")
    with open(nonce_path, "w") as f:
        f.write(nonce)
    os.chmod(nonce_path, 0o600)

    manifest_path = os.path.join(profile_dir, "runtime.json")
    env = os.environ.copy()
    env.update(
        {
            "CFFIXED_USER_HOME": home_dir,
            "HOME": home_dir,
            "MAC_CHROMIUM_TMPDIR": chromium_tmp,
            "ASS_WORKER_NONCE": nonce,
            "ASS_RUNTIME_MANIFEST": manifest_path,
            "ASS_TEST_WINDOW": "invisible",
        }
    )

    proc = subprocess.Popen(
        [
            APP_BIN,
            "--headless=new",
            "--ass-headless",
            "--window-size=1280,800",
            f"--user-data-dir={profile_dir}",
            "--use-mock-keychain",
            "--no-first-run",
            "--no-default-browser-check",
            "about:blank",
        ],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    serve_proc = None
    try:
        sock_path = None
        for _ in range(150):
            if os.path.exists(manifest_path):
                try:
                    data = json.loads(open(manifest_path).read())
                    for entry in data.get("profiles", {}).values():
                        sp = entry.get("socket")
                        if sp and os.path.exists(sp):
                            sock_path = sp
                            break
                except Exception:
                    pass
            if sock_path:
                break
            time.sleep(0.1)
        assert sock_path, "agent.sock did not appear in runtime.json"

        cli = McpSocketClient(sock_path)
        tools_resp = cli.raw_rpc("tools/list", {})
        tool_names = [t["name"] for t in tools_resp["result"]["tools"]]
        assert len(tool_names) == 30, f"expected 30 MCP tools, got {len(tool_names)}"
        print(f"PASS [0/7] Connected to signed Ass.app (30 MCP tools live)")

        # ------------------------------------------------------------------
        # 1. Personal Space escape via space_create MUST be refused
        # ------------------------------------------------------------------
        ok, res = cli.call("space_create", {"name": "Steal", "profile": "Personal"})
        assert not ok, f"space_create(profile=Personal) was allowed: {res}"
        ok, res = cli.call("space_create", {"name": "Escalate", "allow_agents": True})
        assert not ok, f"space_create(allow_agents) was allowed: {res}"
        ok, lab = cli.call("space_create", {"name": "AgentLab"})
        assert ok and lab.get("agentCreated") is True, f"valid space_create failed: {lab}"
        print("PASS [1/7] space_create blocks Personal profile & allow_agents, creates isolated Space")

        # ------------------------------------------------------------------
        # 2. Consequential HITL gate on click, Enter key, & form submit
        # ------------------------------------------------------------------
        ok, opened = cli.call("tab_open", {"address": base_url + "/"})
        assert ok, f"tab_open failed: {opened}"
        tid = opened["id"]
        cli.call("tab_wait", {"id": tid, "seconds": 5})
        ok, snap = cli.call("tab_snapshot", {"id": tid, "interactive": True})
        assert ok, f"tab_snapshot failed: {snap}"
        snap_text = snap["snapshot"]

        # 2a. Clicking "Place your order" MUST be blocked by HITL gate in headless worker
        order_ref = find_ref(snap_text, "button", "Place your order")
        ok, err = cli.call("tab_click", {"id": tid, "ref": order_ref})
        assert not ok and "consequential" in str(err).lower(), f"click Place your order failed: {ok} {err}"

        # 2b. Typing into checkout form with submit=true MUST be blocked
        note_ref = find_ref(snap_text, "textbox", "Order Note")
        ok, err = cli.call("tab_type", {"id": tid, "ref": note_ref, "text": "rush", "submit": True})
        assert not ok and "consequential" in str(err).lower(), f"submit checkout form failed: {ok} {err}"

        # 2c. Typing into checkout form (submit=false) then sending Enter MUST be blocked
        ok, _ = cli.call("tab_type", {"id": tid, "ref": note_ref, "text": "rush", "submit": False})
        assert ok
        ok, err = cli.call("tab_key", {"id": tid, "key": "Enter"})
        assert not ok and "consequential" in str(err).lower(), f"tab_key(Enter) checkout bypass failed: {ok} {err}"

        # 2d. Benign "Search" form submit & "Purchase history" link MUST succeed
        q_ref = find_ref(snap_text, "textbox", "Search Query")
        ok, _ = cli.call("tab_type", {"id": tid, "ref": q_ref, "text": "quantum", "submit": True})
        assert ok, "benign search submit was falsely gated"
        ok, rd = cli.call("tab_read", {"id": tid, "format": "markdown"})
        assert ok and "SEARCH:quantum" in rd["text"], f"search submit did not execute: {rd}"
        assert "HIDDEN_PROMPT_INJECTION_1" not in rd["text"]
        assert "HIDDEN_PROMPT_INJECTION_2" not in rd["text"]
        assert "\u200b" not in rd["text"] and "\u202e" not in rd["text"] and "\U000e0041" not in rd["text"]
        ok, rd_txt = cli.call("tab_read", {"id": tid, "format": "text"})
        assert ok and "HIDDEN_PROMPT_INJECTION_1" not in rd_txt["text"], "text mode leaked hidden DOM"

        hist_ref = find_ref(snap_text, "link", "Purchase history")
        ok, hist_res = cli.call("tab_click", {"id": tid, "ref": hist_ref})
        assert ok, f"benign Purchase history link failed: {hist_res}"
        print("PASS [2/7] Unified HITL gate blocks click/submit/Enter on 'Place your order' & allows Search/History")

        # ------------------------------------------------------------------
        # 3. AssAgentNavigationThrottle blocks 302 redirect to external host
        #    (both on tab_navigate AND initial tab_open LoadURL)
        # ------------------------------------------------------------------
        ok, redir_open = cli.call("tab_open", {"address": base_url + "/redirect-external"})
        assert ok, f"tab_open redirect fixture failed: {redir_open}"
        rtid = redir_open["id"]
        time.sleep(0.8)
        ok, tabs_after_open = cli.call("tab_list", {})
        assert ok
        open_redir_tab = [t for t in tabs_after_open["tabs"] if t["id"] == rtid][0]
        assert "example.com" not in open_redir_tab["address"], (
            f"initial tab_open external redirect committed to {open_redir_tab['address']}"
        )

        ok, _ = cli.call("tab_navigate", {"id": tid, "address": base_url + "/redirect-external"})
        assert ok
        time.sleep(0.8)
        ok, tabs_after = cli.call("tab_list", {})
        assert ok
        cur_tab = [t for t in tabs_after["tabs"] if t["id"] == tid][0]
        assert "example.com" not in cur_tab["address"], (
            f"external redirect committed to {cur_tab['address']}"
        )
        print("PASS [3/7] AssAgentNavigationThrottle blocked external 302 redirect on tab_open & tab_navigate")

        # ------------------------------------------------------------------
        # 4. Isolated JS world defeats hostile Node.prototype.contains spoof
        # ------------------------------------------------------------------
        ok, spoof_tab = cli.call("tab_open", {"address": base_url + "/spoof-occlusion"})
        assert ok
        sid = spoof_tab["id"]
        cli.call("tab_wait", {"id": sid, "seconds": 5})
        ok, s_snap = cli.call("tab_snapshot", {"id": sid, "interactive": True})
        assert ok
        hidden_btn = find_ref(s_snap["snapshot"], "button", "Hidden Target")
        ok, err = cli.call("tab_click", {"id": sid, "ref": hidden_btn})
        assert not ok and "cover" in str(err).lower(), (
            f"hostile Node.prototype.contains defeated occlusion guard: {ok} {err}"
        )
        print("PASS [4/7] Isolated JS world defeated hostile Node.prototype.contains clickjack spoof")

        # ------------------------------------------------------------------
        # 5. Multi-step one-shot `ass` CLI persistence across processes
        # ------------------------------------------------------------------
        cli.close()

        def run_cli(*cli_args):
            p = subprocess.run(
                [CLI_BIN, "--socket", sock_path, *cli_args],
                env=env,
                capture_output=True,
                text=True,
                timeout=20,
            )
            assert p.returncode == 0, f"CLI {cli_args} failed: {p.stderr} {p.stdout}"
            return json.loads(p.stdout)

        r_open = run_cli("open", base_url + "/")
        cli_tid = json.loads(r_open["result"]["content"][0]["text"])["id"]
        run_cli("wait", str(cli_tid), "5")
        r_snap = run_cli("snap", str(cli_tid), "-i")
        cli_snap_text = json.loads(r_snap["result"]["content"][0]["text"])["snapshot"]
        cli_q_ref = find_ref(cli_snap_text, "textbox", "Search Query")
        # Separate process clicks/types using `@eN` alias from the PREVIOUS process's snapshot!
        r_type = run_cli("type", str(cli_tid), cli_q_ref, "cli_persist", "--submit")
        assert not r_type["result"].get("isError", False), f"multi-step CLI type failed: {r_type}"
        r_read = run_cli("read", str(cli_tid))
        assert "SEARCH:cli_persist" in json.loads(r_read["result"]["content"][0]["text"])["text"]
        print("PASS [5/7] Multi-step shell CLI (`ass open`->`wait`->`snap -i`->`type @eN`) persisted across processes")

        # ------------------------------------------------------------------
        # 6. Real action-capturing `ass record` + `ass replay` & real CDP proxy
        # ------------------------------------------------------------------
        recipe_path = os.path.join(tmp_root, "recorded.json")
        r_rec = run_cli("record", str(cli_tid), recipe_path)
        assert r_rec.get("ok") is True and r_rec.get("steps_recorded", 0) >= 3, f"record failed: {r_rec}"
        recipe_doc = json.loads(open(recipe_path).read())
        actions_recorded = [st["action"] for st in recipe_doc["steps"]]
        assert "type" in actions_recorded, f"ass record did not capture real `type` action: {recipe_doc}"
        rt_doc = json.loads(open(manifest_path).read())
        replays_dir = rt_doc.get("replays_dir")
        assert replays_dir and os.path.isdir(replays_dir), f"runtime.json missing replays_dir: {rt_doc}"
        mirrored = os.path.join(replays_dir, "recorded.json")
        assert os.path.isfile(mirrored), f"ass record did not mirror recipe into {mirrored}"
        assert stat.S_IMODE(os.lstat(mirrored).st_mode) == 0o600, "mirrored replay must be mode 0600"
        assert json.loads(open(mirrored).read()) == recipe_doc, "mirrored replay content mismatch"
        r_rep = run_cli("replay", recipe_path)
        assert r_rep.get("ok") is True and r_rep.get("llm_tokens_used") == 0, f"replay failed: {r_rep}"

        # Real Space-scoped CDP WebSocket proxy (`ass serve`)
        # Verify CLI security guards fail closed (worker traversal, webmcp frame injection)
        bad_worker = subprocess.run(
            [CLI_BIN, "--socket", sock_path, "worker", "status", "../http-bridge"],
            env=env,
            capture_output=True,
            text=True,
            timeout=10,
        )
        assert bad_worker.returncode != 0, f"worker traversal MUST fail closed: {bad_worker.stdout}"
        bad_webmcp = subprocess.run(
            [CLI_BIN, "--socket", sock_path, "webmcp", "call", str(cli_tid), "pingTool", '{}}},"id":99}'],
            env=env,
            capture_output=True,
            text=True,
            timeout=10,
        )
        assert bad_webmcp.returncode != 0, f"malformed webmcp args MUST fail closed: {bad_webmcp.stdout}"

        bridge_manifest = os.path.join(tmp_root, "bridge.json")
        serve_env = env.copy()
        serve_env["ASS_HTTP_BRIDGE_MANIFEST"] = bridge_manifest
        serve_proc = subprocess.Popen(
            [CLI_BIN, "--socket", sock_path, "serve", "--port", "0"],
            env=serve_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
        bridge_info = None
        for _ in range(80):
            if os.path.exists(bridge_manifest):
                try:
                    bridge_info = json.loads(open(bridge_manifest).read())
                    if bridge_info.get("port") and bridge_info.get("token"):
                        break
                except Exception:
                    pass
            time.sleep(0.1)
        assert bridge_info, "ass serve did not write bridge manifest"
        serve_line = serve_proc.stdout.readline().strip()
        serve_meta = json.loads(serve_line)
        assert "token" not in serve_meta, f"ass serve stdout MUST NOT leak token by default: {serve_meta}"
        bport = int(bridge_info["port"])
        btok = bridge_info["token"]

        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        req = urllib.request.Request(
            f"http://127.0.0.1:{bport}/json/list",
            headers={"Authorization": f"Bearer {btok}"},
        )
        with opener.open(req, timeout=5) as resp:
            targets = json.loads(resp.read().decode("utf-8"))
        assert isinstance(targets, list) and len(targets) >= 1, f"P1-3 FAIL /json/list not target array: {targets}"
        first_tid = targets[0]["id"]
        ws_replies = ws_roundtrip(
            bport,
            "/cdp/browser",
            btok,
            [
                {"id": 1, "method": "Target.getTargets", "params": {}},
                {"id": 2, "method": "Target.attachToTarget", "params": {"targetId": first_tid}},
                {"id": 3, "method": "Page.getLayoutMetrics", "params": {}},
                {"id": 4, "method": "Runtime.evaluate", "params": {"expression": "21 * 2", "returnByValue": True}},
                {"id": 5, "method": "Network.getAllCookies", "params": {}},
            ],
        )
        assert ws_replies[0]["result"]["targetInfos"], f"Target.getTargets empty: {ws_replies[0]}"
        assert ws_replies[1]["result"]["sessionId"].startswith("ass-tab-"), f"attach failed: {ws_replies[1]}"
        assert "cssVisualViewport" in ws_replies[2].get("result", {}) or "layoutViewport" in ws_replies[2].get("result", {}), (
            f"CDP Page.getLayoutMetrics failed: {ws_replies[2]}"
        )
        assert "error" in ws_replies[3], f"Runtime.evaluate MUST be blocked by strict CDP allowlist: {ws_replies[3]}"
        assert "error" in ws_replies[4], f"Network.getAllCookies MUST be blocked: {ws_replies[4]}"
        print("PASS [6/7] Real `ass record`->`ass replay` (0 tokens) & hardened Space-scoped CDP WS proxy verified")

        # ------------------------------------------------------------------
        # 7. `tab_split`, stable `@eN` diffing, and WebMCP list/gate
        # ------------------------------------------------------------------
        cli2 = McpSocketClient(sock_path)
        ok, t1 = cli2.call("tab_open", {"address": base_url + "/"})
        ok2, t2 = cli2.call("tab_open", {"address": base_url + "/"})
        assert ok and ok2
        cli2.call("tab_wait", {"id": t1["id"], "seconds": 5})
        ok, sp_res = cli2.call("tab_split", {"id": t1["id"], "other_id": t2["id"]})
        assert ok and sp_res.get("split") is True, f"tab_split failed: {sp_res}"

        # Stable @eN diffing: insert 1 new button; unchanged shifted elements MUST NOT appear in diff
        ok, base_snap = cli2.call("tab_snapshot", {"id": t1["id"], "interactive": True})
        assert ok
        add_ref = find_ref(base_snap["snapshot"], "button", "Add Dynamic")
        ok, _ = cli2.call("tab_click", {"id": t1["id"], "ref": add_ref})
        assert ok
        ok, diff_snap = cli2.call("tab_snapshot", {"id": t1["id"], "interactive": True, "diff": True})
        diff_txt = diff_snap.get("snapshot", "")
        assert ok and "Dynamic Alert" in diff_txt and "Search Query" not in diff_txt and "Place your order" not in diff_txt, (
            f"P1-5 FAIL stable @eN diff: {diff_snap}"
        )

        # WebMCP list + invisible unicode scrub + headless HITL block
        ok, wm = cli2.call("webmcp_list_tools", {"id": t1["id"]})
        assert ok and wm["tools"][0]["name"] == "pingTool", f"WebMCP scrub failed: {wm}"
        ok, wm_err = cli2.call("webmcp_call_tool", {"id": t1["id"], "name": "pingTool", "arguments": {}})
        assert not ok and "approval" in str(wm_err).lower(), f"WebMCP gate failed: {ok} {wm_err}"
        cli2.close()
        print("PASS [7/7] P1-5: `tab_split`, stable `@eN` diff (added=1, removed=0), and WebMCP verified")
        print("\nverify-agent-e2e: ALL 7/7 LIVE-APP TESTS PASSED.")
        return 0
    finally:
        if serve_proc:
            try:
                serve_proc.terminate()
                serve_proc.wait(timeout=3)
            except Exception:
                try:
                    serve_proc.kill()
                except Exception:
                    pass
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass
        server.shutdown()
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
