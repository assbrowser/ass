// ass://about — About ass, shown in a 440 x 480 native modal.
//
// Messages sent: ass.getTheme, ass.getAboutInfo (replies { appVersion,
// chromiumVersion, platform, arch, license, buildChannel }), ass.about.openSettings
// and ass.closeSelf (no reply). Listener: 'ass-theme-changed'.
// Opened outside Chromium it is a preview: `?tone=light|dark` picks the pair
// and every field Chromium would fill shows a dash.

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);

if (!live) {
  const tone = new URLSearchParams(location.search).get('tone');
  if (tone === 'light' || tone === 'dark') assTheme.apply({ ...assTheme.DEFAULT, tone });
}

// ---- The mark ------------------------------------------------------------
// 72 px is under the 96 px floor for dots (docs/DESIGN.md, "The mark"), so it
// is drawn filled in: bowl on top of two lobes, cleft at the bottom, 15% deep.
// The construction is the one settings.js draws its rail mark with.
function drawMark() {
  const canvas = $('about-mark');
  const dpr = Math.min(devicePixelRatio || 1, 3);
  const w = canvas.clientWidth || 72;
  const h = canvas.clientHeight || 72;
  canvas.width = Math.round(w * dpr);
  canvas.height = Math.round(h * dpr);
  const ctx = canvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  const ink = getComputedStyle(document.documentElement).getPropertyValue('--ink').trim();
  const scale = Math.min(w, h) * 0.5;
  const cx = w / 2;
  const cy = h / 2;
  const H = 2 / 1.18;
  const lobeH = 0.4 * H;
  const bowlB = H - lobeH;
  const pt = 2.4;
  const pb = 2.5;
  const depth = 0.15;
  const ratio = (1 - (1 - depth / 0.4) ** pt) ** (1 / pt);
  const c = ratio / (1 + ratio);
  const a = 1 - c;
  const y0 = lobeH - H / 2;
  const pw = (v, p) => Math.sign(v) * Math.abs(v) ** (2 / p);
  const steps = 64;
  ctx.beginPath();
  let started = false;
  const add = (x, y) => {
    const sx = cx + x * scale;
    const sy = cy - y * scale;
    if (started) ctx.lineTo(sx, sy);
    else {
      ctx.moveTo(sx, sy);
      started = true;
    }
  };
  for (let i = 0; i < steps; i++) {
    const u = (i / steps) * Math.PI;
    add(pw(Math.cos(u), pb), y0 + bowlB * pw(Math.sin(u), pb));
  }
  const end = Math.acos(-((c / a) ** (pt / 2)));
  const lobe = [];
  for (let i = 0; i <= steps; i++) {
    const u = (i / steps) * end;
    lobe.push([c + a * pw(Math.cos(u), pt), y0 - lobeH * pw(Math.sin(u), pt)]);
  }
  for (const [lx, ly] of lobe) add(-lx, ly);
  for (let i = steps - 1; i > 0; i--) add(lobe[i][0], lobe[i][1]);
  ctx.closePath();
  ctx.fillStyle = ink;
  ctx.fill();
}

function adoptTheme(theme) {
  assTheme.apply(theme);
  drawMark();
}

assTheme.addWebUIListener('ass-theme-changed', adoptTheme);
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', drawMark);
drawMark();
if (live) send('ass.getTheme').then(adoptTheme, () => {});

// ---- Specs ---------------------------------------------------------------
const text = (v) => (typeof v === 'string' && v.trim() ? v.trim() : null);
const PLATFORM_NAMES = { mac: 'macOS', macos: 'macOS', darwin: 'macOS' };

let info = { ass: null, chromium: null, platform: null, trust: null };
let updaterMode = 'check';

function applyUpdaterState(u) {
  const upd = u && typeof u === 'object' ? u : {};
  const cur = text(upd.updater_current_version) || '0.1.0';
  const avail = text(upd.updater_available_version);
  const stagedStatus = text(upd.updater_staged_status);
  const stagedVer = text(upd.updater_staged_version);
  const epoch = Number(upd.updater_last_epoch) || 0;
  const out = $('v-update');
  const btn = $('about-update-btn');
  if (stagedStatus === 'staged' && stagedVer) {
    updaterMode = 'apply';
    if (out) out.textContent = `v${stagedVer} staged · ready`;
    if (btn) btn.textContent = 'Install and relaunch…';
  } else if (avail && avail !== cur) {
    updaterMode = 'stage';
    if (out) out.textContent = `v${avail} verified · ready`;
    if (btn) btn.textContent = `Download v${avail}`;
  } else if (stagedStatus === 'rolled_back') {
    updaterMode = 'check';
    if (out) out.textContent = `Rolled back to v${cur}`;
    if (btn) btn.textContent = 'Check updates';
  } else if (epoch > 0) {
    updaterMode = 'check';
    if (out) out.textContent = `Up to date · check #${epoch}`;
    if (btn) btn.textContent = 'Check updates';
  } else {
    updaterMode = 'check';
    if (out) out.textContent = 'Manual check · 0/0 startup';
    if (btn) btn.textContent = 'Check updates';
  }
}

function showInfo(r) {
  const o = r && typeof r === 'object' ? r : {};
  const version = text(o.appVersion);
  const channel = text(o.buildChannel);
  const os = text(o.platform);
  const osName = os ? PLATFORM_NAMES[os.toLowerCase()] || os : null;
  const arch = text(o.arch);
  const crs = o.mtc && Number(o.mtc.crsVersion) > 0 ? `Trust store v${Number(o.mtc.crsVersion)}` : null;
  const trustLabel = ['Quantum-safe', crs].filter(Boolean).join(' · ');
  info = {
    ass: version ? (channel ? `${version} (${channel})` : version) : null,
    chromium: text(o.chromiumVersion),
    platform: [osName, arch].filter(Boolean).join(' · ') || null,
    trust: trustLabel || 'Dual PQ',
  };
  $('v-ass').textContent = info.ass || '—';
  $('v-chromium').textContent = info.chromium || '—';
  $('v-platform').textContent = info.platform || '—';
  $('v-trust').textContent = info.trust;
  $('v-license').textContent = text(o.license) || 'BSD-3-Clause';
  applyUpdaterState(o.updater);
}

if (live) send('ass.getAboutInfo').then(showInfo, () => {});

// ---- Copy diagnostics ----------------------------------------------------
const status = $('copy-status');
let statusTimer = 0;

function flash(message) {
  status.textContent = message;
  status.classList.add('is-shown');
  clearTimeout(statusTimer);
  statusTimer = setTimeout(() => status.classList.remove('is-shown'), 1800);
}

// Used only when the async clipboard is refused: a hidden field selected and
// copied, then removed.
function copyBySelection(value) {
  const field = document.createElement('textarea');
  field.value = value;
  field.setAttribute('readonly', '');
  field.className = 'sr';
  document.body.append(field);
  field.select();
  let ok = false;
  try {
    ok = document.execCommand('copy');
  } catch {
    ok = false;
  }
  field.remove();
  return ok;
}

$('copy-diag').addEventListener('click', async () => {
  const value = [
    `ass ${info.ass || 'unknown'}`,
    `Chromium ${info.chromium || 'unknown'}`,
    `Platform ${info.platform || 'unknown'}`,
    `Trust ${info.trust || 'unknown'}`,
  ].join('\n');
  let ok = false;
  try {
    await navigator.clipboard.writeText(value);
    ok = true;
  } catch {
    ok = copyBySelection(value);
  }
  if (ok) flash('Copied');
});

// ---- Updates & Settings and close ----------------------------------------
const aboutUpdateBtn = $('about-update-btn');
if (aboutUpdateBtn) {
  aboutUpdateBtn.addEventListener('click', () => {
    const out = $('v-update');
    if (!live) {
      if (out) out.textContent = 'Preview only';
      return;
    }
    aboutUpdateBtn.disabled = true;
    aboutUpdateBtn.setAttribute('aria-busy', 'true');
    let call;
    if (updaterMode === 'apply') {
      if (out) out.textContent = 'Installing…';
      call = send('ass.updater.apply', { relaunch: true });
    } else if (updaterMode === 'stage') {
      if (out) out.textContent = 'Downloading…';
      call = send('ass.updater.stage');
    } else {
      if (out) out.textContent = 'Checking…';
      call = send('ass.updater.check');
    }
    call.then(
      (res) => {
        if (res && res.settings) applyUpdaterState(res.settings);
        else if (out && res && res.message) out.textContent = res.message;
      },
      (err) => { if (out) out.textContent = String(err); },
    ).finally(() => {
      aboutUpdateBtn.disabled = false;
      aboutUpdateBtn.removeAttribute('aria-busy');
    });
  });
}

$('open-settings').addEventListener('click', () => {
  if (live) send('ass.about.openSettings').catch(() => {});
});

// ass.closeSelf is the close every ass modal page sends (apply.js). apply.js
// sends it itself only under `?modal=1`; these handlers cover every load and
// stop apply.js's own, so one close is sent, not two.
function closeAbout() {
  if (live) chrome.send('ass.closeSelf', []);
  else window.close();
}

document.querySelector('[data-modal-close]').addEventListener('click', (e) => {
  e.stopPropagation();
  closeAbout();
});
window.addEventListener('keydown', (e) => {
  if (e.key !== 'Escape' || e.isComposing || e.defaultPrevented) return;
  e.preventDefault();
  closeAbout();
});
