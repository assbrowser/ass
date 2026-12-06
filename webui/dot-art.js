// ass Shared Cushion-Lit Dot-Art & Turned-Mark ES Module
//
// Single shared renderer for ass://start, ass://theme, and ass://settings.
// Geometry rules (docs/DESIGN.md):
// - Turned mark: 1.18 width/height ratio; bowl (p=2.5) over two lobes (p=2.4)
//   built lobes-up and flipped so the cleft sits at the bottom center.
// - Honeycomb grid default (keeps rounded top round); matrix & spiral supported.
// - Cushion-lit dot shading with resting front light, pointer tracking,
//   loading spinner, dual counter-rotating agent lights, reduced-motion guard,
//   idle rAF throttling (~20 fps), and automatic hidden-tab pause.
// - A caller may pass `rest` (seconds): motion then eases to a stop that long
//   after the last pointer movement, and no frame is drawn until the next one.
// - Any picture becomes a dot grid through `convertImageToDotGrid`; the same
//   code runs in scripts/dot-art-gen.mjs.

export const TAU = Math.PI * 2;
export const HEIGHT = 2 / 1.18;
export const CLEFT = 0.15;
export const IDLE_FRAME_MS = 50;

export const norm = (x, y, z) => {
  const l = Math.hypot(x, y, z) || 1;
  return [x / l, y / l, z / l];
};

export const KEY_LIGHT = norm(-0.24, -0.28, 0.93);

export const parseHex = (v) => {
  if (typeof v !== 'string') return null;
  let s = v.trim();
  if (/^#[0-9a-f]{3}$/i.test(s)) {
    s = '#' + [...s.slice(1)].map((c) => c + c).join('');
  }
  return /^#[0-9a-f]{6}$/i.test(s) ? s.toLowerCase() : null;
};

const forms = Object.create(null);

function form(depth) {
  if (forms[depth]) return forms[depth];
  const H = HEIGHT;
  const h = 0.4 * H;
  const b = H - h;
  const pt = 2.4;
  const pb = 2.5;
  const ratio = (1 - (1 - depth / 0.4) ** pt) ** (1 / pt);
  const c = ratio / (1 + ratio);
  const a = 1 - c;
  const y0 = h - H / 2;
  const invB = 1 / b;
  const invA = 1 / a;
  const invH = 1 / h;
  const inside = (x, y) => {
    const ax = x < 0 ? -x : x;
    if (y >= y0) {
      const dy = (y - y0) * invB;
      return ax * ax * Math.sqrt(ax) + dy * dy * Math.sqrt(dy) <= 1;
    }
    return (Math.abs(ax - c) * invA) ** pt + ((y0 - y) * invH) ** pt <= 1;
  };
  const pw = (v, p) => Math.sign(v) * Math.abs(v) ** (2 / p);
  const N = 160;
  const halfBowl = N >> 1;
  const M = halfBowl + 1 + N + 1;
  const ox = new Float64Array(M);
  const oy = new Float64Array(M);
  let idx = 0;
  for (let i = 0; i <= halfBowl; i++) {
    const u = (i / N) * Math.PI;
    const bx = pw(Math.cos(u), pb);
    ox[idx] = bx < 0 ? 0 : bx;
    oy[idx] = -(y0 + b * pw(Math.sin(u), pb));
    idx++;
  }
  const end = Math.acos(-((c / a) ** (pt / 2)));
  for (let i = 0; i <= N; i++) {
    const u = (i / N) * end;
    const lx = c + a * pw(Math.cos(u), pt);
    ox[idx] = lx < 0 ? 0 : lx;
    oy[idx] = -(y0 - h * pw(Math.sin(u), pt));
    idx++;
  }
  const CHUNK = 24;
  const numChunks = Math.ceil(M / CHUNK);
  const cMinX = new Float64Array(numChunks);
  const cMaxX = new Float64Array(numChunks);
  const cMinY = new Float64Array(numChunks);
  const cMaxY = new Float64Array(numChunks);
  const cMidX = new Float64Array(numChunks);
  const cMidY = new Float64Array(numChunks);
  for (let c = 0; c < numChunks; c++) {
    const start = c * CHUNK;
    const endIdx = start + CHUNK < M ? start + CHUNK : M;
    let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
    for (let i = start; i < endIdx; i++) {
      const px = ox[i], py = oy[i];
      if (px < minX) minX = px;
      if (px > maxX) maxX = px;
      if (py < minY) minY = py;
      if (py > maxY) maxY = py;
    }
    cMinX[c] = minX;
    cMaxX[c] = maxX;
    cMinY[c] = minY;
    cMaxY[c] = maxY;
    const mid = (start + endIdx) >> 1;
    cMidX[c] = ox[mid];
    cMidY[c] = oy[mid];
  }
  const within = (x, y) => inside(x, -y);
  const nearInto = (x, y, out) => {
    const ax = x < 0 ? -x : x;
    let best = 9;
    let bx = 0;
    let by = 0;
    for (let c = 0; c < numChunks; c++) {
      const mx = cMidX[c];
      const my = cMidY[c];
      const d = (mx - ax) * (mx - ax) + (my - y) * (my - y);
      if (d < best) {
        best = d;
        bx = mx;
        by = my;
      }
    }
    for (let c = 0; c < numChunks; c++) {
      const dx = ax < cMinX[c] ? cMinX[c] - ax : ax > cMaxX[c] ? ax - cMaxX[c] : 0;
      const dy = y < cMinY[c] ? cMinY[c] - y : y > cMaxY[c] ? y - cMaxY[c] : 0;
      if (dx * dx + dy * dy >= best) continue;
      const start = c * CHUNK;
      const endIdx = start + CHUNK < M ? start + CHUNK : M;
      for (let i = start; i < endIdx; i++) {
        const px = ox[i];
        const py = oy[i];
        const d = (px - ax) * (px - ax) + (py - y) * (py - y);
        if (d < best) {
          best = d;
          bx = px;
          by = py;
        }
      }
    }
    out[0] = Math.sqrt(best);
    out[1] = x < 0 ? -bx : bx;
    out[2] = by;
  };
  const _nearTmp = new Float64Array(3);
  const near = (x, y) => {
    nearInto(x, y, _nearTmp);
    return [_nearTmp[0], _nearTmp[1], _nearTmp[2]];
  };
  let deepest = 0;
  const halfH = H * 0.5;
  for (let x = 0; x <= 1; x += 0.05) {
    if (1 - x <= deepest) break;
    for (let y = -0.85; y <= 0.85; y += 0.05) {
      if (halfH - Math.abs(y) <= deepest) continue;
      if (within(x, y)) {
        nearInto(x, y, _nearTmp);
        if (_nearTmp[0] > deepest) deepest = _nearTmp[0];
      }
    }
  }
  forms[depth] = { inside: within, near, nearInto, deepest, height: H };
  return forms[depth];
}

const cleftFor = (least) =>
  Math.min(0.3, Math.max(CLEFT, Math.round((least / HEIGHT) * 100) / 100));

const SAMPLES = Array.from({ length: 40 }, (_, i) => {
  const r = Math.sqrt((i + 0.5) / 40);
  const a = i * 2.399963229728653;
  return [r * Math.cos(a), r * Math.sin(a)];
});
const SAMPLES_X = Float64Array.from(SAMPLES, (p) => p[0]);
const SAMPLES_Y = Float64Array.from(SAMPLES, (p) => p[1]);

export function grid(pattern, n, add) {
  const s = 2 / n;
  if (pattern === 'spiral') {
    const count = Math.round(n * n * 1.1);
    for (let i = 0; i < count; i++) {
      const r = Math.sqrt((i + 0.5) / count) * 1.19;
      const a = i * 2.399963229728653;
      add(r * Math.cos(a), r * Math.sin(a));
    }
  } else if (pattern === 'matrix') {
    const m = Math.ceil(n / 2) + 2;
    for (let i = -m; i <= m; i++) {
      for (let j = -m; j <= m; j++) add((i + 0.5) * s, (j + 0.5) * s);
    }
  } else {
    const mx = Math.ceil(n / 2) + 2;
    const rise = (s * Math.sqrt(3)) / 2;
    const my = Math.ceil(1 / rise) + 2;
    for (let j = -my; j <= my; j++) {
      const y = j * rise;
      const off = j & 1 ? 0.5 : 0;
      for (let i = -mx; i <= mx; i++) {
        add((i + off) * s, y);
      }
    }
  }
}

const layoutCache = Object.create(null);

const _layoutNear = new Float64Array(3);

export function layout(pattern, n) {
  const key = pattern + ':' + n;
  if (layoutCache[key]) return layoutCache[key];
  const pts = [];
  const s = 2 / n;
  const cell = s * (pattern === 'honeycomb' ? 0.525 : 0.5642);
  const F = form(cleftFor(1.75 * s));
  const fastMargin = cell + 0.004;
  const halfH = HEIGHT * 0.5;
  grid(pattern, n, (x, y) => {
    const ax = x < 0 ? -x : x;
    const ay = y < 0 ? -y : y;
    if (ax > 1 + s || ay > halfH + s) return;
    const within = ax <= 1 && ay <= halfH && F.inside(x, y);
    if (!within && (ax > 1 + cell || ay > halfH + cell)) return;
    F.nearInto(x, y, _layoutNear);
    const dist = _layoutNear[0];
    let cover;
    if (dist > fastMargin) {
      if (!within) return;
      cover = 1;
    } else {
      let hits = 0;
      for (let i = 0; i < 40; i++) {
        if (F.inside(x + SAMPLES_X[i] * cell, y + SAMPLES_Y[i] * cell)) hits++;
      }
      cover = hits * 0.025;
      if (cover < 0.2) return;
    }
    const bx = _layoutNear[1];
    const by = _layoutNear[2];
    const q = within ? 1 - Math.min(1, dist / F.deepest) : 1;
    const out = (within ? -q : q) / (dist || 1);
    pts.push([
      x,
      y,
      (x - bx) * out,
      (y - by) * out,
      Math.sqrt(Math.max(0, 1 - q * q)),
      cover,
    ]);
  });
  layoutCache[key] = { pts, rmax: s * 0.5 };
  return layoutCache[key];
}

export function fitCanvas(canvas, maxDpr = 3) {
  const dpr = Math.min(window.devicePixelRatio || 1, maxDpr);
  const w = canvas.clientWidth;
  const h = canvas.clientHeight;
  const W = Math.round(w * dpr);
  const H = Math.round(h * dpr);
  if (canvas.width !== W || canvas.height !== H) {
    canvas.width = W;
    canvas.height = H;
  }
  const ctx = canvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  return [ctx, w, h];
}

// Cached 2D canvas surface updated via ResizeObserver + window resize so rAF
// never forces layout reads or allocates [ctx, w, h] tuples per frame.
function createSurface(canvas, maxDpr = 3, onResize) {
  let capDpr = maxDpr;
  let ctx = null;
  let w = 0;
  let h = 0;
  let dpr = 1;
  let boxLeft = 0;
  let boxTop = 0;
  let boxWidth = 0;
  let boxHeight = 0;
  let rectDirty = true;
  let hasDrawn = false;

  const syncSize = () => {
    const nextDpr = Math.min(window.devicePixelRatio || 1, capDpr);
    const nw = canvas.clientWidth;
    const nh = canvas.clientHeight;
    const W = Math.round(nw * nextDpr);
    const H = Math.round(nh * nextDpr);
    if (canvas.width !== W || canvas.height !== H) {
      canvas.width = W;
      canvas.height = H;
      hasDrawn = false;
    }
    if (!ctx) ctx = canvas.getContext('2d');
    const changed = nw !== w || nh !== h || nextDpr !== dpr;
    w = nw;
    h = nh;
    dpr = nextDpr;
    rectDirty = true;
    return changed;
  };

  const syncRect = () => {
    if (!rectDirty) return;
    const b = canvas.getBoundingClientRect();
    boxLeft = b.left;
    boxTop = b.top;
    boxWidth = b.width;
    boxHeight = b.height;
    rectDirty = false;
  };

  const prepare = (forceFit) => {
    if (forceFit || !ctx) syncSize();
    if (!ctx || w <= 0 || h <= 0 || canvas.width <= 0 || canvas.height <= 0) return false;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);
    return true;
  };

  const tint = (ink) => {
    if (!hasDrawn || !ctx || w <= 0 || h <= 0 || canvas.width <= 0 || canvas.height <= 0) return false;
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.globalCompositeOperation = 'source-in';
    ctx.globalAlpha = 1;
    ctx.fillStyle = ink;
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.restore();
    return true;
  };

  const handleResize = () => {
    if (syncSize() && w > 0 && h > 0 && onResize) onResize();
  };
  const onScroll = () => {
    rectDirty = true;
  };
  const ro =
    typeof ResizeObserver === 'function'
      ? new ResizeObserver(() => {
          if (syncSize() && w > 0 && h > 0 && onResize) onResize();
        })
      : null;
  if (ro) ro.observe(canvas);
  addEventListener('resize', handleResize);
  addEventListener('scroll', onScroll, { passive: true });

  return {
    get ctx() {
      return ctx;
    },
    get w() {
      return w;
    },
    get h() {
      return h;
    },
    get dpr() {
      return dpr;
    },
    get left() {
      return boxLeft;
    },
    get top() {
      return boxTop;
    },
    get boxWidth() {
      return boxWidth;
    },
    get boxHeight() {
      return boxHeight;
    },
    get hasDrawn() {
      return hasDrawn;
    },
    set hasDrawn(v) {
      hasDrawn = v;
    },
    setMaxDpr(next) {
      capDpr = next;
    },
    syncSize,
    syncRect,
    prepare,
    tint,
    destroy() {
      if (ro) ro.disconnect();
      removeEventListener('resize', handleResize);
      removeEventListener('scroll', onScroll);
    },
  };
}

// Writes [start0, end0, ...] angle intervals in [0, TAU] where a circle at (ox, oy)
// of radius r intersects [-pad, w + pad] x [-pad, h + pad]. Returns pair count * 2.
const _visH = new Float64Array(4);
const _visV = new Float64Array(6);
function visibleAngleRanges(ox, oy, r, w, h, pad, out) {
  if (!(r > 0)) return 0;
  const cMin = (-pad - ox) / r;
  const cMax = (w + pad - ox) / r;
  if (cMin > 1 || cMax < -1) return 0;
  const sMin = (-pad - oy) / r;
  const sMax = (h + pad - oy) / r;
  if (sMin > 1 || sMax < -1) return 0;
  if (cMin <= -1 && cMax >= 1 && sMin <= -1 && sMax >= 1) {
    out[0] = 0;
    out[1] = TAU;
    return 2;
  }
  let hn = 0;
  if (cMin <= -1 && cMax >= 1) {
    _visH[0] = 0;
    _visH[1] = TAU;
    hn = 2;
  } else {
    const a0 = cMax >= 1 ? 0 : Math.acos(cMax);
    const a1 = cMin <= -1 ? Math.PI : Math.acos(cMin);
    if (a1 >= a0) {
      _visH[hn++] = a0;
      _visH[hn++] = a1;
      if (TAU - a0 > TAU - a1) {
        _visH[hn++] = TAU - a1;
        _visH[hn++] = TAU - a0;
      }
    }
  }
  let vn = 0;
  if (sMin <= -1 && sMax >= 1) {
    _visV[0] = 0;
    _visV[1] = TAU;
    vn = 2;
  } else {
    const phi0 = sMin <= -1 ? -Math.PI * 0.5 : Math.asin(sMin);
    const phi1 = sMax >= 1 ? Math.PI * 0.5 : Math.asin(sMax);
    if (phi1 >= phi0) {
      if (phi0 < 0 && phi1 > 0) {
        _visV[vn++] = 0;
        _visV[vn++] = phi1;
        _visV[vn++] = TAU + phi0;
        _visV[vn++] = TAU;
      } else if (phi1 <= 0) {
        _visV[vn++] = TAU + phi0;
        _visV[vn++] = TAU + phi1;
      } else {
        _visV[vn++] = phi0;
        _visV[vn++] = phi1;
      }
      const l0 = Math.PI - phi1;
      const l1 = Math.PI - phi0;
      if (l1 >= l0) {
        _visV[vn++] = l0;
        _visV[vn++] = l1;
      }
    }
  }
  let n = 0;
  for (let hi = 0; hi < hn; hi += 2) {
    const ha = _visH[hi];
    const hb = _visH[hi + 1];
    for (let vi = 0; vi < vn; vi += 2) {
      const a = ha > _visV[vi] ? ha : _visV[vi];
      const b = hb < _visV[vi + 1] ? hb : _visV[vi + 1];
      if (b > a) {
        out[n++] = a;
        out[n++] = b;
      }
    }
  }
  return n;
}

export function drawDotArt(ctx, cx, cy, R, options = {}) {
  const pattern = options.pattern || 'honeycomb';
  const shape = options.shape || 'round';
  const n = options.n ?? 25;
  const { pts, rmax } = layout(pattern, n);
  const square = shape === 'square';
  const lights = options.lights || [KEY_LIGHT];
  const amb = options.amb ?? 0.3;
  const fill = options.fill ?? 0.88;
  ctx.beginPath();
  const flat = !!options.flat;
  const nLights = lights.length;
  for (let i = 0; i < pts.length; i++) {
    const pt = pts[i];
    let level = pt[5];
    if (!flat) {
      const nx = pt[2];
      const ny = pt[3];
      const nz = pt[4];
      let lit = 0;
      for (let j = 0; j < nLights; j++) {
        const l = lights[j];
        const d = nx * l[0] + ny * l[1] + nz * l[2];
        if (d > lit) lit = d;
      }
      level *= amb * (0.5 + 0.5 * nz) + (1 - amb) * lit;
    }
    const r = rmax * R * Math.sqrt(level > 1 ? 1 : level) * fill;
    if (r < 0.3) continue;
    const px = cx + pt[0] * R;
    const py = cy + pt[1] * R;
    if (square || r < 0.62) {
      const s = r * (square ? 0.88 : 0.886);
      ctx.rect(px - s, py - s, s * 2, s * 2);
    } else {
      ctx.moveTo(px + r, py);
      ctx.arc(px, py, r, 0, TAU);
    }
  }
  ctx.fill();
}

export function drawPatternSwatch(ctx, w, pattern, shape = 'round') {
  const R = w / 2;
  const r = (2 / 5) * 0.5 * R * 0.8;
  const square = shape === 'square';
  ctx.beginPath();
  grid(pattern, 5, (x, y) => {
    if (Math.hypot(x, y) > 0.86) return;
    const px = R + x * R;
    const py = R + y * R;
    if (square) {
      ctx.rect(px - r * 0.88, py - r * 0.88, r * 1.76, r * 1.76);
    } else {
      ctx.moveTo(px + r, py);
      ctx.arc(px, py, r, 0, TAU);
    }
  });
  ctx.fill();
}

// One paced animation driver per canvas using a single reusable rAF callback
// with timestamp delta throttling (full frame rate when `isActive()` is true).
// Nothing is pending while the document is hidden, in BFCache (pagehide),
// off screen (IntersectionObserver), detached, or after stop().
const MOTION_FRAME_MS = 36; // about 28 fps

function ticker(canvas, frameMs, tick, isActive) {
  let raf = 0;
  let timer = 0;
  let last = 0;
  let on = false;
  let seen = true; // until the observer's first, asynchronous report
  const io =
    typeof IntersectionObserver === 'function'
      ? new IntersectionObserver((entries) => {
          seen = entries[entries.length - 1].isIntersecting;
          if (seen) {
            last = 0;
            schedule();
          } else {
            cancel();
          }
        })
      : null;
  const live = () => on && seen && !document.hidden && canvas.isConnected;
  function cancel() {
    if (timer) clearTimeout(timer);
    timer = 0;
    if (raf) cancelAnimationFrame(raf);
    raf = 0;
  }
  function scheduleDelay(waitMs) {
    if (raf || timer || !live()) return;
    if (waitMs > 12) {
      timer = setTimeout(() => {
        timer = 0;
        if (!raf && live()) raf = requestAnimationFrame(step);
      }, waitMs);
    } else {
      raf = requestAnimationFrame(step);
    }
  }
  const step = (now) => {
    raf = 0;
    if (!live()) return;
    const budget = isActive && isActive() ? 0 : frameMs;
    if (budget > 0 && last > 0 && now - last < budget - 4) {
      scheduleDelay(Math.max(4, budget - 8 - (now - last)));
      return;
    }
    last = now;
    tick(now);
    schedule();
  };
  function schedule() {
    if (raf || timer || !live()) return;
    const budget = isActive && isActive() ? 0 : frameMs;
    const waitMs = budget > 0 && last > 0 ? budget - 8 - (performance.now() - last) : 0;
    scheduleDelay(waitMs);
  }
  const onVisibility = () => {
    if (document.hidden) cancel();
    else {
      last = 0;
      schedule();
    }
  };
  const onPageHide = () => cancel();
  const onPageShow = (e) => {
    if (e && e.persisted) last = 0;
    schedule();
  };
  return {
    start() {
      if (on) return;
      on = true;
      last = 0;
      document.addEventListener('visibilitychange', onVisibility);
      addEventListener('pagehide', onPageHide);
      addEventListener('pageshow', onPageShow);
      if (io) io.observe(canvas);
      schedule();
    },
    stop() {
      if (!on) return;
      on = false;
      cancel();
      if (io) io.disconnect();
      document.removeEventListener('visibilitychange', onVisibility);
      removeEventListener('pagehide', onPageHide);
      removeEventListener('pageshow', onPageShow);
    },
  };
}

// Motion that rests. `rate()` is 1 while the page was touched in the last
// `seconds`, and eases to 0 after; `step(dt)` advances it and returns true once
// it has come to rest, when the caller stops its loop. A pointer movement or
// the tab coming back calls `onWake`, which starts the loop again.
function restGovernor(seconds, onWake) {
  const restMs = seconds * 1000;
  let wokeAt = performance.now();
  let rate = 1;
  let resting = false;
  const wake = () => {
    wokeAt = performance.now();
    if (!resting) return;
    resting = false;
    onWake();
  };
  const onVisibility = () => {
    if (!document.hidden) wake();
  };
  document.addEventListener('pointermove', wake, { passive: true });
  document.addEventListener('visibilitychange', onVisibility);
  return {
    wake,
    rate: () => rate,
    step(dt) {
      const target = performance.now() - wokeAt < restMs ? 1 : 0;
      rate += (target - rate) * (1 - Math.exp(-dt * 3));
      if (target === 0 && rate < 0.02) {
        rate = 0;
        resting = true;
      }
      return resting;
    },
    destroy() {
      document.removeEventListener('pointermove', wake);
      document.removeEventListener('visibilitychange', onVisibility);
    },
  };
}

function normInto(out, x, y, z) {
  const l = Math.sqrt(x * x + y * y + z * z) || 1;
  out[0] = x / l;
  out[1] = y / l;
  out[2] = z / l;
}

export function mountDotArtHero(canvas, initial = {}) {
  const root = document.documentElement;
  const motion = matchMedia('(prefers-reduced-motion: reduce)');
  const dark = matchMedia('(prefers-color-scheme: dark)');

  const state = {
    pattern: initial.pattern || 'honeycomb',
    shape: initial.shape || 'round',
    density: initial.density ?? 12,
    mode: initial.mode || 'idle', // 'idle' | 'loading' | 'agent'
    trackPointer: initial.trackPointer !== false,
    fixedDots: initial.fixedDots || null,
    ink: parseHex(initial.ink) || null,
  };

  let ink = '#000000';
  const readInk = () => {
    ink =
      state.ink ||
      parseHex(getComputedStyle(canvas).getPropertyValue('--art-ink')) ||
      parseHex(getComputedStyle(canvas).getPropertyValue('--ink')) ||
      parseHex(getComputedStyle(root).getPropertyValue('--art-ink')) ||
      parseHex(getComputedStyle(root).getPropertyValue('--ink')) ||
      '#000000';
  };

  let pointerX = 0;
  let pointerY = 0;
  let hasPointer = false;
  let activeUntil = 0;
  let lastT = 0;
  let drift = 0; // the resting light's own clock: it slows to a stop at rest
  let rest = null;
  const light = [...KEY_LIGHT];
  const targetVec = [0, 0, 1];
  const lightOut = [0, 0, 1];
  const lightOut2 = [0, 0, 1];
  const singleLights = [lightOut];
  const dualLights = [lightOut, lightOut2];
  const drawOpts = {
    pattern: state.pattern,
    shape: state.shape,
    n: 25,
    lights: singleLights,
    amb: 0.5,
  };

  const t0 = performance.now();
  const clock = () => (performance.now() - t0) / 1000;

  const surface = createSurface(canvas, initial.maxDpr ?? 3, () => {
    draw(motion.matches ? 0 : clock(), false);
  });

  function draw(t, forceFit = false) {
    const dt = Math.max(0, t - lastT);
    lastT = t;
    drift += Math.min(dt, 0.1) * (rest ? rest.rate() : 1);
    const still = motion.matches;
    if (!surface.prepare(forceFit)) return;
    const ctx = surface.ctx;
    const w = surface.w;
    const h = surface.h;
    const size = Math.min(w, h);
    let lights;
    if (state.mode === 'agent' && !still) {
      const a = t * 1.8;
      normInto(lightOut, Math.cos(a) * 0.72, Math.sin(a) * 0.55, 0.52);
      normInto(lightOut2, Math.cos(-a + Math.PI) * 0.72, Math.sin(-a + Math.PI) * 0.55, 0.52);
      lights = dualLights;
    } else if (state.mode === 'loading' && !still) {
      const a = t * 3.1;
      normInto(lightOut, Math.cos(a) * 0.75, Math.sin(a) * 0.65, 0.45);
      lights = singleLights;
    } else {
      if (hasPointer && !still && state.trackPointer) {
        surface.syncRect();
        const bw = surface.boxWidth;
        if (bw > 0) {
          let x = (pointerX - (surface.left + bw / 2)) / (bw * 0.75);
          let y = (pointerY - (surface.top + surface.boxHeight / 2)) / (bw * 0.75);
          const l = Math.sqrt(x * x + y * y);
          if (l > 0.92) {
            x *= 0.92 / l;
            y *= 0.92 / l;
          }
          normInto(targetVec, x, y, Math.sqrt(Math.max(0.06, 1 - x * x - y * y)));
        } else {
          normInto(targetVec, KEY_LIGHT[0], KEY_LIGHT[1], KEY_LIGHT[2]);
        }
      } else {
        const a = still ? 0 : drift * 0.22;
        normInto(targetVec, -0.24 + Math.cos(a) * 0.2, -0.28 + Math.sin(a) * 0.14, 0.93);
      }
      const k = still ? 1 : 1 - Math.exp(-Math.min(dt, 0.05) * 6.5);
      for (let i = 0; i < 3; i++) light[i] += (targetVec[i] - light[i]) * k;
      normInto(lightOut, light[0], light[1], light[2]);
      lights = singleLights;
    }

    ctx.fillStyle = ink;
    drawOpts.pattern = state.pattern;
    drawOpts.shape = state.shape;
    drawOpts.n = state.fixedDots ?? state.density * 3 - 2;
    drawOpts.lights = lights;
    drawDotArt(ctx, w / 2, h / 2, size * 0.48, drawOpts);
    surface.hasDrawn = true;
  }

  const loop = ticker(
    canvas,
    MOTION_FRAME_MS,
    () => {
      const before = lastT;
      draw(clock(), false);
      // At rest the light has stopped and nothing more is drawn. The spinner
      // and the agent lights never rest.
      if (rest && state.mode === 'idle' && rest.step(Math.min(lastT - before, 0.1))) loop.stop();
    },
    () => performance.now() < activeUntil,
  );

  // Reduced motion: one frame, no timer and no animation frame.
  function start() {
    if (motion.matches) {
      loop.stop();
      lastT = 0;
      draw(0, true);
    } else {
      const nowT = clock();
      lastT = nowT;
      draw(nowT, true);
      loop.start();
    }
  }
  if (initial.rest > 0) {
    rest = restGovernor(initial.rest, () => {
      if (motion.matches) return;
      lastT = clock();
      loop.start();
    });
  }

  const redraw = (forceFit = true) => {
    readInk();
    draw(motion.matches ? 0 : clock(), forceFit);
  };

  const onPointerMove = (e) => {
    pointerX = e.clientX;
    pointerY = e.clientY;
    hasPointer = true;
    activeUntil = performance.now() + 1200;
  };
  const onPointerLeave = () => {
    hasPointer = false;
    activeUntil = performance.now() + 1200;
  };
  const onDarkChange = () => redraw(false);

  dark.addEventListener('change', onDarkChange);
  motion.addEventListener('change', start);
  if (state.trackPointer) {
    root.addEventListener('pointermove', onPointerMove);
    root.addEventListener('pointerleave', onPointerLeave);
  }

  readInk();
  start();

  return {
    setInk(nextInk) {
      const prevStateInk = state.ink;
      const prevInk = ink;
      const parsed = parseHex(nextInk);
      state.ink = parsed || null;
      if (parsed) {
        ink = parsed;
      } else {
        readInk();
      }
      if (state.ink === prevStateInk && ink === prevInk) return;
      if (ink === prevInk) return;
      if (surface.tint(ink)) return;
      draw(motion.matches ? 0 : clock(), false);
    },
    update(patch = {}) {
      if (patch.pattern) state.pattern = patch.pattern;
      if (patch.shape) state.shape = patch.shape;
      if (typeof patch.density === 'number') state.density = patch.density;
      if (patch.mode) state.mode = patch.mode;
      if ('fixedDots' in patch) state.fixedDots = patch.fixedDots;
      if ('ink' in patch) state.ink = parseHex(patch.ink) || null;
      redraw(false);
      if (rest && patch.mode) rest.wake();
    },
    redraw,
    destroy() {
      loop.stop();
      if (rest) rest.destroy();
      surface.destroy();
      dark.removeEventListener('change', onDarkChange);
      motion.removeEventListener('change', start);
      if (state.trackPointer) {
        root.removeEventListener('pointermove', onPointerMove);
        root.removeEventListener('pointerleave', onPointerLeave);
      }
    },
  };
}

// ---------------------------------------------------------------------------
// Generative Monochrome Dot-Art Scene Engine (`mountDotArtScene`)
//
// Four gallery-grade 60 fps mathematical compositions driven purely by `--ink`:
//   - "horizon"  : Braun/TE architectural halftone dial framing the turned ass mark
//   - "converge" : 3D halftone Möbius / braided laminar flow sculpture (zero mascot)
//   - "shield"   : optical Moiré halftone lens & acoustic diffraction field (zero mascot)
//   - "orbital"  : 3D Fibonacci-sphere + toroidal Lissajous halftone lattice (zero mascot)
//
// Zero per-frame heap allocations in hot loops via pre-allocated depth buckets.
// ---------------------------------------------------------------------------

const clamp = (v, lo, hi) => (v < lo ? lo : v > hi ? hi : v);
const lerp = (a, b, t) => a + (b - a) * t;
const smoothstep = (e0, e1, x) => {
  const t = clamp((x - e0) / (e1 - e0 || 1), 0, 1);
  return t * t * (3 - 2 * t);
};

const GOLDEN_ANGLE = 2.399963229728653;

function addDot(ctx, x, y, r, square) {
  if (r < 0.26) return;
  if (square || r < 0.62) {
    const s = r * (square ? 0.88 : 0.886);
    ctx.rect(x - s, y - s, s * 2, s * 2);
  } else {
    ctx.moveTo(x + r, y);
    ctx.arc(x, y, r, 0, TAU);
  }
}

// Pre-allocated O(N) painter's-algorithm depth bucket buffers (zero GC per frame)
const MAX_SCENE_DOTS = 8000;
const BUCKET_COUNT = 8;
const _dotX = new Float32Array(MAX_SCENE_DOTS);
const _dotY = new Float32Array(MAX_SCENE_DOTS);
const _dotR = new Float32Array(MAX_SCENE_DOTS);
const _dotSq = new Uint8Array(MAX_SCENE_DOTS);
const _dotNext = new Int32Array(MAX_SCENE_DOTS);
const _bucketHead = new Int32Array(BUCKET_COUNT);
let _dotCount = 0;

const _shield = {
  w: 0, h: 0, cx: 0, cy: 0, base: 0, unit: 1, lensR: 1, invLensR: 1,
  lensThreshold: 1, invRimWidth: 1, invFresnelSpan: 1,
  e1x: 0, e1y: 0, e2x: 0, e2y: 0, e3x: 0, e3y: 0,
  k1: 0, k2: 0, k3: 0, km: 0, kf: 0, t1: 0, t2: 0, t3: 0, tm: 0, tf: 0,
  calmBreathPhase: 0, sleepRate: 1, sleepScale: 1, shieldMix: 1, alpha: 1, square: false,
};

function plotShieldDot(sx, sy) {
  const s = _shield;
  const edgeX = smoothstep(8, 34, sx) * smoothstep(8, 34, s.w - sx);
  const edgeY = smoothstep(46, 94, sy) * smoothstep(50, 98, s.h - sy);
  const edge = edgeX * edgeY;
  if (edge < 0.04) return;

  const dx = sx - s.cx;
  const dy = sy - s.cy;
  const d = Math.sqrt(dx * dx + dy * dy);
  const rimDelta = (d - s.lensR) * s.invRimWidth;
  const rimClear = 1 - Math.exp(-(rimDelta * rimDelta)) * 0.88 * s.shieldMix;

  const d1x = sx - s.e1x;
  const d1y = sy - s.e1y;
  const d2x = sx - s.e2x;
  const d2y = sy - s.e2y;
  const d3x = sx - s.e3x;
  const d3y = sy - s.e3y;
  const d1 = Math.sqrt(d1x * d1x + d1y * d1y);
  const d2 = Math.sqrt(d2x * d2x + d2y * d2y);
  const d3 = Math.sqrt(d3x * d3x + d3y * d3y);
  const w1 = Math.sin(d1 * s.k1 - s.t1);
  const w2 = Math.sin(d2 * s.k2 - s.t2);
  const w3 = Math.sin(d3 * s.k3 - s.t3);
  const moire = Math.cos((d1 - d2) * s.km + s.tm);
  let rawWave = ((w1 + w2 + w3 * 0.82) / 2.82) * 0.68 + moire * 0.32;
  if (s.shieldMix > 0.02 && d > s.lensThreshold) {
    const dr = d - s.lensR;
    const fresnel = Math.sin(dr * s.kf - s.tf) * Math.exp(-dr * s.invFresnelSpan);
    rawWave = clamp(rawWave + fresnel * 0.62 * s.shieldMix, -1, 1);
  }
  const extEnergy = 0.5 + 0.5 * rawWave;
  const extSharp = Math.pow(extEnergy, 1.48);

  if (d < s.lensR) {
    const radialNorm = d * s.invLensR;
    const calmBreath = 0.5 + 0.5 * Math.sin(s.calmBreathPhase - radialNorm * 4.8);
    const cD = (radialNorm - 0.54) / 0.14;
    const kD = (radialNorm - 0.22) / 0.1;
    const crystalRing = Math.exp(-(cD * cD)) * 0.22;
    const coreRing = Math.exp(-(kD * kD)) * 0.28;
    const centerCut = smoothstep(0.05, 0.13, radialNorm);
    const calmVal = (0.38 + calmBreath * 0.34 + crystalRing + coreRing) * s.sleepScale * centerCut;

    const calmDotR = (0.58 + calmVal * 1.28) * s.unit * smoothstep(1.02, 0.88, radialNorm);
    const chaosDotR = (0.28 + extSharp * 2.38) * s.unit;
    const dotR = lerp(chaosDotR, calmDotR, s.shieldMix) * edge * rimClear * s.alpha;
    const depth = lerp(0.14 + extSharp * 0.84, 0.52 + calmVal * 0.44, s.shieldMix);
    pushDot(sx, sy, dotR, clamp(depth, 0, 1), s.shieldMix > 0.5 ? false : s.square);
  } else {
    const radialFade = smoothstep(s.base * 0.68, s.lensR * 1.04, d);
    const r = (0.26 + extSharp * 2.38) * s.unit * edge * rimClear * (0.58 + 0.42 * radialFade) * s.alpha;
    const depth = clamp(0.1 + extSharp * 0.88, 0, 1);
    pushDot(sx, sy, r, depth, s.square);
  }
}

// Hoisted scratch buffers for 3D Möbius & scene light vectors
const CONV_P0 = new Float32Array(3);
const CONV_PU = new Float32Array(3);
const CONV_PV = new Float32Array(3);

function evalMobius(u, v, twistShift, swell, flowPhase, out) {
  const harmonic = 3 * u + twistShift * 0.45;
  const majorR = 0.64 + 0.13 * Math.cos(harmonic);
  const cu = Math.cos(u);
  const su = Math.sin(u);

  const x0 = majorR * cu * 0.94;
  const y0 = majorR * su * 1.12;
  const z0 = 0.24 * Math.sin(harmonic);

  const twist = 1.5 * u + twistShift * 0.5;
  const ct = Math.cos(twist);
  const st = Math.sin(twist);

  const halfW = (0.295 + swell * 0.045) * (1 + 0.14 * Math.sin(2 * u - flowPhase * 0.6));
  const ribS = v * halfW;

  const laminarRipple = Math.sin(u * 4 - flowPhase * 2.2 + v * 2.4) * 0.022;
  const shift = ribS * ct - laminarRipple * st;
  out[0] = x0 + cu * shift;
  out[1] = y0 + su * shift * 1.06;
  out[2] = z0 + ribS * st + laminarRipple * ct;
}

function resetBuckets() {
  _dotCount = 0;
  _bucketHead.fill(-1);
}

function pushDot(x, y, r, depthNorm, square) {
  if (r < 0.24 || _dotCount >= MAX_SCENE_DOTS) return;
  const idx = _dotCount++;
  const b = clamp(Math.floor(depthNorm * BUCKET_COUNT), 0, BUCKET_COUNT - 1);
  _dotX[idx] = x;
  _dotY[idx] = y;
  _dotR[idx] = r;
  _dotSq[idx] = square ? 1 : 0;
  _dotNext[idx] = _bucketHead[b];
  _bucketHead[b] = idx;
}

function flushBuckets(ctx, baseAlpha, minAlpha = 0.16, maxAlpha = 0.98) {
  for (let b = 0; b < BUCKET_COUNT; b++) {
    let idx = _bucketHead[b];
    if (idx === -1) continue;
    const t = b / (BUCKET_COUNT - 1);
    ctx.globalAlpha = lerp(minAlpha, maxAlpha, t) * baseAlpha;
    ctx.beginPath();
    while (idx !== -1) {
      addDot(ctx, _dotX[idx], _dotY[idx], _dotR[idx], _dotSq[idx] === 1);
      idx = _dotNext[idx];
    }
    ctx.fill();
  }
}

// Precomputed 560-point 3D Fibonacci geodesic sphere coordinates (unit sphere)
const FIB_COUNT = 560;
const FIB_X = new Float32Array(FIB_COUNT);
const FIB_Y = new Float32Array(FIB_COUNT);
const FIB_Z = new Float32Array(FIB_COUNT);
const FIB_LAT = new Float32Array(FIB_COUNT);
const FIB_LON = new Float32Array(FIB_COUNT);
for (let i = 0; i < FIB_COUNT; i++) {
  const y = 1 - (2 * (i + 0.5)) / FIB_COUNT;
  const rad = Math.sqrt(Math.max(0, 1 - y * y));
  const theta = i * GOLDEN_ANGLE;
  FIB_X[i] = Math.cos(theta) * rad;
  FIB_Y[i] = y;
  FIB_Z[i] = Math.sin(theta) * rad;
  FIB_LAT[i] = Math.asin(clamp(y, -1, 1));
  FIB_LON[i] = theta % TAU;
}

// Per-source harmonic signatures for Scene 2 ("converge")
const CONVERGE_PROFILES = {
  fresh: { yaw: 0.0, pitch: 0.56, twist: 0.0, speed: 0.32, swell: 0.0 },
  chrome: { yaw: 0.42, pitch: 0.48, twist: 0.45, speed: 0.52, swell: 0.22 },
  safari: { yaw: -0.36, pitch: 0.64, twist: 0.95, speed: 0.46, swell: 0.18 },
  dia: { yaw: 0.24, pitch: 0.42, twist: 1.45, speed: 0.56, swell: 0.26 },
  arc: { yaw: -0.52, pitch: 0.52, twist: 1.95, speed: 0.5, swell: 0.24 },
  zen: { yaw: 0.12, pitch: 0.68, twist: 2.45, speed: 0.44, swell: 0.2 },
};

export function mountDotArtScene(canvas, initial = {}) {
  const root = document.documentElement;
  const motion = matchMedia('(prefers-reduced-motion: reduce)');
  const dark = matchMedia('(prefers-color-scheme: dark)');

  const state = {
    scene: initial.scene || 'horizon',
    prevScene: initial.scene || 'horizon',
    sceneBlend: 1,
    pattern: initial.pattern || 'honeycomb',
    shape: initial.shape || 'round',
    tabLayout: initial.tabLayout || 'sidebar',
    importSource: initial.importSource || 'fresh',
    shieldEnabled: initial.shieldEnabled !== false,
    sleepPolicy: initial.sleepPolicy || 'balanced',
    cleanUrls: initial.cleanUrls !== false,
    agentState: initial.agentState || 'paused', // 'paused' | 'active' | 'takeover'
    trackPointer: initial.trackPointer !== false,
  };

  let ink = '#000000';
  const readPalette = () => {
    const cs = getComputedStyle(root);
    ink = parseHex(cs.getPropertyValue('--ink')) || '#000000';
  };

  // Spring-damped pointer parallax in normalized [-1, 1]
  let targetPx = 0;
  let targetPy = 0;
  let px = 0;
  let py = 0;
  let vx = 0;
  let vy = 0;

  // Smoothly animated scene scalars
  let layoutMix = state.tabLayout === 'top' ? 1 : 0;
  let shieldMix = state.shieldEnabled ? 1 : 0;
  let cleanMix = state.cleanUrls ? 1 : 0;
  let activeMix = state.agentState === 'active' ? 1 : 0;
  let takeoverMix = state.agentState === 'takeover' ? 1 : 0;
  let pulse = 0;
  let pulseHead = 0;
  let orbitalPhase = 0.72;
  let convergePhase = 0.42;

  const curConv = { ...CONVERGE_PROFILES[state.importSource] || CONVERGE_PROFILES.fresh };

  // -------------------------------------------------------------------------
  // Scene 1: "horizon" — architectural halftone dial framing the turned ass mark.
  // -------------------------------------------------------------------------
  function renderHorizon(ctx, w, h, t, alpha) {
    if (alpha <= 0.01) return;
    const cx = w * 0.5;
    const cy = h * 0.495;
    const base = Math.min(w, h);
    const unit = clamp(base / 440, 0.68, 1.18);
    const markR = base * 0.256;
    const dialR = base * 0.402;
    const square = state.shape === 'square';
    const isMatrix = state.pattern === 'matrix';
    const isSpiral = state.pattern === 'spiral';

    // Spring-damped directional key light + subtle ambient drift
    const driftX = Math.cos(t * 0.22) * 0.06;
    const driftY = Math.sin(t * 0.18) * 0.05;
    const lx = -0.28 + driftX + px * 0.44;
    const ly = -0.34 + driftY + py * 0.38;
    const lz = 0.89;
    const lLen = Math.hypot(lx, ly, lz) || 1;
    const Lx = lx / lLen;
    const Ly = ly / lLen;
    const Lz = lz / lLen;

    // Half-vector for specular highlight on the cushion-lit mark
    const hx = Lx;
    const hy = Ly;
    const hz = Lz + 1;
    const hLen = Math.hypot(hx, hy, hz) || 1;
    const Hx = hx / hLen;
    const Hy = hy / hLen;
    const Hz = hz / hLen;

    // Subtle opposite rim light to carve the lower-right contour cleanly
    const rx0 = 0.64 - px * 0.22;
    const ry0 = 0.5 - py * 0.18;
    const rz0 = 0.58;
    const rLen = Math.sqrt(rx0 * rx0 + ry0 * ry0 + rz0 * rz0) || 1;
    const rimX = rx0 / rLen;
    const rimY = ry0 / rLen;
    const rimZ = rz0 / rLen;
    const lightAngle = Math.atan2(Ly, Lx);

    // Two gentle parallax planes: quiet dial plane behind, cushion-lit mark in front
    const dialCx = cx + px * 3.0;
    const dialCy = cy + py * 2.5;
    const markCx = cx + px * 8.5;
    const markCy = cy + py * 6.5;

    resetBuckets();

    // 1. Primary outer precision vernier dial (72 ticks @ 5 deg, Braun watch graduation)
    // Smoothly rotates bearing index by 30 deg when toggling Sidebar vs Top Tabs
    const ticks = 72;
    const dialSpin = t * 0.012 + layoutMix * (Math.PI / 6);
    for (let i = 0; i < ticks; i++) {
      const a = (i / ticks) * TAU + dialSpin;
      const ca = Math.cos(a);
      const sa = Math.sin(a);
      const sheen = 0.5 + 0.5 * Math.cos(a - lightAngle);
      const isCardinal = i % 18 === 0;
      const isMajor = i % 6 === 0;

      const tickSq = square || isMatrix;
      if (isCardinal) {
        // 3-dot precision cardinal bearing index
        const dDepth = clamp(0.5 + sheen * 0.48, 0, 1);
        pushDot(dialCx + ca * (dialR - 5.6 * unit), dialCy + sa * (dialR - 5.6 * unit), 1.12 * unit * alpha, dDepth * 0.82, tickSq);
        pushDot(dialCx + ca * dialR, dialCy + sa * dialR, (1.52 + sheen * 0.34) * unit * alpha, dDepth, tickSq);
        pushDot(dialCx + ca * (dialR + 6.4 * unit), dialCy + sa * (dialR + 6.4 * unit), 1.04 * unit * alpha, dDepth * 0.76, tickSq);
      } else if (isMajor) {
        // Twin-dot 30-degree hour index
        const dDepth = clamp(0.4 + sheen * 0.48, 0, 1);
        pushDot(dialCx + ca * dialR, dialCy + sa * dialR, (1.26 + sheen * 0.28) * unit * alpha, dDepth, tickSq);
        pushDot(dialCx + ca * (dialR + 5.2 * unit), dialCy + sa * (dialR + 5.2 * unit), 0.84 * unit * alpha, dDepth * 0.7, tickSq);
      } else {
        // Fine 5-degree hairline tick dot
        const dDepth = clamp(0.2 + sheen * 0.42, 0, 1);
        pushDot(dialCx + ca * dialR, dialCy + sa * dialR, (0.66 + sheen * 0.34) * unit * alpha, dDepth, false);
      }
    }

    // 2. Two quiet fine-pitched concentric halftone latitude orbits softly lit by pointer tilt
    const ringSq = square || isMatrix;
    for (let ringIdx = 0; ringIdx < 2; ringIdx++) {
      const rRad = ringIdx === 0 ? base * 0.348 : base * 0.306;
      const rCount = ringIdx === 0 ? 60 : 48;
      const rMin = ringIdx === 0 ? 0.54 : 0.46;
      const rMax = ringIdx === 0 ? 1.2 : 1.0;
      const dScale = ringIdx === 0 ? 0.72 : 0.58;
      const rPhase = ringIdx === 0 ? -t * 0.008 : t * 0.006;
      for (let i = 0; i < rCount; i++) {
        const a = (i / rCount) * TAU + rPhase;
        const sheen = 0.5 + 0.5 * Math.cos(a - lightAngle);
        const r = lerp(rMin, rMax, Math.pow(sheen, 1.45)) * unit * alpha;
        const depth = clamp((0.14 + sheen * 0.65) * dScale, 0, 1);
        pushDot(
          dialCx + Math.cos(a) * rRad,
          dialCy + Math.sin(a) * rRad,
          r,
          depth,
          ringSq,
        );
      }
    }

    // 3. Pattern-responsive architectural geometry (quiet, symmetric, zero clutter)
    if (isMatrix) {
      // Orthogonal Braun ET66 cardinal calibration rulers + 45-deg registration reticles
      const axisStart = base * 0.314;
      const axisEnd = base * 0.432;
      const steps = 4;
      for (let dir = 0; dir < 4; dir++) {
        const a = dir * (Math.PI * 0.5) + layoutMix * (Math.PI / 4);
        const ca = Math.cos(a);
        const sa = Math.sin(a);
        const sheen = 0.5 + 0.5 * Math.cos(a - lightAngle);
        for (let k = 0; k <= steps; k++) {
          const rad = lerp(axisStart, axisEnd, k / steps);
          pushDot(
            dialCx + ca * rad,
            dialCy + sa * rad,
            (0.68 + sheen * 0.32) * unit * alpha,
            clamp(0.28 + sheen * 0.45, 0, 1),
            true,
          );
        }
      }
      const regDist = dialR * 0.84;
      const regOff = 3.5 * unit;
      for (let q = 0; q < 4; q++) {
        const qa = (q + 0.5) * (Math.PI * 0.5);
        const qx = dialCx + Math.cos(qa) * regDist;
        const qy = dialCy + Math.sin(qa) * regDist;
        const sheen = 0.5 + 0.5 * Math.cos(qa - lightAngle);
        const rReg = (0.72 + sheen * 0.25) * unit * alpha;
        const dReg = clamp(0.24 + sheen * 0.4, 0, 1);
        pushDot(qx - regOff, qy - regOff, rReg, dReg, true);
        pushDot(qx + regOff, qy - regOff, rReg, dReg, true);
        pushDot(qx - regOff, qy + regOff, rReg, dReg, true);
        pushDot(qx + regOff, qy + regOff, rReg, dReg, true);
      }
    } else if (isSpiral) {
      // Airy golden-angle phyllotaxis calibration annulus strictly between inner & outer dial
      const innerR = base * 0.31;
      const outerR = base * 0.394;
      const count = 132;
      for (let i = 0; i < count; i++) {
        const u = (i + 0.5) / count;
        const rad = Math.sqrt(lerp(innerR * innerR, outerR * outerR, u));
        const a = i * GOLDEN_ANGLE + t * 0.015;
        const sheen = 0.5 + 0.5 * Math.cos(a - lightAngle);
        const bandFade = Math.sin(u * Math.PI);
        const r = (0.44 + sheen * 0.72) * (0.55 + 0.45 * bandFade) * unit * alpha;
        pushDot(
          dialCx + Math.cos(a) * rad,
          dialCy + Math.sin(a) * rad,
          r,
          clamp(0.16 + sheen * 0.56, 0, 1),
          square,
        );
      }
    } else {
      // Honeycomb default: 6 precision 60-degree hexagonal bearing indices
      const hexInner = base * 0.318;
      const hexOuter = base * 0.386;
      for (let k = 0; k < 6; k++) {
        const a = (k / 6) * TAU - Math.PI / 6 + dialSpin;
        const ca = Math.cos(a);
        const sa = Math.sin(a);
        const sheen = 0.5 + 0.5 * Math.cos(a - lightAngle);
        for (let s = 0; s < 3; s++) {
          const rad = lerp(hexInner, hexOuter, s / 2);
          const rHex = (0.64 + sheen * 0.36) * unit * alpha;
          pushDot(
            dialCx + ca * rad,
            dialCy + sa * rad,
            rHex,
            clamp(0.24 + sheen * 0.46, 0, 1),
            square,
          );
        }
      }
    }

    ctx.save();
    ctx.fillStyle = ink;
    // Flush architectural dial crisply so negative space & hero mark lead
    flushBuckets(ctx, alpha, 0.22, 0.72);

    // 5. 3D cushion-lit turned ass mark
    // Always honeycomb + round dots per docs/DESIGN.md; 27-dot pitch for specular grid precision
    const { pts, rmax } = layout('honeycomb', 27);
    const scaledMarkR = markR * (0.96 + 0.04 * alpha);
    ctx.globalAlpha = alpha;
    ctx.beginPath();
    for (const [x, y, nx, ny, nz, cover] of pts) {
      const diff = Math.max(0, nx * Lx + ny * Ly + nz * Lz);
      const rimLit = Math.max(0, nx * rimX + ny * rimY + nz * rimZ) * 0.34;
      const spec = Math.pow(Math.max(0, nx * Hx + ny * Hy + nz * Hz), 5.0) * 0.24;
      const amb = 0.26 * (0.45 + 0.55 * nz);
      const tone = clamp(amb + 0.64 * diff + rimLit + spec, 0.14, 1.0);
      const r = rmax * scaledMarkR * Math.sqrt(cover * tone) * 0.91;
      if (r < 0.28) continue;
      const dx = markCx + x * scaledMarkR;
      const dy = markCy + y * scaledMarkR;
      ctx.moveTo(dx + r, dy);
      ctx.arc(dx, dy, r, 0, TAU);
    }
    ctx.fill();
    ctx.restore();
  }

  // -------------------------------------------------------------------------
  // Scene 2: "converge" — 3D Halftone Möbius / Braided Laminar Flow Sculpture
  // ZERO ass mark, ZERO browser doodles — 1,600+ depth-sorted micro-dots
  // -------------------------------------------------------------------------
  function renderConverge(ctx, w, h, t, alpha) {
    if (alpha <= 0.01) return;
    const cx = w * 0.5 + px * 7;
    const cy = h * 0.495 + py * 7;
    const base = Math.min(w, h);
    const scaleR = base * 0.375;
    const unit = clamp(base / 440, 0.68, 1.18);
    const square = state.shape === 'square';

    const lx = -0.32 + px * 0.44;
    const ly = -0.38 + py * 0.36;
    const lz = 0.87;
    const lLen = Math.sqrt(lx * lx + ly * ly + lz * lz) || 1;
    const Lx = lx / lLen;
    const Ly = ly / lLen;
    const Lz = lz / lLen;

    const rotY = curConv.yaw + px * 0.36 + Math.sin(t * 0.22) * 0.14;
    const rotX = curConv.pitch + py * 0.28 + Math.cos(t * 0.19) * 0.08;
    const cosY = Math.cos(rotY);
    const sinY = Math.sin(rotY);
    const cosX = Math.cos(rotX);
    const sinX = Math.sin(rotX);

    const twistShift = curConv.twist + convergePhase;
    const hasSource = state.importSource && state.importSource !== 'fresh';
    const flowPhase = convergePhase * 1.45;
    const swell = curConv.swell;
    const p0 = CONV_P0;
    const pu = CONV_PU;
    const pv = CONV_PV;

    resetBuckets();

    // 1. Primary 3D Halftone Möbius Ribbon (124 longitudinal × 11 laminar filaments = 1,364 dots)
    const uSteps = 124;
    const vSteps = 11;
    const du = TAU / uSteps;
    const epsU = 0.015;
    const epsV = 0.04;

    for (let j = 0; j < vSteps; j++) {
      const vBase = (j / (vSteps - 1)) * 2 - 1; // -1 .. +1 across ribbon width
      const edgeRim = Math.abs(vBase);
      const uStagger =
        state.pattern === 'matrix'
          ? 0
          : state.pattern === 'spiral'
            ? (j * 0.37) * du
            : (j & 1) * 0.5 * du;

      for (let i = 0; i < uSteps; i++) {
        const u = i * du + uStagger;
        evalMobius(u, vBase, twistShift, swell, flowPhase, p0);
        evalMobius(u + epsU, vBase, twistShift, swell, flowPhase, pu);
        evalMobius(u, vBase + epsV, twistShift, swell, flowPhase, pv);

        // Analytic tangent vectors & surface normal (non-orientable -> double-sided lighting)
        const tux = pu[0] - p0[0];
        const tuy = pu[1] - p0[1];
        const tuz = pu[2] - p0[2];
        const tvx = pv[0] - p0[0];
        const tvy = pv[1] - p0[1];
        const tvz = pv[2] - p0[2];

        const n0x = tuy * tvz - tuz * tvy;
        const n0y = tuz * tvx - tux * tvz;
        const n0z = tux * tvy - tuy * tvx;
        const nLen = Math.sqrt(n0x * n0x + n0y * n0y + n0z * n0z) || 1;
        const nx = n0x / nLen;
        const ny = n0y / nLen;
        const nz = n0z / nLen;

        // Rotate point & normal into camera space (Y yaw then X pitch)
        const x1 = p0[0] * cosY + p0[2] * sinY;
        const z1 = -p0[0] * sinY + p0[2] * cosY;
        const y2 = p0[1] * cosX - z1 * sinX;
        const z2 = p0[1] * sinX + z1 * cosX;

        const nx1 = nx * cosY + nz * sinY;
        const nz1 = -nx * sinY + nz * cosY;
        const ny2 = ny * cosX - nz1 * sinX;
        const nz2 = ny * sinX + nz1 * cosX;

        const persp = 3.1 / (3.1 - z2 * 0.92);
        const sx = cx + x1 * scaleR * persp;
        const sy = cy + y2 * scaleR * persp;

        // Double-sided specular + diffuse lighting + silhouette edge emphasis
        const ndl = Math.abs(nx1 * Lx + ny2 * Ly + nz2 * Lz);
        const facing = Math.abs(nz2);
        const rimGlow = Math.pow(1 - facing, 2.2) * 0.55;
        const edgeHighlight = smoothstep(0.72, 1.0, edgeRim) * 0.42;

        // Traveling laminar flow crest & organic source-selection ripple wave
        const laminar = 0.5 + 0.5 * Math.sin(u * 3 - flowPhase * 2.4 + vBase * 1.4);
        let pulseBoost = 0;
        if (pulse > 0.005) {
          let dWave = Math.abs(((u - pulseHead) % TAU + TAU + Math.PI) % TAU - Math.PI);
          pulseBoost = Math.exp(-dWave * dWave * 3.8) * pulse * 1.15;
        }

        const depthNorm = clamp((z2 + 1.05) / 2.1, 0, 1);
        const baseDot = 0.55 + ndl * 1.48 + rimGlow * 0.85 + edgeHighlight * 0.7 + (hasSource ? laminar * 0.42 : laminar * 0.22);
        const r = (baseDot + pulseBoost) * unit * persp * lerp(0.68, 1.12, depthNorm) * alpha;
        pushDot(sx, sy, r, clamp(depthNorm * 0.82 + ndl * 0.18 + pulseBoost * 0.2, 0, 1), square);
      }
    }

    // 2. Counter-braided fine laminar flow core filaments (3 strands × 88 dots = 264 dots)
    const braidStrands = 3;
    const braidSteps = 88;
    for (let s = 0; s < braidStrands; s++) {
      const sOff = (s / braidStrands) * TAU;
      for (let i = 0; i < braidSteps; i++) {
        const u = (i / braidSteps) * TAU + flowPhase * 0.35;
        const tubeR = 0.28 + 0.08 * Math.cos(2 * u + sOff);
        const bx = tubeR * Math.cos(u + sOff * 0.5) + 0.11 * Math.cos(3 * u + sOff);
        const by = tubeR * Math.sin(u + sOff * 0.5) * 1.18 + 0.11 * Math.sin(3 * u + sOff);
        const bz = 0.32 * Math.sin(2 * u + sOff - flowPhase * 0.7);

        const x1 = bx * cosY + bz * sinY;
        const z1 = -bx * sinY + bz * cosY;
        const y2 = by * cosX - z1 * sinX;
        const z2 = by * sinX + z1 * cosX;

        const persp = 3.1 / (3.1 - z2 * 0.92);
        const sx = cx + x1 * scaleR * persp;
        const sy = cy + y2 * scaleR * persp;
        const depthNorm = clamp((z2 + 1.05) / 2.1, 0, 1);

        const shimmer = 0.5 + 0.5 * Math.sin(u * 6 - flowPhase * 3.2 + s * 2.1);
        const r = (0.48 + shimmer * (hasSource ? 1.15 : 0.78) + pulse * 0.55) * unit * persp * alpha;
        pushDot(sx, sy, r, clamp(depthNorm * 0.86 + shimmer * 0.14, 0, 1), false);
      }
    }

    ctx.save();
    ctx.fillStyle = ink;

    // Subtle architectural outer elliptical reference meridian framing the 3D sculpture
    ctx.globalAlpha = 0.22 * alpha;
    ctx.beginPath();
    const refCount = 84;
    const refRx = scaleR * 1.06;
    const refRy = scaleR * 1.18;
    for (let i = 0; i < refCount; i++) {
      const a = (i / refCount) * TAU + t * 0.02;
      const isMajor = i % 7 === 0;
      addDot(ctx, cx + Math.cos(a) * refRx, cy + Math.sin(a) * refRy, (isMajor ? 1.15 : 0.58) * unit * alpha, false);
    }
    ctx.fill();

    // Flush depth-sorted 3D Möbius + laminar flow dots
    flushBuckets(ctx, alpha, 0.16, 0.98);
    ctx.restore();
  }

  // -------------------------------------------------------------------------
  // Scene 3: "shield" — Optical Moiré Halftone Lens & Acoustic Diffraction Field
  // ZERO ass mark — high-frequency interference outside, crystalline calm inside
  // -------------------------------------------------------------------------
  function renderShield(ctx, w, h, t, alpha) {
    if (alpha <= 0.01) return;
    const cx = w * 0.5 + px * 6;
    const cy = h * 0.495 + py * 6;
    const base = Math.min(w, h);
    const unit = clamp(base / 440, 0.68, 1.18);
    const lensR = base * 0.292;
    const square = state.shape === 'square';

    const sleepScale =
      state.sleepPolicy === 'aggressive'
        ? 0.78
        : state.sleepPolicy === 'conservative'
          ? 1.16
          : 0.96;
    const sleepRate =
      state.sleepPolicy === 'aggressive'
        ? 0.62
        : state.sleepPolicy === 'conservative'
          ? 1.42
          : 1.0;

    // Three coherent external acoustic/optical wave emitters drifting slowly
    const e1x = cx + Math.cos(t * 0.23 + 0.4) * base * 0.64 + px * 26;
    const e1y = cy + Math.sin(t * 0.19 + 0.4) * base * 0.6 + py * 26;
    const e2x = cx + Math.cos(-t * 0.17 + 2.55) * base * 0.68 - px * 20;
    const e2y = cy + Math.sin(-t * 0.21 + 2.55) * base * 0.64 + py * 18;
    const e3x = cx + Math.cos(t * 0.15 + 4.6) * base * 0.62;
    const e3y = cy + Math.sin(t * 0.24 + 4.6) * base * 0.66 - py * 22;

    const k1 = 0.135 / unit;
    const k2 = 0.158 / unit;
    const k3 = 0.112 / unit;
    const km = 0.105 / unit;
    const kf = 0.24 / unit;
    const invFresnelSpan = 1 / (base * 0.22);
    const t1 = t * 2.15;
    const t2 = t * 1.82;
    const t3 = t * 1.48;
    const tm = t * 0.85;
    const tf = t * 2.4;

    resetBuckets();

    // 1. Optical Moiré lattice adapted gently for large viewports
    const step = Math.max(clamp(base / 39, 9.2, 13.0), Math.sqrt((w * h) / 6000));
    const rise = (step * Math.sqrt(3)) / 2;
    const cols = Math.ceil(w / step) + 2;
    const rows = Math.ceil(h / rise) + 2;
    const halfCols = Math.floor(cols / 2);
    const halfRows = Math.floor(rows / 2);
    const invRimWidth = 1 / (step * 0.62);
    const invLensR = 1 / lensR;
    const calmBreathPhase = t * 1.2 * sleepRate;
    const lensThreshold = lensR * 0.96;

    _shield.w = w; _shield.h = h; _shield.cx = cx; _shield.cy = cy;
    _shield.base = base; _shield.unit = unit; _shield.lensR = lensR;
    _shield.invLensR = invLensR; _shield.lensThreshold = lensThreshold;
    _shield.invRimWidth = invRimWidth; _shield.invFresnelSpan = invFresnelSpan;
    _shield.e1x = e1x; _shield.e1y = e1y; _shield.e2x = e2x; _shield.e2y = e2y;
    _shield.e3x = e3x; _shield.e3y = e3y; _shield.k1 = k1; _shield.k2 = k2;
    _shield.k3 = k3; _shield.km = km; _shield.kf = kf; _shield.t1 = t1;
    _shield.t2 = t2; _shield.t3 = t3; _shield.tm = tm; _shield.tf = tf;
    _shield.calmBreathPhase = calmBreathPhase; _shield.sleepRate = sleepRate;
    _shield.sleepScale = sleepScale; _shield.shieldMix = shieldMix;
    _shield.alpha = alpha; _shield.square = square;

    if (state.pattern === 'spiral') {
      const count = 2350;
      const maxRad = Math.sqrt(w * w + h * h) * 0.52;
      for (let i = 0; i < count; i++) {
        const rad = Math.sqrt((i + 0.5) / count) * maxRad;
        const a = i * GOLDEN_ANGLE;
        plotShieldDot(cx + Math.cos(a) * rad, cy + Math.sin(a) * rad);
      }
    } else if (state.pattern === 'matrix') {
      const mStep = step * 0.96;
      const mCols = Math.ceil(w / mStep) + 2;
      const mRows = Math.ceil(h / mStep) + 2;
      const hc = Math.floor(mCols / 2);
      const hr = Math.floor(mRows / 2);
      for (let j = -hr; j <= hr; j++) {
        for (let i = -hc; i <= hc; i++) {
          plotShieldDot(cx + i * mStep, cy + j * mStep);
        }
      }
    } else {
      // Hexagonal honeycomb lattice centered on the lens
      for (let j = -halfRows; j <= halfRows; j++) {
        const sy = cy + j * rise;
        const xOff = j & 1 ? step * 0.5 : 0;
        for (let i = -halfCols; i <= halfCols; i++) {
          plotShieldDot(cx + i * step + xOff, sy);
        }
      }
    }

    ctx.save();
    ctx.fillStyle = ink;
    flushBuckets(ctx, alpha, 0.14, 0.92);

    // 2. Geometric refractive lens boundary (double optical bevel arc)
    const lx = -0.35 + px * 0.4;
    const ly = -0.38 + py * 0.35;
    ctx.globalAlpha = lerp(0.28, 0.98, shieldMix) * alpha;
    ctx.beginPath();
    const innerArcCount = 96;
    const outerArcCount = 112;
    for (let i = 0; i < innerArcCount; i++) {
      if (shieldMix < 0.35 && i % 2 === 1) continue;
      const a = (i / innerArcCount) * TAU + t * 0.025;
      const nx = Math.cos(a);
      const ny = Math.sin(a);
      const sx = cx + nx * (lensR - 2.5 * unit);
      const sy = cy + ny * (lensR - 2.5 * unit);
      const lit = clamp(0.65 + 0.45 * (nx * lx + ny * ly), 0.35, 1.15);
      const dotR = lerp(0.75, 1.95 * lit, shieldMix) * unit * alpha;
      addDot(ctx, sx, sy, dotR, false);
    }
    for (let i = 0; i < outerArcCount; i++) {
      if (shieldMix < 0.35 && i % 3 !== 0) continue;
      const a = (i / outerArcCount) * TAU - t * 0.02;
      const nx = Math.cos(a);
      const ny = Math.sin(a);
      const sx = cx + nx * (lensR + 5.5 * unit);
      const sy = cy + ny * (lensR + 5.5 * unit);
      const d1x = sx - e1x;
      const d1y = sy - e1y;
      const d2x = sx - e2x;
      const d2y = sy - e2y;
      const d3x = sx - e3x;
      const d3y = sy - e3y;
      const d1 = Math.sqrt(d1x * d1x + d1y * d1y);
      const d2 = Math.sqrt(d2x * d2x + d2y * d2y);
      const d3 = Math.sqrt(d3x * d3x + d3y * d3y);
      let raw = ((Math.sin(d1 * k1 - t1) + Math.sin(d2 * k2 - t2) + Math.sin(d3 * k3 - t3) * 0.82) / 2.82) * 0.68 + Math.cos((d1 - d2) * km + tm) * 0.32;
      if (shieldMix > 0.02) {
        raw = clamp(raw + Math.sin(8 * kf - tf) * Math.exp(-8 * invFresnelSpan) * 0.62 * shieldMix, -1, 1);
      }
      const hit = 0.5 + 0.5 * raw;
      const dotR = lerp(0.55, (1.05 + hit * 1.45), shieldMix) * unit * alpha;
      addDot(ctx, sx, sy, dotR, false);
    }
    ctx.fill();

    // 3. Geometric optical core aperture inside the crystalline lens (when shield active)
    if (shieldMix > 0.08) {
      ctx.globalAlpha = 0.72 * shieldMix * alpha;
      ctx.beginPath();
      const coreR = lensR * 0.24;
      const coreDots = 24;
      for (let i = 0; i < coreDots; i++) {
        const a = (i / coreDots) * TAU + t * 0.08 * sleepRate;
        addDot(ctx, cx + Math.cos(a) * coreR, cy + Math.sin(a) * coreR, 1.05 * unit * shieldMix * alpha, false);
      }
      addDot(ctx, cx, cy, 2.2 * unit * shieldMix * alpha, false);
      ctx.fill();
    }

    // 4. Clean URLs Leica-style outer calibration vernier ring
    if (cleanMix > 0.04) {
      ctx.globalAlpha = 0.54 * cleanMix * alpha;
      ctx.beginPath();
      const vernierR = lensR * 1.24;
      const ticks = 96;
      for (let i = 0; i < ticks; i++) {
        const a = (i / ticks) * TAU + t * 0.018;
        const isCardinal = i % 8 === 0;
        const rDot = (isCardinal ? 1.55 : 0.68) * unit * cleanMix * alpha;
        addDot(ctx, cx + Math.cos(a) * vernierR, cy + Math.sin(a) * vernierR, rDot, false);
      }
      ctx.fill();
    }

    ctx.restore();
  }

  // -------------------------------------------------------------------------
  // Scene 4: "orbital" — 3D Fibonacci-Sphere + Toroidal Lissajous Halftone Lattice
  // ZERO ass mark — layered monochrome dot geometry for Step 4 & ass://agents
  // -------------------------------------------------------------------------
  function renderOrbital(ctx, w, h, t, alpha) {
    if (alpha <= 0.01) return;
    const cx = w * 0.5 + px * 6;
    const cy = h * 0.495 + py * 6;
    const base = Math.min(w, h);
    const unit = clamp(base / 390, 0.58, 1.15);
    const sphereR = base * 0.228;
    const torusR = base * 0.372;
    const square = state.shape === 'square';

    // Camera tilt smoothly aligns to poised architectural stillness on Human Control
    const camPitch = lerp(0.54, 0.34, takeoverMix) + py * 0.24;
    const camYaw = orbitalPhase * 0.38 + px * 0.28;
    const cosCX = Math.cos(camPitch);
    const sinCX = Math.sin(camPitch);
    const cosCY = Math.cos(camYaw);
    const sinCY = Math.sin(camYaw);

    // Dual counter-rotating phase lights when Working; poised studio key when Paused / Human Control
    const lA = t * 1.45;
    const l1x0 = lerp(-0.34 + px * 0.3, Math.cos(lA) * 0.82, activeMix);
    const l1y0 = lerp(-0.36 + py * 0.25, Math.sin(lA) * 0.56, activeMix);
    const l1z0 = lerp(0.87, 0.54, activeMix);
    const l1Len = Math.sqrt(l1x0 * l1x0 + l1y0 * l1y0 + l1z0 * l1z0) || 1;
    const l1x = l1x0 / l1Len;
    const l1y = l1y0 / l1Len;
    const l1z = l1z0 / l1Len;

    const l2x0 = Math.cos(-lA + Math.PI) * 0.82;
    const l2y0 = Math.sin(-lA + Math.PI) * 0.56;
    const l2z0 = 0.54;
    const l2Len = Math.sqrt(l2x0 * l2x0 + l2y0 * l2y0 + l2z0 * l2z0) || 1;
    const l2x = l2x0 / l2Len;
    const l2y = l2y0 / l2Len;
    const l2z = l2z0 / l2Len;

    resetBuckets();

    // 1. 3D Fibonacci Geodesic Sphere (460 phyllotaxis dots)
    const sphereSpin = orbitalPhase * 0.52;
    const cosS = Math.cos(sphereSpin);
    const sinS = Math.sin(sphereSpin);
    const breathAmp = lerp(0.014, 0.052, activeMix) * (1 - takeoverMix * 0.85);

    for (let i = 0; i < FIB_COUNT; i++) {
      const fx = FIB_X[i];
      const fy = FIB_Y[i];
      const fz = FIB_Z[i];

      // Subtle harmonic breathing along latitude when Working
      const harm = Math.sin(FIB_LAT[i] * 3.5 - orbitalPhase * 2.4 + FIB_LON[i] * 2.0);
      const radMod = 1 + breathAmp * harm;

      // Spin sphere around Y, then apply camera pitch
      const sx1 = (fx * cosS + fz * sinS) * radMod;
      const sz1 = (-fx * sinS + fz * cosS) * radMod;
      const sy1 = fy * radMod;

      const sy2 = sy1 * cosCX - sz1 * sinCX;
      const sz2 = sy1 * sinCX + sz1 * cosCX;

      const persp = 3.2 / (3.2 - sz2 * 0.88);
      const px2d = cx + sx1 * sphereR * persp;
      const py2d = cy + sy2 * sphereR * persp;

      // Dual-harmonic illumination on sphere surface
      let lit = clamp(sx1 * l1x + sy2 * l1y + sz2 * l1z, 0, 1);
      if (activeMix > 0.02) {
        const lit2 = clamp(sx1 * l2x + sy2 * l2y + sz2 * l2z, 0, 1);
        lit = Math.max(lit, lit2 * activeMix);
      }
      // Subtle equatorial meridian band highlight when locked in Human Control
      const eqLock = takeoverMix * Math.exp(-Math.pow(fy / 0.12, 2)) * 0.42;
      const depthNorm = clamp((sz2 + 1.05) / 2.1, 0, 1);
      const dotR =
        (0.38 + Math.pow(lit, 0.95) * lerp(1.38, 1.82, activeMix) + eqLock) *
        unit *
        persp *
        lerp(0.56, 1.04, depthNorm) *
        alpha;
      pushDot(px2d, py2d, dotR, clamp(depthNorm * 0.78 + lit * 0.22, 0, 1), false);
    }

    // 2. Primary Interlocking 3D Toroidal Lissajous Halftone Ribbon ((3, 2) braided band)
    // Smoothly flattens into a poised architectural astrolabe plane on Human Control
    const zFlatten = lerp(1.0, 0.06, takeoverMix);
    const knotSteps = 132;
    const knotStrands = 3;
    const majorR = 0.78;
    const minorR = lerp(0.24, 0.14, takeoverMix);

    for (let s = 0; s < knotStrands; s++) {
      const strandOff = (s - 1) * 0.048;
      const strandPhase = s * 0.24;
      for (let i = 0; i < knotSteps; i++) {
        const u = (i / knotSteps) * TAU;
        const pAng = 2 * u + orbitalPhase * 0.75;
        const qAng = 3 * u - orbitalPhase * 1.15 + strandPhase;

        const rTor = majorR + (minorR + strandOff) * Math.cos(qAng);
        const kx = rTor * Math.cos(pAng);
        const ky = (minorR + strandOff) * Math.sin(qAng) * 1.28 * zFlatten;
        const kz = rTor * Math.sin(pAng);

        // Apply camera yaw & pitch
        const x1 = kx * cosCY + kz * sinCY;
        const z1 = -kx * sinCY + kz * cosCY;
        const y2 = ky * cosCX - z1 * sinCX;
        const z2 = ky * sinCX + z1 * cosCX;

        const persp = 3.2 / (3.2 - z2 * 0.9);
        const sx = cx + x1 * torusR * persp;
        const sy = cy + y2 * torusR * persp;
        const depthNorm = clamp((z2 + 1.1) / 2.2, 0, 1);

        const isNode = s === 1 && i % 22 === 0;
        const harmonicPulse = 0.5 + 0.5 * Math.sin(u * 6 - orbitalPhase * 3.2 + s);
        const baseDot =
          s === 1
            ? lerp(0.68, lerp(1.95, 2.55, activeMix), depthNorm)
            : lerp(0.45, lerp(1.25, 1.65, activeMix), depthNorm);
        const nodeBoost = isNode ? lerp(0.45, 1.15, activeMix) * (0.5 + 0.5 * depthNorm) : 0;
        const waveBoost = harmonicPulse * 0.35 * activeMix;
        const dotR = (baseDot + nodeBoost + waveBoost) * unit * persp * alpha;
        pushDot(sx, sy, dotR, clamp(depthNorm * 0.85 + (s === 1 ? 0.12 : 0), 0, 1), square && !isNode);
      }
    }

    // 3. Secondary Counter-Rotating Fine Lissajous Harmonic Thread ((2, 5) filigree)
    const fineSteps = 144;
    for (let i = 0; i < fineSteps; i++) {
      const u = (i / fineSteps) * TAU;
      const a1 = u - orbitalPhase * 0.58;
      const a2 = 5 * u + orbitalPhase * 0.92;
      const rF = 0.94 + 0.14 * Math.cos(a2);
      const fx = rF * Math.cos(a1);
      const fy = 0.34 * Math.sin(a2 * 0.6) * zFlatten;
      const fz = rF * Math.sin(a1);

      const x1 = fx * cosCY + fz * sinCY;
      const z1 = -fx * sinCY + fz * cosCY;
      const y2 = fy * cosCX - z1 * sinCX;
      const z2 = fy * sinCX + z1 * cosCX;

      const persp = 3.2 / (3.2 - z2 * 0.9);
      const sx = cx + x1 * torusR * persp;
      const sy = cy + y2 * torusR * persp;
      const depthNorm = clamp((z2 + 1.15) / 2.3, 0, 1);
      const shimmer = 0.5 + 0.5 * Math.sin(u * 10 + orbitalPhase * 2.8);
      const dotR = lerp(0.42, lerp(1.05, 1.48, activeMix), depthNorm) * (0.75 + 0.25 * shimmer) * unit * persp * alpha;
      pushDot(sx, sy, dotR, clamp(depthNorm * 0.72, 0, 1), false);
    }

    ctx.save();
    ctx.fillStyle = ink;

    // Subtle 3D equatorial architectural meridian vernier
    ctx.globalAlpha = lerp(0.24, 0.52, takeoverMix) * alpha;
    ctx.beginPath();
    const eqCount = 72;
    for (let i = 0; i < eqCount; i++) {
      const a = (i / eqCount) * TAU;
      const ex = Math.cos(a) * 1.12;
      const ez = Math.sin(a) * 1.12;
      const y2 = -ez * sinCX;
      const z2 = ez * cosCX;
      const persp = 3.2 / (3.2 - z2 * 0.9);
      const isMajor = i % 6 === 0;
      const rDot = (isMajor ? lerp(1.05, 1.45, takeoverMix) : 0.58) * unit * persp * alpha;
      addDot(ctx, cx + ex * torusR * persp, cy + y2 * torusR * persp, rDot, false);
    }
    ctx.fill();

    // Flush depth-sorted Fibonacci sphere + toroidal Lissajous lattice
    flushBuckets(ctx, alpha, 0.14, 0.98);
    ctx.restore();
  }

  function renderSceneByName(name, ctx, w, h, t, alpha) {
    if (name === 'converge') renderConverge(ctx, w, h, t, alpha);
    else if (name === 'shield') renderShield(ctx, w, h, t, alpha);
    else if (name === 'orbital') renderOrbital(ctx, w, h, t, alpha);
    else renderHorizon(ctx, w, h, t, alpha);
  }

  function stepPhysics(dt, still) {
    const targetConv = CONVERGE_PROFILES[state.importSource] || CONVERGE_PROFILES.fresh;
    if (still) {
      px = 0;
      py = 0;
      vx = 0;
      vy = 0;
      state.sceneBlend = 1;
      layoutMix = state.tabLayout === 'top' ? 1 : 0;
      shieldMix = state.shieldEnabled ? 1 : 0;
      cleanMix = state.cleanUrls ? 1 : 0;
      activeMix = state.agentState === 'active' ? 1 : 0;
      takeoverMix = state.agentState === 'takeover' ? 1 : 0;
      curConv.yaw = targetConv.yaw;
      curConv.pitch = targetConv.pitch;
      curConv.twist = targetConv.twist;
      curConv.speed = targetConv.speed;
      curConv.swell = targetConv.swell;
      pulse = 0;
      return;
    }
    const clampedDt = Math.min(dt, 0.05);
    // Critically damped spring for damped pointer parallax
    const stiffness = 68;
    const damping = 14.5;
    vx += ((targetPx - px) * stiffness - vx * damping) * clampedDt;
    vy += ((targetPy - py) * stiffness - vy * damping) * clampedDt;
    px += vx * clampedDt;
    py += vy * clampedDt;

    const k = 1 - Math.exp(-clampedDt * 8.0);
    const kSlow = 1 - Math.exp(-clampedDt * 5.2);
    state.sceneBlend = Math.min(1, state.sceneBlend + clampedDt * 2.8);
    layoutMix = lerp(layoutMix, state.tabLayout === 'top' ? 1 : 0, k);
    shieldMix = lerp(shieldMix, state.shieldEnabled ? 1 : 0, k);
    cleanMix = lerp(cleanMix, state.cleanUrls ? 1 : 0, k);
    activeMix = lerp(activeMix, state.agentState === 'active' ? 1 : 0, k);
    takeoverMix = lerp(takeoverMix, state.agentState === 'takeover' ? 1 : 0, k);

    curConv.yaw = lerp(curConv.yaw, targetConv.yaw, kSlow);
    curConv.pitch = lerp(curConv.pitch, targetConv.pitch, kSlow);
    curConv.twist = lerp(curConv.twist, targetConv.twist, kSlow);
    curConv.speed = lerp(curConv.speed, targetConv.speed, kSlow);
    curConv.swell = lerp(curConv.swell, targetConv.swell, kSlow);

    convergePhase += curConv.speed * clampedDt;
    if (pulse > 0) {
      pulseHead = (pulseHead + clampedDt * 4.4) % TAU;
      pulse = Math.max(0, pulse - clampedDt * 1.15);
    }

    const orbSpeed =
      state.agentState === 'active'
        ? 0.78
        : state.agentState === 'takeover'
          ? 0.015
          : 0.12;
    orbitalPhase += orbSpeed * clampedDt;
  }

  const t0 = performance.now();
  let lastNow = t0;
  let activeUntil = 0;

  const surface = createSurface(canvas, initial.maxDpr ?? 3, () => {
    draw(motion.matches ? 0 : (performance.now() - t0) / 1000, 0, false);
  });

  function draw(t, dt, forceFit = false) {
    const still = motion.matches;
    stepPhysics(dt, still);
    if (!surface.prepare(forceFit)) return;
    const ctx = surface.ctx;
    const w = surface.w;
    const h = surface.h;

    const blend = smoothstep(0, 1, state.sceneBlend);
    if (blend < 0.99 && state.prevScene !== state.scene) {
      renderSceneByName(state.prevScene, ctx, w, h, t, 1 - blend);
      renderSceneByName(state.scene, ctx, w, h, t, blend);
    } else {
      renderSceneByName(state.scene, ctx, w, h, t, 1);
    }
    surface.hasDrawn = true;
  }

  // stepPhysics clamps dt, so a frame after a pause does not jump.
  const loop = ticker(
    canvas,
    MOTION_FRAME_MS,
    (now) => {
      const dt = (now - lastNow) / 1000;
      lastNow = now;
      draw((now - t0) / 1000, dt, false);
    },
    () => performance.now() < activeUntil || state.sceneBlend < 0.999 || pulse > 0.001,
  );

  // Reduced motion: one settled frame, no timer and no animation frame.
  function start() {
    if (motion.matches) {
      loop.stop();
      draw(0, 0, true);
    } else {
      lastNow = performance.now();
      draw((lastNow - t0) / 1000, 0, true);
      loop.start();
    }
  }

  const redraw = (forceFit = false) => {
    readPalette();
    if (motion.matches) draw(0, 0, forceFit);
    else draw((performance.now() - t0) / 1000, 0, forceFit);
  };

  const onPointerMove = (e) => {
    surface.syncRect();
    const bw = surface.boxWidth;
    const bh = surface.boxHeight;
    if (!bw || !bh) return;
    targetPx = clamp((e.clientX - (surface.left + bw / 2)) / (bw * 0.6), -1, 1);
    targetPy = clamp((e.clientY - (surface.top + bh / 2)) / (bh * 0.6), -1, 1);
    activeUntil = performance.now() + 1200;
  };
  const onPointerLeave = () => {
    targetPx = 0;
    targetPy = 0;
    activeUntil = performance.now() + 1200;
  };
  const onDarkChange = () => redraw(false);

  dark.addEventListener('change', onDarkChange);
  motion.addEventListener('change', start);
  if (state.trackPointer) {
    root.addEventListener('pointermove', onPointerMove);
    root.addEventListener('pointerleave', onPointerLeave);
  }

  readPalette();
  start();

  return {
    update(patch = {}) {
      if (patch.scene && patch.scene !== state.scene) {
        state.prevScene = state.scene;
        state.scene = patch.scene;
        state.sceneBlend = motion.matches ? 1 : 0;
      }
      if (patch.pattern) state.pattern = patch.pattern;
      if (patch.shape) state.shape = patch.shape;
      if (patch.tabLayout) state.tabLayout = patch.tabLayout;
      if (patch.importSource !== undefined) {
        if (patch.importSource !== state.importSource) {
          pulse = 1;
          pulseHead = 0;
        }
        state.importSource = patch.importSource;
      }
      if (typeof patch.shieldEnabled === 'boolean') state.shieldEnabled = patch.shieldEnabled;
      if (patch.sleepPolicy) state.sleepPolicy = patch.sleepPolicy;
      if (typeof patch.cleanUrls === 'boolean') state.cleanUrls = patch.cleanUrls;
      if (patch.agentState) state.agentState = patch.agentState;
      redraw(false);
    },
    triggerPulse() {
      pulse = 1;
      pulseHead = 0;
      if (motion.matches) draw(0, 0, false);
    },
    redraw,
    destroy() {
      loop.stop();
      surface.destroy();
      dark.removeEventListener('change', onDarkChange);
      motion.removeEventListener('change', start);
      if (state.trackPointer) {
        root.removeEventListener('pointermove', onPointerMove);
        root.removeEventListener('pointerleave', onPointerLeave);
      }
    },
  };
}

// ---------------------------------------------------------------------------
// Start page artworks (`renderArt`, `startLoop`)
//
// Sixteen styles (ART_CATALOG), drawn in ink alone on a transparent canvas, so
// the ground is the page's own. Dot size carries tone; `globalAlpha` is the
// only other lever, and it mixes ink into ground exactly as tokens.css does.
// Everything is a dot; there are no lines. Every style honours `shape`
// (round or square); `mark` also honours `pattern` and `density`.
//
// Options: { motion: 'gentle' | 'still', pattern, shape, density, ink,
// alpha (0..1), calm (quiet ellipse behind a centred input), t (seconds),
// imageGrid (what 'custom-image' draws), rest (startLoop: seconds of motion
// after the last pointer movement) }.
// ---------------------------------------------------------------------------

// Every artwork, in the order the Theme page shows them.
export const ART_CATALOG = Object.freeze(
  [
    ['mark', 'ass Mark'],
    ['topo', 'Topo'],
    ['orbital', 'Orbital'],
    ['waves', 'Waves'],
    ['grid', 'Grid'],
    ['constellation', 'Constellation'],
    ['dunes', 'Dunes'],
    ['helix', 'Helix'],
    ['moire', 'Moiré'],
    ['prism', 'Prism'],
    ['radar', 'Radar'],
    ['ripple', 'Ripple'],
    ['horizon', 'Horizon'],
    ['lissajous', 'Lissajous'],
    ['spiral', 'Spiral'],
    ['aurora', 'Aurora'],
    ['caustics', 'Caustics'],
    ['eclipse', 'Eclipse'],
    ['pendulum', 'Pendulum'],
    ['vortex', 'Vortex'],
    ['flock', 'Flock'],
    ['quasicrystal', 'Quasicrystal'],
    ['rings', 'Rings'],
    ['turing', 'Turing'],
    ['rain', 'Rain'],
    ['none', 'Minimal'],
  ].map(([id, label]) => Object.freeze({ id, label })),
);
export const ART_STYLES = Object.freeze(ART_CATALOG.map((a) => a.id));
// What a full-bleed backdrop is drawn with: faint, quiet behind the input,
// and capped at DPR 2 so 4K panels stay well inside the 120Hz frame budget.
export const ART_BACKDROP = Object.freeze({ calm: true, alpha: 0.34, maxDpr: 2 });
const FIELD_FRAME_MS = 40;

const readInkVar = (el = document.documentElement) =>
  parseHex(getComputedStyle(el || document.documentElement).getPropertyValue('--ink')) ||
  parseHex(getComputedStyle(document.documentElement).getPropertyValue('--ink')) ||
  '#000000';

// A factor in [0.06, 1]: low inside an ellipse at the centre, 1 outside it.
// Uses squared-distance fast paths so ~80% of dots avoid Math.sqrt, and caches
// the closure per (w, h) to eliminate per-frame allocations.
let _calmW = -1;
let _calmH = -1;
let _calmFn = null;
function calmer(w, h) {
  if (w === _calmW && h === _calmH && _calmFn) return _calmFn;
  const invRx = 1 / Math.min(w * 0.36, 380);
  const invRy = 1 / Math.min(h * 0.24, 170);
  const cx = w * 0.5;
  const cy = h * 0.5;
  _calmW = w;
  _calmH = h;
  _calmFn = (x, y) => {
    const dx = (x - cx) * invRx;
    const dy = (y - cy) * invRy;
    const d2 = dx * dx + dy * dy;
    if (d2 >= 1.69) return 1;
    if (d2 <= 0.3025) return 0.06;
    const u = (Math.sqrt(d2) - 0.55) * (1 / 0.75);
    return 0.06 + 0.94 * u * u * (3 - 2 * u);
  };
  return _calmFn;
}
const ONE = () => 1;

// Gaussian hills [x, y, spread, height] in units of min(w, h) from the centre.
const HILLS = [
  [-0.62, -0.3, 0.4, 1.0],
  [0.55, 0.22, 0.34, 0.86],
  [0.08, 0.7, 0.46, -0.6],
  [-0.18, -0.82, 0.28, 0.52],
  [1.0, -0.6, 0.44, 0.72],
  [-1.05, 0.55, 0.38, 0.64],
];
const TOPO_LEVELS = 7;
const TOPO_AMPS = new Float32Array(HILLS.length);
const _ringVis = new Float64Array(8);

function drawTopo(ctx, w, h, t, o, calm) {
  const base = Math.min(w, h);
  const g = pitchOf(w, h, 8.2, 2.2, 75000);
  const rise = g * 0.866;
  const rmax = g * 0.32;
  const hw = g * 0.62;
  const square = o.shape === 'square';
  const cx = w / 2;
  const cy = h / 2;
  for (let k = 0; k < HILLS.length; k++) {
    TOPO_AMPS[k] = HILLS[k][3] * (1 + 0.07 * Math.sin(t * 0.32 + k * 1.7));
  }
  for (let j = 0, y = g / 2; y < h + g; j++, y += rise) {
    for (let x = (j & 1 ? g / 2 : 0) + g / 4; x < w + g; x += g) {
      const u = (x - cx) / base;
      const v = (y - cy) / base;
      let f = 0.16 * u - 0.1 * v;
      let fx = 0.16;
      let fy = -0.1;
      for (let k = 0; k < HILLS.length; k++) {
        const hill = HILLS[k];
        const dx = u - hill[0];
        const dy = v - hill[1];
        const s2 = hill[2] * hill[2];
        const e = TOPO_AMPS[k] * Math.exp(-(dx * dx + dy * dy) / (2 * s2));
        f += e;
        fx -= (e * dx) / s2;
        fy -= (e * dy) / s2;
      }
      const level = f * TOPO_LEVELS;
      const frac = level - Math.floor(level);
      const dist = ((Math.min(frac, 1 - frac) / TOPO_LEVELS) / (Math.sqrt(fx * fx + fy * fy) || 1e-3)) * base;
      if (dist >= hw) continue;
      const index = ((Math.round(level) % 4) + 4) % 4 === 0;
      const r = rmax * (index ? 1.3 : 1) * (1 - (dist / hw) * 0.55) * calm(x, y);
      addDot(ctx, x, y, r, square);
    }
  }
}

function drawOrbital2d(ctx, w, h, t, o, calm) {
  const base = Math.min(w, h);
  const cx = w / 2;
  const cy = h / 2;
  const pitch = pitchOf(w, h, 10.5, 2.6, 44000);
  const rmax = pitch * 0.34;
  const pad = rmax * 2.4 + 2;
  const square = o.shape === 'square';
  const reach = Math.sqrt(w * w + h * h) * 0.5 + pitch;
  const gap = Math.max(clamp(base * 0.075, 6, 56) * _activeDensityScale, pitch * 2.1);
  let R = base * 0.15;
  for (let i = 0; R < reach; i++) {
    const dir = i & 1 ? -1 : 1;
    // Harmonic rates: ring i turns at 1 / (i + 1) of the innermost.
    const turn = (dir * t * 0.14) / (i + 1) + i * 0.9;
    const light = i * 0.7 + (dir * t * 0.09) / (i + 1);
    const n = Math.max(14, Math.round((TAU * R) / pitch));
    const visCount = visibleAngleRanges(cx, cy, R, w, h, pad, _ringVis);
    for (let vi = 0; vi < visCount; vi += 2) {
      const a0 = _ringVis[vi];
      const a1 = _ringVis[vi + 1];
      const kStart = Math.ceil(((a0 - turn) / TAU) * n);
      const kEnd = a1 >= TAU ? Math.ceil(((a1 - turn) / TAU) * n) - 1 : Math.floor(((a1 - turn) / TAU) * n);
      for (let k = kStart; k <= kEnd; k++) {
        const a = (k / n) * TAU + turn;
        const x = cx + Math.cos(a) * R;
        const y = cy + Math.sin(a) * R;
        if (x < -pad || x > w + pad || y < -pad || y > h + pad) continue;
        const sheen = 0.5 + 0.5 * Math.cos(a - light);
        addDot(ctx, x, y, rmax * (0.32 + 0.68 * sheen ** 1.6) * calm(x, y), square);
      }
    }
    if (i % 2 === 0) {
      const a = light + Math.PI * 0.08;
      const x = cx + Math.cos(a) * R;
      const y = cy + Math.sin(a) * R;
      if (x >= -pad && x <= w + pad && y >= -pad && y <= h + pad) {
        addDot(ctx, x, y, rmax * 2.1 * calm(x, y), square);
      }
    }
    R += gap * (1 + i * 0.05);
  }
}

function drawWaves(ctx, w, h, t, o, calm) {
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 11.0, 3.0, 56000);
  const rmax = p * 0.4;
  const k = TAU / (base * 0.62);
  const square = o.shape === 'square';
  const offset = o.pattern !== 'matrix';
  for (let j = 0, y = p / 2; y < h + p; j++, y += p) {
    const bend = Math.sin(y * k * 0.55 + t * 0.12) * 1.4;
    for (let x = (offset && j & 1 ? p / 2 : 0) + p / 2; x < w + p; x += p) {
      const s =
        Math.sin(x * k + bend + t * 0.25) * 0.62 +
        Math.sin(x * k * 0.43 - y * k * 0.8 - t * 0.17) * 0.38;
      const r = rmax * (0.5 + 0.5 * s) ** 2.2 * calm(x, y);
      addDot(ctx, x, y, r, square);
    }
  }
}

function drawGrid(ctx, w, h, t, o, calm) {
  const base = Math.min(w, h);
  const cx = w / 2;
  const horizon = h / 2;
  const square = o.shape === 'square';
  // A floor and a mirrored ceiling. Rows step by a constant ratio, so the gap
  // between rows stays equal to the gap between columns at every depth.
  const step = clamp(0.12 * _activeDensityScale, 0.06, 0.22);
  const q = 1 / (1 - step);
  const near = h * 0.56;
  const rmax = Math.max(0.9, clamp(base / 95, 1.2, 5) * _activeDensityScale);
  const minGx = Math.max(0.6, w / 640);
  const far = Math.max(h * 0.03, minGx / step, near * Math.pow(0.26 / rmax, 1 / 0.9));
  for (let i = 0, sy = near; sy > far; i++, sy /= q) {
    const gx = step * sy;
    const rRow = rmax * (sy / near) ** 0.9;
    const yFloor = horizon + sy;
    const yCeil = horizon - sy;
    const drawFloor = yFloor >= -rRow && yFloor <= h + rRow;
    const drawCeil = yCeil >= -rRow && yCeil <= h + rRow && rRow * 0.55 >= 0.26;
    if (!drawFloor && !drawCeil) continue;
    const cols = Math.floor((w * 0.5 + rRow) / gx);
    for (let c = -cols; c <= cols; c++) {
      const x = cx + c * gx;
      const shimmer = 0.86 + 0.14 * Math.sin(c * 0.55 - i * 0.8 + t * 0.9);
      const r = rRow * shimmer;
      if (drawFloor) addDot(ctx, x, yFloor, r * calm(x, yFloor), square);
      if (drawCeil) addDot(ctx, x, yCeil, r * 0.55 * calm(x, yCeil), square);
    }
  }
}

// ---- Shared tools for the layered styles --------------------------------------
// Each draw function gets the base alpha `a0` and an ink gain as its seventh
// and eighth arguments. The layered styles follow the mark's rule: a dot's area
// follows how much light its patch catches. They gather dots with stip(), which
// sorts each dot into one of TONES alpha steps of ink, and paint them with
// stipFlush(): one path and one fill per step, however many dots there are.

const RAD = Math.PI / 180;
const frac = (v) => v - Math.floor(v);
const wrapAngle = (a) => ((a % TAU) + TAU) % TAU;
// 1 at a 1440 x 900 window, about 0.08 in a theme thumbnail.
const sizeOf = (w, h) => Math.sqrt(w * h) / 1138;
// A dot pitch in CSS px: `full` on a full window, never below `least`,
// gently adapting above 2M px so 4K viewports never overflow STIP_CAP.
let _activeDensityScale = 1;
const pitchOf = (w, h, full, least, areaBudget = 44000) => {
  const s = sizeOf(w, h);
  const scale = s <= 1.25 ? s : 1.25 + (s - 1.25) * 0.75;
  const areaFloor = Math.sqrt((w * h) / areaBudget);
  return Math.max(least * Math.pow(Math.min(1, _activeDensityScale), 0.5), areaFloor, full * scale * _activeDensityScale);
};

const TONES = 10;
const STIP_CAP = 65536;
let STIP = null;
let stipCount = 0;
let stipCalm = ONE;
let stipW = 0;
let stipH = 0;

function stipBegin(w, h, calm) {
  if (!STIP) {
    STIP = {
      x: new Float32Array(STIP_CAP),
      y: new Float32Array(STIP_CAP),
      r: new Float32Array(STIP_CAP),
      next: new Int32Array(STIP_CAP),
      head: new Int32Array(TONES),
    };
  }
  STIP.head.fill(-1);
  stipCount = 0;
  stipCalm = calm;
  stipW = w;
  stipH = h;
}

// One dot: radius in CSS px, tone `a` in [0, 1]. Behind the calm centre a dot
// shrinks and fades, so the input never sits on busy art.
function stip(x, y, r, a) {
  if (x < -r || y < -r || x > stipW + r || y > stipH + r) return;
  if (stipCalm !== ONE) {
    const c = stipCalm(x, y);
    r *= 0.45 + 0.55 * c;
    a *= c;
  }
  if (r < 0.3 || a < 0.04 || stipCount >= STIP_CAP) return;
  const b = a >= 1 ? TONES - 1 : (a * TONES) | 0;
  const i = stipCount++;
  STIP.x[i] = x;
  STIP.y[i] = y;
  STIP.r[i] = r;
  STIP.next[i] = STIP.head[b];
  STIP.head[b] = i;
}

// Paints every tone step. Round dots under 0.62 px are drawn as squares of the
// same area: at that size they look the same and cost far less.
function stipFlush(ctx, a0, square, gain) {
  const { x: X, y: Y, r: R, next, head } = STIP;
  for (let b = 0; b < TONES; b++) {
    let i = head[b];
    if (i < 0) continue;
    ctx.globalAlpha = Math.min(1, (a0 * gain * (b + 1)) / TONES);
    ctx.beginPath();
    for (; i >= 0; i = next[i]) {
      const r = R[i];
      if (square || r < 0.62) {
        const s = r * (square ? 0.88 : 0.886);
        ctx.rect(X[i] - s, Y[i] - s, s * 2, s * 2);
      } else {
        ctx.moveTo(X[i] + r, Y[i]);
        ctx.arc(X[i], Y[i], r, 0, TAU);
      }
    }
    ctx.fill();
  }
  ctx.globalAlpha = a0;
  ctx.beginPath();
}

// Static geometry for a canvas size, kept for the few sizes in use at once
// (thumbnails, the preview, the start page).
const artCache = new Map();
function cachedArt(key, build) {
  let v = artCache.get(key);
  if (v) return v;
  v = build();
  if (artCache.size >= 12) artCache.delete(artCache.keys().next().value);
  artCache.set(key, v);
  return v;
}

// A stable value in [0, 1) for a pair of whole numbers.
const hash2 = (i, j) => {
  let n = Math.imul(i | 0, 374761393) + Math.imul(j | 0, 668265263);
  n = Math.imul(n ^ (n >>> 13), 1274126177);
  return ((n ^ (n >>> 16)) >>> 0) / 4294967296;
};

// A small seeded generator, so scattered points stay put from frame to frame.
const seeded = (seed) => {
  let s = seed >>> 0;
  return () => {
    s = (s + 0x6d2b79f5) >>> 0;
    let x = Math.imul(s ^ (s >>> 15), 1 | s);
    x ^= x + Math.imul(x ^ (x >>> 7), 61 | x);
    return ((x ^ (x >>> 14)) >>> 0) / 4294967296;
  };
};

// ---- constellation: a living deep sky ------------------------------------------
// A Milky Way of star clouds, dark lanes and wisps crosses the field on a
// diagonal, its axis held off the centre toward the upper left; a deep scatter
// of pinpricks sits behind it at three depths; six real figures frame the
// field, each drawn from its stars' true positions: [RA deg, Dec deg, magnitude].
// In motion (t > 0) every star scintillates at its own rate, a slow swell runs
// along the band, the depths drift a little apart (and follow `o.pointer`,
// [x, y] in -1..1, when a page supplies one), and now and then a meteor
// crosses. At t = 0 (still motion or reduced motion) it is one composed frame.
const NAMED_STARS = [
  // Ursa Major 0-6
  [165.93, 61.75, 1.8], [165.46, 56.38, 2.37], [178.46, 53.69, 2.44], [183.86, 57.03, 3.3],
  [193.51, 55.96, 1.77], [200.98, 54.93, 2.2], [206.89, 49.31, 1.86],
  // Cassiopeia 7-11
  [2.29, 59.15, 2.28], [10.13, 56.54, 2.24], [14.18, 60.72, 2.15], [21.45, 60.24, 2.68],
  [28.6, 63.67, 3.35],
  // Cygnus 12-16
  [310.36, 45.28, 1.25], [305.56, 40.26, 2.23], [292.68, 27.96, 3.05], [311.55, 33.97, 2.48],
  [296.24, 45.13, 2.87],
  // Orion 17-23
  [88.79, 7.41, 0.5], [81.28, 6.35, 1.64], [85.19, -1.94, 1.77], [84.05, -1.2, 1.69],
  [83.0, -0.3, 2.23], [86.94, -9.67, 2.06], [78.63, -8.2, 0.13],
  // Lyra 24-28
  [279.23, 38.78, 0.03], [281.19, 37.6, 4.36], [282.52, 33.36, 3.5], [284.74, 32.69, 3.25],
  [283.63, 36.9, 4.3],
  // The Pleiades 29-36, a cluster with no figure lines
  [56.87, 24.11, 2.87], [57.29, 24.05, 3.62], [56.22, 24.11, 3.7], [56.46, 24.37, 3.87],
  [56.58, 23.95, 4.18], [56.3, 24.47, 4.29], [57.3, 24.14, 5.05], [56.2, 24.29, 5.45],
];
// Pairs of NAMED_STARS indices joined by a figure line.
const FIGURE_LINKS = [
  0, 1, 1, 2, 2, 3, 3, 0, 3, 4, 4, 5, 5, 6,
  7, 8, 8, 9, 9, 10, 10, 11,
  12, 13, 13, 14, 16, 13, 13, 15,
  17, 18, 17, 19, 18, 21, 19, 20, 20, 21, 19, 22, 21, 23,
  24, 25, 25, 26, 26, 27, 27, 28, 28, 25,
];
// Where each figure sits: [first star, star count, centre x and y (shares of w
// and h), size (share of min(w, h)), turn (radians)]. All six stay outside the
// calm ellipse, framing the field.
const FIGURES = [
  [0, 7, 0.17, 0.2, 0.36, -0.12], // Ursa Major, upper left
  [7, 5, 0.79, 0.13, 0.22, 0], // Cassiopeia, upper right
  [12, 5, 0.85, 0.8, 0.3, 0.2], // Cygnus, lower right
  [17, 7, 0.09, 0.58, 0.26, 0], // Orion, left
  [24, 5, 0.64, 0.88, 0.12, 0], // Lyra, below, beside Cygnus
  [29, 8, 0.91, 0.43, 0.085, 0], // the Pleiades, right
];
const PLEIADES = 5; // its row in FIGURES: drawn in a faint haze
// Lone first-magnitude beacons: [x, y, magnitude]. Arcturus at the top, where
// the Dipper's handle points; Sirius below Orion, where his belt points.
const BEACONS = [
  [0.47, 0.07, -0.05],
  [0.2, 0.84, -1.46],
];

// Each named star in its figure's own frame, about one unit across: a gnomonic
// projection about the figure's centre, east to the left and north up, as the
// sky is seen from below. Built on first use.
let FIG_UNIT = null;
function figureUnits() {
  if (FIG_UNIT) return FIG_UNIT;
  FIG_UNIT = new Float32Array(NAMED_STARS.length * 2);
  const dir = ([ra, dec]) => [
    Math.cos(dec * RAD) * Math.cos(ra * RAD),
    Math.cos(dec * RAD) * Math.sin(ra * RAD),
    Math.sin(dec * RAD),
  ];
  const dot = (p, q) => p[0] * q[0] + p[1] * q[1] + p[2] * q[2];
  for (const [first, count] of FIGURES) {
    const v = [];
    const c = [0, 0, 0];
    for (let i = first; i < first + count; i++) {
      const p = dir(NAMED_STARS[i]);
      v.push(p);
      c[0] += p[0];
      c[1] += p[1];
      c[2] += p[2];
    }
    const cl = Math.hypot(c[0], c[1], c[2]);
    c[0] /= cl;
    c[1] /= cl;
    c[2] /= cl;
    const el = Math.hypot(c[0], c[1]);
    const e = [-c[1] / el, c[0] / el, 0]; // east: the pole crossed with the centre
    const n = [c[1] * e[2] - c[2] * e[1], c[2] * e[0] - c[0] * e[2], c[0] * e[1] - c[1] * e[0]];
    const uv = v.map((p) => {
      const d = dot(p, c);
      return [-dot(p, e) / d, -dot(p, n) / d];
    });
    const xs = uv.map((q) => q[0]);
    const ys = uv.map((q) => q[1]);
    const mx = (Math.min(...xs) + Math.max(...xs)) / 2;
    const my = (Math.min(...ys) + Math.max(...ys)) / 2;
    const span = Math.max(Math.max(...xs) - Math.min(...xs), Math.max(...ys) - Math.min(...ys));
    uv.forEach(([x, y], k) => {
      FIG_UNIT[(first + k) * 2] = (x - mx) / span;
      FIG_UNIT[(first + k) * 2 + 1] = (y - my) / span;
    });
  }
  return FIG_UNIT;
}

// The band's shape, in shares of min(w, h) along and across its axis.
// Star clouds, where it swells and thickens: [along, spread].
const SKY_CLOUDS = [
  [-0.95, 0.16], [-0.42, 0.2], [0.12, 0.14], [0.66, 0.22], [1.15, 0.15],
];
// Dark nebulae, where almost nothing shows: [along, across, radius].
const SKY_VOIDS = [
  [-0.66, 0.02, 0.07], [-0.08, -0.04, 0.045], [0.46, 0.05, 0.06], [0.98, -0.02, 0.08],
];
// Wisps beside the band: [from, to (along), offset (band widths), sway, wavelength].
const SKY_WISPS = [
  [-1.0, -0.35, 1.7, 0.035, 0.42],
  [-0.55, 0.15, -1.9, 0.03, 0.55],
  [0.05, 0.7, 2.1, 0.04, 0.38],
  [0.4, 1.1, -1.6, 0.03, 0.5],
  [-0.2, 0.35, 2.8, 0.025, 0.3],
];
// Pinpricks at three depths: [count at full size, least and most size, skew
// toward the least, share of the parallax offset].
const SKY_DEPTHS = [
  [1000, 0, 0.45, 2.4, 0.22],
  [320, 0.25, 0.75, 1.6, 0.5],
  [70, 0.6, 1, 1, 1],
];

// The Milky Way and the field stars for one canvas size, seeded so they stay
// put from frame to frame. The band runs from the lower left to the upper
// right, its axis held off the centre toward the upper left.
function constellationSky(w, h, dScale = 1) {
  return cachedArt(`constellation|${w}|${h}|${dScale.toFixed(3)}`, () => {
    const rnd = seeded(1609);
    const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-12)) * Math.cos(TAU * rnd());
    const m = Math.min(w, h);
    const keep = clamp((w * h) / 1296000, 0.06, 1);
    const densityFactor = 1 / (dScale * dScale);
    const ax = 0.894;
    const ay = -0.447;
    const ox = w / 2 + ay * 0.3 * m;
    const oy = h / 2 - ax * 0.3 * m;
    const L = Math.hypot(w, h) * 0.62;
    const cloudAt = (u) => {
      let c = 0;
      for (const [cu, cs] of SKY_CLOUDS) c = Math.max(c, Math.exp(-((u / m - cu) ** 2) / (2 * cs * cs)));
      return 0.3 + 0.7 * c;
    };
    const voidAt = (u, v) => {
      let d = 0;
      for (const [vu, vv, vr] of SKY_VOIDS) {
        d = Math.max(d, 1 - smoothstep(0.55, 1, Math.hypot(u / m - vu, v / m - vv) / vr));
      }
      return d;
    };
    const widthAt = (cloud) => m * (0.05 + 0.05 * cloud);
    const meander = (u) => m * 0.035 * Math.sin((u / m) * 2.3 + 0.4);

    // Grains: [x, y, size, nearness to the core, place along the band].
    const band = [];
    const nb = Math.round(2600 * keep * densityFactor);
    const put = (u, v, q, core) => band.push(ox + ax * u - ay * v, oy + ay * u + ax * v, q, core, u / m);
    for (let tries = 0; band.length < nb * 5 && tries < nb * 12; tries++) {
      const u = (rnd() * 2 - 1) * L;
      const cloud = cloudAt(u);
      if (rnd() > cloud) continue;
      const sig = widthAt(cloud);
      const v0 = meander(u);
      const v = v0 + gauss() * sig * (rnd() < 0.18 ? 2.4 : 1); // some in a thin outer haze
      // The dark rift: a lane down the band that wanders and narrows.
      const rift = v0 + sig * (0.16 + 0.28 * Math.sin((u / m) * 3.7 + 1.1));
      const half = sig * (0.1 + 0.06 * (1 + Math.sin((u / m) * 5.3)));
      if (Math.abs(v - rift) < half && rnd() < 0.85) continue;
      if (rnd() < 0.93 * voidAt(u, v)) continue;
      const core = Math.exp(-((v - v0) ** 2) / (2 * sig * sig)) * cloud;
      if (rnd() < 0.07 * cloud) {
        // A knot: a few coarser grains bunched together.
        const spread = m * 0.006;
        for (let j = 3 + ((rnd() * 5) | 0); j > 0; j--) {
          put(u + gauss() * spread, v + gauss() * spread, 0.25 + 0.6 * rnd(), Math.min(1, core + 0.25));
        }
      } else {
        put(u, v, rnd() ** 1.8, core);
      }
    }
    const pitch = Math.max(1.2, 3.4 * Math.min(1.25, sizeOf(w, h)) * dScale);
    for (const [u0, u1, off, sway, wave] of SKY_WISPS) {
      const len = (u1 - u0) * m;
      for (let d = 0; d < len; d += pitch) {
        const env = Math.sin((Math.PI * d) / len) ** 0.8;
        if (rnd() > 0.35 + 0.6 * env) continue;
        const u = u0 * m + d;
        const v = meander(u) + off * widthAt(cloudAt(u)) + Math.sin((u / m / wave) * TAU) * sway * m + gauss() * m * 0.004;
        put(u, v, 0.1 + 0.3 * rnd() * env, 0.45 * env);
      }
    }

    // Pinpricks: [x, y, size, phase, rate, depth].
    const field = [];
    for (const [n, lo, hi, skew, depth] of SKY_DEPTHS) {
      for (let j = Math.round(n * keep * densityFactor); j > 0; j--) {
        field.push(rnd() * w, rnd() * h, lo + (hi - lo) * rnd() ** skew, rnd() * TAU, 0.5 + 2 * rnd(), depth);
      }
    }
    return { band: new Float32Array(band), field: new Float32Array(field) };
  });
}

const CONST_SPOTS = new Float32Array(NAMED_STARS.length * 3); // x, y, line clearance
const AXIS_X = [1, 0, -1, 0]; // the four points of a sparkle
const AXIS_Y = [0, 1, 0, -1];

const constWrap = (v, n) => (v < 0 ? v + n : v >= n ? v - n : v);
const constScint = (moving, t, ph, rate) =>
  moving ? 0.65 * Math.sin(t * rate + ph) + 0.35 * Math.sin(t * rate * 2.31 + ph * 1.7) : 0;

function constHalo(x, y, R, n, r, a, ph) {
  for (let k = 0; k < n; k++) {
    const b = (k / n) * TAU + ph;
    stip(x + R * Math.cos(b), y + R * Math.sin(b), r, a);
  }
}

function constStar(x, y, mag, i, s, small, moving, t) {
  const tw = constScint(moving, t, TAU * hash2(i, 31), 0.55 + 1.5 * hash2(i, 47));
  const pulse = 1 + 0.12 * tw;
  const tone = 1 + 0.16 * tw;
  if (mag < 1) {
    const r = s * Math.min(3.8, 2.9 + 0.35 * (1 - mag)) * pulse;
    stip(x, y, r, tone);
    constHalo(x, y, r * 1.95, 8, 0.8 * s, 0.6 * tone, Math.PI / 8);
    if (!small) constHalo(x, y, r * 2.9 + 2 * s, 12, 0.55 * s, 0.3 * tone, Math.PI / 12);
    const n = small ? 2 : 4;
    const step = 2.5 * s * (0.85 + 0.3 * tw);
    for (let k = 0; k < 4; k++) {
      for (let j = 1; j <= n; j++) {
        const f = j / n;
        const d = r * 1.25 + j * step;
        stip(x + AXIS_X[k] * d, y + AXIS_Y[k] * d, s * (1.05 - 0.6 * f), (0.9 - 0.62 * f) * tone);
      }
    }
    return r * 3.1 + 5 * s;
  }
  if (mag < 2.3) {
    const r = s * (2.4 - 0.4 * (mag - 1)) * pulse;
    stip(x, y, r, 0.95 * tone);
    if (!small) {
      const d = r * 1.3 + 2.2 * s * (0.85 + 0.3 * tw);
      for (let k = 0; k < 4; k++) stip(x + AXIS_X[k] * d, y + AXIS_Y[k] * d, 0.6 * s, 0.42 * tone);
    }
    return r * 2.4 + 3 * s;
  }
  if (mag < 3.2) {
    const r = s * (1.75 - 0.3 * (mag - 2.1)) * pulse;
    stip(x, y, r, 0.86 * tone);
    return r + 4 * s;
  }
  const r = s * Math.max(0.85, 1.35 - 0.2 * (mag - 3.2)) * pulse;
  stip(x, y, r, 0.68 * tone);
  return r + 3.5 * s;
}

function drawConstellation(ctx, w, h, t, o, calm, a0, gain) {
  const sky = constellationSky(w, h, _activeDensityScale);
  const unit = figureUnits();
  stipBegin(w, h, calm);
  const m = Math.min(w, h);
  const z = sizeOf(w, h);
  const small = z < 0.4; // a thumbnail or the theme preview: plainer stars, no meteor
  // No dot is a speck: the faintest full-window grain is about 0.8 CSS px across.
  const s = clamp(0.5 + 0.5 * z, 0.6, 1.3) * clamp(Math.pow(_activeDensityScale, 0.3), 0.78, 1.2);
  const moving = t > 0;

  // Depth: each layer moves by its share of one offset, a slow drift plus the
  // pointer when the page supplies it. The nearest layer moves the most.
  let px = 0;
  let py = 0;
  if (moving) {
    const p = o.pointer;
    const pointed = Array.isArray(p) && Number.isFinite(p[0]) && Number.isFinite(p[1]);
    const reach = Math.min(1, z);
    px = (5 * Math.sin(t * 0.031) + (pointed ? clamp(p[0], -1, 1) * 12 : 0)) * reach;
    py = (3.5 * Math.cos(t * 0.023) + (pointed ? clamp(p[1], -1, 1) * 8 : 0)) * reach;
  }

  // Pinpricks, farthest first. Size and tone both breathe, so a twinkle
  // stays smooth across the tone steps.
  const F = sky.field;
  for (let i = 0; i < F.length; i += 6) {
    const q = F[i + 2];
    const d = F[i + 5];
    const amp = 0.1 + 0.35 * q;
    const tw = constScint(moving, t, F[i + 3], F[i + 4]);
    stip(
      constWrap(F[i] - px * d, w),
      constWrap(F[i + 1] - py * d, h),
      Math.max(0.32, s * (0.5 + 1.35 * q) * (1 + 0.25 * amp * tw)), // dims, never blinks out
      (0.18 + 0.62 * q) * (1 + amp * tw),
    );
  }

  // The Milky Way: grains sized and toned by how near the band's core they
  // lie, under a slow swell that travels along it; the coarsest grains glint.
  const B = sky.band;
  const bx = px * 0.4;
  const by = py * 0.4;
  for (let i = 0; i < B.length; i += 5) {
    const q = B[i + 2];
    const U = B[i + 4];
    let swell = 0.86 + 0.14 * Math.sin(U * 5.2 - t * 0.38) * Math.cos(U * 1.9 + t * 0.21);
    let r = s * (0.5 + 1.15 * q * q);
    if (moving && q > 0.72) {
      const tw = constScint(moving, t, i * 0.37, 0.9 + q);
      r *= 1 + 0.12 * tw;
      swell *= 1 + 0.2 * tw;
    }
    stip(B[i] - bx, B[i + 1] - by, r, (0.1 + 0.44 * B[i + 3]) * (0.62 + 0.38 * q) * swell);
  }

  // The figures and beacons sit nearer than the band.
  const fx0 = px * 0.75;
  const fy0 = py * 0.75;
  for (let fi = 0; fi < FIGURES.length; fi++) {
    const [first, count, fx, fy, size, rot] = FIGURES[fi];
    const ax = fx * w - fx0;
    const ay = fy * h - fy0;
    const k = size * m;
    const c = Math.cos(rot);
    const sn = Math.sin(rot);
    for (let i = first; i < first + count; i++) {
      const u = unit[i * 2];
      const v = unit[i * 2 + 1];
      const x = ax + k * (c * u - sn * v);
      const y = ay + k * (sn * u + c * v);
      CONST_SPOTS[i * 3] = x;
      CONST_SPOTS[i * 3 + 1] = y;
      CONST_SPOTS[i * 3 + 2] = constStar(x, y, NAMED_STARS[i][2], i, s, small, moving, t);
    }
  }
  for (let i = 0; i < BEACONS.length; i++) {
    const b = BEACONS[i];
    constStar(b[0] * w - fx0, b[1] * h - fy0, b[2], 40 + i, s, small, moving, t);
  }

  // The Pleiades' reflection haze: faint grains scattered about the cluster.
  {
    const [, , fx, fy, size] = FIGURES[PLEIADES];
    const k = size * m;
    for (let j = 0; j < 22; j++) {
      const a = TAU * hash2(j, 11);
      const d = k * 0.62 * Math.sqrt(hash2(j, 13));
      stip(
        fx * w - fx0 + Math.cos(a) * d,
        fy * h - fy0 + Math.sin(a) * d * 0.8,
        s * (0.45 + 0.4 * hash2(j, 17)),
        0.16 + 0.1 * hash2(j, 19),
      );
    }
  }

  // Sightlines: short dashes of fine dots, held back from each star by its
  // clearance, faint enough to read as geometry and never as wiring.
  const step = Math.max(2.2, 4.6 * s * _activeDensityScale);
  for (let i = 0; i < FIGURE_LINKS.length; i += 2) {
    const a = FIGURE_LINKS[i] * 3;
    const b = FIGURE_LINKS[i + 1] * 3;
    const x1 = CONST_SPOTS[a];
    const y1 = CONST_SPOTS[a + 1];
    const dx = CONST_SPOTS[b] - x1;
    const dy = CONST_SPOTS[b + 1] - y1;
    const len = Math.sqrt(dx * dx + dy * dy);
    if (!(len > 1)) continue;
    const ux = dx / len;
    const uy = dy / len;
    let n = 0;
    for (let d = CONST_SPOTS[a + 2]; d < len - CONST_SPOTS[b + 2]; d += step) {
      if (n++ % 5 < 3) stip(x1 + ux * d, y1 + uy * d, 0.55 * s, 0.24);
    }
  }

  // Now and then a meteor: in about two of three seven-second windows, one
  // streak at a seeded time, place and angle, fading in and out along its path.
  if (moving && !small) {
    const P = 7;
    const LIFE = 1.1;
    const n = Math.floor(t / P);
    const p = (t - n * P - hash2(n, 3) * (P - LIFE)) / LIFE;
    if (p > 0 && p < 1 && hash2(n, 1) < 0.68) {
      const ang = 0.5 + 0.35 * hash2(n, 11); // radians below the horizontal
      const ux = Math.cos(ang) * (hash2(n, 9) < 0.5 ? 1 : -1);
      const uy = Math.sin(ang);
      const travel = 0.42 * m;
      const tail = 0.16 * m;
      const hx = w * (0.08 + 0.84 * hash2(n, 5)) + ux * travel * p;
      const hy = h * (0.04 + 0.3 * hash2(n, 7)) + uy * travel * p;
      const env = Math.sin(Math.PI * p);
      const gap = 2.6 * s;
      for (let d = 0; d < Math.min(travel * p, tail); d += gap) {
        const f = d / tail;
        stip(hx - ux * d, hy - uy * d, s * (1.5 - 1.1 * f), env * (1 - f) * 0.95);
      }
    }
  }

  // The backdrop's alpha is set for the dense fields; this sky is sparse, so
  // it is lifted until its anchor stars reach about 0.85 of the ink.
  stipFlush(ctx, a0, o.shape === 'square', gain * Math.max(1, 0.85 / Math.max(a0, 0.05)));
}

// ---- dunes: three receding ridges under a low sun on the right ---------------
// [baseline, amplitude (shares of h), wavelength (share of w), phase, pitch scale, haze]
const DUNES = [
  [0.43, 0.06, 0.42, 0.7, 0.62, 0.5],
  [0.62, 0.1, 0.7, 2.3, 0.8, 0.74],
  [0.88, 0.16, 1.1, 4.1, 1, 1],
];
let DUNE_CREST = new Float32Array(0);

// Ridged multifractal: each octave folds a skewed sine into a sharp crest and is
// weighted by the octave before it, so detail gathers on the ridges. 0 to ~1.3.
function ridged(u, ph) {
  let sum = 0;
  let amp = 1;
  let weight = 1;
  let f = 1;
  for (let k = 0; k < 4; k++) {
    const x = u * f + ph * (k + 1);
    let v = 1 - Math.abs(Math.sin(x + 0.42 * Math.sin(x)));
    v *= v * weight;
    weight = clamp(v * 1.8, 0, 1);
    sum += v * amp;
    amp *= 0.46;
    f *= 2.07;
  }
  return sum;
}

function drawDunes(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 10.5, 1.7);
  const hex = o.pattern !== 'matrix';
  const drift = t * 0.008;
  const cs = Math.max(2, Math.round(p * 0.28)); // crest sampling, px
  const cols = Math.ceil(w / cs) + 3;
  const maxCol = cols - 2;
  const invCs = 1 / cs;
  const invTwoCs = 0.5 / cs;
  if (DUNE_CREST.length < cols * 3) DUNE_CREST = new Float32Array(cols * 3);
  const C = DUNE_CREST;
  const ridgeTop = [Infinity, Infinity, Infinity];
  const ridgeBot = [-Infinity, -Infinity, -Infinity];
  for (let k = 0; k < 3; k++) {
    const [y0, amp, wl, ph] = DUNES[k];
    const baseOff = k * cols;
    const invSpan = TAU / (w * wl);
    const driftK = drift * (k + 1);
    let rTop = Infinity;
    let rBot = -Infinity;
    for (let i = 0; i < cols; i++) {
      const u = i * cs * invSpan + driftK;
      const cy = h * y0 - h * amp * Math.min(1.2, ridged(u, ph) / 1.1);
      C[baseOff + i] = cy;
      if (cy < rTop) rTop = cy;
      if (cy > rBot) rBot = cy;
    }
    ridgeTop[k] = rTop;
    ridgeBot[k] = rBot;
  }

  // Haze over the far ridge, thickest at the skyline.
  {
    const q = p * 0.6;
    const invFadeH = 1 / (h * 0.05);
    const yStart = Math.max(h * 0.2, ridgeTop[0] - h * 0.18);
    const yEnd = Math.min(h * 0.46, ridgeBot[0]);
    for (let j = 0, y = yStart; y < yEnd; j++, y += q * 0.866) {
      for (let i = 0, x = j & 1 ? q / 2 : 0; x < w; i++, x += q) {
        const hv = hash2(i, j);
        if (hv > 0.5) continue;
        const ci = clamp(Math.round(x * invCs), 1, maxCol);
        const c0 = C[ci];
        if (y >= c0) continue;
        if (hv > 0.5 * Math.exp(-(c0 - y) * invFadeH)) continue;
        stip(x, y, q * 0.24, 0.3);
      }
    }
  }

  for (let k = 0; k < 3; k++) {
    const haze = DUNES[k][5];
    const q = p * DUNES[k][4];
    const rise = hex ? q * 0.866 : q;
    const kOff = k * cols;
    const yStop = k < 2 ? Math.min(h + q, ridgeBot[k + 1]) : h + q;
    for (let j = 0, y = Math.max(0, ridgeTop[k]); y < yStop; j++, y += rise) {
      for (let x = hex && j & 1 ? q / 2 : 0; x < w + q; x += q) {
        const ci = clamp(Math.round(x * invCs), 1, maxCol);
        const c = C[kOff + ci];
        if (y < c) continue;
        if (k < 2 && y >= C[cols + ci]) continue;
        if (k < 1 && y >= C[cols * 2 + ci]) continue;
        const below = k < 2 ? Math.min(C[(k + 1) * cols + ci], h) : h;
        const depth = clamp((y - c) / Math.max(q, below - c), 0, 1);
        const sCi = kOff + clamp(Math.round((x + (y - c) * 0.8) * invCs), 1, maxCol);
        const slope = (C[sCi + 1] - C[sCi - 1]) * invTwoCs;
        const lit = smoothstep(-0.1, 0.12, slope);
        let light = lerp(0.08 + 0.1 * (1 - depth), 0.96 - 0.42 * depth, lit);
        if (lit > 0.02) {
          const rp = frac((y - c) / (q * 3.2) + 0.22 * Math.sin(x / (q * 9) + k * 1.7) - t * 0.04);
          if (rp < 0.22) light *= 1 - 0.5 * lit;
        }
        stip(x, y, q * 0.5 * Math.sqrt(light), (0.42 + 0.58 * light) * haze);
      }
    }
    // The crest: a crisp edge of light along each ridge.
    for (let x = 0; x < w; x += q * 0.55) {
      const ci = clamp(Math.round(x * invCs), 1, maxCol);
      const c = C[kOff + ci];
      if ((k < 1 && c >= C[cols * 2 + ci]) || (k < 2 && c >= C[cols + ci])) continue;
      stip(x, c, q * 0.3, haze);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- helix: a double helix in perspective, running up the diagonal ------------
// World units are pixels at the focal depth on a 900 px tall window.
const HELIX_R = 118;
const HELIX_PITCH = 430;
const HELIX_GROOVE = 0.78 * Math.PI; // the second strand trails: major and minor grooves
const HELIX_D = norm(1, -0.56, 0.6); // the axis, receding toward the top right
const HELIX_N1 = norm(HELIX_D[1], -HELIX_D[0], 0);
const HELIX_N2 = [
  HELIX_D[1] * HELIX_N1[2] - HELIX_D[2] * HELIX_N1[1],
  HELIX_D[2] * HELIX_N1[0] - HELIX_D[0] * HELIX_N1[2],
  HELIX_D[0] * HELIX_N1[1] - HELIX_D[1] * HELIX_N1[0],
];
const HELIX_L = norm(-0.5, -0.72, -0.48); // toward the light: up, left, in front

function drawHelix(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const S = Math.min(w, h) / 900;
  const smallFloor = S < 0.28 ? 0.32 : 0;
  const [Dx, Dy, Dz] = HELIX_D;
  const [ax1, ay1, az1] = HELIX_N1;
  const [ax2, ay2, az2] = HELIX_N2;
  const [Lx, Ly, Lz] = HELIX_L;
  const k = TAU / HELIX_PITCH;
  const phase = t * 0.22;
  const S0 = -1500;
  const S1 = 1800;
  const hw = w * 0.5;
  const hh = h * 0.5;
  const focal = S * 1000;

  // Backbones: each strand a ribbon three dots wide, lit by its outward normal.
  // The inside of the far turn shows through, dimmer.
  const backboneStep = 5.2 * _activeDensityScale;
  const rScale = clamp(Math.pow(_activeDensityScale, 0.25), 0.85, 1.15);
  for (let s = S0; s <= S1; s += backboneStep) {
    const cx = 30 + s * Dx;
    const cy = 40 + s * Dy;
    const cz = 1000 + s * Dz;
    for (let j = 0; j < 2; j++) {
      const th = k * s + phase + j * HELIX_GROOVE;
      const c = Math.cos(th);
      const sn = Math.sin(th);
      const nx = c * ax1 + sn * ax2;
      const ny = c * ay1 + sn * ay2;
      const nz = c * az1 + sn * az2;
      const bx = cx + HELIX_R * nx;
      const by = cy + HELIX_R * ny;
      const bz = cz + HELIX_R * nz;
      const facing = -(nx * bx + ny * by + nz * bz);
      const lam = nx * Lx + ny * Ly + nz * Lz;
      const shade = facing > 0 ? 0.2 + 0.8 * Math.max(0, lam) : 0.1 + 0.42 * Math.max(0, -lam);
      const back = facing > 0 ? 1 : 0.55;
      for (let v = -1; v <= 1; v++) {
        const z = bz + v * 7 * Dz;
        if (z < 160) continue;
        const pk = focal / z;
        const fog = clamp((z - 380) / 1320, 0, 1);
        const rk = Math.max(pk, smallFloor * (1 - 0.3 * fog));
        const edge = v === 0 ? 1 : 0.78;
        stip(
          hw + (bx + v * 7 * Dx) * pk,
          hh + (by + v * 7 * Dy) * pk,
          rk * rScale * (0.7 + 1.9 * shade) * edge,
          (0.3 + 0.7 * shade) * (1 - 0.62 * fog) * back,
        );
      }
    }
  }

  // Base pairs: 10.5 a turn, each a dotted chord split in the middle.
  const bp = HELIX_PITCH / 10.5;
  const dq = 0.068 * _activeDensityScale;
  for (let s = Math.ceil(S0 / bp) * bp; s <= S1; s += bp) {
    const cx = 30 + s * Dx;
    const cy = 40 + s * Dy;
    const cz = 1000 + s * Dz;
    const th = k * s + phase;
    const c1 = Math.cos(th);
    const s1 = Math.sin(th);
    const c2 = Math.cos(th + HELIX_GROOVE);
    const s2 = Math.sin(th + HELIX_GROOVE);
    const Ax = cx + HELIX_R * (c1 * ax1 + s1 * ax2);
    const Ay = cy + HELIX_R * (c1 * ay1 + s1 * ay2);
    const Az = cz + HELIX_R * (c1 * az1 + s1 * az2);
    const Bx = cx + HELIX_R * (c2 * ax1 + s2 * ax2);
    const By = cy + HELIX_R * (c2 * ay1 + s2 * ay2);
    const Bz = cz + HELIX_R * (c2 * az1 + s2 * az2);
    for (let q = 0.14; q < 0.88; q += dq) {
      if (Math.abs(q - 0.5) < 0.05) continue;
      const z = Az + (Bz - Az) * q;
      if (z < 160) continue;
      const pk = focal / z;
      const fog = clamp((z - 380) / 1320, 0, 1);
      stip(
        hw + (Ax + (Bx - Ax) * q) * pk,
        hh + (Ay + (By - Ay) * q) * pk,
        Math.max(smallFloor ? 0.31 : 0, pk * 0.55),
        0.5 * (1 - 0.6 * fog),
      );
    }
  }

  // A faint outer veil: a three-start helix of the other hand, wider and slower.
  const vk = -TAU / (HELIX_PITCH * 2.6);
  const veilStep = 15 * _activeDensityScale;
  for (let st = 0; st < 3; st++) {
    for (let s = S0; s <= S1; s += veilStep) {
      const th = vk * s - phase * 0.5 + (st * TAU) / 3;
      const c = Math.cos(th) * HELIX_R * 2.25;
      const sn = Math.sin(th) * HELIX_R * 2.25;
      const z = 1000 + s * Dz + c * az1 + sn * az2;
      if (z < 160) continue;
      const pk = focal / z;
      const fog = clamp((z - 380) / 1320, 0, 1);
      stip(
        hw + (30 + s * Dx + c * ax1 + sn * ax2) * pk,
        hh + (40 + s * Dy + c * ay1 + sn * ay2) * pk,
        Math.max(0.45, pk * 0.5),
        0.22 * (1 - 0.5 * fog),
      );
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- moire: two ring lattices and a grating, beating against each other -------
// The second lattice's wavenumber is the first's times phi^(1/8); the sources
// sit on a 3-4-5 (Pythagorean) diagonal and the grating runs at the golden angle.
const MOIRE_BEAT = Math.pow((1 + Math.sqrt(5)) / 2, 1 / 8);
const MOIRE_TILT = Math.atan2(3, 4);

function drawMoire(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 8.8, 1.6);
  const hex = o.pattern !== 'matrix';
  const rise = hex ? p * 0.866 : p;
  const rmax = p * 0.54;
  const cx = w / 2;
  const cy = h / 2;
  const k1 = TAU / Math.max(3.3 * p, base * 0.036);
  const k2 = k1 * MOIRE_BEAT;
  const k3 = k1 * 0.5;
  const sep = base * 0.15;
  const drift = MOIRE_TILT + t * 0.025;
  const ax = cx - sep * Math.cos(drift);
  const ay = cy - sep * Math.sin(drift);
  const bx = cx + sep * 0.8 * Math.cos(drift + 0.3);
  const by = cy + sep * 0.8 * Math.sin(drift + 0.3);
  const gx = Math.cos(GOLDEN_ANGLE) * k3;
  const gy = Math.sin(GOLDEN_ANGLE) * k3;
  const ph1 = -t * 0.5;
  const ph2 = t * 0.38;
  const ph3 = t * 0.16;
  const aperture = Math.sqrt(w * w + h * h) * 0.5;
  const invAperture = 1 / aperture;
  const apCut2 = (1.02 * aperture) * (1.02 * aperture);
  for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
    const dyA = y - ay;
    const dyB = y - by;
    const dyC = y - cy;
    const dyA2 = dyA * dyA;
    const dyB2 = dyB * dyB;
    const dyC2 = dyC * dyC;
    for (let x = hex && j & 1 ? p : p / 2; x < w + p; x += p) {
      const dxC = x - cx;
      const dC2 = dxC * dxC + dyC2;
      if (dC2 >= apCut2) continue;
      const dxA = x - ax;
      const dxB = x - bx;
      const a = 0.5 + 0.5 * Math.cos(k1 * Math.sqrt(dxA * dxA + dyA2) + ph1);
      const b = 0.5 + 0.5 * Math.cos(k2 * Math.sqrt(dxB * dxB + dyB2) + ph2);
      const g = 0.5 + 0.5 * Math.cos(gx * x + gy * y + ph3);
      // Where crests of both lattices coincide the dots swell; the grating
      // carves a slower third beat through them.
      let v = smoothstep(0.1, 0.8, a * b * (0.7 + 0.3 * g));
      // A round aperture: the field thins toward the corners.
      v *= 1 - smoothstep(0.72, 1.02, Math.sqrt(dC2) * invAperture);
      if (v < 0.02) continue;
      stip(x, y, rmax * Math.sqrt(v), 0.32 + 0.68 * v);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- prism: an upright glass prism in isometric view, splitting a beam --------
// World: x and z on the floor, y up; the prism's triangle has circumradius 1.
// Its faces are vertical, so a level beam refracts in its own plane and the
// path below is exact for those indices (dispersion widened so it reads).
const PRISM_H = 2.35;
const PRISM_YAW = -65 * RAD; // the near faces face 115 and -5 degrees
const PRISM_L = norm(-0.7, 0.85, 0.45); // toward the light: left, up
const PRISM_BEAM_Y = 1.25;
const GLASS = [1.44, 1.47, 1.5, 1.53, 1.56, 1.59, 1.62]; // red to violet
const PRISM_V = [0, 1, 2].map((i) => {
  const a = PRISM_YAW + (i * TAU) / 3;
  return [Math.cos(a), Math.sin(a)];
});

// A ray o + t d against the segment a-b; the distance t, or Infinity.
function rayEdge(ox, oz, dx, dz, a, b) {
  const ex = b[0] - a[0];
  const ez = b[1] - a[1];
  const den = dx * ez - dz * ex;
  if (Math.abs(den) < 1e-9) return Infinity;
  const wx = a[0] - ox;
  const wz = a[1] - oz;
  const tt = (wx * ez - wz * ex) / den;
  const s = (wx * dz - wz * dx) / den;
  return tt > 1e-6 && s >= 0 && s <= 1 ? tt : Infinity;
}

// Snell's law in 2D; n is a unit normal facing against d. Null past the critical angle.
function refract2(dx, dz, nx, nz, eta) {
  const ci = -(dx * nx + dz * nz);
  const k = 1 - eta * eta * (1 - ci * ci);
  if (k < 0) return null;
  const f = eta * ci - Math.sqrt(k);
  return [eta * dx + f * nx, eta * dz + f * nz];
}

// The outward normal of edge i (from vertex i to i + 1).
const prismNormal = (i) => {
  const m = PRISM_YAW + ((i + 0.5) * TAU) / 3;
  return [Math.cos(m), Math.sin(m)];
};

// The beam's path, worked out once: where it enters, and per band where it
// leaves and which way it goes.
let PRISM_PATH = null;
function prismPath() {
  if (PRISM_PATH) return PRISM_PATH;
  const d = [0.97, -0.24];
  const dl = Math.hypot(d[0], d[1]);
  d[0] /= dl;
  d[1] /= dl;
  // Aim a little above the middle of the lit face (edge 1).
  const a = PRISM_V[1];
  const b = PRISM_V[2];
  const aimX = a[0] + (b[0] - a[0]) * 0.42;
  const aimZ = a[1] + (b[1] - a[1]) * 0.42;
  const ox = aimX - d[0] * 14;
  const oz = aimZ - d[1] * 14;
  let tIn = Infinity;
  let eIn = -1;
  for (let i = 0; i < 3; i++) {
    const tt = rayEdge(ox, oz, d[0], d[1], PRISM_V[i], PRISM_V[(i + 1) % 3]);
    if (tt < tIn) {
      tIn = tt;
      eIn = i;
    }
  }
  const inX = ox + d[0] * tIn;
  const inZ = oz + d[1] * tIn;
  const [nx, nz] = prismNormal(eIn);
  const bands = [];
  for (const n of GLASS) {
    const d1 = refract2(d[0], d[1], nx, nz, 1 / n);
    if (!d1) continue;
    let tOut = Infinity;
    let eOut = -1;
    for (let i = 0; i < 3; i++) {
      if (i === eIn) continue;
      const tt = rayEdge(inX, inZ, d1[0], d1[1], PRISM_V[i], PRISM_V[(i + 1) % 3]);
      if (tt < tOut) {
        tOut = tt;
        eOut = i;
      }
    }
    if (eOut < 0) continue;
    const [mx, mz] = prismNormal(eOut);
    const d2 = refract2(d1[0], d1[1], -mx, -mz, n);
    if (!d2) continue;
    const l2 = Math.hypot(d2[0], d2[1]);
    bands.push([inX + d1[0] * tOut, inZ + d1[1] * tOut, d2[0] / l2, d2[1] / l2]);
  }
  PRISM_PATH = { ox, oz, inX, inZ, bands };
  return PRISM_PATH;
}

function prismStatic(w, h, p, hex) {
  return cachedArt(`prism:${w}:${h}:${p}:${hex}`, () => {
    const base = Math.min(w, h);
    const u = base * 0.15;
    const ox = w * 0.7;
    const oy = h * 0.72;
    const C30 = Math.cos(Math.PI / 6);
    const SX = (X, Z) => ox + (X - Z) * C30 * u;
    const SY = (X, Y, Z) => oy + ((X + Z) * 0.5 - Y) * u;
    const [Lx, Ly, Lz] = PRISM_L;
    const V = PRISM_V;
    const HU = PRISM_H * u;

    const sides = [];
    for (let i = 0; i < 3; i++) {
      const [nx, nz] = prismNormal(i);
      if (nx + nz <= 0) continue;
      const a = V[i];
      const b = V[(i + 1) % 3];
      const x0 = SX(a[0], a[1]);
      const y0 = SY(a[0], 0, a[1]);
      sides.push([x0, y0, SX(b[0], b[1]) - x0, SY(b[0], 0, b[1]) - y0, 0.06 + 0.8 * Math.max(0, nx * Lx + nz * Lz)]);
    }
    const top = V.map(([x, z]) => [SX(x, z), SY(x, PRISM_H, z)]);
    const inTop = (x, y) => {
      let sign = 0;
      for (let i = 0; i < 3; i++) {
        const [x1, y1] = top[i];
        const [x2, y2] = top[(i + 1) % 3];
        const c = (x2 - x1) * (y - y1) - (y2 - y1) * (x - x1);
        if (c === 0) continue;
        if (sign === 0) sign = Math.sign(c);
        else if (Math.sign(c) !== sign) return false;
      }
      return true;
    };
    let fs = 0;
    let fv = 0;
    const onSide = (f, x, y) => {
      fs = (x - f[0]) / f[2];
      fv = -(y - f[1] - fs * f[3]) / HU;
      return fs >= 0 && fs <= 1 && fv >= 0 && fv <= 1;
    };
    const onPrism = (x, y) => inTop(x, y) || sides.some((f) => onSide(f, x, y));

    const staticDots = [];
    const sideDots = [];

    const shadow = [];
    for (const [x, z] of V) {
      shadow.push([x, z], [x - (Lx / Ly) * PRISM_H, z - (Lz / Ly) * PRISM_H]);
    }
    const hull = convexHull(shadow);
    const inHull = (x, z) => {
      for (let i = 0; i < hull.length; i++) {
        const [x1, z1] = hull[i];
        const [x2, z2] = hull[(i + 1) % hull.length];
        if ((x2 - x1) * (z - z1) - (z2 - z1) * (x - x1) < 0) return false;
      }
      return true;
    };
    const pf = p * 1.5;
    const g = pf / u;
    const RF = 2.3;
    const nF = Math.ceil(RF / g);
    for (let i = -nF; i <= nF; i++) {
      for (let j = -nF; j <= nF; j++) {
        const X = i * g;
        const Z = j * g;
        const d = Math.hypot(X, Z);
        if (d > RF) continue;
        const x = SX(X, Z);
        const y = SY(X, 0, Z);
        if (onPrism(x, y)) continue;
        let fl = 0.46 * (1 - smoothstep(RF * 0.4, RF, d));
        if (inHull(X, Z)) fl *= 0.18;
        staticDots.push(x, y, pf * 0.5 * Math.sqrt(fl), 0.3 + 0.6 * fl);
      }
    }

    let x0 = Infinity;
    let x1 = -Infinity;
    let y0 = Infinity;
    let y1 = -Infinity;
    for (const [X, Z] of V) {
      x0 = Math.min(x0, SX(X, Z));
      x1 = Math.max(x1, SX(X, Z));
      y0 = Math.min(y0, SY(X, PRISM_H, Z));
      y1 = Math.max(y1, SY(X, 0, Z));
    }
    const rise = hex ? p * 0.866 : p;
    for (let j = 0, y = y0; y <= y1; j++, y += rise) {
      for (let x = x0 + (hex && j & 1 ? p / 2 : 0); x <= x1; x += p) {
        if (inTop(x, y)) {
          const light = 0.82 + 0.1 * Math.sin(((x - x0) / (x1 - x0 || 1)) * Math.PI);
          staticDots.push(x, y, p * 0.5 * Math.sqrt(light), 0.4 + 0.6 * light);
        } else {
          for (const f of sides) {
            if (!onSide(f, x, y)) continue;
            sideDots.push(x, y, fs + fv * 0.3, f[4] * (0.72 + 0.28 * fv), 0.4 + f[4]);
            break;
          }
        }
      }
    }

    const edge = (xa, ya, xb, yb, a) => {
      const len = Math.hypot(xb - xa, yb - ya);
      const n = Math.max(1, Math.round(len / (p * 0.5)));
      for (let i = 0; i <= n; i++) staticDots.push(xa + ((xb - xa) * i) / n, ya + ((yb - ya) * i) / n, p * 0.3, a);
    };
    for (let i = 0; i < 3; i++) edge(...top[i], ...top[(i + 1) % 3], 1);
    const uprights = new Set();
    for (let i = 0; i < 3; i++) {
      const [nx, nz] = prismNormal(i);
      if (nx + nz <= 0) continue;
      const a = V[i];
      const b = V[(i + 1) % 3];
      edge(SX(a[0], a[1]), SY(a[0], 0, a[1]), SX(b[0], b[1]), SY(b[0], 0, b[1]), 0.7);
      uprights.add(i).add((i + 1) % 3);
    }
    for (const i of uprights) {
      const [X, Z] = V[i];
      edge(SX(X, Z), SY(X, 0, Z), SX(X, Z), SY(X, PRISM_H, Z), 0.95);
    }

    const path = prismPath();
    const beams = [];
    const addBeam = (xa, za, xb, zb, yOff, gap, r, a, fade) => {
      const sxa = SX(xa, za);
      const sya = SY(xa, PRISM_BEAM_Y + yOff, za);
      const dx = SX(xb, zb) - sxa;
      const dy = SY(xb, PRISM_BEAM_Y + yOff, zb) - sya;
      const len = Math.hypot(dx, dy);
      if (len > 0) beams.push(sxa, sya, dx / len, dy / len, len, gap, r, a, fade);
    };
    for (const yOff of [-0.05, 0, 0.05]) {
      addBeam(path.ox, path.oz, path.inX, path.inZ, yOff, p * 0.62, p * 0.3, yOff ? 0.7 : 0.95, 0);
    }
    path.bands.forEach(([ex, ez, dx, dz], b) => {
      const v = path.bands.length - 1 - b;
      addBeam(path.inX, path.inZ, ex, ez, 0, p * 0.7, p * 0.24, 0.45, 0);
      addBeam(ex, ez, ex + dx * 16, ez + dz * 16, 0, p * (0.55 + 0.14 * v), p * (0.2 + 0.035 * v), 0.95, u * 6);
    });

    return {
      staticDots: Float32Array.from(staticDots),
      sideDots: Float32Array.from(sideDots),
      beams: Float32Array.from(beams),
    };
  });
}

function drawPrism(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 6.6, 1.5);
  const { staticDots, sideDots, beams } = prismStatic(w, h, p, o.pattern !== 'matrix');
  for (let i = 0; i < staticDots.length; i += 4) {
    stip(staticDots[i], staticDots[i + 1], staticDots[i + 2], staticDots[i + 3]);
  }
  const glint = frac(0.12 + t * 0.018) * 1.8 - 0.4;
  const rSideBase = p * 0.5;
  for (let i = 0; i < sideDots.length; i += 5) {
    const gOff = (sideDots[i + 2] - glint) * (1 / 0.06);
    const sheen = 0.5 * Math.exp(-(gOff * gOff));
    const light = Math.min(1, sideDots[i + 3] + sheen * sideDots[i + 4]);
    stip(sideDots[i], sideDots[i + 1], rSideBase * Math.sqrt(light), 0.4 + 0.6 * light);
  }
  const tFlow = t * 14;
  for (let i = 0; i < beams.length; i += 9) {
    const sxa = beams[i];
    const sya = beams[i + 1];
    const ux = beams[i + 2];
    const uy = beams[i + 3];
    const len = beams[i + 4];
    const gap = beams[i + 5];
    const r = beams[i + 6];
    const a = beams[i + 7];
    const fade = beams[i + 8];
    const invFade = fade ? 1 / fade : 0;
    for (let d = tFlow % gap; d < len; d += gap) {
      const k = fade ? Math.exp(-d * invFade) : 1;
      stip(sxa + ux * d, sya + uy * d, r * (0.6 + 0.4 * k), a * k);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// Convex hull of [x, z] points (monotone chain), anticlockwise.
function convexHull(points) {
  const pts = points.slice().sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  const cross = (o, a, b) => (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
  const lower = [];
  for (const p of pts) {
    while (lower.length >= 2 && cross(lower[lower.length - 2], lower[lower.length - 1], p) <= 0) lower.pop();
    lower.push(p);
  }
  const upper = [];
  for (let i = pts.length - 1; i >= 0; i--) {
    const p = pts[i];
    while (upper.length >= 2 && cross(upper[upper.length - 2], upper[upper.length - 1], p) <= 0) upper.pop();
    upper.push(p);
  }
  return lower.slice(0, -1).concat(upper.slice(0, -1));
}

// ---- radar: sonar over a coast, logarithmic rings, a sweep with persistence ----
// Terrain in units of min(w, h) from the radar's origin.
// [x, y, spread along, spread across, angle, height]
const ECHO_BLOBS = [
  [-0.78, -0.22, 0.34, 0.16, 0.5, 1.0],
  [-0.46, 0.3, 0.22, 0.12, -0.4, 0.8],
  [0.36, -0.42, 0.26, 0.14, 1.1, 0.9],
  [0.52, 0.26, 0.18, 0.18, 0, 0.7],
  [-0.1, -0.6, 0.3, 0.1, -0.2, 0.75],
  [-1.15, 0.45, 0.3, 0.22, 0.9, 0.95],
  [0.15, 0.55, 0.12, 0.25, 0.3, 0.6],
];
// [x, y, rim radius, rim width, depth]
const ECHO_CRATERS = [
  [0.36, -0.42, 0.08, 0.025, 0.5],
  [-0.8, -0.2, 0.11, 0.03, 0.45],
  [-1.1, 0.5, 0.07, 0.02, 0.4],
];
const ECHO_SEA = 0.32;
const ECHO_TIER = 0.12;

function echoAt(x, y) {
  let e = 0.09 * Math.sin(x * 9.1 + 1.3) * Math.sin(y * 7.7 - 0.6) + 0.05 * Math.sin(x * 23 - y * 19 + 0.4);
  for (const [bx, by, su, sv, an, ht] of ECHO_BLOBS) {
    const dx = x - bx;
    const dy = y - by;
    const c = Math.cos(an);
    const s = Math.sin(an);
    const pu = (dx * c + dy * s) / su;
    const pv = (dy * c - dx * s) / sv;
    e += ht * Math.exp(-0.5 * (pu * pu + pv * pv));
  }
  for (const [cx, cy, rc, wc, dep] of ECHO_CRATERS) {
    const d = Math.hypot(x - cx, y - cy);
    e += dep * Math.exp(-(((d - rc) / wc) ** 2)) - dep * 0.8 * Math.exp(-((d / (rc * 0.8)) ** 2));
  }
  return e;
}

const RADAR_CORNERS = [[-1, -1], [1, -1], [-1, 1], [1, 1]];

// Rings, ticks and spokes as [x, y, r, a]; echoes and open water as [x, y, angle, r, a].
function radarStatic(w, h, p) {
  return cachedArt(`radar:${w}:${h}:${p}`, () => {
    const base = Math.min(w, h);
    const ox = w * 0.62;
    const oy = h * 0.56;
    const far = Math.hypot(Math.max(ox, w - ox), Math.max(oy, h - oy));
    const on = (x, y) => x > -p && x < w + p && y > -p && y < h + p;
    const grid = [];
    let scale = 0;
    for (let n = 0, R = base * 0.045; R < far; n++, R *= 1.42) {
      const major = n % 3 === 2;
      if (!scale && R > base * 0.33) scale = R;
      const m = Math.ceil((TAU * R) / (p * 1.6));
      const visCount = visibleAngleRanges(ox, oy, R, w, h, p, _ringVis);
      for (let vi = 0; vi < visCount; vi += 2) {
        const a0 = _ringVis[vi];
        const a1 = _ringVis[vi + 1];
        const iStart = Math.max(0, Math.ceil((a0 / TAU) * m));
        const iEnd = Math.min(m - 1, a1 >= TAU ? m - 1 : Math.floor((a1 / TAU) * m));
        for (let i = iStart; i <= iEnd; i++) {
          const a = (i / m) * TAU;
          const x = ox + Math.cos(a) * R;
          const y = oy + Math.sin(a) * R;
          if (on(x, y)) grid.push(x, y, p * (major ? 0.3 : 0.2), major ? 0.62 : 0.36);
        }
      }
    }
    for (let s = 0; s < 12; s++) {
      const a = (s / 12) * TAU;
      for (let d = base * 0.045; d < far; d += p * 2.4) {
        const x = ox + Math.cos(a) * d;
        const y = oy + Math.sin(a) * d;
        if (on(x, y)) grid.push(x, y, p * 0.17, s % 3 === 0 ? 0.42 : 0.26);
      }
    }
    // The bearing scale: every 2 degrees, longer at 10, longest at the cardinals.
    for (let deg = 0; deg < 360; deg += 2) {
      const a = deg * RAD - Math.PI / 2;
      const len = deg % 90 === 0 ? 5 : deg % 10 === 0 ? 2.5 : 1;
      for (let j = 0; j < len; j += 0.5) {
        const d = scale + p * (0.9 + j);
        const x = ox + Math.cos(a) * d;
        const y = oy + Math.sin(a) * d;
        if (on(x, y)) grid.push(x, y, p * (deg % 90 === 0 ? 0.3 : 0.22), deg % 10 === 0 ? 0.8 : 0.5);
      }
    }
    // Echoes, sampled on rings so the sweep reads them in order.
    const land = [];
    const water = [];
    for (let ri = 0, r = p * 1.5; r < far; ri++, r += p) {
      const m = Math.floor((TAU * r) / p);
      const off = (ri & 1) * 0.5;
      const visCount = visibleAngleRanges(ox, oy, r, w, h, p, _ringVis);
      for (let vi = 0; vi < visCount; vi += 2) {
        const a0 = _ringVis[vi];
        const a1 = _ringVis[vi + 1];
        const iStart = Math.max(0, Math.ceil((a0 / TAU) * m - off));
        const iEnd = Math.min(m - 1, a1 >= TAU ? m - 1 : Math.floor((a1 / TAU) * m - off));
        for (let i = iStart; i <= iEnd; i++) {
          const a = ((i + off) / m) * TAU;
          const x = ox + Math.cos(a) * r;
          const y = oy + Math.sin(a) * r;
          if (!on(x, y)) continue;
          const e = echoAt((x - ox) / base, (y - oy) / base);
          if (e < ECHO_SEA) {
            if (hash2(i, ri) < 0.16) water.push(x, y, a, p * 0.2, 0.55);
            continue;
          }
          const tier = (e - ECHO_SEA) / ECHO_TIER;
          const level = Math.min(4, Math.floor(tier));
          const contour = tier - Math.floor(tier) < 0.18;
          land.push(x, y, a, p * (0.2 + 0.075 * level) * (contour ? 1.15 : 1), contour ? 1 : 0.55 + 0.1 * level);
        }
      }
    }
    return {
      ox,
      oy,
      far,
      grid: Float32Array.from(grid),
      land: Float32Array.from(land),
      water: Float32Array.from(water),
    };
  });
}

function drawRadar(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 7.2, 1.6, 26000);
  const R = radarStatic(w, h, p);
  const { ox, oy, far, grid, land, water } = R;
  for (let i = 0; i < grid.length; i += 4) stip(grid[i], grid[i + 1], grid[i + 2], grid[i + 3]);
  // The sweep turns clockwise; what it passes glows, then fades like phosphor.
  const sweep = -0.95 + t * 0.32;
  for (let i = 0; i < land.length; i += 5) {
    const glow = Math.exp(-wrapAngle(sweep - land[i + 2]) / 2.1);
    stip(land[i], land[i + 1], land[i + 3] * (0.5 + 0.5 * glow), land[i + 4] * (0.18 + 0.82 * glow));
  }
  for (let i = 0; i < water.length; i += 5) {
    const since = wrapAngle(sweep - water[i + 2]);
    if (since < 0.9) stip(water[i], water[i + 1], water[i + 3], water[i + 4] * Math.exp(-since / 0.3));
  }
  const ca = Math.cos(sweep);
  const sa = Math.sin(sweep);
  const cb = Math.cos(sweep - 0.014);
  const sb = Math.sin(sweep - 0.014);
  for (let d = p * 2; d < far; d += p * 0.8) {
    stip(ox + ca * d, oy + sa * d, p * 0.34, 1);
    stip(ox + cb * d, oy + sb * d, p * 0.24, 0.45);
  }
  // Contacts, bracketed while they are fresh.
  const rnd = seeded(5);
  const base = Math.min(w, h);
  for (let i = 0; i < 6; i++) {
    const a = rnd() * TAU;
    const d = base * (0.22 + rnd() * 0.5);
    const glow = Math.exp(-wrapAngle(sweep - a) / 1.6);
    const x = ox + Math.cos(a) * d;
    const y = oy + Math.sin(a) * d;
    stip(x, y, p * 0.55 * (0.4 + 0.6 * glow), 0.4 + 0.6 * glow);
    if (glow < 0.25) continue;
    const q = p * 2.2;
    for (let c = 0; c < 4; c++) {
      stip(x + RADAR_CORNERS[c][0] * q, y + RADAR_CORNERS[c][1] * q, p * 0.2, glow);
    }
  }
  for (let i = 0; i < 6; i++) {
    const a = (i / 6) * TAU;
    stip(ox + Math.cos(a) * p * 0.9, oy + Math.sin(a) * p * 0.9, p * 0.2, 0.8);
  }
  stip(ox, oy, p * 0.4, 1);
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- ripple: three phased emitters on a hexagonal halftone ---------------------
// v = sum of sin(k r_i - w t + phi_i) / sqrt(r_i + c), with phases a third of a
// turn apart. The distances and weights are fixed for a size, so they are kept.
const RIPPLE_SOURCES = [
  [0.16, 0.74],
  [0.84, 0.18],
  [0.9, 0.9],
];

function rippleStatic(w, h, p, hex) {
  return cachedArt(`ripple:${w}:${h}:${p}:${hex}`, () => {
    const base = Math.min(w, h);
    const k = TAU / Math.max(3.4 * p, base * 0.072);
    const src = RIPPLE_SOURCES.map(([sx, sy]) => [sx * w, sy * h]);
    const rise = hex ? p * 0.866 : p;
    const cells = [];
    for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
      for (let i = 0, x = hex && j & 1 ? p : p / 2; x < w + p; i++, x += p) {
        cells.push(x, y, hash2(i, j));
        let sum = 0;
        for (const [sx, sy] of src) {
          const r = Math.hypot(x - sx, y - sy);
          const a = 1 / Math.sqrt(r / base + 0.05);
          cells.push(k * r, a);
          sum += a;
        }
        cells.push(1.7 / sum);
      }
    }
    return { cells: Float32Array.from(cells), src, lambda: TAU / k };
  });
}

function drawRipple(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 9, 1.6, 38000);
  const { cells, src, lambda } = rippleStatic(w, h, p, o.pattern !== 'matrix');
  const rmax = p * 0.54;
  const om = t * 0.85;
  const ph2 = (TAU / 3) - om;
  const ph3 = (2 * TAU) / 3 - om;
  for (let i = 0; i < cells.length; i += 10) {
    const v =
      (cells[i + 4] * Math.sin(cells[i + 3] - om) +
        cells[i + 6] * Math.sin(cells[i + 5] + ph2) +
        cells[i + 8] * Math.sin(cells[i + 7] + ph3)) *
      cells[i + 9];
    // Crests bloom into beads; troughs keep a thin mist.
    const crest = smoothstep(0.12, 0.9, v);
    if (crest > 0.02) stip(cells[i], cells[i + 1], rmax * crest ** 0.65, 0.5 + 0.5 * crest);
    else if (v < 0 && cells[i + 2] < 0.4) stip(cells[i], cells[i + 1], p * 0.18, 0.16 - 0.1 * v);
  }
  // The emitters: a bright core inside a ring of fine dots.
  for (const [sx, sy] of src) {
    stip(sx, sy, p * 0.6, 1);
    const R = lambda * 0.35;
    for (let m = 0; m < 12; m++) {
      const a = (m / 12) * TAU;
      stip(sx + Math.cos(a) * R, sy + Math.sin(a) * R, p * 0.2, 0.75);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- horizon: a perspective plain running to terraced ranges -----------------
// [height (share of h), wavelength (share of w), phase, terrace step (share of h),
//  light, pitch scale], farthest first.
const RANGES = [
  [0.27, 0.42, 0.4, 0.024, 0.4, 0.6],
  [0.2, 0.3, 2.2, 0.02, 0.56, 0.72],
  [0.14, 0.22, 4.0, 0.016, 0.76, 0.86],
  [0.085, 0.16, 5.3, 0.012, 0.95, 1],
];
const HORIZON_AT = 0.62;

// The ranges, the haze and the horizon line do not move, so they are kept as
// [x, y, r, a] for a size.
function horizonStatic(w, h, p, hex) {
  return cachedArt(`horizon:${w}:${h}:${p}:${hex}`, () => {
    const yh = h * HORIZON_AT;
    const cs = 2;
    const cols = Math.ceil(w / cs) + 3;
    const M = new Float32Array(cols * RANGES.length);
    // Low in the middle, so a valley opens behind the page's input.
    const env = (x) => 0.16 + 0.84 * smoothstep(0.05, 0.46, Math.abs(x / w - 0.5));
    let peak = 0;
    RANGES.forEach(([ht, wl, ph], k) => {
      for (let i = 0; i < cols; i++) {
        const x = i * cs;
        const m = h * ht * env(x) * Math.min(1.2, ridged((x / (w * wl)) * TAU, ph) / 1.1);
        M[k * cols + i] = m;
        peak = Math.max(peak, m);
      }
    });
    const col = (x) => clamp(Math.round(x / cs), 1, cols - 2);
    const out = [];
    for (let k = 0; k < RANGES.length; k++) {
      const [, , , step, light0, ps] = RANGES[k];
      const q = p * ps;
      const rise = hex ? q * 0.866 : q;
      const T = h * step;
      for (let j = 0, y = yh - peak; y < yh; j++, y += rise) {
        for (let x = hex && j & 1 ? q / 2 : 0; x < w + q; x += q) {
          const i = col(x);
          const hy = yh - y;
          if (hy > M[k * cols + i]) continue;
          // A nearer range in front hides this one.
          let front = false;
          for (let n = k + 1; n < RANGES.length; n++) if (hy <= M[n * cols + i]) front = true;
          if (front) continue;
          const slope = (M[k * cols + i - 1] - M[k * cols + i + 1]) / (2 * cs);
          const lit = smoothstep(-0.15, 0.15, -slope); // faces turned to a light on the left
          const rel = hy / (M[k * cols + i] || 1);
          // Terrace edges catch the light; treads between them stay finer.
          const edge = frac(hy / T) < 0.26;
          const light = light0 * (edge ? 0.55 + 0.45 * lit : 0.16 + 0.42 * lit) * (0.72 + 0.28 * rel);
          out.push(x, y, q * 0.5 * Math.sqrt(light), (0.35 + 0.65 * light) * (0.45 + 0.55 * light0));
        }
      }
    }
    // Haze: a fine stipple thickening down to the horizon.
    const hq = p * 0.6;
    for (let j = 0, y = yh - h * 0.12; y < yh; j++, y += hq * 0.866) {
      for (let i = 0, x = j & 1 ? hq / 2 : 0; x < w; i++, x += hq) {
        if (hash2(i + 101, j) < 0.35 * Math.exp(-(yh - y) / (h * 0.03))) out.push(x, y, hq * 0.25, 0.3);
      }
    }
    for (let x = 0; x < w; x += p * 0.5) out.push(x, yh, p * 0.3, 0.85);
    return Float32Array.from(out);
  });
}

function drawHorizon(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 7, 1.5);
  const ranges = horizonStatic(w, h, p, o.pattern !== 'matrix');
  for (let i = 0; i < ranges.length; i += 4) stip(ranges[i], ranges[i + 1], ranges[i + 2], ranges[i + 3]);
  // The plain: a square grid seen from eye height 1. A row at depth z lies at
  // yh + f / z and its columns at cx + f X / z, so it runs to the vanishing
  // point; dots shrink with distance and fade into the haze.
  const yh = h * HORIZON_AT;
  const cx = w / 2;
  const f = (h - yh) * 1.6;
  const tile = 0.5;
  const drift = (t * 0.25) % tile;
  const sub = 4;
  for (let j = 0; ; j++) {
    const z = 1.6 + j * tile - drift;
    const gap = (f * tile) / (z * z);
    if (gap < 1.6) break;
    const y = yh + f / z;
    const fog = 1 - Math.exp(-z / 7);
    const r = Math.min(p * 0.5, p * 0.42 * (2.4 / z) ** 0.85);
    const a = 0.95 * (1 - 0.8 * fog);
    const half = Math.ceil(((w / 2) * z) / (f * tile)) + 1;
    for (let c = -half; c <= half; c++) {
      const X = c * tile;
      stip(cx + (f * X) / z, y, r, a);
      // Finer dots along both lines, where there is room for them.
      if (gap < p * 2) continue;
      for (let s = 1; s < sub; s++) {
        const zz = z + (tile * s) / sub;
        stip(cx + (f * X) / zz, yh + f / zz, r * 0.45, a * 0.6);
        stip(cx + (f * (X + (tile * s) / sub)) / z, y, r * 0.45, a * 0.6);
      }
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- lissajous: the (3, 4, 5) Lissajous knot as a tube of dotted rings --------
// c(u) = (1.62 sin(3u + 0.7), sin(4u), sin(5u)), widened in x to suit the page.
// Rings follow parallel-transport frames (no flips at inflections), with the
// closing twist spread along the loop so the tube meets itself cleanly.
const KNOT_RINGS = 1400;
const KNOT_SIDES = 8;
const KNOT_TUBE = 0.075;
const KNOT_L = norm(-0.45, -0.6, 0.66); // toward the light, camera space (y down)
const KNOT_HALF = norm(KNOT_L[0], KNOT_L[1], KNOT_L[2] + 1);
let KNOT_ZB = new Float32Array(0);

function knot(rings = KNOT_RINGS) {
  return cachedArt(`knot:${rings}`, () => {
    const N = rings;
    const C = new Float32Array(N * 3);
    for (let i = 0; i < N; i++) {
      const u = (i / N) * TAU;
      C[i * 3] = 1.62 * Math.sin(3 * u + 0.7);
      C[i * 3 + 1] = Math.sin(4 * u);
      C[i * 3 + 2] = Math.sin(5 * u);
    }
    const at = (i, k) => C[(((i % N) + N) % N) * 3 + k];
    const T = new Float32Array(N * 3);
    for (let i = 0; i < N; i++) {
      const v = norm(at(i + 1, 0) - at(i - 1, 0), at(i + 1, 1) - at(i - 1, 1), at(i + 1, 2) - at(i - 1, 2));
      T.set(v, i * 3);
    }
    const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    const tan = (i) => [T[i * 3], T[i * 3 + 1], T[i * 3 + 2]];
    const transport = (n, tv) => {
      const d = dot(n, tv);
      return norm(n[0] - d * tv[0], n[1] - d * tv[1], n[2] - d * tv[2]);
    };
    const Ns = new Array(N);
    Ns[0] = transport([0, 0, 1], tan(0));
    for (let i = 1; i < N; i++) Ns[i] = transport(Ns[i - 1], tan(i));
    const t0 = tan(0);
    const end = transport(Ns[N - 1], t0);
    const twist = Math.atan2(dot(cross(end, Ns[0]), t0), dot(end, Ns[0]));
    const M = KNOT_SIDES;
    const P = new Float32Array(N * M * 6);
    for (let i = 0; i < N; i++) {
      const tv = tan(i);
      const phi = (twist * i) / N;
      const n0 = Ns[i];
      const b0 = cross(tv, n0);
      const n = [0, 1, 2].map((k) => Math.cos(phi) * n0[k] + Math.sin(phi) * b0[k]);
      const b = cross(tv, n);
      for (let j = 0; j < M; j++) {
        const th = (TAU * (j + (i & 1) * 0.5)) / M;
        const o = (i * M + j) * 6;
        for (let k = 0; k < 3; k++) {
          const nk = Math.cos(th) * n[k] + Math.sin(th) * b[k];
          P[o + k] = C[i * 3 + k] + KNOT_TUBE * nk;
          P[o + 3 + k] = nk;
        }
      }
    }
    return { C, P, rings: N };
  });
}

function drawLissajous(ctx, w, h, t, o, calm, a0, gain) {
  const rings = clamp(Math.round(KNOT_RINGS / Math.pow(_activeDensityScale, 1.3)), 750, 2800);
  const { C, P } = knot(rings);
  stipBegin(w, h, calm);
  const sc = Math.min(w * 0.27, h * 0.4);
  const cx = w / 2;
  const cy = h / 2;
  const yaw = 0.62 + t * 0.045;
  const cyw = Math.cos(yaw);
  const syw = Math.sin(yaw);
  const cp = Math.cos(0.38);
  const sp = Math.sin(0.38);
  const cam = 4.2;
  const [Lx, Ly, Lz] = KNOT_L;
  const [Hx, Hy, Hz] = KNOT_HALF;
  // A coarse depth buffer of the tube's front surface, so a strand passing
  // behind another is hidden rather than shown through it.
  const cell = Math.max(3, 5 * sizeOf(w, h));
  const gw = Math.ceil(w / cell) + 1;
  const gh = Math.ceil(h / cell) + 1;
  if (KNOT_ZB.length < gw * gh) KNOT_ZB = new Float32Array(gw * gh);
  const zb = KNOT_ZB;
  zb.fill(-1e9, 0, gw * gh);
  for (let i = 0; i < rings; i++) {
    const x = C[i * 3];
    const y = C[i * 3 + 1];
    const z = C[i * 3 + 2];
    const x1 = x * cyw + z * syw;
    const z1 = z * cyw - x * syw;
    const y2 = y * cp - z1 * sp;
    const z2 = y * sp + z1 * cp;
    const k = cam / (cam - z2);
    const rr = KNOT_TUBE * sc * k * 0.92;
    const gx = (cx + x1 * sc * k) / cell;
    const gy = (cy + y2 * sc * k) / cell;
    const span = rr / cell;
    const front = z2 + KNOT_TUBE;
    for (let b = Math.max(0, Math.floor(gy - span)); b <= Math.min(gh - 1, Math.ceil(gy + span)); b++) {
      for (let a = Math.max(0, Math.floor(gx - span)); a <= Math.min(gw - 1, Math.ceil(gx + span)); a++) {
        const ix = b * gw + a;
        if (zb[ix] < front) zb[ix] = front;
      }
    }
  }
  const rk = Math.max(0.64, sc * 0.0085 * clamp(Math.pow(_activeDensityScale, 0.3), 0.85, 1.15));
  for (let o6 = 0; o6 < P.length; o6 += 6) {
    const nx = P[o6 + 3];
    const ny = P[o6 + 4];
    const nz = P[o6 + 5];
    const nz1 = nz * cyw - nx * syw;
    const nzc = ny * sp + nz1 * cp;
    if (nzc < 0.02) continue; // the far side of the tube
    const nxc = nx * cyw + nz * syw;
    const nyc = ny * cp - nz1 * sp;
    const x = P[o6];
    const y = P[o6 + 1];
    const z = P[o6 + 2];
    const x1 = x * cyw + z * syw;
    const z1 = z * cyw - x * syw;
    const y2 = y * cp - z1 * sp;
    const z2 = y * sp + z1 * cp;
    const k = cam / (cam - z2);
    const sx = cx + x1 * sc * k;
    const sy = cy + y2 * sc * k;
    const gx = Math.floor(sx / cell);
    const gy = Math.floor(sy / cell);
    if (gx >= 0 && gy >= 0 && gx < gw && gy < gh && zb[gy * gw + gx] > z2 + KNOT_TUBE * 1.25) continue;
    const lam = Math.max(0, nxc * Lx + nyc * Ly + nzc * Lz);
    const spec = Math.max(0, nxc * Hx + nyc * Hy + nzc * Hz) ** 20;
    const light = Math.min(1, 0.12 + 0.7 * lam + 0.45 * spec);
    const depth = clamp((z2 + 1.3) / 2.6, 0, 1);
    stip(sx, sy, rk * k * (0.35 + 0.85 * light), (0.3 + 0.7 * light) * (0.45 + 0.55 * depth));
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- spiral: phyllotaxis round a nautilus of logarithmic chambers -------------
// Seed i sits at angle i * 137.507764 deg and radius c * i^0.6, so seeds spread a
// little as they bloom out. Seeds of one parastichy family share i mod F; the
// phase (i * q mod F) / F, with q the inverse of the neighbouring Fibonacci
// number mod F, steps by 1/F from arm to arm, so cos(K * TAU * phase) lays K
// smooth ridges across the F arms. The 21 and 34 families wind opposite ways.
const PHYLLO_E = 0.6;
const NAUTILUS_B = Math.log(3) / TAU; // the shell grows threefold a turn
const NAUTILUS_TURNS = 3;
const NAUTILUS_SEPTA = 12;
const inverseMod = (a, m) => {
  for (let q = 1; q < m; q++) if ((a * q) % m === 1) return q;
  return 1;
};
const PARASTICHY = [
  [21, inverseMod(13, 21), 3],
  [34, inverseMod(21, 34), 5],
];

function drawSpiral(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const fx = w * 0.66;
  const fy = h * 0.6;
  const reach = Math.hypot(Math.max(fx, w - fx), Math.max(fy, h - fy)) + 8;
  const out = pitchOf(w, h, 16, 3.2); // spacing at the rim
  const spread = Math.sqrt(TAU * PHYLLO_E);
  const total = Math.min(65000, Math.ceil(((reach * spread) / out) ** 2));
  const c = reach / total ** PHYLLO_E;
  const spin = t * 0.01;
  const shell = base * 0.36;
  const a = shell / Math.exp(NAUTILUS_B * TAU * NAUTILUS_TURNS);
  const [[F1, q1, K1], [F2, q2, K2]] = PARASTICHY;
  for (let i = 1; i <= total; i++) {
    const r = c * i ** PHYLLO_E;
    const th = i * GOLDEN_ANGLE + spin;
    const x = fx + Math.cos(th) * r;
    const y = fy + Math.sin(th) * r;
    if (x < -8 || x > w + 8 || y < -8 || y > h + 8) continue;
    const gap = c * spread * i ** (PHYLLO_E - 0.5);
    let light;
    // Inside the shell: whorl number n along the log spiral r = a e^(b (th + TAU n)).
    const tw = wrapAngle(th);
    const n = r > a ? (Math.log(r / a) / NAUTILUS_B - tw) / TAU : -1;
    if (n >= 0 && n < NAUTILUS_TURNS) {
      const fw = frac(n);
      const wall = Math.min(fw, 1 - fw) * 0.667 * r; // px to the nearest coil wall
      const q = ((tw + 0.9 * fw) * NAUTILUS_SEPTA) / TAU; // septa curve with the whorl
      const fq = frac(q);
      const septum = Math.min(fq, 1 - fq) * (TAU / NAUTILUS_SEPTA) * r;
      const body = n > NAUTILUS_TURNS - 0.25; // the living chamber has no septa
      if (wall < gap * 0.7) light = 1;
      else if (!body && septum < gap * 0.55) light = 0.85;
      else light = (0.22 + 0.48 * fq) * (0.6 + (0.4 * n) / NAUTILUS_TURNS);
    } else {
      const p1 = ((i * q1) % F1) / F1;
      const p2 = ((i * q2) % F2) / F2;
      const ridge =
        (0.5 + 0.5 * Math.cos(TAU * K1 * p1 + t * 0.15)) * (0.5 + 0.5 * Math.cos(TAU * K2 * p2 - t * 0.11));
      const bloom = smoothstep(shell * 0.9, shell * 1.3, r) * (1 - 0.5 * smoothstep(reach * 0.6, reach, r));
      light = (0.1 + 0.78 * ridge ** 0.8) * (0.35 + 0.65 * bloom);
    }
    stip(x, y, gap * 0.42 * Math.sqrt(light), 0.3 + 0.7 * light);
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- aurora: layered ribbon curtains billowing with magnetic shimmer --------
const AURORA_CURTAINS = [
  [0.36, 0.22, 2.3, 0.0, 0.72, 0.88],
  [0.49, 0.26, 3.1, 1.8, 0.92, 1.0],
  [0.62, 0.20, 2.7, 3.6, 0.64, 0.82],
];

let AURORA_Y = new Float32Array(256);
let AURORA_ENV = new Float32Array(256);

function drawAurora(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 8.0, 1.5, 26000);
  const dx = p * 0.78;
  const dy = p * 0.84;
  const invW = 1 / (w || 1);
  for (let c = 0; c < AURORA_CURTAINS.length; c++) {
    const [yShare, hShare, freq, ph, str, pitchScale] = AURORA_CURTAINS[c];
    const q = p * pitchScale;
    const ch = h * hShare;
    const dv = dy / Math.max(ch, 12);
    const steps = Math.ceil(1 / dv);
    if (AURORA_Y.length < steps) {
      AURORA_Y = new Float32Array(steps);
      AURORA_ENV = new Float32Array(steps);
    }
    for (let s = 0; s < steps; s++) {
      const v = s * dv;
      AURORA_Y[s] = v * ch;
      AURORA_ENV[s] = Math.exp(-v * 2.45) * (1 - Math.exp(-v * 14)) * 2.2 * str;
    }
    const freqHalf = freq * TAU * 0.5;
    const freqHigh = freq * TAU * 1.15;
    for (let x = 0; x <= w; x += dx) {
      const u = x * invW;
      const a1 = u * freqHalf + ph + t * 0.16;
      const a2 = u * freqHigh - t * 0.21 + c;
      const wave = Math.sin(a1) * 0.055 + Math.cos(a2) * 0.028;
      const slope = Math.cos(a1) * freq * 0.55 - Math.sin(a2) * freq * 0.35;
      const foldBoost = 1 / (1 + slope * slope * 0.22);
      const yBase = h * (yShare + wave);
      const shimmer = 0.52 + 0.48 * Math.sin(u * 36 + t * 0.85 + c * 2.1);
      const edgeFade = Math.sin(clamp(u, 0, 1) * Math.PI) ** 0.45;
      const colGain = foldBoost * shimmer * edgeFade;
      if (colGain * 1.55 * str < 0.04) continue;
      for (let s = 0; s < steps; s++) {
        const y = yBase - AURORA_Y[s];
        if (y < -q) break;
        if (y > h + q) continue;
        const light = Math.min(1, AURORA_ENV[s] * colGain);
        if (light < 0.04) continue;
        stip(x, y, q * 0.44 * Math.sqrt(light), 0.25 + 0.75 * light);
      }
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- caustics: domain-warped fluid wave interference light web ----------------
function drawCaustics(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 8.4, 1.6, 38000);
  const hex = o.pattern !== 'matrix';
  const rise = hex ? p * 0.866 : p;
  const rmax = p * 0.52;
  const cx = w / 2;
  const cy = h / 2;
  const ph1 = t * 0.28;
  const ph2 = -t * 0.21;
  const ph3 = t * 0.16;
  for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
    for (let x = hex && j & 1 ? p : p / 2; x < w + p; x += p) {
      const u0 = ((x - cx) / base) * 3.1;
      const v0 = ((y - cy) / base) * 3.1;
      const u = u0 + 0.34 * Math.sin(v0 * 1.7 + ph1) + 0.16 * Math.cos(u0 * 2.3 + ph2);
      const v = v0 + 0.34 * Math.cos(u0 * 1.6 + ph2) + 0.16 * Math.sin(v0 * 2.4 + ph3);
      const w1 = Math.sin(u * 2.5 + v * 1.2 + ph1);
      const w2 = Math.sin(-u * 1.85 + v * 2.35 + ph2);
      const w3 = Math.cos((u + v) * 2.05 + ph3);
      const mag = Math.abs(w1 + w2 + 0.65 * w3) / 2.65;
      const web = Math.exp(-(mag * mag) * 16);
      const glow = Math.max(web, 0.22 * (1 - smoothstep(0, 0.7, mag)));
      if (glow < 0.04) continue;
      stip(x, y, rmax * Math.sqrt(glow), 0.22 + 0.78 * web);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- eclipse: total solar corona with radial streamers & prominence ----------
function drawEclipse(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 7.6, 1.5, 26000);
  const cx = w * 0.5;
  const cy = h * 0.49;
  const R = base * 0.155;
  const far = Math.hypot(Math.max(cx, w - cx), Math.max(cy, h - cy));
  const tilt = -0.34 + Math.sin(t * 0.08) * 0.04;

  // Inner chromosphere & diamond-ring beads along the lunar limb
  const rimCount = Math.max(48, Math.round((TAU * R) / (p * 0.7)));
  for (let i = 0; i < rimCount; i++) {
    const a = (i / rimCount) * TAU;
    const bead = 0.65 + 0.35 * Math.sin(a * 13 + t * 0.5);
    const diamond = Math.exp(-(((wrapAngle(a + 0.72) - Math.PI) * 5) ** 2)) * 0.35;
    stip(cx + Math.cos(a) * R, cy + Math.sin(a) * R, p * (0.28 + 0.22 * bead + diamond), 0.78 + 0.22 * bead);
  }

  // Sweeping prominence loop on the limb
  const promA = -0.64;
  for (let k = -12; k <= 12; k++) {
    const u = k / 12;
    const arch = Math.cos(u * Math.PI * 0.5);
    const rr = R * (1.01 + 0.16 * arch + 0.015 * Math.sin(u * 6 + t * 1.2));
    const aa = promA + u * 0.17;
    stip(cx + Math.cos(aa) * rr, cy + Math.sin(aa) * rr, p * (0.2 + 0.16 * arch), 0.55 + 0.4 * arch);
  }

  // Radial coronal helmet streamers & polar plumes
  const dr = p * 0.88;
  const pad = p * 0.5;
  for (let ri = 0, r = R + p * 0.7; r < far; ri++, r += dr) {
    const m = Math.max(24, Math.floor((TAU * r) / p));
    const off = (ri & 1) * 0.5;
    const radialNorm = (r - R) / Math.max(base * 0.28, 1);
    const falloff = Math.exp(-radialNorm * 1.15);
    if (falloff < 0.03) break;
    const visCount = visibleAngleRanges(cx, cy, r, w, h, pad, _ringVis);
    for (let vi = 0; vi < visCount; vi += 2) {
      const a0v = _ringVis[vi];
      const a1v = _ringVis[vi + 1];
      const iStart = Math.max(0, Math.ceil((a0v / TAU) * m - off));
      const iEnd = Math.min(m - 1, a1v >= TAU ? m - 1 : Math.floor((a1v / TAU) * m - off));
      for (let i = iStart; i <= iEnd; i++) {
        const a = ((i + off) / m) * TAU;
        const eq = Math.abs(Math.cos(a - tilt)) ** 1.9;
        const plume = 0.32 + 0.68 * eq;
        const ray = 0.5 + 0.5 * Math.sin(a * 20 + Math.sin(a * 4) * 1.3 - radialNorm * 3.8 + t * 0.48);
        const ray2 = 0.5 + 0.5 * Math.cos(a * 33 - radialNorm * 2.2 - t * 0.32);
        const light = falloff * plume * (0.35 + 0.65 * (ray * 0.65 + ray2 * 0.35));
        if (light < 0.04) continue;
        stip(cx + Math.cos(a) * r, cy + Math.sin(a) * r, p * 0.46 * Math.sqrt(light), 0.25 + 0.75 * light);
      }
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- pendulum: coupled multi-phase pendulum wave braid -----------------------
function drawPendulum(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 7.6, 1.85);
  const rFloor = p < 2.2 ? 0.31 : 0;
  const count = clamp(Math.round(w / (p * 3.2)), 16, 84);
  const x0 = w * 0.1;
  const span = w * 0.8;
  const pivotY = h * 0.14;
  const len = h * 0.62;
  const amp = clamp(base * 0.18, 14, 140);
  const tau = t * 0.68 + 7.2;
  const cordSteps = clamp(Math.round(8 / _activeDensityScale), 5, 14);
  const echoes = clamp(Math.round(5 / _activeDensityScale), 3, 9);

  for (let k = 0; k < count; k++) {
    const f = k / (count - 1 || 1);
    const px = x0 + f * span;
    const freq = 1.0 + k * 0.052;
    const ang = tau * freq;
    const swing = Math.sin(ang);
    const depth = Math.cos(ang);
    const bx = px + swing * amp * 0.24;
    const by = pivotY + len * (0.52 + 0.34 * (1 - 0.12 * swing * swing)) + depth * amp * 0.32;

    // Suspension cord dots
    for (let s = 1; s < cordSteps; s++) {
      const q = s / cordSteps;
      stip(lerp(px, bx, q), lerp(pivotY, by, q), Math.max(rFloor, p * 0.17), 0.18 + 0.16 * q);
    }

    // Trailing harmonic echo dots
    for (let e = 1; e <= echoes; e++) {
      const ea = (tau - e * 0.14) * freq;
      const es = Math.sin(ea);
      const ed = Math.cos(ea);
      const ex = px + es * amp * 0.24;
      const ey = pivotY + len * (0.52 + 0.34 * (1 - 0.12 * es * es)) + ed * amp * 0.32;
      const ef = e / (echoes + 1);
      stip(ex, ey, Math.max(rFloor, p * (0.34 - ef * 0.24)), (1 - ef) * 0.42);
    }

    // Primary pendulum bob
    const dNorm = 0.5 + 0.5 * depth;
    stip(bx, by, p * (0.45 + 0.32 * dNorm), 0.5 + 0.5 * dNorm);

    // Phase bridge dot to next oscillator
    if (k + 1 < count) {
      const f2 = (k + 1) / (count - 1 || 1);
      const px2 = x0 + f2 * span;
      const ang2 = tau * (1.0 + (k + 1) * 0.052);
      const bx2 = px2 + Math.sin(ang2) * amp * 0.24;
      const by2 = pivotY + len * (0.52 + 0.34 * (1 - 0.12 * Math.sin(ang2) ** 2)) + Math.cos(ang2) * amp * 0.32;
      stip((bx + bx2) * 0.5, (by + by2) * 0.5, Math.max(rFloor, p * 0.22), 0.48);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- vortex: swirling dual-eddy vortex field along diagonal flow -------------
function vortexStatic(w, h, p, hex) {
  return cachedArt(`vortex:${w}:${h}:${p}:${hex}`, () => {
    const base = Math.min(w, h);
    const invBase = 1 / base;
    const rise = hex ? p * 0.866 : p;
    const e1x = w * 0.34;
    const e1y = h * 0.38;
    const e2x = w * 0.66;
    const e2y = h * 0.62;
    const cx = w * 0.5;
    const cy = h * 0.5;
    const core = 0.085;
    const cells = [];
    for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
      for (let x = hex && j & 1 ? p : p / 2; x < w + p; x += p) {
        const dx1 = (x - e1x) * invBase;
        const dy1 = (y - e1y) * invBase;
        const dx2 = (x - e2x) * invBase;
        const dy2 = (y - e2y) * invBase;
        const r1 = Math.sqrt(dx1 * dx1 + dy1 * dy1);
        const r2 = Math.sqrt(dx2 * dx2 + dy2 * dy2);
        const eye = Math.min(smoothstep(0.025, 0.12, r1), smoothstep(0.025, 0.12, r2));
        if (eye <= 0) continue;
        const a1 = Math.atan2(dy1, dx1);
        const a2 = Math.atan2(dy2, dx2);
        // Angular coefficient 0.1875 * 16 = 3.0 (exact integer!) keeps cos(psi*16)
        // C-infinity continuous across both atan2(dy, dx) branch cuts (y = e1y, e2y).
        const psi =
          0.58 * Math.log(r1 + core) -
          0.58 * Math.log(r2 + core) +
          0.1875 * (a1 - a2) +
          0.78 * (((x - cx) * 0.55 - (y - cy) * 0.83) * invBase);
        const energy = clamp(0.28 / (r1 + 0.18) + 0.28 / (r2 + 0.18), 0.15, 1.25);
        const wgt = energy * eye;
        if (wgt < 0.04) continue;
        cells.push(x, y, psi * 16, wgt);
      }
    }
    return Float32Array.from(cells);
  });
}

function drawVortex(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const p = pitchOf(w, h, 8.2, 1.6, 38000);
  const cells = vortexStatic(w, h, p, o.pattern !== 'matrix');
  const rmax = p * 0.52;
  const ph = t * 0.52;
  for (let i = 0; i < cells.length; i += 4) {
    const stream = (0.5 + 0.5 * Math.cos(cells[i + 2] - ph)) ** 2.2;
    const light = Math.min(1, stream * cells[i + 3]);
    if (light < 0.04) continue;
    stip(cells[i], cells[i + 1], rmax * Math.sqrt(light), 0.26 + 0.74 * light);
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- flock: banking murmuration ribbons across calm sky ----------------------
const FLOCK_RIBBONS = [
  [0.28, 0.42, 0.36, 0.14, 0.0, 1.0],
  [0.52, 0.56, 0.32, 0.17, 2.1, 0.85],
  [0.72, 0.34, 0.28, 0.12, 4.2, 0.72],
];

function drawFlock(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 5.4, 1.3);
  const perRibbon = clamp(Math.round((sizeOf(w, h) * 320) / (_activeDensityScale * _activeDensityScale)), 40, 1400);
  const rnd = seeded(2049);
  for (let r = 0; r < FLOCK_RIBBONS.length; r++) {
    const [yc, ampX, ampY, spread, ph, weight] = FLOCK_RIBBONS[r];
    for (let i = 0; i < perRibbon; i++) {
      const s0 = i / perRibbon;
      const offN = (rnd() - 0.5) * 2;
      const offB = (rnd() - 0.5) * 2;
      const jitter = rnd();
      const s = frac(s0 + t * (0.028 + 0.008 * r));
      const ang = s * TAU + ph;
      const bank = Math.sin(ang * 2 + t * 0.26 + r);
      const cx = w * (0.1 + 0.8 * s) + Math.sin(ang * 1.5 + t * 0.15) * w * ampX * 0.18;
      const cy = h * yc + Math.sin(ang + t * 0.18) * h * ampY + Math.cos(ang * 2.3) * h * 0.06;
      const width = base * spread * (0.28 + 0.72 * Math.abs(bank));
      const thick = base * spread * 0.28;
      const x = cx + offN * width * Math.cos(bank * 0.8) - offB * thick * Math.sin(bank * 0.8);
      const y = cy + offN * width * 0.38 * Math.sin(bank * 0.8) + offB * thick * Math.cos(bank * 0.8);
      const env = Math.sin(s * Math.PI) ** 0.5;
      const fade = smoothstep(0, 0.22, env);
      if (fade <= 0.01) continue;
      const edgeDensity = 1 / (0.42 + 0.58 * Math.abs(bank));
      const d = clamp((0.35 + 0.65 * jitter) * env * weight * edgeDensity * 0.75, 0, 1) * fade;
      stip(x, y, p * (0.28 + 0.44 * Math.sqrt(d)) * fade, (0.24 + 0.74 * d) * fade);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- quasicrystal: five-fold Penrose wave interference lattice ---------------
const QC_DIRS = Array.from({ length: 5 }, (_, k) => {
  const a = (k * TAU) / 5 + 0.18;
  return [Math.cos(a), Math.sin(a), Math.cos(k * 1.7 + 0.4)];
});

function drawQuasicrystal(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 7.8, 1.5, 38000);
  const hex = o.pattern !== 'matrix';
  const rise = hex ? p * 0.866 : p;
  const rmax = p * 0.5;
  const cx = w / 2;
  const cy = h / 2;
  const k0 = TAU / Math.max(4.4 * p, base * 0.048);
  const invAp = 1 / (Math.sqrt(w * w + h * h) * 0.52);
  const [ux0, uy0, r0] = QC_DIRS[0];
  const [ux1, uy1, r1] = QC_DIRS[1];
  const [ux2, uy2, r2] = QC_DIRS[2];
  const [ux3, uy3, r3] = QC_DIRS[3];
  const [ux4, uy4, r4] = QC_DIRS[4];
  const ph0 = t * 0.15 * r0;
  const ph1 = t * 0.15 * r1;
  const ph2 = t * 0.15 * r2;
  const ph3 = t * 0.15 * r3;
  const ph4 = t * 0.15 * r4;
  for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
    const dy = y - cy;
    const dy2 = dy * dy;
    const y0 = dy * uy0;
    const y1 = dy * uy1;
    const y2 = dy * uy2;
    const y3 = dy * uy3;
    const y4 = dy * uy4;
    for (let x = hex && j & 1 ? p : p / 2; x < w + p; x += p) {
      const dx = x - cx;
      const sum =
        Math.cos(k0 * (dx * ux0 + y0) + ph0) +
        Math.cos(k0 * (dx * ux1 + y1) + ph1) +
        Math.cos(k0 * (dx * ux2 + y2) + ph2) +
        Math.cos(k0 * (dx * ux3 + y3) + ph3) +
        Math.cos(k0 * (dx * ux4 + y4) + ph4);
      let v = smoothstep(0.18, 0.82, Math.abs(sum) * 0.2);
      if (v < 0.03) continue;
      v *= 1 - 0.55 * smoothstep(0.68, 1.04, Math.sqrt(dx * dx + dy2) * invAp);
      if (v < 0.03) continue;
      stip(x, y, rmax * Math.sqrt(v), 0.26 + 0.74 * v);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- rings: inclined planetary orbital rings with Cassini gaps ---------------
function drawRings(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 6.8, 1.45);
  const cx = w * 0.5;
  const cy = h * 0.51;
  const R = base * 0.135;
  const R2 = R * R;
  const backR2 = R * 0.98 * (R * 0.98);
  const tilt = 0.34;
  const rot = -0.34;
  const cr = Math.cos(rot);
  const sr = Math.sin(rot);

  // Subtle crescent-lit planetary globe at the center
  const globeStep = p * 0.95;
  const nG = Math.ceil(R / globeStep);
  for (let iy = -nG; iy <= nG; iy++) {
    for (let ix = -nG; ix <= nG; ix++) {
      const x = ix * globeStep;
      const y = iy * globeStep;
      const rr2 = x * x + y * y;
      if (rr2 > R2) continue;
      const rr = Math.sqrt(rr2);
      const nx = x / R;
      const ny = y / R;
      const nz = Math.sqrt(Math.max(0, 1 - nx * nx - ny * ny));
      const lit = clamp(nx * -0.52 + ny * -0.58 + nz * 0.62, 0, 1);
      const rim = Math.exp(-(((rr / R - 0.96) / 0.09) ** 2)) * 0.45;
      const val = clamp(0.08 + 0.72 * lit + rim, 0, 1);
      if (val < 0.14) continue;
      stip(cx + x, cy + y, p * 0.36 * Math.sqrt(val), 0.22 + 0.68 * val);
    }
  }

  // Concentric orbital rings with Cassini (2.06..2.22) and Encke (2.60..2.65) gaps
  const rMin = R * 1.38;
  const rMax = R * 2.92;
  const dr = p * 0.85;
  for (let ri = 0, r = rMin; r <= rMax; ri++, r += dr) {
    const u = r / R;
    if ((u > 2.06 && u < 2.22) || (u > 2.60 && u < 2.65)) continue;
    const band =
      (u < 1.62 ? 0.52 : u < 2.06 ? 0.95 : u < 2.60 ? 0.82 : 0.65) *
      (0.75 + 0.25 * Math.sin(u * 26));
    const speed = (t * 0.24) / (u ** 1.45);
    const m = Math.max(36, Math.round((TAU * r) / (p * 0.95)));
    const off = (ri & 1) * 0.5;
    for (let i = 0; i < m; i++) {
      const a = ((i + off) / m) * TAU + speed;
      const sa = Math.sin(a);
      const px0 = Math.cos(a) * r;
      const py0 = sa * r * tilt;
      const sx = px0 * cr - py0 * sr;
      const sy = px0 * sr + py0 * cr;
      // Hide back-half behind planetary sphere
      if (sa < 0 && sx * sx + sy * sy < backR2) continue;
      const spoke = 0.78 + 0.22 * Math.sin(a * 5 + u * 4 - t * 0.3);
      const front = 0.68 + 0.32 * sa;
      const light = clamp(band * spoke * front, 0, 1);
      stip(cx + sx, cy + sy, p * 0.38 * Math.sqrt(light), 0.26 + 0.74 * light);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- turing: multi-scale reaction-diffusion stripe labyrinth ridges ----------
function drawTuring(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 7.6, 1.5, 38000);
  const hex = o.pattern !== 'matrix';
  const rise = hex ? p * 0.866 : p;
  const rmax = p * 0.5;
  const cx = w / 2;
  const cy = h / 2;
  const freq = clamp(base / 48, 8, 22);
  const ph = t * 0.14;
  for (let j = 0, y = p / 2; y < h + p; j++, y += rise) {
    for (let x = hex && j & 1 ? p : p / 2; x < w + p; x += p) {
      const u = (x - cx) / base;
      const v = (y - cy) / base;
      const w1 = Math.sin(u * 4.3 + v * 2.9 + ph) + 0.5 * Math.cos(v * 6.1 - u * 3.1 - ph * 0.8);
      const w2 = Math.cos(u * 3.5 - v * 4.7 - ph * 0.9) + 0.5 * Math.sin(u * 5.7 + v * 4.2 + ph);
      const uu = u + 0.16 * w1;
      const vv = v + 0.16 * w2;
      const f =
        Math.sin(uu * freq) * Math.cos(vv * freq * 0.94) +
        0.58 * Math.sin((uu * 0.72 - vv * 0.69) * freq * 1.18 + 0.7);
      const ridge = Math.exp(-((f / 0.28) ** 2));
      if (ridge < 0.04) continue;
      stip(x, y, rmax * Math.sqrt(ridge), 0.24 + 0.76 * ridge);
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---- rain: quiet tilted rain streaks meeting widening concentric ripples -----
function drawRain(ctx, w, h, t, o, calm, a0, gain) {
  stipBegin(w, h, calm);
  const base = Math.min(w, h);
  const p = pitchOf(w, h, 6.2, 1.85);
  const rMin = p < 2.4 ? 0.31 : 0;
  const yh = h * 0.67;
  const slant = -0.18;
  const drops = clamp(Math.round((sizeOf(w, h) * 145) / _activeDensityScale), 20, 380);
  const rnd = seeded(9187);

  // Tilted rain streaks falling toward the water plane
  const steps = clamp(Math.round(5 / Math.pow(_activeDensityScale, 0.5)), 4, 7);
  for (let i = 0; i < drops; i++) {
    const sx = rnd() * (w + h * 0.22);
    const sy0 = rnd();
    const speed = 0.42 + rnd() * 0.36;
    const depth = 0.4 + 0.6 * rnd();
    const targetY = yh + (h - yh) * rnd() * 0.88;
    const prog = frac(sy0 + t * speed);
    const tipY = prog * targetY;
    const tipX = sx + tipY * slant;
    const len = base * (0.045 + 0.04 * depth);
    for (let s = 0; s < steps; s++) {
      const f = s / steps;
      const y = tipY - f * len;
      if (y < 0 || y > targetY) continue;
      const x = tipX - f * len * slant;
      stip(x, y, Math.max(rMin, p * (0.34 - 0.18 * f) * depth), (1 - f) * 0.78 * depth);
    }
  }

  // Widening concentric ripples on the perspective water plane below
  const ripples = clamp(Math.round((sizeOf(w, h) * 20) / _activeDensityScale), 5, 48);
  for (let i = 0; i < ripples; i++) {
    const rx = w * (0.08 + 0.84 * rnd());
    const dNorm = 0.08 + 0.86 * rnd();
    const ry = yh + (h - yh) * (dNorm * dNorm * 0.85 + 0.15 * dNorm);
    const life = frac(rnd() + t * (0.28 + 0.12 * rnd()));
    const fade = (1 - life) * Math.sin(Math.min(1, life * 4) * Math.PI * 0.5);
    if (fade < 0.04) continue;
    const persp = 0.45 + 0.55 * ((ry - yh) / Math.max(h - yh, 1));
    const maxR = base * 0.085 * persp;
    for (let ring = 0; ring < 2; ring++) {
      const rl = life - ring * 0.18;
      if (rl <= 0) continue;
      const radX = rl * maxR;
      const radY = radX * (0.22 + 0.14 * persp);
      const n = Math.max(12, Math.round((TAU * radX) / (p * 1.15)));
      const ringAlpha = fade * (ring === 0 ? 0.85 : 0.45);
      for (let k = 0; k < n; k++) {
        const a = (k / n) * TAU;
        stip(rx + Math.cos(a) * radX, ry + Math.sin(a) * radY, Math.max(rMin, p * 0.24 * persp), ringAlpha);
      }
    }
  }
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

// ---------------------------------------------------------------------------
// Image -> dot grid (`dotGridFromPixels`, `convertImageToDotGrid`)
//
// Turns any picture into a compact grid of dot levels, one hex digit a cell,
// that `drawCustomImage` draws in ink alone. The converter is pure typed-array
// code, so the browser and scripts/dot-art-gen.mjs run the same function.
//
// A grid is { cols, rows, data, look, contrast, invert?, cutout? }:
//   data     cols * rows hex digits, row by row. Each is the cell's lightness
//            on a gamma 2 scale (0 black, f white), from linear Rec. 709
//            luminance. A light ink draws a dot of that radius and a dark ink
//            a dot of what is left of it, so equal steps are equal steps of
//            dot size and a picture stays a positive on any ground.
//   look     'halftone' (hexagonal lattice, dot size carries tone), 'stipple'
//            (square lattice, Atkinson dither, every dot one size) or 'grid'
//            (square lattice, five dot sizes). A grid without one is 'grid'.
//   invert   draws the negative.
//   cutout   the picture had a transparent ground: `data` is its ink coverage,
//            drawn as it is on any ground.
//   contrast the 0..100 setting it was made with, kept for the controls.
// ---------------------------------------------------------------------------

export const DOT_LOOKS = Object.freeze(['halftone', 'stipple', 'grid']);
// Columns for each density, before the look's lattice and the limits fit them.
export const DOT_DENSITIES = Object.freeze({ airy: 52, balanced: 88, fine: 132, ultra: 180, micro: 224 });
// The same limits are checked in apply.js and in ass_webui_common.cc.
export const DOT_GRID_LIMITS = Object.freeze({ minCols: 16, maxCols: 240, minRows: 10, maxRows: 160 });
// What a full-window backdrop is sampled at.
export const DOT_BACKDROP_ASPECT = 1.6;
const HEX_RISE = Math.sqrt(3) / 2; // a hexagonal lattice's row pitch, in column pitches
const TAPS_MAX = 6; // samples a cell side

// The 8 x 8 Bayer matrix, 0..63: bit-reversed interleave of x ^ y and y.
const BAYER8 = new Uint8Array(64);
for (let y = 0; y < 8; y++) {
  for (let x = 0; x < 8; x++) {
    let value = 0;
    for (let bit = 0; bit < 3; bit++) {
      value |= ((((x ^ y) >> bit) & 1) << (5 - 2 * bit)) | (((y >> bit) & 1) << (4 - 2 * bit));
    }
    BAYER8[y * 8 + x] = value;
  }
}

const SRGB_LINEAR = new Float32Array(256);
for (let i = 0; i < 256; i++) {
  const c = i / 255;
  SRGB_LINEAR[i] = c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
}

// A stored or received grid, or null. Unknown keys are dropped.
export function sanitizeDotGrid(g) {
  if (!g || typeof g !== 'object') return null;
  const { minCols, maxCols, minRows, maxRows } = DOT_GRID_LIMITS;
  const { cols, rows, data } = g;
  if (!Number.isInteger(cols) || !Number.isInteger(rows) || typeof data !== 'string') return null;
  if (cols < minCols || cols > maxCols || rows < minRows || rows > maxRows) return null;
  if (data.length !== cols * rows || !/^[0-9a-f]+$/i.test(data)) return null;
  const out = {
    cols,
    rows,
    data: data.toLowerCase(),
    look: DOT_LOOKS.includes(g.look) ? g.look : 'grid',
    contrast: Number.isInteger(g.contrast) && g.contrast >= 0 && g.contrast <= 100 ? g.contrast : 50,
  };
  if (g.invert === true) out.invert = true;
  if (g.cutout === true) out.cutout = true;
  return out;
}

// The grid's size for a picture of `sw` x `sh`, and the part of the picture it
// samples: { cols, rows, rise, x0, y0, step } in source pixels. Options:
//   look, density ('airy' | 'balanced' | 'fine') or cols, aspect (the grid's
//   width / height; the picture's own when absent), fit ('cover' fills the
//   grid and crops the picture, 'contain' keeps all of it).
// Cells are square in the picture, so nothing is ever stretched.
export function dotGridGeometry(sw, sh, options = {}) {
  const { minCols, maxCols, minRows, maxRows } = DOT_GRID_LIMITS;
  const rise = options.look === 'halftone' ? HEX_RISE : 1;
  const aspect = options.aspect > 0 ? options.aspect : sw / sh;
  const want = Number.isFinite(options.cols) ? options.cols : DOT_DENSITIES[options.density] || DOT_DENSITIES.balanced;
  let cols = clamp(Math.round(want), minCols, maxCols);
  let rows = Math.round(cols / aspect / rise);
  if (rows > maxRows) {
    rows = maxRows;
    cols = clamp(Math.round(rows * rise * aspect), minCols, maxCols);
  }
  rows = Math.max(rows, minRows);
  const gw = cols;
  const gh = rows * rise;
  const step = options.fit === 'contain' ? Math.max(sw / gw, sh / gh) : Math.min(sw / gw, sh / gh);
  return { cols, rows, rise, x0: (sw - gw * step) / 2, y0: (sh - gh * step) / 2, step };
}

// The value a share `q` of the cells lie under, from a 64-step histogram.
function toneQuantile(v, n, q) {
  const hist = new Uint32Array(64);
  for (let i = 0; i < n; i++) hist[Math.min(63, (v[i] * 64) | 0)]++;
  let seen = 0;
  for (let b = 0; b < 64; b++) {
    seen += hist[b];
    if (seen >= q * n) return (b + 0.5) / 64;
  }
  return 1;
}

// Converts RGBA pixels (a Uint8Array or Uint8ClampedArray of sw * sh * 4) to a
// grid. Options: those of dotGridGeometry, and contrast (0..100, 50 neutral),
// invert, cutout (true or false; found from the picture's alpha when absent),
// sharpen (0..1, local contrast).
export function dotGridFromPixels(rgba, sw, sh, options = {}) {
  if (!(sw > 0) || !(sh > 0) || !rgba || rgba.length < sw * sh * 4) {
    throw new Error('No pixels to convert');
  }
  const look = DOT_LOOKS.includes(options.look) ? options.look : 'halftone';
  const contrast = clamp(Math.round(options.contrast ?? 50), 0, 100);
  const { cols, rows, rise, x0, y0, step } = dotGridGeometry(sw, sh, { ...options, look });
  const hex = look === 'halftone';
  const n = cols * rows;
  const taps = clamp(Math.ceil(step), 1, TAPS_MAX);
  const lum = new Float32Array(n); // linear luminance of what is opaque
  const cover = new Float32Array(n); // alpha

  // 1. Each cell is the mean of the pixels under it, in linear light.
  let clear = 0;
  for (let r = 0; r < rows; r++) {
    const top = y0 + r * rise * step;
    const left0 = x0 + (hex && r & 1 ? 0.5 * step : 0);
    for (let c = 0; c < cols; c++) {
      const left = left0 + c * step;
      let sumY = 0;
      let sumA = 0;
      for (let j = 0; j < taps; j++) {
        const y = Math.floor(top + ((j + 0.5) / taps) * step);
        if (y < 0 || y >= sh) continue;
        for (let i = 0; i < taps; i++) {
          const x = Math.floor(left + ((i + 0.5) / taps) * step);
          if (x < 0 || x >= sw) continue;
          const p = (y * sw + x) * 4;
          const a = rgba[p + 3] / 255;
          sumY += a * (0.2126 * SRGB_LINEAR[rgba[p]] + 0.7152 * SRGB_LINEAR[rgba[p + 1]] + 0.0722 * SRGB_LINEAR[rgba[p + 2]]);
          sumA += a;
        }
      }
      const k = r * cols + c;
      cover[k] = sumA / (taps * taps);
      lum[k] = sumA > 0 ? sumY / sumA : 1;
      if (cover[k] < 0.5) clear++;
    }
  }

  // 2. Tone on a gamma 2 scale. A picture with a transparent ground is a
  // cutout: its tone is how much ink a cell takes, and the ground takes none.
  const cutout = typeof options.cutout === 'boolean' ? options.cutout : clear > n * 0.03;
  const v = new Float32Array(n);
  if (cutout) {
    let lo = 1;
    let hi = 0;
    let mean = 0;
    let solid = 0;
    for (let k = 0; k < n; k++) {
      if (cover[k] < 0.5) continue;
      const l = Math.sqrt(lum[k]);
      lo = Math.min(lo, l);
      hi = Math.max(hi, l);
      mean += l;
      solid++;
    }
    const span = hi - lo;
    // A flat figure is solid; a shaded one keeps its shading, darker or
    // lighter whichever leaves more of it inked.
    const darkFigure = solid > 0 && mean / solid - lo < span / 2;
    for (let k = 0; k < n; k++) {
      let ink = 1;
      if (span > 0.12) {
        const d = (Math.sqrt(lum[k]) - lo) / span;
        ink = 0.3 + 0.7 * clamp(darkFigure ? 1 - d : d, 0, 1);
      }
      v[k] = Math.sqrt(cover[k] * ink);
    }
  } else {
    // On white paper, as a transparent picture is shown anywhere else.
    for (let k = 0; k < n; k++) v[k] = Math.sqrt(lum[k] * cover[k] + 1 - cover[k]);
    // Auto-levels: the darkest and lightest 1.5% clip, and the rest fills the
    // range. A flat picture is stretched threefold at most, so its noise is not.
    const lo = toneQuantile(v, n, 0.015);
    const hi = toneQuantile(v, n, 0.985);
    if (hi - lo > 0.06) {
      const span = Math.max(hi - lo, 1 / 3);
      const from = clamp((lo + hi - span) / 2, 0, 1 - span);
      for (let k = 0; k < n; k++) v[k] = clamp((v[k] - from) / span, 0, 1);
    }
  }

  // 3. Local contrast: each cell moves away from the mean of its neighbours,
  // which keeps edges sharp at a few dozen cells across.
  const sharpen = clamp(options.sharpen ?? 0.6, 0, 1);
  if (sharpen > 0) {
    const src = Float32Array.from(v);
    for (let r = 0; r < rows; r++) {
      for (let c = 0; c < cols; c++) {
        let sum = 0;
        let count = 0;
        for (let j = Math.max(0, r - 1); j <= Math.min(rows - 1, r + 1); j++) {
          for (let i = Math.max(0, c - 1); i <= Math.min(cols - 1, c + 1); i++) {
            sum += src[j * cols + i];
            count++;
          }
        }
        const k = r * cols + c;
        v[k] = clamp(src[k] + sharpen * (src[k] - sum / count), 0, 1);
      }
    }
  }

  // 4. Contrast: a curve through 0, 1/2 and 1, a little steep at neutral.
  const steep = 1.2 * 2 ** ((contrast - 50) / 28);
  for (let k = 0; k < n; k++) {
    const a = v[k] ** steep;
    const b = (1 - v[k]) ** steep;
    v[k] = a + b > 0 ? a / (a + b) : 0.5;
  }

  // 5. The look's own levels.
  const HEX = '0123456789abcdef';
  let data = '';
  if (look === 'stipple') {
    // Atkinson error-diffusion stipple: uniform micro-dots whose local spatial
    // density reproduces photographic shading cleanly with zero grid weave.
    const err = Float32Array.from(v);
    for (let r = 0; r < rows; r++) {
      const rowOff = r * cols;
      for (let c = 0; c < cols; c++) {
        const idx = rowOff + c;
        const oldVal = err[idx];
        const nextVal = oldVal >= 0.5 ? 1 : 0;
        data += nextVal ? 'f' : '0';
        const q = (oldVal - nextVal) * 0.125; // 1/8 diffused to 6 neighbors (Atkinson 6/8)
        if (c + 1 < cols) err[idx + 1] += q;
        if (c + 2 < cols) err[idx + 2] += q;
        if (r + 1 < rows) {
          const r1 = (r + 1) * cols;
          if (c > 0) err[r1 + c - 1] += q;
          err[r1 + c] += q;
          if (c + 1 < cols) err[r1 + c + 1] += q;
        }
        if (r + 2 < rows) err[(r + 2) * cols + c] += q;
      }
    }
  } else {
    const levels = look === 'grid' ? 4 : 15;
    for (let k = 0; k < n; k++) data += HEX[Math.round((Math.round(v[k] * levels) / levels) * 15)];
  }

  const grid = { cols, rows, data, look, contrast };
  if (options.invert === true) grid.invert = true;
  if (cutout) grid.cutout = true;
  return grid;
}

// Decodes an image file (PNG, JPEG, WebP, GIF, SVG) to something a canvas can
// draw. An SVG, and anything createImageBitmap refuses, goes through a data:
// URL, which the pages' img-src allows (blob: is not allowed).
export async function decodeImage(blob) {
  const svg = /svg/i.test(blob.type || '') || /\.svg$/i.test(blob.name || '');
  if (!svg && typeof createImageBitmap === 'function') {
    try {
      return await createImageBitmap(blob);
    } catch {
      // Falls through to the image element.
    }
  }
  const url = await new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(reader.result);
    reader.onerror = () => reject(reader.error || new Error('The file could not be read'));
    reader.readAsDataURL(blob);
  });
  const img = new Image();
  img.decoding = 'async';
  img.src = url;
  await img.decode();
  return img;
}

// The drawn size of a decoded image; an SVG without one is taken as square.
export function imageSize(image) {
  const w = image.naturalWidth || image.videoWidth || image.width || 0;
  const h = image.naturalHeight || image.videoHeight || image.height || 0;
  return w > 0 && h > 0 ? [w, h] : [1024, 1024];
}

let workCanvas = null;

// Converts anything a canvas can draw. Only the part the grid samples is
// drawn, at four pixels a cell, so a large picture costs one small drawImage.
export function dotGridFromDrawable(image, options = {}) {
  const [sw, sh] = imageSize(image);
  const look = DOT_LOOKS.includes(options.look) ? options.look : 'halftone';
  const g = dotGridGeometry(sw, sh, { ...options, look });
  const W = g.cols * 4;
  const H = Math.round(g.rows * g.rise * 4);
  if (!workCanvas) workCanvas = document.createElement('canvas');
  workCanvas.width = W;
  workCanvas.height = H;
  const ctx = workCanvas.getContext('2d', { willReadFrequently: true });
  ctx.imageSmoothingEnabled = true;
  ctx.imageSmoothingQuality = 'high';
  // The grid's window on the picture, mapped onto the whole work canvas. With
  // 'contain' the window is larger than the picture and its margin stays clear.
  const scale = 4 / g.step;
  ctx.drawImage(image, 0, 0, sw, sh, -g.x0 * scale, -g.y0 * scale, sw * scale, sh * scale);
  const pixels = ctx.getImageData(0, 0, W, H).data;
  return dotGridFromPixels(pixels, W, H, { ...options, look, cols: g.cols, aspect: g.cols / (g.rows * g.rise), fit: 'cover' });
}

// Converts an image to a dot grid. `source` is a File or Blob, anything a
// canvas can draw, or { data, width, height } of RGBA pixels.
export async function convertImageToDotGrid(source, options = {}) {
  if (source && source.data && source.width > 0 && source.height > 0) {
    return dotGridFromPixels(source.data, source.width, source.height, options);
  }
  if (typeof Blob !== 'undefined' && source instanceof Blob) {
    const image = await decodeImage(source);
    try {
      return dotGridFromDrawable(image, options);
    } finally {
      if (typeof image.close === 'function') image.close();
    }
  }
  return dotGridFromDrawable(source, options);
}

// A grey landscape, as RGBA pixels: a sun over three ridges and their haze.
// The standalone previews and the generator's self-test convert it.
export function demoScenePixels(w, h) {
  const data = new Uint8ClampedArray(w * h * 4);
  const ridge = (u, k) =>
    0.56 + 0.13 * k + 0.07 * Math.sin(u * (5.2 + 2.3 * k) + k * 1.9) + 0.035 * Math.sin(u * (13 + 5 * k) + k * 4.1);
  for (let y = 0; y < h; y++) {
    const fy = y / h;
    for (let x = 0; x < w; x++) {
      const fx = x / w;
      const d = Math.hypot((fx - 0.68) * (w / h), fy - 0.3);
      let tone = 0.3 + 0.5 * fy + 0.5 * Math.exp(-d * d * 9);
      if (d < 0.105) tone = 1;
      for (let k = 0; k < 3; k++) {
        const top = ridge(fx, k);
        if (fy > top) tone = 0.5 - 0.19 * k + 0.22 * Math.min(1, (fy - top) * 5);
      }
      const p = (y * w + x) * 4;
      const value = Math.round(clamp(tone, 0, 1) * 255);
      data[p] = data[p + 1] = data[p + 2] = value;
      data[p + 3] = 255;
    }
  }
  return data;
}

// ---- custom-image: a converted picture, one still frame -----------------------
// Calls dot(x, y, r) for every dot of a grid laid over w x h: the grid covers
// the area without stretching, and what falls outside is skipped. `light` says
// the ink is the lighter of the two colors. The generator's SVG preview and
// the canvas use the same dots.
export function eachGridDot(grid, w, h, light, dot) {
  const { cols, rows, data } = grid;
  const hex = grid.look === 'halftone';
  const rise = hex ? HEX_RISE : 1;
  const p = Math.max(w / (cols - (hex ? 0.5 : 0)), h / (rows * rise));
  const ox = (w - (cols + (hex ? 0.5 : 0)) * p) / 2;
  const oy = (h - rows * rise * p) / 2;
  const rmax = p * (hex ? 0.485 : grid.look === 'stipple' ? 0.36 : 0.45);
  // Whether a light cell is a large dot: always for a cutout, whose cells are
  // ink; otherwise when the ink is the light color. `invert` turns it over.
  const lightIsInk = (grid.cutout === true || light) !== (grid.invert === true);
  for (let r = 0; r < rows; r++) {
    const y = oy + (r + 0.5) * rise * p;
    if (y < -p || y > h + p) continue;
    const x0 = ox + (hex && r & 1 ? p : p / 2);
    const row = r * cols;
    for (let c = 0; c < cols; c++) {
      const x = x0 + c * p;
      if (x < -p || x > w + p) continue;
      const u = parseInt(data[row + c], 16) / 15;
      const f = lightIsInk ? u : 1 - u;
      if (f > 0.07) dot(x, y, rmax * f);
    }
  }
}

const stipSolid = (x, y, r) => stip(x, y, r, 1);

function drawCustomImage(ctx, w, h, t, o, calm, a0, gain, light) {
  const grid = sanitizeDotGrid(o && o.imageGrid);
  if (!grid) return;
  stipBegin(w, h, calm);
  eachGridDot(grid, w, h, light, stipSolid);
  stipFlush(ctx, a0, o.shape === 'square', gain);
}

const FIELDS = {
  topo: drawTopo,
  orbital: drawOrbital2d,
  waves: drawWaves,
  grid: drawGrid,
  constellation: drawConstellation,
  dunes: drawDunes,
  helix: drawHelix,
  moire: drawMoire,
  prism: drawPrism,
  radar: drawRadar,
  ripple: drawRipple,
  horizon: drawHorizon,
  lissajous: drawLissajous,
  spiral: drawSpiral,
  aurora: drawAurora,
  caustics: drawCaustics,
  eclipse: drawEclipse,
  pendulum: drawPendulum,
  vortex: drawVortex,
  flock: drawFlock,
  quasicrystal: drawQuasicrystal,
  rings: drawRings,
  turing: drawTuring,
  rain: drawRain,
  'custom-image': drawCustomImage,
};

function renderArtWithContext(ctx, w, h, style, opts, inkOverride) {
  if (!w || !h || style === 'none') return;
  const draw = FIELDS[style];
  if (style !== 'mark' && !draw) return;
  ctx.save();
  const ink = inkOverride || parseHex(opts.ink) || '#000000';
  ctx.fillStyle = ink;
  const a0 = clamp(opts.alpha ?? 1, 0, 1);
  ctx.globalAlpha = a0;
  if (draw) {
    // A light ink on a dark ground reads brighter than the same alpha of a dark
    // ink on a light one, so the layered styles draw it a little fainter.
    const n = parseInt(ink.slice(1), 16);
    const lum = (0.2126 * (n >> 16) + 0.7152 * ((n >> 8) & 255) + 0.0722 * (n & 255)) / 255;
    const d = clamp(opts.density ?? 12, 5, 28);
    _activeDensityScale = Math.pow(12 / d, 0.45);
    ctx.beginPath();
    draw(ctx, w, h, opts.t || 0, opts, opts.calm ? calmer(w, h) : ONE, a0, lum > 0.5 ? 0.88 : 1, lum > 0.5);
    ctx.fill();
    _activeDensityScale = 1;
  } else {
    drawDotArt(ctx, w / 2, h / 2, Math.min(w, h) * 0.48, {
      pattern: opts.pattern || 'honeycomb',
      shape: opts.shape || 'round',
      n: Math.min(82, Math.max(13, (opts.density ?? 12) * 3 - 2)),
      lights: [KEY_LIGHT],
      amb: 0.5,
    });
  }
  ctx.restore();
}

// Draws one frame of a style onto a canvas, sized for the screen it is on.
export function renderArt(canvas, style, opts = {}) {
  const maxDpr = opts.maxDpr ?? (opts.calm ? 2 : 3);
  const [ctx, w, h] = fitCanvas(canvas, maxDpr);
  if (!w || !h || style === 'none') return;
  const ink = parseHex(opts.ink) || readInkVar(canvas);
  renderArtWithContext(ctx, w, h, style, opts, ink);
}

export const renderMark = (canvas, opts = {}) => renderArt(canvas, 'mark', opts);
export const renderOrbital = (canvas, opts = {}) => renderArt(canvas, 'orbital', opts);

// Runs a style on a canvas and returns stop() with { setInk, update, redraw, destroy }.
// With motion 'still', reduced motion, 'none' or a converted picture, it draws
// one frame and runs no animation frame at all; it draws again only on a resize
// or a color change. In motion it draws at about 25 fps and pauses while the tab
// is hidden or the canvas is off screen; with `rest` it also eases to a stop
// that many seconds after the last pointer movement, and draws nothing until
// the next. 'mark' in motion is the hero: its light follows the pointer.
export function startLoop(canvas, style, opts = {}) {
  const reduce = matchMedia('(prefers-reduced-motion: reduce)');
  const dark = matchMedia('(prefers-color-scheme: dark)');
  let curOpts = { ...opts };
  let ink = parseHex(curOpts.ink) || readInkVar(canvas);
  let hero = null;
  let rest = null;
  let clock = 0; // seconds of motion drawn so far; it stands still at rest
  let lastTick = 0;
  const frameOpts = { ...curOpts, t: 0 };

  const resolveMaxDpr = () => curOpts.maxDpr ?? (curOpts.calm ? 2 : 3);
  const moving = () =>
    curOpts.motion === 'gentle' && !reduce.matches && style !== 'none' && style !== 'custom-image';
  const now = () => (moving() ? clock : 0);

  const surface = createSurface(canvas, resolveMaxDpr(), () => {
    if (!hero) at(now(), false);
  });

  const at = (t, forceFit = false) => {
    if (style === 'none') return;
    if (!surface.prepare(forceFit)) return;
    frameOpts.motion = curOpts.motion;
    frameOpts.pattern = curOpts.pattern;
    frameOpts.shape = curOpts.shape;
    frameOpts.density = curOpts.density;
    frameOpts.imageGrid = curOpts.imageGrid;
    frameOpts.alpha = curOpts.alpha;
    frameOpts.calm = curOpts.calm;
    frameOpts.t = t;
    renderArtWithContext(surface.ctx, surface.w, surface.h, style, frameOpts, ink);
    surface.hasDrawn = true;
  };

  const loop = ticker(canvas, FIELD_FRAME_MS, (stamp) => {
    const dt = lastTick ? Math.min((stamp - lastTick) / 1000, 0.1) : 0;
    lastTick = stamp;
    clock += dt * (rest ? rest.rate() : 1);
    at(clock, false);
    if (rest && rest.step(dt)) loop.stop();
  });
  const startField = () => {
    lastTick = 0;
    loop.start();
  };
  const run = () => {
    loop.stop();
    if (rest) {
      rest.destroy();
      rest = null;
    }
    if (hero) {
      hero.destroy();
      hero = null;
    }
    if (!moving()) {
      at(0, true);
    } else if (style === 'mark') {
      hero = mountDotArtHero(canvas, {
        pattern: curOpts.pattern,
        shape: curOpts.shape,
        density: curOpts.density,
        mode: 'idle',
        trackPointer: curOpts.trackPointer !== false,
        ink: curOpts.ink,
        maxDpr: resolveMaxDpr(),
        rest: curOpts.rest,
      });
    } else {
      at(now(), true);
      if (curOpts.rest > 0) rest = restGovernor(curOpts.rest, startField);
      startField();
    }
  };
  const onDark = () => {
    ink = parseHex(curOpts.ink) || readInkVar(canvas);
    if (!hero) at(now(), false);
  };

  reduce.addEventListener('change', run);
  dark.addEventListener('change', onDark);
  run();

  function stop() {
    loop.stop();
    if (rest) {
      rest.destroy();
      rest = null;
    }
    if (hero) {
      hero.destroy();
      hero = null;
    }
    surface.destroy();
    reduce.removeEventListener('change', run);
    dark.removeEventListener('change', onDark);
  }

  stop.setInk = (nextInk) => {
    const parsed = parseHex(nextInk);
    const nextStateInk = parsed || null;
    const nextResolved = parsed || readInkVar(canvas);
    const prevStateInk = curOpts.ink ? parseHex(curOpts.ink) || null : null;
    const prevInk = ink;
    if (prevStateInk === nextStateInk && prevInk === nextResolved) return;
    curOpts.ink = nextStateInk;
    ink = nextResolved;
    if (hero) {
      hero.setInk(nextStateInk);
    } else if (ink !== prevInk && style !== 'none') {
      // A converted picture's dots depend on which color is the lighter one,
      // so it is drawn again; every other style is only tinted.
      if (style !== 'custom-image' && surface.tint(ink)) return;
      at(now(), false);
    }
  };

  stop.update = (patch = {}) => {
    const wasMoving = moving();
    let motionChanged = false;
    let trackChanged = false;
    if (typeof patch.motion === 'string' && patch.motion !== curOpts.motion) {
      curOpts.motion = patch.motion;
      motionChanged = true;
    }
    if ('ink' in patch) curOpts.ink = parseHex(patch.ink) || null;
    ink = curOpts.ink || readInkVar(canvas);
    if (patch.pattern) curOpts.pattern = patch.pattern;
    if (patch.shape) curOpts.shape = patch.shape;
    if (typeof patch.density === 'number') curOpts.density = patch.density;
    if ('imageGrid' in patch) curOpts.imageGrid = patch.imageGrid;
    if ('alpha' in patch) curOpts.alpha = patch.alpha;
    if ('calm' in patch) curOpts.calm = patch.calm;
    if ('maxDpr' in patch) {
      curOpts.maxDpr = patch.maxDpr;
      surface.setMaxDpr(resolveMaxDpr());
    }
    if ('trackPointer' in patch && patch.trackPointer !== curOpts.trackPointer) {
      curOpts.trackPointer = patch.trackPointer;
      trackChanged = true;
    }
    if ((motionChanged && wasMoving !== moving()) || (trackChanged && hero)) {
      run();
      return;
    }
    if (hero) hero.update(patch);
    else if (style !== 'none') at(now(), false);
  };

  stop.redraw = () => {
    ink = parseHex(curOpts.ink) || readInkVar(canvas);
    if (hero) hero.redraw();
    else if (style !== 'none') at(now(), true);
  };

  stop.destroy = stop;

  return stop;
}

// Runs a style on a canvas and returns a controller: setStyle(style),
// setMotion('gentle' | 'still'), setInk(ink), update(opts) and destroy().
export function mount(canvas, initial = {}) {
  let opts = { style: 'mark', motion: 'gentle', ...initial };
  let stop = () => {};
  const isValidStyle = (s) => s === 'custom-image' || ART_STYLES.includes(s);
  const run = () => {
    stop();
    const { style, ...rest } = opts;
    stop = startLoop(canvas, isValidStyle(style) ? style : 'none', rest);
  };
  run();
  return {
    setStyle(style) {
      opts = { ...opts, style };
      run();
    },
    setMotion(motion) {
      opts = { ...opts, motion };
      run();
    },
    setInk(nextInk) {
      opts = { ...opts, ink: parseHex(nextInk) || null };
      if (typeof stop.setInk === 'function') stop.setInk(opts.ink);
    },
    update(patch) {
      opts = { ...opts, ...patch };
      run();
    },
    destroy() {
      stop();
      stop = () => {};
    },
  };
}

// The same functions for a classic script, which cannot import. Outside a
// browser (scripts/dot-art-gen.mjs) only the converter is used.
if (typeof window !== 'undefined') window.AssDotArt = Object.freeze({
  TAU,
  HEIGHT,
  CLEFT,
  IDLE_FRAME_MS,
  KEY_LIGHT,
  ART_STYLES,
  ART_CATALOG,
  STYLES: ART_CATALOG,
  ART_BACKDROP,
  mount,
  norm,
  parseHex,
  grid,
  layout,
  fitCanvas,
  drawDotArt,
  drawPatternSwatch,
  mountDotArtHero,
  mountDotArtScene,
  renderArt,
  renderMark,
  renderOrbital,
  startLoop,
  DOT_LOOKS,
  DOT_DENSITIES,
  DOT_GRID_LIMITS,
  sanitizeDotGrid,
  dotGridFromPixels,
  convertImageToDotGrid,
});
