#!/usr/bin/env python3
"""Consolidated interactive wiring, motion, geometry, glass, and agent E2E suite."""

from __future__ import annotations

import argparse
import base64
import http.server
import json
import os
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import common  # noqa: E402

PAD_X = 26
PAD_TOP = 12
PAD_BOTTOM = 34
COLLAPSED_BAR_H = 38


def _hex_to_rgb(s: str) -> tuple[int, int, int] | None:
    s = (s or "").strip().lower()
    if s.startswith("#") and len(s) == 7:
        return (int(s[1:3], 16), int(s[3:5], 16), int(s[5:7], 16))
    if s.startswith(("rgb(", "rgba(")):
        nums = [int(float(x.strip())) for x in s[s.find("(") + 1 : s.find(")")].split(",")[:3]]
        return (nums[0], nums[1], nums[2])
    return None


def _rgb_dist(a: tuple[int, int, int] | None, b: tuple[int, int, int] | None) -> int:
    if not a or not b:
        return 999
    return sum(abs(x - y) for x, y in zip(a, b))


READ_COLOR_JS = """(() => {
  const root = document.documentElement;
  const cs = getComputedStyle(root);
  return {
    mode: document.body.dataset.mode || '',
    overlay: document.body.dataset.compactOverlay || '',
    blending: root.classList.contains('is-blending'),
    tone: root.dataset.tone || '',
    ink: cs.getPropertyValue('--ink').trim(),
    ground: cs.getPropertyValue('--ground').trim(),
    chrome: cs.getPropertyValue('--chrome').trim(),
  };
})()"""


def run_compact_blend_sync(app_bin: str) -> None:
    with common.isolated_app(app_bin) as (_proc, port, _tmp, _env):
        ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
        st_t = common.wait_target(
            port, lambda t: (t.get("url") or "").startswith(("ass://start", "chrome://ass-start"))
        )
        c_hbar = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        c_st = common.SimpleCDP(st_t["webSocketDebuggerUrl"])
        conns = [c_hbar, c_st]
        try:
            time.sleep(0.8)
            c_hbar.eval("""(() => {
              chrome.send('ass.chrome.updateSpace', [{
                id: 'personal', name: 'Personal', themeId: 'custom',
                customInk: '#000000', customGround: '#ffffff'
              }]);
              chrome.send('ass.chrome.createSpace', [{
                name: 'Work', icon: 'spark', themeId: 'custom',
                customInk: '#e6f5ea', customGround: '#00360e'
              }]);
              return true;
            })()""")
            time.sleep(0.5)
            work_id = c_hbar.eval("""(async () => {
              const st = await window.assTheme.sendWithPromise('ass.chrome.getState');
              const w = (st.spaces || []).find(s => s.name === 'Work');
              if (!w) throw new Error('Work space not created');
              chrome.send('ass.chrome.updateSpace', [{
                id: w.id, name: 'Work', icon: 'spark', themeId: 'custom',
                customInk: '#e6f5ea', customGround: '#00360e'
              }]);
              chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]);
              return w.id;
            })()""")
            time.sleep(0.5)
            c_hbar.eval("chrome.send('ass.chrome.runCommand', [{ command: 'toggle_compact' }]); true")
            ov_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/?overlay=1")
            c_ov = common.SimpleCDP(ov_t["webSocketDebuggerUrl"])
            conns.append(c_ov)
            for _ in range(30):
                if c_hbar.eval("document.body.dataset.mode") == "collapsed":
                    break
                time.sleep(0.1)
            time.sleep(0.3)

            h0 = c_hbar.eval(READ_COLOR_JS)
            o0 = c_ov.eval(READ_COLOR_JS)
            s0 = c_st.eval(READ_COLOR_JS)
            assert h0["mode"] == "collapsed" and o0["overlay"] == "true"
            assert h0["tone"] == "light" and s0["tone"] == "light"
            assert not h0["blending"] and not s0["blending"]

            mid_pal = c_ov.eval("""(() => {
              const pal = window.assTheme.blendPalettes(
                { ink: '#000000', ground: '#ffffff', artInk: '#000000' },
                { ink: '#e6f5ea', ground: '#00360e', artInk: '#e6f5ea' },
                0.5
              );
              window.assTheme.applyLiveBlend(pal);
              chrome.send('ass.chrome.previewChromeBlend', [{
                chrome: pal.chrome, ink: pal.ink, ground: pal.ground, artInk: pal.artInk,
                page: pal.page, raised: pal.raised, muted: pal.muted, dark: pal.dark
              }]);
              return pal;
            })()""")
            time.sleep(0.15)
            h1 = c_hbar.eval(READ_COLOR_JS)
            s1 = c_st.eval(READ_COLOR_JS)
            assert h1["blending"] and s1["blending"]
            assert h1["chrome"].lower() == mid_pal["chrome"].lower()
            assert s1["ground"].lower() == mid_pal["ground"].lower()

            c_ov.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(work_id)} }}])")
            mid_samples = []
            for _ in range(10):
                hm = c_hbar.eval(READ_COLOR_JS)
                sm = c_st.eval(READ_COLOR_JS)
                d = _rgb_dist(_hex_to_rgb(hm["ground"]), _hex_to_rgb(sm["ground"]))
                mid_samples.append((hm["ground"], sm["ground"], hm["blending"], sm["blending"], d))
                time.sleep(0.025)
            assert max(x[4] for x in mid_samples) == 0, f"Blend divergence: {mid_samples}"
            assert all(x[0].lower() == mid_pal["ground"].lower() and x[2] and x[3] for x in mid_samples), mid_samples

            c_ov.eval("chrome.send('ass.chrome.previewChromeBlend', [{ clear: true }]); true")
            time.sleep(0.2)
            h3 = c_hbar.eval(READ_COLOR_JS)
            s3 = c_st.eval(READ_COLOR_JS)
            assert not h3["blending"] and not s3["blending"]
            assert h3["ground"].lower() == "#00360e" and s3["ground"].lower() == "#00360e"

            assert c_ov.eval("document.hidden") is True
            c_ov.eval("""(() => {
              const btn = Array.from(document.querySelectorAll('.space-strip-icons .space-strip-btn'))
                .find(b => (b._d && b._d.id === 'personal') || b.dataset.spaceId === 'personal' || (b.title || '').includes('Personal'));
              if (!btn) throw new Error('personal space button missing');
              btn.click();
            })()""")
            time.sleep(0.25)
            h4 = c_hbar.eval(READ_COLOR_JS)
            s4 = c_st.eval(READ_COLOR_JS)
            assert not h4["blending"] and not s4["blending"]
            assert h4["ground"].lower() == "#ffffff" and s4["ground"].lower() == "#ffffff"
        finally:
            for c in conns:
                c.close()
    print("PASS [1/6] compact_blend_sync")


def run_compact_overlay_geom(app_bin: str) -> None:
    with common.isolated_app(
        app_bin, extra_args=["--window-size=1100,760"]
    ) as (proc, port, tmp_root, _env):
        ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
        st_t = common.wait_target(
            port, lambda t: (t.get("url") or "").startswith(("ass://start", "chrome://ass-start"))
        )
        c_ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        c_st = common.SimpleCDP(st_t["webSocketDebuggerUrl"])
        try:
            time.sleep(0.8)
            c_ch.eval("""(() => {
              chrome.send('ass.chrome.updateSpace', [{
                id: 'personal', name: 'Personal', themeId: 'custom',
                customInk: '#dcfce7', customGround: '#052e16'
              }]);
              return true;
            })()""")
            time.sleep(0.4)
            c_ch.eval("chrome.send('ass.chrome.runCommand', [{ command: 'toggle_compact' }]); true")
            common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/?overlay=1")
            for _ in range(30):
                if c_ch.eval("document.body.dataset.mode") == "collapsed":
                    break
                time.sleep(0.1)
            time.sleep(0.4)

            wins = [w for w in common.list_pid_windows(proc.pid) if w["w"] >= 120 and w["h"] >= 80]
            main_w = max([w for w in wins if w["onscreen"]], key=lambda w: w["w"] * w["h"])
            c_st.send("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": 2, "y": 160})
            time.sleep(0.5)

            wins_after = [w for w in common.list_pid_windows(proc.pid) if w["w"] >= 120 and w["h"] >= 80]
            ov_cands = [w for w in wins_after if w["id"] != main_w["id"] and w["h"] > 300]
            assert ov_cands, f"Overlay window missing: {wins_after}"
            ov_w = max(ov_cands, key=lambda w: w["h"])

            card_x = ov_w["x"] + PAD_X
            card_y = ov_w["y"] + PAD_TOP
            card_h = ov_w["h"] - PAD_TOP - PAD_BOTTOM
            card_bottom = card_y + card_h
            exp_x = main_w["x"] + 8
            exp_y = main_w["y"] + COLLAPSED_BAR_H
            exp_bottom = main_w["y"] + main_w["h"] - 8
            exp_h = exp_bottom - exp_y
            assert abs(card_x - exp_x) <= 1, (card_x, exp_x)
            assert abs(card_y - exp_y) <= 1, (card_y, exp_y)
            assert abs(card_bottom - exp_bottom) <= 1, (card_bottom, exp_bottom)
            assert abs(card_h - exp_h) <= 1, (card_h, exp_h)

            main_png = os.path.join(tmp_root, "main.png")
            ov_png = os.path.join(tmp_root, "ov.png")
            full_png = os.path.join(tmp_root, "full.png")
            tl_png = os.path.join(tmp_root, "tl.png")
            bl_png = os.path.join(tmp_root, "bl.png")
            common.screencapture_window(main_w["id"], main_png)
            common.screencapture_window(ov_w["id"], ov_png)
            common.run_swift_tool(
                "composite",
                main_png,
                ov_png,
                str(ov_w["x"] - main_w["x"]),
                str(ov_w["y"] - main_w["y"]),
                full_png,
                tl_png,
                bl_png,
            )
            c_info = common.run_swift_tool("corners", full_png)
            assert isinstance(c_info, dict) and all(a <= 24 for a in c_info["outerCornerAlphas"]), c_info
        finally:
            c_ch.close()
            c_st.close()
    print("PASS [2/6] compact_overlay_geom")


def run_five_baseline_fixes(app_bin: str) -> None:
    with common.isolated_app(app_bin) as (_proc, port, _tmp, _env):
        chrome_t = common.wait_target(
            port, lambda t: t.get("url", "").startswith("chrome://ass-chrome/") and "overlay=1" not in t.get("url", "")
        )
        chrome = common.SimpleCDP(chrome_t["webSocketDebuggerUrl"])
        try:
            time.sleep(0.9)
            # 1 & 3: Settings General top stroke + Open Theme modal
            chrome.eval("chrome.send('ass.chrome.openPage', [{page: 'settings'}]); true")
            settings_t = common.wait_target(port, lambda t: "chrome://ass-settings/" in t.get("url", ""))
            settings = common.SimpleCDP(settings_t["webSocketDebuggerUrl"])
            time.sleep(0.5)
            gen = settings.eval("""(() => {
              const nav = document.querySelector('.sh-nav');
              const btn = document.querySelector('.sh-tab[data-pane="general"]');
              return {
                padTop: parseFloat(getComputedStyle(nav).paddingTop),
                gapFromNavTop: btn.getBoundingClientRect().top - nav.getBoundingClientRect().top,
              };
            })()""")
            assert gen["padTop"] >= 7.0 and gen["gapFromNavTop"] >= 6.5, gen

            def non_chrome_tabs():
                return [
                    t for t in common.list_targets(port)
                    if t.get("type") == "page"
                    and "modal=1" not in t.get("url", "")
                    and "chrome://ass-chrome/" not in t.get("url", "")
                    and "chrome://ass-library/" not in t.get("url", "")
                ]

            tabs_before = len(non_chrome_tabs())
            settings.eval("""(() => {
              const link = document.querySelector('a[data-open-page="theme"]');
              if (!link) throw new Error('missing Open Theme link');
              setTimeout(() => link.click(), 30);
              return true;
            })()""")
            settings.close()
            theme_t = common.wait_target(port, lambda t: "chrome://ass-theme/?modal=1" in t.get("url", ""))
            time.sleep(0.45)
            tabs_after = len(non_chrome_tabs())
            theme_tabs = [
                t for t in common.list_targets(port)
                if "chrome://ass-theme/" in t.get("url", "") and "modal=1" not in t.get("url", "")
            ]
            assert len(theme_tabs) == 0 and tabs_after == tabs_before

            theme = common.SimpleCDP(theme_t["webSocketDebuggerUrl"])
            theme.eval("""window.assTheme.sendWithPromise('ass.setTheme', {
              colors: { ink: '#dcfce7', ground: '#052e16' },
              pattern: 'honeycomb', shape: 'round', density: 12, radius: 10
            })""")
            theme.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 20); true")
            theme.close()
            time.sleep(0.4)

            # 2: Library 2x2 History filter
            chrome.eval("chrome.send('ass.chrome.openPage', [{page: 'library', query: 'tab=history'}]); true")
            lib_t = common.wait_target(port, lambda t: "chrome://ass-library/" in t.get("url", ""))
            lib = common.SimpleCDP(lib_t["webSocketDebuggerUrl"])
            time.sleep(0.55)
            hist = lib.eval("""(async () => {
              const toggle = document.getElementById('history-tools-open');
              if (toggle && toggle.getAttribute('aria-expanded') !== 'true') toggle.click();
              await new Promise(r => setTimeout(r, 260));
              const views = document.getElementById('history-views');
              const btns = [...views.querySelectorAll('button')];
              const clearBtn = document.getElementById('history-clear-open');
              const vr = views.getBoundingClientRect();
              const cr = clearBtn.getBoundingClientRect();
              const rows = [...new Set(btns.map(b => Math.round(b.getBoundingClientRect().top)))];
              const widths = btns.map(b => Math.round(b.getBoundingClientRect().width));
              return {
                display: getComputedStyle(views).display,
                btnCount: btns.length,
                rowCount: rows.length,
                widths,
                clearWidthRatio: cr.width / vr.width,
              };
            })()""")
            assert hist["display"] == "grid" and hist["btnCount"] == 4 and hist["rowCount"] == 2, hist
            assert max(hist["widths"]) - min(hist["widths"]) <= 2 and hist["clearWidthRatio"] >= 0.95, hist
            lib.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 20); true")
            lib.close()
            time.sleep(0.4)

            # 4: Private window isolation + custom Private theme + reset
            chrome.eval("chrome.send('ass.chrome.runCommand', [{command: 'new_private_window'}]); true")
            priv_t = common.wait_target(
                port,
                lambda t: t.get("url", "").startswith("chrome://ass-chrome/")
                and "overlay=1" not in t.get("url", "")
                and t.get("id") != chrome_t["id"],
            )
            priv = common.SimpleCDP(priv_t["webSocketDebuggerUrl"])
            time.sleep(0.75)
            priv_def = priv.eval("""(() => {
              const rs = getComputedStyle(document.documentElement);
              return {
                isPrivate: document.body.dataset.private,
                ink: rs.getPropertyValue('--ink').trim().toLowerCase(),
                ground: rs.getPropertyValue('--ground').trim().toLowerCase(),
              };
            })()""")
            assert priv_def == {"isPrivate": "true", "ink": "#ffffff", "ground": "#09090b"}, priv_def

            priv.eval("chrome.send('ass.chrome.openPage', [{page: 'theme'}]); true")
            pt_t = common.wait_target(port, lambda t: "chrome://ass-theme/?modal=1" in t.get("url", ""))
            pt = common.SimpleCDP(pt_t["webSocketDebuggerUrl"])
            time.sleep(0.55)
            assert pt.eval("document.getElementById('theme-scope-label')?.textContent?.trim()") == "Applying to Private windows"
            pt.eval("""window.assTheme.sendWithPromise('ass.setTheme', {
              colors: { ink: '#e8f1ff', ground: '#0b192c' },
              pattern: 'honeycomb', shape: 'round', density: 12, radius: 10
            })""")
            time.sleep(0.4)
            assert priv.eval("getComputedStyle(document.documentElement).getPropertyValue('--ground').trim().toLowerCase()") == "#0b192c"
            assert chrome.eval("getComputedStyle(document.documentElement).getPropertyValue('--ground').trim().toLowerCase()") == "#052e16"
            pt.eval("window.assTheme.sendWithPromise('ass.resetTheme')")
            time.sleep(0.4)
            assert priv.eval("getComputedStyle(document.documentElement).getPropertyValue('--ground').trim().toLowerCase()") == "#09090b"
            pt.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 20); true")
            pt.close()
            priv.close()

            # 5: Compact Hover hbar centering + unclipped ?overlay=1 at 194px
            chrome.eval("chrome.send('ass.chrome.runCommand', [{command: 'toggle_compact'}]); true")
            time.sleep(0.8)
            hbar_m = chrome.eval("""(() => {
              const hbar = document.querySelector('.hbar');
              const addr = document.querySelector('.hbar .top-addr');
              const toggle = document.querySelector('.hbar [data-toggle-sidebar]');
              const hr = hbar.getBoundingClientRect();
              const ar = addr.getBoundingClientRect();
              return {
                mode: document.body.dataset.mode,
                compactHover: document.body.dataset.compactHover,
                toggleDisplay: getComputedStyle(toggle).display,
                centerDiffPx: Math.abs((ar.left + ar.width / 2) - (hr.left + hr.width / 2)),
              };
            })()""")
            assert hbar_m["mode"] == "collapsed" and hbar_m["compactHover"] == "true"
            assert hbar_m["toggleDisplay"] == "none" and hbar_m["centerDiffPx"] <= 2.5, hbar_m

            ov_t = common.wait_target(port, lambda t: "chrome://ass-chrome/?overlay=1" in t.get("url", ""))
            ov = common.SimpleCDP(ov_t["webSocketDebuggerUrl"])
            ov.send(
                "Emulation.setDeviceMetricsOverride",
                {"width": 194, "height": 720, "deviceScaleFactor": 2, "mobile": False},
            )
            time.sleep(0.5)
            ov_m = ov.eval("""(() => {
              const sb = document.querySelector('.sidebar');
              const sbr = sb.getBoundingClientRect();
              const addBtn = document.querySelector('.space-add-btn');
              const ar = addBtn ? addBtn.getBoundingClientRect() : null;
              return {
                compactOverlay: document.body.dataset.compactOverlay,
                minWidth: getComputedStyle(sb).minWidth,
                overflowPx: sb.scrollWidth - sb.clientWidth,
                stripClipped: ar ? (ar.right > sbr.right + 1) : false,
              };
            })()""")
            assert ov_m["compactOverlay"] == "true" and ov_m["minWidth"] == "0px"
            assert ov_m["overflowPx"] <= 1 and not ov_m["stripClipped"], ov_m
            ov.close()
        finally:
            chrome.close()
    print("PASS [3/6] five_baseline_fixes")


def run_real_glass_window(app_bin: str) -> None:
    with common.isolated_app(
        app_bin, extra_args=["--window-size=1100,760", "--window-position=120,80"]
    ) as (proc, port, tmp_root, _env):
        ch_t = common.wait_target(
            port, lambda t: t.get("url", "").startswith("chrome://ass-chrome/") and "overlay=1" not in t.get("url", "")
        )
        chrome = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        try:
            time.sleep(1.0)
            main_w = max([w for w in common.list_pid_windows(proc.pid) if w["onscreen"]], key=lambda w: w["w"] * w["h"])
            for label, colors in (
                ("light", {"ink": "#000000", "ground": "#ffffff"}),
                ("dark", {"ink": "#dcfce7", "ground": "#052e16"}),
            ):
                chrome.eval("chrome.send('ass.chrome.openPage', [{page: 'theme'}]); true")
                th_t = common.wait_target(port, lambda t: "chrome://ass-theme/?modal=1" in t.get("url", ""))
                th = common.SimpleCDP(th_t["webSocketDebuggerUrl"])
                time.sleep(0.45)
                th.eval(
                    f"window.assTheme.sendWithPromise('ass.setTheme', {{colors: {json.dumps(colors)}, "
                    f"pattern: 'honeycomb', shape: 'round', density: 12, radius: 10}})"
                )
                th.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 20); true")
                th.close()
                time.sleep(0.5)

                for kind, ay in (("site", 90), ("ram", 600)):
                    chrome.eval(
                        f"chrome.send('ass.chrome.openPopover', [{{kind: '{kind}', param: '', anchorX: 240, anchorY: {ay}}}]); true"
                    )
                    time.sleep(0.65)
                    cands = [
                        w for w in common.list_pid_windows(proc.pid)
                        if w["id"] != main_w["id"] and w["onscreen"] and 220 <= w["w"] <= 500 and 200 <= w["h"] <= 640
                    ]
                    assert cands, f"Glass popover window missing ({label}/{kind})"
                    pw = cands[0]
                    out_png = os.path.join(tmp_root, f"glass-{label}-{kind}.png")
                    common.screencapture_window(pw["id"], out_png)
                    ox, oy = min(main_w["x"], pw["x"]), min(main_w["y"], pw["y"])
                    info = common.run_swift_tool(
                        "corners", out_png, str(pw["x"] - ox), str(pw["y"] - oy), str(pw["w"]), str(pw["h"])
                    )
                    assert isinstance(info, dict)
                    assert all(a <= 4 for a in info["outerCornerAlphas"]), info
                    assert info["maxCornerStep"] <= 14 and info["maxEdgeStep"] <= 14, (label, kind, info)
        finally:
            chrome.close()
    print("PASS [4/6] real_glass_window")


def run_zen_parity(app_bin: str) -> None:
    colors = {"alpha": "#2563eb", "beta": "#16a34a", "gamma": "#ea580c", "delta": "#9333ea", "epsilon": "#dc2626"}

    def fav_for(name: str) -> str:
        c = colors.get(name, "#2563eb")
        svg = (
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">'
            f'<rect width="16" height="16" rx="3" fill="{c}"/>'
            f'<text x="8" y="12" text-anchor="middle" font-size="10" font-family="sans-serif" fill="#fff">{name[0].upper()}</text>'
            f"</svg>"
        ).encode()
        return "data:image/svg+xml;base64," + base64.b64encode(svg).decode()

    class PageHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            name = self.path.strip("/") or "alpha"
            body = (
                f"<!doctype html><html><head><title>Tab {name.upper()}</title>"
                f"<link rel='icon' href='{fav_for(name)}'></head><body><h1>{name}</h1></body></html>"
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class ThreadedTCP(socketserver.ThreadingMixIn, socketserver.TCPServer):
        allow_reuse_address = True
        daemon_threads = True

    web_port = common.pick_port()
    srv = ThreadedTCP(("127.0.0.1", web_port), PageHandler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        with common.isolated_app(
            app_bin,
            extra_args=[
                "--disable-background-networking",
                "--proxy-bypass-list=127.0.0.1",
                f"http://127.0.0.1:{web_port}/alpha",
            ],
        ) as (_proc, debug_port, _tmp, _env):
            chrome_t = common.wait_target(debug_port, lambda t: "chrome://ass-chrome" in t.get("url", ""))
            common.wait_target(debug_port, lambda t: "/alpha" in t.get("url", ""))
            c_cdp = common.SimpleCDP(chrome_t["webSocketDebuggerUrl"])
            try:
                c_cdp.eval(f"""(async () => {{
                  for (let i = 0; i < 40; i++) {{
                    if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                    await new Promise(r => setTimeout(r, 100));
                  }}
                  for (const slug of ['beta', 'gamma', 'delta', 'epsilon']) {{
                    chrome.send('ass.chrome.newTab', []);
                    await new Promise(r => setTimeout(r, 200));
                    chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/' + slug }}]);
                    await new Promise(r => setTimeout(r, 280));
                  }}
                  await new Promise(r => setTimeout(r, 500));
                  return true;
                }})()""")
                common.wait_target(debug_port, lambda t: "/epsilon" in t.get("url", ""))
                time.sleep(0.5)

                s1 = c_cdp.eval("""(async () => {
                  const pane = document.querySelector('.space-pane[data-space-id="personal"]');
                  const scroll = pane.querySelector('.tabs-scroll');
                  const top0 = scroll.getBoundingClientRect().top;
                  const row = [...pane.querySelectorAll('.tab-row')].find(r => r.textContent.includes('ALPHA'));
                  const rr = row.getBoundingClientRect();
                  const sx = rr.left + rr.width * 0.5, sy = rr.top + rr.height * 0.5;
                  row.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, button: 0, pointerId: 10, clientX: sx, clientY: sy }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 10, clientX: sx, clientY: sy - 12 }));
                  await new Promise(r => setTimeout(r, 80));
                  const top1 = scroll.getBoundingClientRect().top;
                  const pinDrop = pane.querySelector('.pin-drop');
                  const dr = pinDrop.getBoundingClientRect();
                  const dx = dr.left + dr.width * 0.5, dy = dr.top + dr.height * 0.5;
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 10, clientX: dx, clientY: dy }));
                  await new Promise(r => setTimeout(r, 100));
                  return {
                    scrollShiftPx: Number(Math.abs(top1 - top0).toFixed(2)),
                    pinDropTarget: pinDrop.classList.contains('is-drop-target'),
                    ghostPinPreview: Boolean(document.querySelector('.drag-ghost.is-pin-preview:not([hidden])')),
                    dx, dy,
                  };
                })()""")
                s1_after = c_cdp.eval(f"""(async () => {{
                  document.dispatchEvent(new PointerEvent('pointerup', {{ bubbles: true, pointerId: 10, clientX: {s1['dx']}, clientY: {s1['dy']} }}));
                  await new Promise(r => setTimeout(r, 450));
                  const pane = document.querySelector('.space-pane[data-space-id="personal"]');
                  return {{ pinCount: pane.querySelectorAll('.pinned-grid .pin-tile').length }};
                }})()""")
                assert s1["scrollShiftPx"] == 0 and s1["pinDropTarget"] and s1["ghostPinPreview"] and s1_after["pinCount"] == 1

                s2 = c_cdp.eval("""(async () => {
                  const pane = document.querySelector('.space-pane[data-space-id="personal"]');
                  const row = [...pane.querySelectorAll('.tab-row')].find(r => r.textContent.includes('BETA'));
                  const rr = row.getBoundingClientRect();
                  const sx = rr.left + rr.width * 0.5, sy = rr.top + rr.height * 0.5;
                  row.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, button: 0, pointerId: 11, clientX: sx, clientY: sy }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 11, clientX: sx, clientY: sy - 12 }));
                  const grid = pane.querySelector('.pinned-grid');
                  const gr = grid.getBoundingClientRect();
                  const dx = gr.right - 20, dy = gr.top + gr.height * 0.5;
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 11, clientX: dx, clientY: dy }));
                  await new Promise(r => setTimeout(r, 120));
                  const ph = grid.querySelector('.pin-placeholder');
                  const existing = grid.querySelector('.pin-tile');
                  return {
                    hasPlaceholder: Boolean(ph),
                    phRowCols: ph?.dataset.rowCols || null,
                    existingRowCols: existing?.dataset.rowCols || null,
                    dx, dy,
                  };
                })()""")
                s2_after = c_cdp.eval(f"""(async () => {{
                  document.dispatchEvent(new PointerEvent('pointerup', {{ bubbles: true, pointerId: 11, clientX: {s2['dx']}, clientY: {s2['dy']} }}));
                  await new Promise(r => setTimeout(r, 450));
                  const st = await window.assTheme.sendWithPromise('ass.chrome.getState');
                  for (const slug of ['GAMMA', 'DELTA']) {{
                    const t = st.tabs.find(x => (x.title || '').includes(slug) && !x.pinned);
                    if (t) chrome.send('ass.chrome.setTabPinned', [{{ index: t.index, pinned: true }}]);
                    await new Promise(r => setTimeout(r, 250));
                  }}
                  await new Promise(r => setTimeout(r, 350));
                  const grid = document.querySelector('.space-pane[data-space-id="personal"] .pinned-grid');
                  const tiles = [...grid.querySelectorAll('.pin-tile')];
                  return {{
                    pinCount: tiles.length,
                    cols: grid.dataset.cols,
                    row2TopDiff: tiles.length >= 4 ? Math.round(tiles[3].getBoundingClientRect().top - tiles[0].getBoundingClientRect().top) : 0,
                  }};
                }})()""")
                assert s2["hasPlaceholder"] and s2["phRowCols"] == "2" and s2["existingRowCols"] == "2"
                assert s2_after["pinCount"] == 4 and s2_after["cols"] == "3" and s2_after["row2TopDiff"] >= 45

                rc = {}
                for key, w in (("r3", 220), ("r4", 310), ("r5", 390)):
                    c_cdp.send("Emulation.setDeviceMetricsOverride", {"width": w, "height": 800, "deviceScaleFactor": 2, "mobile": False})
                    c_cdp.send("Page.captureScreenshot", {"format": "png", "fromSurface": True})
                    time.sleep(0.08)
                    rc[key] = c_cdp.eval("document.querySelector('.space-pane[data-space-id=\"personal\"] .pinned-grid').dataset.cols")
                c_cdp.send("Emulation.clearDeviceMetricsOverride", {})
                time.sleep(0.25)
                assert rc == {"r3": "3", "r4": "4", "r5": "5"}, rc

                reord = c_cdp.eval("""(async () => {
                  const grid = document.querySelector('.space-pane[data-space-id="personal"] .pinned-grid');
                  const tiles = [...grid.querySelectorAll('.pin-tile')];
                  const before = tiles.map(t => t.title);
                  const r0 = tiles[0].getBoundingClientRect();
                  const r2 = tiles[2].getBoundingClientRect();
                  const sx = r0.left + r0.width * 0.5, sy = r0.top + r0.height * 0.5;
                  const tx = r2.left + r2.width * 0.55, ty = r2.top + r2.height * 0.5;
                  tiles[0].dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, button: 0, pointerId: 12, clientX: sx, clientY: sy }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 12, clientX: sx + 10, clientY: sy }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 12, clientX: tx, clientY: ty }));
                  await new Promise(r => setTimeout(r, 100));
                  document.dispatchEvent(new PointerEvent('pointerup', { bubbles: true, pointerId: 12, clientX: tx, clientY: ty }));
                  await new Promise(r => setTimeout(r, 450));
                  const after = [...grid.querySelectorAll('.pin-tile')].map(t => t.title);
                  return { before, after, pinCount: after.length };
                })()""")
                assert reord["pinCount"] == 4 and reord["after"][0] != reord["before"][0], reord

                unpin = c_cdp.eval("""(async () => {
                  const pane = document.querySelector('.space-pane[data-space-id="personal"]');
                  const tile = pane.querySelector('.pinned-grid .pin-tile');
                  const tr = tile.getBoundingClientRect();
                  const tabList = pane.querySelector('.tab-list');
                  const lr = tabList.getBoundingClientRect();
                  const sx = tr.left + tr.width * 0.5, sy = tr.top + tr.height * 0.5;
                  const tx = lr.left + lr.width * 0.5, ty = lr.top + 18;
                  tile.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, button: 0, pointerId: 13, clientX: sx, clientY: sy }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 13, clientX: sx, clientY: sy + 12 }));
                  document.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, pointerId: 13, clientX: tx, clientY: ty }));
                  await new Promise(r => setTimeout(r, 120));
                  return {
                    originCollapsed: tile.classList.contains('is-pin-collapsed'),
                    unpinTarget: tabList.classList.contains('is-unpin-target'),
                    ghostUnpinPreview: Boolean(document.querySelector('.drag-ghost.is-unpin-preview:not([hidden])')),
                    tx, ty,
                  };
                })()""")
                unpin_after = c_cdp.eval(f"""(async () => {{
                  document.dispatchEvent(new PointerEvent('pointerup', {{ bubbles: true, pointerId: 13, clientX: {unpin['tx']}, clientY: {unpin['ty']} }}));
                  await new Promise(r => setTimeout(r, 450));
                  return document.querySelectorAll('.space-pane[data-space-id="personal"] .pinned-grid .pin-tile').length;
                }})()""")
                assert unpin["originCollapsed"] and unpin["unpinTarget"] and unpin["ghostUnpinPreview"] and unpin_after == 3
            finally:
                c_cdp.close()
    finally:
        srv.shutdown()
    print("PASS [5/6] zen_parity")


def run_session_restore(app_bin: str) -> None:
    import shutil

    common.check_machine_health()

    class PageHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            slug = self.path.strip("/") or "alpha"
            body = (
                f"<!doctype html><html><head><title>Session {slug.upper()}</title></head>"
                f"<body><h1>{slug}</h1></body></html>"
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class ThreadedTCP(socketserver.ThreadingMixIn, socketserver.TCPServer):
        allow_reuse_address = True
        daemon_threads = True

    web_port = common.pick_port()
    srv = ThreadedTCP(("127.0.0.1", web_port), PageHandler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    tmp_root = tempfile.mkdtemp(prefix="ass-restore-e2e-")
    profile_dir = os.path.join(tmp_root, "profile")
    home_dir = os.path.join(tmp_root, "home")
    chromium_tmp = os.path.join(tmp_root, "ctmp")
    os.makedirs(os.path.join(profile_dir, "Default"), mode=0o700, exist_ok=True)
    os.makedirs(home_dir, mode=0o700, exist_ok=True)
    os.makedirs(chromium_tmp, mode=0o700, exist_ok=True)

    active_procs: list[subprocess.Popen] = []

    def launch() -> tuple[subprocess.Popen, int]:
        common.check_machine_health()
        port = common.pick_port()
        env = os.environ.copy()
        env["ASS_TEST_WINDOW"] = "invisible"
        env["ASS_PROFILE_DIR"] = profile_dir
        env["CFFIXED_USER_HOME"] = home_dir
        env["HOME"] = home_dir
        env["MAC_CHROMIUM_TMPDIR"] = chromium_tmp
        env["NO_PROXY"] = "127.0.0.1"
        cmd = [
            app_bin,
            f"--user-data-dir={profile_dir}",
            "--use-mock-keychain",
            "--no-first-run",
            "--no-default-browser-check",
            f"--remote-debugging-port={port}",
            "--disable-background-networking",
            "--proxy-bypass-list=127.0.0.1",
        ]
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        active_procs.append(proc)
        return proc, port

    def read_state(port: int) -> dict:
        ch_t = common.wait_target(port, lambda t: "chrome://ass-chrome" in t.get("url", ""))
        cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        try:
            return cdp.eval("""(async () => {
              for (let i = 0; i < 60; i++) {
                if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                await new Promise(r => setTimeout(r, 100));
              }
              return await window.assTheme.sendWithPromise('ass.chrome.getState');
            })()""")
        finally:
            cdp.close()

    def wait_state(port: int, pred, label: str, timeout: float = 18.0) -> dict:
        deadline = time.time() + timeout
        last = {}
        while time.time() < deadline:
            try:
                last = read_state(port)
                if pred(last):
                    return last
            except Exception:
                pass
            time.sleep(0.25)
        raise AssertionError(f"session_restore timeout waiting for {label}; last={last}")

    def non_blank_tabs(st: dict) -> list[dict]:
        return [t for t in st.get("tabs", []) if f"127.0.0.1:{web_port}/" in (t.get("url") or "")]

    def assert_three_tabs_restored(st: dict, stage: str) -> None:
        tabs = non_blank_tabs(st)
        by_slug = {t["url"].rstrip("/").split("/")[-1]: t for t in tabs}
        assert len(tabs) == 3, f"{stage}: expected 3 restored tabs, got {tabs}"
        assert set(by_slug.keys()) == {"alpha", "beta", "gamma"}, f"{stage}: missing urls in {tabs}"
        assert by_slug["alpha"]["spaceId"] == "personal", f"{stage}: alpha space mismatch: {by_slug['alpha']}"
        assert by_slug["beta"]["spaceId"] == "work", f"{stage}: beta space mismatch: {by_slug['beta']}"
        assert by_slug["gamma"]["spaceId"] == "work", f"{stage}: gamma space mismatch: {by_slug['gamma']}"
        assert st.get("activeSpaceId") == "work", f"{stage}: activeSpaceId={st.get('activeSpaceId')}"
        assert by_slug["gamma"].get("active") is True, f"{stage}: gamma not active: {by_slug['gamma']}"

    try:
        # 1. Multi-Space clean quit: 3 loopback tabs across Personal + Work.
        p1, port1 = launch()
        ch_t1 = common.wait_target(port1, lambda t: "chrome://ass-chrome" in t.get("url", ""))
        cdp1 = common.SimpleCDP(ch_t1["webSocketDebuggerUrl"])
        try:
            cdp1.eval(f"""(async () => {{
              for (let i = 0; i < 60; i++) {{
                if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                await new Promise(r => setTimeout(r, 100));
              }}
              chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/alpha' }}]);
              await new Promise(r => setTimeout(r, 350));
              chrome.send('ass.chrome.selectSpace', [{{ id: 'work' }}]);
              await new Promise(r => setTimeout(r, 300));
              chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/beta' }}]);
              await new Promise(r => setTimeout(r, 350));
              chrome.send('ass.chrome.newTab', []);
              await new Promise(r => setTimeout(r, 250));
              chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/gamma' }}]);
              await new Promise(r => setTimeout(r, 400));
              const st = await window.assTheme.sendWithPromise('ass.chrome.getState');
              const g = (st.tabs || []).find(t => (t.url || '').includes('/gamma'));
              if (g) chrome.send('ass.chrome.activateTab', [{{ index: g.index }}]);
              await new Promise(r => setTimeout(r, 200));
              return true;
            }})()""")
        finally:
            cdp1.close()

        common.wait_target(port1, lambda t: "/alpha" in (t.get("url") or ""))
        common.wait_target(port1, lambda t: "/beta" in (t.get("url") or ""))
        common.wait_target(port1, lambda t: "/gamma" in (t.get("url") or ""))
        st1 = wait_state(port1, lambda s: len(non_blank_tabs(s)) == 3 and s.get("activeSpaceId") == "work", "setup 3 tabs")
        assert_three_tabs_restored(st1, "launch1_before_quit")
        common.quit_pid(p1)
        assert p1.returncode == 0, f"launch1 crashed on clean quit: rc={p1.returncode}"

        snap_path = os.path.join(profile_dir, "Default", "AssSessionSnapshot.json")
        assert os.path.isfile(snap_path), "AssSessionSnapshot.json missing after quit"
        with open(snap_path, encoding="utf-8") as f:
            snap_disk = json.load(f)
        assert snap_disk.get("active_space_id") == "work", snap_disk
        assert len(snap_disk.get("tabs", [])) == 3, snap_disk

        # 2. Relaunch verifies clean multi-Space restore; then SIGKILL #1.
        p2, port2 = launch()
        st2 = wait_state(port2, lambda s: len(non_blank_tabs(s)) == 3, "clean quit restore")
        assert_three_tabs_restored(st2, "launch2_clean_restore")
        assert st2.get("restorePrompt") is None, st2
        p2.kill()
        p2.wait(timeout=5)

        # 3. Relaunch recovers from single crash automatically; then SIGKILL #2 (<10s).
        p3, port3 = launch()
        st3 = wait_state(port3, lambda s: len(non_blank_tabs(s)) == 3, "crash #1 auto-recovery")
        assert_three_tabs_restored(st3, "launch3_crash1_recover")
        assert st3.get("restorePrompt") is None, st3
        p3.kill()
        p3.wait(timeout=5)

        # 4. Second crash in 10s pauses auto-restore and shows [Restore Previous Tabs].
        p4, port4 = launch()
        st4 = wait_state(port4, lambda s: bool(s.get("restorePrompt")), "crash-loop restorePrompt")
        assert len(non_blank_tabs(st4)) == 0, f"Crash loop must not auto-restore: {st4}"
        assert st4["restorePrompt"].get("tabCount") == 3, st4["restorePrompt"]
        assert st4["restorePrompt"].get("spaceCount") == 2, st4["restorePrompt"]

        ch_t4 = common.wait_target(port4, lambda t: "chrome://ass-chrome" in t.get("url", ""))
        cdp4 = common.SimpleCDP(ch_t4["webSocketDebuggerUrl"])
        try:
            toast_ui = cdp4.eval("""(async () => {
              const el = document.querySelector('.chrome-restore-toast');
              const btn = document.querySelector('[data-restore-previous]');
              for (let i = 0; i < 30; i++) {
                if (el && el.classList.contains('show') && parseFloat(getComputedStyle(el).opacity) > 0.85) break;
                await new Promise(r => setTimeout(r, 80));
              }
              return {
                shown: Boolean(el && el.classList.contains('show')),
                btnText: btn ? btn.textContent.trim() : '',
                opacity: el ? parseFloat(getComputedStyle(el).opacity) : 0,
              };
            })()""")
            assert toast_ui["shown"] and toast_ui["btnText"] == "Restore Previous Tabs" and toast_ui["opacity"] > 0.85, toast_ui

            cdp4.eval("document.querySelector('[data-restore-previous]').click(); true;")
        finally:
            cdp4.close()

        st4_restored = wait_state(
            port4,
            lambda s: len(non_blank_tabs(s)) == 3 and s.get("restorePrompt") is None,
            "manual Restore Previous Tabs click",
        )
        assert_three_tabs_restored(st4_restored, "launch4_manual_restore")

        # 5. Red-X / close last window before AppKit Quit -> relaunch survives.
        ch_t4b = common.wait_target(port4, lambda t: "chrome://ass-chrome" in t.get("url", ""))
        cdp4b = common.SimpleCDP(ch_t4b["webSocketDebuggerUrl"])
        try:
            cdp4b.eval("chrome.send('ass.chrome.runCommand', [{ command: 'close_window' }]); true;")
        finally:
            cdp4b.close()

        close_deadline = time.time() + 10.0
        while time.time() < close_deadline:
            if p4.poll() is not None:
                break
            try:
                targets = common.list_targets(port4)
                if not any("chrome://ass-chrome" in (t.get("url") or "") for t in targets):
                    break
            except Exception:
                break
            time.sleep(0.15)
        time.sleep(0.8)
        if p4.poll() is None:
            common.quit_pid(p4)
        assert p4.returncode == 0, f"launch4 crashed on red-x/quit: rc={p4.returncode}"

        p5, port5 = launch()
        st5 = wait_state(port5, lambda s: len(non_blank_tabs(s)) == 3, "red-x before quit restore")
        assert_three_tabs_restored(st5, "launch5_redx_restore")
        common.quit_pid(p5)
        assert p5.returncode == 0, f"launch5 crashed on clean quit: rc={p5.returncode}"
    finally:
        for pr in active_procs:
            common.quit_pid(pr)
        srv.shutdown()
        shutil.rmtree(tmp_root, ignore_errors=True)
    print("PASS [6/7] session_restore (clean + SIGKILL + crash-loop toast + red-x)")


def run_agent_e2e(bundle: str) -> None:
    common.check_machine_health()
    script = os.path.join(common.REPO_ROOT, "scripts", "verify-agent-e2e.py")
    subprocess.check_call([sys.executable, "-I", "-B", script, bundle])
    print("PASS [7/7] agent_e2e (7/7)")


def main() -> int:
    parser = argparse.ArgumentParser(description="Interactive baseline lock checks")
    parser.add_argument("--app", default=None, help="Path to signed ass.app bundle")
    parser.add_argument(
        "--only",
        choices=("compact_blend_sync", "compact_overlay_geom", "five_baseline_fixes", "real_glass_window", "zen_parity", "session_restore", "agent_e2e"),
        default=None,
    )
    args = parser.parse_args()

    bundle, app_bin, _ = common.resolve_app_bundle(args.app)
    suites = {
        "compact_blend_sync": lambda: run_compact_blend_sync(app_bin),
        "compact_overlay_geom": lambda: run_compact_overlay_geom(app_bin),
        "five_baseline_fixes": lambda: run_five_baseline_fixes(app_bin),
        "real_glass_window": lambda: run_real_glass_window(app_bin),
        "zen_parity": lambda: run_zen_parity(app_bin),
        "session_restore": lambda: run_session_restore(app_bin),
        "agent_e2e": lambda: run_agent_e2e(bundle),
    }

    if args.only:
        suites[args.only]()
    else:
        for fn in suites.values():
            fn()
    print("check_interactions: ALL 7 INTERACTIVE SUITES PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
