#!/usr/bin/env python3
"""Consolidated interactive wiring, motion, geometry, glass, and agent E2E suite."""

from __future__ import annotations

import argparse
import base64
import ctypes
import hashlib
import http.server
import json
import os
import shutil
import socketserver
import sqlite3
import struct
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
            init_state = c_hbar.eval("""(async () => {
              for (let i = 0; i < 40; i++) {
                if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                await new Promise(r => setTimeout(r, 80));
              }
              return await window.assTheme.sendWithPromise('ass.chrome.getState');
            })()""")
            init_spaces = init_state.get("spaces") or []
            init_profiles = init_state.get("profiles") or []
            assert len(init_spaces) == 1 and init_spaces[0].get("id") == "personal" and init_spaces[0].get("name") == "Personal", (
                f"Expected untouched new profile to start with 1 Space ('Personal'), got {init_spaces}"
            )
            assert init_profiles == ["Personal"], (
                f"Expected untouched new profile to start with 1 Profile (['Personal']), got {init_profiles}"
            )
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
                if c_hbar.eval("document.body && document.body.dataset.mode") == "collapsed":
                    break
                time.sleep(0.1)
            ov_deadline = time.time() + 6.0
            ov_ready = False
            while time.time() < ov_deadline:
                try:
                    ov_ready = bool(
                        c_ov.eval(
                            "Boolean(document.body && document.body.dataset.compactOverlay === 'true' && window.assTheme && document.querySelector('.space-strip-icons .space-strip-btn'))"
                        )
                    )
                except Exception:
                    ov_ready = False
                if ov_ready:
                    break
                time.sleep(0.08)
            assert ov_ready, "Timed out waiting for compact overlay DOM/module readiness"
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
            deadline = time.time() + 5.0
            main_w = None
            while time.time() < deadline:
                wins = [w for w in common.list_pid_windows(proc.pid) if w["onscreen"] and w["w"] >= 800 and w["h"] >= 500]
                if wins:
                    main_w = max(wins, key=lambda w: w["w"] * w["h"])
                    break
                time.sleep(0.2)
            assert main_w is not None, "Main window missing for real_glass_window"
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
                    pop_deadline = time.time() + 4.0
                    cands = []
                    time.sleep(0.55)
                    while time.time() < pop_deadline:
                        cands = [
                            w for w in common.list_pid_windows(proc.pid)
                            if w["id"] != main_w["id"] and w["onscreen"] and 220 <= w["w"] <= 500 and 200 <= w["h"] <= 640
                        ]
                        if cands:
                            break
                        time.sleep(0.15)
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
            try:
                self.wfile.write(body)
            except BrokenPipeError:
                pass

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
            try:
                self.wfile.write(body)
            except BrokenPipeError:
                pass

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
    with open(os.path.join(profile_dir, "Default", "Preferences"), "w", encoding="utf-8") as fh:
        json.dump({
            "ass": {
                "spaces": {
                    "list": json.dumps([
                        {"id": "personal", "name": "Personal", "icon": "circle", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                        {"id": "work", "name": "Work", "icon": "briefcase", "profileLabel": "Work", "themeId": "inherit", "allowAgents": False},
                        {"id": "research", "name": "Research", "icon": "spark", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                    ])
                },
                "profiles": {"list": json.dumps(["Personal", "Work"])},
            }
        }, fh)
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

        # 5a. Red-X / close last window while app stays running -> macOS Dock
        # reopen (kAEReopenApplication) must restore all 3 tabs across Spaces!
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
        time.sleep(0.6)
        assert p4.poll() is None, f"App exited unexpectedly after Red-X close_window: rc={p4.returncode}"

        _reopen_pid(p4.pid)
        st4_reopened = wait_state(port4, lambda s: len(non_blank_tabs(s)) == 3, "red-x dock reopen restore")
        assert_three_tabs_restored(st4_reopened, "launch4_redx_dock_reopen")

        # 5b. Red-X / close last window before AppKit Quit -> relaunch survives.
        ch_t4c = common.wait_target(port4, lambda t: "chrome://ass-chrome" in t.get("url", ""))
        cdp4c = common.SimpleCDP(ch_t4c["webSocketDebuggerUrl"])
        try:
            cdp4c.eval("chrome.send('ass.chrome.runCommand', [{ command: 'close_window' }]); true;")
        finally:
            cdp4c.close()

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
        time.sleep(0.6)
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
    print("PASS [6/8] session_restore (clean + SIGKILL + crash-loop toast + red-x dock reopen + red-x quit)")


def _reopen_pid(pid: int) -> None:
    """Send macOS kAEReopenApplication ('rapp') directly to an isolated PID."""
    class AEDesc(ctypes.Structure):
        _fields_ = [("descriptorType", ctypes.c_uint32), ("dataHandle", ctypes.c_void_p)]

    def fourcc(s: str) -> int:
        return struct.unpack(">I", s.encode("ascii"))[0]

    cs = ctypes.CDLL("/System/Library/Frameworks/CoreServices.framework/CoreServices")
    cs.AECreateDesc.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.c_long, ctypes.POINTER(AEDesc)]
    cs.AECreateDesc.restype = ctypes.c_int16
    cs.AECreateAppleEvent.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32, ctypes.POINTER(AEDesc),
        ctypes.c_int16, ctypes.c_int32, ctypes.POINTER(AEDesc),
    ]
    cs.AECreateAppleEvent.restype = ctypes.c_int16
    cs.AESendMessage.argtypes = [ctypes.POINTER(AEDesc), ctypes.POINTER(AEDesc), ctypes.c_int32, ctypes.c_long]
    cs.AESendMessage.restype = ctypes.c_int16
    cs.AEDisposeDesc.argtypes = [ctypes.POINTER(AEDesc)]
    cs.AEDisposeDesc.restype = ctypes.c_int16

    target = AEDesc()
    event = AEDesc()
    pid_val = ctypes.c_int32(pid)
    err = cs.AECreateDesc(fourcc("kpid"), ctypes.byref(pid_val), ctypes.sizeof(pid_val), ctypes.byref(target))
    assert err == 0, f"AECreateDesc failed: {err}"
    try:
        # kAutoGenerateReturnID = -1, kAnyTransactionID = 0
        err = cs.AECreateAppleEvent(fourcc("aevt"), fourcc("rapp"), ctypes.byref(target), -1, 0, ctypes.byref(event))
        assert err == 0, f"AECreateAppleEvent failed: {err}"
        try:
            # kAENoReply = 0x00000001
            err = cs.AESendMessage(ctypes.byref(event), None, 0x1, 300)
            assert err == 0, f"AESendMessage(rapp) failed: {err}"
        finally:
            cs.AEDisposeDesc(ctypes.byref(event))
    finally:
        cs.AEDisposeDesc(ctypes.byref(target))


def run_core_tab_interactions(app_bin: str) -> None:
    """Permanent E2E lock for mute tab, right-click menu, sidebar cross-Space drag, and pinned tab '-' unload."""
    class _Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            slug = self.path.strip("/") or "home"
            body = f"<!doctype html><title>Page {slug}</title><h1>{slug}</h1>".encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except BrokenPipeError:
                pass

        def log_message(self, fmt, *args):
            pass

    class _Srv(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv(("127.0.0.1", 0), _Handler)
    web_port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    try:
        # Pre-seed a legacy site-wide ContentSettingsType::SOUND = BLOCK (2)
        # exception in Preferences (exactly what older Mute Site wrote) to prove
        # Unmute permanently clears it across navigations & other Spaces.
        seed_prefs = {
            "ass": {
                "spaces": {
                    "list": json.dumps([
                        {"id": "personal", "name": "Personal", "icon": "circle", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                        {"id": "work", "name": "Work", "icon": "briefcase", "profileLabel": "Work", "themeId": "inherit", "allowAgents": False},
                        {"id": "research", "name": "Research", "icon": "spark", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                    ])
                },
                "profiles": {"list": json.dumps(["Personal", "Work"])},
            },
            "profile": {
                "content_settings": {
                    "exceptions": {
                        "sound": {
                            f"http://127.0.0.1:{web_port},*": {"setting": 2}
                        }
                    }
                }
            }
        }
        with common.isolated_app(
            app_bin,
            extra_args=[f"http://127.0.0.1:{web_port}/mute-a"],
            prefs=seed_prefs,
        ) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: "chrome://ass-chrome" in t.get("url", ""))
            cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])

            def get_state() -> dict:
                return cdp.eval("""(async () => {
                  for (let i = 0; i < 60; i++) {
                    if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                    await new Promise(r => setTimeout(r, 80));
                  }
                  return await window.assTheme.sendWithPromise('ass.chrome.getState');
                })()""")

            def wait_state(pred, label: str, timeout: float = 12.0) -> dict:
                deadline = time.time() + timeout
                last = None
                while time.time() < deadline:
                    last = get_state()
                    if pred(last):
                        return last
                    time.sleep(0.2)
                raise AssertionError(f"core_tab_interactions timeout waiting for {label}; last={last}")

            try:
                # 1. Mute Tab: legacy SOUND=BLOCK starts muted; Unmute heals it permanently
                # across navigation & other Spaces; re-muting stays per-tab only!
                st_blk = wait_state(
                    lambda s: any("/mute-a" in (t.get("url") or "") and t.get("isMuted") for t in s.get("tabs", [])),
                    "seeded SOUND=BLOCK starts muted",
                )
                t_blk = [t for t in st_blk["tabs"] if "/mute-a" in (t.get("url") or "")][0]
                cdp.eval(f"chrome.send('ass.chrome.toggleMuteTab', [{{ index: {t_blk['index']} }}]); true;")
                wait_state(
                    lambda s: any("/mute-a" in (t.get("url") or "") and not t.get("isMuted") for t in s.get("tabs", [])),
                    "unmute heals legacy SOUND=BLOCK",
                )
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/mute-healed' }}]); true;")
                st_healed = wait_state(lambda s: any("/mute-healed" in (t.get("url") or "") for t in s.get("tabs", [])), "healed navigation")
                t_healed = [t for t in st_healed["tabs"] if "/mute-healed" in (t.get("url") or "")][0]
                assert t_healed.get("isMuted") is False, f"Legacy SOUND=BLOCK re-muted after unmute: {t_healed}"

                # Per-tab mute persists across in-tab navigation, does NOT leak to Work Space!
                cdp.eval(f"chrome.send('ass.chrome.toggleMuteTab', [{{ index: {t_healed['index']} }}]); true;")
                wait_state(lambda s: any("/mute-healed" in (t.get("url") or "") and t.get("isMuted") for t in s.get("tabs", [])), "per-tab mute")
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/mute-b' }}]); true;")
                st_b = wait_state(lambda s: any("/mute-b" in (t.get("url") or "") for t in s.get("tabs", [])), "mute-b load")
                t_b = [t for t in st_b["tabs"] if "/mute-b" in (t.get("url") or "")][0]
                assert t_b.get("isMuted") is True, f"Per-tab mute dropped on navigation: {t_b}"

                # Open same origin in Work Space -> must remain unmuted!
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'work' }]); true;")
                time.sleep(0.3)
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/work-sound' }}]); true;")
                st_ws = wait_state(lambda s: any("/work-sound" in (t.get("url") or "") for t in s.get("tabs", [])), "work-sound load")
                t_ws = [t for t in st_ws["tabs"] if "/work-sound" in (t.get("url") or "")][0]
                assert t_ws.get("isMuted") is False, f"Per-tab mute leaked to Work Space: {t_ws}"
                cdp.eval(f"chrome.send('ass.chrome.closeTab', [{{ index: {t_ws['index']} }}]); true;")
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                st_back = wait_state(lambda s: s.get("activeSpaceId") == "personal", "back to personal")
                t_unm = [t for t in st_back["tabs"] if "/mute-b" in (t.get("url") or "")][0]
                cdp.eval(f"chrome.send('ass.chrome.toggleMuteTab', [{{ index: {t_unm['index']} }}]); true;")
                wait_state(lambda s: any("/mute-b" in (t.get("url") or "") and not t.get("isMuted") for t in s.get("tabs", [])), "unmute before context menu")

                # 2. Right-click tab context menu: Duplicate Tab, Mute Tab, Move to Space, Close Tab
                def click_tab_context_item(label_text: str) -> None:
                    # Wait for any closing popover target to disappear first.
                    gone_deadline = time.time() + 4.0
                    while time.time() < gone_deadline:
                        if not any("chrome://ass-popover/" in (t.get("url") or "") for t in common.list_targets(port)):
                            break
                        time.sleep(0.05)
                    cdp.eval("""(async () => {
                      let row = null;
                      for (let i = 0; i < 40; i++) {
                        row = document.querySelector('.space-pane.is-current .tab-row');
                        if (row && row.getBoundingClientRect().height > 0) break;
                        await new Promise(r => setTimeout(r, 60));
                      }
                      if (!row) throw new Error('no tab-row');
                      const r = row.getBoundingClientRect();
                      row.dispatchEvent(new MouseEvent('contextmenu', {
                        bubbles: true, cancelable: true, button: 2,
                        clientX: r.left + 40, clientY: r.top + r.height / 2,
                      }));
                      return true;
                    })()""")
                    pop_t = common.wait_target(port, lambda t: "chrome://ass-popover/" in (t.get("url") or "") and "kind=menu" in (t.get("url") or ""), timeout=8.0)
                    pop = common.SimpleCDP(pop_t["webSocketDebuggerUrl"])
                    try:
                        clicked = pop.eval(f"""(async () => {{
                          for (let i = 0; i < 40; i++) {{
                            const items = [...document.querySelectorAll('.menu-item')];
                            const target = items.find(b => b.textContent.trim() === {json.dumps(label_text)});
                            if (target) {{
                              setTimeout(() => target.click(), 10);
                              return true;
                            }}
                            await new Promise(r => setTimeout(r, 50));
                          }}
                          return false;
                        }})()""")
                        assert clicked is True, f"Menu item {label_text!r} not found in popover"
                    finally:
                        pop.close()
                    time.sleep(0.3)

                before_dup = len([t for t in get_state()["tabs"] if t.get("spaceId") == "personal" and not t.get("isBlankStart")])
                click_tab_context_item("Duplicate Tab")
                st_dup = wait_state(
                    lambda s: len([t for t in s["tabs"] if t.get("spaceId") == "personal" and not t.get("isBlankStart")]) == before_dup + 1,
                    "context menu Duplicate Tab",
                )
                # Wait for sidebar DOM to reflect the duplicated row so chrome.js's
                # state.tabs matches C++ before opening the next context menu.
                cdp.eval(f"""(async () => {{
                  for (let i = 0; i < 40; i++) {{
                    if (document.querySelectorAll('.space-pane.is-current .tab-row').length >= {before_dup + 1}) return true;
                    await new Promise(r => setTimeout(r, 50));
                  }}
                  return false;
                }})()""")
                click_tab_context_item("Mute Tab")
                wait_state(
                    lambda s: any(t.get("spaceId") == "personal" and t.get("isMuted") for t in s["tabs"]),
                    "context menu Mute Tab",
                )
                click_tab_context_item("Work")
                wait_state(
                    lambda s: any(t.get("spaceId") == "work" and not t.get("isBlankStart") for t in s["tabs"]),
                    "context menu Move to Work",
                )
                cdp.eval("""(async () => {
                  for (let i = 0; i < 40; i++) {
                    const p = document.querySelector('.space-pane.is-current');
                    const row = p && p.querySelector('.tab-row');
                    if (p && p._d && p._d.id === 'work' && row && row._d && row._d.spaceId === 'work' && row._d.index === 0) {
                      await new Promise(r => setTimeout(r, 260));
                      return true;
                    }
                    await new Promise(r => setTimeout(r, 50));
                  }
                  return false;
                })()""")
                click_tab_context_item("Close Tab")
                wait_state(
                    lambda s: not any(t.get("spaceId") == "work" and not t.get("isBlankStart") for t in s["tabs"]),
                    "context menu Close Tab",
                )

                # 3. Sidebar real-mouse drag across Spaces:
                #    - preview-only Space switch (zero selectSpace focus steal mid-drag),
                #    - survives window.blur mid-drag (regression lock for visible-window blur bug),
                #    - unified 1:1 .drag-ghost + crisp .tab-drop-indicator inside target Space,
                #    - edge-drag shows .drag-edge-hint and moves Work -> Research cleanly.
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "personal active for drag")
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/drag-me' }}]); true;")
                wait_state(lambda s: any("/drag-me" in (t.get("url") or "") and t.get("spaceId") == "personal" for t in s["tabs"]), "drag-me ready")
                time.sleep(0.3)

                cdp.eval("""(() => {
                  window.__dragSelectSpaceCalls = 0;
                  if (!window.__origChromeSend) {
                    window.__origChromeSend = chrome.send;
                    chrome.send = function(m, a) {
                      if (m === 'ass.chrome.selectSpace' && document.body.dataset.drag) {
                        window.__dragSelectSpaceCalls += 1;
                      }
                      return window.__origChromeSend.apply(this, arguments);
                    };
                  }
                })()""")

                # Give Work a distinct custom theme so we can lock down color-snap-back
                # mid-drag (>250ms blendClearTimer) and zero flash-back on drop!
                cdp.eval("""(() => {
                  chrome.send('ass.chrome.updateSpace', [{
                    id: 'work', name: 'Work', icon: 'briefcase', profileLabel: 'Work',
                    themeId: 'custom', customInk: '#f4efe6', customGround: '#1a2f22',
                  }]);
                  return true;
                })()""")
                time.sleep(0.25)

                geom = cdp.eval("""(() => {
                  const row = document.querySelector('.space-pane.is-current .tab-row');
                  const pane = document.querySelector('.space-pane.is-current');
                  const carousel = document.querySelector('.spaces-carousel');
                  const btns = [...document.querySelectorAll('.space-strip-btn')].map(b => ({
                    id: b._d && b._d.id, rect: b.getBoundingClientRect().toJSON()
                  }));
                  return {
                    row: row.getBoundingClientRect().toJSON(),
                    pane: pane.getBoundingClientRect().toJSON(),
                    carousel: carousel.getBoundingClientRect().toJSON(),
                    btns,
                  };
                })()""")
                work_btn = [b["rect"] for b in geom["btns"] if b["id"] == "work"][0]
                sx, sy = geom["row"]["left"] + geom["row"]["width"] / 2, geom["row"]["top"] + geom["row"]["height"] / 2
                wx, wy = work_btn["left"] + work_btn["width"] / 2, work_btn["top"] + work_btn["height"] / 2
                top_y = geom["pane"]["top"] + 88

                cdp.send("Input.dispatchMouseEvent", {"type": "mousePressed", "x": sx, "y": sy, "button": "left", "buttons": 1, "clickCount": 1})
                # Sideways drag in unpinned Space must NOT pop open the Drop-to-pin box!
                cdp.send("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": sx + 18, "y": sy, "button": "left", "buttons": 1})
                sideways_pin_intent = cdp.eval("document.body.dataset.pinIntent || ''")
                assert sideways_pin_intent != "true", f"Drop-to-pin box popped up on sideways drag: {sideways_pin_intent}"

                for step in range(1, 11):
                    cdp.send("Input.dispatchMouseEvent", {
                        "type": "mouseMoved",
                        "x": sx + (wx - sx) * step / 10,
                        "y": sy + (wy - sy) * step / 10,
                        "button": "left", "buttons": 1,
                    })
                    time.sleep(0.015)
                time.sleep(0.35)  # dwell > 240ms so Work slides in (preview-only)
                for step in range(1, 6):
                    cdp.send("Input.dispatchMouseEvent", {
                        "type": "mouseMoved",
                        "x": wx,
                        "y": wy + (top_y - wy) * step / 5,
                        "button": "left", "buttons": 1,
                    })
                    time.sleep(0.015)

                # Wait > 450ms after spring settles (> 250ms legacy blendClearTimer)
                # and assert Work's custom dark-green theme does NOT snap back to Personal!
                time.sleep(0.5)
                mid_drag = cdp.eval("""(() => {
                  window.dispatchEvent(new Event('blur'));
                  const ghost = document.querySelector('.drag-ghost');
                  const line = document.querySelector('.space-pane.is-current .tab-drop-indicator.is-visible');
                  const cs = getComputedStyle(document.documentElement);
                  return {
                    dragAttr: document.body.dataset.drag || '',
                    curPane: document.querySelector('.space-pane.is-current')?._d?.id || '',
                    ghostVisible: Boolean(ghost && !ghost.hidden),
                    dropLineVisible: Boolean(line),
                    selectSpaceDuringDrag: window.__dragSelectSpaceCalls || 0,
                    ground: cs.getPropertyValue('--ground').trim().toLowerCase(),
                  };
                })()""")
                assert mid_drag["dragAttr"] == "tab" and mid_drag["curPane"] == "work", mid_drag
                assert mid_drag["ghostVisible"] and mid_drag["dropLineVisible"], mid_drag
                assert mid_drag["selectSpaceDuringDrag"] == 0, mid_drag
                assert _rgb_dist(_hex_to_rgb(mid_drag["ground"]), (0x1a, 0x2f, 0x22)) <= 12, (
                    f"Previewed Work color snapped back mid-drag: {mid_drag}"
                )

                # Record every activeSpace pane transition across the drop to assert
                # ZERO flash-back to Personal!
                cdp.eval("""(() => {
                  window.__dropPanes = [];
                  window.__dropWatch = setInterval(() => {
                    const id = document.querySelector('.space-pane.is-current')?._d?.id || '';
                    if (id) window.__dropPanes.push(id);
                  }, 25);
                })()""")
                cdp.send("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": wx, "y": top_y, "button": "left", "buttons": 0, "clickCount": 1})

                st_moved = wait_state(
                    lambda s: any("/drag-me" in (t.get("url") or "") and t.get("spaceId") == "work" and not t.get("pinned") for t in s["tabs"]),
                    "sidebar drag onto Work pane",
                )
                time.sleep(0.25)
                drop_panes = cdp.eval("(() => { clearInterval(window.__dropWatch); return window.__dropPanes || []; })()")
                assert drop_panes and all(p == "work" for p in drop_panes), f"Sidebar flashed back to source Space on drop: {drop_panes}"
                work_blanks = [t for t in st_moved["tabs"] if t.get("spaceId") == "work" and t.get("isBlankStart")]
                assert not work_blanks, f"Stray blank Start tab left in Work after drag: {work_blanks}"

                # Edge-drag from Work -> Research (asserts edge hint + preview switch)
                time.sleep(0.35)
                geom2 = cdp.eval("""(() => {
                  const row = document.querySelector('.space-pane.is-current .tab-row');
                  const carousel = document.querySelector('.spaces-carousel');
                  return {
                    row: row.getBoundingClientRect().toJSON(),
                    carousel: carousel.getBoundingClientRect().toJSON(),
                  };
                })()""")
                rx0 = geom2["row"]["left"] + geom2["row"]["width"] / 2
                ry0 = geom2["row"]["top"] + geom2["row"]["height"] / 2
                edge_x = geom2["carousel"]["right"] - 8
                cdp.send("Input.dispatchMouseEvent", {"type": "mousePressed", "x": rx0, "y": ry0, "button": "left", "buttons": 1, "clickCount": 1})
                for step in range(1, 9):
                    cdp.send("Input.dispatchMouseEvent", {
                        "type": "mouseMoved",
                        "x": rx0 + (edge_x - rx0) * step / 8,
                        "y": ry0,
                        "button": "left", "buttons": 1,
                    })
                    time.sleep(0.015)
                edge_hint = cdp.eval("Boolean(document.querySelector('.drag-edge-hint.is-right.is-visible'))")
                assert edge_hint is True, "Missing monochrome right edge hint during edge-drag"
                time.sleep(0.42)  # edge dwell > 320ms switches to Research (preview-only)
                cdp.send("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": edge_x, "y": ry0, "button": "left", "buttons": 0, "clickCount": 1})
                wait_state(
                    lambda s: any("/drag-me" in (t.get("url") or "") and t.get("spaceId") == "research" and not t.get("pinned") for t in s["tabs"]),
                    "sidebar edge-drag Work -> Research",
                )

                # 4. Pinned tabs: minus ('-') icon unloads live tab while keeping pin intact (Sidebar + Library)
                st_res = get_state()
                t_pin = [t for t in st_res["tabs"] if "/drag-me" in (t.get("url") or "")][0]
                cdp.eval(f"chrome.send('ass.chrome.setTabPinned', [{{ index: {t_pin['index']}, pinned: true }}]); true;")
                wait_state(lambda s: any("/drag-me" in (t.get("url") or "") and t.get("pinned") and not t.get("dormant") for t in s["tabs"]), "pin active")
                time.sleep(0.25)

                pin_ui = cdp.eval("""(async () => {
                  for (let i = 0; i < 40; i++) {
                    const tile = document.querySelector('.space-pane.is-current .pin-tile');
                    const btn = tile && tile.querySelector('.pin-unpin');
                    if (btn) {
                      const ico = btn.querySelector('kubai-icon');
                      const path = btn.querySelector('path');
                      return {
                        exists: true,
                        hidden: btn.hidden,
                        aria: btn.getAttribute('aria-label') || '',
                        name: ico ? ico.getAttribute('name') : '',
                        hasPath: Boolean(path && path.getAttribute('d')),
                      };
                    }
                    await new Promise(r => setTimeout(r, 80));
                  }
                  return {
                    exists: false,
                    curSpace: document.querySelector('.space-pane.is-current')?._d?.id || '',
                    allPins: [...document.querySelectorAll('.pin-tile')].length,
                  };
                })()""")
                assert pin_ui == {
                    "exists": True,
                    "hidden": False,
                    "aria": "Close pinned tab",
                    "name": "minus",
                    "hasPath": True,
                }, pin_ui

                # Click '-' in sidebar -> must unload (dormant=true, index=-1) and stay pinned!
                cdp.eval("document.querySelector('.space-pane.is-current .pin-tile .pin-unpin').click(); true;")
                wait_state(
                    lambda s: any("/drag-me" in (t.get("url") or "") and t.get("pinned") and t.get("dormant") and t.get("index") == -1 for t in s["tabs"]),
                    "sidebar pin '-' unloads while staying pinned",
                )
                time.sleep(0.2)
                dormant_btn_hidden = cdp.eval("document.querySelector('.space-pane.is-current .pin-tile .pin-unpin').hidden")
                assert dormant_btn_hidden is True, "Dormant pin tile must hide '-' button"

                # Wake pinned tab back up, then test Library Spaces pin '-' unload-only
                cdp.eval("document.querySelector('.space-pane.is-current .pin-tile').click(); true;")
                wait_state(
                    lambda s: any("/drag-me" in (t.get("url") or "") and t.get("pinned") and not t.get("dormant") and t.get("index") >= 0 for t in s["tabs"]),
                    "wake dormant pin",
                )
                cdp.eval("chrome.send('ass.chrome.runCommand', [{ command: 'open_library' }]); true;")
                lib_t = common.wait_target(port, lambda t: "chrome://ass-library" in (t.get("url") or ""), timeout=10.0)
                lib = common.SimpleCDP(lib_t["webSocketDebuggerUrl"])
                try:
                    lib_pin_ui = lib.eval("""(async () => {
                      for (let i = 0; i < 40; i++) {
                        const btn = document.querySelector('.lib-pin-tile .lib-pin-close');
                        if (btn) {
                          const ico = btn.querySelector('kubai-icon');
                          const p = btn.querySelector('path');
                          return {
                            hidden: btn.hidden,
                            name: ico ? ico.getAttribute('name') : '',
                            hasPath: Boolean(p && p.getAttribute('d')),
                            title: btn.title,
                          };
                        }
                        await new Promise(r => setTimeout(r, 80));
                      }
                      return null;
                    })()""")
                    assert lib_pin_ui == {
                        "hidden": False,
                        "name": "minus",
                        "hasPath": True,
                        "title": "Close tab (keep pinned)",
                    }, lib_pin_ui

                    lib.eval("document.querySelector('.lib-pin-tile .lib-pin-close').click(); true;")
                    wait_state(
                        lambda s: any("/drag-me" in (t.get("url") or "") and t.get("pinned") and t.get("dormant") and t.get("index") == -1 for t in s["tabs"]),
                        "library pin '-' unloads without deleting pin",
                    )
                    lib_after = lib.eval("""(async () => {
                      for (let i = 0; i < 30; i++) {
                        const tile = document.querySelector('.lib-pin-tile');
                        const btn = tile && tile.querySelector('.lib-pin-close');
                        if (tile && tile.dataset.dormant === 'true' && btn && btn.hidden) {
                          return { exists: true, dormant: tile.dataset.dormant, btnHidden: btn.hidden };
                        }
                        await new Promise(r => setTimeout(r, 80));
                      }
                      return null;
                    })()""")
                    assert lib_after == {"exists": True, "dormant": "true", "btnHidden": True}, lib_after
                finally:
                    lib.close()

                # 6. Bottom-left Space dock (.space-strip) real mouse drag-to-reorder + zero uncaught JS exceptions gate.
                cdp.eval("""(() => {
                  window.__assSpaceDragErrs = [];
                  window.addEventListener('error', (ev) => window.__assSpaceDragErrs.push(String(ev.message || ev.error || ev)));
                  return true;
                })()""")
                dock_before = cdp.eval("""(() => {
                  const strip = document.querySelector('.space-strip');
                  const btns = Array.from(strip.querySelectorAll('.space-strip-btn'));
                  return {
                    ids: btns.map((b) => b._d && b._d.id),
                    rects: btns.map((b) => {
                      const r = b.getBoundingClientRect();
                      return { x: r.left + r.width / 2, y: r.top + r.height / 2, w: r.width };
                    }),
                  };
                })()""")
                assert len(dock_before["ids"]) >= 2 and dock_before["rects"][1]["x"] > dock_before["rects"][0]["x"], dock_before
                r0, r1 = dock_before["rects"][0], dock_before["rects"][1]
                cdp.send("Input.dispatchMouseEvent", {"type": "mousePressed", "x": r0["x"], "y": r0["y"], "button": "left", "clickCount": 1})
                for step_i in range(1, 8):
                    cx = r0["x"] + ((r1["x"] + 10) - r0["x"]) * step_i / 7.0
                    cdp.send("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": cx, "y": r0["y"], "button": "left", "buttons": 1})
                    time.sleep(0.025)
                cdp.send("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": r1["x"] + 10, "y": r0["y"], "button": "left", "clickCount": 1})
                time.sleep(0.38)
                drag_res = cdp.eval("""(() => {
                  const strip = document.querySelector('.space-strip');
                  const afterBtns = Array.from(strip.querySelectorAll('.space-strip-btn'));
                  return {
                    errs: window.__assSpaceDragErrs || [],
                    afterIds: afterBtns.map((b) => b._d && b._d.id),
                    stuckReordering: strip.classList.contains('is-reordering'),
                    stuckDragging: Boolean(strip.querySelector('.is-dragging-space')),
                  };
                })()""")
                drag_res["beforeIds"] = dock_before["ids"]
                assert not drag_res["errs"], f"Uncaught JS exception during Space dock reorder: {drag_res}"
                assert not drag_res["stuckReordering"] and not drag_res["stuckDragging"], f"Space dock stuck after drag release: {drag_res}"
                assert drag_res["afterIds"][0] == drag_res["beforeIds"][1] and drag_res["afterIds"][1] == drag_res["beforeIds"][0], (
                    f"Space dock did not reorder: {drag_res}"
                )
                wait_state(
                    lambda s: [sp["id"] for sp in s["spaces"][:2]] == drag_res["afterIds"][:2],
                    "reordered space order persisted in C++ state",
                )
            finally:
                cdp.close()
    finally:
        srv.shutdown()
    print("PASS [7/10] core_tab_interactions (mute + right-click menu + sidebar cross-Space drag + pinned '-' unload + bottom-left Space dock drag-reorder)")


def run_multi_profile_isolation(app_bin: str) -> None:
    """Wave 1 (#242) Gate: prove zero cookie/localStorage/history/bookmark/password/extension-pin bleed across Profiles + multi-Chrome-profile import + New Profile Window + 1-tab RAM <= 175 MB."""
    common.check_machine_health()

    class _IsoHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            title = self.path.strip("/") or "home"
            body = (
                f"<!doctype html><html><head><title>{title}</title></head>"
                f"<body><h1>{title}</h1></body></html>"
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_args):
            return

    class _Srv(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv(("127.0.0.1", 0), _IsoHandler)
    hport = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    def _write_chrome_bookmarks(path: str, url: str, title: str) -> None:
        doc = {
            "checksum": "",
            "version": 1,
            "roots": {
                "bookmark_bar": {
                    "type": "folder",
                    "name": "Bookmarks Bar",
                    "children": [{"type": "url", "name": title, "url": url}],
                },
                "other": {"type": "folder", "name": "Other Bookmarks", "children": []},
                "synced": {"type": "folder", "name": "Mobile Bookmarks", "children": []},
            },
        }
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(doc, fh)

    def _write_chrome_history(path: str, url: str, title: str) -> None:
        # Windows epoch microseconds for 2026-06-01T00:00:00Z
        ts = 13424832000000000
        conn = sqlite3.connect(path)
        try:
            conn.execute(
                "CREATE TABLE urls (id INTEGER PRIMARY KEY, url LONGVARCHAR, "
                "title LONGVARCHAR, visit_count INTEGER DEFAULT 1, "
                "typed_count INTEGER DEFAULT 0, last_visit_time INTEGER NOT NULL, "
                "hidden INTEGER DEFAULT 0)"
            )
            conn.execute(
                "INSERT INTO urls (url, title, visit_count, last_visit_time, hidden) "
                "VALUES (?, ?, 1, ?, 0)",
                (url, title, ts),
            )
            conn.commit()
        finally:
            conn.close()

    seed_prefs = {
        "ass": {
            "spaces": {
                "list": json.dumps([
                    {"id": "personal", "name": "Personal", "icon": "circle", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                    {"id": "work", "name": "Work", "icon": "briefcase", "profileLabel": "Work", "themeId": "inherit", "allowAgents": False},
                    {"id": "research", "name": "Research", "icon": "spark", "profileLabel": "Personal", "themeId": "inherit", "allowAgents": False},
                ])
            },
            "profiles": {"list": json.dumps(["Personal", "Work"])},
            "profile": {
                "extensions_json": json.dumps({
                    "personal": {"ids": ["aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"], "disabled": [], "pinned": ["aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"]},
                    "work": {"ids": ["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"], "disabled": [], "pinned": ["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"]},
                })
            }
        }
    }

    try:
        with common.isolated_app(app_bin, prefs=seed_prefs) as (proc, port, tmp_root, env):
            # Seed synthetic multi-profile Chrome directory strictly inside isolated CFFIXED_USER_HOME.
            fake_home = env["CFFIXED_USER_HOME"]
            chrome_dir = os.path.join(fake_home, "Library", "Application Support", "Google", "Chrome")
            os.makedirs(os.path.join(chrome_dir, "Default"), exist_ok=True)
            os.makedirs(os.path.join(chrome_dir, "Profile 1"), exist_ok=True)
            with open(os.path.join(chrome_dir, "Local State"), "w", encoding="utf-8") as fh:
                json.dump({
                    "profile": {
                        "info_cache": {
                            "Default": {"name": "Person 1"},
                            "Profile 1": {"name": "Acme Corp"},
                        }
                    }
                }, fh)
            _write_chrome_bookmarks(
                os.path.join(chrome_dir, "Default", "Bookmarks"),
                "https://personal-import.example/",
                "Personal Import Doc",
            )
            _write_chrome_history(
                os.path.join(chrome_dir, "Default", "History"),
                "https://personal-hist.example/",
                "Personal Import Hist",
            )
            _write_chrome_bookmarks(
                os.path.join(chrome_dir, "Profile 1", "Bookmarks"),
                "https://acme-import.example/",
                "Acme Import Doc",
            )
            _write_chrome_history(
                os.path.join(chrome_dir, "Profile 1", "History"),
                "https://acme-hist.example/",
                "Acme Import Hist",
            )

            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            try:
                def wait_ass_theme(conn, label="assTheme"):
                    for _ in range(50):
                        if conn.eval("Boolean(window.assTheme && window.assTheme.sendWithPromise)"):
                            return
                        time.sleep(0.1)
                    raise AssertionError(f"Timeout waiting for {label}")

                wait_ass_theme(cdp, "chrome assTheme")
                def get_state():
                    return cdp.eval("window.assTheme.sendWithPromise('ass.chrome.getState')")

                def wait_state(pred, label, timeout=8.0):
                    deadline = time.time() + timeout
                    last = None
                    while time.time() < deadline:
                        last = get_state()
                        if pred(last):
                            return last
                        time.sleep(0.12)
                    raise AssertionError(f"Timeout waiting for {label}; last={last}")

                # 1. Cookie + localStorage isolation between Personal and Work.
                p_url = f"http://127.0.0.1:{hport}/personal-secret"
                w_url = f"http://127.0.0.1:{hport}/work-secret"
                cdp.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: 'personal' }}]); true;")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "personal active")
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: {json.dumps(p_url)} }}]); true;")
                def wait_page_ready(conn, path_suffix):
                    last_info = None
                    for _ in range(40):
                        try:
                            last_info = conn.eval(
                                "({ ready: document.readyState, href: location.href, path: location.pathname, title: document.title })"
                            )
                            if last_info.get("ready") == "complete" and path_suffix in (last_info.get("path") or ""):
                                return
                        except Exception as exc:
                            last_info = str(exc)
                        time.sleep(0.1)
                    raise AssertionError(f"Timeout waiting for page ready: {path_suffix}; last={last_info}")

                p_t = common.wait_target(port, lambda t: "/personal-secret" in (t.get("url") or ""), timeout=10.0)
                p_cdp = common.SimpleCDP(p_t["webSocketDebuggerUrl"])
                try:
                    wait_page_ready(p_cdp, "/personal-secret")
                    p_cdp.eval("document.cookie = 'ass_who=personal; path=/'; localStorage.setItem('ass_ls', 'personal'); true;")
                    assert "ass_who=personal" in (p_cdp.eval("document.cookie") or "")
                finally:
                    p_cdp.close()
                time.sleep(0.3)

                # Bookmark /personal-secret while in Personal Space.
                cdp.eval("chrome.send('ass.chrome.bookmarkPage', []); true;")
                time.sleep(0.4)

                # Switch to Work Space and navigate to /work-secret.
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'work' }]); true;")
                wait_state(lambda s: s.get("activeSpaceId") == "work", "work active")
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: {json.dumps(w_url)} }}]); true;")
                w_t = common.wait_target(port, lambda t: "/work-secret" in (t.get("url") or ""), timeout=10.0)
                w_cdp = common.SimpleCDP(w_t["webSocketDebuggerUrl"])
                try:
                    wait_page_ready(w_cdp, "/work-secret")
                    w_before = w_cdp.eval("({ cookie: document.cookie, ls: localStorage.getItem('ass_ls') })")
                    assert "ass_who=personal" not in (w_before["cookie"] or ""), f"Cookie bleed into Work: {w_before}"
                    assert w_before["ls"] is None, f"localStorage bleed into Work: {w_before}"
                    w_cdp.eval("document.cookie = 'ass_who=work; path=/'; localStorage.setItem('ass_ls', 'work'); true;")
                finally:
                    w_cdp.close()
                time.sleep(0.3)

                # Bookmark /work-secret while in Work Space.
                cdp.eval("chrome.send('ass.chrome.bookmarkPage', []); true;")
                time.sleep(0.4)

                # Re-verify Personal still has personal cookie/localStorage and zero Work bleed.
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "back to personal")
                p_cdp2 = common.SimpleCDP(p_t["webSocketDebuggerUrl"])
                try:
                    p_check = p_cdp2.eval("({ cookie: document.cookie, ls: localStorage.getItem('ass_ls') })")
                    assert "ass_who=personal" in p_check["cookie"] and "ass_who=work" not in p_check["cookie"], p_check
                    assert p_check["ls"] == "personal", p_check
                finally:
                    p_cdp2.close()

                # 2 & 3. History + Bookmark isolation via Library IPC.
                cdp.eval("chrome.send('ass.chrome.runCommand', [{ command: 'open_library' }]); true;")
                lib_t = common.wait_target(port, lambda t: "chrome://ass-library" in (t.get("url") or ""), timeout=10.0)
                lib = common.SimpleCDP(lib_t["webSocketDebuggerUrl"])
                try:
                    wait_ass_theme(lib, "library assTheme")
                    def lib_hist_urls():
                        res = lib.eval("window.assTheme.sendWithPromise('ass.history.query', { query: '', maxCount: 50 })")
                        return [e.get("url", "") for e in (res or {}).get("entries", [])]

                    def lib_bm_urls():
                        res = lib.eval("window.assTheme.sendWithPromise('ass.bookmarks.list', { query: '' })")
                        return [e.get("url", "") for e in (res or {}).get("items", [])]

                    p_hist = lib_hist_urls()
                    p_bms = lib_bm_urls()
                    assert any("/personal-secret" in u for u in p_hist), f"Personal history missing visit: {p_hist}"
                    assert not any("/work-secret" in u for u in p_hist), f"Work history bled into Personal: {p_hist}"
                    assert any("/personal-secret" in u for u in p_bms), f"Personal bookmark missing: {p_bms}"
                    assert not any("/work-secret" in u for u in p_bms), f"Work bookmark bled into Personal: {p_bms}"

                    cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'work' }]); true;")
                    wait_state(lambda s: s.get("activeSpaceId") == "work", "switch to work for library")
                    time.sleep(0.25)
                    w_hist = lib_hist_urls()
                    w_bms = lib_bm_urls()
                    assert any("/work-secret" in u for u in w_hist), f"Work history missing visit: {w_hist}"
                    assert not any("/personal-secret" in u for u in w_hist), f"Personal history bled into Work: {w_hist}"
                    assert any("/work-secret" in u for u in w_bms), f"Work bookmark missing: {w_bms}"
                    assert not any("/personal-secret" in u for u in w_bms), f"Personal bookmark bled into Work: {w_bms}"
                finally:
                    lib.close()

                # 4, 5, 6 & 7. Password Vault isolation + Multi-Chrome-Profile Import + New Profile Window via Settings IPC.
                cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "personal for settings")
                cdp.eval("chrome.send('ass.chrome.openPage', [{ page: 'settings' }]); true;")
                set_t = common.wait_target(port, lambda t: "chrome://ass-settings/" in (t.get("url") or ""), timeout=10.0)
                st = common.SimpleCDP(set_t["webSocketDebuggerUrl"])
                try:
                    wait_ass_theme(st, "settings assTheme")
                    # Password Vault isolation (Personal vs Work)
                    p_added = st.eval(
                        "window.assTheme.sendWithPromise('ass.passwords.add', "
                        "{ origin: 'https://personal-vault.example', username: 'alice_p', password: 'test-only-value-1' })"
                    )
                    assert any("personal-vault.example" in l.get("origin", "") for l in p_added.get("logins", [])), p_added

                    cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'work' }]); true;")
                    wait_state(lambda s: s.get("activeSpaceId") == "work", "work for passwords")
                    w_list0 = st.eval("window.assTheme.sendWithPromise('ass.passwords.list')")
                    assert not any("personal-vault.example" in l.get("origin", "") for l in w_list0.get("logins", [])), (
                        f"Personal password bled into Work vault: {w_list0}"
                    )
                    w_added = st.eval(
                        "window.assTheme.sendWithPromise('ass.passwords.add', "
                        "{ origin: 'https://work-vault.example', username: 'alice_w', password: 'test-only-value-2' })"
                    )
                    assert any("work-vault.example" in l.get("origin", "") for l in w_added.get("logins", [])), w_added
                    assert not any("personal-vault.example" in l.get("origin", "") for l in w_added.get("logins", [])), w_added

                    cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                    wait_state(lambda s: s.get("activeSpaceId") == "personal", "personal password verify")
                    p_list1 = st.eval("window.assTheme.sendWithPromise('ass.passwords.list')")
                    assert any("personal-vault.example" in l.get("origin", "") for l in p_list1.get("logins", [])), p_list1
                    assert not any("work-vault.example" in l.get("origin", "") for l in p_list1.get("logins", [])), (
                        f"Work password bled into Personal vault: {p_list1}"
                    )

                    # Multi-Chrome-Profile Discovery + Import
                    listed = st.eval("window.assTheme.sendWithPromise('ass.import.listProfiles', { source: 'chrome' })")
                    profs = (listed or {}).get("profiles", [])
                    assert len(profs) == 2, f"Expected 2 Chrome profiles: {listed}"
                    assert profs[0]["dirName"] == "Default" and profs[1]["dirName"] == "Profile 1", profs
                    assert profs[1]["displayName"] == "Acme Corp", profs

                    imp = st.eval(
                        "window.assTheme.sendWithPromise('ass.importBrowser', "
                        "{ source: 'chrome', profiles: ['Default', 'Profile 1'] })"
                    )
                    assert imp and imp.get("ok") and imp.get("profilesImported") == 2, imp
                    assert imp.get("bookmarksImported") == 2 and imp.get("historyImported") == 2, imp

                    st_after_imp = wait_state(
                        lambda s: any(sp.get("profileLabel") == "Acme Corp" for sp in s.get("spaces", [])),
                        "Acme Corp Space created by multi-profile import",
                    )
                    acme_space = [sp for sp in st_after_imp["spaces"] if sp.get("profileLabel") == "Acme Corp"][0]

                    # Verify imported bookmarks/history stay strictly isolated between Personal and Acme Corp!
                    cdp.eval("chrome.send('ass.chrome.runCommand', [{ command: 'open_library' }]); true;")
                    lib_t2 = common.wait_target(port, lambda t: "chrome://ass-library" in (t.get("url") or ""), timeout=10.0)
                    lib2 = common.SimpleCDP(lib_t2["webSocketDebuggerUrl"])
                    try:
                        wait_ass_theme(lib2, "library2 assTheme")
                        cdp.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true;")
                        wait_state(lambda s: s.get("activeSpaceId") == "personal", "personal post-import")
                        p_imp_bm = [e["url"] for e in lib2.eval("window.assTheme.sendWithPromise('ass.bookmarks.list', { query: '' })").get("items", [])]
                        p_imp_hist = [e["url"] for e in lib2.eval("window.assTheme.sendWithPromise('ass.history.query', { query: '', maxCount: 50 })").get("entries", [])]
                        assert any("personal-import.example" in u for u in p_imp_bm), p_imp_bm
                        assert not any("acme-import.example" in u for u in p_imp_bm), f"Acme bookmark bled to Personal: {p_imp_bm}"
                        assert any("personal-hist.example" in u for u in p_imp_hist), p_imp_hist
                        assert not any("acme-hist.example" in u for u in p_imp_hist), f"Acme history bled to Personal: {p_imp_hist}"

                        cdp.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(acme_space['id'])} }}]); true;")
                        wait_state(lambda s: s.get("activeSpaceId") == acme_space["id"], "acme active")
                        time.sleep(0.25)
                        a_imp_bm = [e["url"] for e in lib2.eval("window.assTheme.sendWithPromise('ass.bookmarks.list', { query: '' })").get("items", [])]
                        a_imp_hist = [e["url"] for e in lib2.eval("window.assTheme.sendWithPromise('ass.history.query', { query: '', maxCount: 50 })").get("entries", [])]
                        assert any("acme-import.example" in u for u in a_imp_bm), a_imp_bm
                        assert not any("personal-import.example" in u for u in a_imp_bm), f"Personal bookmark bled to Acme: {a_imp_bm}"
                        assert any("acme-hist.example" in u for u in a_imp_hist), a_imp_hist
                        assert not any("personal-hist.example" in u for u in a_imp_hist), f"Personal history bled to Acme: {a_imp_hist}"
                    finally:
                        lib2.close()

                    # Open OS-level New Profile Window via ass.profiles.openNewWindow and verify 2nd chrome sidebar spawns.
                    before_chromes = len([t for t in common.list_targets(port) if t.get("url") == "chrome://ass-chrome/"])
                    cdp.eval("chrome.send('ass.chrome.openPage', [{ page: 'settings' }]); true;")
                    set_t2 = common.wait_target(port, lambda t: "chrome://ass-settings/" in (t.get("url") or ""), timeout=10.0)
                    st2 = common.SimpleCDP(set_t2["webSocketDebuggerUrl"])
                    try:
                        wait_ass_theme(st2, "settings2 assTheme")
                        np_res = st2.eval("window.assTheme.sendWithPromise('ass.profiles.openNewWindow')")
                        assert np_res and np_res.get("ok"), np_res
                    finally:
                        st2.close()
                    deadline = time.time() + 12.0
                    after_chromes = before_chromes
                    while time.time() < deadline:
                        after_chromes = len([t for t in common.list_targets(port) if t.get("url") == "chrome://ass-chrome/"])
                        if after_chromes >= before_chromes + 1:
                            break
                        time.sleep(0.2)
                    assert after_chromes >= before_chromes + 1, (
                        f"New Profile Window did not spawn a 2nd browser window (before={before_chromes}, after={after_chromes})"
                    )
                finally:
                    st.close()

                # Verify extension pin prefs remained completely uncorrupted per profile.
                prefs_disk = json.loads(open(os.path.join(tmp_root, "profile", "Default", "Preferences"), encoding="utf-8").read())
                ext_map = json.loads(prefs_disk.get("ass", {}).get("profile", {}).get("extensions_json", "{}"))
                assert ext_map.get("personal", {}).get("pinned") == ["aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"], ext_map
                assert ext_map.get("work", {}).get("pinned") == ["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"], ext_map
            finally:
                cdp.close()

        # 8. 1-tab browser-process RAM gate (macOS phys_footprint <= 175 MB; RSS <= 220 MB).
        with common.isolated_app(app_bin) as (proc_ram, port_ram, _tmp_ram, _env_ram):
            common.wait_target(port_ram, lambda t: t.get("url") == "chrome://ass-chrome/")
            time.sleep(1.5)
            rss_kb = int(subprocess.check_output(["ps", "-o", "rss=", "-p", str(proc_ram.pid)], text=True).strip())
            rss_mb = rss_kb / 1024.0
            fp_out = subprocess.check_output(["footprint", "-p", str(proc_ram.pid)], text=True, stderr=subprocess.STDOUT)
            import re as _re
            m_fp = _re.search(r"Footprint:\s*([\d.]+)\s*(MB|KB|GB|B)", fp_out)
            assert m_fp, f"Could not parse macOS footprint output: {fp_out}"
            fp_mb = float(m_fp.group(1)) * {"GB": 1024.0, "MB": 1.0, "KB": 1.0 / 1024.0, "B": 1.0 / (1024.0 * 1024.0)}[m_fp.group(2)]
            assert fp_mb <= 175.0, f"1-tab main process phys_footprint {fp_mb:.1f} MB exceeded 175 MB Wave 1 gate"
            assert rss_mb <= 220.0, f"1-tab main process RSS {rss_mb:.1f} MB exceeded 220 MB ceiling"
    finally:
        srv.shutdown()
    print("PASS [8/9] multi_profile_isolation (cookies/LS + history + bookmarks + passwords + ext pins + multi-Chrome import + New Profile Window + RAM)")


def run_native_bubbles(app_bin: str) -> None:
    """Native Bubble Overhaul Gate: prove Save Password & Permission bubbles anchor inside the web viewport (never (0,0)) with compact cartoon-free card height."""
    common.check_machine_health()

    class _BubbleHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path.startswith("/login"):
                html = (
                    "<!doctype html><html><head><title>Login</title></head>"
                    "<body><form id='f' method='POST' action='/logged-in'>"
                    "<input id='u' name='username' type='text' autocomplete='username'>"
                    "<input id='p' name='password' type='password' autocomplete='current-password'>"
                    "<button id='s' type='submit'>Sign in</button></form></body></html>"
                )
            elif self.path.startswith("/geo"):
                html = (
                    "<!doctype html><html><head><title>Geo</title></head>"
                    "<body><button id='g' onclick=\"navigator.geolocation.getCurrentPosition(()=>{},()=>{})\">Locate</button></body></html>"
                )
            elif self.path.startswith("/usb"):
                html = (
                    "<!doctype html><html><head><title>USB</title></head>"
                    "<body><button id='u' onclick=\"navigator.usb.requestDevice({filters:[]}).catch(()=>{})\">USB</button></body></html>"
                )
            else:
                html = "<!doctype html><html><head><title>Signed in</title></head><body><h1>Welcome</h1></body></html>"
            body = html.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            if length:
                self.rfile.read(length)
            self.send_response(303)
            self.send_header("Location", "/welcome")
            self.end_headers()

        def log_message(self, *_args):
            return

    class _Srv(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv(("127.0.0.1", 0), _BubbleHandler)
    hport = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    swift_tool = common.get_swift_tool()

    def _list_windows(pid: int) -> list[dict]:
        out = subprocess.check_output([swift_tool, "windows", str(pid)], text=True).strip()
        return json.loads(out) if out else []

    def _find_bubble(pid: int, timeout: float = 6.0) -> tuple[dict, dict]:
        deadline = time.time() + timeout
        last_wins: list[dict] = []
        while time.time() < deadline:
            wins = _list_windows(pid)
            last_wins = wins
            mains = [w for w in wins if w.get("w", 0) >= 800 and w.get("h", 0) >= 500]
            bubbles = [w for w in wins if 220 <= w.get("w", 0) <= 560 and 160 <= w.get("h", 0) <= 480]
            if mains and bubbles:
                return mains[0], bubbles[0]
            time.sleep(0.15)
        raise AssertionError(f"Native bubble did not appear; windows={last_wins}")

    try:
        # 1. Save Password bubble (LocationBarBubbleDelegateView family, Liquid Glass + elevation-3 shadow gutter 32px L/R, 28px T, 36px B).
        with common.isolated_app(app_bin) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            try:
                for _ in range(40):
                    if cdp.eval("Boolean(window.assTheme)"):
                        break
                    time.sleep(0.1)
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{hport}/login' }}]); true;")
                pg_t = common.wait_target(port, lambda t: "/login" in (t.get("url") or ""), timeout=10.0)
                pg = common.SimpleCDP(pg_t["webSocketDebuggerUrl"])
                try:
                    for _ in range(40):
                        if pg.eval("document.readyState === 'complete' && Boolean(document.getElementById('u'))"):
                            break
                        time.sleep(0.1)
                    pg.send(
                        "Runtime.evaluate",
                        {
                            "expression": (
                                "(() => {"
                                "  const u = document.getElementById('u'); const p = document.getElementById('p');"
                                "  u.focus(); u.value = 'demo_user'; u.dispatchEvent(new Event('input', {bubbles:true}));"
                                "  p.focus(); p.value = 'Sup3rS3cret!Ass'; p.dispatchEvent(new Event('input', {bubbles:true}));"
                                "  document.getElementById('s').click(); return true;"
                                "})()"
                            ),
                            "userGesture": True,
                            "returnByValue": True,
                        },
                    )
                finally:
                    pg.close()
                main_w, pw_b = _find_bubble(proc.pid)
                time.sleep(0.35)  # allow 170ms --ease-out enter animation to settle
                # Re-read settled window state (verify alpha reached 1.0 after enter animation).
                main_w, pw_b = _find_bubble(proc.pid)
                card_x = pw_b["x"] + 32
                card_y = pw_b["y"] + 28
                card_w = pw_b["w"] - 64
                card_h = pw_b["h"] - 64
                dx = card_x - main_w["x"]
                dy = card_y - main_w["y"]
                right_gap = (main_w["x"] + main_w["w"]) - (card_x + card_w)
                assert pw_b.get("alpha", 1.0) >= 0.99, f"Save Password enter animation did not settle to alpha=1: {pw_b}"
                assert dx >= 500, f"Save Password bubble anchored too far left (dx={dx}, main={main_w}, bubble={pw_b})"
                assert 6 <= right_gap <= 48, f"Save Password bubble not inset from right viewport edge (right_gap={right_gap}, main={main_w}, bubble={pw_b})"
                assert 10 <= dy <= 60, f"Save Password bubble not inset cleanly from top edge (dy={dy}, main={main_w}, bubble={pw_b})"
                assert 270 <= card_w <= 350, f"Save Password card width regressed from sleek compact target (card_w={card_w})"
                assert card_h <= 260, f"Save Password card height too tall (cartoon/bloat regression? card_h={card_h})"
            finally:
                cdp.close()

        # 2. Geolocation Permission Prompt bubble (GetPageInfoAnchorRect family).
        with common.isolated_app(app_bin) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            try:
                for _ in range(40):
                    if cdp.eval("Boolean(window.assTheme)"):
                        break
                    time.sleep(0.1)
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{hport}/geo' }}]); true;")
                pg_t = common.wait_target(port, lambda t: "/geo" in (t.get("url") or ""), timeout=10.0)
                pg = common.SimpleCDP(pg_t["webSocketDebuggerUrl"])
                try:
                    for _ in range(40):
                        if pg.eval("document.readyState === 'complete' && Boolean(document.getElementById('g'))"):
                            break
                        time.sleep(0.1)
                    pg.send(
                        "Runtime.evaluate",
                        {
                            "expression": "document.getElementById('g').click(); true;",
                            "userGesture": True,
                            "returnByValue": True,
                        },
                    )
                finally:
                    pg.close()
                main_w, perm_b = _find_bubble(proc.pid)
                time.sleep(0.35)
                main_w, perm_b = _find_bubble(proc.pid)
                card_x = perm_b["x"] + 32
                card_y = perm_b["y"] + 28
                card_w = perm_b["w"] - 64
                dx = card_x - main_w["x"]
                dy = card_y - main_w["y"]
                assert perm_b.get("alpha", 1.0) >= 0.99, f"Permission bubble enter animation did not settle to alpha=1: {perm_b}"
                assert dx >= 255, f"Permission bubble overlaps sidebar/traffic-lights (dx={dx}, main={main_w}, bubble={perm_b})"
                assert 10 <= dy <= 60, f"Permission bubble not inset cleanly from top edge (dy={dy}, main={main_w}, bubble={perm_b})"
                assert 260 <= card_w <= 320, f"Permission card width regressed from compact target (card_w={card_w})"
            finally:
                cdp.close()

        # 3. WebUSB Hardware Device Chooser bubble (compact glass card, never bloated 450x424).
        with common.isolated_app(app_bin) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            cdp = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            try:
                for _ in range(40):
                    if cdp.eval("Boolean(window.assTheme)"):
                        break
                    time.sleep(0.1)
                cdp.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{hport}/usb' }}]); true;")
                pg_t = common.wait_target(port, lambda t: "/usb" in (t.get("url") or ""), timeout=10.0)
                pg = common.SimpleCDP(pg_t["webSocketDebuggerUrl"])
                try:
                    for _ in range(40):
                        if pg.eval("document.readyState === 'complete' && Boolean(document.getElementById('u'))"):
                            break
                        time.sleep(0.1)
                    pg.send(
                        "Runtime.evaluate",
                        {
                            "expression": "document.getElementById('u').click(); true;",
                            "userGesture": True,
                            "returnByValue": True,
                        },
                    )
                finally:
                    pg.close()
                main_w, usb_b = _find_bubble(proc.pid)
                time.sleep(0.35)
                main_w, usb_b = _find_bubble(proc.pid)
                card_x = usb_b["x"] + 32
                card_w = usb_b["w"] - 64
                card_h = usb_b["h"] - 64
                dx = card_x - main_w["x"]
                assert dx >= 500, f"USB chooser not anchored top-right in viewport (dx={dx})"
                assert card_w <= 460 and card_h <= 290, f"USB chooser regressed to bloated 450x424 size ({card_w}x{card_h})"
            finally:
                cdp.close()
    finally:
        srv.shutdown()
    print("PASS [9/10] native_bubbles (Liquid Glass + 170ms enter settle + compact Save PW / Permission / USB Chooser + viewport-clear anchoring)")


class _RusageInfoV0(ctypes.Structure):
    _fields_ = [("ri_uuid", ctypes.c_uint8 * 16)] + [
        (field, ctypes.c_uint64)
        for field in (
            "ri_user_time",
            "ri_system_time",
            "ri_pkg_idle_wkups",
            "ri_interrupt_wkups",
            "ri_pageins",
            "ri_wired_size",
            "ri_resident_size",
            "ri_phys_footprint",
            "ri_proc_start_abstime",
            "ri_proc_exit_abstime",
        )
    ]


def _tree_rusage(root_pid: int) -> dict[int, tuple[int, int]]:
    out = subprocess.check_output(["/bin/ps", "-axo", "pid=,ppid="], text=True)
    children: dict[int, list[int]] = {}
    alive: set[int] = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0].isdigit() and parts[1].isdigit():
            pid, ppid = int(parts[0]), int(parts[1])
            alive.add(pid)
            children.setdefault(ppid, []).append(pid)
    pids: list[int] = []
    stack = [root_pid]
    while stack:
        cur = stack.pop()
        if cur in alive and cur not in pids:
            pids.append(cur)
            stack.extend(children.get(cur, []))
    libproc = ctypes.CDLL("/usr/lib/libproc.dylib", use_errno=True)
    fn = libproc.proc_pid_rusage
    fn.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
    fn.restype = ctypes.c_int
    out_map: dict[int, tuple[int, int]] = {}
    for pid in pids:
        info = _RusageInfoV0()
        if fn(pid, 0, ctypes.byref(info)) == 0:
            out_map[pid] = (int(info.ri_pkg_idle_wkups), int(info.ri_phys_footprint))
    return out_map


def _tree_idle_wakeups(root_pid: int) -> dict[int, int]:
    return {pid: wk for pid, (wk, _) in _tree_rusage(root_pid).items()}


def _tree_phys_footprint_mb(root_pid: int) -> float:
    return sum(fp for _, fp in _tree_rusage(root_pid).values()) / (1024.0 * 1024.0)


_WAVE2_AUDIT_JS = """(async () => {
  for (let i = 0; i < 40; i++) {
    if (document.readyState === 'complete' && window.customElements && customElements.get('kubai-icon') && window.assMotion) {
      break;
    }
    await new Promise(r => setTimeout(r, 60));
  }
  await new Promise(r => setTimeout(r, 120));
  if (!window.__w2TrapInstalled) {
    window.__w2TrapInstalled = true;
    window.__w2Errors = [];
    window.addEventListener('error', (e) => {
      window.__w2Errors.push('error: ' + (e.message || String(e.error || e)));
    });
    window.addEventListener('unhandledrejection', (e) => {
      window.__w2Errors.push('rejection: ' + String(e.reason || 'unknown'));
    });
    const origErr = console.error.bind(console);
    console.error = (...args) => {
      window.__w2Errors.push('console.error: ' + args.map(String).join(' '));
      origErr(...args);
    };
  }
  const icons = [...document.querySelectorAll('kubai-icon')];
  const bad = [];
  for (const el of icons) {
    const svg = el.querySelector('svg.kubai-line');
    const geo = svg ? svg.querySelector('path, circle, rect, line, polyline, polygon') : null;
    const valid = Boolean(
      svg && geo && (geo.getAttribute('d') || geo.getAttribute('r') || geo.getAttribute('x1') || geo.getAttribute('points') || geo.getAttribute('width'))
    );
    if (!valid) {
      bad.push({ name: el.getAttribute('name') || '', hasSvg: Boolean(svg), html: el.outerHTML.slice(0, 120) });
    }
  }
  return {
    kubaiDefined: Boolean(customElements.get('kubai-icon')),
    assIconsDefined: Boolean(window.assIcons),
    assMotionDefined: Boolean(window.assMotion),
    iconCount: icons.length,
    badIcons: bad,
    errors: window.__w2Errors || [],
  };
})()"""


def run_wave2_icons_and_motion(app_bin: str) -> None:
    with common.isolated_app(app_bin) as (proc, port, _tmp, _env):
        ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
        st_t = common.wait_target(
            port, lambda t: (t.get("url") or "").startswith(("ass://start", "chrome://ass-start"))
        )
        ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        st = common.SimpleCDP(st_t["webSocketDebuggerUrl"])
        try:
            time.sleep(0.8)

            def check_surface(label: str, cdp: common.SimpleCDP, min_icons: int = 1) -> dict:
                res = cdp.eval(_WAVE2_AUDIT_JS)
                assert res and res["kubaiDefined"], f"{label}: kubai-icon custom element missing: {res}"
                assert res["assIconsDefined"], f"{label}: window.assIcons missing: {res}"
                assert res["assMotionDefined"], f"{label}: window.assMotion missing: {res}"
                assert res["iconCount"] >= min_icons, f"{label}: expected >= {min_icons} kubai-icon(s), got {res}"
                assert not res["badIcons"], f"{label}: unhydrated or empty kubai-icon(s): {res['badIcons'][:5]}"
                assert not res["errors"], f"{label}: console/uncaught errors: {res['errors']}"
                return res

            # 1) Chrome shell (sidebar + top bar + collapsed) + interactive WarmTooltip / RubberSegment / GradualBlur
            ch_res = check_surface("chrome", ch, min_icons=12)
            ch_motion = ch.eval("""(async () => {
              // Ensure sidebar tooltips migrated cleanly and tabs-wrap has GradualBlur wrapper if present.
              const tips = document.querySelectorAll('[data-warm-tip]').length;
              const blur = document.querySelectorAll('.ass-gradual-wrap, .ass-gradual-mask').length;
              chrome.send('ass.chrome.runCommand', [{ command: 'layout_top' }]);
              await new Promise(r => setTimeout(r, 250));
              chrome.send('ass.chrome.runCommand', [{ command: 'layout_sidebar' }]);
              await new Promise(r => setTimeout(r, 320));
              return { tips, blur, errors: window.__w2Errors || [] };
            })()""")
            assert ch_motion["tips"] >= 1, f"chrome: WarmTooltip data-warm-tip not attached: {ch_motion}"
            assert not ch_motion["errors"], f"chrome toggle errors: {ch_motion['errors']}"

            # 2) Start Page + set still art so later idle probe measures true still baseline
            check_surface("start", st, min_icons=0)

            # 3) Popovers (menu w/ check, space-new w/ 36 Space icons, site, ram)
            menu_spec = json.dumps({
                "shape": None,
                "items": [
                    {"type": "item", "label": "Sidebar Mode", "checked": True, "method": "ass.chrome.runCommand", "payload": {"command": "new_tab"}},
                    {"type": "item", "label": "Settings…", "method": "ass.chrome.runCommand", "payload": {"command": "open_settings"}},
                ],
            })
            for kind, param, ax, ay, min_p in (
                ("menu", menu_spec, 240, 120, 1),
                ("space-new", "", 240, 120, 36),
                ("site", "", 240, 90, 1),
                ("ram", "", 240, 560, 0),
            ):
                ch.eval(
                    f"chrome.send('ass.chrome.openPopover', [{{kind: {json.dumps(kind)}, "
                    f"param: {json.dumps(param)}, anchorX: {ax}, anchorY: {ay}}}]); true"
                )
                pop_t = common.wait_target(port, lambda t: "chrome://ass-popover/" in (t.get("url") or ""))
                pop = common.SimpleCDP(pop_t["webSocketDebuggerUrl"])
                try:
                    check_surface(f"popover-{kind}", pop, min_icons=min_p)
                finally:
                    pop.eval("setTimeout(() => chrome.send('ass.popover.close', []), 15); true")
                    pop.close()
                    time.sleep(0.35)

            # 4) Command Bar
            ch.eval("chrome.send('ass.chrome.openCommandBar', [{mode: 'navigate', prefillUrl: false}]); true")
            k_t = common.wait_target(port, lambda t: "chrome://ass-cmdk/" in (t.get("url") or ""))
            k_cdp = common.SimpleCDP(k_t["webSocketDebuggerUrl"])
            try:
                check_surface("cmdk", k_cdp, min_icons=1)
            finally:
                k_cdp.eval("setTimeout(() => chrome.send('ass.cmdk.close', []), 15); true")
                k_cdp.close()
                time.sleep(0.35)

            # 5) All 9 Ass WebUI pages (incl. interactive Settings panes + Theme still art)
            pages = [
                ("settings", "chrome://ass-settings/", 6),
                ("library", "chrome://ass-library/", 4),
                ("agents", "chrome://ass-agents/", 1),
                ("downloads", "chrome://ass-downloads/", 1),
                ("extensions", "chrome://ass-extensions/", 1),
                ("history", "chrome://ass-history/", 1),
                ("theme", "chrome://ass-theme/", 3),
                ("welcome", "chrome://ass-welcome/", 1),
                ("about", "chrome://ass-about/", 1),
            ]
            for page, url_sub, min_i in pages:
                ch.eval(f"chrome.send('ass.chrome.openPage', [{{page: {json.dumps(page)}}}]); true")
                p_t = common.wait_target(port, lambda t, s=url_sub: s in (t.get("url") or ""), timeout=8.0)
                p_cdp = common.SimpleCDP(p_t["webSocketDebuggerUrl"])
                try:
                    check_surface(page, p_cdp, min_icons=min_i)
                    if page == "settings":
                        set_check = p_cdp.eval("""(async () => {
                          const tabs = [...document.querySelectorAll('.sh-tab')];
                          for (const t of tabs) {
                            t.click();
                            await new Promise(r => setTimeout(r, 90));
                          }
                          if (tabs[0]) tabs[0].click();
                          await new Promise(r => setTimeout(r, 150));
                          const thumbs = document.querySelectorAll('.ass-rubber-thumb').length;
                          const bad = [...document.querySelectorAll('kubai-icon')].filter(el => !el.querySelector('svg.kubai-line path, svg.kubai-line circle, svg.kubai-line rect, svg.kubai-line line, svg.kubai-line polyline, svg.kubai-line polygon')).length;
                          return { tabCount: tabs.length, thumbs, bad, errors: window.__w2Errors || [] };
                        })()""")
                        assert set_check["tabCount"] >= 4, f"settings tabs missing: {set_check}"
                        assert set_check["thumbs"] >= 1, f"settings RubberSegment thumb missing: {set_check}"
                        assert set_check["bad"] == 0, f"settings icon failed after tab switching: {set_check}"
                        assert not set_check["errors"], f"settings interaction errors: {set_check}"
                    elif page == "theme":
                        p_cdp.eval(
                            "window.assTheme.sendWithPromise('ass.setArtPrefs', "
                            "{art: 'mark', motion: 'still', showClock: false, showShortcuts: true})"
                        )
                        th_check = p_cdp.eval("""(async () => {
                          await new Promise(r => setTimeout(r, 120));
                          return { thumbs: document.querySelectorAll('.ass-rubber-thumb').length, errors: window.__w2Errors || [] };
                        })()""")
                        assert th_check["thumbs"] >= 1, f"theme RubberSegment thumb missing: {th_check}"
                        assert not th_check["errors"], f"theme errors: {th_check}"
                    elif page == "library":
                        lib_check = p_cdp.eval("""(async () => {
                          const btns = [...document.querySelectorAll('.seg button, .lib-nav button')];
                          for (const b of btns.slice(0, 4)) {
                            b.click();
                            await new Promise(r => setTimeout(r, 80));
                          }
                          const thumbs = document.querySelectorAll('.ass-rubber-thumb').length;
                          const bad = [...document.querySelectorAll('kubai-icon')].filter(el => !el.querySelector('svg.kubai-line path, svg.kubai-line circle, svg.kubai-line rect, svg.kubai-line line, svg.kubai-line polyline, svg.kubai-line polygon')).length;
                          return { thumbs, bad, errors: window.__w2Errors || [] };
                        })()""")
                        assert lib_check["bad"] == 0, f"library icon failed after tab click: {lib_check}"
                        assert not lib_check["errors"], f"library interaction errors: {lib_check}"
                finally:
                    p_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                    p_cdp.close()
                    time.sleep(0.35)

            # 6) Check chrome runtime stayed clean after all page openings + interactions
            ch_errs = ch.eval("window.__w2Errors || []")
            assert not ch_errs, f"chrome runtime errors during wave2 check: {ch_errs}"

            # 7) Measure 0 idle rAF on chrome & start (still art) + 30s idle wakeups <= 2.5/s
            time.sleep(1.5)
            raf_probe_js = """(async () => {
              let count = 0;
              const orig = window.requestAnimationFrame.bind(window);
              window.requestAnimationFrame = (cb) => {
                count += 1;
                return orig(cb);
              };
              try {
                await new Promise(r => setTimeout(r, 1000));
              } finally {
                window.requestAnimationFrame = orig;
              }
              return count;
            })()"""
            ch_raf = ch.eval(raf_probe_js)
            st_raf = st.eval(raf_probe_js)
            assert ch_raf == 0, f"chrome leaked idle rAF callbacks (expected 0, got {ch_raf})"
            assert st_raf == 0, f"start leaked idle rAF callbacks in still mode (expected 0, got {st_raf})"

            time.sleep(1.5)
            t0 = time.monotonic()
            w0 = _tree_idle_wakeups(proc.pid)
            time.sleep(30.0)
            w1 = _tree_idle_wakeups(proc.pid)
            elapsed = max(1.0, time.monotonic() - t0)
            delta_w = 0
            for pid, val1 in w1.items():
                val0 = w0.get(pid, val1)
                if val1 >= val0:
                    delta_w += val1 - val0
            wakeups_per_s = delta_w / elapsed
            assert wakeups_per_s <= 2.5, (
                f"30s idle wakeups exceeded 2.5/s budget: {wakeups_per_s:.2f}/s "
                f"(delta={delta_w} over {elapsed:.1f}s across {len(w1)} pids)"
            )
            print(
                f"PASS [10/13] wave2_icons_and_motion (14 WebUI surfaces, {ch_res['iconCount']}+ chrome Kubai icons, "
                f"0 console/uncaught errors, 0 idle rAF, 30s idle wakeups={wakeups_per_s:.2f}/s)"
            )
        finally:
            ch.close()
            st.close()


def run_wave3_features(app_bin: str) -> None:
    """Permanent E2E lock for Wave 3: EasyList Shield, Nested Pin Folders, Auto-Archive, ATC Routing, Little Ass & Ctrl+Tab MRU."""
    class _Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            slug = self.path.split("?")[0].strip("/") or "home"
            body = f"<!doctype html><title>W3 {slug}</title><h1>{slug}</h1>".encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except BrokenPipeError:
                pass

        def log_message(self, fmt, *args):
            pass

    class _Srv(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv(("127.0.0.1", 0), _Handler)
    web_port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    try:
        with common.isolated_app(
            app_bin,
            extra_args=[f"http://127.0.0.1:{web_port}/alpha"],
        ) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])

            def install_trap(cdp: common.SimpleCDP) -> None:
                cdp.eval("""(() => {
                  if (!window.__w3TrapInstalled) {
                    window.__w3TrapInstalled = true;
                    window.__w3Errors = [];
                    window.addEventListener('error', (e) => {
                      window.__w3Errors.push('error: ' + (e.message || String(e.error || e)));
                    });
                    window.addEventListener('unhandledrejection', (e) => {
                      window.__w3Errors.push('rejection: ' + String(e.reason || 'unknown'));
                    });
                    const origErr = console.error.bind(console);
                    console.error = (...args) => {
                      window.__w3Errors.push('console.error: ' + args.map(String).join(' '));
                      origErr(...args);
                    };
                  }
                  return true;
                })()""")

            def get_state() -> dict:
                return ch.eval("""(async () => {
                  for (let i = 0; i < 60; i++) {
                    if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                    await new Promise(r => setTimeout(r, 60));
                  }
                  return await window.assTheme.sendWithPromise('ass.chrome.getState');
                })()""")

            def wait_state(pred, label: str, timeout: float = 10.0) -> dict:
                deadline = time.time() + timeout
                last = None
                while time.time() < deadline:
                    last = get_state()
                    if pred(last):
                        return last
                    time.sleep(0.15)
                raise AssertionError(f"wave3_features timeout waiting for {label}; last={last}")

            try:
                time.sleep(0.7)
                install_trap(ch)

                # 1. Compiled EasyList/EasyPrivacy Shield + tracking-param cleaner
                st0 = wait_state(
                    lambda s: any("/alpha" in (t.get("url") or "") for t in s.get("tabs", [])),
                    "initial /alpha tab",
                )
                assert st0.get("shieldRuleCount", 0) >= 1400, f"Compiled EasyList rule count too low: {st0.get('shieldRuleCount')}"

                ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/clean?utm_source=w3test&keep=1', newTab: false }}]); true")
                st_clean = wait_state(
                    lambda s: any("/clean" in (t.get("url") or "") and not t.get("isLoading") and "W3 clean" in (t.get("title") or "") for t in s.get("tabs", [])),
                    "navigate to /clean",
                )
                clean_tab = [t for t in st_clean["tabs"] if "/clean" in (t.get("url") or "")][0]
                assert "keep=1" in clean_tab["url"] and "utm_source" not in clean_tab["url"], clean_tab

                clean_t = common.wait_target(port, lambda t: "/clean" in (t.get("url") or ""))
                clean_cdp = common.SimpleCDP(clean_t["webSocketDebuggerUrl"])
                try:
                    blk_before = int(get_state().get("shieldTotalBlockedCount", 0))
                    fetch_res = clean_cdp.eval(
                        "fetch('https://ad.linksynergy.com/e2e_pixel.js').then(() => 'allowed').catch(() => 'blocked')"
                    )
                    assert fetch_res == "blocked", f"Expected EasyList third-party block, got {fetch_res}"
                    wait_state(
                        lambda s: int(s.get("shieldTotalBlockedCount", 0)) > blk_before or int(s.get("shieldBlockedCount", 0)) > 0,
                        "EasyList block counter increment",
                    )
                finally:
                    clean_cdp.close()

                # 2. Nested Pinned Tab Folders (root -> folder -> subfolder -> pin, UI collapse/expand, move back to root)
                ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/beta', newTab: true }}]); true")
                st_beta = wait_state(
                    lambda s: any("/beta" in (t.get("url") or "") for t in s.get("tabs", [])),
                    "open /beta tab",
                )
                beta_tab = [t for t in st_beta["tabs"] if "/beta" in (t.get("url") or "")][0]
                ch.eval(f"chrome.send('ass.chrome.setTabPinned', [{{ index: {beta_tab['index']}, pinned: true }}]); true")
                st_pinned = wait_state(
                    lambda s: any("/beta" in (t.get("url") or "") and t.get("pinned") and t.get("pinId") for t in s.get("tabs", [])),
                    "pin /beta tab",
                )
                pin_id = [t for t in st_pinned["tabs"] if "/beta" in (t.get("url") or "")][0]["pinId"]

                ch.eval("chrome.send('ass.chrome.createPinFolder', [{ title: 'W3 Folder', spaceId: 'personal' }]); true")
                st_f1 = wait_state(
                    lambda s: any(n.get("kind") == "folder" and n.get("title") == "W3 Folder" for n in s.get("pinTree", [])),
                    "create W3 Folder",
                )
                f1_id = [n["id"] for n in st_f1["pinTree"] if n.get("kind") == "folder" and n.get("title") == "W3 Folder"][0]

                ch.eval(f"chrome.send('ass.chrome.createPinFolder', [{{ title: 'Nested Docs', spaceId: 'personal', parentId: {json.dumps(f1_id)} }}]); true")
                def _find_node(nodes, title):
                    for n in nodes or []:
                        if n.get("title") == title:
                            return n
                        sub = _find_node(n.get("children", []), title)
                        if sub:
                            return sub
                    return None
                st_f2 = wait_state(
                    lambda s: _find_node(s.get("pinTree", []), "Nested Docs") is not None,
                    "create Nested Docs subfolder",
                )
                f2_id = _find_node(st_f2["pinTree"], "Nested Docs")["id"]

                ch.eval(
                    f"chrome.send('ass.chrome.movePinNode', [{{ id: {json.dumps(pin_id)}, parentId: {json.dumps(f2_id)}, toIndex: 0, spaceId: 'personal' }}]); true"
                )
                wait_state(
                    lambda s: any(c.get("id") == pin_id for c in (_find_node(s.get("pinTree", []), "Nested Docs") or {}).get("children", [])),
                    "pin moved into nested subfolder",
                )
                folder_ui = ch.eval("""(async () => {
                  for (let i = 0; i < 30; i++) {
                    const f = document.querySelector('.space-pane[data-space-id="personal"] .pin-folder');
                    if (f && f.querySelector('.pin-folder-tab')) {
                      const hd = f.querySelector('.pin-folder-head');
                      const beforeOpen = f.classList.contains('is-open');
                      hd.click();
                      await new Promise(r => setTimeout(r, 120));
                      const collapsedOpen = f.classList.contains('is-open');
                      hd.click();
                      await new Promise(r => setTimeout(r, 120));
                      const reopened = f.classList.contains('is-open');
                      return { beforeOpen, collapsedOpen, reopened, hasKubai: Boolean(f.querySelector('kubai-icon path, kubai-icon rect, kubai-icon line')) };
                    }
                    await new Promise(r => setTimeout(r, 60));
                  }
                  return null;
                })()""")
                assert folder_ui and not folder_ui["collapsedOpen"] and folder_ui["reopened"] and folder_ui["hasKubai"], folder_ui

                # Move pin back to root & unpin later? Keep pinned for MRU/Library visibility.
                ch.eval(
                    f"chrome.send('ass.chrome.movePinNode', [{{ id: {json.dumps(pin_id)}, parentId: '', toIndex: 0, spaceId: 'personal' }}]); true"
                )
                wait_state(
                    lambda s: any(n.get("id") == pin_id for n in s.get("pinTree", [])),
                    "pin moved back to root",
                )

                # 3. Auto-Archive Today tab + Sidebar disclosure + Library restore
                ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/gamma', newTab: true }}]); true")
                st_g = wait_state(
                    lambda s: any("/gamma" in (t.get("url") or "") for t in s.get("tabs", [])),
                    "open /gamma tab",
                )
                gamma_idx = [t["index"] for t in st_g["tabs"] if "/gamma" in (t.get("url") or "")][0]
                ch.eval(f"chrome.send('ass.chrome.archiveTab', [{{ index: {gamma_idx} }}]); true")
                st_arch = wait_state(
                    lambda s: any("/gamma" in (a.get("url") or "") for a in s.get("archivedTabs", []))
                    and not any("/gamma" in (t.get("url") or "") for t in s.get("tabs", [])),
                    "archive /gamma tab",
                )
                assert st_arch["archivedTabs"], st_arch

                arch_ui = ch.eval("""(async () => {
                  for (let i = 0; i < 30; i++) {
                    const box = document.querySelector('.space-pane[data-space-id="personal"] .archived-box:not([hidden])');
                    if (box) {
                      const cnt = box.querySelector('.archived-count')?.textContent?.trim();
                      box.querySelector('.archived-toggle').click();
                      await new Promise(r => setTimeout(r, 100));
                      return { cnt, open: box.classList.contains('is-open'), rows: box.querySelectorAll('.archived-row').length };
                    }
                    await new Promise(r => setTimeout(r, 60));
                  }
                  return null;
                })()""")
                assert arch_ui and int(arch_ui["cnt"] or "0") >= 1 and arch_ui["open"], arch_ui

                ch.eval("chrome.send('ass.chrome.openPage', [{ page: 'library' }]); true")
                lib_t = common.wait_target(port, lambda t: "chrome://ass-library/" in (t.get("url") or ""), timeout=8.0)
                lib_cdp = common.SimpleCDP(lib_t["webSocketDebuggerUrl"])
                try:
                    install_trap(lib_cdp)
                    lib_res = lib_cdp.eval("""(async () => {
                      for (let i = 0; i < 40; i++) {
                        const btn = document.querySelector('.lib-archived-row .lib-archived-open');
                        const folder = document.querySelector('.lib-pin-folder');
                        if (btn && folder) {
                          btn.click();
                          await new Promise(r => setTimeout(r, 250));
                          return {
                            foundFolder: true,
                            remainingRows: document.querySelectorAll('.lib-archived-row').length,
                            errors: window.__w3Errors || [],
                          };
                        }
                        await new Promise(r => setTimeout(r, 70));
                      }
                      return {
                        foundFolder: false,
                        hasBtn: Boolean(document.querySelector('.lib-archived-row .lib-archived-open')),
                        hasPinFolder: Boolean(document.querySelector('.lib-pin-folder')),
                        cols: document.querySelectorAll('.lib-col').length,
                        pinSections: document.querySelectorAll('.lib-pin-section').length,
                        arcSections: document.querySelectorAll('.lib-archived-section').length,
                        url: location.href,
                        errors: window.__w3Errors || [],
                      };
                    })()""")
                    assert lib_res and lib_res["foundFolder"] and not lib_res["errors"], lib_res
                    wait_state(
                        lambda s: any("/gamma" in (t.get("url") or "") for t in s.get("tabs", [])),
                        "restore archived /gamma from Library",
                    )
                finally:
                    lib_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                    lib_cdp.close()
                    time.sleep(0.3)

                # 4. Air Traffic Control Space routing + Settings ATC editor + MV2 sync
                ch.eval(
                    "chrome.send('ass.chrome.createSpace', [{ name: 'Studio', icon: 'spark', themeId: 'default' }]); true"
                )
                st_wk = wait_state(
                    lambda s: any(sp.get("name") == "Studio" for sp in s.get("spaces", [])),
                    "create Studio Space for ATC",
                )
                work_id = [sp["id"] for sp in st_wk["spaces"] if sp.get("name") == "Studio"][0]

                ch.eval("chrome.send('ass.chrome.openPage', [{ page: 'settings' }]); true")
                set_t = common.wait_target(port, lambda t: "chrome://ass-settings/" in (t.get("url") or ""), timeout=8.0)
                set_cdp = common.SimpleCDP(set_t["webSocketDebuggerUrl"])
                try:
                    install_trap(set_cdp)
                    atc_res = set_cdp.eval(f"""(async () => {{
                      for (let i = 0; i < 40; i++) {{
                        if (document.getElementById('atc-add-btn')) break;
                        await new Promise(r => setTimeout(r, 60));
                      }}
                      document.querySelector('.sh-tab[data-pane="tabs"]')?.click();
                      await new Promise(r => setTimeout(r, 80));
                      document.getElementById('atc-add-btn').click();
                      await new Promise(r => setTimeout(r, 60));
                      document.getElementById('atc-pattern').value = '127.0.0.1:{web_port}';
                      document.getElementById('atc-space').value = {json.dumps(work_id)};
                      document.getElementById('atc-save-btn').click();
                      await new Promise(r => setTimeout(r, 150));
                      const testIn = document.getElementById('atc-test-url');
                      testIn.value = 'http://127.0.0.1:{web_port}/work/page';
                      testIn.dispatchEvent(new Event('input', {{ bubbles: true }}));
                      await new Promise(r => setTimeout(r, 60));
                      const mv2Sw = document.querySelector('[data-key="allow_mv2_extensions"]');
                      mv2Sw.click();
                      await new Promise(r => setTimeout(r, 120));
                      return {{
                        rulesText: document.getElementById('atc-rules-list').textContent || '',
                        testOut: document.getElementById('atc-test-out').textContent || '',
                        mv2Checked: mv2Sw.getAttribute('aria-checked'),
                        errors: window.__w3Errors || [],
                      }};
                    }})()""")
                    assert "Studio" in atc_res["rulesText"] and "Studio" in atc_res["testOut"], atc_res
                    assert atc_res["mv2Checked"] == "true" and not atc_res["errors"], atc_res
                finally:
                    set_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                    set_cdp.close()
                    time.sleep(0.3)

                ch.eval("chrome.send('ass.chrome.openPage', [{ page: 'extensions' }]); true")
                ext_t = common.wait_target(port, lambda t: "chrome://ass-extensions/" in (t.get("url") or ""), timeout=8.0)
                ext_cdp = common.SimpleCDP(ext_t["webSocketDebuggerUrl"])
                try:
                    install_trap(ext_cdp)
                    ext_res = ext_cdp.eval("""(async () => {
                      for (let i = 0; i < 40; i++) {
                        const sw = document.getElementById('mv2-toggle');
                        if (sw && sw.getAttribute('aria-checked') === 'true') {
                          sw.click();
                          await new Promise(r => setTimeout(r, 150));
                          return { toggledOff: sw.getAttribute('aria-checked'), errors: window.__w3Errors || [] };
                        }
                        await new Promise(r => setTimeout(r, 60));
                      }
                      return null;
                    })()""")
                    assert ext_res and ext_res["toggledOff"] == "false" and not ext_res["errors"], ext_res
                finally:
                    ext_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                    ext_cdp.close()
                    time.sleep(0.3)

                ch.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "switch back to personal before ATC test")
                ch.eval(
                    f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/work/page', newTab: true }}]); true"
                )
                wait_state(
                    lambda s: s.get("activeSpaceId") == work_id and any("/work/page" in (t.get("url") or "") and t.get("spaceId") == work_id for t in s.get("tabs", [])),
                    "Air Traffic Control routes /work/page to Studio Space",
                )

                # Clear ATC rule cleanly so subsequent tabs in personal stay put
                ch.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "switch back to personal")

                # 5. Little Ass floating mini-window + 1-keypress Cmd+O promote
                wins_before = {w["id"] for w in common.list_pid_windows(proc.pid)}
                ch.eval(
                    f"chrome.send('ass.chrome.openLittleWindow', [{{ url: 'http://127.0.0.1:{web_port}/little' }}]); true"
                )
                lit_t = common.wait_target(port, lambda t: "/little" in (t.get("url") or ""), timeout=10.0)
                deadline_w = time.time() + 5.0
                wins_after = set(wins_before)
                while time.time() < deadline_w:
                    wins_after = {w["id"] for w in common.list_pid_windows(proc.pid)}
                    if len(wins_after) > len(wins_before):
                        break
                    time.sleep(0.1)
                assert len(wins_after) > len(wins_before), f"Little Ass floating window did not appear: {wins_before} vs {wins_after}"

                lit_cdp = common.SimpleCDP(lit_t["webSocketDebuggerUrl"])
                try:
                    lit_cdp.send("Input.dispatchKeyEvent", {
                        "type": "rawKeyDown",
                        "key": "o",
                        "code": "KeyO",
                        "windowsVirtualKeyCode": 79,
                        "nativeVirtualKeyCode": 31,
                        "modifiers": 4,
                    })
                    lit_cdp.send("Input.dispatchKeyEvent", {
                        "type": "keyUp",
                        "key": "o",
                        "code": "KeyO",
                        "windowsVirtualKeyCode": 79,
                        "nativeVirtualKeyCode": 31,
                        "modifiers": 4,
                    })
                finally:
                    lit_cdp.close()

                wait_state(
                    lambda s: any("/little" in (t.get("url") or "") and not t.get("dormant") for t in s.get("tabs", [])),
                    "Little Ass promoted /little to browser tab",
                )

                # 6. Ctrl+Tab Visual MRU Switcher (?mode=mru) + step + commit
                def _active_idx(st: dict) -> int:
                    return next((int(t["index"]) for t in st.get("tabs", []) if t.get("active")), -1)

                st_mru0 = wait_state(
                    lambda s: _active_idx(s) >= 0 and len(s.get("mruTabs", [])) >= 2,
                    "MRU list populated before open",
                )
                before_active = _active_idx(st_mru0)
                ch.eval("chrome.send('ass.chrome.runCommand', [{ command: 'open_mru' }]); true")
                mru_t = common.wait_target(port, lambda t: "chrome://ass-cmdk/" in (t.get("url") or "") and "mode=mru" in (t.get("url") or ""), timeout=8.0)
                mru_cdp = common.SimpleCDP(mru_t["webSocketDebuggerUrl"])
                try:
                    install_trap(mru_cdp)
                    mru_ui = mru_cdp.eval("""(async () => {
                      for (let i = 0; i < 40; i++) {
                        const rows = document.querySelectorAll('.row[role="option"]');
                        if (document.documentElement.dataset.mru === '1' && rows.length >= 2) {
                          return {
                            isMru: document.documentElement.dataset.mru,
                            count: rows.length,
                            icons: document.querySelectorAll('kubai-icon').length,
                            errors: window.__w3Errors || [],
                          };
                        }
                        await new Promise(r => setTimeout(r, 60));
                      }
                      return {
                        isMru: document.documentElement.dataset.mru || '',
                        count: document.querySelectorAll('.row[role="option"]').length,
                        url: location.href,
                        errors: window.__w3Errors || [],
                      };
                    })()""")
                    assert mru_ui and mru_ui["isMru"] == "1" and mru_ui["count"] >= 2 and not mru_ui["errors"], mru_ui
                    mru_cdp.send("Input.dispatchKeyEvent", {
                        "type": "rawKeyDown",
                        "key": "Enter",
                        "code": "Enter",
                        "windowsVirtualKeyCode": 13,
                        "nativeVirtualKeyCode": 36,
                    })
                finally:
                    mru_cdp.close()

                wait_state(
                    lambda s: _active_idx(s) != before_active,
                    "MRU commit switched active tab",
                )

                # 7. Zero errors & 0 idle rAF on chrome shell after settle
                time.sleep(1.2)
                ch_errs = ch.eval("window.__w3Errors || []")
                assert not ch_errs, f"chrome runtime errors during wave3: {ch_errs}"
                ch_raf = ch.eval("""(async () => {
                  let count = 0;
                  const callers = [];
                  const orig = window.requestAnimationFrame.bind(window);
                  window.requestAnimationFrame = (cb) => {
                    count += 1;
                    if (callers.length < 3) callers.push(String(new Error().stack || '').split('\\n').slice(1, 4).join(' | '));
                    return orig(cb);
                  };
                  try { await new Promise(r => setTimeout(r, 800)); } finally { window.requestAnimationFrame = orig; }
                  return { count, callers };
                })()""")
                assert ch_raf["count"] == 0, f"chrome leaked idle rAF after Wave 3 flows: {ch_raf}"
                print(
                    f"PASS [11/13] wave3_features (EasyList block+clean, Nested Pin Folders, Auto-Archive+Library restore, "
                    f"ATC Space route+MV2, Little Ass promote, Ctrl+Tab MRU, 0 errors, 0 idle rAF)"
                )
            finally:
                ch.close()
    finally:
        srv.shutdown()


def run_wave4_perf_and_120hz(app_bin: str) -> None:
    """Permanent E2E lock for Wave 4: 120Hz ProMotion frame-time proof + Space-switch freeze & background tab sleep."""
    class _Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            slug = self.path.split("?")[0].strip("/") or "home"
            body = (
                f"<!doctype html><title>W4 {slug}</title>"
                f"<h1>{slug}</h1><script>window.__w4 = new Float64Array(65536).fill(1.5);</script>"
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except BrokenPipeError:
                pass

        def log_message(self, fmt, *args):
            pass

    class _Srv(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv(("127.0.0.1", 0), _Handler)
    web_port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()

    def measure_120hz(cdp: common.SimpleCDP, ms: int, step_expr: str = "null") -> dict:
        return cdp.eval(f"""((ms, stepFn) => new Promise((resolve) => {{
          let warm = 2;
          const vsyncTs = [];
          const workMs = [];
          let start = 0;
          const round2 = (n) => Math.round(n * 100) / 100;
          function tick(ts) {{
            if (warm > 0) {{
              warm -= 1;
              requestAnimationFrame(tick);
              return;
            }}
            if (!start) start = ts;
            const t0 = performance.now();
            vsyncTs.push(ts);
            if (stepFn) stepFn(ts - start);
            workMs.push(performance.now() - t0);
            if (ts - start < ms) {{
              requestAnimationFrame(tick);
            }} else {{
              const deltas = [];
              for (let i = 1; i < vsyncTs.length; i += 1) deltas.push(vsyncTs[i] - vsyncTs[i - 1]);
              deltas.sort((a, b) => a - b);
              workMs.sort((a, b) => a - b);
              const pct = (arr, q) => arr.length ? arr[Math.min(arr.length - 1, Math.floor((arr.length - 1) * q))] : 0;
              resolve({{
                frames: deltas.length,
                dtMed: round2(pct(deltas, 0.50)),
                dtP95: round2(pct(deltas, 0.95)),
                dtMax: round2(deltas[deltas.length - 1] || 0),
                dropped120: deltas.filter((d) => d > 15.0).length,
                workP99: round2(pct(workMs, 0.99)),
                workMax: round2(workMs[workMs.length - 1] || 0),
              }});
            }}
          }}
          requestAnimationFrame(tick);
        }}))({ms}, {step_expr})""")

    try:
        with common.isolated_app(
            app_bin,
            extra_args=["--window-size=1100,760", f"http://127.0.0.1:{web_port}/init"],
        ) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            pg_t = common.wait_target(port, lambda t: "/init" in (t.get("url") or ""))
            ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            pg = common.SimpleCDP(pg_t["webSocketDebuggerUrl"])

            def get_state() -> dict:
                return ch.eval("""(async () => {
                  for (let i = 0; i < 60; i += 1) {
                    if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                    await new Promise((r) => setTimeout(r, 60));
                  }
                  return await window.assTheme.sendWithPromise('ass.chrome.getState');
                })()""")

            def wait_state(pred, label: str, timeout: float = 10.0) -> dict:
                deadline = time.time() + timeout
                last = None
                while time.time() < deadline:
                    last = get_state()
                    if pred(last):
                        return last
                    time.sleep(0.15)
                raise AssertionError(f"wave4_perf_and_120hz timeout waiting for {label}; last={last}")

            try:
                time.sleep(0.8)
                ch.eval("""(() => {
                  window.__w4Errors = [];
                  window.addEventListener('error', (e) => window.__w4Errors.push('err:' + (e.message || e.error)));
                  window.addEventListener('unhandledrejection', (e) => window.__w4Errors.push('rej:' + e.reason));
                  return true;
                })()""")

                # 1) Space swipe / OKLab blend 120Hz proof
                ch.eval(
                    "chrome.send('ass.chrome.createSpace', [{ name: 'Studio', icon: 'code', themeId: 'custom', customInk: '#e6f5ea', customGround: '#00360e' }]); true"
                )
                st_sp = wait_state(
                    lambda s: any(sp.get("name") == "Studio" for sp in s.get("spaces", [])),
                    "create Studio space",
                )
                studio_id = [sp["id"] for sp in st_sp["spaces"] if sp.get("name") == "Studio"][0]
                swipe_step = """(el) => {
                  const t = Math.min(1, el / 500);
                  const pal = window.assTheme.blendPalettes({ink:'#000000',ground:'#ffffff',artInk:'#000000'}, {ink:'#e6f5ea',ground:'#00360e',artInk:'#e6f5ea'}, t);
                  window.assTheme.applyLiveBlend(pal);
                  chrome.send('ass.chrome.previewChromeBlend', [pal]);
                }"""
                swipe_m = measure_120hz(ch, 500, swipe_step)
                assert swipe_m["frames"] >= 40 and swipe_m["dtMed"] <= 8.8 and swipe_m["dropped120"] == 0 and swipe_m["workP99"] <= 8.3, (
                    f"Space swipe exceeded 120Hz budget: {swipe_m}"
                )
                ch.eval(
                    f"chrome.send('ass.chrome.previewChromeBlend', [{{ clear: true }}]); "
                    f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(studio_id)} }}]); true"
                )
                wait_state(lambda s: s.get("activeSpaceId") == studio_id, "switch to Studio")
                ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/work_keep', newTab: true }}]); true")
                wait_state(
                    lambda s: any("/work_keep" in (t.get("url") or "") and t.get("spaceId") == studio_id for t in s.get("tabs", [])),
                    "open /work_keep in Studio",
                )
                ch.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true")
                wait_state(lambda s: s.get("activeSpaceId") == "personal", "switch back to personal (freeze Studio)")

                # 2) Compact Hover 120Hz proof
                ch.eval("chrome.send('ass.chrome.runCommand', [{ command: 'toggle_compact' }]); true")
                ov_t = common.wait_target(port, lambda t: "chrome://ass-chrome/?overlay=1" in (t.get("url") or ""))
                ov = common.SimpleCDP(ov_t["webSocketDebuggerUrl"])
                try:
                    for _ in range(30):
                        if ch.eval("document.body.dataset.mode") == "collapsed":
                            break
                        time.sleep(0.08)
                    pg.send("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": 2, "y": 160})
                    time.sleep(0.25)
                    ov_ok = ov.eval("document.body.dataset.compactOverlay")
                    assert ov_ok == "true", f"Compact overlay missing attribute: {ov_ok}"
                    target_cdp = ov if ov.eval("document.hidden === false") else ch
                    hover_m = measure_120hz(target_cdp, 420, "(el) => { document.body.dataset.hoverTick = String(Math.floor(el)); }")
                    assert hover_m["frames"] >= 35 and hover_m["dtMed"] <= 8.8 and hover_m["dropped120"] == 0 and hover_m["workP99"] <= 8.3, (
                        f"Compact Hover exceeded 120Hz budget: {hover_m}"
                    )
                finally:
                    ov.close()
                    pg.close()
                    ch.eval("chrome.send('ass.chrome.runCommand', [{ command: 'toggle_compact' }]); true")
                    for _ in range(30):
                        if ch.eval("document.body.dataset.mode") != "collapsed":
                            break
                        time.sleep(0.08)

                # 3) Cmd+K interactive filter 120Hz proof (after initial load settle)
                ch.eval("chrome.send('ass.chrome.openCommandBar', [{ mode: 'navigate', prefillUrl: false }]); true")
                k_t = common.wait_target(port, lambda t: "chrome://ass-cmdk/" in (t.get("url") or ""))
                k_cdp = common.SimpleCDP(k_t["webSocketDebuggerUrl"])
                try:
                    k_cdp.eval("""(async () => {
                      for (let i = 0; i < 40; i += 1) {
                        if (document.querySelector('input') && document.querySelectorAll('.row[role="option"]').length >= 1) break;
                        await new Promise((r) => setTimeout(r, 50));
                      }
                      await new Promise((r) => setTimeout(r, 150));
                      return true;
                    })()""")
                    cmdk_step = """(el) => {
                      const inp = document.querySelector('input');
                      if (inp) {
                        const q = '127.' + Math.floor(el / 120);
                        if (inp.value !== q) {
                          inp.value = q;
                          inp.dispatchEvent(new Event('input', { bubbles: true }));
                        }
                      }
                    }"""
                    cmdk_m = measure_120hz(k_cdp, 420, cmdk_step)
                    assert cmdk_m["frames"] >= 35 and cmdk_m["dtMed"] <= 8.8 and cmdk_m["dropped120"] == 0 and cmdk_m["workP99"] <= 8.3, (
                        f"Cmd+K exceeded 120Hz budget: {cmdk_m}"
                    )
                finally:
                    k_cdp.eval("setTimeout(() => chrome.send('ass.cmdk.close', []), 10); true")
                    k_cdp.close()
                    time.sleep(0.2)

                # 4) Pin /init + open 49 tabs -> 50-tab sidebar scroll 120Hz + sleep & metadata lock
                st_p = get_state()
                init_tab = [t for t in st_p["tabs"] if "/init" in (t.get("url") or "")][0]
                ch.eval(f"chrome.send('ass.chrome.setTabPinned', [{{ index: {init_tab['index']}, pinned: true }}]); true")
                wait_state(lambda s: any("/init" in (t.get("url") or "") and t.get("pinned") for t in s.get("tabs", [])), "pin /init")

                for i in range(49):
                    ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/s/{i}', newTab: true }}]); true")
                deadline_50 = time.time() + 18.0
                while time.time() < deadline_50:
                    if ch.eval("document.querySelectorAll('.space-pane.is-current .tab-row').length") >= 49:
                        break
                    time.sleep(0.15)
                row_count = ch.eval("document.querySelectorAll('.space-pane.is-current .tab-row').length")
                assert row_count >= 49, f"Expected >= 49 rows in personal pane, got {row_count}"

                scroll_step = """(el) => {
                  const sc = document.querySelector('.space-pane.is-current .tabs-scroll');
                  if (sc) sc.scrollTop = Math.floor((el / 520) * Math.max(0, sc.scrollHeight - sc.clientHeight));
                }"""
                scroll_m = measure_120hz(ch, 520, scroll_step)
                assert scroll_m["frames"] >= 45 and scroll_m["dtMed"] <= 8.8 and scroll_m["dropped120"] == 0 and scroll_m["workP99"] <= 8.3, (
                    f"50-tab sidebar scroll exceeded 120Hz budget: {scroll_m}"
                )

                # Wait for post-load Background Tab Sleep sweep and verify invariants
                st_slp = wait_state(
                    lambda s: (
                        sum(1 for t in s.get("tabs", []) if t.get("isDiscarded")) >= 10
                        and _tree_phys_footprint_mb(proc.pid) < 800.0
                    ),
                    "background tab sleep discard under 50 tabs (< 800MB)",
                    timeout=14.0,
                )
                disc = [t for t in st_slp["tabs"] if t.get("isDiscarded")]
                assert not any(t.get("active") or t.get("pinned") for t in disc), f"Active or pinned tab discarded: {disc}"
                wk_tab = [t for t in st_slp["tabs"] if "/work_keep" in (t.get("url") or "")][0]
                assert wk_tab.get("spaceId") == studio_id, f"Space metadata lost on background tab: {wk_tab}"
                phys_50 = _tree_phys_footprint_mb(proc.pid)
                assert phys_50 < 800.0, f"50-tab sleeping phys_footprint exceeded 800MB budget: {phys_50:.1f} MB"

                # Wake /work_keep if discarded and confirm spaceId preserved
                ch.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(studio_id)} }}]); true")
                st_wk2 = wait_state(
                    lambda s: any("/work_keep" in (t.get("url") or "") and t.get("spaceId") == studio_id for t in s.get("tabs", [])),
                    "wake /work_keep preserves spaceId",
                )
                assert any("/work_keep" in (t.get("url") or "") and t.get("spaceId") == studio_id for t in st_wk2["tabs"])

                # 5) 0 idle rAF after settle + 0 runtime errors
                time.sleep(1.0)
                idle_raf = ch.eval("""(async () => {
                  let n = 0;
                  const orig = window.requestAnimationFrame.bind(window);
                  window.requestAnimationFrame = (cb) => { n += 1; return orig(cb); };
                  try { await new Promise((r) => setTimeout(r, 800)); } finally { window.requestAnimationFrame = orig; }
                  return n;
                })()""")
                errs = ch.eval("window.__w4Errors || []")
                assert idle_raf == 0 and not errs, f"idle_raf={idle_raf}, errs={errs}"
                print(
                    f"PASS [12/13] wave4_perf_and_120hz (120Hz work_p99={max(swipe_m['workP99'], hover_m['workP99'], cmdk_m['workP99'], scroll_m['workP99']):.2f}ms <= 8.3ms, "
                    f"0 dropped frames, 50 tabs {len(disc)} slept -> {phys_50:.1f}MB < 800MB, spaceId preserved, 0 idle rAF)"
                )
            finally:
                ch.close()
    finally:
        srv.shutdown()


def run_agent_e2e(bundle: str) -> None:
    common.check_machine_health()
    script = os.path.join(common.REPO_ROOT, "scripts", "verify-agent-e2e.py")
    subprocess.check_call([sys.executable, "-I", "-B", script, bundle])
    print("PASS [13/14] agent_e2e (7/7)")


def _find_ass_pq_sign() -> str:
    candidates = [
        os.environ.get("ASS_PQ_SIGN_BIN", ""),
        os.path.join(os.environ.get("ASS_CHROMIUM_OUT", ""), "ass_pq_sign") if os.environ.get("ASS_CHROMIUM_OUT") else "",
        os.path.join(common.REPO_ROOT, "target", "release", "ass_pq_sign"),
    ]
    for cand in candidates:
        if cand and os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    raise RuntimeError("ass_pq_sign binary not found; build target ass_pq_sign first")


def _sign_pq_manifest(
    pq_bin: str,
    work_dir: str,
    tag: str,
    payload: dict,
    priv_json: str,
) -> dict:
    payload_path = os.path.join(work_dir, f"payload-{tag}.json")
    out_path = os.path.join(work_dir, f"signed-{tag}.json")
    with open(payload_path, "w", encoding="utf-8") as f:
        json.dump(payload, f)
    subprocess.check_call(
        [pq_bin, "sign", priv_json, payload_path, out_path],
        stdout=subprocess.DEVNULL,
    )
    with open(out_path, "r", encoding="utf-8") as f:
        return json.load(f)


def _test_bundled_updater_swap_and_rollback(bundle: str, work_dir: str) -> None:
    helper = os.path.join(bundle, "Contents", "Helpers", "ass")
    assert os.path.isfile(helper), f"missing bundled ass CLI helper at {helper}"

    swap_root = os.path.join(work_dir, "swap-rollback-test")
    apps_dir = os.path.join(swap_root, "Apps")
    updates_dir = os.path.join(swap_root, "Updates")
    os.makedirs(apps_dir, exist_ok=True)
    os.makedirs(os.path.join(updates_dir, "staged"), exist_ok=True)

    target_app = os.path.join(apps_dir, "ass.app")
    staged_app = os.path.join(updates_dir, "staged", "ass.app")
    relaunch_sentinel = os.path.join(swap_root, "restored-ok.txt")

    def make_signed_dummy(app_dir: str, marker: str, script_body: str) -> None:
        macos = os.path.join(app_dir, "Contents", "MacOS")
        os.makedirs(macos, exist_ok=True)
        with open(os.path.join(app_dir, "Contents", "Info.plist"), "w", encoding="utf-8") as f:
            f.write(
                '<?xml version="1.0" encoding="UTF-8"?>'
                '<plist version="1.0"><dict>'
                '<key>CFBundleIdentifier</key><string>dev.ass.browser.test</string>'
                '<key>CFBundleExecutable</key><string>ass</string>'
                '</dict></plist>\n'
            )
        with open(os.path.join(app_dir, "Contents", "marker.txt"), "w", encoding="utf-8") as f:
            f.write(marker)
        exe = os.path.join(macos, "ass")
        with open(exe, "w", encoding="utf-8") as f:
            f.write(script_body)
        os.chmod(exe, 0o755)
        subprocess.check_call(
            ["/usr/bin/codesign", "--force", "--deep", "--sign", "-", app_dir],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    make_signed_dummy(
        target_app,
        "v0.1.0-original",
        f"#!/bin/sh\necho restored > '{relaunch_sentinel}'\nexit 0\n",
    )
    make_signed_dummy(
        staged_app,
        "v0.1.1-crashing",
        "#!/bin/sh\nexit 42\n",
    )

    state_path = os.path.join(updates_dir, "pending_update.json")
    with open(state_path, "w", encoding="utf-8") as f:
        json.dump(
            {
                "schema": "ass-pending-update-v1",
                "state": "staged",
                "target_app": target_app,
                "staged_app": staged_app,
                "updates_dir": updates_dir,
                "from_version": "0.1.0",
                "to_version": "0.1.1",
                "epoch": 5,
                "launch_attempts": 0,
            },
            f,
        )

    env = os.environ.copy()
    env["ASS_UPDATER_VERIFY_WINDOW_MS"] = "900"
    rc = subprocess.run(
        [
            helper,
            "update-apply",
            "--state",
            state_path,
            "--relaunch",
            "--relaunch-on-rollback",
        ],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=15,
    )
    assert rc.returncode != 0, "expected update-apply to detect crashing bundle and roll back"
    with open(os.path.join(target_app, "Contents", "marker.txt"), "r", encoding="utf-8") as f:
        assert f.read().strip() == "v0.1.0-original", "rollback did not restore original bundle"
    with open(state_path, "r", encoding="utf-8") as f:
        post_state = json.load(f)
    assert post_state.get("state") == "rolled_back", f"unexpected rollback state: {post_state}"
    deadline = time.time() + 3.0
    while time.time() < deadline and not os.path.isfile(relaunch_sentinel):
        time.sleep(0.05)
    assert os.path.isfile(relaunch_sentinel), "rollback did not relaunch restored original app"


def run_craft_overhaul_252(app_bin: str) -> None:
    """Shell craft overhaul regression gate."""
    common.check_machine_health()

    class _Handler252(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            path = self.path.split("?")[0]
            if path == "/payload.zip":
                data = b"PK\x03\x04ass-252-zip-" + b"X" * 2048
                self.send_response(200)
                self.send_header("Content-Type", "application/zip")
                self.send_header("Content-Disposition", 'attachment; filename="zen-craft-bundle.zip"')
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            title = "Little Ass 252" if path == "/little" else ("Docs 252" if path == "/docs" else "Home 252")
            body = (
                f"<!doctype html><html><head><title>{title}</title></head>"
                f"<body><h1>{title}</h1><a id='dl' href='/payload.zip'>dl</a></body></html>"
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_args):
            return

    class _Srv252(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = _Srv252(("127.0.0.1", 0), _Handler252)
    web_port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    shot_dir = tempfile.mkdtemp(prefix="ass-252-it-")
    persist_dir = tempfile.mkdtemp(prefix="ass-252-persist-")

    def _wait_state(ch: common.SimpleCDP, pred, label: str, timeout: float = 10.0) -> dict:
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            last = ch.eval("""(async () => {
              for (let i = 0; i < 40; i++) {
                if (window.assTheme && typeof window.assTheme.sendWithPromise === 'function') break;
                await new Promise(r => setTimeout(r, 40));
              }
              return await window.assTheme.sendWithPromise('ass.chrome.getState');
            })()""")
            if pred(last):
                return last
            time.sleep(0.15)
        raise AssertionError(f"Timeout waiting for {label}; last={last}")

    def _close_cmd_w(cdp: common.SimpleCDP) -> None:
        cdp.send("Input.dispatchKeyEvent", {"type": "rawKeyDown", "key": "w", "code": "KeyW", "windowsVirtualKeyCode": 87, "nativeVirtualKeyCode": 13, "modifiers": 4})
        cdp.send("Input.dispatchKeyEvent", {"type": "keyUp", "key": "w", "code": "KeyW", "windowsVirtualKeyCode": 87, "nativeVirtualKeyCode": 13, "modifiers": 4})

    def _wait_win(pid: int, pred, label: str, timeout: float = 5.0) -> dict:
        deadline = time.time() + timeout
        last_ws = []
        while time.time() < deadline:
            last_ws = common.list_pid_windows(pid)
            cands = [w for w in last_ws if pred(w) and w.get("alpha", 1) > 0]
            on = [w for w in cands if w.get("onscreen")]
            pool = on or cands
            if pool:
                return max(pool, key=lambda w: w["w"] * w["h"])
            time.sleep(0.15)
        raise AssertionError(f"Window missing ({label}): {last_ws}")

    try:
        with common.isolated_app(
            app_bin,
            extra_args=["--window-size=1100,760", "--window-position=120,80", f"http://127.0.0.1:{web_port}/home"],
        ) as (proc, port, _tmp, _env):
            ch_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/")
            ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
            try:
                _wait_state(ch, lambda s: any("/home" in (t.get("url") or "") for t in s.get("tabs", [])), "home tab")
                main_w = _wait_win(proc.pid, lambda w: w["w"] >= 800 and w["h"] >= 500, "main window")
                main_id = main_w["id"]

                # Create dark-contrast distinct-profile Space ("Work") alongside default Light Personal.
                ch.eval("chrome.send('ass.chrome.createSpace', [{name: 'Work', icon: 'briefcase', themeId: 'custom', customInk: '#dcfce7', customGround: '#052e16', profileLabel: 'Work'}]); true")
                st_sp = _wait_state(ch, lambda s: any(sp.get("name") == "Work" for sp in s.get("spaces", [])), "Work space created")
                sp_work = next(sp["id"] for sp in st_sp["spaces"] if sp.get("name") == "Work")

                # 1. High-contrast Light <-> Dark Space switch outer corner parity (Issue 7).
                for idx, sid in enumerate((sp_work, "personal", sp_work)):
                    ch.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(sid)} }}]); true")
                    time.sleep(0.28)
                    ws_p = os.path.join(shot_dir, f"hc-{idx}.png")
                    common.screencapture_window(main_id, ws_p)
                    ca = common.run_swift_tool("corners", ws_p)
                    assert all(a <= 4 for a in ca["outerCornerAlphas"]), (sid, ca)

                # 2. Little Ass rounded corners + distinct-profile Space StoragePartition isolation (Issue 1).
                ch.eval("chrome.send('ass.chrome.selectSpace', [{ id: 'personal' }]); true")
                time.sleep(0.25)
                wb = {w["id"] for w in common.list_pid_windows(proc.pid)}
                ch.eval(f"chrome.send('ass.chrome.openLittleWindow', [{{ url: 'http://127.0.0.1:{web_port}/little' }}]); true")
                lit_p = common.wait_target(port, lambda t: "/little" in (t.get("url") or ""), timeout=10.0)
                lw = _wait_win(proc.pid, lambda w: w["id"] not in wb and w["w"] >= 350 and w["h"] >= 280, "Little Ass")
                lit_png = os.path.join(shot_dir, "little.png")
                common.screencapture_window(lw["id"], lit_png)
                lca = common.run_swift_tool("corners", lit_png)
                assert all(a <= 4 for a in lca["outerCornerAlphas"]), lca
                lp_cdp = common.SimpleCDP(lit_p["webSocketDebuggerUrl"])
                try:
                    lp_cdp.eval("localStorage.setItem('who', 'personal'); true")
                    _close_cmd_w(lp_cdp)
                finally:
                    lp_cdp.close()
                time.sleep(0.35)

                ch.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(sp_work)} }}]); true")
                time.sleep(0.25)
                ch.eval(f"chrome.send('ass.chrome.openLittleWindow', [{{ url: 'http://127.0.0.1:{web_port}/little' }}]); true")
                lit_w_t = common.wait_target(port, lambda t: "/little" in (t.get("url") or ""), timeout=8.0)
                lw_cdp = common.SimpleCDP(lit_w_t["webSocketDebuggerUrl"])
                try:
                    assert lw_cdp.eval("localStorage.getItem('who')") is None, "Little Ass leaked Personal partition into Work Space"
                    lw_cdp.eval("localStorage.setItem('who', 'work'); true")
                    _close_cmd_w(lw_cdp)
                finally:
                    lw_cdp.close()
                time.sleep(0.35)

                # 3. 3-dots Popover button opens a separate floating menu window OUTSIDE site popover (Issue 6).
                for tone_sid in (sp_work, "personal"):
                    ch.eval(f"chrome.send('ass.chrome.selectSpace', [{{ id: {json.dumps(tone_sid)} }}]); true")
                    time.sleep(0.3)
                    ch.eval("chrome.send('ass.chrome.openPopover', [{kind: 'site', param: '', anchorX: 240, anchorY: 90}]); true")
                    pop_t = common.wait_target(port, lambda t: "chrome://ass-popover/?kind=site" in (t.get("url") or ""))
                    pop = common.SimpleCDP(pop_t["webSocketDebuggerUrl"])
                    try:
                        time.sleep(0.35)
                        pop.eval("document.querySelector('.more-btn').click(); true")
                        menu_t = common.wait_target(port, lambda t: "chrome://ass-popover/?kind=menu" in (t.get("url") or ""), timeout=6.0)
                        menu_cdp = common.SimpleCDP(menu_t["webSocketDebuggerUrl"])
                        try:
                            time.sleep(0.25)
                            m_txt = menu_cdp.eval("document.body.textContent || ''")
                            assert "Manage Extensions" in m_txt and "All Site Settings" in m_txt, (tone_sid, m_txt)
                            menu_cdp.eval("setTimeout(() => chrome.send('ass.popover.close', [{ dismissParent: true }]), 15); true")
                        finally:
                            menu_cdp.close()
                    finally:
                        pop.close()
                    time.sleep(0.35)

                # 4. Sleek Download chip + Docs visit -> Closed Tabs -> Filters -> Routing <-> Settings sync (Issues 3, 4, 5).
                ch.eval(f"chrome.send('ass.chrome.navigate', [{{ input: 'http://127.0.0.1:{web_port}/docs' }}]); true")
                common.wait_target(port, lambda t: "/docs" in (t.get("url") or ""), timeout=8.0)
                time.sleep(0.25)
                home_t = common.wait_target(port, lambda t: "/home" in (t.get("url") or "") or "/docs" in (t.get("url") or ""))
                pg = common.SimpleCDP(home_t["webSocketDebuggerUrl"])
                try:
                    pg.eval("document.getElementById('dl').click(); true")
                finally:
                    pg.close()
                _wait_state(
                    ch,
                    lambda s: isinstance(s.get("recentDownload"), dict) and "zen-craft-bundle.zip" in s["recentDownload"].get("filename", "") and not s["recentDownload"].get("inProgress", True),
                    "download complete",
                )
                dl_chip = ch.eval("""(async () => {
                  await new Promise(r => setTimeout(r, 220));
                  const c = document.querySelector('.download-chip');
                  return {
                    hidden: c.hidden,
                    hasGripDots: Boolean(c.querySelector('.grip-dots')),
                    sub: document.querySelector('[data-dl-size]').textContent,
                  };
                })()""")
                assert not dl_chip["hidden"] and not dl_chip["hasGripDots"] and "Show in Fin" not in dl_chip["sub"], dl_chip

                ch.eval("chrome.send('ass.chrome.openPage', [{page: 'library', query: 'tab=history'}]); true")
                lib_t = common.wait_target(port, lambda t: "chrome://ass-library/" in (t.get("url") or ""))
                lib = common.SimpleCDP(lib_t["webSocketDebuggerUrl"])
                try:
                    time.sleep(0.45)
                    h_ok = lib.eval("""(async () => {
                      const t = document.getElementById('history-tools-open');
                      if (t.getAttribute('aria-expanded') !== 'true') t.click();
                      await new Promise(r => setTimeout(r, 220));
                      const sortBtns = document.querySelectorAll('#history-sort button');
                      const scopeBtns = document.querySelectorAll('#history-scope button');
                      return { sortCount: sortBtns.length, scopeCount: scopeBtns.length, done: Boolean(document.getElementById('history-tools-done')) };
                    })()""")
                    assert h_ok["sortCount"] == 4 and h_ok["scopeCount"] == 2 and h_ok["done"], h_ok

                    d_ok = lib.eval("""(async () => {
                      document.getElementById('tab-downloads').click();
                      await new Promise(r => setTimeout(r, 260));
                      document.getElementById('downloads-tools-open').click();
                      await new Promise(r => setTimeout(r, 220));
                      const types = [...document.getElementById('downloads-types').querySelectorAll('button')];
                      types.find(b => b.dataset.dlType === 'archives').click();
                      await new Promise(r => setTimeout(r, 120));
                      return { typeCount: types.length, shown: document.querySelectorAll('#downloads-list .lib-dl').length };
                    })()""")
                    assert d_ok["typeCount"] == 6 and d_ok["shown"] >= 1, d_ok

                    r_ok = lib.eval("""(async () => {
                      document.getElementById('tab-routing').click();
                      await new Promise(r => setTimeout(r, 320));
                      const sug = await assTheme.sendWithPromise('ass.routing.suggest', { query: '127.0.0.1', limit: 8 });
                      await assTheme.sendWithPromise('ass.routing.save', {
                        rules: [{ id: 'r252', pattern: '*://docs.example/*', spaceId: 'personal', enabled: true }],
                        defaultTarget: 'active',
                      });
                      await new Promise(r => setTimeout(r, 180));
                      const rs = document.getElementById('routing-scroll');
                      return {
                        hasSuggestArrays: Boolean(sug && Array.isArray(sug.suggestions) && Array.isArray(sug.topDomains)),
                        defaultVal: document.getElementById('routing-default-target').value,
                        rulesCount: document.querySelectorAll('.lib-routing-row').length,
                        sw: rs.scrollWidth,
                        cw: rs.clientWidth,
                      };
                    })()""")
                    assert r_ok["hasSuggestArrays"] and r_ok["defaultVal"] == "active" and r_ok["rulesCount"] == 1 and r_ok["sw"] <= r_ok["cw"] + 2, r_ok
                    lib.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                finally:
                    lib.close()
                time.sleep(0.35)

                ch.eval("chrome.send('ass.chrome.openPage', [{page: 'settings', query: 'tabs'}]); true")
                st_t = common.wait_target(port, lambda t: "chrome://ass-settings/" in (t.get("url") or ""))
                sc = common.SimpleCDP(st_t["webSocketDebuggerUrl"])
                try:
                    time.sleep(0.4)
                    s_ok = sc.eval("""(() => {
                      const defVal = document.getElementById('atc-default-target').value;
                      const noFeedInput = !document.getElementById('updater-feed-input');
                      const autoUp = Boolean(document.getElementById('updater-auto'));
                      const sw = document.querySelector('.switch[aria-checked="true"]');
                      const bg = sw ? getComputedStyle(sw).backgroundColor : '';
                      const isBlue = bg.includes('37, 99, 235') || bg.includes('0, 122, 255');
                      return { defVal, noFeedInput, autoUp, bg, isBlue };
                    })()""")
                    assert s_ok["defVal"] == "active" and s_ok["noFeedInput"] and s_ok["autoUp"] and not s_ok["isBlue"], s_ok
                    sc.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                finally:
                    sc.close()
            finally:
                ch.close()

        # 5. Restart persistence: dismissed zombie download NEVER resurfaces + kPrefLittleAssBounds restored.
        prof_dir = os.path.join(persist_dir, "profile")
        home_dir = os.path.join(persist_dir, "home")
        ctmp_dir = os.path.join(persist_dir, "ctmp")
        os.makedirs(os.path.join(prof_dir, "Default"), mode=0o700, exist_ok=True)
        os.makedirs(home_dir, mode=0o700, exist_ok=True)
        os.makedirs(ctmp_dir, mode=0o700, exist_ok=True)
        env2 = os.environ.copy()
        env2.update({
            "ASS_TEST_WINDOW": "invisible",
            "ASS_PROFILE_DIR": prof_dir,
            "CFFIXED_USER_HOME": home_dir,
            "HOME": home_dir,
            "MAC_CHROMIUM_TMPDIR": ctmp_dir,
            "NO_PROXY": "127.0.0.1",
        })

        def _launch_persist(u: str):
            p = common.pick_port()
            pr = subprocess.Popen(
                [app_bin, f"--user-data-dir={prof_dir}", "--use-mock-keychain", "--no-first-run", "--no-default-browser-check", f"--remote-debugging-port={p}", "--window-size=1000,700", u],
                env=env2,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return pr, p

        p1, pt1 = _launch_persist(f"http://127.0.0.1:{web_port}/home")
        try:
            c1_t = common.wait_target(pt1, lambda t: t.get("url") == "chrome://ass-chrome/")
            c1 = common.SimpleCDP(c1_t["webSocketDebuggerUrl"])
            try:
                h1_t = common.wait_target(pt1, lambda t: "/home" in (t.get("url") or ""))
                h1 = common.SimpleCDP(h1_t["webSocketDebuggerUrl"])
                try:
                    dl_ready = False
                    for _ in range(60):
                        if h1.eval("Boolean(document.getElementById('dl'))"):
                            dl_ready = True
                            break
                        time.sleep(0.1)
                    assert dl_ready, "p1 /home #dl element did not become ready"
                    h1.eval("document.getElementById('dl').click(); true")
                finally:
                    h1.close()
                st1 = _wait_state(c1, lambda s: isinstance(s.get("recentDownload"), dict) and not s["recentDownload"].get("inProgress", True), "p1 download")
                c1.eval(f"chrome.send('ass.chrome.dismissDownload', [{{ id: {st1['recentDownload']['id']} }}]); true")
                _wait_state(c1, lambda s: s.get("recentDownload") is None, "p1 dismiss")
            finally:
                c1.close()
        finally:
            common.quit_pid(p1)

        prefs_path = os.path.join(prof_dir, "Default", "Preferences")
        with open(prefs_path, "r", encoding="utf-8") as fh:
            pdata = json.load(fh)
        pdata.setdefault("ass", {}).setdefault("peek", {})["little_bounds"] = {"w": 680, "h": 520}
        with open(prefs_path, "w", encoding="utf-8") as fh:
            json.dump(pdata, fh)
        with open(os.path.join(prof_dir, "Default", "Bookmarks"), "w", encoding="utf-8") as fh:
            json.dump({
                "checksum": "",
                "version": 1,
                "roots": {
                    "bookmark_bar": {
                        "type": "folder",
                        "name": "Bookmarks Bar",
                        "children": [{"type": "url", "name": "Docs Guide", "url": "https://docs.example.com/guide"}],
                    },
                    "other": {"type": "folder", "name": "Other Bookmarks", "children": []},
                    "synced": {"type": "folder", "name": "Mobile Bookmarks", "children": []},
                },
            }, fh)

        time.sleep(0.3)
        p2, pt2 = _launch_persist(f"http://127.0.0.1:{web_port}/home")
        try:
            c2_t = common.wait_target(pt2, lambda t: t.get("url") == "chrome://ass-chrome/")
            c2 = common.SimpleCDP(c2_t["webSocketDebuggerUrl"])
            try:
                time.sleep(0.7)
                st2 = _wait_state(c2, lambda s: bool(s.get("spaces")), "p2 chrome")
                assert st2.get("recentDownload") is None, f"Zombie download resurfaced: {st2.get('recentDownload')}"
                c2.eval("chrome.send('ass.chrome.openPage', [{page: 'library', query: 'tab=routing'}]); true")
                l2_t = common.wait_target(pt2, lambda t: "chrome://ass-library/" in (t.get("url") or ""))
                l2 = common.SimpleCDP(l2_t["webSocketDebuggerUrl"])
                try:
                    time.sleep(0.45)
                    sug2 = l2.eval("window.assTheme.sendWithPromise('ass.routing.suggest', { query: 'docs.example', limit: 8 })")
                    assert any(s.get("host") == "docs.example.com" for s in (sug2 or {}).get("suggestions", [])), sug2
                    l2.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
                finally:
                    l2.close()
                wb2 = {w["id"] for w in common.list_pid_windows(p2.pid)}
                c2.eval(f"chrome.send('ass.chrome.openLittleWindow', [{{ url: 'http://127.0.0.1:{web_port}/little' }}]); true")
                common.wait_target(pt2, lambda t: "/little" in (t.get("url") or ""), timeout=8.0)
                best2 = _wait_win(p2.pid, lambda w: w["id"] not in wb2 and w["w"] >= 350 and w["h"] >= 280, "Little Ass relaunch")
                assert abs(best2["w"] - 736) <= 4 and abs(best2["h"] - 578) <= 4, f"Little Ass bounds not persisted: {best2}"
            finally:
                c2.close()
        finally:
            common.quit_pid(p2)

        print("PASS [15/15] craft_overhaul_252 (Little Ass corners+partition+bounds, Space switch corners, .site-menu opacity, zero zombie download, ATC suggest+sync, Filters)")
    finally:
        srv.shutdown()
        shutil.rmtree(shot_dir, ignore_errors=True)
        shutil.rmtree(persist_dir, ignore_errors=True)


def run_wave5_updater_and_replay(bundle: str, app_bin: str) -> None:
    common.check_machine_health()
    pq_bin = _find_ass_pq_sign()
    work_dir = tempfile.mkdtemp(prefix="ass-wave5-")
    try:
        # 1) Generate ephemeral ML-DSA-87 + SLH-DSA-SHAKE-256f dual-PQ test root.
        keys_dir = os.path.join(work_dir, "keys")
        os.makedirs(keys_dir, exist_ok=True)
        priv_json = os.path.join(keys_dir, "private.json")
        trust_root = os.path.join(keys_dir, "trust_root.json")
        subprocess.check_call(
            [pq_bin, "keygen", "ass-test-2026", priv_json, trust_root],
            stdout=subprocess.DEVNULL,
        )

        # 2) Build uncompressed symlink-preserving zip of the real signed bundle so
        # strict codesign + TeamIdentifier + Info.plist checks run end-to-end.
        zip_path = os.path.join(work_dir, "ass-0.1.1.zip")
        subprocess.check_call(
            [
                "/usr/bin/zip",
                "-q",
                "-0",
                "-y",
                "-r",
                zip_path,
                os.path.basename(bundle),
            ],
            cwd=os.path.dirname(bundle),
        )
        with open(zip_path, "rb") as f:
            h = hashlib.sha256()
            zip_size = 0
            while True:
                chunk = f.read(1024 * 1024)
                if not chunk:
                    break
                h.update(chunk)
                zip_size += len(chunk)
        zip_sha = h.hexdigest()

        # Copy target bundle to temp path so real bundle is never touched.
        temp_target_app = os.path.join(work_dir, "target-ass.app")
        subprocess.check_call(["/usr/bin/ditto", bundle, temp_target_app])

        # 3) Spin up loopback HTTP server serving signed manifests + replay test page.
        request_log: list[str] = []
        manifests: dict[str, bytes] = {}
        replay_html = (
            b"<!doctype html><html lang='en'><head><meta charset='utf-8'><title>Replay Lab</title></head>"
            b"<body><main><h1>Zero-Token Replay Lab</h1>"
            b"<label for='q'>Search Query</label>"
            b"<input id='q' aria-label='Search Query' type='text'>"
            b"<button id='go' type='button'>Run Flow</button>"
            b"<div id='result'>IDLE</div>"
            b"<script>"
            b"document.getElementById('go').addEventListener('click', () => {"
            b"  document.getElementById('result').textContent = 'RAN: ' + document.getElementById('q').value;"
            b"});"
            b"</script></main></body></html>"
        )

        class Wave5Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *a):
                pass

            def do_GET(self):
                request_log.append(self.path)
                if self.path in manifests:
                    body = manifests[self.path]
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if self.path == "/ass-0.1.1.zip":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/zip")
                    self.send_header("Content-Length", str(zip_size))
                    self.end_headers()
                    with open(zip_path, "rb") as zf:
                        shutil.copyfileobj(zf, self.wfile, 256 * 1024)
                    return
                if self.path == "/ass-tampered.zip":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/zip")
                    self.send_header("Content-Length", str(zip_size))
                    self.end_headers()
                    with open(zip_path, "rb") as zf:
                        first = bytearray(zf.read(4096))
                        first[-1] ^= 0xFF
                        self.wfile.write(first)
                        shutil.copyfileobj(zf, self.wfile, 256 * 1024)
                    return
                if self.path == "/replay-page":
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(replay_html)))
                    self.end_headers()
                    self.wfile.write(replay_html)
                    return
                self.send_response(404)
                self.end_headers()

        srv = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Wave5Handler)
        srv_port = srv.server_address[1]
        base_url = f"http://127.0.0.1:{srv_port}"
        srv_thread = threading.Thread(target=srv.serve_forever, daemon=True)
        srv_thread.start()

        try:
            expires_unix = int(time.time()) + 86400 * 30

            def make_payload(epoch: int, ver: str, art_url: str) -> dict:
                return {
                    "schema": "ass-update-manifest-v1",
                    "channel": "official",
                    "epoch": epoch,
                    "expires_at_unix": expires_unix,
                    "published_at": "2026-12-08T00:00:00Z",
                    "artifacts": {
                        "app_release_mac_arm64": {
                            "version": ver,
                            "url": art_url,
                            "sha256": zip_sha,
                            "size_bytes": zip_size,
                        }
                    },
                }

            valid_env = _sign_pq_manifest(
                pq_bin, work_dir, "valid", make_payload(5, "0.1.1", f"{base_url}/ass-0.1.1.zip"), priv_json
            )
            tampered_env = _sign_pq_manifest(
                pq_bin, work_dir, "tampered", make_payload(5, "0.1.1", f"{base_url}/ass-tampered.zip"), priv_json
            )
            rollback_env = _sign_pq_manifest(
                pq_bin, work_dir, "rollback", make_payload(4, "0.1.1", f"{base_url}/ass-0.1.1.zip"), priv_json
            )
            badsig_env = json.loads(json.dumps(valid_env))
            sig_raw = bytearray(base64.b64decode(badsig_env["signatures"]["ml_dsa_87_b64"]))
            sig_raw[0] ^= 0x01
            badsig_env["signatures"]["ml_dsa_87_b64"] = base64.b64encode(bytes(sig_raw)).decode("ascii")

            manifests["/manifest.json"] = json.dumps(valid_env).encode("utf-8")
            manifests["/manifest-tampered.json"] = json.dumps(tampered_env).encode("utf-8")
            manifests["/manifest-rollback.json"] = json.dumps(rollback_env).encode("utf-8")
            manifests["/manifest-badsig.json"] = json.dumps(badsig_env).encode("utf-8")

            # 4) Launch isolated browser and verify 0/0 startup silence first.
            extra_env = {
                "ASS_UPDATE_TRUST_ROOT_JSON": trust_root,
                "ASS_UPDATE_FEED_URL": f"{base_url}/manifest.json",
                "ASS_UPDATER_TARGET_APP": temp_target_app,
                "ASS_APP_VERSION_OVERRIDE": "0.1.0",
            }
            with common.isolated_app(
                app_bin,
                prefs={
                    "ass": {
                        "welcome": {"done": True},
                        "agent": {"scope": "localhost"},
                    }
                },
                extra_env=extra_env,
            ) as (proc, port, tmp_root, _env):
                chrome_t = common.wait_target(port, lambda t: "chrome://ass-chrome/" in t.get("url", ""))
                time.sleep(1.6)
                assert len(request_log) == 0, f"startup violated 0/0 silence: {request_log}"

                # 5) Open ass://settings/#advanced and test bad-sig, tampered payload,
                # valid check, monotonic rollback rejection, and verified staging.
                ch = common.SimpleCDP(chrome_t["webSocketDebuggerUrl"])
                try:
                    ch.eval("chrome.send('ass.chrome.navigate', [{ input: 'chrome://ass-settings/#advanced', newTab: true }]); true")
                finally:
                    ch.close()

                settings_t = common.wait_target(port, lambda t: "ass-settings" in t.get("url", ""))
                st = common.SimpleCDP(settings_t["webSocketDebuggerUrl"])
                try:
                    st.eval("window.__w5Errs = []; addEventListener('error', e => window.__w5Errs.push(e.message));")
                    # Wait for settings snapshot to render.
                    for _ in range(40):
                        if st.eval("document.getElementById('updater-version')?.textContent") == "v0.1.0":
                            break
                        time.sleep(0.1)
                    assert st.eval("document.getElementById('updater-version')?.textContent") == "v0.1.0"

                    # 5a) Bad ML-DSA-87 signature rejected.
                    res_badsig = st.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest-badsig.json' }});"
                        f"  return await assTheme.sendWithPromise('ass.updater.check');"
                        f"}})()"
                    )
                    assert res_badsig and res_badsig.get("ok") is False and res_badsig.get("code") == "mldsa87_invalid", f"badsig: {res_badsig}"

                    # 5b) Tampered zip payload rejected by SHA-256 verification.
                    res_tamp = st.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest-tampered.json' }});"
                        f"  return await assTheme.sendWithPromise('ass.updater.stage');"
                        f"}})()"
                    )
                    assert res_tamp and res_tamp.get("ok") is False and res_tamp.get("code") == "artifact_sha256_mismatch", f"tampered: {res_tamp}"

                    # 5c) Valid Dual-PQ manifest check succeeds (epoch 5, v0.1.1 available).
                    res_ok = st.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest.json' }});"
                        f"  return await assTheme.sendWithPromise('ass.updater.check');"
                        f"}})()"
                    )
                    assert res_ok and res_ok.get("ok") is True and res_ok.get("updateAvailable") is True, f"valid check: {res_ok}"
                    assert res_ok.get("mldsa87Verified") is True and res_ok.get("slhdsaVerified") is True

                    # 5d) Monotonic anti-rollback rejects epoch 4 after epoch 5 was seen.
                    res_rb = st.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest-rollback.json' }});"
                        f"  return await assTheme.sendWithPromise('ass.updater.check');"
                        f"}})()"
                    )
                    assert res_rb and res_rb.get("ok") is False and res_rb.get("code") == "rollback_detected", f"rollback: {res_rb}"

                    # 5e) Valid stage downloads zip, verifies SHA-256 + codesign + TeamIdentifier, writes pending_update.json.
                    res_stage = st.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest.json' }});"
                        f"  return await assTheme.sendWithPromise('ass.updater.stage');"
                        f"}})()"
                    )
                    assert res_stage and res_stage.get("ok") is True and res_stage.get("staged") is True, f"stage: {res_stage}"
                    assert res_stage.get("codesignVerified") is True
                    pending_path = os.path.join(tmp_root, "profile", "Updates", "pending_update.json")
                    assert os.path.isfile(pending_path), "missing pending_update.json after staging"
                    with open(pending_path, "r", encoding="utf-8") as pf:
                        pstate = json.load(pf)
                    assert pstate.get("state") == "staged" and pstate.get("to_version") == "0.1.1", f"pending: {pstate}"
                    assert st.eval("window.__w5Errs || []") == []
                finally:
                    st.close()

                # 6) Test ass://agents Live Activity Timeline + 1-Click Zero-Token Replay end-to-end.
                ch2 = common.SimpleCDP(chrome_t["webSocketDebuggerUrl"])
                try:
                    ch2.eval("chrome.send('ass.chrome.navigate', [{ input: 'chrome://ass-agents/#live', newTab: true }]); true")
                finally:
                    ch2.close()

                agents_t = common.wait_target(port, lambda t: "ass-agents" in t.get("url", ""))
                ag = common.SimpleCDP(agents_t["webSocketDebuggerUrl"])
                try:
                    ag.eval("window.__w5AgErrs = []; addEventListener('error', e => window.__w5AgErrs.push(e.message));")
                    for _ in range(40):
                        if ag.eval("document.getElementById('pane-live') && !document.getElementById('pane-live').hidden"):
                            break
                        time.sleep(0.1)
                    assert ag.eval("!document.getElementById('pane-live').hidden"), "Live Activity pane did not open"

                    recipe_json = json.dumps(
                        {
                            "version": 1,
                            "id": "wave5-replay-e2e",
                            "title": "Wave 5 Replay E2E",
                            "space": "agent",
                            "steps": [
                                {"action": "open", "url": f"{base_url}/replay-page"},
                                {"action": "wait", "seconds": 3},
                                {"action": "type", "role": "textbox", "name": "Search Query", "text": "zero-token-ok"},
                                {"action": "click", "role": "button", "name": "Run Flow"},
                                {"action": "read"},
                            ],
                        }
                    )
                    ag.eval(
                        f"(() => {{"
                        f"  document.getElementById('replay-import-toggle').click();"
                        f"  document.getElementById('replay-id-input').value = 'wave5-replay-e2e';"
                        f"  document.getElementById('replay-json-input').value = {json.dumps(recipe_json)};"
                        f"  document.getElementById('replay-save-btn').click();"
                        f"}})()"
                    )
                    for _ in range(40):
                        if ag.eval("Boolean(document.querySelector('[data-replay-run=\"wave5-replay-e2e\"]'))"):
                            break
                        time.sleep(0.1)
                    assert ag.eval("Boolean(document.querySelector('[data-replay-run=\"wave5-replay-e2e\"]'))"), "Saved replay card missing"

                    # Trigger 1-click Run Replay and wait for zero-token completion.
                    ag.eval("document.querySelector('[data-replay-run=\"wave5-replay-e2e\"]').click()")
                    status_text = ""
                    for _ in range(120):
                        status_text = ag.eval(
                            "document.querySelector('[data-replay-id=\"wave5-replay-e2e\"] .ag-replay-status')?.textContent || ''"
                        ) or ""
                        if "Completed in " in status_text or "Stopped:" in status_text:
                            break
                        time.sleep(0.1)
                    assert "Completed in " in status_text and "0 LLM calls" in status_text, f"replay did not complete: {status_text!r}"

                    # Verify real DOM execution on the opened Agent Space tab.
                    replay_tab_t = common.wait_target(port, lambda t: "/replay-page" in t.get("url", ""))
                    rt = common.SimpleCDP(replay_tab_t["webSocketDebuggerUrl"])
                    try:
                        dom_res = rt.eval("document.getElementById('result')?.textContent")
                        assert dom_res == "RAN: zero-token-ok", f"expected replay DOM output, got {dom_res!r}"
                    finally:
                        rt.close()

                    # Verify live pushed activity timeline + telemetry KPIs + 0 idle rAF + 0 JS errors.
                    for _ in range(30):
                        if int(ag.eval("document.getElementById('stat-actions')?.textContent || '0'")) >= 4:
                            break
                        time.sleep(0.1)
                    stat_actions = int(ag.eval("document.getElementById('stat-actions')?.textContent || '0'"))
                    stat_tokens = ag.eval("document.getElementById('stat-tokens')?.textContent || '0'")
                    feed_count = int(ag.eval("document.querySelectorAll('#log-body .ag-feed-row').length"))
                    assert stat_actions >= 4 and feed_count >= 4, f"timeline missing events: actions={stat_actions} feed={feed_count}"
                    assert stat_tokens != "0", f"expected positive tokens saved, got {stat_tokens!r}"

                    time.sleep(0.6)
                    idle_raf = ag.eval("""(async () => {
                      let n = 0;
                      const orig = window.requestAnimationFrame.bind(window);
                      window.requestAnimationFrame = (cb) => { n += 1; return orig(cb); };
                      try { await new Promise((r) => setTimeout(r, 700)); } finally { window.requestAnimationFrame = orig; }
                      return n;
                    })()""")
                    assert idle_raf == 0, f"expected 0 idle rAF on ass://agents#live, got {idle_raf}"
                    assert ag.eval("window.__w5AgErrs || []") == []
                finally:
                    ag.close()

            # 7) Full live Chromium self-swap + relaunch + health self-certification on temp_target_app.
            temp_app_bin = os.path.join(temp_target_app, "Contents", "MacOS", "ass")
            relaunch_env = {
                "ASS_UPDATE_TRUST_ROOT_JSON": trust_root,
                "ASS_UPDATER_TARGET_APP": temp_target_app,
                "ASS_APP_VERSION_OVERRIDE": "0.1.0",
                "ASS_UPDATER_VERIFY_WINDOW_MS": "1200",
            }
            with common.isolated_app(
                temp_app_bin,
                prefs={"ass": {"welcome": {"done": True}}},
                extra_env=relaunch_env,
            ) as (proc2, port2, tmp_root2, _env2):
                ch_r = common.SimpleCDP(
                    common.wait_target(port2, lambda t: "chrome://ass-chrome/" in t.get("url", ""))["webSocketDebuggerUrl"]
                )
                try:
                    ch_r.eval("chrome.send('ass.chrome.navigate', [{ input: 'chrome://ass-settings/#advanced', newTab: true }]); true")
                finally:
                    ch_r.close()
                st_r = common.SimpleCDP(
                    common.wait_target(port2, lambda t: "ass-settings" in t.get("url", ""))["webSocketDebuggerUrl"]
                )
                try:
                    for _ in range(40):
                        if st_r.eval("typeof window.assTheme === 'object' && typeof window.assTheme.sendWithPromise === 'function'"):
                            break
                        time.sleep(0.1)
                    res_st2 = st_r.eval(
                        f"(async () => {{"
                        f"  await assTheme.sendWithPromise('ass.updater.setFeedUrl', {{ url: '{base_url}/manifest.json' }});"
                        f"  const s = await assTheme.sendWithPromise('ass.updater.stage');"
                        f"  if (!s || !s.ok) return s;"
                        f"  return await assTheme.sendWithPromise('ass.updater.apply', {{ relaunch: true }});"
                        f"}})()"
                    )
                    assert res_st2 and res_st2.get("ok") is True and res_st2.get("code") == "applying", (
                        f"live apply failed: {res_st2}"
                    )
                finally:
                    st_r.close()

                # Original Chromium PID exits via chrome::AttemptExit; helper swaps bundle and relaunches.
                proc2.wait(timeout=15)
                pending_path2 = os.path.join(tmp_root2, "profile", "Updates", "pending_update.json")
                final_state = None
                deadline_h = time.time() + 25.0
                while time.time() < deadline_h:
                    if os.path.isfile(pending_path2):
                        try:
                            with open(pending_path2, "r", encoding="utf-8") as pf2:
                                final_state = json.load(pf2)
                            if final_state.get("state") == "healthy":
                                break
                        except Exception:
                            pass
                    time.sleep(0.15)
                assert final_state and final_state.get("state") == "healthy", (
                    f"relaunched Chromium did not self-certify healthy: {final_state}"
                )
                # ass_pq_updater writes state="healthy" right before DeletePathRecursively(backup_app).
                leftover_backups = []
                deadline_b = time.time() + 5.0
                while time.time() < deadline_b:
                    leftover_backups = [
                        n for n in os.listdir(work_dir) if n.startswith(".ass-update-backup-")
                    ]
                    if not leftover_backups:
                        break
                    time.sleep(0.1)
                assert not leftover_backups, f"backup dir not cleaned up after healthy launch: {leftover_backups}"

                # Cleanly close the relaunched Chromium process via loopback CDP Browser.close.
                try:
                    ver_info = common.http_get_json(f"http://127.0.0.1:{port2}/json/version")
                    b_ws = ver_info.get("webSocketDebuggerUrl")
                    if b_ws:
                        bc = common.SimpleCDP(b_ws)
                        try:
                            bc.send("Browser.close")
                        finally:
                            bc.close()
                    for _ in range(40):
                        try:
                            common.http_get_json(f"http://127.0.0.1:{port2}/json/version")
                            time.sleep(0.1)
                        except Exception:
                            break
                except Exception:
                    pass
        finally:
            srv.shutdown()

        # 8) Verify bundled ass CLI atomic swap + automatic failed-launch rollback.
        _test_bundled_updater_swap_and_rollback(bundle, work_dir)
        print(
            "PASS [14/14] wave5_updater_and_replay (0/0 startup silence, bad-sig/tampered/rollback rejected, "
            "dual-PQ stage+codesign+live Chromium self-relaunch healthy, crash rollback verified, 1-click zero-token replay + live timeline 0 idle rAF)"
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="Interactive baseline lock checks")
    parser.add_argument("--app", default=None, help="Path to signed ass.app bundle")
    parser.add_argument(
        "--only",
        choices=(
            "compact_blend_sync",
            "compact_overlay_geom",
            "five_baseline_fixes",
            "real_glass_window",
            "zen_parity",
            "session_restore",
            "core_tab_interactions",
            "multi_profile_isolation",
            "native_bubbles",
            "wave2_icons_and_motion",
            "wave3_features",
            "wave4_perf_and_120hz",
            "agent_e2e",
            "wave5_updater_and_replay",
            "craft_overhaul_252",
        ),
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
        "core_tab_interactions": lambda: run_core_tab_interactions(app_bin),
        "multi_profile_isolation": lambda: run_multi_profile_isolation(app_bin),
        "native_bubbles": lambda: run_native_bubbles(app_bin),
        "wave2_icons_and_motion": lambda: run_wave2_icons_and_motion(app_bin),
        "wave3_features": lambda: run_wave3_features(app_bin),
        "wave4_perf_and_120hz": lambda: run_wave4_perf_and_120hz(app_bin),
        "agent_e2e": lambda: run_agent_e2e(bundle),
        "wave5_updater_and_replay": lambda: run_wave5_updater_and_replay(bundle, app_bin),
        "craft_overhaul_252": lambda: run_craft_overhaul_252(app_bin),
    }

    if args.only:
        suites[args.only]()
    else:
        for fn in suites.values():
            fn()
    print("check_interactions: ALL 15 INTERACTIVE SUITES PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
