#!/usr/bin/env python3
"""Pixel and geometry baseline lock across Light and Dark Ass browser surfaces."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
import tempfile
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import common  # noqa: E402

# CompactHoverOverlay padding constants matching ass_sidebar_view.cc
PAD_X = 26
PAD_TOP = 12
PAD_BOTTOM = 34
COLLAPSED_BAR_H = 38

THEMES = {
    "light": {"ink": "#000000", "ground": "#ffffff"},
    "dark": {"ink": "#ffffff", "ground": "#000000"},
}

# Seed 3 Spaces + 2 Profiles for visual-lock captures so existing golden PNGs
# remain locked while production new profiles start with 1 default Space.
MULTI_SPACE_PREFS = {
    "ass": {
        "spaces": {
            "list": json.dumps([
                {
                    "id": "personal",
                    "name": "Personal",
                    "icon": "circle",
                    "profileLabel": "Personal",
                    "themeId": "inherit",
                    "allowAgents": False,
                },
                {
                    "id": "work",
                    "name": "Work",
                    "icon": "briefcase",
                    "profileLabel": "Work",
                    "themeId": "inherit",
                    "allowAgents": False,
                },
                {
                    "id": "research",
                    "name": "Research",
                    "icon": "spark",
                    "profileLabel": "Personal",
                    "themeId": "inherit",
                    "allowAgents": False,
                },
            ])
        },
        "profiles": {"list": json.dumps(["Personal", "Work"])},
    }
}

# Surface pixel-diff budgets (max fraction of differing pixels with channel delta > 3).
# Static CDP surfaces are deterministic (0.05% ceiling); WindowServer glass allows 0.25%.
DIFF_BUDGET_CDP = 0.05
DIFF_BUDGET_WS = 0.25


def freeze_animations(cdp: common.SimpleCDP) -> None:
    cdp.eval(
        """(() => {
          for (const a of document.getAnimations()) {
            if (typeof CSSTransition !== 'undefined' && a instanceof CSSTransition) {
              a.finish();
              continue;
            }
            a.pause();
            a.currentTime = 0;
          }
          return true;
        })()"""
    )


def wait_chrome_mode(cdp: common.SimpleCDP, expected: str, timeout: float = 5.0) -> None:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if cdp.eval("document.body.dataset.mode") == expected:
            return
        time.sleep(0.08)
    raise AssertionError(f"Timed out waiting for chrome mode={expected!r}")


def find_onscreen_window(pid: int, exclude_ids: set[int], min_w: int = 180, min_h: int = 80) -> dict:
    deadline = time.time() + 6.0
    while time.time() < deadline:
        wins = common.list_pid_windows(pid)
        cands = [
            w for w in wins
            if w["id"] not in exclude_ids and w["onscreen"] and w["w"] >= min_w and w["h"] >= min_h
        ]
        if cands:
            return max(cands, key=lambda w: w["w"] * w["h"])
        time.sleep(0.1)
    raise TimeoutError(f"No onscreen window appeared (excluded={exclude_ids})")


def assert_window_corners(
    png_path: str,
    main_win: dict,
    sub_win: dict | None = None,
    max_step: int = 14,
    expect_clear_outer: bool = True,
    max_outer_alpha: int = 4,
) -> None:
    args = ["corners", png_path]
    if sub_win is not None:
        ox = min(main_win["x"], sub_win["x"])
        oy = min(main_win["y"], sub_win["y"])
        args.extend([
            str(sub_win["x"] - ox),
            str(sub_win["y"] - oy),
            str(sub_win["w"]),
            str(sub_win["h"]),
        ])
    info = common.run_swift_tool(*args)
    assert isinstance(info, dict)
    alphas = info["outerCornerAlphas"]
    if expect_clear_outer and any(a > max_outer_alpha for a in alphas):
        raise AssertionError(f"Opaque outer window corner detected in {png_path}: alphas={alphas}")
    if not expect_clear_outer and any(a >= 220 for a in alphas):
        raise AssertionError(f"Unexpected solid opaque scrim corner in {png_path}: alphas={alphas}")
    if sub_win is not None:
        if info["maxCornerStep"] > max_step or info["maxEdgeStep"] > max_step:
            raise AssertionError(
                f"Liquid Glass clip/black-corner step in {png_path}: "
                f"cornerStep={info['maxCornerStep']} edgeStep={info['maxEdgeStep']} (max {max_step})"
            )


def capture_all_surfaces(app_bin: str, out_dir: str) -> list[tuple[str, float]]:
    """Captures all Light, Dark, and Private golden surfaces into `out_dir`.

    Returns [(filename, max_diff_pct), ...] for deterministic verification.
    """
    captured: list[tuple[str, float]] = []

    def record(name: str, budget: float) -> str:
        captured.append((name, budget))
        return os.path.join(out_dir, name)

    with common.isolated_app(
        app_bin,
        extra_args=["--window-size=1100,760", "--window-position=120,80"],
        prefs=MULTI_SPACE_PREFS,
    ) as (proc, port, tmp_root, _env):
        ch_t = common.wait_target(
            port, lambda t: t.get("url") == "chrome://ass-chrome/"
        )
        st_t = common.wait_target(
            port, lambda t: (t.get("url") or "").startswith(("ass://start", "chrome://ass-start"))
        )
        ch = common.SimpleCDP(ch_t["webSocketDebuggerUrl"])
        st = common.SimpleCDP(st_t["webSocketDebuggerUrl"])
        time.sleep(0.8)

        wins0 = common.list_pid_windows(proc.pid)
        main_w = max([w for w in wins0 if w["onscreen"]], key=lambda w: w["w"] * w["h"])
        main_id = main_w["id"]

        # Clear history up front so Library 2x2 captures contain zero wall-clock timestamps.
        ch.eval("chrome.send('ass.chrome.openPage', [{page: 'library', query: 'tab=history'}]); true")
        lib_init_t = common.wait_target(port, lambda t: "chrome://ass-library/" in t.get("url", ""))
        lib_init = common.SimpleCDP(lib_init_t["webSocketDebuggerUrl"])
        time.sleep(0.4)
        lib_init.eval("window.assTheme.sendWithPromise('ass.history.clearAll', {range: 'all'})")
        lib_init.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
        lib_init.close()
        time.sleep(0.55)

        for tone, colors in THEMES.items():
            # 1) Theme modal + apply deterministic theme + still art
            ch.eval("chrome.send('ass.chrome.openPage', [{page: 'theme'}]); true")
            th_t = common.wait_target(port, lambda t: "chrome://ass-theme/?modal=1" in t.get("url", ""))
            th = common.SimpleCDP(th_t["webSocketDebuggerUrl"])
            time.sleep(0.5)
            th.eval(
                f"window.assTheme.sendWithPromise('ass.setTheme', {{"
                f"colors: {json.dumps(colors)}, pattern: 'honeycomb', shape: 'round', density: 12, radius: 10}})"
            )
            th.eval(
                "window.assTheme.sendWithPromise('ass.setArtPrefs', "
                "{art: 'mark', motion: 'still', showClock: false, showShortcuts: true})"
            )
            time.sleep(0.5)
            freeze_animations(th)
            th_win = find_onscreen_window(proc.pid, {main_id}, min_w=700, min_h=500)
            ws_theme = record(f"ws-theme-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(th_win["id"], ws_theme)
            assert_window_corners(ws_theme, main_w, expect_clear_outer=False)
            th.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
            th.close()
            time.sleep(0.5)

            # 2) Docked Sidebar + Start Page
            freeze_animations(ch)
            freeze_animations(st)
            ws_sb = record(f"ws-sidebar-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(main_id, ws_sb)
            assert_window_corners(ws_sb, main_w)
            ch.screenshot(record(f"cdp-sidebar-{tone}.png", DIFF_BUDGET_CDP))
            st.screenshot(record(f"cdp-start-{tone}.png", DIFF_BUDGET_CDP))

            # 3) Top Bar
            ch.eval("chrome.send('ass.chrome.runCommand', [{command: 'layout_top'}]); true")
            wait_chrome_mode(ch, "top")
            time.sleep(0.45)
            freeze_animations(ch)
            ws_tb = record(f"ws-topbar-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(main_id, ws_tb)
            assert_window_corners(ws_tb, main_w)
            ch.screenshot(record(f"cdp-topbar-{tone}.png", DIFF_BUDGET_CDP))
            ch.eval("chrome.send('ass.chrome.runCommand', [{command: 'layout_sidebar'}]); true")
            wait_chrome_mode(ch, "sidebar")
            time.sleep(0.4)

            # 4) Liquid Glass Popovers: Context Menu, Site Controls, Tab Memory
            menu_spec = json.dumps({
                "shape": None,
                "items": [
                    {"type": "item", "label": "New Tab", "method": "ass.chrome.runCommand", "payload": {"command": "new_tab"}},
                    {"type": "item", "label": "Theme…", "method": "ass.chrome.runCommand", "payload": {"command": "open_theme"}},
                    {"type": "sep"},
                    {"type": "item", "label": "Settings…", "method": "ass.chrome.runCommand", "payload": {"command": "open_settings"}},
                ],
            })
            popover_cases = [
                ("menu", menu_spec, 240, 120),
                ("site", "", 240, 90),
                ("ram", "", 240, 600),
            ]
            for kind, param, ax, ay in popover_cases:
                ch.eval(
                    f"chrome.send('ass.chrome.openPopover', [{{kind: {json.dumps(kind)}, "
                    f"param: {json.dumps(param)}, anchorX: {ax}, anchorY: {ay}}}]); true"
                )
                pop_t = common.wait_target(port, lambda t: "chrome://ass-popover/" in t.get("url", ""))
                pop = common.SimpleCDP(pop_t["webSocketDebuggerUrl"])
                time.sleep(0.6)
                freeze_animations(pop)
                pop_w = find_onscreen_window(proc.pid, {main_id}, min_w=200, min_h=100)
                ws_pop = record(f"ws-pop-{kind}-{tone}.png", DIFF_BUDGET_WS)
                common.screencapture_window(pop_w["id"], ws_pop)
                assert_window_corners(ws_pop, main_w, pop_w)
                pop.screenshot(record(f"cdp-pop-{kind}-{tone}.png", DIFF_BUDGET_CDP))
                pop.eval("setTimeout(() => chrome.send('ass.popover.close', []), 15); true")
                pop.close()
                time.sleep(0.35)

            # 5) Settings (General top stroke unclipped)
            ch.eval("chrome.send('ass.chrome.openPage', [{page: 'settings'}]); true")
            s_t = common.wait_target(port, lambda t: "chrome://ass-settings/" in t.get("url", ""))
            s_cdp = common.SimpleCDP(s_t["webSocketDebuggerUrl"])
            time.sleep(0.55)
            s_deadline = time.time() + 4.0
            s_ready = False
            while time.time() < s_deadline:
                try:
                    s_ready = s_cdp.eval("document.getElementById('status')?.dataset.state") == "saved"
                except Exception:
                    s_ready = False
                if s_ready:
                    break
                time.sleep(0.08)
            if not s_ready:
                raise AssertionError(f"Timed out waiting for Settings hydration ({tone})")
            gen = s_cdp.eval(
                """(() => {
                  const nav = document.querySelector('.sh-nav');
                  const btn = document.querySelector('.sh-tab[data-pane="general"]');
                  const nr = nav.getBoundingClientRect();
                  const br = btn.getBoundingClientRect();
                  return {
                    padTop: parseFloat(getComputedStyle(nav).paddingTop),
                    gapFromNavTop: br.top - nr.top,
                  };
                })()"""
            )
            if gen["padTop"] < 7.0 or gen["gapFromNavTop"] < 6.5:
                raise AssertionError(f"Settings General top stroke clipped ({tone}): {gen}")
            freeze_animations(s_cdp)
            # Normalize host macOS LaunchServices default-browser status so visual lock
            # stays deterministic regardless of which browser the developer has set as default.
            s_cdp.eval(
                """(() => {
                  const t = document.getElementById('default-browser-title');
                  const s = document.getElementById('default-browser-sub');
                  const b = document.getElementById('default-browser-btn');
                  const g = document.getElementById('default-browser-badge');
                  if (t) t.textContent = 'Ass is your default browser';
                  if (s) s.textContent = 'HTTP/HTTPS links and HTML files open automatically in Ass.';
                  if (g) g.hidden = false;
                  if (b) b.hidden = true;
                  return true;
                })()"""
            )
            time.sleep(0.15)
            s_win = find_onscreen_window(proc.pid, {main_id}, min_w=700, min_h=500)
            ws_set = record(f"ws-settings-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(s_win["id"], ws_set)
            assert_window_corners(ws_set, main_w, expect_clear_outer=False)
            s_cdp.screenshot(
                record(f"cdp-settings-general-top-{tone}.png", DIFF_BUDGET_CDP),
                clip={"x": 0, "y": 0, "width": 260, "height": 240},
            )
            s_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
            s_cdp.close()
            time.sleep(0.4)

            # 6) Library (2x2 History filter)
            ch.eval("chrome.send('ass.chrome.openPage', [{page: 'library', query: 'tab=history'}]); true")
            l_t = common.wait_target(port, lambda t: "chrome://ass-library/" in t.get("url", ""))
            l_cdp = common.SimpleCDP(l_t["webSocketDebuggerUrl"])
            time.sleep(0.5)
            hist_m = l_cdp.eval(
                """(async () => {
                  const toggle = document.getElementById('history-tools-open');
                  if (toggle && toggle.getAttribute('aria-expanded') !== 'true') toggle.click();
                  await new Promise(r => setTimeout(r, 320));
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
                })()"""
            )
            if (
                hist_m["display"] != "grid"
                or hist_m["btnCount"] != 4
                or hist_m["rowCount"] != 2
                or max(hist_m["widths"]) - min(hist_m["widths"]) > 2
                or hist_m["clearWidthRatio"] < 0.95
            ):
                raise AssertionError(f"Library 2x2 History filter drift ({tone}): {hist_m}")
            freeze_animations(l_cdp)
            ws_lib = record(f"ws-library-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(main_id, ws_lib)
            assert_window_corners(ws_lib, main_w)
            l_cdp.screenshot(
                record(f"cdp-library-history-{tone}.png", DIFF_BUDGET_CDP),
                clip={"x": 0, "y": 0, "width": 384, "height": 340},
            )
            l_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
            l_cdp.close()
            time.sleep(0.55)

            # 7) AI Agents
            ch.eval("chrome.send('ass.chrome.openPage', [{page: 'agents'}]); true")
            a_t = common.wait_target(port, lambda t: "chrome://ass-agents/" in t.get("url", ""))
            a_cdp = common.SimpleCDP(a_t["webSocketDebuggerUrl"])
            time.sleep(0.55)
            freeze_animations(a_cdp)
            a_win = find_onscreen_window(proc.pid, {main_id}, min_w=700, min_h=500)
            ws_ag = record(f"ws-agents-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(a_win["id"], ws_ag)
            assert_window_corners(ws_ag, main_w, expect_clear_outer=False)
            a_cdp.screenshot(record(f"cdp-agents-{tone}.png", DIFF_BUDGET_CDP))
            a_cdp.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
            a_cdp.close()
            time.sleep(0.4)

            # 8) Command Bar
            ch.eval("chrome.send('ass.chrome.openCommandBar', [{mode: 'navigate', prefillUrl: false}]); true")
            k_t = common.wait_target(port, lambda t: "chrome://ass-cmdk/" in t.get("url", ""))
            k_cdp = common.SimpleCDP(k_t["webSocketDebuggerUrl"])
            time.sleep(0.55)
            freeze_animations(k_cdp)
            k_win = find_onscreen_window(proc.pid, {main_id}, min_w=700, min_h=500)
            ws_cmdk = record(f"ws-cmdk-{tone}.png", DIFF_BUDGET_WS)
            common.screencapture_window(k_win["id"], ws_cmdk)
            assert_window_corners(ws_cmdk, main_w, expect_clear_outer=False)
            k_cdp.screenshot(record(f"cdp-cmdk-{tone}.png", DIFF_BUDGET_CDP))
            k_cdp.eval("setTimeout(() => chrome.send('ass.cmdk.close', []), 15); true")
            k_cdp.close()
            time.sleep(0.4)

            # 9) Compact Hover Overlay (geometry lock to multi_contents_view_ <= 1px + corners + CDP)
            ch.eval("chrome.send('ass.chrome.runCommand', [{command: 'toggle_compact'}]); true")
            ov_t = common.wait_target(port, lambda t: t.get("url") == "chrome://ass-chrome/?overlay=1")
            wait_chrome_mode(ch, "collapsed")
            ov_cdp = common.SimpleCDP(ov_t["webSocketDebuggerUrl"])
            time.sleep(0.45)

            ov_wins = [
                w for w in common.list_pid_windows(proc.pid)
                if w["id"] != main_id and w["h"] > 300 and w["w"] < 500
            ]
            if not ov_wins:
                raise AssertionError(f"CompactHoverOverlay window missing ({tone})")
            ov_w = max(ov_wins, key=lambda w: w["h"])
            card_x = ov_w["x"] + PAD_X
            card_y = ov_w["y"] + PAD_TOP
            card_h = ov_w["h"] - PAD_TOP - PAD_BOTTOM
            card_bottom = card_y + card_h
            exp_x = main_w["x"] + 8
            exp_y = main_w["y"] + COLLAPSED_BAR_H
            exp_bottom = main_w["y"] + main_w["h"] - 8
            exp_h = exp_bottom - exp_y
            if (
                abs(card_x - exp_x) > 1
                or abs(card_y - exp_y) > 1
                or abs(card_bottom - exp_bottom) > 1
                or abs(card_h - exp_h) > 1
            ):
                raise AssertionError(
                    f"CompactHoverOverlay bounds drifted ({tone}): "
                    f"card=({card_x},{card_y},{card_h},{card_bottom}) vs exp=({exp_x},{exp_y},{exp_h},{exp_bottom})"
                )

            raw_main = os.path.join(tmp_root, f"raw-main-{tone}.png")
            raw_ov = os.path.join(tmp_root, f"raw-ov-{tone}.png")
            common.screencapture_window(main_id, raw_main)
            common.screencapture_window(ov_w["id"], raw_ov)
            ws_comp = record(f"ws-compact-composite-{tone}.png", DIFF_BUDGET_WS)
            ws_tl = record(f"ws-compact-tl-{tone}.png", DIFF_BUDGET_WS)
            ws_bl = record(f"ws-compact-bl-{tone}.png", DIFF_BUDGET_WS)
            common.run_swift_tool(
                "composite",
                raw_main,
                raw_ov,
                str(ov_w["x"] - main_w["x"]),
                str(ov_w["y"] - main_w["y"]),
                ws_comp,
                ws_tl,
                ws_bl,
            )
            assert_window_corners(ws_comp, main_w, max_outer_alpha=24)

            ov_cdp.send(
                "Emulation.setDeviceMetricsOverride",
                {"width": 260, "height": exp_h, "deviceScaleFactor": 2, "mobile": False},
            )
            time.sleep(0.35)
            freeze_animations(ch)
            freeze_animations(ov_cdp)
            ch.screenshot(record(f"cdp-compact-hbar-{tone}.png", DIFF_BUDGET_CDP))
            ov_cdp.screenshot(record(f"cdp-compact-overlay-{tone}.png", DIFF_BUDGET_CDP))
            ov_cdp.close()

            ch.eval("chrome.send('ass.chrome.runCommand', [{command: 'toggle_compact'}]); true")
            wait_chrome_mode(ch, "sidebar")
            time.sleep(0.4)

        # 10) Private Window (#ffffff/#09090b isolated from Dark Green Personal Space)
        ch.eval("chrome.send('ass.chrome.openPage', [{page: 'theme'}]); true")
        th2_t = common.wait_target(port, lambda t: "chrome://ass-theme/?modal=1" in t.get("url", ""))
        th2 = common.SimpleCDP(th2_t["webSocketDebuggerUrl"])
        time.sleep(0.4)
        th2.eval(
            "window.assTheme.sendWithPromise('ass.setTheme', "
            "{colors: {ink: '#dcfce7', ground: '#052e16'}, pattern: 'honeycomb', shape: 'round', density: 12, radius: 10})"
        )
        th2.eval("setTimeout(() => chrome.send('ass.closeSelf', []), 15); true")
        th2.close()
        time.sleep(0.4)

        ch.eval("chrome.send('ass.chrome.runCommand', [{command: 'new_private_window'}]); true")
        priv_t = common.wait_target(
            port,
            lambda t: t.get("url", "").startswith("chrome://ass-chrome/")
            and "overlay=1" not in t.get("url", "")
            and t.get("id") != ch_t["id"],
        )
        priv_cdp = common.SimpleCDP(priv_t["webSocketDebuggerUrl"])
        time.sleep(0.75)
        priv_state = priv_cdp.eval(
            """(() => {
              const rs = getComputedStyle(document.documentElement);
              return {
                isPrivate: document.body.dataset.private,
                ink: rs.getPropertyValue('--ink').trim().toLowerCase(),
                ground: rs.getPropertyValue('--ground').trim().toLowerCase(),
              };
            })()"""
        )
        if (
            priv_state["isPrivate"] != "true"
            or priv_state["ink"] != "#ffffff"
            or priv_state["ground"] != "#09090b"
        ):
            raise AssertionError(f"Private window isolation drift: {priv_state}")
        freeze_animations(priv_cdp)
        priv_w = find_onscreen_window(proc.pid, {main_id}, min_w=800, min_h=500)
        ws_priv = record("ws-private.png", DIFF_BUDGET_WS)
        common.screencapture_window(priv_w["id"], ws_priv)
        assert_window_corners(ws_priv, priv_w)
        priv_cdp.screenshot(record("cdp-private-sidebar.png", DIFF_BUDGET_CDP))
        priv_cdp.close()

        ch.close()
        st.close()

    return captured


def main() -> int:
    parser = argparse.ArgumentParser(description="Pixel and geometry lock against golden PNGs")
    parser.add_argument("--update-baseline", action="store_true", help="Capture and overwrite golden PNGs")
    parser.add_argument("--golden-dir", default=None, help="Path to golden PNG directory")
    parser.add_argument("--app", default=None, help="Path to signed ass.app bundle")
    args = parser.parse_args()

    _, app_bin, _ = common.resolve_app_bundle(args.app)
    golden_dir = common.resolve_golden_dir(args.golden_dir)

    if args.update_baseline:
        stage_dir = tempfile.mkdtemp(prefix="ass-golden-stage-")
        try:
            items = capture_all_surfaces(app_bin, stage_dir)
            os.makedirs(golden_dir, exist_ok=True)
            for name, _budget in items:
                shutil.copy2(os.path.join(stage_dir, name), os.path.join(golden_dir, name))
            print(f"check_visual_lock: UPDATED {len(items)} golden PNGs in {golden_dir}")
            return 0
        finally:
            shutil.rmtree(stage_dir, ignore_errors=True)

    if not os.path.isdir(golden_dir):
        raise SystemExit(
            f"check_visual_lock: FAIL — missing golden directory {golden_dir}. "
            "Pass --update-baseline to initialize."
        )

    actual_dir = tempfile.mkdtemp(prefix="ass-visual-actual-")
    keep_failed = False
    try:
        items = capture_all_surfaces(app_bin, actual_dir)
        failures: list[str] = []
        max_pct_seen = 0.0
        for name, budget in items:
            gold_path = os.path.join(golden_dir, name)
            actual_path = os.path.join(actual_dir, name)
            if not os.path.isfile(gold_path):
                failures.append(f"{name}: missing golden PNG in {golden_dir}")
                continue
            diff = common.run_swift_tool("diff", gold_path, actual_path, "3")
            assert isinstance(diff, dict)
            if not diff["sameSize"]:
                failures.append(
                    f"{name}: size mismatch gold={diff['goldW']}x{diff['goldH']} "
                    f"vs actual={diff['actualW']}x{diff['actualH']}"
                )
                continue
            pct = float(diff["diffPct"])
            if pct > max_pct_seen:
                max_pct_seen = pct
            if pct > budget:
                failures.append(
                    f"{name}: pixel drift {pct:.4f}% > {budget:.4f}% "
                    f"(diffPx={diff['diffPx']}, maxDelta={diff['maxDelta']})"
                )

        if failures:
            keep_failed = True
            for line in failures:
                print(f"VISUAL_DRIFT: {line}", file=sys.stderr)
            print(f"Actual captures retained for inspection at: {actual_dir}", file=sys.stderr)
            return 1

        print(
            f"check_visual_lock: PASS ({len(items)}/{len(items)} Light+Dark+Private "
            f"surfaces verified, max diff {max_pct_seen:.4f}%)"
        )
        return 0
    finally:
        if not keep_failed:
            shutil.rmtree(actual_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
