// ass WebUI Theme Bridge & Pre-Paint Token Applier
//
// Loaded in <head> before first paint on every ass WebUI page.
// Uses pure style.setProperty() (Trusted Types compliant, zero inline styles).

(() => {
  'use strict';

  const root = document.documentElement;
  const searchParams = new URLSearchParams(location.search);
  if (searchParams.get('surface') === 'neutral') {
    root.dataset.surface = 'neutral';
  }
  const PATTERNS = ['honeycomb', 'matrix', 'spiral'];
  const SHAPES = ['round', 'square'];
  const CONTRAST_FLOOR = 7.5;
  const DEFAULT = {
    colors: null,
    tone: 'system',
    pattern: 'honeycomb',
    shape: 'round',
    density: 12,
    radius: 10,
    muted: 60,
  };

  // Minimal zero-eval Chromium WebUI callback & listener router so pages work
  // under strict `script-src 'self'; trusted-types 'none'` CSP.
  let nextCbId = 1;
  const pending = new Map();
  const listeners = new Map();

  window.cr = window.cr || {};
  window.cr.webUIResponse = (id, ok, response) => {
    const entry = pending.get(id);
    if (!entry) return;
    pending.delete(id);
    if (ok) entry.resolve(response);
    else entry.reject(response);
  };
  window.cr.webUIListenerCallback = (eventName, ...args) => {
    const subs = listeners.get(eventName);
    if (!subs) return;
    for (const fn of subs) fn(...args);
  };

  function sendWithPromise(method, ...args) {
    if (typeof chrome === 'undefined' || typeof chrome.send !== 'function') {
      return Promise.reject(new Error('chrome.send unavailable'));
    }
    const id = 'ass_cb_' + nextCbId++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      chrome.send(method, [id, ...args]);
    });
  }

  function addWebUIListener(eventName, fn) {
    if (!listeners.has(eventName)) listeners.set(eventName, new Set());
    listeners.get(eventName).add(fn);
  }

  const isHex = (v) => typeof v === 'string' && /^#[0-9a-f]{6}$/i.test(v);
  const whole = (v, low, high) =>
    Number.isInteger(v) && v >= low && v <= high ? v : null;
  const rgb = (h) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16));
  const lum = (h) => {
    const [r, g, b] = rgb(h).map((v) => {
      v /= 255;
      return v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4;
    });
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
  };
  const ratio = (a, b) => {
    const x = lum(a);
    const y = lum(b);
    return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05);
  };
  const mixHex = (a, b, frac) => {
    const ca = rgb(a);
    const cb = rgb(b);
    return (
      '#' +
      [0, 1, 2]
        .map((i) =>
          Math.round(ca[i] * frac + cb[i] * (1 - frac))
            .toString(16)
            .padStart(2, '0'),
        )
        .join('')
    );
  };
  const computeMutedShare = (ink, ground) => {
    const surface =
      lum(ground) > 0.4
        ? mixHex(ink, ground, 0.05)
        : mixHex(ink, ground, 0.11);
    for (let share = 60; share <= 100; share += 1) {
      if (ratio(mixHex(ink, ground, share / 100), surface) >= 4.5) return share;
    }
    return 100;
  };

  const rgbaHex = (hex, alpha) => {
    const [r, g, b] = rgb(hex);
    return `rgba(${r}, ${g}, ${b}, ${alpha})`;
  };
  const systemDark = () =>
    typeof matchMedia === 'function' && matchMedia('(prefers-color-scheme: dark)').matches;

  function isDark(t) {
    if (!t || typeof t !== 'object') return systemDark();
    if (t.tone === 'dark') return true;
    if (t.colors && isHex(t.colors.ground)) return lum(t.colors.ground) <= 0.4;
    if (t.tone === 'light') return false;
    return systemDark();
  }

  const autoBtnInk = (hex) => (lum(hex) > 0.36 ? '#0a0a0a' : '#ffffff');

  function checked(t) {
    if (!t || typeof t !== 'object') return null;
    let colors = null;
    if (t.colors !== null && t.colors !== undefined) {
      const ink = isHex(t.colors.ink) ? t.colors.ink.toLowerCase() : null;
      const ground = isHex(t.colors.ground) ? t.colors.ground.toLowerCase() : null;
      if (!ink || !ground || ratio(ink, ground) < CONTRAST_FLOOR) return null;
      const artInk = isHex(t.colors.artInk) ? t.colors.artInk.toLowerCase() : null;
      const button = isHex(t.colors.button) ? t.colors.button.toLowerCase() : null;
      colors = { ink, ground };
      if (artInk) colors.artInk = artInk;
      if (button) colors.button = button;
    }
    const tone =
      t.tone === 'light' || t.tone === 'dark' || t.tone === 'system'
        ? t.tone
        : colors
          ? lum(colors.ground) > 0.4
            ? 'light'
            : 'dark'
          : 'system';
    const pattern = PATTERNS.includes(t.pattern) ? t.pattern : null;
    const shape = SHAPES.includes(t.shape) ? t.shape : null;
    const density = whole(t.density, 5, 28);
    const radius = whole(t.radius, 0, 16);
    if (!pattern || !shape || density === null || radius === null) return null;
    const muted =
      t.muted === undefined || t.muted === null
        ? colors
          ? computeMutedShare(colors.ink, colors.ground)
          : 60
        : whole(t.muted, 60, 100);
    if (muted === null) return null;
    return { colors, tone, pattern, shape, density, radius, muted };
  }

  const LIVE_BLEND_PROPS = [
    '--chrome',
    '--page',
    '--raised',
    '--muted',
    '--hover',
    '--active',
    '--line',
    '--tint',
    '--art-ink',
  ];

  function clearLiveBlendProps() {
    root.classList.remove('is-blending');
    for (const prop of LIVE_BLEND_PROPS) {
      root.style.removeProperty(prop);
    }
  }

  let current = { ...DEFAULT };

  function apply(t) {
    const theme = checked(t);
    if (!theme) return false;
    current = theme;
    clearLiveBlendProps();
    if (root.dataset.surface === 'neutral') {
      root.dataset.polarity = isDark(theme) ? 'dark' : 'light';
      root.style.removeProperty('--ink');
      root.style.removeProperty('--ground');
      root.style.removeProperty('--art-ink');
      if (theme.colors && theme.colors.button) {
        root.style.setProperty('--btn-bg', theme.colors.button);
        root.style.setProperty('--btn-ink', autoBtnInk(theme.colors.button));
      } else {
        root.style.removeProperty('--btn-bg');
        root.style.removeProperty('--btn-ink');
      }
      root.style.removeProperty('--muted-share');
      delete root.dataset.tone;
      root.style.setProperty('--radius', theme.radius + 'px');
      return true;
    }
    if (theme.colors) {
      root.style.setProperty('--ink', theme.colors.ink);
      root.style.setProperty('--ground', theme.colors.ground);
      if (theme.colors.artInk) root.style.setProperty('--art-ink', theme.colors.artInk);
      else root.style.removeProperty('--art-ink');
      if (theme.colors.button) {
        root.style.setProperty('--btn-bg', theme.colors.button);
        root.style.setProperty('--btn-ink', autoBtnInk(theme.colors.button));
      } else {
        root.style.removeProperty('--btn-bg');
        root.style.removeProperty('--btn-ink');
      }
      root.dataset.tone = lum(theme.colors.ground) > 0.4 ? 'light' : 'dark';
    } else if (theme.tone === 'light') {
      root.style.setProperty('--ink', '#000000');
      root.style.setProperty('--ground', '#ffffff');
      root.style.removeProperty('--art-ink');
      root.style.removeProperty('--btn-bg');
      root.style.removeProperty('--btn-ink');
      root.dataset.tone = 'light';
    } else if (theme.tone === 'dark') {
      root.style.setProperty('--ink', '#ffffff');
      root.style.setProperty('--ground', '#000000');
      root.style.removeProperty('--art-ink');
      root.style.removeProperty('--btn-bg');
      root.style.removeProperty('--btn-ink');
      root.dataset.tone = 'dark';
    } else {
      root.style.removeProperty('--ink');
      root.style.removeProperty('--ground');
      root.style.removeProperty('--art-ink');
      root.style.removeProperty('--btn-bg');
      root.style.removeProperty('--btn-ink');
      delete root.dataset.tone;
    }
    root.style.setProperty('--radius', theme.radius + 'px');
    root.style.setProperty('--muted-share', theme.muted + '%');
    return true;
  }

  if (typeof matchMedia === 'function') {
    const mq = matchMedia('(prefers-color-scheme: dark)');
    const syncNeutralPolarity = () => {
      if (root.dataset.surface === 'neutral' && current.tone === 'system' && !current.colors) {
        root.dataset.polarity = systemDark() ? 'dark' : 'light';
      }
    };
    if (typeof mq.addEventListener === 'function') {
      mq.addEventListener('change', syncNeutralPolarity);
    }
  }

  function applyScoped(el, t) {
    if (!el || !el.style) return false;
    let ink = null;
    let ground = null;
    if (t && t.colors && isHex(t.colors.ink) && isHex(t.colors.ground)) {
      ink = t.colors.ink.toLowerCase();
      ground = t.colors.ground.toLowerCase();
    } else if (t && isHex(t.ink) && isHex(t.ground)) {
      ink = t.ink.toLowerCase();
      ground = t.ground.toLowerCase();
    } else if (t && t.tone === 'dark') {
      ink = '#ffffff';
      ground = '#000000';
    } else if (t && t.tone === 'light') {
      ink = '#000000';
      ground = '#ffffff';
    } else if (systemDark()) {
      ink = '#ffffff';
      ground = '#000000';
    } else {
      ink = '#000000';
      ground = '#ffffff';
    }

    const dark = lum(ground) <= 0.4;
    const chrome = dark ? ground : mixHex(ink, ground, 0.05);
    const page = dark ? mixHex(ink, ground, 0.06) : ground;
    const raised = dark ? mixHex(ink, ground, 0.11) : ground;

    let mutedShare =
      t && whole(t.mutedShare, 60, 100) !== null
        ? t.mutedShare
        : t && whole(t.muted, 60, 100) !== null
          ? t.muted
          : null;
    if (mutedShare === null) {
      mutedShare = 100;
      for (let share = 60; share <= 100; share += 1) {
        const cand = mixHex(ink, ground, share / 100);
        if (
          ratio(cand, ground) >= 3.0 &&
          ratio(cand, raised) >= 3.0 &&
          ratio(cand, chrome) >= 3.0
        ) {
          mutedShare = share;
          break;
        }
      }
    }

    const artInk = (t && t.colors && isHex(t.colors.artInk) ? t.colors.artInk.toLowerCase()
      : (t && isHex(t.artInk) ? t.artInk.toLowerCase() : null));
    const button = (t && t.colors && isHex(t.colors.button) ? t.colors.button.toLowerCase()
      : (t && isHex(t.button) ? t.button.toLowerCase() : null));

    const s = el.style;
    s.setProperty('--ink', ink);
    s.setProperty('--ground', ground);
    if (artInk) s.setProperty('--art-ink', artInk);
    else s.removeProperty('--art-ink');
    if (button) {
      s.setProperty('--btn-bg', button);
      s.setProperty('--btn-ink', autoBtnInk(button));
    } else {
      s.removeProperty('--btn-bg');
      s.removeProperty('--btn-ink');
    }
    if (t && typeof t.radius === 'number' && Number.isFinite(t.radius)) {
      s.setProperty('--radius', t.radius + 'px');
    }
    s.setProperty('--chrome', chrome);
    s.setProperty('--page', page);
    s.setProperty('--raised', raised);
    s.setProperty('--hover', rgbaHex(ink, 0.06));
    s.setProperty('--active', rgbaHex(ink, 0.1));
    s.setProperty('--line', rgbaHex(ink, 0.12));
    s.setProperty('--tint', rgbaHex(ink, 0.18));
    s.setProperty('--muted-share', mutedShare + '%');
    s.setProperty('--muted', mixHex(ink, ground, mutedShare / 100));
    s.setProperty(
      '--elev',
      dark
        ? `0 0 0 1px ${rgbaHex(ink, 0.09)}`
        : `0 0 0 1px ${rgbaHex(ink, 0.07)}, 0 1px 2px -1px ${rgbaHex(ink, 0.08)}, 0 2px 6px ${rgbaHex(ink, 0.05)}`,
    );
    s.setProperty(
      '--pop',
      dark
        ? `0 0 0 1px ${rgbaHex(ink, 0.15)}`
        : `0 0 0 1px ${rgbaHex(ink, 0.09)}, 0 10px 28px -10px ${rgbaHex(ink, 0.22)}`,
    );
    s.setProperty('--pop-ring', rgbaHex(ink, dark ? 0.15 : 0.09));
    s.setProperty('color-scheme', dark ? 'dark' : 'light');
    return true;
  }

  // ---- OKLab / OKLCH perceptual color bridge & generator -------------------
  const srgbToLin = (c) => (c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4);
  const linToSrgb = (c) => (c <= 0.0031308 ? 12.92 * c : 1.055 * (Math.max(0, c) ** (1 / 2.4)) - 0.055);
  const clamp01 = (v) => (v < 0 ? 0 : v > 1 ? 1 : v);
  const linToByteHex = (lin) =>
    Math.round(clamp01(linToSrgb(clamp01(lin))) * 255)
      .toString(16)
      .padStart(2, '0');

  function oklabToLinSrgb(L, a, b) {
    const l_ = L + 0.3963377774 * a + 0.2158037573 * b;
    const m_ = L - 0.1055613458 * a - 0.0638541728 * b;
    const s_ = L - 0.0894841775 * a - 1.2914855480 * b;
    const l = l_ * l_ * l_;
    const m = m_ * m_ * m_;
    const s = s_ * s_ * s_;
    return [
      +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
      -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
      -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s,
    ];
  }

  function oklchToLinSrgb(L, C, hDeg) {
    const hRad = (hDeg * Math.PI) / 180;
    return oklabToLinSrgb(L, C * Math.cos(hRad), C * Math.sin(hRad));
  }

  function inLinGamut(r, g, b) {
    return r >= -1e-6 && r <= 1 + 1e-6 && g >= -1e-6 && g <= 1 + 1e-6 && b >= -1e-6 && b <= 1 + 1e-6;
  }

  function oklabToHex(L, a, b) {
    const Lc = clamp01(L);
    let [r, g, b_] = oklabToLinSrgb(Lc, a, b);
    if (!inLinGamut(r, g, b_)) {
      let lo = 0;
      let hi = 1;
      for (let i = 0; i < 16; i += 1) {
        const mid = (lo + hi) * 0.5;
        const [mr, mg, mb] = oklabToLinSrgb(Lc, a * mid, b * mid);
        if (inLinGamut(mr, mg, mb)) lo = mid;
        else hi = mid;
      }
      [r, g, b_] = oklabToLinSrgb(Lc, a * lo, b * lo);
    }
    return '#' + linToByteHex(r) + linToByteHex(g) + linToByteHex(b_);
  }

  function oklchToHex(L, C, hDeg) {
    let [r, g, b] = oklchToLinSrgb(L, C, hDeg);
    if (!inLinGamut(r, g, b)) {
      let lo = 0;
      let hi = C;
      for (let i = 0; i < 24; i += 1) {
        const mid = (lo + hi) * 0.5;
        const [mr, mg, mb] = oklchToLinSrgb(L, mid, hDeg);
        if (inLinGamut(mr, mg, mb)) lo = mid;
        else hi = mid;
      }
      [r, g, b] = oklchToLinSrgb(L, lo, hDeg);
    }
    return '#' + linToByteHex(r) + linToByteHex(g) + linToByteHex(b);
  }

  const oklabCache = new Map();
  function hexToOklab(hex) {
    const key = hex.toLowerCase();
    const hit = oklabCache.get(key);
    if (hit) return hit;
    const [r, g, b] = rgb(key).map((v) => srgbToLin(v / 255));
    const l_ = Math.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const m_ = Math.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const s_ = Math.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    const res = [
      0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
      1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
      0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_,
    ];
    if (oklabCache.size >= 64) oklabCache.clear();
    oklabCache.set(key, res);
    return res;
  }

  function hexToOklch(hex) {
    const [L, a, b_] = hexToOklab(hex);
    const C = Math.hypot(a, b_);
    const h = ((Math.atan2(b_, a) * 180) / Math.PI + 360) % 360;
    return [L, C, h];
  }

  function lerpOklab(hexA, hexB, t) {
    if (!isHex(hexA) || !isHex(hexB)) {
      return isHex(hexB) ? hexB.toLowerCase() : isHex(hexA) ? hexA.toLowerCase() : '#000000';
    }
    const aKey = hexA.toLowerCase();
    const bKey = hexB.toLowerCase();
    const k = clamp01(Number(t) || 0);
    if (k <= 0 || aKey === bKey) return aKey;
    if (k >= 1) return bKey;
    const [L1, a1, b1] = hexToOklab(aKey);
    const [L2, a2, b2] = hexToOklab(bKey);
    return oklabToHex(
      L1 + (L2 - L1) * k,
      a1 + (a2 - a1) * k,
      b1 + (b2 - b1) * k,
    );
  }

  const surfacePaletteCache = new Map();
  function computeSurfacePalette(inkHex, groundHex) {
    const ink = isHex(inkHex) ? inkHex.toLowerCase() : '#000000';
    const ground = isHex(groundHex) ? groundHex.toLowerCase() : '#ffffff';
    const key = ink + '|' + ground;
    const hit = surfacePaletteCache.get(key);
    if (hit) return hit;
    const dark = lum(ground) <= 0.4;
    const chrome = dark ? ground : mixHex(ink, ground, 0.05);
    const page = dark ? mixHex(ink, ground, 0.06) : ground;
    const raised = dark ? mixHex(ink, ground, 0.11) : ground;
    const mutedShare = computeMutedShare(ink, ground);
    const muted = mixHex(ink, ground, mutedShare / 100);
    const pal = Object.freeze({ ink, ground, chrome, page, raised, muted, dark });
    if (surfacePaletteCache.size >= 64) surfacePaletteCache.clear();
    surfacePaletteCache.set(key, pal);
    return pal;
  }

  function smoothstep(edge0, edge1, x) {
    const u = clamp01((x - edge0) / (edge1 - edge0 || 1));
    return u * u * (3 - 2 * u);
  }

  function blendPalettes(fromPair, toPair, t) {
    const fromPal = computeSurfacePalette(fromPair && fromPair.ink, fromPair && fromPair.ground);
    const toPal = computeSurfacePalette(toPair && toPair.ink, toPair && toPair.ground);
    const fromArt = isHex(fromPair && fromPair.artInk) ? fromPair.artInk.toLowerCase() : fromPal.ink;
    const toArt = isHex(toPair && toPair.artInk) ? toPair.artInk.toLowerCase() : toPal.ink;
    const k = clamp01(Number(t) || 0);
    if (k <= 0) return { ...fromPal, artInk: fromArt };
    if (k >= 1) return { ...toPal, artInk: toArt };
    if (fromPal.ink === toPal.ink && fromPal.ground === toPal.ground && fromArt === toArt) {
      return { ...fromPal, artInk: fromArt };
    }

    const ground = lerpOklab(fromPal.ground, toPal.ground, k);
    const chrome = lerpOklab(fromPal.chrome, toPal.chrome, k);
    const page = lerpOklab(fromPal.page, toPal.page, k);
    const raised = lerpOklab(fromPal.raised, toPal.raised, k);

    let ink;
    let muted;
    if (fromPal.dark === toPal.dark) {
      ink = lerpOklab(fromPal.ink, toPal.ink, k);
      muted = lerpOklab(fromPal.muted, toPal.muted, k);
    } else {
      const gLum = lum(ground);
      // Equal WCAG contrast between #000000 and #ffffff occurs at lum = sqrt(1.05 * 0.05) - 0.05 = 0.17912878.
      // Switch polarity cleanly at that exact parity point so ink never collapses into middle gray.
      const toLightInk = lum(toPal.ink) >= lum(toPal.ground);
      const wantLightInk = Math.abs(gLum - 0.17912878) < 1e-4 ? toLightInk : gLum < 0.17912878;
      const extremeInk = wantLightInk ? '#ffffff' : '#000000';
      const canonicalInk = wantLightInk === toLightInk ? toPal.ink : fromPal.ink;
      const baseInk = (lum(canonicalInk) > gLum) === wantLightInk ? canonicalInk : extremeInk;
      const midDist = clamp01(Math.abs(gLum - 0.17912878) / 0.22);
      const guard = 1 - smoothstep(0, 1, midDist);
      ink = lerpOklab(baseInk, extremeInk, guard);
      if (ratio(ink, ground) < 4.5) {
        ink = extremeInk;
      }
      const inkT = smoothstep(0.38, 0.62, k);
      const baseMuted = lerpOklab(fromPal.muted, toPal.muted, inkT);
      muted = lerpOklab(baseMuted, lerpOklab(ground, ink, 0.92), guard);
      if (ratio(muted, ground) < 4.0) {
        for (let step = 1; step <= 10; step += 1) {
          const cand = mixHex(ink, muted, step / 10);
          if (ratio(cand, ground) >= 4.0 || step === 10) {
            muted = cand;
            break;
          }
        }
      }
    }

    const artInk = fromArt === toArt ? fromArt : lerpOklab(fromArt, toArt, k);

    return {
      ink,
      ground,
      artInk,
      chrome,
      page,
      raised,
      muted,
      dark: lum(ground) <= 0.4,
    };
  }

  function applyLiveBlend(pal) {
    if (!pal || typeof pal !== 'object') return false;
    if (!isHex(pal.ink) || !isHex(pal.ground)) return false;
    if (root.dataset.surface === 'neutral') return false;
    const ink = pal.ink.toLowerCase();
    const ground = pal.ground.toLowerCase();
    const artInk = isHex(pal.artInk) ? pal.artInk.toLowerCase() : ink;
    const fallback =
      !isHex(pal.chrome) || !isHex(pal.page) || !isHex(pal.raised) || !isHex(pal.muted)
        ? computeSurfacePalette(ink, ground)
        : null;
    const chrome = isHex(pal.chrome) ? pal.chrome.toLowerCase() : fallback.chrome;
    const page = isHex(pal.page) ? pal.page.toLowerCase() : fallback.page;
    const raised = isHex(pal.raised) ? pal.raised.toLowerCase() : fallback.raised;
    const muted = isHex(pal.muted) ? pal.muted.toLowerCase() : fallback.muted;

    root.classList.add('is-blending');
    root.dataset.tone = lum(ground) <= 0.4 ? 'dark' : 'light';
    const s = root.style;
    s.setProperty('--ink', ink);
    s.setProperty('--ground', ground);
    s.setProperty('--art-ink', artInk);
    s.setProperty('--chrome', chrome);
    s.setProperty('--page', page);
    s.setProperty('--raised', raised);
    s.setProperty('--muted', muted);
    s.setProperty('--hover', rgbaHex(ink, 0.06));
    s.setProperty('--active', rgbaHex(ink, 0.1));
    s.setProperty('--line', rgbaHex(ink, 0.12));
    s.setProperty('--tint', rgbaHex(ink, 0.18));
    return true;
  }

  function clearLiveBlend(canonicalTheme) {
    clearLiveBlendProps();
    if (canonicalTheme) {
      if (!apply(canonicalTheme)) apply(current);
    } else {
      apply(current);
    }
  }

  let inspireFlip = false;
  function inspirePair(avoidSeed) {
    let wantDark;
    let avoidHue = null;
    if (avoidSeed && typeof avoidSeed === 'object' && isHex(avoidSeed.ground)) {
      wantDark = lum(avoidSeed.ground) > 0.4;
      const [, ac, ah] = hexToOklch(avoidSeed.ground);
      if (ac > 0.01) avoidHue = ah;
    } else {
      inspireFlip = !inspireFlip;
      wantDark = inspireFlip;
    }

    const rand = (lo, hi) => lo + Math.random() * (hi - lo);
    let h0 = rand(0, 360);
    if (avoidHue !== null) {
      for (let tries = 0; tries < 8; tries += 1) {
        const diff = Math.abs(((h0 - avoidHue + 540) % 360) - 180);
        if (diff >= 35) break;
        h0 = rand(0, 360);
      }
    }
    const useSplit = Math.random() < 0.45;
    const sign = Math.random() < 0.5 ? 1 : -1;
    const offset = useSplit ? sign * rand(142, 168) : sign * rand(16, 42);
    const hInk = (h0 + offset + 360) % 360;

    let gL = wantDark ? rand(0.14, 0.27) : rand(0.91, 0.96);
    const gC = wantDark ? rand(0.025, 0.085) : rand(0.015, 0.055);
    let iL = wantDark ? rand(0.89, 0.96) : rand(0.20, 0.34);
    const iC = wantDark ? rand(0.03, 0.14) : rand(0.04, 0.12);

    let ground = oklchToHex(gL, gC, h0);
    let ink = oklchToHex(iL, iC, hInk);

    if (ratio(ink, ground) < 7.6) {
      for (let step = 0; step < 20 && ratio(ink, ground) < 7.8; step += 1) {
        if (wantDark) {
          iL = Math.min(0.985, iL + 0.012);
          gL = Math.max(0.08, gL - 0.012);
        } else {
          iL = Math.max(0.11, iL - 0.014);
          gL = Math.min(0.985, gL + 0.01);
        }
        ground = oklchToHex(gL, gC * 0.85, h0);
        ink = oklchToHex(iL, iC * 0.85, hInk);
      }
    }
    if (ratio(ink, ground) < 7.6) {
      ground = wantDark ? '#141416' : '#f5f4f0';
      ink = wantDark ? '#f4f4f6' : '#121214';
    }
    return { ink, ground };
  }

  // A start page picture as dots: the same checks as sanitizeDotGrid in
  // dot-art.js and SanitizeImageGridDict in ass_webui_common.cc.
  const DOT_LOOKS = ['halftone', 'stipple', 'grid'];
  function sanitizeImageGrid(grid) {
    if (!grid || typeof grid !== 'object') return null;
    const cols = whole(grid.cols, 16, 240);
    const rows = whole(grid.rows, 10, 160);
    if (cols === null || rows === null) return null;
    if (typeof grid.data !== 'string') return null;
    if (grid.data.length !== cols * rows) return null;
    if (!/^[0-9a-f]+$/i.test(grid.data)) return null;
    const out = {
      cols,
      rows,
      data: grid.data.toLowerCase(),
      look: DOT_LOOKS.includes(grid.look) ? grid.look : 'grid',
      contrast: whole(grid.contrast, 0, 100) ?? 50,
    };
    if (grid.invert === true) out.invert = true;
    if (grid.cutout === true) out.cutout = true;
    return out;
  }

  // A start page picture shown as it is: a WebP, JPEG or PNG data: URL of at
  // most 750,000 characters, the limit IsValidStartPhotoDataUrl holds in
  // ass_webui_common.cc. Anything else is null.
  const MAX_IMAGE_DATA_URL = 750000;
  function sanitizeImageDataUrl(url) {
    if (typeof url !== 'string' || url.length > MAX_IMAGE_DATA_URL) return null;
    const head = /^data:image\/(?:webp|jpeg|png);base64,/.exec(url);
    if (!head) return null;
    const body = url.length - head[0].length;
    if (body === 0 || body % 4 !== 0) return null;
    const tail = /[^A-Za-z0-9+/]/.exec(url.slice(head[0].length));
    if (tail && !/^={1,2}$/.test(url.slice(head[0].length + tail.index))) return null;
    return url;
  }

  // Browser UI never zooms: Cmd/Ctrl+wheel and trackpad pinch (which Chromium
  // sends as Ctrl+wheel) are refused on every ass surface, and the WebKit
  // gesture events are refused where an engine sends them.
  window.addEventListener('wheel', (e) => {
    if (e.ctrlKey || e.metaKey) e.preventDefault();
  }, { passive: false });
  for (const type of ['gesturestart', 'gesturechange', 'gestureend']) {
    document.addEventListener(type, (e) => e.preventDefault(), { passive: false });
  }

  // `?modal=1`: the page is the whole of a native floating modal window.
  // Stylesheets fit it edge to edge under `html[data-modal="1"]`, and Esc
  // closes the window unless something inside took the key: a sub-dialog
  // that stopped it, a field being edited, or a page handler that already
  // acted on it (those call preventDefault). This listener is added before
  // any page script, so it decides once dispatch has finished.
  const isModal = searchParams.get('modal') === '1';
  const isGlassSurface =
    isModal ||
    location.hostname === 'ass-popover' ||
    location.hostname === 'ass-cmdk';
  if (isGlassSurface) {
    root.dataset.glass = '1';
  }
  if (isModal) {
    root.dataset.modal = '1';
    window.addEventListener('keydown', (e) => {
      if (e.key !== 'Escape' || e.isComposing) return;
      if (typeof chrome === 'undefined' || typeof chrome.send !== 'function') return;
      if (e.target instanceof Element && e.target.closest('input, textarea, select, [contenteditable]')) return;
      setTimeout(() => {
        if (!e.defaultPrevented) chrome.send('ass.closeSelf', []);
      }, 0);
    });
    // A page without a close button of its own carries `[data-modal-close]`,
    // shown only in modal mode by its stylesheet.
    document.addEventListener('click', (e) => {
      const target = e.target instanceof Element ? e.target.closest('[data-modal-close]') : null;
      if (target && typeof chrome !== 'undefined' && typeof chrome.send === 'function') {
        chrome.send('ass.closeSelf', []);
      }
    });
  }

  window.assTheme = {
    apply,
    applyScoped,
    applyLiveBlend,
    clearLiveBlend,
    lerpOklab,
    computeSurfacePalette,
    blendPalettes,
    isDark,
    inspirePair,
    sanitizeImageGrid,
    sanitizeImageDataUrl,
    MAX_IMAGE_DATA_URL,
    isModal,
    get current() {
      return current;
    },
    lum,
    ratio,
    CONTRAST_FLOOR,
    DEFAULT,
    sendWithPromise,
    addWebUIListener,
  };
})();
