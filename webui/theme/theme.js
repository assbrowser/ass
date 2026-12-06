// ass://theme — Theme studio.
//
// Registered messages on this page: ass.getTheme, ass.setTheme, ass.resetTheme,
// ass.openCommandBar; listener 'ass-theme-changed'. ass.setTheme takes the whole
// theme { colors: {ink, ground} | null, pattern, shape, density, radius } and
// refuses any pair under 7.5 : 1, so a refused pair is never sent.
// Start page: ass.getStartPrefs, ass.setArtPrefs take and return
// { art_style, art_motion, show_clock, show_shortcuts, image_grid,
// image_data_url, has_photo }; a patch may carry any of the first six.
//
// Every preset pair is at 8 : 1 or more (WCAG relative luminance):
// Ink and Paper 21.0, Blueprint 16.4, Signal 8.6, Moss 15.2, Warm Paper 15.6,
// Graphite 16.4, Espresso 15.6, Cobalt 15.7, Terminal 15.2, Plum 16.3.

import {
  mountDotArtHero,
  fitCanvas,
  drawPatternSwatch,
  parseHex,
  renderArt,
  startLoop,
  ART_STYLES,
  ART_CATALOG,
  ART_BACKDROP,
  DOT_DENSITIES,
  DOT_BACKDROP_ASPECT,
  decodeImage,
  imageSize,
  dotGridGeometry,
  dotGridFromDrawable,
} from '../dot-art.js';

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const root = document.documentElement;
const osDark = matchMedia('(prefers-color-scheme: dark)');

if (!live) {
  const tone = new URLSearchParams(location.search).get('tone');
  if (tone === 'light' || tone === 'dark') assTheme.apply({ ...assTheme.DEFAULT, tone });
}

// The theme in the form ass.setTheme takes.
const wire = (t) => {
  if (!t.colors) {
    return { colors: null, pattern: t.pattern, shape: t.shape, density: t.density, radius: t.radius };
  }
  const colors = { ink: t.colors.ink, ground: t.colors.ground };
  if (t.colors.artInk) colors.artInk = t.colors.artInk;
  if (t.colors.button) colors.button = t.colors.button;
  return { colors, pattern: t.pattern, shape: t.shape, density: t.density, radius: t.radius };
};

const spaceIsDark = (t = assTheme.current) => (typeof assTheme.isDark === 'function'
  ? assTheme.isDark(t)
  : t.colors
    ? assTheme.lum(t.colors.ground) <= 0.4
    : t.tone === 'dark' || (t.tone !== 'light' && osDark.matches));

// Active Space's effective { ink, ground, artInk, button }, independent of neutral :root tokens.
const effective = (t = assTheme.current) => {
  if (t.colors) {
    const ink = t.colors.ink.toLowerCase();
    const ground = t.colors.ground.toLowerCase();
    return {
      ink,
      ground,
      artInk: (t.colors.artInk || ink).toLowerCase(),
      button: (t.colors.button || ink).toLowerCase(),
    };
  }
  const base = spaceIsDark(t)
    ? { ink: '#ffffff', ground: '#000000' }
    : { ink: '#000000', ground: '#ffffff' };
  return { ...base, artInk: base.ink, button: base.ink };
};

const neutralInk = () =>
  (parseHex(getComputedStyle(root).getPropertyValue('--ink')) ||
    (osDark.matches ? '#ffffff' : '#0a0a0a')).toLowerCase();

function applyScope(el, t = assTheme.current) {
  if (!el) return;
  if (typeof assTheme.applyScoped === 'function') {
    assTheme.applyScoped(el, t);
    return;
  }
  const { ink, ground } = effective(t);
  const dark = spaceIsDark(t);
  el.dataset.tone = dark ? 'dark' : 'light';
  el.style.setProperty('--ink', ink);
  el.style.setProperty('--ground', ground);
  el.style.setProperty('--chrome', dark ? ground : `color-mix(in srgb, ${ink} 5%, ${ground})`);
  el.style.setProperty('--page', dark ? `color-mix(in srgb, ${ink} 6%, ${ground})` : ground);
  el.style.setProperty('--raised', dark ? `color-mix(in srgb, ${ink} 11%, ${ground})` : ground);
  el.style.setProperty('--hover', `color-mix(in srgb, ${ink} 6%, transparent)`);
  el.style.setProperty('--active', `color-mix(in srgb, ${ink} 10%, transparent)`);
  el.style.setProperty('--line', `color-mix(in srgb, ${ink} 12%, transparent)`);
  el.style.setProperty('--muted', `color-mix(in srgb, ${ink} ${t.muted ?? 60}%, ${ground})`);
  el.style.setProperty('--tint', `color-mix(in srgb, ${ink} 18%, transparent)`);
  el.style.setProperty('--radius', (t.radius ?? 10) + 'px');
}

let saved = wire(assTheme.current);

const hero = mountDotArtHero($('art'), {
  pattern: saved.pattern,
  shape: saved.shape,
  density: saved.density,
  ink: effective(assTheme.current).ink,
  mode: 'idle',
  trackPointer: true,
  rest: 8,
});
let heroGeomKey = JSON.stringify([saved.pattern, saved.shape, saved.density]);
let heroInk = effective(assTheme.current).ink;

// ---- Status chip --------------------------------------------------------
const status = $('status');
const setStatus = (state, text) => {
  status.dataset.state = state;
  status.textContent = text;
  status.title = text;
};
setStatus(live ? 'saved' : 'preview', live ? 'Saved' : 'Preview only');

// ---- Unified Tactile Color Studio & Render ------------------------------
const patterns = [...document.querySelectorAll('.pattern')];
const shapeButtons = [...$('shape').querySelectorAll('button')];
const previews = [...document.querySelectorAll('.preview')];

const sameColors = (a, b) => {
  if (!a && !b) return true;
  if (!a || !b) return false;
  return (
    a.ink.toLowerCase() === b.ink.toLowerCase() &&
    a.ground.toLowerCase() === b.ground.toLowerCase() &&
    (a.artInk || '').toLowerCase() === (b.artInk || '').toLowerCase() &&
    (a.button || '').toLowerCase() === (b.button || '').toLowerCase()
  );
};

const pickerValueFromTheme = (t = assTheme.current) => {
  if (t && t.colors) {
    return {
      mode: 'custom',
      ink: t.colors.ink.toLowerCase(),
      ground: t.colors.ground.toLowerCase(),
      artInk: t.colors.artInk ? t.colors.artInk.toLowerCase() : null,
      button: t.colors.button ? t.colors.button.toLowerCase() : null,
    };
  }
  if (t && t.tone === 'light') {
    return { mode: 'custom', ink: '#000000', ground: '#ffffff', artInk: null, button: null };
  }
  if (t && t.tone === 'dark') {
    return { mode: 'custom', ink: '#ffffff', ground: '#000000', artInk: null, button: null };
  }
  return { mode: 'system', ink: null, ground: null, artInk: null, button: null };
};

const colorsFromPicker = (v) => {
  if (!v || v.mode === 'system' || !v.ink || !v.ground) return null;
  const out = {
    ink: v.ink.toLowerCase(),
    ground: v.ground.toLowerCase(),
  };
  if (v.artInk) out.artInk = v.artInk.toLowerCase();
  if (v.button) out.button = v.button.toLowerCase();
  return out;
};

let pickerUpdateDepth = 0;
const colorStudio = window.assColorPicker.mount($('color-studio-host'), {
  compact: false,
  allowInherit: false,
  value: pickerValueFromTheme(assTheme.current),
  onPreview(v) {
    if (pickerUpdateDepth > 0) return;
    show(withPatch({ colors: colorsFromPicker(v) }), { syncPicker: false });
  },
  onChange(v) {
    if (pickerUpdateDepth > 0) return;
    commit(withPatch({ colors: colorsFromPicker(v) }), { syncPicker: false });
  },
});

let swatchKey = '';
function drawSwatches(force = false) {
  const ink = neutralInk();
  const nextKey = ink + '|' + assTheme.current.shape;
  if (!force && nextKey === swatchKey) return;
  let painted = 0;
  for (const b of patterns) {
    const canvas = b.querySelector('canvas');
    const [ctx, w] = fitCanvas(canvas);
    if (!w) continue;
    ctx.fillStyle = ink;
    drawPatternSwatch(ctx, w, b.dataset.pattern, assTheme.current.shape);
    painted += 1;
  }
  if (painted === patterns.length) swatchKey = nextKey;
}

function render(syncPicker = false) {
  const t = assTheme.current;
  const { artInk } = effective(t);
  for (const box of previews) applyScope(box, t);

  if (syncPicker && colorStudio) {
    pickerUpdateDepth += 1;
    try {
      colorStudio.setValue(pickerValueFromTheme(t));
    } finally {
      pickerUpdateDepth -= 1;
    }
  }
  for (const b of patterns) b.setAttribute('aria-pressed', String(b.dataset.pattern === t.pattern));
  for (const b of shapeButtons) b.setAttribute('aria-pressed', String(b.dataset.value === t.shape));
  $('density').value = String(t.density);
  $('density-out').textContent = t.density + ' across';
  $('radius').value = String(t.radius);
  $('radius-out').textContent = t.radius + ' px';
  $('muted-note').textContent = 'Muted text is mixed at ' + t.muted + '%';

  const nextHeroGeomKey = JSON.stringify([t.pattern, t.shape, t.density]);
  if (nextHeroGeomKey !== heroGeomKey) {
    heroGeomKey = nextHeroGeomKey;
    heroInk = artInk;
    hero.update({ pattern: t.pattern, shape: t.shape, density: t.density, ink: artInk });
  } else if (artInk !== heroInk) {
    heroInk = artInk;
    if (typeof hero.setInk === 'function') hero.setInk(artInk);
    else hero.update({ pattern: t.pattern, shape: t.shape, density: t.density, ink: artInk });
  }
  drawSwatches(false);
  drawArtThumbs();
  drawStartPreview();
}

// Shows a theme without saving it (a drag in progress, or a refusal undone).
let polarityCommitTimer = 0;
function show(t, { syncPicker = false, fromCommit = false } = {}) {
  const prevDark = spaceIsDark(assTheme.current);
  if (assTheme.apply({ ...t, muted: undefined })) {
    render(syncPicker);
    const nextDark = spaceIsDark(assTheme.current);
    if (live && !fromCommit && nextDark !== prevDark) {
      clearTimeout(polarityCommitTimer);
      polarityCommitTimer = setTimeout(() => {
        polarityCommitTimer = 0;
        commit(wire(assTheme.current), { syncPicker: false });
      }, 90);
    }
  }
}

// ---- Saving ----------------------------------------------------------------
let seq = 0;
function commit(next, { syncPicker = false } = {}) {
  clearTimeout(polarityCommitTimer);
  polarityCommitTimer = 0;
  const candidate = wire(next);
  show(candidate, { syncPicker, fromCommit: true });
  if (!live) {
    saved = candidate;
    setStatus('preview', 'Preview only · not saved');
    return;
  }
  const mine = ++seq;
  setStatus('saving', 'Saving…');
  assTheme.sendWithPromise('ass.setTheme', candidate).then(
    (result) => {
      if (mine !== seq) return;
      saved = wire(result);
      const shouldSyncPicker = syncPicker || !sameColors(result && result.colors, candidate.colors);
      if (assTheme.apply(result)) render(shouldSyncPicker);
      setStatus('saved', 'Saved');
    },
    (reason) => {
      if (mine !== seq) return;
      show(saved, { syncPicker: true, fromCommit: true });
      setStatus('error', 'Not saved: ' + String(reason));
    },
  );
}

const withPatch = (patch) => ({ ...wire(assTheme.current), ...patch });

// ---- Dots and corners -----------------------------------------------------
for (const b of patterns) {
  b.addEventListener('click', () => commit(withPatch({ pattern: b.dataset.pattern })));
}
for (const b of shapeButtons) {
  b.addEventListener('click', () => commit(withPatch({ shape: b.dataset.value })));
}
for (const [id, key] of [['density', 'density'], ['radius', 'radius']]) {
  const input = $(id);
  input.addEventListener('input', () => show(withPatch({ [key]: Number(input.value) })));
  input.addEventListener('change', () => commit(withPatch({ [key]: Number(input.value) })));
}

$('reset').addEventListener('click', () => {
  if (!live) {
    commit({ ...assTheme.DEFAULT }, { syncPicker: true });
    return;
  }
  const mine = ++seq;
  setStatus('saving', 'Resetting…');
  assTheme.sendWithPromise('ass.resetTheme').then(
    (result) => {
      if (mine !== seq) return;
      saved = wire(result);
      if (assTheme.apply(result)) render(true);
      setStatus('saved', 'Saved');
    },
    (reason) => {
      if (mine !== seq) return;
      setStatus('error', 'Not reset: ' + String(reason));
    },
  );
});

// ---- Start page -------------------------------------------------------------
// A picture of the user's own is kept twice: `image_grid`, its dots, and the
// photo itself, a data: URL the browser holds. ass.getStartPrefs sends the
// photo only while it is the art ('custom-photo') or when asked with
// { photo: true }; `has_photo` says one is kept. So switching between the two
// ways of showing it never needs the file again.
const ART_REST_S = 8;
const PHOTO_EDGE = 1600; // the photo's longer side, in pixels
const MAX_FILE_BYTES = 32 * 1024 * 1024;
const PICTURE_TYPES = /^image\/(png|jpeg|webp|gif|svg\+xml)$/;
const PICTURE_NAMES = /\.(png|jpe?g|webp|gif|svg)$/i;
const DEFAULT_ART = Object.freeze({
  art_style: 'mark',
  art_motion: 'gentle',
  show_clock: false,
  show_shortcuts: true,
  image_grid: null,
  image_data_url: null,
  has_photo: false,
  space_id: '',
});

const checkedArt = (p) => {
  const image_grid = assTheme.sanitizeImageGrid(p && (p.image_grid || p.imageGrid));
  const image_data_url = assTheme.sanitizeImageDataUrl(p && p.image_data_url);
  const has_photo = Boolean(image_data_url) || Boolean(p && p.has_photo === true);
  let art_style = p && p.art_style;
  if (art_style === 'custom-photo' && !has_photo) art_style = 'custom-image';
  if (art_style === 'custom-image' && !image_grid) art_style = DEFAULT_ART.art_style;
  if (art_style !== 'custom-photo' && art_style !== 'custom-image' && !ART_STYLES.includes(art_style)) {
    art_style = DEFAULT_ART.art_style;
  }
  return {
    art_style,
    art_motion: p && p.art_motion === 'still' ? 'still' : 'gentle',
    show_clock: p && typeof p.show_clock === 'boolean' ? p.show_clock : DEFAULT_ART.show_clock,
    show_shortcuts:
      p && typeof p.show_shortcuts === 'boolean' ? p.show_shortcuts : DEFAULT_ART.show_shortcuts,
    image_grid,
    image_data_url,
    has_photo,
    space_id: p && typeof p.space_id === 'string' ? p.space_id : '',
  };
};

let art = { ...DEFAULT_ART };
// The gallery: one button per artwork, plus a same-size Custom visual (+) tile.
const customTile = document.createElement('button');
customTile.className = 'art art-add';
customTile.type = 'button';
customTile.id = 'import-image-btn';
customTile.setAttribute('aria-pressed', 'false');
const addFrame = document.createElement('div');
addFrame.className = 'art-add-frame';
addFrame.setAttribute('aria-hidden', 'true');
const plusSvg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
plusSvg.setAttribute('viewBox', '0 0 16 16');
const plusPath = document.createElementNS('http://www.w3.org/2000/svg', 'path');
plusPath.setAttribute('d', 'M8 3.25v9.5M3.25 8h9.5');
plusSvg.append(plusPath);
const customThumbCanvas = document.createElement('canvas');
customThumbCanvas.className = 'art-add-preview-canvas';
customThumbCanvas.hidden = true;
const customThumbImg = document.createElement('img');
customThumbImg.className = 'art-add-preview-img';
customThumbImg.alt = '';
customThumbImg.hidden = true;
addFrame.append(plusSvg, customThumbCanvas, customThumbImg);
const addLabel = document.createElement('span');
addLabel.id = 'import-image-label';
addLabel.textContent = 'Custom visual';
customTile.append(addFrame, addLabel);

$('arts').replaceChildren(
  ...ART_CATALOG.map(({ id, label }) => {
    const b = document.createElement('button');
    b.className = 'art';
    b.type = 'button';
    b.dataset.art = id;
    b.setAttribute('aria-pressed', 'false');
    const canvas = document.createElement('canvas');
    canvas.setAttribute('aria-hidden', 'true');
    const name = document.createElement('span');
    name.textContent = label;
    b.append(canvas, name);
    return b;
  }),
  customTile,
);
const arts = [...document.querySelectorAll('.art[data-art]')];
const motionButtons = [...$('art-motion').querySelectorAll('button')];

// One still frame each, in the Space theme in effect.
let thumbsReady = !live;
let thumbsFrame = 0;
const THUMB_BUDGET_MS = 6;

function thumbKey(b, t, artInk, ground) {
  const c = b.querySelector('canvas');
  const style = b.dataset.art;
  return [artInk, ground, t.shape, t.pattern, style === 'mark' ? t.density : '',
    c.clientWidth, c.clientHeight, devicePixelRatio].join('|');
}

function drawArtThumbs() {
  if (!thumbsReady || thumbsFrame) return;
  thumbsFrame = requestAnimationFrame(function paint() {
    thumbsFrame = 0;
    const t = assTheme.current;
    const { artInk, ground } = effective(t);
    const start = performance.now();
    for (const b of arts) {
      const key = thumbKey(b, t, artInk, ground);
      if (b._thumb === key) continue;
      if (performance.now() - start > THUMB_BUDGET_MS) {
        thumbsFrame = requestAnimationFrame(paint);
        return;
      }
      const canvas = b.querySelector('canvas');
      applyScope(canvas, t);
      renderArt(canvas, b.dataset.art, {
        ink: artInk,
        pattern: t.pattern,
        shape: t.shape,
        density: t.density,
        alpha: b.dataset.art === 'mark' ? 1 : 0.72,
      });
      b._thumb = key;
    }
    drawCustomTileThumb();
  });
}

// The preview runs the chosen style as the start page does, in miniature.
let stopPreview = () => {};
let previewLoopKey = '';
let previewGeomKey = '';
let previewInk = '';
let previewPhoto = null;
let previewGrid = null;
function drawStartPreview() {
  const style = art.art_style;
  const t = assTheme.current;
  const { artInk } = effective(t);
  const photo = style === 'custom-photo' ? art.image_data_url : null;
  const photoEl = $('start-photo');
  $('start-scrim').hidden = !photo;
  if (photo !== previewPhoto) {
    previewPhoto = photo;
    photoEl.hidden = !photo;
    if (photo) photoEl.src = photo;
    else photoEl.removeAttribute('src');
  }
  const opts = {
    motion: art.art_motion,
    rest: ART_REST_S,
    pattern: t.pattern,
    shape: t.shape,
    density: t.density,
    ink: artInk,
    imageGrid: style === 'custom-image' ? art.image_grid : null,
  };
  const loopKey = style + '|' + art.art_motion;
  const geomKey = JSON.stringify([t.pattern, t.shape, t.density]);

  if (loopKey !== previewLoopKey) {
    previewLoopKey = loopKey;
    previewGeomKey = geomKey;
    previewInk = artInk;
    previewGrid = opts.imageGrid;
    stopPreview();
    stopPreview = () => {};
    const heroCanvas = $('start-hero');
    const field = $('start-field');
    const drawn = style !== 'none' && style !== 'custom-photo';
    heroCanvas.hidden = style !== 'mark';
    field.hidden = style === 'mark' || !drawn;
    if (style === 'mark') stopPreview = startLoop(heroCanvas, 'mark', opts);
    else if (drawn) stopPreview = startLoop(field, style, { ...opts, ...ART_BACKDROP });
    return;
  }

  if (style === 'none' || style === 'custom-photo') return;

  // New dots for the same picture are drawn on the running preview.
  if (opts.imageGrid !== previewGrid) {
    previewGrid = opts.imageGrid;
    stopPreview.update({ imageGrid: opts.imageGrid });
  }

  if (geomKey !== previewGeomKey) {
    previewGeomKey = geomKey;
    previewInk = artInk;
    stopPreview.update({ pattern: t.pattern, shape: t.shape, density: t.density, ink: artInk });
    return;
  }

  if (artInk !== previewInk) {
    previewInk = artInk;
    stopPreview.setInk(artInk);
  }
}

const timeFormat = new Intl.DateTimeFormat(undefined, { hour: 'numeric', minute: '2-digit' });
function showMiniTime() {
  const parts = timeFormat.formatToParts(new Date());
  const part = (type) => (parts.find((p) => p.type === type) || { value: '' }).value;
  $('mini-clock').textContent = part('hour') + ':' + part('minute');
}

// ---- Your own picture -------------------------------------------------------
const importBtn = $('import-image-btn');
const importLabel = $('import-image-label');
const importNote = $('import-image-note');
const modeButtons = [...$('picture-mode').querySelectorAll('button')];
const lookButtons = [...$('picture-look').querySelectorAll('button')];
const densityButtons = [...$('picture-density').querySelectorAll('button')];
const contrastInput = $('picture-contrast');
const invertSwitch = $('picture-invert');
let importState = { status: 'idle', text: '' };

// The picture the dots are made from: what was just uploaded, or the kept
// photo decoded again. Dropped when the Space changes.
let source = null;

const hasPicture = () => Boolean(art.image_grid) || art.has_photo;
// Which density a grid was made at: the one whose column count is nearest.
function densityOf(grid) {
  let best = 'balanced';
  let gap = Infinity;
  for (const name of Object.keys(DOT_DENSITIES)) {
    const { cols } = dotGridGeometry(DOT_BACKDROP_ASPECT, 1, { look: grid.look, density: name });
    if (Math.abs(cols - grid.cols) < gap) {
      gap = Math.abs(cols - grid.cols);
      best = name;
    }
  }
  return best;
}

function setImportFeedback(state, text) {
  importState = { status: state, text: text || '' };
  const busy = state === 'loading';
  importBtn.disabled = busy;
  if (busy) importBtn.setAttribute('aria-busy', 'true');
  else importBtn.removeAttribute('aria-busy');
  renderPicture();
}

function drawCustomTileThumb() {
  const hasPic = hasPicture();
  if (!hasPic) {
    plusSvg.hidden = false;
    customThumbCanvas.hidden = true;
    customThumbImg.hidden = true;
    return;
  }
  const showPhoto = art.art_style === 'custom-photo' && Boolean(art.image_data_url);
  if (showPhoto) {
    plusSvg.hidden = true;
    customThumbCanvas.hidden = true;
    if (customThumbImg.src !== art.image_data_url) customThumbImg.src = art.image_data_url;
    customThumbImg.hidden = false;
    return;
  }
  if (art.image_grid) {
    plusSvg.hidden = true;
    customThumbImg.hidden = true;
    customThumbCanvas.hidden = false;
    const t = assTheme.current;
    const { artInk } = effective(t);
    applyScope(customThumbCanvas, t);
    renderArt(customThumbCanvas, 'custom-image', {
      ink: artInk,
      pattern: t.pattern,
      shape: t.shape,
      density: t.density,
      alpha: 0.9,
      imageGrid: art.image_grid,
    });
    return;
  }
  if (art.image_data_url) {
    plusSvg.hidden = true;
    customThumbCanvas.hidden = true;
    if (customThumbImg.src !== art.image_data_url) customThumbImg.src = art.image_data_url;
    customThumbImg.hidden = false;
  }
}

function renderPicture() {
  const style = art.art_style;
  const grid = art.image_grid;
  const busy = importState.status === 'loading';
  const isCustomActive = style === 'custom-image' || style === 'custom-photo';
  importLabel.textContent = busy ? 'Converting…' : 'Custom visual';
  importBtn.setAttribute('aria-pressed', String(isCustomActive));
  drawCustomTileThumb();

  if (busy || importState.status === 'error' || importState.status === 'success') {
    importNote.dataset.state = importState.status;
    importNote.textContent = importState.text;
    importNote.hidden = !importState.text;
  } else {
    delete importNote.dataset.state;
    importNote.textContent = '';
    importNote.hidden = true;
  }

  $('picture-tools').hidden = !hasPicture();
  for (const b of modeButtons) {
    b.setAttribute('aria-pressed', String(b.dataset.value === style));
    b.disabled = b.dataset.value === 'custom-photo' ? !art.has_photo : !grid;
  }
  // The dot controls show with the dot style, and remake the dots from the
  // photo. A picture kept without its photo can only be inverted.
  const dots = $('picture-dots');
  const showDots = Boolean(grid) && style === 'custom-image';
  dots.toggleAttribute('data-off', !showDots);
  dots.inert = !showDots;
  if (!grid) return;
  const density = densityOf(grid);
  for (const b of lookButtons) {
    b.setAttribute('aria-pressed', String(b.dataset.value === grid.look));
    b.disabled = !art.has_photo;
  }
  for (const b of densityButtons) {
    b.setAttribute('aria-pressed', String(b.dataset.value === density));
    b.disabled = !art.has_photo;
  }
  contrastInput.disabled = !art.has_photo;
  if (document.activeElement !== contrastInput) contrastInput.value = String(grid.contrast);
  $('picture-contrast-out').textContent = String(Number(contrastInput.value) - 50).replace('-', '−');
  invertSwitch.setAttribute('aria-checked', String(grid.invert === true));
}

function renderArtControls() {
  for (const b of arts) b.setAttribute('aria-pressed', String(b.dataset.art === art.art_style));
  for (const b of motionButtons) {
    b.setAttribute('aria-pressed', String(b.dataset.value === art.art_motion));
  }
  renderPicture();
  $('show-clock').setAttribute('aria-checked', String(art.show_clock));
  $('show-shortcuts').setAttribute('aria-checked', String(art.show_shortcuts));
  $('mini-clock').hidden = !art.show_clock;
  $('mini-links').hidden = !art.show_shortcuts;
  if (art.show_clock) showMiniTime();
}

function adoptArt(next) {
  const p = checkedArt(next);
  // An answer for the same Space that leaves the photo out (it is not the art
  // just now) does not take away the copy this page holds.
  if (p.space_id !== art.space_id && art.space_id && p.space_id) source = null;
  else if (p.has_photo && !p.image_data_url) p.image_data_url = art.image_data_url;
  if (!p.has_photo) source = null;
  art = p;
  renderArtControls();
  drawStartPreview();
}

// What ass.setArtPrefs returns is what is stored, and is what is shown.
let artSeq = 0;
function saveArt(patch, opts = {}) {
  const before = art;
  const next = { ...art, ...patch };
  if ('image_data_url' in patch) next.has_photo = Boolean(patch.image_data_url);
  adoptArt(next);
  if (!live) {
    setStatus('preview', 'Preview only · not saved');
    if (opts.onSaved) opts.onSaved();
    return;
  }
  const mine = ++artSeq;
  setStatus('saving', 'Saving…');
  assTheme.sendWithPromise('ass.setArtPrefs', patch).then(
    (result) => {
      if (mine !== artSeq) return;
      adoptArt(result);
      setStatus('saved', 'Saved');
      if (opts.onSaved) opts.onSaved();
    },
    (reason) => {
      if (mine !== artSeq) return;
      adoptArt(before);
      const msg = String(reason);
      setStatus('error', 'Not saved: ' + msg);
      if (opts.onError) opts.onError(msg);
    },
  );
}

for (const b of arts) {
  b.addEventListener('click', () => {
    setImportFeedback('idle', '');
    saveArt({ art_style: b.dataset.art });
  });
}
for (const b of motionButtons) {
  b.addEventListener('click', () => saveArt({ art_motion: b.dataset.value }));
}
$('show-clock').addEventListener('click', () => saveArt({ show_clock: !art.show_clock }));
$('show-shortcuts').addEventListener('click', () => {
  saveArt({ show_shortcuts: !art.show_shortcuts });
});

// A copy of the picture no larger than PHOTO_EDGE on its longer side.
function fitted(image, edge) {
  const [w, h] = imageSize(image);
  const scale = Math.min(1, edge / Math.max(w, h));
  const canvas = document.createElement('canvas');
  canvas.width = Math.max(1, Math.round(w * scale));
  canvas.height = Math.max(1, Math.round(h * scale));
  const ctx = canvas.getContext('2d');
  ctx.imageSmoothingQuality = 'high';
  ctx.drawImage(image, 0, 0, canvas.width, canvas.height);
  return canvas;
}

// The photo as a data: URL the browser will keep: WebP at falling quality,
// then a smaller picture, until it is within the limit.
function encodePhoto(canvas) {
  let c = canvas;
  for (let attempt = 0; attempt < 6; attempt++) {
    for (const quality of [0.82, 0.7, 0.58]) {
      const url = assTheme.sanitizeImageDataUrl(c.toDataURL('image/webp', quality));
      if (url) return url;
    }
    c = fitted(c, Math.max(c.width, c.height) * 0.75);
  }
  return null;
}

const dotOptions = (patch = {}) => {
  const grid = art.image_grid;
  return {
    look: grid ? grid.look : 'halftone',
    density: grid ? densityOf(grid) : 'fine',
    contrast: grid ? grid.contrast : 50,
    invert: grid ? grid.invert === true : false,
    aspect: DOT_BACKDROP_ASPECT,
    ...patch,
  };
};

// The picture to make dots from, decoded from the kept photo when this page
// was opened after the upload.
async function loadSource() {
  if (source) return source;
  let url = art.image_data_url;
  if (!url && live) {
    const kept = await assTheme.sendWithPromise('ass.getStartPrefs', { photo: true });
    url = assTheme.sanitizeImageDataUrl(kept && kept.image_data_url);
  }
  if (!url) throw new Error('The photo is no longer kept');
  const img = new Image();
  img.decoding = 'async';
  img.src = url;
  await img.decode();
  source = img;
  return source;
}

// Makes the dots again with one setting changed. `save` is false while a
// slider is still being dragged.
let remakeSeq = 0;
async function remakeDots(patch, save) {
  const mine = ++remakeSeq;
  try {
    const image = await loadSource();
    if (mine !== remakeSeq) return;
    const image_grid = dotGridFromDrawable(image, dotOptions(patch));
    if (save) saveArt({ art_style: 'custom-image', image_grid });
    else adoptArt({ ...art, art_style: 'custom-image', image_grid });
  } catch (err) {
    setImportFeedback('error', 'Could not redraw the picture: ' + String(err && err.message ? err.message : err));
  }
}

for (const b of modeButtons) {
  b.addEventListener('click', () => {
    setImportFeedback('idle', '');
    saveArt({ art_style: b.dataset.value });
  });
}
for (const b of lookButtons) b.addEventListener('click', () => remakeDots({ look: b.dataset.value }, true));
for (const b of densityButtons) b.addEventListener('click', () => remakeDots({ density: b.dataset.value }, true));
contrastInput.addEventListener('input', () => remakeDots({ contrast: Number(contrastInput.value) }, false));
contrastInput.addEventListener('change', () => remakeDots({ contrast: Number(contrastInput.value) }, true));
invertSwitch.addEventListener('click', () => {
  const grid = art.image_grid;
  if (!grid) return;
  const image_grid = { ...grid };
  if (grid.invert) delete image_grid.invert;
  else image_grid.invert = true;
  saveArt({ art_style: 'custom-image', image_grid });
});

const imageInput = $('import-image-input');
importBtn.addEventListener('click', () => {
  if (importState.status === 'loading') return;
  const isCustomActive = art.art_style === 'custom-image' || art.art_style === 'custom-photo';
  if (hasPicture() && !isCustomActive) {
    saveArt({ art_style: art.image_grid ? 'custom-image' : 'custom-photo' });
    return;
  }
  imageInput.click();
});
$('replace-custom-art').addEventListener('click', () => {
  if (importState.status !== 'loading') imageInput.click();
});
imageInput.addEventListener('change', async () => {
  const file = imageInput.files && imageInput.files[0];
  imageInput.value = '';
  if (!file) return;
  const label = file.name || 'image';
  if (!(PICTURE_TYPES.test(file.type) || (!file.type && PICTURE_NAMES.test(label)))) {
    setImportFeedback('error', '“' + label + '” is not a PNG, JPEG, WebP, GIF or SVG image.');
    return;
  }
  if (file.size > MAX_FILE_BYTES) {
    setImportFeedback('error', '“' + label + '” is larger than 32 MB.');
    return;
  }
  // The note is painted while the picture decodes, off the main thread.
  setImportFeedback('loading', 'Reading “' + label + '”…');
  let image = null;
  try {
    image = await decodeImage(file);
    const canvas = fitted(image, PHOTO_EDGE);
    const image_grid = dotGridFromDrawable(canvas, dotOptions());
    const image_data_url = encodePhoto(canvas);
    if (!image_data_url) throw new Error('it could not be made small enough to keep');
    source = canvas;
    // A new picture keeps the way the last one was shown; the first is dots.
    const art_style = art.art_style === 'custom-photo' ? 'custom-photo' : 'custom-image';
    saveArt(
      { art_style, image_grid, image_data_url },
      {
        onSaved: () => setImportFeedback('idle', ''),
        onError: (reason) => setImportFeedback('error', 'Could not keep “' + label + '”: ' + reason),
      },
    );
  } catch (err) {
    setImportFeedback('error', 'Could not read “' + label + '”: ' + String(err && err.message ? err.message : err));
  } finally {
    if (image && typeof image.close === 'function') image.close();
  }
});
$('clear-custom-art').addEventListener('click', () => {
  setImportFeedback('idle', '');
  const patch = { image_grid: null, image_data_url: null };
  if (art.art_style === 'custom-image' || art.art_style === 'custom-photo') patch.art_style = 'mark';
  saveArt(patch);
});

// ---- Live sync ------------------------------------------------------------
const adopt = (t) => {
  const scopeLabel = $('theme-scope-label');
  if (scopeLabel && t && typeof t.isPrivate === 'boolean') {
    scopeLabel.textContent = t.isPrivate
      ? 'Applying to Private windows'
      : 'Applying to the current Space';
  }
  if (!assTheme.apply(t)) return;
  saved = wire(assTheme.current);
  render(true);
};

osDark.addEventListener('change', () => render(!assTheme.current.colors));
addEventListener('resize', () => {
  drawSwatches(true);
  drawArtThumbs();
});
assTheme.addWebUIListener('ass-theme-changed', adopt);
renderArtControls();
render(true);
assTheme.sendWithPromise('ass.getTheme').then(adopt, () => {}).then(() => {
  thumbsReady = true;
  drawArtThumbs();
});
assTheme.sendWithPromise('ass.getStartPrefs').then(adoptArt, () => {});
