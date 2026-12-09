// ass://library — Library: Spaces, History, Bookmarks, Downloads, Extensions.
//
// Opened by AssModalWidget as ass://library/?modal=1&tab=<section>, or as a
// tab. Every section loads the first time it is shown; the Spaces snapshot
// loads at start, since every detail pane offers "Open in Space".
//
// Registered messages on this page (promise unless noted):
//   ass.getTheme; ass.closeSelf and ass.start.openPage [{page}] (no reply).
//   ass.library.listSpaces -> {isPrivate, activeSpaceId, spaces, profiles};
//   switchSpace {id}, activateTab {index}, moveTabToSpace {index, spaceId} and
//   closeTab {index} answer with the same snapshot (switchSpace and
//   activateTab also close the modal).
//   ass.library.peekUrl [{url, spaceId?}] (no reply; http(s) only, opens the
//   address in Peek and closes the modal), ass.library.openUrlInSpace
//   [{url, spaceId, newTab}] (no reply; http(s) and file only) and
//   ass.library.close [] (no reply; closes the modal, or this tab).
//   ass.history.query {query, maxCount} -> {entries, isPrivate, hasMore};
//   deleteItem {url, visitTimeMs} and clearAll {range} -> {ok};
//   ass.history.open [{url, newTab}] (no reply).
//   ass.downloads.list and open / reveal / pause / resume / cancel / remove
//   {id} and clearCompleted -> {items}.
//   ass.extensions.list, setEnabled {id, enabled}, setPinned {id, pinned},
//   uninstall {id} -> {extensions, storeUrl}; ass.extensions.openStore (no
//   reply, opens the Chrome Web Store in a tab and closes the modal).
//   ass.bookmarks.list {query} and remove {id, query} -> {items};
//   ass.bookmarks.open [{url, newTab}] (no reply).
// Listeners: 'ass-theme-changed', 'ass-spaces-changed' (snapshot),
// 'ass-history-changed' (true), 'ass-downloads-changed' (snapshot).
//
// Opened outside ass (no chrome.send) every section shows sample data;
// ?tab=… picks the section and ?tone=light|dark the tone.

import * as dotArtMod from '../dot-art.js';

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const params = new URLSearchParams(location.search);
const isFull = params.get('full') === '1';
document.documentElement.dataset.full = String(isFull);
if (isFull) {
  const frame = document.querySelector('.sh-frame');
  if (frame) frame.removeAttribute('role');
}
const mountTs = performance.now();
let swipeSensitivityPref = 0.72;
const $ = (id) => document.getElementById(id);
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
const SVG_NS = 'http://www.w3.org/2000/svg';
const TABS = ['spaces', 'history', 'bookmarks', 'downloads', 'routing', 'extensions'];
const CONFIRM_MS = 4000;
const DEBOUNCE_MS = 120;
const MAX_SPACES = 12;
const HISTORY_MAX = 250;
const HEX_RE = /^#[0-9a-f]{6}$/i;
const CONTRAST_FLOOR = (window.assTheme && assTheme.CONTRAST_FLOOR) || 7.5;
const SEVEN_DAYS_MS = 7 * 24 * 60 * 60 * 1000;
const prefersReducedMotion = () => matchMedia('(prefers-reduced-motion: reduce)').matches;
const numFmt = new Intl.NumberFormat();
const decFmt = new Intl.NumberFormat(undefined, { minimumFractionDigits: 1, maximumFractionDigits: 1 });
const pluralRules = new Intl.PluralRules();
const graphemeSeg = typeof Intl !== 'undefined' && Intl.Segmenter
  ? new Intl.Segmenter(undefined, { granularity: 'grapheme' })
  : null;
const fmtNum = (n) => numFmt.format(Number.isFinite(n) ? n : 0);
const plural = (n, one, other) => fmtNum(n) + ' ' + (pluralRules.select(n) === 'one' ? one : other);
const graphemes = (text) => (graphemeSeg ? Array.from(graphemeSeg.segment(text), (s) => s.segment) : Array.from(text));
const fmtDate = (ms) => {
  if (!Number.isFinite(ms) || ms <= 0) return '';
  const d = new Date(ms);
  const sameYear = d.getFullYear() === new Date().getFullYear();
  return new Intl.DateTimeFormat(undefined, {
    month: 'short',
    day: 'numeric',
    ...(sameYear ? {} : { year: 'numeric' }),
  }).format(d);
};
function splitFileName(filename) {
  const g = graphemes(filename);
  if (g.length <= 14) return [filename, ''];
  const dot = filename.lastIndexOf('.');
  const extLen = dot > 0 && dot < filename.length - 1 ? graphemes(filename.slice(dot)).length : 0;
  const tailCount = extLen > 0 && extLen <= 9
    ? Math.min(Math.floor(g.length / 2), extLen + 5)
    : Math.min(10, Math.floor(g.length / 3));
  if (tailCount <= 0 || tailCount >= g.length) return [filename, ''];
  return [g.slice(0, g.length - tailCount).join(''), g.slice(g.length - tailCount).join('')];
}

if (!live) {
  const tone = params.get('tone');
  if (tone === 'light' || tone === 'dark') {
    document.documentElement.dataset.polarity = tone;
    assTheme.apply({ ...assTheme.DEFAULT, tone });
  }
}

const getDotArt = () => window.AssDotArt || dotArtMod || {};
const FALLBACK_ART_CATALOG = [
  { id: 'mark', label: 'ass Mark' },
  { id: 'topo', label: 'Topo' },
  { id: 'orbital', label: 'Orbital' },
  { id: 'waves', label: 'Waves' },
  { id: 'grid', label: 'Grid' },
  { id: 'constellation', label: 'Constellation' },
  { id: 'dunes', label: 'Dunes' },
  { id: 'helix', label: 'Helix' },
  { id: 'moire', label: 'Moiré' },
  { id: 'prism', label: 'Prism' },
  { id: 'radar', label: 'Radar' },
  { id: 'ripple', label: 'Ripple' },
  { id: 'horizon', label: 'Horizon' },
  { id: 'lissajous', label: 'Lissajous' },
  { id: 'spiral', label: 'Spiral' },
  { id: 'aurora', label: 'Aurora' },
  { id: 'caustics', label: 'Caustics' },
  { id: 'eclipse', label: 'Eclipse' },
  { id: 'pendulum', label: 'Pendulum' },
  { id: 'vortex', label: 'Vortex' },
  { id: 'flock', label: 'Flock' },
  { id: 'quasicrystal', label: 'Quasicrystal' },
  { id: 'rings', label: 'Rings' },
  { id: 'turing', label: 'Turing' },
  { id: 'rain', label: 'Rain' },
  { id: 'none', label: 'Minimal' },
];
const getArtCatalog = () => {
  const art = getDotArt();
  return Array.isArray(art.ART_CATALOG) && art.ART_CATALOG.length ? art.ART_CATALOG : FALLBACK_ART_CATALOG;
};

function applyScopedFallback(node, ink, ground, artInk, button) {
  const isLight = assTheme.lum(ground) > 0.4;
  const s = node.style;
  s.setProperty('--ink', ink);
  s.setProperty('--ground', ground);
  if (artInk) s.setProperty('--art-ink', artInk);
  else s.removeProperty('--art-ink');
  if (button) {
    s.setProperty('--btn-bg', button);
    s.setProperty('--btn-ink', assTheme.lum(button) > 0.36 ? '#0a0a0a' : '#ffffff');
  } else {
    s.removeProperty('--btn-bg');
    s.removeProperty('--btn-ink');
  }
  s.setProperty('--radius', assTheme.current.radius + 'px');
  s.setProperty('--hover', 'color-mix(in srgb, ' + ink + ' 6%, transparent)');
  s.setProperty('--active', 'color-mix(in srgb, ' + ink + ' 10%, transparent)');
  s.setProperty('--line', 'color-mix(in srgb, ' + ink + ' 12%, transparent)');
  s.setProperty('--tint', 'color-mix(in srgb, ' + ink + ' 18%, transparent)');
  s.setProperty('--muted', 'color-mix(in srgb, ' + ink + ' 64%, ' + ground + ')');
  if (isLight) {
    s.setProperty('--chrome', 'color-mix(in srgb, ' + ink + ' 5%, ' + ground + ')');
    s.setProperty('--page', ground);
    s.setProperty('--raised', ground);
    s.setProperty('--elev', '0 0 0 1px color-mix(in srgb, ' + ink + ' 7%, transparent), 0 1px 2px -1px color-mix(in srgb, ' + ink + ' 8%, transparent), 0 2px 6px color-mix(in srgb, ' + ink + ' 5%, transparent)');
    s.setProperty('--pop', '0 0 0 1px color-mix(in srgb, ' + ink + ' 9%, transparent), 0 10px 28px -10px color-mix(in srgb, ' + ink + ' 22%, transparent)');
    s.setProperty('color-scheme', 'light');
  } else {
    s.setProperty('--chrome', ground);
    s.setProperty('--page', 'color-mix(in srgb, ' + ink + ' 6%, ' + ground + ')');
    s.setProperty('--raised', 'color-mix(in srgb, ' + ink + ' 11%, ' + ground + ')');
    s.setProperty('--elev', '0 0 0 1px color-mix(in srgb, ' + ink + ' 9%, transparent)');
    s.setProperty('--pop', '0 0 0 1px color-mix(in srgb, ' + ink + ' 15%, transparent)');
    s.setProperty('color-scheme', 'dark');
  }
}

function applyScopedTheme(node, colors) {
  if (!colors || !HEX_RE.test(colors.ink || '') || !HEX_RE.test(colors.ground || '')) return;
  const ink = colors.ink.toLowerCase();
  const ground = colors.ground.toLowerCase();
  const artInk = HEX_RE.test(colors.artInk || '') ? colors.artInk.toLowerCase() : null;
  const button = HEX_RE.test(colors.button || '') ? colors.button.toLowerCase() : null;
  if (typeof assTheme.applyScoped === 'function') {
    const colorObj = { ink, ground };
    if (artInk) colorObj.artInk = artInk;
    if (button) colorObj.button = button;
    assTheme.applyScoped(node, {
      ...assTheme.DEFAULT,
      ...assTheme.current,
      colors: colorObj,
    });
    return;
  }
  applyScopedFallback(node, ink, ground, artInk, button);
}

function clearScopedTheme(node) {
  const s = node.style;
  for (const prop of ['--ink', '--ground', '--art-ink', '--btn-bg', '--btn-ink', '--chrome', '--page', '--raised', '--hover', '--active', '--line', '--tint', '--muted', '--radius', '--elev', '--pop', 'color-scheme']) {
    s.removeProperty(prop);
  }
}

  // ---- Helpers ---------------------------------------------------------------
  const str = (v, fallback = '') => (typeof v === 'string' ? v : fallback);
  const num = (v) => (Number.isFinite(v) ? v : 0);
  const isWeb = (url) => /^https?:\/\//i.test(url);
  const canOpenInSpace = (url) => /^(https?|file):\/\//i.test(url);

  const el = (tag, className, text) => {
    const n = document.createElement(tag);
    if (className) n.className = className;
    if (text !== undefined) n.textContent = text;
    return n;
  };
  const button = (className, text) => {
    const b = el('button', className, text);
    b.type = 'button';
    return b;
  };

  // Kubai Line icons via `window.assIcons`.
  function svg(name, opts) {
    return window.assIcons.create(name || 'circle', opts);
  }
  const ICON = {
    close: 'x',
    minus: 'minus',
    arrow: 'chevron-right',
    file: 'file',
    warn: 'triangle-alert',
    pin: 'pin',
    peek: 'eye',
    copy: 'copy',
    open: 'external-link',
    trash: 'trash',
    clock: 'clock',
    bookmark: 'bookmark',
    download: 'download',
    plus: 'plus',
    folderOpen: 'folder-open',
    more: 'more-horizontal',
    play: 'play',
    check: 'check',
    doc: 'file-text',
    audio: 'music',
    image: 'camera',
    code: 'code',
    archive: 'layers',
  };

  const SPACE_THEMES = [
    ['inherit', 'Inherit', null],
    ['mono-dark', 'Ink', ['#ffffff', '#000000']],
    ['mono-light', 'Paper', ['#000000', '#ffffff']],
    ['blueprint', 'Blueprint', ['#eef4ff', '#0a1628']],
    ['signal', 'Signal', ['#ff8a6a', '#09090b']],
    ['moss', 'Moss', ['#ddf3e4', '#0d1b14']],
    ['paper', 'Warm Paper', ['#1a1714', '#f5efe6']],
    ['graphite', 'Graphite', ['#f2f2f3', '#141416']],
    ['espresso', 'Espresso', ['#f5e9dc', '#17110d']],
    ['cobalt', 'Cobalt', ['#0a1933', '#edf3ff']],
    ['terminal', 'Terminal', ['#7cff9b', '#07110a']],
    ['plum', 'Plum', ['#f7ebf9', '#180e1c']],
    ['custom', 'Custom', null],
  ];
  const SPACE_THEME_MAP = new Map(SPACE_THEMES.map(([id, label, pair]) => [id, { id, label, pair }]));

  // The 36 Space icons backed by vendored MIT Kubai Line icons, matching
  // webui/chrome/chrome.js, webui/popover/popover.js, and webui/cmdk/cmdk.js.
  const SPACE_ICON_LIST = [
    ['circle', 'Circle', 'circle'],
    ['briefcase', 'Briefcase', 'briefcase'],
    ['sparkle', 'Sparkle', 'asterisk'],
    ['code', 'Code', 'code'],
    ['book', 'Book', 'book-open'],
    ['globe', 'Globe', 'globe'],
    ['layers', 'Layers', 'layers'],
    ['terminal', 'Terminal', 'terminal'],
    ['compass', 'Compass', 'compass'],
    ['flame', 'Flame', 'flame'],
    ['star', 'Star', 'star'],
    ['folder', 'Folder', 'folder'],
    ['home', 'Home', 'home'],
    ['heart', 'Heart', 'heart'],
    ['bolt', 'Bolt', 'zap'],
    ['music', 'Music', 'music'],
    ['camera', 'Camera', 'camera'],
    ['pen', 'Pen', 'pen'],
    ['shield', 'Shield', 'shield'],
    ['rocket', 'Rocket', 'rocket'],
    ['leaf', 'Leaf', 'leaf'],
    ['sun', 'Sun', 'sun'],
    ['moon', 'Moon', 'moon'],
    ['cloud', 'Cloud', 'cloud'],
    ['coffee', 'Coffee', 'coffee'],
    ['cube', 'Cube', 'cube'],
    ['cpu', 'Chip', 'cpu'],
    ['database', 'Database', 'database'],
    ['mail', 'Mail', 'mail'],
    ['message', 'Message', 'message-square'],
    ['chart', 'Chart', 'chart-bar'],
    ['calendar', 'Calendar', 'calendar'],
    ['clock', 'Clock', 'clock'],
    ['lock', 'Lock', 'lock'],
    ['map', 'Map', 'map'],
    ['wand', 'Wand', 'feather'],
  ];
  const SPACE_ICONS = new Map(SPACE_ICON_LIST.map(([id, , k]) => [id, k]));
  const SPACE_ICON_ALIASES = { spark: 'sparkle' };

  function letterOf(text) {
    const base = str(text).replace(/^[a-z]+:\/\//i, '').replace(/^www\./i, '');
    const ch = graphemes(base).find((g) => /\p{L}|\p{N}/u.test(g));
    return (ch || '?').toLocaleUpperCase();
  }

  function pill(text, cls) {
    const p = el('span', 'lib-pill' + (cls ? ' ' + cls : ''));
    const label = el('span', '', text);
    label.setAttribute('dir', 'auto');
    p.append(label);
    p.title = text;
    return p;
  }

  function bindScrollFades(scroller, target = scroller, opts = { vertical: true, horizontal: false }) {
    if (!scroller || !target || scroller._fadeBound) return;
    scroller._fadeBound = true;
    const update = () => {
      if (opts.vertical) {
        target.dataset.canScrollTop = String(scroller.scrollTop > 2);
        target.dataset.canScrollBottom = String(scroller.scrollTop + scroller.clientHeight < scroller.scrollHeight - 2);
      }
      if (opts.horizontal) {
        target.dataset.canScrollLeft = String(scroller.scrollLeft > 2);
        target.dataset.canScrollRight = String(scroller.scrollLeft + scroller.clientWidth < scroller.scrollWidth - 2);
      }
    };
    scroller._updateScrollFades = update;
    scroller.addEventListener('scroll', update, { passive: true });
    if (typeof ResizeObserver === 'function') new ResizeObserver(update).observe(scroller);
    requestAnimationFrame(update);
  }
  const updateScrollFades = (scroller) => {
    if (scroller && scroller._updateScrollFades) scroller._updateScrollFades();
  };

  // A site icon chip: the first image that loads of `sources` (a data: icon,
  // then chrome://favicon2 at 2x), over the site's letter. `size` is '',
  // 'small' or 'large'.
  function chip(sources, letter, size) {
    const c = el('span', 'lib-chip' + (size ? ' ' + size : ''));
    c.setAttribute('aria-hidden', 'true');
    c.append(document.createTextNode(letter));
    const list = (Array.isArray(sources) ? sources : [])
      .filter((s) => typeof s === 'string' && (s.startsWith('data:image/') || s.startsWith('chrome://favicon2/')));
    const next = () => {
      const src = list.shift();
      if (!src) {
        c.classList.remove('has-img');
        return;
      }
      const img = el('img');
      img.alt = '';
      img.decoding = 'async';
      img.width = 16;
      img.height = 16;
      img.addEventListener('load', () => c.classList.add('has-img'), { once: true });
      img.addEventListener('error', () => {
        c.classList.remove('has-img');
        img.remove();
        next();
      }, { once: true });
      c.classList.remove('has-img');
      c.append(img);
      img.src = src;
    };
    next();
    return c;
  }

  // A file's type badge: its extension, or a page outline.
  function badge(filename, size) {
    const dot = filename.lastIndexOf('.');
    const ext = dot > 0 && dot < filename.length - 1 ? filename.slice(dot + 1) : '';
    const b = el('span', 'lib-chip lib-badge' + (size ? ' ' + size : ''));
    b.setAttribute('aria-hidden', 'true');
    if (/^[a-z0-9]{1,4}$/i.test(ext)) b.textContent = ext.toUpperCase();
    else b.append(svg(ICON.file));
    return b;
  }

  // Rebuilds `container` with `nodes`, keeping the keyboard on the control
  // with the same data-key if it is still there, and the scroll position of
  // `scroller` (emptying the container would otherwise reset it).
  function replaceKeepingFocus(container, nodes, scroller) {
    const active = document.activeElement;
    const key = active && container.contains(active) ? active.dataset.key : '';
    const top = scroller ? scroller.scrollTop : 0;
    const left = scroller ? scroller.scrollLeft : 0;
    container.replaceChildren(...nodes);
    if (scroller) {
      scroller.scrollTop = top;
      scroller.scrollLeft = left;
    }
    if (!key) return;
    const again = [...container.querySelectorAll('[data-key]')].find((n) => n.dataset.key === key);
    if (again) again.focus({ preventScroll: true });
  }

  function showEmpty(prefix, title, text) {
    const box = $(prefix + '-empty');
    box.hidden = !title;
    const t = $(prefix + '-empty-title');
    t.setAttribute('dir', 'auto');
    t.textContent = title || '';
    const p = $(prefix + '-empty-text');
    p.textContent = text || '';
    p.hidden = !text;
  }

  function setCount(id, text) {
    const n = $(id);
    n.hidden = !text;
    n.textContent = text || '';
  }

  // A filter row under the search field, opened by its toggle button (interruptible collapse).
  function wireTools(opener, panel) {
    let closeTimer = 0;
    const close = () => {
      if (panel.dataset.open !== 'true' && panel.hidden) return false;
      clearTimeout(closeTimer);
      closeTimer = 0;
      panel.dataset.open = 'false';
      opener.setAttribute('aria-expanded', 'false');
      const finish = () => {
        clearTimeout(closeTimer);
        closeTimer = 0;
        panel.removeEventListener('transitionend', onEnd);
        if (panel.dataset.open !== 'true') panel.hidden = true;
      };
      const onEnd = (ev) => {
        if (ev.target === panel && ev.propertyName === 'grid-template-rows') finish();
      };
      panel.addEventListener('transitionend', onEnd);
      closeTimer = setTimeout(finish, prefersReducedMotion() ? 160 : 260);
      return true;
    };
    opener.addEventListener('click', () => {
      if (panel.dataset.open === 'true') return close();
      clearTimeout(closeTimer);
      closeTimer = 0;
      const wasHidden = panel.hidden;
      panel.hidden = false;
      if (wasHidden) {
        panel.dataset.open = 'false';
        panel.getBoundingClientRect();
      }
      panel.dataset.open = 'true';
      opener.setAttribute('aria-expanded', 'true');
      return true;
    });
    return close;
  }

  // ---- Status chip ------------------------------------------------------------
  const status = $('status');
  let statusTimer = 0;
  function setStatus(state, text) {
    clearTimeout(statusTimer);
    status.hidden = false;
    status.dataset.state = state;
    status.textContent = text;
    status.title = text;
    if (state !== 'error' && state !== 'saving') statusTimer = setTimeout(() => (status.hidden = true), 1800);
  }
  const failed = (what, reason) => setStatus('error', what + ': ' + String(reason));
  const preview = (what) => setStatus('preview', 'Preview only · ' + what);

  // ---- Sample data for the standalone preview ---------------------------------
  // Samples carry no icons: chrome://favicon2 does not load outside ass, and
  // rows then show their letter, as they do for a site without one.
  const hostOf = (url) => {
    try {
      return new URL(url).hostname.replace(/^www\./, '');
    } catch (_) {
      return '';
    }
  };
  let sampleIndex = 0;
  const sampleTab = (title, url, extra = {}) => ({
    index: sampleIndex++, title, url, host: hostOf(url), pinned: false, active: false, ...extra,
  });
  const SAMPLE_SPACES = {
    isPrivate: false,
    activeSpaceId: 'work',
    profiles: ['Personal', 'Work'],
    routingRules: [
      { id: 'atc_1', pattern: '*://github.com/*', spaceId: 'work', enabled: true },
      { id: 'atc_2', pattern: '*://linear.app/*', spaceId: 'work', enabled: true },
    ],
    routingDefaultTarget: 'little_ass',
    spaces: [
      { id: 'personal', name: 'Personal', icon: 'circle', profileLabel: 'Personal', themeId: 'inherit', startArt: { style: 'constellation', motion: 'gentle' }, tabs: [
        sampleTab('Inbox', 'https://mail.example.com/inbox', { pinned: true }),
        sampleTab('Calendar', 'https://calendar.example.com/', { pinned: true }),
        sampleTab('Hacker News', 'https://news.ycombinator.com/'),
        sampleTab('10-day forecast — Weather', 'https://weather.com/weather/tenday/'),
        sampleTab('The Rust Programming Language', 'https://doc.rust-lang.org/book/'),
      ] },
      { id: 'work', name: 'Work', icon: 'briefcase', profileLabel: 'Work', themeId: 'blueprint', ink: '#eef4ff', ground: '#0a1628', startArt: { style: 'grid', motion: 'gentle' }, tabs: [
        sampleTab('Pull requests · ass-browser/ass', 'https://github.com/ass-browser/ass/pulls', { pinned: true }),
        sampleTab('Linear — Inbox', 'https://linear.app/ass/inbox', { pinned: true }),
        sampleTab('Chromium Code Search', 'https://source.chromium.org/chromium/chromium/src', { active: true }),
        sampleTab('views::Widget class reference', 'https://chromium.googlesource.com/chromium/src/+/main/ui/views/widget/'),
        sampleTab('CSS color-mix() — MDN', 'https://developer.mozilla.org/en-US/docs/Web/CSS/color_value/color-mix'),
        sampleTab('Trusted Types — web.dev', 'https://web.dev/articles/trusted-types'),
        sampleTab('Figma — ass shell UI', 'https://www.figma.com/design/ass-shell'),
      ] },
      { id: 'research', name: 'Research', icon: 'spark', profileLabel: 'Personal', themeId: 'moss', ink: '#ddf3e4', ground: '#0d1b14', startArt: { style: 'orbital', motion: 'gentle' }, tabs: [
        sampleTab('Apple Human Interface Guidelines', 'https://developer.apple.com/design/human-interface-guidelines/'),
        sampleTab('docs.rs — tokio', 'https://docs.rs/tokio/latest/tokio/'),
      ] },
      { id: 'reading', name: 'Reading', icon: 'book', profileLabel: 'Personal', themeId: 'paper', ink: '#1a1714', ground: '#f5efe6', startArt: { style: 'dunes', motion: 'gentle' }, tabs: [] },
    ],
  };
  const sampleVisit = (group, timeLabel, title, url, extra = {}) => ({
    url, title, host: hostOf(url), group, timeLabel,
    dateLabel: { today: 'Today', yesterday: 'Yesterday' }[group] || extra.dateLabel || '',
    groupLabel: '', visitCount: 1, ...extra,
  });
  const NOW = Date.now();
  const HOUR_MS = 3600000;
  const DAY_MS = 86400000;
  const SAMPLE_HISTORY = [
    sampleVisit('today', '5:18 AM', 'Pull requests · ass-browser/ass', 'https://github.com/ass-browser/ass/pulls', { visitTimeMs: NOW - 1 * HOUR_MS }),
    sampleVisit('today', '5:02 AM', 'CSS color-mix() — MDN', 'https://developer.mozilla.org/en-US/docs/Web/CSS/color_value/color-mix', { visitTimeMs: NOW - 2 * HOUR_MS }),
    sampleVisit('today', '4:47 AM', 'Trusted Types — web.dev', 'https://web.dev/articles/trusted-types', { visitTimeMs: NOW - 3 * HOUR_MS }),
    sampleVisit('today', '4:31 AM', 'Linear — Inbox', 'https://linear.app/ass/inbox', { visitTimeMs: NOW - 4 * HOUR_MS }),
    sampleVisit('yesterday', '11:58 PM', 'The Rust Programming Language', 'https://doc.rust-lang.org/book/', { visitTimeMs: NOW - DAY_MS }),
    sampleVisit('yesterday', '9:40 PM', 'Hacker News', 'https://news.ycombinator.com/', { visitTimeMs: NOW - DAY_MS - 2 * HOUR_MS }),
    sampleVisit('yesterday', '2:03 PM', '', 'https://example.com/untitled', { visitTimeMs: NOW - DAY_MS - 5 * HOUR_MS }),
    sampleVisit('earlier', '8:22 PM', 'Apple Human Interface Guidelines', 'https://developer.apple.com/design/human-interface-guidelines/', { dateLabel: '9 days ago', visitTimeMs: NOW - 9 * DAY_MS }),
    sampleVisit('earlier', '10:44 AM', 'Figma — ass shell UI', 'https://www.figma.com/design/ass-shell', { dateLabel: '12 days ago', visitTimeMs: NOW - 12 * DAY_MS }),
  ];
  const MB = 1e6;
  const SAMPLE_DOWNLOADS = [
    { id: 1, filename: 'Docker.dmg', url: 'https://desktop.docker.com/mac/main/arm64/Docker.dmg', sourceUrl: 'https://www.docker.com/products/docker-desktop/', mimeType: 'application/x-apple-diskimage', ext: 'dmg', state: 'in_progress', receivedBytes: 31.2 * MB, totalBytes: 84.2 * MB, speedBytesPerSec: 1.4 * MB, timeLabel: '5:21 AM', dateLabel: 'Today', startTimeMs: NOW - 120000 },
    { id: 2, filename: 'design-assets-v4.zip', url: 'https://www.figma.com/exports/design-assets-v4.zip', sourceUrl: 'https://www.figma.com/', mimeType: 'application/zip', ext: 'zip', state: 'paused', receivedBytes: 38.5 * MB, totalBytes: 121 * MB, canResume: true, timeLabel: '5:12 AM', dateLabel: 'Today', startTimeMs: NOW - 900000 },
    { id: 3, filename: 'Rust Programming Language (2nd ed).pdf', url: 'https://doc.rust-lang.org/book/book.pdf', sourceUrl: 'https://doc.rust-lang.org/book/', mimeType: 'application/pdf', ext: 'pdf', state: 'complete', receivedBytes: 6.3 * MB, totalBytes: 6.3 * MB, canOpen: true, canShowInFolder: true, timeLabel: '5:18 AM', dateLabel: 'Today', startTimeMs: NOW - 1800000 },
    { id: 4, filename: 'ambient-session-mix.mp3', url: 'https://media.example.com/tracks/ambient-session-mix.mp3', sourceUrl: 'https://media.example.com/', mimeType: 'audio/mpeg', ext: 'mp3', state: 'complete', receivedBytes: 9.4 * MB, totalBytes: 9.4 * MB, canOpen: true, canShowInFolder: true, timeLabel: '4:40 AM', dateLabel: 'Today', startTimeMs: NOW - 3600000 },
    { id: 5, filename: 'screenshot-dark-2x.png', url: 'https://github.com/ass-browser/ass/raw/main/design/screenshot-dark-2x.png', sourceUrl: 'https://github.com/ass-browser/ass', mimeType: 'image/png', ext: 'png', state: 'complete', receivedBytes: 842000, totalBytes: 842000, canOpen: true, canShowInFolder: true, timeLabel: '4:02 AM', dateLabel: 'Today', startTimeMs: NOW - 5400000 },
    { id: 6, filename: 'quarterly-report.xlsx', url: 'https://drive.example.com/files/quarterly-report.xlsx', sourceUrl: 'https://drive.example.com/', mimeType: 'application/vnd.ms-excel', ext: 'xlsx', state: 'complete', receivedBytes: 214000, totalBytes: 214000, fileExternallyRemoved: true, exists: false, timeLabel: '3:55 AM', dateLabel: 'Today', startTimeMs: NOW - 6400000 },
    { id: 7, filename: 'installer-helper.pkg', url: 'http://files.example-mirror.net/installer-helper.pkg', sourceUrl: 'http://files.example-mirror.net/', mimeType: 'application/octet-stream', ext: 'pkg', state: 'complete', receivedBytes: 2.1 * MB, totalBytes: 2.1 * MB, canOpen: true, canShowInFolder: true, isDangerous: true, dangerLabel: 'This file may harm your Mac', timeLabel: '3:47 AM', dateLabel: 'Today', startTimeMs: NOW - 7200000 },
    { id: 8, filename: 'node-v24.1.0.pkg', url: 'https://nodejs.org/dist/v24.1.0/node-v24.1.0.pkg', sourceUrl: 'https://nodejs.org/en/download', mimeType: 'application/octet-stream', ext: 'pkg', state: 'interrupted', receivedBytes: 41 * MB, totalBytes: 76 * MB, canResume: true, interruptReason: 'Network error', timeLabel: '7:30 PM', dateLabel: 'Yesterday', startTimeMs: NOW - DAY_MS },
    { id: 9, filename: 'readme-notes.bin', url: 'https://example.org/files/readme-notes.bin', sourceUrl: 'https://example.org/', mimeType: 'application/octet-stream', ext: 'bin', state: 'cancelled', receivedBytes: 120 * MB, totalBytes: 580 * MB, timeLabel: '10 days ago', dateLabel: '10 days ago', startTimeMs: NOW - 10 * DAY_MS },
  ].map((d) => ({ host: hostOf(d.url), exists: d.fileExternallyRemoved !== true, percent: d.totalBytes > 0 ? Math.round((d.receivedBytes / d.totalBytes) * 100) : -1, ...d }));
  const SAMPLE_EXTENSIONS = [
    { id: 'aeblfdkhhhdcdjpifhhbdiojplfjncoa', name: '1Password – Password Manager', shortName: '1Password', version: '8.11.16.27', description: 'Sign in to sites, generate passwords and store secure information.', enabled: true, pinned: true, mayDisable: true },
    { id: 'ddkjiahejlhfcafbddmgiahcphecmpfh', name: 'uBlock Origin Lite', shortName: 'uBlock Origin Lite', version: '2025.1124.1530', description: 'A permission-less content blocker. Blocks ads, trackers, miners and more.', enabled: true, pinned: false, mayDisable: true },
    { id: 'fmkadmapgofadopljbjfkapdkoienihi', name: 'React Developer Tools', shortName: 'React DevTools', version: '6.1.5', description: 'Adds React debugging tools to the Chrome Developer Tools.', enabled: false, pinned: false, mayDisable: true },
  ];
  const sampleMark = (id, title, url, folder) => ({ id, title, url, host: hostOf(url), folder });
  const SAMPLE_BOOKMARKS = [
    sampleMark('11', 'Chromium Code Search', 'https://source.chromium.org/chromium/chromium/src', 'Engineering'),
    sampleMark('12', 'The Rust Programming Language', 'https://doc.rust-lang.org/book/', 'Engineering'),
    sampleMark('13', 'Apple Human Interface Guidelines', 'https://developer.apple.com/design/human-interface-guidelines/', 'Design'),
    sampleMark('14', 'Hacker News', 'https://news.ycombinator.com/', 'Bookmarks bar'),
    sampleMark('15', 'MDN Web Docs', 'https://developer.mozilla.org/', 'Bookmarks bar'),
  ];

  // ---- Address actions shared by every detail pane ------------------------------
  // The last Spaces snapshot, for the "Open in Space" pickers.
  let currentSpaces = null;
  const spaceName = (id) => {
    const s = currentSpaces && currentSpaces.spaces.find((x) => x.id === id);
    return s ? s.name : id;
  };

  function peek(url, spaceId) {
    if (!isWeb(url)) return;
    if (!live) {
      preview('opens in Peek');
      return;
    }
    chrome.send('ass.library.peekUrl', [spaceId ? { url, spaceId } : { url }]);
  }

  function openInSpace(url, spaceId) {
    if (!canOpenInSpace(url) || !spaceId) return;
    if (!live) {
      preview('opens in ' + spaceName(spaceId));
      return;
    }
    chrome.send('ass.library.openUrlInSpace', [{ url, spaceId, newTab: true }]);
  }

  function copyUrl(url) {
    const clip = navigator.clipboard;
    if (!url || !clip || typeof clip.writeText !== 'function') {
      failed('Not copied', 'no clipboard');
      return;
    }
    clip.writeText(url).then(
      () => setStatus('saved', 'Address copied'),
      (reason) => failed('Not copied', reason && reason.message ? reason.message : reason),
    );
  }

  function fillSpaceSelect(sel) {
    const snap = currentSpaces && !currentSpaces.isPrivate ? currentSpaces : null;
    const spaces = snap ? snap.spaces : [];
    const keep = sel.value;
    sel.replaceChildren(...spaces.map((s) => {
      const o = el('option', '', s.active ? s.name + ' (current)' : s.name);
      o.value = s.id;
      return o;
    }));
    const ids = spaces.map((s) => s.id);
    if (ids.includes(keep)) sel.value = keep;
    else if (snap && ids.includes(snap.activeSpaceId)) sel.value = snap.activeSpaceId;
  }

  function refreshSpaceSelects() {
    for (const sel of document.querySelectorAll('select.lib-space-select')) {
      fillSpaceSelect(sel);
      if (sel._sync) sel._sync();
    }
  }

  const actionButton = (label, iconName, onClick, solid) => {
    const b = button('sh-btn' + (solid ? ' solid' : ''));
    if (iconName) b.append(svg(iconName, { stroke: 2, trigger: 'parent' }));
    b.append(document.createTextNode(label));
    b.addEventListener('click', onClick);
    return b;
  };

  // The calm card on the right: icon tile, title, host, then the parts.
  function detailCard(iconNode, title, host) {
    const root = el('article', 'lib-card');
    const head = el('header', 'lib-card-head');
    const id = el('div', 'lib-card-id');
    const t = el('h2', 'lib-card-title', title);
    t.setAttribute('dir', 'auto');
    if (title) t.title = title;
    const h = el('p', 'lib-card-host', host);
    h.setAttribute('dir', 'auto');
    if (host) h.title = host;
    h.hidden = !host;
    id.append(t, h);
    head.append(iconNode, id);
    root.append(head);
    return { root, title: t, host: h };
  }

  function urlBox(url) {
    const b = el('div', 'lib-url', url);
    b.setAttribute('dir', 'ltr');
    b.setAttribute('role', 'note');
    b.setAttribute('aria-label', 'Address');
    b.hidden = !url;
    return b;
  }

  function factList(rows) {
    const dl = el('dl', 'lib-facts');
    const dd = {};
    for (const [key, label, value] of rows) {
      const dt = el('dt', '', label);
      const d = el('dd', 'num', value);
      d.setAttribute('dir', 'auto');
      dd[key] = { dt, dd: d };
      dl.append(dt, d);
    }
    return { dl, dd };
  }
  const setFact = (f, key, value) => {
    f.dd[key].dd.textContent = value;
    f.dd[key].dt.hidden = f.dd[key].dd.hidden = !value;
  };

  // "Open in Space": a picker of this window's Spaces and a button.
  function spaceRow(getUrl) {
    const row = el('div', 'lib-card-space');
    const sel = el('select', 'sh-input lib-select lib-space-select');
    sel.setAttribute('aria-label', 'Space to open it in');
    const go = actionButton('Open', ICON.arrow, () => openInSpace(getUrl(), sel.value));
    go.setAttribute('aria-label', 'Open in the chosen Space');
    row.append(el('span', 'lib-card-space-label', 'Open in Space'), sel, go);
    sel._sync = () => {
      const ok = canOpenInSpace(getUrl()) && sel.options.length > 0;
      sel.disabled = go.disabled = !ok;
      go.title = ok ? '' : sel.options.length ? 'This address cannot open in a Space.' : 'No Spaces in this window.';
    };
    fillSpaceSelect(sel);
    sel._sync();
    return row;
  }

  function detailEmpty(parts, title, text) {
    const box = el('div', 'lib-detail-empty');
    box.append(svg(parts), el('h2', '', title));
    if (text) box.append(el('p', 'sh-dim', text));
    return box;
  }

  // ---- Lists with a selection (History, Bookmarks, Downloads) ------------------
  // One option is selected and shown on the right. Up, Down, Home and End move
  // the selection; Enter, a double-click, Cmd-click or a middle click open it.
  function option(key, chipNode, name, sub, end) {
    const o = button('lib-item');
    o.setAttribute('role', 'option');
    o.setAttribute('aria-selected', 'false');
    o.tabIndex = -1;
    o.dataset.item = key;
    o.dataset.key = 'opt:' + key;
    const text = el('span', 'lib-text');
    const nameEl = el('span', 'lib-name', name);
    nameEl.setAttribute('dir', 'auto');
    const subEl = el('span', 'lib-sub', sub);
    subEl.setAttribute('dir', 'auto');
    text.append(nameEl, subEl);
    o.append(chipNode, text);
    if (end) o.append(end);
    return o;
  }

  function optionGroup(id, label, nodes) {
    const g = el('div', 'lib-group');
    g.setAttribute('role', 'group');
    const head = el('div', 'lib-group-head');
    head.setAttribute('aria-hidden', 'true');
    const h = el('h2', '', label);
    h.id = id;
    h.setAttribute('dir', 'auto');
    g.setAttribute('aria-labelledby', id);
    head.append(h, el('span', 'lib-group-n num', fmtNum(nodes.length)));
    const box = el('div', 'lib-options');
    box.append(...nodes);
    g.append(head, box);
    return g;
  }

  function markSelected(list, key) {
    const all = [...list.querySelectorAll('[role="option"]')];
    let any = false;
    for (const o of all) {
      const on = o.dataset.item === key;
      any = any || on;
      o.classList.toggle('is-selected', on);
      o.setAttribute('aria-selected', String(on));
      o.tabIndex = on ? 0 : -1;
    }
    if (!any && all[0]) all[0].tabIndex = 0;
  }

  function focusSelected(list) {
    const o = list.querySelector('[role="option"][aria-selected="true"]') || list.querySelector('[role="option"]');
    if (o) o.focus();
  }

  function wireListbox(list, select, open) {
    const at = (e) => {
      const o = e.target.closest && e.target.closest('[role="option"]');
      return o && list.contains(o) ? o : null;
    };
    const isInnerAct = (e) => Boolean(e.target.closest && e.target.closest('.lib-dl-act'));
    list.addEventListener('click', (e) => {
      if (isInnerAct(e)) return;
      if (list._suppressClickUntil && performance.now() < list._suppressClickUntil) return;
      const o = at(e);
      if (!o) return;
      select(o.dataset.item, false);
      if (e.metaKey || e.ctrlKey) {
        open(o.dataset.item, true);
      } else if (document.documentElement.dataset.layout === 'drawer') {
        open(o.dataset.item, false);
      }
    });
    list.addEventListener('dblclick', (e) => {
      if (isInnerAct(e) || document.documentElement.dataset.layout === 'drawer') return;
      const o = at(e);
      if (o && !e.metaKey && !e.ctrlKey) open(o.dataset.item, false);
    });
    list.addEventListener('mousedown', (e) => {
      if (e.button === 1 && !isInnerAct(e)) e.preventDefault();
    });
    list.addEventListener('auxclick', (e) => {
      if (isInnerAct(e)) return;
      const o = at(e);
      if (!o || e.button !== 1) return;
      e.preventDefault();
      open(o.dataset.item, true);
    });
    list.addEventListener('keydown', (e) => {
      const opt = e.target.closest && e.target.closest('[role="option"]');
      const all = [...list.querySelectorAll('[role="option"]')];
      const i = opt ? all.indexOf(opt) : -1;
      if (i < 0) return;
      const inAct = e.target !== opt && isInnerAct(e);
      if (inAct) {
        if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
          const acts = [...opt.querySelectorAll('.lib-dl-act:not([hidden]):not(:disabled)')];
          const ai = acts.indexOf(e.target);
          if (ai >= 0 && acts.length > 1) {
            e.preventDefault();
            const dir = (getComputedStyle(opt).direction === 'rtl' ? -1 : 1) * (e.key === 'ArrowRight' ? 1 : -1);
            acts[(ai + dir + acts.length) % acts.length].focus();
          }
          return;
        }
        if (e.key === 'Enter' || e.key === ' ') return;
      }
      if (e.key === 'Enter') {
        e.preventDefault();
        open(all[i].dataset.item, e.metaKey || e.ctrlKey);
        return;
      }
      let j = -1;
      if (e.key === 'ArrowDown') j = Math.min(i + 1, all.length - 1);
      else if (e.key === 'ArrowUp') j = Math.max(i - 1, 0);
      else if (e.key === 'Home') j = 0;
      else if (e.key === 'End') j = all.length - 1;
      if (j < 0) return;
      e.preventDefault();
      select(all[j].dataset.item, true);
      all[j].focus();
      all[j].scrollIntoView({ block: 'nearest' });
    });
  }

  // ---- Sections ---------------------------------------------------------------
  // Each section: { load(), escape() -> bool, loaded() -> bool }.
  const sections = {};
  let current = '';

  // ============================================================================
  // Spaces: one column per Space; tabs drag between columns; columns reorder
  // ============================================================================
  sections.spaces = (() => {
    let snap = null;
    let seq = 0;
    let applied = 0;
    let creating = false;
    let previewSnap = JSON.parse(JSON.stringify(SAMPLE_SPACES));
    // The tab or column being dragged, and a snapshot that came meanwhile.
    let tabDrag = null;
    let tabSettling = null;
    let suppressTabClickUntil = 0;
    let colDrag = null;
    let colSettling = null;
    let deferred = null;
    let artFrame = 0;
    let inspectorCloseTimer = 0;
    let draftScrollTimer = 0;
    let draftJustOpened = false;
    const colMap = new Map();
    const board = $('spaces');
    const boardWrap = $('spaces-board-wrap');

    function updateBoardScrollFades() {
      const scrolled = Math.abs(board.scrollLeft);
      const canLeft = scrolled > 2;
      const canRight = scrolled + board.clientWidth < board.scrollWidth - 2;
      board.dataset.canScrollLeft = String(canLeft);
      board.dataset.canScrollRight = String(canRight);
      if (boardWrap) {
        boardWrap.dataset.canScrollLeft = String(canLeft);
        boardWrap.dataset.canScrollRight = String(canRight);
      }
    }
    board.addEventListener('scroll', updateBoardScrollFades, { passive: true });
    if (typeof ResizeObserver === 'function') {
      const boardResizeObserver = new ResizeObserver(updateBoardScrollFades);
      boardResizeObserver.observe(board);
    }
    window.addEventListener('resize', updateBoardScrollFades);

    const inspector = $('space-inspector');
    const form = $('space-form');
    const opener = $('space-new');
    const nameInput = $('space-name');
    const iconsBox = $('space-icons');
    const profilesBox = $('space-profiles');
    const profileNewRow = $('space-profile-new');
    const profileInput = $('space-profile-input');
    const profileAddBtn = $('space-profile-add');
    const profileCancelBtn = $('space-profile-cancel');
    const colorStudioHost = $('space-color-studio');
    let spaceColorStudio = null;
    let studioSyncing = false;
    const artsBox = $('space-arts');
    const err = $('space-error');
    const createBtn = $('space-create');

    const draft = {
      open: false,
      name: 'New Space',
      icon: 'circle',
      profileLabel: 'Personal',
      themeId: 'inherit',
      customInk: '#eef4ff',
      customGround: '#0a1628',
      customArtInk: '',
      customButton: '',
      startArt: { style: 'mark', motion: 'gentle', imageGrid: null },
    };
    let preDraftActiveId = '';
    let localProfiles = [];
    let draftSyncTimer = 0;

    function normalize(res) {
      if (!res || !Array.isArray(res.spaces)) return null;
      if (Number.isFinite(res.swipeSensitivity)) {
        swipeSensitivityPref = Math.max(0.45, Math.min(1.5, res.swipeSensitivity));
      }
      return {
        isPrivate: res.isPrivate === true,
        activeSpaceId: str(res.activeSpaceId),
        pinTree: Array.isArray(res.pinTree) ? res.pinTree : [],
        archivedTabs: Array.isArray(res.archivedTabs) ? res.archivedTabs : [],
        routingRules: Array.isArray(res.routingRules) ? res.routingRules : [],
        routingDefaultTarget: str(res.routingDefaultTarget, 'little_ass'),
        profiles: Array.isArray(res.profiles) ? res.profiles.filter((p) => typeof p === 'string' && p) : [],
        spaces: res.spaces
          .filter((s) => s && typeof s.id === 'string' && s.id)
          .map((s) => {
            const art = s.startArt && typeof s.startArt === 'object' ? s.startArt : null;
            return {
              id: s.id,
              name: str(s.name) || s.id,
              icon: str(s.icon),
              profileLabel: str(s.profileLabel),
              themeId: str(s.themeId, 'inherit'),
              customInk: str(s.customInk),
              customGround: str(s.customGround),
              customArtInk: str(s.customArtInk),
              customButton: str(s.customButton),
              ink: str(s.ink),
              ground: str(s.ground),
              artInk: str(s.artInk),
              button: str(s.button),
              isDraft: s.isDraft === true || s.id === '__draft__',
              active: s.active === true || s.id === res.activeSpaceId,
              startArt: {
                style: art ? str(art.style, 'mark') : 'mark',
                motion: art ? str(art.motion, 'gentle') : 'gentle',
                imageGrid: art && art.imageGrid ? art.imageGrid : null,
              },
              tabs: (Array.isArray(s.tabs) ? s.tabs : [])
                .filter((t) => t && Number.isInteger(t.index))
                .map((t) => ({
                  index: t.index,
                  pinId: str(t.pinId),
                  dormant: t.dormant === true,
                  title: str(t.title) || str(t.host) || str(t.url) || 'Tab',
                  url: str(t.url),
                  host: str(t.host),
                  pinned: t.pinned === true,
                  active: t.active === true,
                  favicon: str(t.favicon),
                  favicon2Url: str(t.favicon2Url),
                })),
            };
          }),
      };
    }

    function resolveSpaceColors(space) {
      if (space.themeId === 'inherit') {
        const cur = assTheme.current;
        if (cur && cur.colors && HEX_RE.test(cur.colors.ink || '') && HEX_RE.test(cur.colors.ground || '')) {
          const out = { ink: cur.colors.ink.toLowerCase(), ground: cur.colors.ground.toLowerCase() };
          if (HEX_RE.test(cur.colors.artInk || '')) out.artInk = cur.colors.artInk.toLowerCase();
          if (HEX_RE.test(cur.colors.button || '')) out.button = cur.colors.button.toLowerCase();
          return out;
        }
        if (cur && cur.tone === 'light') return { ink: '#000000', ground: '#ffffff' };
        if (cur && cur.tone === 'dark') return { ink: '#ffffff', ground: '#000000' };
        return null;
      }
      if (HEX_RE.test(space.ink || '') && HEX_RE.test(space.ground || '')) {
        const out = { ink: space.ink.toLowerCase(), ground: space.ground.toLowerCase() };
        if (HEX_RE.test(space.artInk || '')) out.artInk = space.artInk.toLowerCase();
        if (HEX_RE.test(space.button || '')) out.button = space.button.toLowerCase();
        return out;
      }
      if (space.themeId === 'custom' && HEX_RE.test(space.customInk || '') && HEX_RE.test(space.customGround || '')) {
        const out = { ink: space.customInk.toLowerCase(), ground: space.customGround.toLowerCase() };
        if (HEX_RE.test(space.customArtInk || '')) out.artInk = space.customArtInk.toLowerCase();
        if (HEX_RE.test(space.customButton || '')) out.button = space.customButton.toLowerCase();
        return out;
      }
      const preset = SPACE_THEME_MAP.get(space.themeId);
      if (preset && preset.pair) {
        return { ink: preset.pair[0], ground: preset.pair[1] };
      }
      return null;
    }

    function renderCanvasArt(canvas, space, colors, alpha) {
      if (!canvas || !canvas.isConnected) return;
      const art = getDotArt();
      if (typeof art.renderArt !== 'function') return;
      const rect = canvas.getBoundingClientRect();
      if (rect.width < 1 || rect.height < 1) return;
      const style = (space.startArt && space.startArt.style) || 'mark';
      const t = assTheme.current;
      const ink = style === 'none'
        ? 'none'
        : ((colors && (colors.artInk || colors.ink))
          || getComputedStyle(canvas).getPropertyValue('--art-ink').trim()
          || getComputedStyle(canvas).getPropertyValue('--ink').trim()
          || '#000000');
      const grid = space.startArt && space.startArt.imageGrid ? space.startArt.imageGrid : null;
      const gridKey = grid && typeof grid === 'object'
        ? `${grid.cols || 0}|${grid.rows || 0}|${grid.look || ''}|${grid.contrast ?? ''}|${Boolean(grid.invert)}|${typeof grid.data === 'string' ? grid.data.length : 0}`
        : '';
      const sig = `${style}|${ink}|${alpha}|${t.pattern}|${t.shape}|${t.density}|${gridKey}|${Math.round(rect.width)}x${Math.round(rect.height)}`;
      if (canvas._artSig === sig) return;
      canvas._artSig = sig;
      if (style === 'none') {
        const ctx = canvas.getContext('2d');
        if (ctx) ctx.clearRect(0, 0, canvas.width, canvas.height);
        return;
      }
      art.renderArt(canvas, style, {
        motion: 'still',
        ink,
        pattern: t.pattern,
        shape: t.shape,
        density: t.density,
        alpha,
        imageGrid: grid || undefined,
      });
    }

    function scheduleBoardArt() {
      if (artFrame) cancelAnimationFrame(artFrame);
      artFrame = requestAnimationFrame(() => {
        artFrame = 0;
        if (!snap) return;
        for (const col of board.querySelectorAll('.lib-col:not(.is-col-exiting)')) {
          const rawSpace = snap.spaces.find((s) => s.id === col.dataset.space);
          if (!rawSpace) continue;
          const space = applySpaceOverlayIfDraft(rawSpace);
          const colors = space.isDraft && draft.open ? resolveDraftColors() : resolveSpaceColors(space);
          const headCanvas = col.querySelector('.lib-col-head-art');
          const emptyCanvas = col.querySelector('.lib-col-empty-art');
          if (headCanvas) renderCanvasArt(headCanvas, space, colors, 0.16);
          if (emptyCanvas) renderCanvasArt(emptyCanvas, space, colors, 0.34);
        }
      });
    }

    function commit(next, at) {
      applied = at;
      snap = next;
      currentSpaces = next;
      render();
      refreshSpaceSelects();
      if (sections.routing && sections.routing.sync) sections.routing.sync();
    }

    function adopt(res, at) {
      const next = normalize(res);
      if (!next) return false;
      if (at < applied) return true;
      if ((tabDrag && tabDrag.started) || tabSettling || (colDrag && colDrag.started) || colSettling) {
        if (!deferred || at >= deferred.at) deferred = { next, at };
        return true;
      }
      commit(next, at);
      return true;
    }

    function setSpaceIconBox(box, space) {
      const alias = SPACE_ICON_ALIASES[space.icon] || space.icon;
      const sig = alias + '|' + letterOf(space.name);
      if (box._iconSig === sig) return;
      box._iconSig = sig;
      const parts = SPACE_ICONS.get(alias);
      if (parts) box.replaceChildren(svg(parts));
      else box.textContent = letterOf(space.name);
    }

    function reconcileNodes(container, nodes) {
      const same = container.childElementCount === nodes.length
        && nodes.every((n, i) => container.children[i] === n);
      if (!same) replaceKeepingFocus(container, nodes, container);
    }

    function createTabRow() {
      const row = el('div', 'lib-tab-row');
      row.setAttribute('role', 'listitem');
      row.draggable = false;

      const main = button('lib-tab-main');
      const chipWrap = el('span', 'lib-tab-chip-slot');
      const titleEl = el('span', 'lib-tab-title');
      titleEl.setAttribute('dir', 'auto');
      const badgeWrap = el('span', 'lib-tab-badge-slot');
      main.append(chipWrap, titleEl, badgeWrap);
      main.addEventListener('click', () => {
        if (performance.now() < suppressTabClickUntil) return;
        if (row._tab) activateTab(row._tab);
      });

      const acts = el('div', 'lib-tab-acts');
      const pk = button('icon-btn');
      pk.title = 'Peek';
      pk.append(svg(ICON.peek));
      pk.addEventListener('click', () => {
        if (row._tab && row._space) peek(row._tab.url, row._space.id);
      });

      const x = button('icon-btn');
      x.append(svg(ICON.close));
      x.addEventListener('click', () => {
        if (row._tab) closeTab(row._tab);
      });
      acts.append(pk, x);
      row.append(main, acts);
      row.addEventListener('pointerdown', (e) => beginTabDrag(e, row));

      row._refs = { main, chipWrap, titleEl, badgeWrap, pk, x };
      return row;
    }

    function syncTabRow(row, space, t) {
      const { main, chipWrap, titleEl, badgeWrap, pk, x } = row._refs;
      const isCurrent = t.active && space.active;
      const keyId = t.pinId ? 'pin:' + t.pinId : String(t.index);
      const hasPeek = isWeb(t.url);

      row._space = space;
      row._tab = t;
      row._keyId = keyId;
      row.dataset.key = keyId;
      row.dataset.active = String(isCurrent);
      row.dataset.dormant = String(Boolean(t.dormant));
      row.dataset.pinned = String(Boolean(t.pinned));
      row.dataset.hasPeek = String(hasPeek);
      row.dataset.draggable = String(!snap.isPrivate && !space.isDraft);

      main.dataset.key = 'tab:' + keyId;
      main.title = t.title + (t.url ? '\n' + t.url : '');
      main.setAttribute(
        'aria-label',
        t.title + (t.host ? ', ' + t.host : '') + (t.pinned ? ', pinned' : '') + (t.dormant ? ', dormant' : '') + (isCurrent ? ', current tab' : ''),
      );

      const chipLetter = letterOf(t.host || t.title);
      const chipSig = (t.favicon || '') + '|' + (t.favicon2Url || '') + '|' + chipLetter;
      if (row._chipSig !== chipSig) {
        row._chipSig = chipSig;
        chipWrap.replaceChildren(chip([t.favicon, t.favicon2Url], chipLetter, 'small'));
      }
      if (titleEl.textContent !== t.title) titleEl.textContent = t.title;

      const badgeState = t.dormant ? 'dormant' : (isCurrent ? 'active' : 'none');
      if (row._badgeState !== badgeState) {
        row._badgeState = badgeState;
        if (badgeState === 'dormant') {
          badgeWrap.replaceChildren(pill('Dormant'));
        } else if (badgeState === 'active') {
          const dot = el('span', 'lib-tab-dot');
          dot.setAttribute('aria-hidden', 'true');
          badgeWrap.replaceChildren(dot);
        } else {
          badgeWrap.replaceChildren();
        }
      }

      pk.hidden = !hasPeek;
      pk.dataset.key = 'peek:' + keyId;
      pk.setAttribute('aria-label', 'Peek ' + t.title);

      x.dataset.key = 'close:' + keyId;
      x.hidden = Boolean(t.pinned && (t.dormant || t.index < 0));
      x.title = t.pinned ? 'Close tab (keep pinned)' : 'Close tab';
      x.setAttribute('aria-label', (t.pinned ? 'Close pinned tab ' : 'Close ') + t.title);
      return row;
    }

    function createPinTile() {
      const tile = el('div', 'lib-pin-tile');
      tile.setAttribute('role', 'listitem');

      const main = button('lib-pin-main');
      const chipWrap = el('span', 'lib-pin-chip-slot');
      const dot = el('span', 'lib-pin-active-dot');
      dot.setAttribute('aria-hidden', 'true');
      main.append(chipWrap, dot);
      main.addEventListener('click', () => {
        if (tile._tab) activateTab(tile._tab);
      });

      const x = button('lib-pin-close');
      x.append(svg(ICON.minus, { stroke: 2, trigger: 'parent' }));
      x.addEventListener('click', (e) => {
        e.stopPropagation();
        if (tile._tab) closeTab(tile._tab);
      });

      tile.append(main, x);
      tile._refs = { main, chipWrap, dot, x };
      return tile;
    }

    function syncPinTile(tile, space, t) {
      const { main, chipWrap, dot, x } = tile._refs;
      const isCurrent = t.active && space.active;
      const keyId = t.pinId ? 'pin:' + t.pinId : 'idx:' + t.index;

      tile._space = space;
      tile._tab = t;
      tile._keyId = keyId;
      tile.dataset.key = keyId;
      tile.dataset.active = String(isCurrent);
      tile.dataset.dormant = String(Boolean(t.dormant));
      tile.dataset.pinned = 'true';

      main.dataset.key = 'pin-tab:' + keyId;
      main.title = t.title + (t.dormant ? ' (asleep)' : '') + (t.url ? '\n' + t.url : '');
      main.setAttribute(
        'aria-label',
        t.title + ', pinned' + (t.dormant ? ', asleep' : '') + (isCurrent ? ', current tab' : ''),
      );

      const chipLetter = letterOf(t.host || t.title);
      const chipSig = (t.favicon || '') + '|' + (t.favicon2Url || '') + '|' + chipLetter;
      if (tile._chipSig !== chipSig) {
        tile._chipSig = chipSig;
        chipWrap.replaceChildren(chip([t.favicon, t.favicon2Url], chipLetter, 'small'));
      }
      dot.hidden = !isCurrent;

      x.dataset.key = 'close:' + keyId;
      x.hidden = Boolean(t.dormant || t.index < 0);
      x.title = 'Close tab (keep pinned)';
      x.setAttribute('aria-label', 'Close pinned tab ' + t.title);
      return tile;
    }

    function applySpaceOverlayIfDraft(space) {
      if (!space.isDraft || !draft.open) return space;
      const colors = resolveDraftColors();
      return {
        ...space,
        name: nameInput.value.trim() || 'New Space',
        icon: draft.icon,
        profileLabel: draft.profileLabel,
        themeId: draft.themeId,
        customInk: draft.customInk,
        customGround: draft.customGround,
        customArtInk: draft.customArtInk,
        customButton: draft.customButton,
        ink: colors ? colors.ink : '',
        ground: colors ? colors.ground : '',
        artInk: colors && colors.artInk ? colors.artInk : '',
        button: colors && colors.button ? colors.button : '',
        startArt: { ...draft.startArt },
      };
    }

    function createColumnRec(spaceId) {
      const col = el('section', 'lib-col');
      col.setAttribute('role', 'listitem');
      col.dataset.space = spaceId;

      const head = el('header', 'lib-col-head');
      const headArt = el('canvas', 'lib-col-head-art');
      headArt.setAttribute('aria-hidden', 'true');
      const iconBox = el('span', 'lib-space-ico');
      iconBox.setAttribute('aria-hidden', 'true');

      const text = el('div', 'lib-col-text');
      const nameEl = el('span', 'lib-col-name');
      nameEl.setAttribute('dir', 'auto');
      const meta = el('div', 'lib-col-meta');
      const countEl = el('span', 'num');
      meta.append(countEl);
      text.append(nameEl, meta);

      const dotEl = el('span', 'lib-col-active-dot');
      dotEl.setAttribute('aria-hidden', 'true');
      dotEl.title = 'Current Space';

      const switchBtn = button('icon-btn lib-col-switch');
      switchBtn.dataset.key = 'switch:' + spaceId;
      switchBtn.append(svg(ICON.arrow));
      switchBtn.addEventListener('click', () => {
        if (col._space) switchSpace(col._space);
      });

      head.append(headArt, iconBox, text, dotEl, switchBtn);
      head.addEventListener('pointerdown', (e) => beginColDrag(e, col, spaceId));

      const body = el('div', 'lib-col-body');
      body.dataset.space = spaceId;
      body.setAttribute('role', 'list');
      bindScrollFades(body);

      const pinSection = el('div', 'lib-pin-section');
      const pinHead = el('div', 'lib-pin-head');
      const pinLabel = el('span', 'lib-pin-label');
      pinLabel.append(svg(ICON.pin), el('span', '', 'Pinned'));
      const addFolderBtn = button('icon-btn lib-folder-add');
      addFolderBtn.setAttribute('aria-label', 'New pinned folder');
      addFolderBtn.title = 'New folder';
      addFolderBtn.append(window.assIcons.create('plus', { trigger: 'parent' }));
      addFolderBtn.addEventListener('click', (e) => {
        e.stopPropagation();
        const at = ++seq;
        if (!live) {
          previewSnap.pinTree = previewSnap.pinTree || [];
          previewSnap.pinTree.push({ id: 'fld_' + Date.now(), kind: 'folder', title: 'New Folder', spaceId, expanded: true, children: [] });
          adopt(previewSnap, at);
          return;
        }
        send('ass.library.createPinFolder', { title: 'New Folder', spaceId }).then(
          (res) => adopt(res, at),
          (reason) => failed('Folder not created', reason),
        );
      });
      pinHead.append(pinLabel, addFolderBtn);
      const pinFolders = el('div', 'lib-pin-folders');
      const pinGrid = el('div', 'lib-pin-grid');
      pinGrid.setAttribute('role', 'list');
      pinSection.append(pinHead, pinFolders, pinGrid);

      const ruleEl = el('div', 'lib-rule');
      ruleEl.setAttribute('role', 'separator');

      const emptyBox = el('div', 'lib-col-empty');
      const emptyArt = el('canvas', 'lib-col-empty-art');
      emptyArt.setAttribute('aria-hidden', 'true');
      const emptyLabel = el('span', 'lib-col-empty-label');
      emptyBox.append(emptyArt, emptyLabel);

      const archivedSection = el('div', 'lib-archived-section');
      const archivedHead = el('div', 'lib-pin-head');
      const archivedLabel = el('span', 'lib-pin-label');
      archivedLabel.append(window.assIcons.create('history', { trigger: 'parent' }), el('span', '', 'Archived'));
      const archivedActs = el('div', 'lib-archived-acts');
      const restoreAllBtn = el('button', 'sh-btn lib-arc-btn', 'Restore All');
      restoreAllBtn.type = 'button';
      restoreAllBtn.addEventListener('click', () => {
        const at = ++seq;
        if (!live) return;
        send('ass.library.restoreAllArchivedTabs', { spaceId }).then(
          (res) => adopt(res, at),
          (reason) => failed('Restore failed', reason),
        );
      });
      const clearArcBtn = el('button', 'sh-btn lib-arc-btn', 'Clear');
      clearArcBtn.type = 'button';
      clearArcBtn.addEventListener('click', () => {
        const at = ++seq;
        if (!live) {
          previewSnap.archivedTabs = (previewSnap.archivedTabs || []).filter((a) => (a.spaceId || 'personal') !== spaceId);
          adopt(previewSnap, at);
          return;
        }
        send('ass.library.clearArchivedTabs', { spaceId }).then(
          (res) => adopt(res, at),
          (reason) => failed('Clear failed', reason),
        );
      });
      archivedActs.append(restoreAllBtn, clearArcBtn);
      archivedHead.append(archivedLabel, archivedActs);
      const archivedList = el('div', 'lib-archived-list');
      archivedSection.append(archivedHead, archivedList);

      col.append(head, body);
      return {
        col,
        head,
        headArt,
        iconBox,
        nameEl,
        meta,
        pillEl: null,
        pillLabel: '',
        countEl,
        dotEl,
        switchBtn,
        body,
        pinSection,
        pinFolders,
        pinGrid,
        archivedSection,
        archivedList,
        ruleEl,
        emptyBox,
        emptyArt,
        emptyLabel,
        pinTileMap: new Map(),
        rowMap: new Map(),
        justOpenedDraft: false,
      };
    }

    function syncColumn(rawSpace) {
      const space = applySpaceOverlayIfDraft(rawSpace);
      let rec = colMap.get(space.id);
      if (!rec) {
        rec = createColumnRec(space.id);
        colMap.set(space.id, rec);
        if (space.isDraft && draftJustOpened) {
          rec.justOpenedDraft = true;
          draftJustOpened = false;
        }
      }
      const {
        col, head, iconBox, nameEl, meta, countEl,
        dotEl, switchBtn, body, pinSection, pinFolders, pinGrid,
        archivedSection, archivedList, ruleEl, emptyBox, emptyLabel,
        pinTileMap, rowMap,
      } = rec;

      col._space = space;
      col.setAttribute('aria-label', space.name + ' Space' + (space.active ? ', current' : ''));
      col.dataset.active = String(space.active);
      col.dataset.draft = String(Boolean(space.isDraft));

      const colors = resolveSpaceColors(space);
      if (colors) applyScopedTheme(col, colors);
      else clearScopedTheme(col);

      head.dataset.draggable = String(!snap.isPrivate && !space.isDraft);
      setSpaceIconBox(iconBox, space);
      if (nameEl.textContent !== space.name) nameEl.textContent = space.name;
      nameEl.title = space.name;

      const labelText = space.profileLabel || '';
      if (rec.pillLabel !== labelText) {
        rec.pillLabel = labelText;
        if (rec.pillEl) {
          rec.pillEl.remove();
          rec.pillEl = null;
        }
        if (labelText) {
          rec.pillEl = pill(labelText);
          meta.insertBefore(rec.pillEl, countEl);
        }
      }

      const n = space.tabs.length;
      const countText = space.isDraft ? 'Draft' : plural(n, 'tab', 'tabs');
      if (countEl.textContent !== countText) countEl.textContent = countText;

      dotEl.hidden = !space.active;
      switchBtn.hidden = space.active;
      switchBtn.title = 'Switch to ' + space.name;
      switchBtn.setAttribute('aria-label', 'Switch to ' + space.name + (space.profileLabel ? ', profile ' + space.profileLabel : ''));
      switchBtn.disabled = snap.isPrivate || space.isDraft;

      body.setAttribute('aria-label', 'Tabs in ' + space.name);
      const pinned = space.tabs.filter((t) => t.pinned);
      const rest = space.tabs.filter((t) => !t.pinned);
      const byPinId = new Map();
      for (const pt of pinned) {
        if (pt.pinId) byPinId.set(pt.pinId, pt);
      }
      const tree = snap.isPrivate ? [] : (snap.pinTree || []);
      const spaceFolders = [];
      const rootPins = [];
      const consumedPins = new Set();
      const markSeenPins = (node) => {
        if (!node || typeof node !== 'object') return;
        const nk = node.kind || node.type;
        if (nk === 'folder' && Array.isArray(node.children)) {
          for (const ch of node.children) markSeenPins(ch);
        } else if (nk === 'tab' && node.id) {
          consumedPins.add(node.id);
        }
      };
      for (const node of tree) {
        if (!node || typeof node !== 'object' || (node.spaceId || 'personal') !== space.id) continue;
        const nk = node.kind || node.type;
        if (nk === 'folder') {
          spaceFolders.push(node);
          markSeenPins(node);
        } else if (nk === 'tab' && node.id) {
          consumedPins.add(node.id);
          if (byPinId.has(node.id)) rootPins.push(byPinId.get(node.id));
        }
      }
      for (const pt of pinned) {
        if (!pt.pinId || !consumedPins.has(pt.pinId)) rootPins.push(pt);
      }

      const buildLibFolderNode = (folder, depth = 0) => {
        const open = folder.expanded !== false;
        const wrap = el('div', 'lib-pin-folder' + (open ? ' is-open' : ''));
        const fHead = el('div', 'lib-pin-folder-head');
        const fBtn = button('lib-pin-folder-toggle');
        fBtn.append(
          window.assIcons.create(open ? 'folder-open' : 'folder', { trigger: 'parent' }),
          el('span', 'lib-pin-folder-title', folder.title || 'Folder'),
        );
        fBtn.addEventListener('click', () => {
          const at = ++seq;
          if (!live) {
            folder.expanded = !open;
            adopt(previewSnap, at);
            return;
          }
          send('ass.library.togglePinFolder', { id: folder.id, expanded: !open }).then(
            (res) => adopt(res, at),
            (reason) => failed('Toggle folder failed', reason),
          );
        });
        const delF = button('icon-btn');
        delF.setAttribute('aria-label', 'Delete folder');
        delF.title = 'Delete folder (keep pinned tabs)';
        delF.append(window.assIcons.create('x', { stroke: 2, trigger: 'parent' }));
        delF.addEventListener('click', (ev) => {
          ev.stopPropagation();
          const at = ++seq;
          if (!live) return;
          send('ass.library.deletePinFolder', { id: folder.id, unpinChildren: false }).then(
            (res) => adopt(res, at),
            (reason) => failed('Delete failed', reason),
          );
        });
        fHead.append(fBtn, delF);
        wrap.append(fHead);

        if (open) {
          const childrenBox = el('div', 'lib-pin-folder-body');
          for (const ch of (Array.isArray(folder.children) ? folder.children : [])) {
            if (!ch) continue;
            const chKind = ch.kind || ch.type;
            if (chKind === 'folder' && depth < 3) {
              childrenBox.append(buildLibFolderNode(ch, depth + 1));
            } else if (chKind === 'tab') {
              const t = (ch.id && byPinId.get(ch.id)) || {
                index: -1,
                pinId: ch.id || '',
                dormant: true,
                pinned: true,
                title: ch.title || 'Pinned tab',
                url: ch.url || '',
                host: '',
                favicon: ch.favicon || '',
              };
              const cRow = el('div', 'lib-pin-folder-row');
              const act = button('lib-pin-folder-item');
              act.setAttribute('aria-label', t.title || 'Pinned tab');
              act.title = t.title || '';
              act.append(
                chip([t.favicon, t.favicon2Url], letterOf(t.host || t.title), 'small'),
                el('span', 'lib-tab-title', t.title || 'Pinned tab'),
              );
              act.addEventListener('click', () => activateTab(t));
              const outBtn = button('icon-btn');
              outBtn.setAttribute('aria-label', 'Move out of folder');
              outBtn.title = 'Move to top level';
              outBtn.append(window.assIcons.create('arrow-up-right', { trigger: 'parent' }));
              outBtn.addEventListener('click', (ev) => {
                ev.stopPropagation();
                if (!t.pinId || !live) return;
                const at = ++seq;
                send('ass.library.movePinNode', { id: t.pinId, parentId: '', toIndex: -1 }).then(
                  (res) => adopt(res, at),
                  (reason) => failed('Move failed', reason),
                );
              });
              cRow.append(act, outBtn);
              childrenBox.append(cRow);
            }
          }
          wrap.append(childrenBox);
        }
        return wrap;
      };

      const seenPinKeys = new Set();
      const seenKeys = new Set();
      const desired = [];

      if (pinned.length || spaceFolders.length) {
        pinFolders.replaceChildren(...spaceFolders.map((f) => buildLibFolderNode(f, 0)));
        pinFolders.hidden = spaceFolders.length === 0;
        pinGrid.setAttribute('aria-label', 'Pinned tabs in ' + space.name);
        const pinNodes = [];
        for (const t of rootPins) {
          const k = t.pinId ? 'pin:' + t.pinId : 'idx:' + t.index;
          seenPinKeys.add(k);
          let tile = pinTileMap.get(k);
          if (!tile) {
            tile = createPinTile();
            pinTileMap.set(k, tile);
          }
          syncPinTile(tile, space, t);
          pinNodes.push(tile);
        }
        reconcileNodes(pinGrid, pinNodes);
        pinGrid.hidden = pinNodes.length === 0;
        desired.push(pinSection);
      }
      for (const oldPinKey of [...pinTileMap.keys()]) {
        if (!seenPinKeys.has(oldPinKey)) pinTileMap.delete(oldPinKey);
      }

      const rowForTab = (t) => {
        const k = t.pinId ? 'pin:' + t.pinId : 'idx:' + t.index;
        seenKeys.add(k);
        let row = rowMap.get(k);
        if (!row) {
          row = createTabRow();
          rowMap.set(k, row);
        }
        syncTabRow(row, space, t);
        return row;
      };

      if ((pinned.length || spaceFolders.length) && rest.length) desired.push(ruleEl);
      for (const t of rest) desired.push(rowForTab(t));
      const spaceArchived = snap.isPrivate ? [] : (snap.archivedTabs || []).filter((a) => (a.spaceId || 'personal') === space.id);
      if (spaceArchived.length) {
        archivedList.replaceChildren(...spaceArchived.map((a) => {
          const row = el('div', 'lib-archived-row');
          const rBtn = button('lib-archived-open');
          rBtn.setAttribute('aria-label', 'Restore ' + (a.title || a.host || 'tab'));
          rBtn.title = 'Restore ' + (a.title || a.host || 'tab');
          rBtn.append(
            chip([a.favicon, ''], letterOf(a.host || a.title), 'small'),
            el('span', 'lib-tab-title', a.title || a.host || 'Archived tab'),
          );
          rBtn.addEventListener('click', () => {
            const at = ++seq;
            if (!live) return;
            send('ass.library.restoreArchivedTab', { id: a.id }).then(
              (res) => adopt(res, at),
              (reason) => failed('Restore failed', reason),
            );
          });
          const dBtn = button('icon-btn');
          dBtn.setAttribute('aria-label', 'Dismiss archived tab');
          dBtn.title = 'Dismiss archived tab';
          dBtn.append(window.assIcons.create('x', { stroke: 2, trigger: 'parent' }));
          dBtn.addEventListener('click', () => {
            const at = ++seq;
            if (!live) return;
            send('ass.library.dismissArchivedTab', { id: a.id }).then(
              (res) => adopt(res, at),
              (reason) => failed('Dismiss failed', reason),
            );
          });
          row.append(rBtn, dBtn);
          return row;
        }));
        desired.push(archivedSection);
      }
      if (!n && !spaceArchived.length) {
        emptyBox.hidden = false;
        emptyLabel.textContent = space.isDraft ? 'Live preview' : (snap.isPrivate ? 'No tabs' : 'Drop a tab here');
        desired.push(emptyBox);
      }

      for (const oldKey of [...rowMap.keys()]) {
        if (!seenKeys.has(oldKey)) rowMap.delete(oldKey);
      }
      reconcileNodes(body, desired);
      updateScrollFades(body);
      return rec;
    }

    // ---- Museum-grade FLIP spring pointer drag-to-reorder Space columns ----
    function stopColAutoScroll(d) {
      if (d && d.autoScrollRaf) {
        cancelAnimationFrame(d.autoScrollRaf);
        d.autoScrollRaf = 0;
      }
    }

    function performColumnSwap(dragCol, refNode) {
      const reduced = prefersReducedMotion();
      const siblings = [...board.querySelectorAll('.lib-col')].filter((n) => n !== dragCol);
      const beforeLeft = new Map();
      if (!reduced) {
        for (const sib of siblings) {
          beforeLeft.set(sib, sib.getBoundingClientRect().left);
        }
      }

      board.insertBefore(dragCol, refNode);
      if (reduced) return;

      const moved = [];
      for (const sib of siblings) {
        if (sib._flipCleanup) sib._flipCleanup();
        const oldLeft = beforeLeft.get(sib);
        sib.style.transition = 'none';
        sib.style.transform = '';
        const newLeft = sib.getBoundingClientRect().left;
        const deltaX = oldLeft - newLeft;
        if (Math.abs(deltaX) > 0.5) {
          sib.style.transform = 'translate3d(' + deltaX.toFixed(2) + 'px, 0, 0)';
          sib.style.willChange = 'transform';
          moved.push(sib);
        } else {
          sib.style.transition = '';
        }
      }
      if (!moved.length) return;

      // Single forced reflow to commit inverted transforms across siblings.
      moved[0].getBoundingClientRect();

      for (const sib of moved) {
        let done = false;
        const cleanup = () => {
          if (done) return;
          done = true;
          clearTimeout(timer);
          sib.removeEventListener('transitionend', onEnd);
          sib.style.transition = '';
          sib.style.transform = '';
          sib.style.willChange = '';
          if (sib._flipCleanup === cleanup) sib._flipCleanup = null;
        };
        const onEnd = (ev) => {
          if (ev.target === sib && ev.propertyName === 'transform') cleanup();
        };
        const timer = setTimeout(cleanup, 300);
        sib._flipCleanup = cleanup;
        sib.addEventListener('transitionend', onEnd);
        sib.style.transition = 'transform 260ms cubic-bezier(0.22, 1, 0.36, 1)';
        sib.style.transform = 'translate3d(0, 0, 0)';
      }
    }

    function updateColDragPosition() {
      if (!colDrag || !colDrag.started) return;
      const col = colDrag.col;
      const boardRect = board.getBoundingClientRect();
      const scalePad = Math.ceil(colDrag.colWidth * 0.012) + 4;
      const minLeft = boardRect.left + scalePad;
      const maxLeft = Math.max(minLeft, boardRect.right - colDrag.colWidth - scalePad);
      const desiredLeft = colDrag.lastClientX - colDrag.grabOffsetX;
      const clampedLeft = Math.max(minLeft, Math.min(maxLeft, desiredLeft));
      const dragCenterX = clampedLeft + colDrag.colWidth / 2;

      // Compare against untransformed layout centers so in-flight FLIP siblings
      // never cause swap oscillation.
      const cols = [...board.querySelectorAll('.lib-col:not([data-draft="true"])')];
      const idx = cols.indexOf(col);
      if (idx > 0) {
        const prev = cols[idx - 1];
        const prevCenter = boardRect.left + prev.offsetLeft - board.scrollLeft + prev.offsetWidth / 2;
        if (dragCenterX < prevCenter) {
          performColumnSwap(col, prev);
        }
      }
      const colsAfter = [...board.querySelectorAll('.lib-col:not([data-draft="true"])')];
      const idxAfter = colsAfter.indexOf(col);
      if (idxAfter >= 0 && idxAfter < colsAfter.length - 1) {
        const next = colsAfter[idxAfter + 1];
        const nextCenter = boardRect.left + next.offsetLeft - board.scrollLeft + next.offsetWidth / 2;
        if (dragCenterX > nextCenter) {
          performColumnSwap(col, next.nextSibling);
        }
      }

      const slotLeft = boardRect.left + col.offsetLeft - board.scrollLeft;
      const tx = clampedLeft - slotLeft;
      const rawDy = colDrag.lastClientY - colDrag.startY;
      const ty = Math.max(-8, Math.min(8, rawDy * 0.12));
      col.style.transform = 'translate3d(' + tx.toFixed(2) + 'px, ' + ty.toFixed(2) + 'px, 0) scale(1.022)';
    }

    function startColAutoScroll() {
      if (!colDrag || colDrag.autoScrollRaf) return;
      colDrag.lastFrameTs = performance.now();
      const tick = (now) => {
        if (!colDrag || !colDrag.started) return;
        const dt = Math.min(0.05, Math.max(0.004, (now - colDrag.lastFrameTs) / 1000));
        colDrag.lastFrameTs = now;
        const boardRect = board.getBoundingClientRect();
        const edgeZone = 72;
        let speed = 0;
        if (colDrag.lastClientX < boardRect.left + edgeZone) {
          const ratio = Math.max(0, Math.min(1, (boardRect.left + edgeZone - colDrag.lastClientX) / edgeZone));
          speed = -(180 + 540 * ratio * ratio);
        } else if (colDrag.lastClientX > boardRect.right - edgeZone) {
          const ratio = Math.max(0, Math.min(1, (colDrag.lastClientX - (boardRect.right - edgeZone)) / edgeZone));
          speed = 180 + 540 * ratio * ratio;
        }
        if (speed !== 0) {
          const prev = board.scrollLeft;
          board.scrollLeft += speed * dt;
          if (board.scrollLeft !== prev) {
            updateBoardScrollFades();
            updateColDragPosition();
          }
        }
        colDrag.autoScrollRaf = requestAnimationFrame(tick);
      };
      colDrag.autoScrollRaf = requestAnimationFrame(tick);
    }

    function beginColDrag(e, col, spaceId) {
      if (e.button !== 0 || snap.isPrivate || col.dataset.draft === 'true' || colDrag || tabDrag || tabSettling) return;
      if (e.target instanceof Element && e.target.closest('button, input, select, a')) return;
      if (colSettling) colSettling.flush();
      const reorderable = [...board.querySelectorAll('.lib-col:not([data-draft="true"])')];
      if (reorderable.length < 2) return;
      const rect = col.getBoundingClientRect();
      colDrag = {
        col,
        spaceId,
        pointerId: e.pointerId,
        startX: e.clientX,
        startY: e.clientY,
        lastClientX: e.clientX,
        lastClientY: e.clientY,
        grabOffsetX: e.clientX - rect.left,
        colWidth: rect.width,
        started: false,
        autoScrollRaf: 0,
        lastFrameTs: 0,
      };
    }

    function onColPointerMove(e) {
      if (!colDrag || e.pointerId !== colDrag.pointerId) return;
      colDrag.lastClientX = e.clientX;
      colDrag.lastClientY = e.clientY;
      const dx = e.clientX - colDrag.startX;
      const dy = e.clientY - colDrag.startY;
      if (!colDrag.started) {
        if (Math.abs(dx) < 5) return;
        if (Math.abs(dy) > Math.abs(dx) * 1.25) {
          colDrag = null;
          return;
        }
        colDrag.started = true;
        board.classList.add('is-col-dragging');
        colDrag.col.classList.add('is-col-dragging');
        try { colDrag.col.setPointerCapture(e.pointerId); } catch (_) {}
        startColAutoScroll();
      }
      updateColDragPosition();
    }

    function finishColDrag(e, cancelled) {
      if (!colDrag || e.pointerId !== colDrag.pointerId) return;
      const d = colDrag;
      colDrag = null;
      stopColAutoScroll(d);
      if (!d.started) return;
      try { d.col.releasePointerCapture(e.pointerId); } catch (_) {}

      const col = d.col;
      const oldIds = snap ? snap.spaces.filter((s) => !s.isDraft).map((s) => s.id) : [];
      const newIds = cancelled
        ? oldIds
        : [...board.querySelectorAll('.lib-col:not([data-draft="true"])')].map((n) => n.dataset.space);
      const changed = !cancelled && newIds.length === oldIds.length && newIds.some((id, i) => id !== oldIds[i]);

      const finalize = () => {
        if (colSettling && colSettling.col === col) colSettling = null;
        col.style.transition = '';
        col.style.transform = '';
        col.style.willChange = '';
        col.classList.remove('is-col-dragging', 'is-col-settling');
        board.classList.remove('is-col-dragging');
        updateBoardScrollFades();

        if (changed) {
          commitReorder(newIds);
        } else if (deferred) {
          const nextDef = deferred;
          deferred = null;
          if (nextDef.at >= applied) commit(nextDef.next, nextDef.at);
        } else if (cancelled) {
          render();
        }
      };

      if (prefersReducedMotion()) {
        finalize();
        return;
      }

      let settled = false;
      const finishSettle = () => {
        if (settled) return;
        settled = true;
        clearTimeout(settleTimer);
        col.removeEventListener('transitionend', onSettleEnd);
        finalize();
      };
      const onSettleEnd = (ev) => {
        if (ev.target === col && ev.propertyName === 'transform') finishSettle();
      };
      const settleTimer = setTimeout(finishSettle, 260);
      colSettling = { col, flush: finishSettle };

      // Smoothly settle from lifted translate3d(dx, dy, 0) scale(1.022) back to slot.
      col.classList.add('is-col-settling');
      col.classList.remove('is-col-dragging');
      col.addEventListener('transitionend', onSettleEnd);
      col.style.transition =
        'transform 220ms cubic-bezier(0.22, 1, 0.36, 1), ' +
        'opacity 220ms cubic-bezier(0.22, 1, 0.36, 1)';
      col.style.transform = 'translate3d(0, 0, 0) scale(1)';
    }

    function commitReorder(ids) {
      const orderMap = new Map(ids.map((id, i) => [id, i]));
      const reorderList = (list) => [...list].sort((a, b) => {
        if (a.isDraft) return 1;
        if (b.isDraft) return -1;
        return (orderMap.get(a.id) ?? 999) - (orderMap.get(b.id) ?? 999);
      });
      if (snap) {
        snap = { ...snap, spaces: reorderList(snap.spaces) };
        currentSpaces = snap;
        refreshSpaceSelects();
      }
      if (!live) {
        previewSnap.spaces = reorderList(previewSnap.spaces);
        adopt(previewSnap, ++seq);
        preview('reordered Spaces, not saved');
        return;
      }
      deferred = null;
      const at = ++seq;
      send('ass.library.reorderSpaces', { ids }).then(
        (res) => adopt(res, at),
        (reason) => {
          failed('Not reordered', reason);
          load();
        },
      );
    }

    document.addEventListener('pointermove', onColPointerMove);
    document.addEventListener('pointerup', (e) => finishColDrag(e, false));
    document.addEventListener('pointercancel', (e) => finishColDrag(e, true));

    // ---- Pointer-capture FLIP tab drag (within-column & cross-column) ----
    function stopTabAutoScroll(d) {
      if (d && d.autoScrollRaf) {
        cancelAnimationFrame(d.autoScrollRaf);
        d.autoScrollRaf = 0;
      }
    }

    function clearTabDropState() {
      for (const c of board.querySelectorAll('.lib-col.is-drop-target')) c.classList.remove('is-drop-target');
      for (const emptyEl of board.querySelectorAll('.lib-col-empty[hidden]')) emptyEl.hidden = false;
    }

    function flipMoveTabPlaceholder(targetBody, refNode) {
      if (!tabDrag || !tabDrag.placeholder || !targetBody) return;
      const placeholder = tabDrag.placeholder;
      const oldBody = placeholder.parentElement;
      if (oldBody === targetBody && (placeholder === refNode || placeholder.nextSibling === refNode)) return;

      const reduced = prefersReducedMotion();
      const bodies = oldBody && oldBody !== targetBody ? [oldBody, targetBody] : [targetBody];
      const siblings = [];
      for (const b of bodies) {
        for (const child of b.children) {
          if (child === placeholder || child.classList.contains('lib-col-empty')) continue;
          siblings.push(child);
        }
      }
      const beforeTop = new Map();
      if (!reduced) {
        for (const s of siblings) beforeTop.set(s, s.getBoundingClientRect().top);
      }

      if (oldBody && oldBody !== targetBody) {
        oldBody.classList.remove('has-tab-placeholder');
        const oldEmpty = oldBody.querySelector('.lib-col-empty');
        if (oldEmpty && tabDrag.targetBody === oldBody) oldEmpty.hidden = false;
      }
      targetBody.classList.add('has-tab-placeholder');
      const targetEmpty = targetBody.querySelector('.lib-col-empty');
      if (targetEmpty) targetEmpty.hidden = true;
      if (refNode && refNode.parentElement === targetBody) targetBody.insertBefore(placeholder, refNode);
      else targetBody.append(placeholder);
      tabDrag.targetBody = targetBody;

      if (reduced || !siblings.length) return;
      const moved = [];
      for (const s of siblings) {
        s.style.transition = 'none';
        s.style.transform = '';
      }
      for (const s of siblings) {
        const dy = beforeTop.get(s) - s.getBoundingClientRect().top;
        if (Math.abs(dy) >= 0.5) {
          s.style.transform = `translate3d(0, ${dy.toFixed(1)}px, 0)`;
          moved.push(s);
        }
      }
      if (!moved.length) return;
      void targetBody.offsetHeight;
      for (const s of moved) {
        if (s._flipTimer) clearTimeout(s._flipTimer);
        s.style.transition = 'transform 180ms var(--ease-out)';
        s.style.transform = 'translate3d(0, 0, 0)';
        const cleanup = () => {
          if (s._flipTimer) {
            clearTimeout(s._flipTimer);
            s._flipTimer = 0;
          }
          s.style.transition = '';
          s.style.transform = '';
        };
        const onEnd = (ev) => {
          if (ev.target === s && ev.propertyName === 'transform') {
            s.removeEventListener('transitionend', onEnd);
            cleanup();
          }
        };
        s.addEventListener('transitionend', onEnd);
        s._flipTimer = setTimeout(() => {
          s.removeEventListener('transitionend', onEnd);
          cleanup();
        }, 210);
      }
    }

    function updateTabDragPosition() {
      if (!tabDrag || !tabDrag.started || !boardWrap) return;
      const wrapRect = boardWrap.getBoundingClientRect();
      const rawX = tabDrag.lastClientX - wrapRect.left - tabDrag.grabOffsetX;
      const rawY = tabDrag.lastClientY - wrapRect.top - tabDrag.grabOffsetY;
      const maxX = Math.max(0, wrapRect.width - tabDrag.rowWidth);
      const maxY = Math.max(0, wrapRect.height - tabDrag.rowHeight);
      const x = Math.max(0, Math.min(maxX, rawX));
      const y = Math.max(0, Math.min(maxY, rawY));
      tabDrag.row.style.transform = `translate3d(${x.toFixed(1)}px, ${y.toFixed(1)}px, 0) scale(1.02)`;
    }

    function updateTabDragTarget() {
      if (!tabDrag || !tabDrag.started) return;
      const cols = [...board.querySelectorAll('.lib-col:not([data-draft="true"]):not(.is-col-exiting)')];
      if (!cols.length) return;
      const px = tabDrag.lastClientX;
      const py = tabDrag.lastClientY;
      let targetCol = cols.find((c) => {
        const r = c.getBoundingClientRect();
        return px >= r.left - 6 && px <= r.right + 6;
      });
      if (!targetCol) {
        let bestDist = Infinity;
        for (const c of cols) {
          const r = c.getBoundingClientRect();
          const cx = r.left + r.width * 0.5;
          const dist = Math.abs(px - cx);
          if (dist < bestDist) {
            bestDist = dist;
            targetCol = c;
          }
        }
      }
      if (!targetCol) return;
      tabDrag.targetCol = targetCol;
      for (const c of cols) c.classList.toggle('is-drop-target', c === targetCol && c !== tabDrag.originCol);

      const targetBody = targetCol.querySelector('.lib-col-body');
      if (!targetBody) return;
      const sameSection = [...targetBody.querySelectorAll('.lib-tab-row')]
        .filter((r) => (r.dataset.pinned === 'true') === tabDrag.pinned);
      let refNode = null;
      if (sameSection.length > 0) {
        for (const r of sameSection) {
          const rect = r.getBoundingClientRect();
          if (py < rect.top + rect.height * 0.5) {
            refNode = r;
            break;
          }
        }
        if (!refNode) refNode = sameSection[sameSection.length - 1].nextSibling;
      } else if (tabDrag.pinned) {
        refNode = targetBody.firstChild;
      } else {
        refNode = targetBody.querySelector('.lib-col-empty');
      }
      flipMoveTabPlaceholder(targetBody, refNode);
    }

    function startTabAutoScroll() {
      if (!tabDrag || tabDrag.autoScrollRaf) return;
      tabDrag.lastFrameTs = performance.now();
      const tick = (now) => {
        if (!tabDrag || !tabDrag.started) return;
        const dt = Math.min(0.05, Math.max(0.004, (now - tabDrag.lastFrameTs) / 1000));
        tabDrag.lastFrameTs = now;
        let scrolled = false;

        const boardRect = board.getBoundingClientRect();
        const edgeX = 72;
        let speedX = 0;
        if (tabDrag.lastClientX < boardRect.left + edgeX) {
          const ratio = Math.max(0, Math.min(1, (boardRect.left + edgeX - tabDrag.lastClientX) / edgeX));
          speedX = -(180 + 520 * ratio * ratio);
        } else if (tabDrag.lastClientX > boardRect.right - edgeX) {
          const ratio = Math.max(0, Math.min(1, (tabDrag.lastClientX - (boardRect.right - edgeX)) / edgeX));
          speedX = 180 + 520 * ratio * ratio;
        }
        if (speedX !== 0) {
          const prevLeft = board.scrollLeft;
          board.scrollLeft += speedX * dt;
          if (board.scrollLeft !== prevLeft) {
            updateBoardScrollFades();
            scrolled = true;
          }
        }

        const body = tabDrag.targetBody;
        if (body && body.scrollHeight > body.clientHeight + 2) {
          const bodyRect = body.getBoundingClientRect();
          const edgeY = 48;
          let speedY = 0;
          if (tabDrag.lastClientY < bodyRect.top + edgeY) {
            const ratio = Math.max(0, Math.min(1, (bodyRect.top + edgeY - tabDrag.lastClientY) / edgeY));
            speedY = -(160 + 440 * ratio * ratio);
          } else if (tabDrag.lastClientY > bodyRect.bottom - edgeY) {
            const ratio = Math.max(0, Math.min(1, (tabDrag.lastClientY - (bodyRect.bottom - edgeY)) / edgeY));
            speedY = 160 + 440 * ratio * ratio;
          }
          if (speedY !== 0) {
            const prevTop = body.scrollTop;
            body.scrollTop += speedY * dt;
            if (body.scrollTop !== prevTop) {
              updateScrollFades(body);
              scrolled = true;
            }
          }
        }

        if (scrolled) updateTabDragTarget();
        tabDrag.autoScrollRaf = requestAnimationFrame(tick);
      };
      tabDrag.autoScrollRaf = requestAnimationFrame(tick);
    }

    function beginTabDrag(e, row) {
      if (e.button !== 0 || snap.isPrivate || row.dataset.draggable !== 'true') return;
      if (colDrag || colSettling || tabDrag) return;
      if (e.target instanceof Element && e.target.closest('.lib-tab-acts')) return;
      if (tabSettling) tabSettling.flush();
      const tab = row._tab;
      const space = row._space;
      const body = row.parentElement;
      const col = row.closest('.lib-col');
      if (!tab || !space || !body || !col || space.isDraft) return;
      const rect = row.getBoundingClientRect();
      tabDrag = {
        row,
        tab,
        index: tab.index,
        pinId: tab.pinId || '',
        url: tab.url,
        spaceId: space.id,
        pinned: Boolean(tab.pinned),
        pointerId: e.pointerId,
        pointerType: e.pointerType || 'mouse',
        startX: e.clientX,
        startY: e.clientY,
        lastClientX: e.clientX,
        lastClientY: e.clientY,
        grabOffsetX: e.clientX - rect.left,
        grabOffsetY: e.clientY - rect.top,
        rowWidth: rect.width,
        rowHeight: rect.height,
        originBody: body,
        originCol: col,
        originNext: row.nextSibling,
        placeholder: null,
        targetBody: body,
        targetCol: col,
        started: false,
        autoScrollRaf: 0,
        lastFrameTs: 0,
      };
    }

    function onTabPointerMove(e) {
      if (!tabDrag || e.pointerId !== tabDrag.pointerId) return;
      tabDrag.lastClientX = e.clientX;
      tabDrag.lastClientY = e.clientY;
      if (!tabDrag.started) {
        const dx = e.clientX - tabDrag.startX;
        const dy = e.clientY - tabDrag.startY;
        const threshold = tabDrag.pointerType === 'touch' ? 8 : 5;
        if (Math.hypot(dx, dy) < threshold) return;
        tabDrag.started = true;
        suppressTabClickUntil = performance.now() + 300;
        const placeholder = el('div', 'lib-tab-placeholder');
        placeholder.style.height = tabDrag.rowHeight + 'px';
        tabDrag.placeholder = placeholder;
        tabDrag.originBody.insertBefore(placeholder, tabDrag.row);
        tabDrag.originBody.classList.add('has-tab-placeholder');
        tabDrag.row.style.width = tabDrag.rowWidth + 'px';
        tabDrag.row.classList.add('is-tab-dragging');
        if (boardWrap) {
          boardWrap.append(tabDrag.row);
          try { boardWrap.setPointerCapture(e.pointerId); } catch (_) {}
        }
        startTabAutoScroll();
      }
      updateTabDragPosition();
      updateTabDragTarget();
    }

    function finishTabDrag(e, cancelled) {
      if (!tabDrag || (e && e.pointerId !== undefined && e.pointerId !== tabDrag.pointerId)) return;
      const d = tabDrag;
      tabDrag = null;
      stopTabAutoScroll(d);
      if (!d.started) return;
      suppressTabClickUntil = performance.now() + 260;
      if (boardWrap) {
        try { boardWrap.releasePointerCapture(d.pointerId); } catch (_) {}
      }
      clearTabDropState();

      if (cancelled) {
        const ref = d.originNext && d.originNext.parentElement === d.originBody ? d.originNext : null;
        if (ref) d.originBody.insertBefore(d.placeholder, ref);
        else d.originBody.append(d.placeholder);
      }

      const targetBody = d.placeholder.parentElement || d.originBody;
      const targetCol = targetBody.closest('.lib-col') || d.originCol;
      const targetSpaceId = targetCol ? targetCol.dataset.space : d.spaceId;

      let posInSection = 0;
      let pinnedCount = targetBody.querySelectorAll('.lib-pin-tile').length;
      for (const child of targetBody.children) {
        if (child === d.placeholder) break;
        if (!child.classList || !child.classList.contains('lib-tab-row')) continue;
        if (child.dataset.pinned === 'true') pinnedCount++;
        if ((child.dataset.pinned === 'true') === d.pinned) posInSection++;
      }
      const targetIndex = d.pinned ? posInSection : pinnedCount + posInSection;

      const finalize = () => {
        if (tabSettling && tabSettling.row === d.row) tabSettling = null;
        d.row.style.transition = '';
        d.row.style.transform = '';
        d.row.style.width = '';
        d.row.classList.remove('is-tab-dragging', 'is-tab-settling');
        if (d.placeholder.parentElement) d.placeholder.replaceWith(d.row);
        else d.originBody.append(d.row);
        d.originBody.classList.remove('has-tab-placeholder');
        targetBody.classList.remove('has-tab-placeholder');
        updateScrollFades(d.originBody);
        updateScrollFades(targetBody);

        const fresh = deferred ? deferred.next : snap;
        if (cancelled) {
          if (deferred) {
            const nextDef = deferred;
            deferred = null;
            if (nextDef.at >= applied) commit(nextDef.next, nextDef.at);
          } else {
            render();
          }
          return;
        }
        const originSpace = fresh && fresh.spaces.find((s) => s.id === d.spaceId);
        const targetSpace = fresh && fresh.spaces.find((s) => s.id === targetSpaceId && !s.isDraft);
        const originLocalIndex = originSpace
          ? originSpace.tabs.findIndex((t) => (d.pinId ? t.pinId === d.pinId : t.index === d.index && t.url === d.url))
          : -1;
        const movedCross = targetSpace && targetSpace.id !== d.spaceId;
        const movedLocal = targetSpace && targetSpace.id === d.spaceId
          && originLocalIndex >= 0 && targetIndex !== originLocalIndex;

        if (movedCross || movedLocal) {
          deferred = null;
          moveTab({ ...d.tab, spaceId: d.spaceId, localIndex: originLocalIndex }, targetSpace, fresh, targetIndex);
        } else if (deferred) {
          const nextDef = deferred;
          deferred = null;
          if (nextDef.at >= applied) commit(nextDef.next, nextDef.at);
        }
      };

      const wrapRect = boardWrap ? boardWrap.getBoundingClientRect() : null;
      const slotRect = d.placeholder.getBoundingClientRect();
      if (prefersReducedMotion() || !wrapRect || slotRect.width < 1) {
        finalize();
        return;
      }

      let settled = false;
      const finishSettle = () => {
        if (settled) return;
        settled = true;
        clearTimeout(settleTimer);
        d.row.removeEventListener('transitionend', onSettleEnd);
        finalize();
      };
      const onSettleEnd = (ev) => {
        if (ev.target === d.row && ev.propertyName === 'transform') finishSettle();
      };
      const settleTimer = setTimeout(finishSettle, 240);
      tabSettling = { row: d.row, flush: finishSettle };

      d.row.classList.remove('is-tab-dragging');
      d.row.classList.add('is-tab-settling');
      d.row.addEventListener('transitionend', onSettleEnd);
      const targetX = slotRect.left - wrapRect.left;
      const targetY = slotRect.top - wrapRect.top;
      void d.row.offsetWidth;
      d.row.style.transform = `translate3d(${targetX.toFixed(1)}px, ${targetY.toFixed(1)}px, 0) scale(1)`;
    }

    function cancelActiveDrag() {
      let didCancel = false;
      if (colDrag) {
        if (colDrag.started) {
          finishColDrag({ pointerId: colDrag.pointerId }, true);
          didCancel = true;
        } else {
          colDrag = null;
        }
      }
      if (tabDrag) {
        if (tabDrag.started) {
          finishTabDrag({ pointerId: tabDrag.pointerId }, true);
          didCancel = true;
        } else {
          tabDrag = null;
        }
      }
      return didCancel;
    }

    document.addEventListener('pointermove', onTabPointerMove);
    document.addEventListener('pointerup', (e) => finishTabDrag(e, false));
    document.addEventListener('pointercancel', (e) => finishTabDrag(e, true));
    window.addEventListener('blur', () => { cancelActiveDrag(); });
    board.addEventListener('click', (e) => {
      if (performance.now() < suppressTabClickUntil) {
        e.preventDefault();
        e.stopPropagation();
      }
    }, true);

    function render() {
      if (!snap) return;
      const spaces = snap.spaces;
      const realCount = spaces.filter((s) => !s.isDraft).length;
      setCount('spaces-count', realCount ? fmtNum(realCount) : '');
      const add = $('space-new');
      add.hidden = snap.isPrivate;
      add.disabled = realCount >= MAX_SPACES;
      add.title = add.disabled ? 'A window holds at most ' + MAX_SPACES + ' Spaces.' : 'New Space';
      if (snap.isPrivate || add.disabled) {
        if (draft.open) cancelDraft(false);
      }
      if (draft.open) renderInspectorProfiles();

      const active = document.activeElement;
      const activeKey = active && board.contains(active) ? active.dataset.key : '';

      const recs = spaces.map(syncColumn);
      const desiredCols = recs.map((r) => r.col);
      const desiredIds = new Set(spaces.map((s) => s.id));
      for (const oldId of [...colMap.keys()]) {
        if (!desiredIds.has(oldId)) {
          const stale = colMap.get(oldId);
          colMap.delete(oldId);
          if (stale && stale.col && stale.col.parentElement === board && !stale.col.classList.contains('is-col-exiting')) {
            stale.col.remove();
          }
        }
      }
      for (const child of [...board.children]) {
        if (child.classList.contains('is-col-exiting')) continue;
        if (!desiredIds.has(child.dataset.space)) child.remove();
      }
      const liveChildren = () => [...board.children].filter((c) => !c.classList.contains('is-col-exiting'));
      for (let i = 0; i < desiredCols.length; i++) {
        const col = desiredCols[i];
        const currentAt = liveChildren()[i];
        if (currentAt !== col) board.insertBefore(col, currentAt || null);
      }

      const entering = recs.filter((r) => r.justOpenedDraft);
      if (entering.length) {
        if (!prefersReducedMotion()) {
          for (const r of entering) r.col.classList.add('is-entering');
          void board.offsetWidth;
          for (const r of entering) {
            r.justOpenedDraft = false;
            r.col.classList.remove('is-entering');
          }
        } else {
          for (const r of entering) r.justOpenedDraft = false;
        }
      }

      if (activeKey && document.activeElement !== active) {
        const nextFocus = [...board.querySelectorAll('[data-key]')].find((elNode) => elNode.dataset.key === activeKey);
        if (nextFocus) nextFocus.focus({ preventScroll: true });
      }

      showEmpty('spaces', spaces.length ? '' : 'No Spaces', '');
      scheduleBoardArt();
      updateBoardScrollFades();
      requestAnimationFrame(updateBoardScrollFades);
    }

    function previewTab(d) {
      for (const s of previewSnap.spaces) {
        const i = s.tabs.findIndex((t) => (d.pinId ? t.pinId === d.pinId : t.index === d.index));
        if (i >= 0) return { s, i };
      }
      return null;
    }

    function moveTab(d, space, fresh, targetIndex) {
      // The index/pinId was read at dragstart; a snapshot since may have moved tabs.
      const still = fresh && fresh.spaces.some((s) =>
        s.id === d.spaceId && s.tabs.some((t) => (d.pinId ? t.pinId === d.pinId : t.index === d.index && t.url === d.url)),
      );
      if (!still) {
        failed('Not moved', 'the tab changed while it was dragged');
        return;
      }
      const sameSpace = d.spaceId === space.id;
      if (!live) {
        const at = previewTab(d);
        if (at) {
          const [t] = at.s.tabs.splice(at.i, 1);
          const dest = previewSnap.spaces.find((s) => s.id === space.id);
          if (dest) {
            const insertAt = Number.isInteger(targetIndex)
              ? Math.max(0, Math.min(dest.tabs.length, targetIndex))
              : dest.tabs.length;
            dest.tabs.splice(insertAt, 0, sameSpace ? t : { ...t, active: false });
          }
          adopt(previewSnap, ++seq);
        }
        preview((sameSpace ? 'reordered in ' : 'moved to ') + space.name + ', not saved');
        return;
      }
      if (sameSpace) {
        const src = snap && snap.spaces.find((s) => s.id === space.id);
        if (src) {
          const fromIdx = src.tabs.findIndex((t) => (d.pinId ? t.pinId === d.pinId : t.index === d.index && t.url === d.url));
          if (fromIdx >= 0) {
            const [t] = src.tabs.splice(fromIdx, 1);
            const insertAt = Number.isInteger(targetIndex)
              ? Math.max(0, Math.min(src.tabs.length, targetIndex))
              : src.tabs.length;
            src.tabs.splice(insertAt, 0, t);
            currentSpaces = snap;
            render();
          }
        }
        return;
      }
      const at = ++seq;
      const payload = { index: d.index, spaceId: space.id };
      if (d.pinId) payload.pinId = d.pinId;
      if (Number.isInteger(targetIndex)) payload.targetIndex = targetIndex;
      send('ass.library.moveTabToSpace', payload).then(
        (res) => {
          adopt(res, at);
          setStatus('saved', 'Moved to ' + space.name);
        },
        (reason) => failed('Not moved', reason),
      );
    }

    function closeTab(t) {
      if (t.pinned && (t.dormant || t.index < 0)) return;
      if (!live) {
        const at = previewTab(t);
        if (at) {
          if (t.pinned) {
            at.s.tabs[at.i] = { ...at.s.tabs[at.i], dormant: true, active: false, index: -1 };
          } else {
            at.s.tabs.splice(at.i, 1);
          }
        }
        adopt(previewSnap, ++seq);
        preview((t.pinned ? 'unloads “' : 'closes “') + t.title + '”');
        return;
      }
      const at = ++seq;
      const payload = { index: t.index };
      if (t.pinId) payload.pinId = t.pinId;
      if (t.pinned) payload.unpin = false;
      send('ass.library.closeTab', payload).then(
        (res) => adopt(res, at),
        (reason) => failed('Not closed', reason),
      );
    }

    function switchSpace(space) {
      if (space.isDraft) return;
      if (!live) {
        previewSnap.activeSpaceId = space.id;
        adopt(previewSnap, ++seq);
        preview('switches to ' + space.name + ' and closes');
        return;
      }
      const at = ++seq;
      send('ass.library.switchSpace', { id: space.id }).then(
        (res) => adopt(res, at),
        (reason) => failed('Not switched', reason),
      );
    }

    function activateTab(t) {
      if (!live) {
        preview('shows “' + t.title + '” and closes');
        return;
      }
      const at = ++seq;
      if (t.pinId && (t.dormant || t.index < 0)) {
        send('ass.library.activatePin', { pinId: t.pinId }).then(
          (res) => adopt(res, at),
          (reason) => failed('Not shown', reason),
        );
        return;
      }
      send('ass.library.activateTab', { index: t.index }).then(
        (res) => adopt(res, at),
        (reason) => failed('Not shown', reason),
      );
    }

    // ---- 3-Way Live-Preview New Space Inspector ----
    function buildIconGrid() {
      const nodes = SPACE_ICON_LIST.map(([id, label, parts]) => {
        const b = button('lib-icon-opt');
        b.setAttribute('role', 'radio');
        b.setAttribute('aria-checked', String(id === draft.icon));
        b.setAttribute('aria-label', label);
        b.title = label;
        b.dataset.icon = id;
        b.tabIndex = id === draft.icon ? 0 : -1;
        b.append(svg(parts, { trigger: 'parent' }));
        b.addEventListener('click', () => {
          setDraftIcon(id);
          onDraftEdit(true);
        });
        return b;
      });
      iconsBox.replaceChildren(...nodes);
      iconsBox.addEventListener('keydown', (e) => {
        const btns = [...iconsBox.querySelectorAll('.lib-icon-opt')];
        const i = btns.indexOf(e.target);
        if (i < 0) return;
        let next = -1;
        if (e.key === 'ArrowRight') next = (i + 1) % btns.length;
        else if (e.key === 'ArrowLeft') next = (i - 1 + btns.length) % btns.length;
        else if (e.key === 'ArrowDown') next = Math.min(i + 9, btns.length - 1);
        else if (e.key === 'ArrowUp') next = Math.max(i - 9, 0);
        if (next < 0) return;
        e.preventDefault();
        setDraftIcon(btns[next].dataset.icon);
        btns[next].focus();
        onDraftEdit(true);
      });
    }

    function setDraftIcon(id) {
      draft.icon = SPACE_ICONS.has(id) ? id : 'circle';
      for (const b of iconsBox.querySelectorAll('.lib-icon-opt')) {
        const on = b.dataset.icon === draft.icon;
        b.setAttribute('aria-checked', String(on));
        b.tabIndex = on ? 0 : -1;
      }
    }

    function renderInspectorProfiles() {
      const labels = [...new Set([
        'Personal',
        ...(snap ? snap.profiles : []),
        ...(snap ? snap.spaces.map((s) => s.profileLabel) : []),
        ...localProfiles,
        draft.profileLabel,
      ].filter(Boolean))];
      if (!labels.includes(draft.profileLabel)) draft.profileLabel = labels[0] || 'Personal';
      const nodes = labels.map((label) => {
        const b = button('lib-pill-btn');
        b.setAttribute('aria-pressed', String(label === draft.profileLabel));
        const mono = el('span', 'lib-pill-mono', letterOf(label));
        mono.setAttribute('aria-hidden', 'true');
        b.append(mono, el('span', '', label));
        b.addEventListener('click', () => {
          draft.profileLabel = label;
          renderInspectorProfiles();
          onDraftEdit(true);
        });
        return b;
      });
      const add = button('lib-pill-btn add');
      add.setAttribute('aria-expanded', String(!profileNewRow.hidden));
      add.append(svg(ICON.plus), el('span', '', 'Profile'));
      add.addEventListener('click', () => toggleNewProfile(profileNewRow.hidden));
      profilesBox.replaceChildren(...nodes, add);
    }

    function toggleNewProfile(open) {
      profileNewRow.hidden = !open;
      profileInput.value = '';
      renderInspectorProfiles();
      if (open) requestAnimationFrame(() => profileInput.focus());
    }

    function commitNewProfile() {
      const label = profileInput.value.trim().slice(0, 24);
      if (!label) {
        profileInput.focus();
        return;
      }
      if (!localProfiles.includes(label)) localProfiles.push(label);
      if (live) {
        try { chrome.send('ass.library.createProfile', [{ name: label }]); } catch (_) {}
      }
      draft.profileLabel = label;
      toggleNewProfile(false);
      onDraftEdit(true);
    }

    profileAddBtn.addEventListener('click', commitNewProfile);
    profileCancelBtn.addEventListener('click', () => toggleNewProfile(false));
    profileInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' && !e.isComposing) {
        e.preventDefault();
        commitNewProfile();
      }
    });

    function matchSpaceThemeId(ink, ground) {
      const i = (ink || '').toLowerCase();
      const g = (ground || '').toLowerCase();
      for (const [id, , pair] of SPACE_THEMES) {
        if (pair && pair[0] === i && pair[1] === g) return id;
      }
      return 'custom';
    }

    function applyColorStudioValue(v, commit) {
      if (studioSyncing) return;
      if (!v || v.mode === 'inherit' || v.mode === 'system' || !v.ink || !v.ground) {
        draft.themeId = 'inherit';
        draft.customArtInk = '';
        draft.customButton = '';
      } else {
        const inkHex = v.ink.toLowerCase();
        const groundHex = v.ground.toLowerCase();
        const artHex = HEX_RE.test(v.artInk || '') ? v.artInk.toLowerCase() : '';
        const btnHex = HEX_RE.test(v.button || '') ? v.button.toLowerCase() : '';
        const hasCustomExtras = (artHex && artHex !== inkHex) || (btnHex && btnHex !== inkHex);
        const matched = hasCustomExtras ? 'custom' : matchSpaceThemeId(inkHex, groundHex);
        draft.themeId = matched;
        draft.customInk = inkHex;
        draft.customGround = groundHex;
        draft.customArtInk = artHex;
        draft.customButton = btnHex;
      }
      syncCreateButton();
      onDraftEdit(Boolean(commit));
    }

    function buildThemeGrid() {
      if (!colorStudioHost || !window.assColorPicker || spaceColorStudio) return;
      spaceColorStudio = window.assColorPicker.mount(colorStudioHost, {
        compact: true,
        allowInherit: true,
        value: { mode: 'inherit' },
        onPreview: (v) => applyColorStudioValue(v, false),
        onChange: (v) => applyColorStudioValue(v, true),
      });
    }

    function setDraftTheme(id) {
      draft.themeId = SPACE_THEME_MAP.has(id) ? id : 'inherit';
      if (spaceColorStudio) {
        studioSyncing = true;
        try {
          const preset = SPACE_THEME_MAP.get(draft.themeId);
          if (draft.themeId === 'inherit') {
            spaceColorStudio.setValue({ mode: 'inherit' });
          } else if (draft.themeId === 'custom') {
            spaceColorStudio.setValue({
              mode: 'custom',
              ink: draft.customInk,
              ground: draft.customGround,
              artInk: draft.customArtInk || null,
              button: draft.customButton || null,
            });
          } else if (preset && preset.pair) {
            spaceColorStudio.setValue({
              mode: 'custom',
              ink: preset.pair[0],
              ground: preset.pair[1],
              artInk: null,
              button: null,
            });
          }
        } finally {
          studioSyncing = false;
        }
      }
      syncCreateButton();
    }

    const inspectorScroll = inspector.querySelector('.lib-inspector-scroll');
    bindScrollFades(artsBox, $('space-arts-wrap'), { vertical: false, horizontal: true });
    bindScrollFades(inspectorScroll);

    let artThumbFrame = 0;
    function buildArtStrip() {
      const catalog = getArtCatalog();
      const nodes = catalog.map(({ id, label }) => {
        const b = button('lib-art-opt');
        b.dataset.art = id;
        b.setAttribute('aria-pressed', String(id === draft.startArt.style));
        const canvas = el('canvas');
        canvas.setAttribute('aria-hidden', 'true');
        b.append(canvas, el('span', '', label));
        b.addEventListener('click', () => {
          setDraftArt(id);
          onDraftEdit(true);
        });
        return b;
      });
      artsBox.replaceChildren(...nodes);
      updateScrollFades(artsBox);
      drawArtStripThumbs();
    }

    function setDraftArt(style) {
      draft.startArt = { ...draft.startArt, style };
      for (const b of artsBox.querySelectorAll('.lib-art-opt')) {
        b.setAttribute('aria-pressed', String(b.dataset.art === style));
      }
    }

    function drawArtStripThumbs() {
      if (artThumbFrame) cancelAnimationFrame(artThumbFrame);
      const btns = [...artsBox.querySelectorAll('.lib-art-opt')];
      let idx = 0;
      const paint = () => {
        artThumbFrame = 0;
        if (inspector.hidden) return;
        const art = getDotArt();
        if (typeof art.renderArt !== 'function') return;
        const ink = getComputedStyle(document.documentElement).getPropertyValue('--ink').trim() || '#0a0a0a';
        const t = assTheme.current;
        const start = performance.now();
        while (idx < btns.length) {
          if (performance.now() - start > 6) {
            artThumbFrame = requestAnimationFrame(paint);
            return;
          }
          const b = btns[idx++];
          const canvas = b.querySelector('canvas');
          if (!canvas || !canvas.clientWidth) continue;
          art.renderArt(canvas, b.dataset.art, {
            motion: 'still',
            ink,
            pattern: t.pattern,
            shape: t.shape,
            density: t.density,
            alpha: b.dataset.art === 'mark' ? 1 : 0.72,
          });
        }
      };
      artThumbFrame = requestAnimationFrame(paint);
    }

    function resolveDraftColors() {
      if (draft.themeId === 'inherit') {
        return resolveSpaceColors({ themeId: 'inherit' });
      }
      if (draft.themeId === 'custom') {
        const hexOk = HEX_RE.test(draft.customInk) && HEX_RE.test(draft.customGround);
        if (hexOk && assTheme.ratio(draft.customInk, draft.customGround) >= CONTRAST_FLOOR) {
          const out = { ink: draft.customInk, ground: draft.customGround };
          if (HEX_RE.test(draft.customArtInk || '')) out.artInk = draft.customArtInk.toLowerCase();
          if (HEX_RE.test(draft.customButton || '')) out.button = draft.customButton.toLowerCase();
          return out;
        }
        return null;
      }
      const preset = SPACE_THEME_MAP.get(draft.themeId);
      return preset && preset.pair ? { ink: preset.pair[0], ground: preset.pair[1] } : null;
    }

    function draftPayload() {
      const name = (nameInput.value.trim() || 'New Space').slice(0, 24);
      const payload = {
        name,
        icon: draft.icon,
        profileLabel: draft.profileLabel || 'Personal',
        themeId: draft.themeId,
        startArt: {
          style: draft.startArt.style || 'mark',
          motion: draft.startArt.motion || 'gentle',
        },
      };
      if (draft.themeId === 'custom') {
        payload.customInk = draft.customInk;
        payload.customGround = draft.customGround;
        if (HEX_RE.test(draft.customArtInk || '')) payload.customArtInk = draft.customArtInk.toLowerCase();
        if (HEX_RE.test(draft.customButton || '')) payload.customButton = draft.customButton.toLowerCase();
      }
      return payload;
    }

    function applyDraftVisualsToCol() {
      const col = board.querySelector('.lib-col[data-draft="true"]:not(.is-col-exiting)');
      if (!col) return;
      const p = draftPayload();
      const colors = resolveDraftColors();
      if (colors) applyScopedTheme(col, colors);
      else clearScopedTheme(col);

      col.setAttribute('aria-label', p.name + ' Space, current');
      const nameEl = col.querySelector('.lib-col-name');
      if (nameEl) {
        nameEl.textContent = p.name;
        nameEl.title = p.name;
      }

      const icoEl = col.querySelector('.lib-space-ico');
      if (icoEl) setSpaceIconBox(icoEl, { icon: p.icon, name: p.name });

      const meta = col.querySelector('.lib-col-meta');
      if (meta) {
        meta.replaceChildren(
          ...(p.profileLabel ? [pill(p.profileLabel)] : []),
          el('span', 'num', 'Draft'),
        );
      }

      const spaceObj = { startArt: { style: p.startArt.style, motion: p.startArt.motion, imageGrid: draft.startArt.imageGrid } };
      renderCanvasArt(col.querySelector('.lib-col-head-art'), spaceObj, colors, 0.16);
      renderCanvasArt(col.querySelector('.lib-col-empty-art'), spaceObj, colors, 0.34);
    }

    function sendDraftUpdate() {
      clearTimeout(draftSyncTimer);
      draftSyncTimer = 0;
      if (!draft.open) return;
      const p = draftPayload();
      if (!live) {
        const idx = previewSnap.spaces.findIndex((s) => s.id === '__draft__');
        if (idx >= 0) {
          const colors = resolveDraftColors();
          previewSnap.spaces[idx] = {
            ...previewSnap.spaces[idx],
            ...p,
            ink: colors ? colors.ink : '',
            ground: colors ? colors.ground : '',
            artInk: colors && colors.artInk ? colors.artInk : '',
            button: colors && colors.button ? colors.button : '',
          };
        }
        return;
      }
      const at = ++seq;
      send('ass.library.updateDraftSpace', p).then(
        (res) => adopt(res, at),
        () => {},
      );
    }

    function onDraftEdit(immediate) {
      err.hidden = true;
      syncCreateButton();
      applyDraftVisualsToCol();
      clearTimeout(draftSyncTimer);
      if (immediate) sendDraftUpdate();
      else draftSyncTimer = setTimeout(sendDraftUpdate, 36);
    }

    function syncCreateButton() {
      const named = nameInput.value.trim().length > 0;
      const hexOk = draft.themeId !== 'custom' || (
        HEX_RE.test(draft.customInk)
        && HEX_RE.test(draft.customGround)
      );
      const contrastOk = draft.themeId !== 'custom' || (hexOk && assTheme.ratio(draft.customInk, draft.customGround) >= CONTRAST_FLOOR);
      createBtn.disabled = creating || !named || !contrastOk;
    }

    let inspectorCloseEnd = null;
    function applyInspectorBoardPad(open) {
      const hasPad = board.classList.contains('has-inspector-pad');
      if (hasPad === open) return;
      const cols = [...board.querySelectorAll('.lib-col:not(.is-col-exiting)')];
      const reduced = prefersReducedMotion() || !cols.length || !board.offsetWidth;
      const before = new Map();
      if (!reduced) {
        for (const c of cols) before.set(c, c.getBoundingClientRect());
      }
      board.classList.toggle('has-inspector-pad', open);
      updateBoardScrollFades();
      if (reduced) return;
      const moved = [];
      for (const c of cols) {
        c.style.transition = 'none';
        c.style.transform = '';
      }
      for (const c of cols) {
        const prev = before.get(c);
        const now = c.getBoundingClientRect();
        const dx = prev.left - now.left;
        const dy = prev.top - now.top;
        if (Math.abs(dx) >= 0.5 || Math.abs(dy) >= 0.5) {
          c.style.transform = `translate3d(${dx.toFixed(1)}px, ${dy.toFixed(1)}px, 0)`;
          moved.push(c);
        }
      }
      if (!moved.length) return;
      void board.offsetWidth;
      for (const c of moved) {
        if (c._inspPadTimer) clearTimeout(c._inspPadTimer);
        c.style.transition = 'transform 240ms var(--ease-out)';
        c.style.transform = 'translate3d(0, 0, 0)';
        const cleanup = () => {
          if (c._inspPadTimer) {
            clearTimeout(c._inspPadTimer);
            c._inspPadTimer = 0;
          }
          c.style.transition = '';
          c.style.transform = '';
        };
        const onEnd = (ev) => {
          if (ev.target === c && ev.propertyName === 'transform') {
            c.removeEventListener('transitionend', onEnd);
            cleanup();
          }
        };
        c.addEventListener('transitionend', onEnd);
        c._inspPadTimer = setTimeout(() => {
          c.removeEventListener('transitionend', onEnd);
          cleanup();
        }, 280);
      }
    }

    function showInspectorDrawer() {
      clearTimeout(inspectorCloseTimer);
      inspectorCloseTimer = 0;
      if (inspectorCloseEnd) {
        inspector.removeEventListener('transitionend', inspectorCloseEnd);
        inspectorCloseEnd = null;
      }
      const wasHidden = inspector.hidden;
      inspector.hidden = false;
      if (wasHidden) {
        inspector.dataset.open = 'false';
        void inspector.offsetWidth;
      }
      inspector.dataset.open = 'true';
      applyInspectorBoardPad(true);
      requestAnimationFrame(() => {
        updateScrollFades(artsBox);
        updateScrollFades(inspectorScroll);
      });
    }

    function hideInspectorDrawer(immediate) {
      clearTimeout(inspectorCloseTimer);
      inspectorCloseTimer = 0;
      if (inspectorCloseEnd) {
        inspector.removeEventListener('transitionend', inspectorCloseEnd);
        inspectorCloseEnd = null;
      }
      clearTimeout(draftScrollTimer);
      draftScrollTimer = 0;
      inspector.dataset.open = 'false';
      applyInspectorBoardPad(false);
      const finishHide = () => {
        clearTimeout(inspectorCloseTimer);
        inspectorCloseTimer = 0;
        if (inspectorCloseEnd) {
          inspector.removeEventListener('transitionend', inspectorCloseEnd);
          inspectorCloseEnd = null;
        }
        if (inspector.dataset.open !== 'true') {
          inspector.hidden = true;
          updateBoardScrollFades();
        }
      };
      if (immediate || prefersReducedMotion() || inspector.hidden) {
        finishHide();
        return;
      }
      inspectorCloseEnd = (ev) => {
        if (ev.target === inspector && (ev.propertyName === 'transform' || ev.propertyName === 'opacity')) {
          finishHide();
        }
      };
      inspector.addEventListener('transitionend', inspectorCloseEnd);
      inspectorCloseTimer = setTimeout(finishHide, 300);
    }

    function scrollDraftIntoView() {
      clearTimeout(draftScrollTimer);
      draftScrollTimer = 0;
      requestAnimationFrame(() => {
        const col = board.querySelector('.lib-col[data-draft="true"]:not(.is-col-exiting)');
        if (!col) return;
        col.scrollIntoView({
          behavior: prefersReducedMotion() ? 'auto' : 'smooth',
          inline: 'end',
          block: 'nearest',
        });
        updateBoardScrollFades();
      });
    }

    buildIconGrid();
    buildThemeGrid();

    function openInspector() {
      if (opener.disabled || opener.hidden || draft.open) return;
      const activeSpace = snap && snap.spaces.find((s) => s.active);
      draft.open = true;
      draftJustOpened = true;
      draft.name = 'New Space';
      draft.icon = 'circle';
      draft.profileLabel = (activeSpace && activeSpace.profileLabel) || (snap && snap.profiles[0]) || 'Personal';
      draft.themeId = 'inherit';
      draft.customInk = '#eef4ff';
      draft.customGround = '#0a1628';
      draft.customArtInk = '';
      draft.customButton = '';
      draft.startArt = { style: 'mark', motion: 'gentle', imageGrid: null };

      err.hidden = true;
      profileNewRow.hidden = true;
      nameInput.value = draft.name;
      setDraftIcon(draft.icon);
      setDraftTheme(draft.themeId);
      showInspectorDrawer();
      buildArtStrip();
      setDraftArt(draft.startArt.style);
      renderInspectorProfiles();
      syncCreateButton();

      opener.setAttribute('aria-expanded', 'true');
      requestAnimationFrame(() => {
        nameInput.focus();
        nameInput.select();
      });

      if (!live) {
        preDraftActiveId = previewSnap.activeSpaceId;
        previewSnap.spaces = previewSnap.spaces.filter((s) => s.id !== '__draft__');
        previewSnap.spaces.push({
          id: '__draft__',
          isDraft: true,
          active: true,
          name: draft.name,
          icon: draft.icon,
          profileLabel: draft.profileLabel,
          themeId: draft.themeId,
          startArt: { ...draft.startArt },
          tabs: [],
        });
        previewSnap.activeSpaceId = '__draft__';
        adopt(previewSnap, ++seq);
        scrollDraftIntoView();
        return;
      }

      const at = ++seq;
      send('ass.library.beginDraftSpace', {}).then(
        (res) => {
          adopt(res, at);
          scrollDraftIntoView();
        },
        (reason) => failed('Could not start draft', reason),
      );
    }

    function detachExitingDraftColumn() {
      const draftCol = board.querySelector('.lib-col[data-draft="true"]:not(.is-col-exiting)');
      colMap.delete('__draft__');
      if (!draftCol) return null;
      if (prefersReducedMotion()) {
        draftCol.remove();
        return null;
      }
      const prevRect = draftCol.getBoundingClientRect();
      const left = draftCol.offsetLeft;
      const top = draftCol.offsetTop;
      const width = draftCol.offsetWidth;
      const height = draftCol.offsetHeight;
      draftCol.style.position = 'absolute';
      draftCol.style.left = left + 'px';
      draftCol.style.top = top + 'px';
      draftCol.style.width = width + 'px';
      draftCol.style.height = height + 'px';
      draftCol.style.margin = '0';
      draftCol.classList.remove('is-entering');
      void draftCol.offsetWidth;
      draftCol.classList.add('is-col-exiting');
      let done = false;
      const removeDraft = () => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        draftCol.removeEventListener('transitionend', onEnd);
        draftCol.remove();
        updateBoardScrollFades();
      };
      const onEnd = (ev) => {
        if (ev.target === draftCol && (ev.propertyName === 'opacity' || ev.propertyName === 'transform')) {
          removeDraft();
        }
      };
      draftCol.addEventListener('transitionend', onEnd);
      const timer = setTimeout(removeDraft, 220);
      return () => {
        if (!done && draftCol.isConnected) {
          const bRect = board.getBoundingClientRect();
          draftCol.style.left = (prevRect.left - bRect.left + board.scrollLeft) + 'px';
        }
      };
    }

    function cancelDraft(refocus) {
      if (!draft.open) return false;
      clearTimeout(draftSyncTimer);
      draft.open = false;
      draftJustOpened = false;
      const syncExitLeft = detachExitingDraftColumn();
      hideInspectorDrawer(false);
      profileNewRow.hidden = true;
      opener.setAttribute('aria-expanded', 'false');
      if (refocus && !opener.disabled) opener.focus();

      if (!live) {
        previewSnap.spaces = previewSnap.spaces.filter((s) => s.id !== '__draft__');
        if (preDraftActiveId) previewSnap.activeSpaceId = preDraftActiveId;
        adopt(previewSnap, ++seq);
        if (syncExitLeft) syncExitLeft();
        return true;
      }
      if (syncExitLeft) syncExitLeft();
      const at = ++seq;
      send('ass.library.cancelDraftSpace', {}).then(
        (res) => adopt(res, at),
        () => {},
      );
      return true;
    }

    opener.addEventListener('click', () => (draft.open ? cancelDraft(true) : openInspector()));
    $('space-cancel').addEventListener('click', () => cancelDraft(true));
    $('space-cancel-top').addEventListener('click', () => cancelDraft(true));
    nameInput.addEventListener('input', () => {
      draft.name = nameInput.value;
      onDraftEdit(false);
    });

    form.addEventListener('submit', (e) => {
      e.preventDefault();
      syncCreateButton();
      if (createBtn.disabled || creating) return;
      clearTimeout(draftSyncTimer);
      const payload = draftPayload();

      if (!live) {
        const colors = resolveDraftColors();
        const id = payload.name.toLowerCase().replace(/[^a-z0-9]+/g, '-') + '-' + previewSnap.spaces.length;
        previewSnap.spaces = previewSnap.spaces.filter((s) => s.id !== '__draft__');
        previewSnap.spaces.push({
          id,
          ...payload,
          ink: colors ? colors.ink : '',
          ground: colors ? colors.ground : '',
          artInk: colors && colors.artInk ? colors.artInk : '',
          button: colors && colors.button ? colors.button : '',
          tabs: [],
        });
        previewSnap.activeSpaceId = id;
        draft.open = false;
        draftJustOpened = false;
        hideInspectorDrawer(false);
        opener.setAttribute('aria-expanded', 'false');
        adopt(previewSnap, ++seq);
        requestAnimationFrame(() => {
          const col = board.querySelector('.lib-col[data-space="' + id + '"]');
          if (col) col.scrollIntoView({
            behavior: prefersReducedMotion() ? 'auto' : 'smooth',
            inline: 'nearest',
            block: 'nearest',
          });
          opener.focus();
        });
        preview('Space not saved');
        return;
      }

      creating = true;
      syncCreateButton();
      const at = ++seq;
      send('ass.library.commitDraftSpace', payload).then(
        (res) => {
          creating = false;
          draft.open = false;
          draftJustOpened = false;
          hideInspectorDrawer(false);
          profileNewRow.hidden = true;
          opener.setAttribute('aria-expanded', 'false');
          adopt(res, at);
          setStatus('saved', 'Created ' + payload.name);
          requestAnimationFrame(() => {
            const newId = res && res.activeSpaceId;
            const col = newId && board.querySelector('.lib-col[data-space="' + newId + '"]');
            if (col) col.scrollIntoView({
              behavior: prefersReducedMotion() ? 'auto' : 'smooth',
              inline: 'nearest',
              block: 'nearest',
            });
            opener.focus();
          });
        },
        (reason) => {
          creating = false;
          syncCreateButton();
          const why = String(reason);
          err.textContent =
            why === 'space limit reached' ? 'A window holds at most ' + MAX_SPACES + ' Spaces.' :
            why === 'invalid space name' ? 'That name cannot be used.' :
            'Not created: ' + why;
          err.hidden = false;
          nameInput.focus();
        },
      );
    });

    function load() {
      if (!live) {
        adopt(previewSnap, ++seq);
        return;
      }
      const at = ++seq;
      send('ass.library.listSpaces').then(
        (res) => {
          if (!adopt(res, at)) failed('Could not load', 'no answer from the browser');
        },
        (reason) => failed('Could not load', reason),
      );
    }

    function escape() {
      if (cancelActiveDrag()) return true;
      if (draft.open && !profileNewRow.hidden) {
        toggleNewProfile(false);
        const addBtn = profilesBox.querySelector('.lib-pill-btn.add');
        if (addBtn) addBtn.focus();
        return true;
      }
      return cancelDraft(true);
    }

    assTheme.addWebUIListener('ass-spaces-changed', (res) => adopt(res, ++seq));
    return {
      load,
      escape,
      loaded: () => !!snap,
      cancelDraft: () => cancelDraft(false),
      cancelDrag: cancelActiveDrag,
      isDragging: () => Boolean((tabDrag && tabDrag.started) || tabSettling || (colDrag && colDrag.started) || colSettling),
      redrawArt: () => {
        for (const c of board.querySelectorAll('.lib-col-head-art, .lib-col-empty-art')) c._artSig = '';
        scheduleBoardArt();
        if (draft.open) drawArtStripThumbs();
      },
      refreshTheme: ({ reload = true } = {}) => {
        if (snap && !(tabDrag && tabDrag.started) && !tabSettling && !(colDrag && colDrag.started) && !colSettling) {
          render();
        }
        if (draft.open) applyDraftVisualsToCol();
        for (const c of board.querySelectorAll('.lib-col-head-art, .lib-col-empty-art')) c._artSig = '';
        scheduleBoardArt();
        if (draft.open) drawArtStripThumbs();
        if (live && reload && snap) load();
      },
      refreshScrollFades: () => {
        updateBoardScrollFades();
        for (const b of board.querySelectorAll('.lib-col-body')) updateScrollFades(b);
        if (draft.open) {
          updateScrollFades(artsBox);
          updateScrollFades(inspectorScroll);
        }
      },
    };
  })();

  // ============================================================================
  // History
  // ============================================================================
  sections.history = (() => {
    const GROUPS = ['today', 'yesterday', 'earlier'];
    const WHEN_FILTERS = ['all', 'today', 'week', 'month'];
    const SORTS = ['date', 'site', 'most', 'last'];
    const SCOPES = ['history', 'closed'];
    const GROUP_LABEL = { today: 'Today', yesterday: 'Yesterday', earlier: 'Earlier' };
    const WHEN_EMPTY = { today: 'today', week: 'this week', month: 'this month' };
    const SAMPLE_CLOSED = [
      { sessionId: 101, title: 'WebContents — Chromium Docs', url: 'https://chromium.googlesource.com/chromium/src/+/main/content/public/browser/', host: 'chromium.googlesource.com', timestampMs: NOW - 180000, group: 'today', groupLabel: 'Today', timeLabel: '5:15 AM' },
      { sessionId: 102, title: 'Zen Browser Motion Specs', url: 'https://docs.zen-browser.app/', host: 'docs.zen-browser.app', timestampMs: NOW - 1400000, group: 'today', groupLabel: 'Today', timeLabel: '4:52 AM' },
    ];
    const filter = $('history-filter');
    const scroller = $('history-scroll');
    const list = $('history-list');
    const detail = $('history-detail');
    const toolsOpen = $('history-tools-open');
    const toolsDone = $('history-tools-done');
    const bar = $('history-clear-bar');
    const opener = $('history-clear-open');
    const closeTools = wireTools(toolsOpen, $('history-tools'));
    if (toolsDone) toolsDone.addEventListener('click', () => { closeTools(); toolsOpen.focus(); });
    bindScrollFades(scroller, scroller, { vertical: true, horizontal: false });
    let entries = [];
    let closedEntries = [];
    let isPrivate = false;
    let hasMore = false;
    let loaded = false;
    let view = 'all';
    let sortBy = 'date';
    let scope = 'history';
    let range = 'hour';
    let shownQuery = '';
    let seq = 0;
    let timer = 0;
    let clearing = false;
    let shown = [];
    let selected = '';
    let detailKey = null;
    let previewData = SAMPLE_HISTORY.map((e) => ({ ...e }));
    let previewClosed = SAMPLE_CLOSED.map((e) => ({ ...e }));
    const pending = new Set();
    const keyOf = (e) => (e._closed ? ('closed:' + e.sessionId) : (e.url + '|' + e.visitTimeMs));

    function normalize(res) {
      const raw = res && Array.isArray(res.entries) ? res.entries : null;
      if (!raw) return null;
      return {
        isPrivate: res.isPrivate === true,
        hasMore: res.hasMore === true,
        entries: raw
          .filter((e) => e && typeof e.url === 'string' && e.url && Number.isFinite(e.visitTimeMs))
          .map((e) => ({
            url: e.url,
            title: str(e.title),
            host: str(e.host),
            visitTimeMs: e.visitTimeMs,
            visitCount: Math.max(1, num(e.visitCount) || 1),
            group: GROUPS.includes(e.group) ? e.group : 'earlier',
            groupLabel: str(e.groupLabel),
            dateLabel: str(e.dateLabel),
            timeLabel: str(e.timeLabel),
            favicon2Url: str(e.favicon2Url),
          })),
      };
    }

    function normalizeClosed(res) {
      const raw = res && Array.isArray(res.entries) ? res.entries : null;
      if (!raw) return null;
      return {
        isPrivate: res.isPrivate === true,
        entries: raw
          .filter((e) => e && Number.isInteger(e.sessionId) && typeof e.url === 'string' && e.url)
          .map((e) => ({
            _closed: true,
            sessionId: e.sessionId,
            url: e.url,
            title: str(e.title),
            host: str(e.host),
            visitTimeMs: num(e.timestampMs),
            visitCount: 1,
            group: GROUPS.includes(e.group) ? e.group : 'today',
            groupLabel: str(e.groupLabel, 'Recently closed'),
            dateLabel: str(e.groupLabel, 'Today'),
            timeLabel: str(e.timeLabel),
            favicon2Url: str(e.favicon2Url),
          })),
      };
    }

    function run() {
      clearTimeout(timer);
      const q = filter.value.trim();
      const at = ++seq;
      if (scope === 'closed') {
        const takeClosed = (res) => {
          const r = normalizeClosed(res);
          if (!r) return failed('Could not load', 'no answer from the browser');
          const needle = q.toLowerCase();
          closedEntries = r.entries.filter((e) => !needle || [e.title, e.url, e.host].some((s) => s.toLowerCase().includes(needle)));
          isPrivate = r.isPrivate;
          hasMore = false;
          shownQuery = q;
          loaded = true;
          render();
        };
        if (!live) {
          takeClosed({ entries: previewClosed });
          return;
        }
        send('ass.history.closedTabs').then(
          (res) => { if (at === seq) takeClosed(res); },
          (reason) => { if (at === seq) failed('Could not load', reason); },
        );
        return;
      }
      const take = (res) => {
        const r = normalize(res);
        if (!r) return failed('Could not load', 'no answer from the browser');
        entries = r.entries;
        isPrivate = r.isPrivate;
        hasMore = r.hasMore;
        shownQuery = q;
        loaded = true;
        render();
      };
      if (!live) {
        const needle = q.toLowerCase();
        take({ entries: previewData.filter((e) => !needle || [e.title, e.url, e.host].some((s) => s.toLowerCase().includes(needle))) });
        return;
      }
      send('ass.history.query', { query: q, maxCount: HISTORY_MAX }).then(
        (res) => {
          if (at === seq) take(res);
        },
        (reason) => {
          if (at === seq) failed('Could not load', reason);
        },
      );
    }
    filter.addEventListener('input', () => {
      clearTimeout(timer);
      timer = setTimeout(run, DEBOUNCE_MS);
    });

    function open(e, newTab) {
      if (e._closed) {
        if (live) {
          send('ass.history.reopenClosedTab', { sessionId: e.sessionId }).then(() => {
            closedEntries = closedEntries.filter((x) => x.sessionId !== e.sessionId);
            render();
            setStatus('saved', 'Reopened closed tab');
          }, () => open({ ...e, _closed: false }, true));
        } else {
          previewClosed = previewClosed.filter((x) => x.sessionId !== e.sessionId);
          closedEntries = closedEntries.filter((x) => x.sessionId !== e.sessionId);
          render();
          preview('reopens closed tab');
        }
        return;
      }
      if (live) chrome.send('ass.history.open', [{ url: e.url, newTab }]);
      else preview(newTab ? 'opens in a new tab' : 'opens here');
    }
    const titleOf = (e) => e.title || e.host || e.url;
    const dateLabelOf = (e) => {
      if (!Number.isFinite(e.visitTimeMs) || e.visitTimeMs <= 0) return '';
      if (Date.now() - e.visitTimeMs > SEVEN_DAYS_MS) return fmtDate(e.visitTimeMs) || e.dateLabel;
      if (e.group === 'earlier') return e.dateLabel || fmtDate(e.visitTimeMs);
      return e.groupLabel || GROUP_LABEL[e.group] || e.dateLabel;
    };
    const timeLabelOf = (e) => ((!Number.isFinite(e.visitTimeMs) || e.visitTimeMs <= 0) ? '' : e.timeLabel);
    const whenOf = (e) => [dateLabelOf(e), timeLabelOf(e)].filter(Boolean).join(', ');

    function matchesWhen(e, targetView, nowMs, todayStartMs) {
      if (targetView === 'all') return true;
      const t = num(e.visitTimeMs);
      if (targetView === 'today') return t ? t >= todayStartMs : e.group === 'today';
      if (targetView === 'week') return t ? t >= nowMs - 7 * DAY_MS : (e.group === 'today' || e.group === 'yesterday');
      if (targetView === 'month') return t ? t >= nowMs - 30 * DAY_MS : true;
      return true;
    }

    function row(e) {
      const title = titleOf(e);
      const place = e.host || e.url;
      const dl = dateLabelOf(e);
      const tl = timeLabelOf(e);
      const subText = sortBy === 'most' && e.visitCount > 1
        ? `${fmtNum(e.visitCount)} visits · ${place}`
        : (e.group === 'earlier' && dl ? dl + ' · ' + place : place);
      const o = option(keyOf(e), chip([e.favicon2Url], letterOf(e.host || e.url), 'small'), title,
        subText, tl ? el('span', 'lib-time num', tl) : null);
      o.title = title + '\n' + e.url;
      o.setAttribute('aria-label', title + ', ' + place + (tl ? ', ' + tl : ''));
      return o;
    }

    function render() {
      if (!loaded) return;
      const baseList = scope === 'closed' ? closedEntries : entries;
      const all = isPrivate ? [] : baseList.filter((e) => !pending.has(keyOf(e)));
      toolsOpen.disabled = isPrivate;
      if (isPrivate) closeTools();
      opener.disabled = clearing || isPrivate || scope === 'closed' || (!shownQuery && all.length === 0);
      if (opener.disabled && !clearing) closeConfirm(false);

      const nowMs = Date.now();
      const dMidnight = new Date(nowMs);
      dMidnight.setHours(0, 0, 0, 0);
      const todayStartMs = dMidnight.getTime();
      const counts = {
        all: all.length,
        today: all.filter((e) => matchesWhen(e, 'today', nowMs, todayStartMs)).length,
        week: all.filter((e) => matchesWhen(e, 'week', nowMs, todayStartMs)).length,
        month: all.filter((e) => matchesWhen(e, 'month', nowMs, todayStartMs)).length,
      };
      for (const n of $('history-views').querySelectorAll('[data-n]')) n.textContent = fmtNum(counts[n.dataset.n]);
      for (const b of $('history-views').querySelectorAll('[data-view]')) b.setAttribute('aria-pressed', String(b.dataset.view === view));
      for (const b of $('history-sort').querySelectorAll('[data-sort]')) b.setAttribute('aria-pressed', String(b.dataset.sort === sortBy));
      for (const b of $('history-scope').querySelectorAll('[data-scope]')) b.setAttribute('aria-pressed', String(b.dataset.scope === scope));
      filter.placeholder = scope === 'closed' ? 'Search closed tabs…' : 'Search history…';

      let filtered = all.filter((e) => matchesWhen(e, view, nowMs, todayStartMs));
      const groups = [];
      let ordered = [];

      if (sortBy === 'site') {
        const byHost = new Map();
        for (const e of filtered) {
          const h = e.host || 'Other';
          if (!byHost.has(h)) byHost.set(h, []);
          byHost.get(h).push(e);
        }
        const hostKeys = [...byHost.keys()].sort((a, b) => a.localeCompare(b));
        for (const hk of hostKeys) {
          const arr = byHost.get(hk).slice().sort((a, b) => b.visitTimeMs - a.visitTimeMs);
          groups.push(optionGroup('history-site-' + hk.replace(/[^a-z0-9]/gi, '_'), hk, arr.map(row)));
          ordered.push(...arr);
        }
      } else if (sortBy === 'most') {
        ordered = filtered.slice().sort((a, b) => (b.visitCount - a.visitCount) || (b.visitTimeMs - a.visitTimeMs));
        if (ordered.length) {
          groups.push(optionGroup('history-group-most', scope === 'closed' ? 'Closed tabs' : 'Most visited', ordered.map(row)));
        }
      } else {
        const sorted = filtered.slice().sort((a, b) => b.visitTimeMs - a.visitTimeMs);
        if (sortBy === 'last') {
          ordered = sorted;
          if (ordered.length) {
            groups.push(optionGroup('history-group-last', scope === 'closed' ? 'Recently closed' : 'Last visited', ordered.map(row)));
          }
        } else {
          for (const g of GROUPS) {
            const inGroup = sorted.filter((e) => e.group === g);
            if (inGroup.length) {
              groups.push(optionGroup('history-group-' + g, inGroup[0].groupLabel || GROUP_LABEL[g], inGroup.map(row)));
              ordered.push(...inGroup);
            }
          }
        }
      }
      shown = ordered;
      replaceKeepingFocus(list, groups, scroller);
      updateScrollFades(scroller);
      $('history-more').hidden = !hasMore || scope === 'closed' || shown.length === 0;

      if (isPrivate) showEmpty('history', 'Private window', 'Pages you visit in Private windows aren’t recorded to History.');
      else if (all.length === 0 && shownQuery) showEmpty('history', (scope === 'closed' ? 'No closed tab matches “' : 'No history matches “') + shownQuery + '”', '');
      else if (all.length === 0) showEmpty('history', scope === 'closed' ? 'No recently closed tabs' : 'No browsing history yet', '');
      else if (shown.length === 0) showEmpty('history', 'No visits ' + (WHEN_EMPTY[view] || 'in this range'), '');
      else showEmpty('history', '', '');

      if (!shown.some((e) => keyOf(e) === selected)) selected = shown.length ? keyOf(shown[0]) : '';
      markSelected(list, selected);
      renderDetail(false);
    }

    function select(key, instant) {
      selected = key;
      markSelected(list, key);
      renderDetail(Boolean(instant));
    }

    function renderDetail(instant) {
      const e = shown.find((x) => keyOf(x) === selected);
      const key = e ? selected : '';
      if (key === detailKey) return;
      detailKey = key;
      detail.dataset.instant = instant ? 'true' : 'false';
      if (!e) {
        detail.replaceChildren(detailEmpty(ICON.clock, 'Nothing selected', isPrivate ? '' : 'Pick a visit to see its address and open it.'));
        return;
      }
      const title = titleOf(e);
      const c = detailCard(chip([e.favicon2Url], letterOf(e.host || e.url), 'large'), title, e.host);
      const when = whenOf(e);
      const f = factList([[e._closed ? 'closed' : 'when', e._closed ? 'Closed' : 'Visited', when || 'Unknown'], ['site', 'Site', e.host]]);
      setFact(f, e._closed ? 'closed' : 'when', when);
      setFact(f, 'site', e.host);
      const acts = el('div', 'lib-card-actions');
      const pk = actionButton('Peek', ICON.peek, () => peek(e.url));
      pk.disabled = !isWeb(e.url);
      if (e._closed) {
        acts.append(
          actionButton('Reopen tab', null, () => open(e, false), true),
          pk,
          actionButton('Copy address', ICON.copy, () => copyUrl(e.url)),
        );
      } else {
        acts.append(
          actionButton('Open', null, () => open(e, false), true),
          actionButton('New tab', ICON.open, () => open(e, true)),
          pk,
          actionButton('Copy address', ICON.copy, () => copyUrl(e.url)),
          actionButton('Delete visit', ICON.trash, () => remove(e)),
        );
      }
      c.root.append(urlBox(e.url), f.dl, acts, spaceRow(() => e.url));
      detail.replaceChildren(c.root);
    }

    wireListbox(list, select, (key, newTab) => {
      const e = shown.find((x) => keyOf(x) === key);
      if (e) open(e, newTab);
    });
    for (const b of $('history-views').querySelectorAll('[data-view]')) {
      b.addEventListener('click', () => {
        view = WHEN_FILTERS.includes(b.dataset.view) ? b.dataset.view : 'all';
        render();
      });
    }
    for (const b of $('history-sort').querySelectorAll('[data-sort]')) {
      b.addEventListener('click', () => {
        sortBy = SORTS.includes(b.dataset.sort) ? b.dataset.sort : 'date';
        render();
      });
    }
    for (const b of $('history-scope').querySelectorAll('[data-scope]')) {
      b.addEventListener('click', () => {
        const nextScope = SCOPES.includes(b.dataset.scope) ? b.dataset.scope : 'history';
        if (nextScope === scope) return;
        scope = nextScope;
        if (scope === 'closed') closeConfirm(false);
        run();
      });
    }

    function remove(e) {
      const key = keyOf(e);
      if (pending.has(key)) return;
      const hadFocus = detail.contains(document.activeElement);
      const i = shown.findIndex((x) => keyOf(x) === key);
      const next = shown[i + 1] || shown[i - 1];
      if (selected === key) selected = next ? keyOf(next) : '';
      pending.add(key);
      render();
      if (hadFocus) focusSelected(list);
      if (!live) {
        pending.delete(key);
        previewData = previewData.filter((x) => keyOf(x) !== key);
        entries = entries.filter((x) => keyOf(x) !== key);
        render();
        preview('not removed');
        return;
      }
      send('ass.history.deleteItem', { url: e.url, visitTimeMs: e.visitTimeMs }).then(
        () => {
          pending.delete(key);
          entries = entries.filter((x) => keyOf(x) !== key);
          render();
          setStatus('saved', 'Removed from history');
        },
        (reason) => {
          pending.delete(key);
          render();
          failed('Not removed', reason);
        },
      );
    }

    // Clear a time range: an inline question under the filters.
    const syncRanges = () => {
      for (const b of $('history-ranges').querySelectorAll('[data-range]')) b.setAttribute('aria-pressed', String(b.dataset.range === range));
    };
    let confirmCloseTimer = 0;
    let confirmCloseEnd = null;
    function openConfirm() {
      if (opener.disabled) return;
      clearTimeout(confirmCloseTimer);
      confirmCloseTimer = 0;
      if (confirmCloseEnd) {
        bar.removeEventListener('transitionend', confirmCloseEnd);
        confirmCloseEnd = null;
      }
      range = 'hour';
      syncRanges();
      const wasHidden = bar.hidden;
      bar.hidden = false;
      if (wasHidden) {
        bar.dataset.open = 'false';
        bar.getBoundingClientRect();
      }
      bar.dataset.open = 'true';
      opener.setAttribute('aria-expanded', 'true');
      $('history-clear-cancel').focus();
      requestAnimationFrame(() => updateScrollFades(scroller));
    }
    function closeConfirm(refocus) {
      if (bar.hidden && bar.dataset.open !== 'true') return false;
      clearTimeout(confirmCloseTimer);
      confirmCloseTimer = 0;
      if (confirmCloseEnd) {
        bar.removeEventListener('transitionend', confirmCloseEnd);
        confirmCloseEnd = null;
      }
      bar.dataset.open = 'false';
      opener.setAttribute('aria-expanded', 'false');
      if (refocus && !opener.disabled && !opener.closest('[hidden]')) opener.focus();
      const finish = () => {
        clearTimeout(confirmCloseTimer);
        confirmCloseTimer = 0;
        if (confirmCloseEnd) {
          bar.removeEventListener('transitionend', confirmCloseEnd);
          confirmCloseEnd = null;
        }
        if (bar.dataset.open !== 'true') {
          bar.hidden = true;
          updateScrollFades(scroller);
        }
      };
      if (prefersReducedMotion()) {
        finish();
        return true;
      }
      confirmCloseEnd = (ev) => {
        if (ev.target === bar && ev.propertyName === 'grid-template-rows') finish();
      };
      bar.addEventListener('transitionend', confirmCloseEnd);
      confirmCloseTimer = setTimeout(finish, 260);
      return true;
    }
    opener.addEventListener('click', () => (bar.dataset.open === 'true' ? closeConfirm(true) : openConfirm()));
    $('history-clear-cancel').addEventListener('click', () => closeConfirm(true));
    for (const b of $('history-ranges').querySelectorAll('[data-range]')) {
      b.addEventListener('click', () => {
        range = b.dataset.range;
        syncRanges();
      });
    }
    function setClearing(on) {
      clearing = on;
      bar.setAttribute('aria-busy', String(on));
      $('history-clear-go').disabled = on;
      $('history-clear-cancel').disabled = on;
      $('history-clear-go').textContent = on ? 'Clearing…' : 'Clear history';
    }
    $('history-clear-go').addEventListener('click', () => {
      if (clearing) return;
      if (!live) {
        const cutoff = { hour: 1, day: 4, week: 7, all: Infinity }[range];
        previewData = previewData.slice(Math.min(cutoff, previewData.length));
        closeConfirm(true);
        run();
        preview('nothing was cleared');
        return;
      }
      setClearing(true);
      setStatus('saving', 'Clearing…');
      send('ass.history.clearAll', { range }).then(
        () => {
          setClearing(false);
          closeConfirm(false);
          setStatus('saved', 'History cleared');
          run();
          (opener.disabled ? filter : opener).focus();
        },
        (reason) => {
          setClearing(false);
          failed('Not cleared', reason);
        },
      );
    });

    function escape(e) {
      if (!clearing && bar.dataset.open === 'true' && closeConfirm(true)) return true;
      if (closeTools()) {
        toolsOpen.focus();
        return true;
      }
      if (e.target === filter && filter.value) {
        filter.value = '';
        run();
        return true;
      }
      return false;
    }

    assTheme.addWebUIListener('ass-history-changed', () => {
      if (loaded) run();
    });
    return { load: run, escape, loaded: () => loaded, refreshScrollFades: () => updateScrollFades(scroller) };
  })();

  // ============================================================================
  // Bookmarks
  // ============================================================================
  sections.bookmarks = (() => {
    const filter = $('bookmarks-filter');
    const scroller = $('bookmarks-scroll');
    const list = $('bookmarks-list');
    const detail = $('bookmarks-detail');
    const toolsOpen = $('bookmarks-tools-open');
    const closeTools = wireTools(toolsOpen, $('bookmarks-tools'));
    bindScrollFades(scroller, scroller, { vertical: true, horizontal: false });
    let items = [];
    let loaded = false;
    let shownQuery = '';
    let folder = '';
    let seq = 0;
    let timer = 0;
    let shown = [];
    let selected = '';
    let detailKey = null;
    let previewData = SAMPLE_BOOKMARKS.map((b) => ({ ...b }));
    const pending = new Set();
    const NO_FOLDER = 'Other bookmarks';

    function normalize(res) {
      const raw = res && Array.isArray(res.items) ? res.items : null;
      if (!raw) return null;
      return raw
        .filter((b) => b && typeof b.id === 'string' && b.id && typeof b.url === 'string' && b.url)
        .map((b) => ({
          id: b.id,
          title: str(b.title),
          url: b.url,
          host: str(b.host),
          folder: str(b.folder),
          favicon2Url: str(b.favicon2Url),
        }));
    }
    function take(res, q) {
      const next = normalize(res);
      if (!next) {
        failed('Could not load', 'no answer from the browser');
        return;
      }
      items = next;
      shownQuery = q;
      loaded = true;
      render();
    }

    function run() {
      clearTimeout(timer);
      const q = filter.value.trim();
      const at = ++seq;
      if (!live) {
        const needle = q.toLowerCase();
        take({ items: previewData.filter((b) => !needle || [b.title, b.url, b.folder].some((s) => s.toLowerCase().includes(needle))) }, q);
        return;
      }
      send('ass.bookmarks.list', { query: q }).then(
        (res) => {
          if (at === seq) take(res, q);
        },
        (reason) => {
          if (at === seq) failed('Could not load', reason);
        },
      );
    }
    filter.addEventListener('input', () => {
      clearTimeout(timer);
      timer = setTimeout(run, DEBOUNCE_MS);
    });

    const titleOf = (b) => b.title || b.host || b.url;
    function row(b) {
      const title = titleOf(b);
      const o = option(b.id, chip([b.favicon2Url], letterOf(b.host || b.url), 'small'), title, b.host || b.url);
      o.title = title + '\n' + b.url;
      o.setAttribute('aria-label', title + ', ' + (b.host || b.url) + (b.folder ? ', in ' + b.folder : ''));
      return o;
    }

    function open(b) {
      if (live) chrome.send('ass.bookmarks.open', [{ url: b.url, newTab: true }]);
      else preview('opens in a new tab');
    }

    function render() {
      if (!loaded) return;
      const visible = items.filter((b) => !pending.has(b.id));
      const folders = [...new Set(visible.map((b) => b.folder || NO_FOLDER))];
      if (folder && !folders.includes(folder)) folder = '';
      toolsOpen.hidden = folders.length < 2;
      if (toolsOpen.hidden) closeTools();
      replaceKeepingFocus($('bookmarks-folders'), ['', ...folders].map((f) => {
        const b = button('', f || 'All');
        b.dataset.key = 'folder:' + f;
        b.setAttribute('aria-pressed', String(f === folder));
        b.addEventListener('click', () => {
          folder = f;
          render();
        });
        return b;
      }));
      toolsOpen.setAttribute('aria-label', folder ? 'Folder: ' + folder : 'Filter by folder');

      const inView = visible.filter((b) => !folder || (b.folder || NO_FOLDER) === folder);
      const order = [];
      const by = new Map();
      for (const b of inView) {
        const f = b.folder || NO_FOLDER;
        if (!by.has(f)) {
          by.set(f, []);
          order.push(f);
        }
        by.get(f).push(b);
      }
      replaceKeepingFocus(list, order.map((f, i) => optionGroup('bookmarks-group-' + i, f, by.get(f).map(row))), scroller);
      updateScrollFades(scroller);
      shown = order.flatMap((f) => by.get(f));

      if (shown.length) showEmpty('bookmarks', '', '');
      else if (shownQuery) showEmpty('bookmarks', 'No bookmark matches “' + shownQuery + '”', '');
      else showEmpty('bookmarks', 'No bookmarks yet', 'Press ⌘D on a page to bookmark it.');

      if (!shown.some((b) => b.id === selected)) selected = shown.length ? shown[0].id : '';
      markSelected(list, selected);
      renderDetail(false);
    }

    function select(key, instant) {
      selected = key;
      markSelected(list, key);
      renderDetail(Boolean(instant));
    }

    function renderDetail(instant) {
      const b = shown.find((x) => x.id === selected);
      const key = b ? selected : '';
      if (key === detailKey) return;
      detailKey = key;
      detail.dataset.instant = instant ? 'true' : 'false';
      if (!b) {
        detail.replaceChildren(detailEmpty(ICON.bookmark, 'Nothing selected', 'Pick a bookmark to see its address and open it.'));
        return;
      }
      const c = detailCard(chip([b.favicon2Url], letterOf(b.host || b.url), 'large'), titleOf(b), b.host);
      const f = factList([['folder', 'Folder', b.folder], ['site', 'Site', b.host]]);
      setFact(f, 'folder', b.folder);
      setFact(f, 'site', b.host);
      const acts = el('div', 'lib-card-actions');
      const pk = actionButton('Peek', ICON.peek, () => peek(b.url));
      pk.disabled = !isWeb(b.url);
      acts.append(
        actionButton('Open', ICON.open, () => open(b), true),
        pk,
        actionButton('Copy address', ICON.copy, () => copyUrl(b.url)),
        actionButton('Remove bookmark', ICON.trash, () => remove(b)),
      );
      c.root.append(urlBox(b.url), f.dl, acts, spaceRow(() => b.url));
      detail.replaceChildren(c.root);
    }

    wireListbox(list, select, (key) => {
      const b = shown.find((x) => x.id === key);
      if (b) open(b);
    });

    function remove(b) {
      if (pending.has(b.id)) return;
      const hadFocus = detail.contains(document.activeElement);
      const i = shown.findIndex((x) => x.id === b.id);
      const next = shown[i + 1] || shown[i - 1];
      if (selected === b.id) selected = next ? next.id : '';
      pending.add(b.id);
      render();
      if (hadFocus) focusSelected(list);
      if (!live) {
        pending.delete(b.id);
        previewData = previewData.filter((x) => x.id !== b.id);
        items = items.filter((x) => x.id !== b.id);
        render();
        preview('not removed');
        return;
      }
      const q = filter.value.trim();
      const at = ++seq;
      send('ass.bookmarks.remove', { id: b.id, query: q }).then(
        (res) => {
          pending.delete(b.id);
          if (at === seq) take(res, q);
          else render();
          setStatus('saved', 'Bookmark removed');
        },
        (reason) => {
          pending.delete(b.id);
          render();
          failed('Not removed', reason);
        },
      );
    }

    function escape(e) {
      if (closeTools()) {
        toolsOpen.focus();
        return true;
      }
      if (e.target === filter && filter.value) {
        filter.value = '';
        run();
        return true;
      }
      return false;
    }
    return { load: run, escape, loaded: () => loaded, refreshScrollFades: () => updateScrollFades(scroller) };
  })();

  // ============================================================================
  // Downloads
  // ============================================================================
  sections.downloads = (() => {
    const STATES = ['in_progress', 'paused', 'complete', 'cancelled', 'interrupted'];
    const RING_R = 15.5;
    const RING_C = +(2 * Math.PI * RING_R).toFixed(2);
    const AUDIO_EXTS = new Set(['mp3', 'wav', 'flac', 'aac', 'm4a', 'ogg', 'opus', 'aiff']);
    const VIDEO_EXTS = new Set(['mp4', 'mov', 'mkv', 'webm', 'avi', 'm4v']);
    const IMAGE_EXTS = new Set(['png', 'jpg', 'jpeg', 'gif', 'webp', 'svg', 'heic', 'avif', 'ico', 'tiff', 'bmp']);
    const ARCHIVE_EXTS = new Set(['zip', 'tar', 'gz', 'tgz', 'bz2', 'xz', '7z', 'rar', 'dmg', 'pkg', 'iso', 'deb', 'rpm']);
    const CODE_EXTS = new Set(['js', 'ts', 'jsx', 'tsx', 'mjs', 'cjs', 'py', 'rs', 'go', 'c', 'cpp', 'h', 'cc', 'css', 'scss', 'html', 'json', 'yaml', 'yml', 'toml', 'xml', 'sh', 'sql', 'swift', 'rb', 'php']);
    const DOC_EXTS = new Set(['pdf', 'doc', 'docx', 'xls', 'xlsx', 'ppt', 'pptx', 'txt', 'md', 'csv', 'rtf', 'pages', 'numbers', 'key', 'epub']);

    const filter = $('downloads-filter');
    const clear = $('downloads-clear');
    const toolsOpen = $('downloads-tools-open');
    const toolsDone = $('downloads-tools-done');
    const removeMissingBtn = $('downloads-remove-missing');
    const closeTools = wireTools(toolsOpen, $('downloads-tools'));
    if (toolsDone) toolsDone.addEventListener('click', () => { closeTools(); toolsOpen.focus(); });
    const scroller = $('downloads-scroll');
    const list = $('downloads-list');
    const detail = $('downloads-detail');
    const exitLayer = el('div', 'dl-exit-layer');
    exitLayer.setAttribute('aria-hidden', 'true');
    if (scroller && !scroller.querySelector('.dl-exit-layer')) scroller.prepend(exitLayer);
    bindScrollFades(scroller, scroller, { vertical: true, horizontal: false });

    let items = [];
    let statusFilter = 'all';
    let typeFilter = 'all';
    let loaded = false;
    let hasRenderedOnce = false;
    let lastFilterKey = '';
    let seq = 0;
    let applied = 0;
    let clearTimer = 0;
    let shown = [];
    let selected = null;
    let detailId;
    let dref = null;
    const busy = new Set();
    const prevStates = new Map();
    const justCompletedTimers = new Map();
    let contextCleanup = null;
    let previewMenuCleanup = null;

    function pauseIcon() {
      const s = document.createElementNS(SVG_NS, 'svg');
      s.setAttribute('viewBox', '0 0 24 24');
      s.setAttribute('aria-hidden', 'true');
      const p = document.createElementNS(SVG_NS, 'path');
      p.setAttribute('d', 'M9 6.5V17.5M15 6.5V17.5');
      p.setAttribute('stroke-width', '2');
      s.append(p);
      return s;
    }

    function extOf(d) {
      const explicit = str(d.ext).replace(/^\./, '').trim();
      if (/^[a-z0-9]{1,4}$/i.test(explicit)) return explicit.toUpperCase();
      const fn = str(d.filename);
      const dot = fn.lastIndexOf('.');
      if (dot <= 0 || dot >= fn.length - 1) return '';
      const raw = fn.slice(dot + 1);
      return /^[a-z0-9]{1,4}$/i.test(raw) ? raw.toUpperCase() : '';
    }

    function categoryIconFor(d, danger) {
      if (danger) return ICON.warn;
      const ext = extOf(d).toLowerCase();
      const m = str(d.mimeType).toLowerCase();
      if (m.startsWith('audio/') || AUDIO_EXTS.has(ext)) return ICON.audio;
      if (m.startsWith('video/') || VIDEO_EXTS.has(ext)) return 'play';
      if (m.startsWith('image/') || IMAGE_EXTS.has(ext)) return ICON.image;
      if (ARCHIVE_EXTS.has(ext) || m.includes('zip') || m.includes('gzip') || m.includes('tar') || m.includes('diskimage')) return ICON.archive;
      if (CODE_EXTS.has(ext)) return ICON.code;
      if (m.startsWith('text/') || m === 'application/pdf' || DOC_EXTS.has(ext)) return ICON.doc;
      return ICON.file;
    }

    function createDownloadBadge(size) {
      const wrap = el('span', 'lib-dl-badge' + (size ? ' ' + size : ''));
      wrap.setAttribute('aria-hidden', 'true');
      const ico = el('span', 'lib-dl-ico');
      const extPill = el('span', 'lib-dl-ext');
      const ringSvg = document.createElementNS(SVG_NS, 'svg');
      ringSvg.setAttribute('class', 'lib-dl-ring');
      ringSvg.setAttribute('viewBox', '0 0 36 36');
      const track = document.createElementNS(SVG_NS, 'circle');
      track.setAttribute('class', 'lib-dl-ring-track');
      track.setAttribute('cx', '18');
      track.setAttribute('cy', '18');
      track.setAttribute('r', String(RING_R));
      const arc = document.createElementNS(SVG_NS, 'circle');
      arc.setAttribute('class', 'lib-dl-ring-arc');
      arc.setAttribute('cx', '18');
      arc.setAttribute('cy', '18');
      arc.setAttribute('r', String(RING_R));
      ringSvg.append(track, arc);
      ringSvg.setAttribute('hidden', '');
      const chk = el('span', 'lib-dl-check');
      chk.append(svg(ICON.check, { stroke: 2 }));
      wrap.append(ico, extPill, ringSvg, chk);
      return { wrap, ico, extPill, ringSvg, arc };
    }

    function syncDownloadBadge(b, d, pct, active, danger, dim) {
      const iconName = categoryIconFor(d, danger);
      const ext = extOf(d);
      if (b.iconName !== iconName) {
        b.iconName = iconName;
        b.ico.replaceChildren(svg(iconName));
      }
      if (b.ext !== ext) {
        b.ext = ext;
        b.extPill.textContent = ext;
        b.extPill.hidden = !ext;
      }
      b.wrap.dataset.danger = String(danger);
      b.wrap.dataset.dim = String(dim);
      b.wrap.dataset.ring = String(active);
      const indet = active && pct < 0 && d.state === 'in_progress';
      b.wrap.dataset.indeterminate = String(indet);
      b.ringSvg.toggleAttribute('hidden', !active);
      if (active) {
        if (indet) {
          b.arc.style.strokeDasharray = `${(RING_C * 0.28).toFixed(1)} ${(RING_C * 0.72).toFixed(1)}`;
          b.arc.style.strokeDashoffset = '0';
        } else {
          const frac = Math.max(0.03, Math.min(1, (pct >= 0 ? pct : 0) / 100));
          b.arc.style.strokeDasharray = String(RING_C);
          b.arc.style.strokeDashoffset = (RING_C * (1 - frac)).toFixed(2);
        }
      }
    }

    function normalize(snapshot) {
      const raw = snapshot && Array.isArray(snapshot.items) ? snapshot.items : null;
      if (!raw) return null;
      return raw
        .filter((d) => d && Number.isInteger(d.id) && STATES.includes(d.state))
        .map((d) => {
          const externallyRemoved = d.fileExternallyRemoved === true || d.exists === false;
          return {
            id: d.id,
            filename: str(d.filename) || 'Untitled download',
            url: str(d.url),
            sourceUrl: str(d.sourceUrl) || str(d.referrer),
            host: str(d.host),
            mimeType: str(d.mimeType),
            ext: str(d.ext),
            state: d.state,
            receivedBytes: num(d.receivedBytes),
            totalBytes: num(d.totalBytes),
            percent: Number.isFinite(d.percent) ? d.percent : -1,
            speedBytesPerSec: num(d.speedBytesPerSec),
            startTimeMs: num(d.startTimeMs) || num(d.startedAt),
            timeLabel: str(d.timeLabel),
            dateLabel: str(d.dateLabel),
            fileExternallyRemoved: externallyRemoved,
            exists: !externallyRemoved,
            canOpen: d.canOpen === true,
            canShowInFolder: d.canShowInFolder === true,
            canResume: d.canResume === true,
            isDangerous: d.isDangerous === true,
            isInsecure: d.isInsecure === true,
            dangerLabel: str(d.dangerLabel),
            interruptReason: str(d.interruptReason),
          };
        })
        .sort((a, b) => b.startTimeMs - a.startTimeMs);
    }

    // What each action needs, as the browser grants it (same rules as ass://downloads).
    const isActive = (d) => d.state === 'in_progress' || d.state === 'paused';
    const isDanger = (d) => d.isDangerous || d.isInsecure;
    const canOpenFile = (d) => d.state === 'complete' && d.canOpen && !d.fileExternallyRemoved && !d.isDangerous && !d.isInsecure;
    const canReveal = (d) => d.state === 'complete' && d.canShowInFolder && !d.fileExternallyRemoved && !d.isDangerous;
    const canDragFile = (d) => d.state === 'complete' && !d.fileExternallyRemoved && !d.isDangerous;
    const ACTIONS = [
      { key: 'open', label: 'Open', primary: true, show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: canOpenFile },
      { key: 'reveal', label: 'Show in Finder', show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: canReveal },
      { key: 'pause', label: 'Pause', show: (d) => d.state === 'in_progress', enabled: () => true },
      { key: 'resume', label: 'Resume', primary: true, show: (d) => (d.state === 'paused' || d.state === 'interrupted') && d.canResume, enabled: () => true },
      { key: 'cancel', label: 'Cancel', show: isActive, enabled: () => true },
      { key: 'deleteFile', label: 'Delete file', show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: () => true },
    ];
    const VERB = { open: 'Not opened', reveal: 'Not shown in Finder', pause: 'Not paused', resume: 'Not resumed', cancel: 'Not cancelled', remove: 'Not removed', deleteFile: 'Not deleted' };

    function bytes(raw) {
      const n = Math.max(0, Number.isFinite(raw) ? raw : 0);
      if (n < 1000) return fmtNum(Math.round(n)) + ' B';
      const units = ['KB', 'MB', 'GB', 'TB'];
      let v = n;
      let u = -1;
      do {
        v /= 1000;
        u += 1;
      } while (v >= 1000 && u < units.length - 1);
      return (v < 100 ? decFmt.format(v) : fmtNum(Math.round(v))) + ' ' + units[u];
    }
    const pctOf = (d) => {
      if (d.percent >= 0) return Math.min(100, Math.round(d.percent));
      return d.totalBytes > 0 ? Math.min(100, Math.round((d.receivedBytes / d.totalBytes) * 100)) : -1;
    };
    const sizeOf = (d) => (d.totalBytes > 0 ? bytes(d.receivedBytes) + ' of ' + bytes(d.totalBytes) : bytes(d.receivedBytes));
    const when = (d) => {
      if (!Number.isFinite(d.startTimeMs) || d.startTimeMs <= 0) return '';
      if (Date.now() - d.startTimeMs > SEVEN_DAYS_MS) return fmtDate(d.startTimeMs) || d.dateLabel;
      return [d.dateLabel, d.timeLabel].filter((s, i, a) => s && a.indexOf(s) === i).join(' ');
    };
    function metaOf(d) {
      if (isDanger(d)) return d.dangerLabel || (d.isDangerous ? 'This file may be harmful' : 'Downloaded over an insecure connection');
      const pct = pctOf(d);
      switch (d.state) {
        case 'in_progress':
          return [sizeOf(d), d.speedBytesPerSec > 0 ? bytes(d.speedBytesPerSec) + '/s' : '', pct >= 0 ? pct + '%' : ''].filter(Boolean).join(' · ');
        case 'paused':
          return ['Paused', sizeOf(d), pct >= 0 ? pct + '%' : ''].filter(Boolean).join(' · ');
        case 'complete':
          if (d.fileExternallyRemoved) return 'Moved or deleted';
          return [bytes(d.totalBytes || d.receivedBytes), d.host, when(d)].filter(Boolean).join(' · ');
        case 'cancelled':
          return ['Cancelled', d.host].filter(Boolean).join(' · ');
        default:
          return [d.interruptReason || 'Failed', d.host].filter(Boolean).join(' · ');
      }
    }
    function statusOf(d) {
      switch (d.state) {
        case 'in_progress': return 'Downloading';
        case 'paused': return 'Paused';
        case 'complete': return d.fileExternallyRemoved ? 'Moved or deleted' : 'Complete';
        case 'cancelled': return 'Cancelled';
        default: return 'Failed' + (d.interruptReason ? ': ' + d.interruptReason : '');
      }
    }

    function createProgressBar(cls = 'lib-progress', fillCls = 'lib-progress-fill') {
      const track = el('div', cls);
      track.setAttribute('role', 'progressbar');
      track.setAttribute('aria-valuemin', '0');
      track.setAttribute('aria-valuemax', '100');
      const fill = el('span', fillCls);
      track.append(fill);
      return { track, fill };
    }

    function syncProgressBar(bar, fill, d) {
      const pct = pctOf(d);
      const indet = pct < 0 && d.state !== 'paused';
      bar.dataset.indeterminate = String(indet);
      bar.dataset.state = d.state;
      if (indet) {
        bar.removeAttribute('aria-valuenow');
        fill.style.transform = '';
      } else {
        const val = pct >= 0 ? pct : 0;
        bar.setAttribute('aria-valuenow', String(val));
        fill.style.transform = `scaleX(${Math.max(0, Math.min(1, val / 100)).toFixed(4)})`;
      }
    }

    function clearContextHighlight() {
      if (contextCleanup) {
        contextCleanup();
        contextCleanup = null;
      }
      for (const n of document.querySelectorAll('.lib-dl.is-context-open')) {
        n.classList.remove('is-context-open');
      }
    }

    function closePreviewContextMenu() {
      if (previewMenuCleanup) {
        previewMenuCleanup();
        previewMenuCleanup = null;
      }
    }

    function openPreviewContextMenu(d, x, y, onClose) {
      closePreviewContextMenu();
      const menu = el('div', 'ass-dl-ctx-menu');
      menu.setAttribute('role', 'menu');
      menu.setAttribute('aria-label', 'Download actions');
      menu.dataset.open = 'false';

      const source = d.sourceUrl || d.url;
      const entries = [
        { label: 'Open', icon: ICON.open, disabled: !canOpenFile(d), run: () => act(d.id, 'open') },
        { label: 'Show in Finder', icon: ICON.folderOpen, disabled: !canReveal(d), run: () => act(d.id, 'reveal') },
        { label: 'Go to Download Page', icon: 'arrow-up-right', disabled: !isWeb(source), run: () => peek(source) },
        { label: 'Copy Download Link', icon: ICON.copy, disabled: !d.url, run: () => copyUrl(d.url) },
        { sep: true },
        { label: 'Delete', icon: ICON.trash, disabled: isActive(d) || d.fileExternallyRemoved, run: () => act(d.id, 'deleteFile') },
        { label: 'Remove from History', icon: ICON.close, disabled: false, run: () => act(d.id, 'remove') },
      ];
      const btns = [];
      for (const item of entries) {
        if (item.sep) {
          const sep = el('div', 'ass-dl-ctx-sep');
          sep.setAttribute('role', 'separator');
          menu.append(sep);
          continue;
        }
        const b = button('ass-dl-ctx-item');
        b.setAttribute('role', 'menuitem');
        b.disabled = Boolean(item.disabled);
        b.append(svg(item.icon), el('span', '', item.label));
        b.addEventListener('click', (ev) => {
          ev.stopPropagation();
          closePreviewContextMenu();
          item.run();
        });
        menu.append(b);
        btns.push(b);
      }

      document.body.append(menu);
      const mr = menu.getBoundingClientRect();
      const left = Math.max(8, Math.min(x, window.innerWidth - mr.width - 8));
      const top = Math.max(8, Math.min(y, window.innerHeight - mr.height - 8));
      menu.style.left = Math.round(left) + 'px';
      menu.style.top = Math.round(top) + 'px';
      menu.style.transformOrigin = (y + mr.height > window.innerHeight - 8 ? 'bottom ' : 'top ') + (x + mr.width > window.innerWidth - 8 ? 'right' : 'left');
      void menu.offsetHeight;
      menu.dataset.open = 'true';

      const firstEnabled = btns.find((b) => !b.disabled);
      if (firstEnabled) firstEnabled.focus({ preventScroll: true });

      const onDocDown = (ev) => {
        if (!menu.contains(ev.target)) closePreviewContextMenu();
      };
      const onDocKey = (ev) => {
        if (ev.key === 'Escape') {
          ev.preventDefault();
          ev.stopPropagation();
          closePreviewContextMenu();
        } else if (ev.key === 'ArrowDown' || ev.key === 'ArrowUp') {
          const enabled = btns.filter((b) => !b.disabled);
          if (!enabled.length) return;
          ev.preventDefault();
          const idx = enabled.indexOf(document.activeElement);
          const next = ev.key === 'ArrowDown'
            ? (idx + 1) % enabled.length
            : (idx - 1 + enabled.length) % enabled.length;
          enabled[next].focus();
        }
      };
      document.addEventListener('pointerdown', onDocDown, true);
      document.addEventListener('keydown', onDocKey, true);
      window.addEventListener('blur', closePreviewContextMenu);
      previewMenuCleanup = () => {
        document.removeEventListener('pointerdown', onDocDown, true);
        document.removeEventListener('keydown', onDocKey, true);
        window.removeEventListener('blur', closePreviewContextMenu);
        menu.dataset.open = 'false';
        const m = menu;
        setTimeout(() => { if (m.parentNode) m.remove(); }, 160);
        if (onClose) onClose();
      };
    }

    function openContextMenu(d, rowNode, ev, anchorEl) {
      if (!d) return;
      clearContextHighlight();
      if (rowNode) rowNode.classList.add('is-context-open');

      let x = 0;
      let y = 0;
      let isKeyboard = false;
      if (anchorEl) {
        const rect = anchorEl.getBoundingClientRect();
        x = Math.round(rect.left + rect.width / 2);
        y = Math.round(rect.bottom + 4);
        isKeyboard = ev && ev.type === 'click' ? ev.detail === 0 : true;
      } else if (ev && ev.type === 'keydown') {
        const rect = (rowNode || detail).getBoundingClientRect();
        x = Math.round(rect.left + Math.min(rect.width * 0.55, 180));
        y = Math.round(rect.top + rect.height / 2);
        isKeyboard = true;
      } else if (ev) {
        isKeyboard = ev.button !== 2;
        if (ev.clientX === 0 && ev.clientY === 0 && rowNode) {
          const rect = rowNode.getBoundingClientRect();
          x = Math.round(rect.left + Math.min(rect.width * 0.55, 180));
          y = Math.round(rect.top + rect.height / 2);
          isKeyboard = true;
        } else {
          x = Math.round(ev.clientX);
          y = Math.round(ev.clientY);
        }
      }

      if (!live) {
        openPreviewContextMenu(d, x, y, () => {
          if (rowNode) rowNode.classList.remove('is-context-open');
        });
        return;
      }

      chrome.send('ass.downloads.contextMenu', [{
        id: d.id,
        x,
        y,
        keyboard: Boolean(isKeyboard),
      }]);

      const openedAt = performance.now();
      const onDismiss = () => clearContextHighlight();
      const onFocus = () => {
        if (performance.now() - openedAt > 200) onDismiss();
      };
      const onKey = (ke) => {
        if (ke.key === 'Escape') onDismiss();
      };
      const timer = setTimeout(onDismiss, 5000);
      document.addEventListener('pointerdown', onDismiss, { capture: true, once: true });
      document.addEventListener('keydown', onKey, true);
      window.addEventListener('focus', onFocus);
      if (scroller) scroller.addEventListener('scroll', onDismiss, { passive: true, once: true });
      contextCleanup = () => {
        clearTimeout(timer);
        document.removeEventListener('pointerdown', onDismiss, true);
        document.removeEventListener('keydown', onKey, true);
        window.removeEventListener('focus', onFocus);
        if (scroller) scroller.removeEventListener('scroll', onDismiss);
      };
    }

    function triggerCompletionPulse(id, rowNode, badgeWrap) {
      clearTimeout(justCompletedTimers.get(id));
      if (rowNode) rowNode.classList.add('is-just-completed');
      if (badgeWrap) badgeWrap.classList.add('is-just-completed');
      const t = setTimeout(() => {
        justCompletedTimers.delete(id);
        if (rowNode) rowNode.classList.remove('is-just-completed');
        if (badgeWrap) badgeWrap.classList.remove('is-just-completed');
      }, 920);
      justCompletedTimers.set(id, t);
    }

    // Rows are keyed by id and updated in place: a snapshot comes with every
    // progress tick, and a rebuilt row would drop a click in flight and
    // restart its progress bar.
    const rows = new Map();

    function createRow(id) {
      const root = el('div', 'lib-item lib-dl');
      root.setAttribute('role', 'option');
      root.setAttribute('aria-selected', 'false');
      root.tabIndex = -1;
      root.dataset.item = String(id);
      root.dataset.key = 'opt:' + String(id);

      const badge = createDownloadBadge('');
      const text = el('span', 'lib-text');
      const name = el('span', 'lib-name');
      const nameStart = el('span', 'dl-name-start');
      const nameEnd = el('span', 'dl-name-end');
      name.append(nameStart, nameEnd);
      const sub = el('span', 'lib-sub');
      const metaText = el('span', 'num');
      metaText.setAttribute('dir', 'auto');
      sub.append(metaText);
      text.append(name, sub);

      const actions = el('div', 'lib-dl-actions');
      const actBtn = (cls, iconNode, titleText, labelText) => {
        const b = button('lib-dl-act' + (cls ? ' ' + cls : ''), labelText);
        if (iconNode) b.append(iconNode);
        if (titleText) b.title = titleText;
        b.addEventListener('click', (ev) => ev.stopPropagation());
        return b;
      };
      const btnPause = actBtn('', pauseIcon(), 'Pause', undefined);
      const btnResume = actBtn('', svg(ICON.play, { stroke: 2, trigger: 'parent' }), 'Resume', undefined);
      const btnCancel = actBtn('', svg(ICON.close, { stroke: 2, trigger: 'parent' }), 'Cancel', undefined);
      const btnReveal = actBtn('', svg(ICON.folderOpen, { stroke: 2, trigger: 'parent' }), 'Show in Finder', undefined);
      const btnRemove = actBtn('', svg(ICON.close, { stroke: 2, trigger: 'parent' }), 'Remove from history', undefined);
      const btnRemovePill = actBtn('pill', null, 'Remove from history', 'Remove');
      const btnMore = actBtn('', svg(ICON.more, { stroke: 2, trigger: 'parent' }), 'More actions', undefined);

      btnPause.addEventListener('click', () => act(id, 'pause'));
      btnResume.addEventListener('click', () => act(id, 'resume'));
      btnCancel.addEventListener('click', () => act(id, 'cancel'));
      btnReveal.addEventListener('click', () => act(id, 'reveal'));
      btnRemove.addEventListener('click', () => act(id, 'remove'));
      btnRemovePill.addEventListener('click', () => act(id, 'remove'));
      btnMore.addEventListener('click', (ev) => {
        const cur = items.find((x) => x.id === id);
        if (cur) openContextMenu(cur, root, ev, btnMore);
      });
      actions.append(btnPause, btnResume, btnCancel, btnReveal, btnRemovePill, btnMore, btnRemove);

      const { track: bar, fill } = createProgressBar('lib-dl-hairline', 'lib-dl-hairline-fill');

      let rowDrag = null;
      root.addEventListener('pointerdown', (ev) => {
        if (ev.button !== 0 || (ev.target.closest && ev.target.closest('.lib-dl-act'))) return;
        const cur = items.find((x) => x.id === id);
        if (!cur || !canDragFile(cur)) return;
        rowDrag = { id: cur.id, x: ev.clientX, y: ev.clientY, sent: false };
      });
      root.addEventListener('pointermove', (ev) => {
        if (!rowDrag || rowDrag.sent) return;
        if (Math.hypot(ev.clientX - rowDrag.x, ev.clientY - rowDrag.y) > 6) {
          rowDrag.sent = true;
          list._suppressClickUntil = performance.now() + 450;
          root.classList.add('is-dragging');
          setTimeout(() => root.classList.remove('is-dragging'), 380);
          if (live) send('ass.downloads.startDrag', { id: rowDrag.id }).catch(() => {});
          else preview('drags ' + (items.find((x) => x.id === rowDrag.id)?.filename || 'file'));
          rowDrag = null;
        }
      });
      const stopDrag = () => {
        rowDrag = null;
        root.classList.remove('is-dragging');
      };
      root.addEventListener('pointerup', stopDrag);
      root.addEventListener('pointercancel', stopDrag);

      root.addEventListener('contextmenu', (ev) => {
        ev.preventDefault();
        ev.stopPropagation();
        const cur = items.find((x) => x.id === id);
        if (!cur) return;
        select(String(id), false);
        openContextMenu(cur, root, ev, null);
      });
      root.addEventListener('keydown', (ev) => {
        if (ev.key === 'ContextMenu' || (ev.shiftKey && ev.key === 'F10')) {
          ev.preventDefault();
          ev.stopPropagation();
          const cur = items.find((x) => x.id === id);
          if (cur) openContextMenu(cur, root, ev, null);
        }
      });

      root.append(badge.wrap, text, actions, bar);
      const r = {
        root, badge, actions, lastName: null, sig: '', nameStart, nameEnd, metaText, bar, fill,
        btnPause, btnResume, btnCancel, btnReveal, btnRemove, btnRemovePill, btnMore,
      };
      rows.set(id, r);
      return r;
    }

    function updateRow(r, d) {
      const active = isActive(d);
      const danger = isDanger(d);
      const gone = d.state === 'complete' && d.fileExternallyRemoved;
      const dim = d.state === 'cancelled' || d.state === 'interrupted' || gone;
      const isBusy = busy.has(d.id);
      const pct = active ? pctOf(d) : -2;
      const prevState = prevStates.get(d.id);
      prevStates.set(d.id, d.state);
      if (hasRenderedOnce && (prevState === 'in_progress' || prevState === 'paused') && d.state === 'complete') {
        triggerCompletionPulse(d.id, r.root, r.badge.wrap);
      }

      const sig = [
        d.filename, d.url, d.sourceUrl, d.host, d.mimeType, d.ext, d.state,
        active ? d.receivedBytes : 0, d.totalBytes,
        active ? d.speedBytesPerSec : 0, pct, d.startTimeMs, d.dateLabel, d.timeLabel,
        gone ? 1 : 0, danger ? 1 : 0, d.canOpen ? 1 : 0, d.canShowInFolder ? 1 : 0,
        d.canResume ? 1 : 0, d.dangerLabel, d.interruptReason, isBusy ? 1 : 0,
      ].join('|');
      if (r.sig === sig) return;
      r.sig = sig;

      r.root.dataset.state = d.state;
      r.root.dataset.danger = String(danger);
      r.root.dataset.gone = String(gone);
      r.root.dataset.dim = String(dim);
      r.root.dataset.draggable = String(canDragFile(d));
      const hoverActions = !active && !gone && !(d.state === 'interrupted' && d.canResume);
      r.root.dataset.hoverActions = String(hoverActions);
      r.root.toggleAttribute('aria-busy', isBusy);

      syncDownloadBadge(r.badge, d, pct, active, danger, dim);

      if (r.lastName !== d.filename) {
        r.lastName = d.filename;
        const [start, end] = splitFileName(d.filename);
        r.nameStart.textContent = start;
        r.nameEnd.textContent = end;
        r.nameEnd.hidden = !end;
      }
      const meta = metaOf(d);
      r.root.title = d.filename + (d.url ? '\n' + d.url : '');
      r.root.setAttribute('aria-label', d.filename + ', ' + meta);
      r.metaText.textContent = meta;

      r.bar.hidden = !active;
      if (active) {
        syncProgressBar(r.bar, r.fill, d);
        r.bar.setAttribute('aria-label', d.filename);
      }

      const showPause = d.state === 'in_progress';
      const showResume = (d.state === 'paused' || d.state === 'interrupted') && d.canResume;
      const showCancel = active;
      const showReveal = d.state === 'complete' && !gone;
      const showRemovePill = gone;
      const showRemoveIcon = !active && !gone && (d.state === 'cancelled' || (d.state === 'interrupted' && !d.canResume));

      r.btnPause.hidden = !showPause;
      r.btnPause.disabled = isBusy;
      r.btnPause.setAttribute('aria-label', 'Pause ' + d.filename);

      r.btnResume.hidden = !showResume;
      r.btnResume.disabled = isBusy;
      r.btnResume.setAttribute('aria-label', 'Resume ' + d.filename);

      r.btnCancel.hidden = !showCancel;
      r.btnCancel.disabled = isBusy;
      r.btnCancel.setAttribute('aria-label', 'Cancel ' + d.filename);

      r.btnReveal.hidden = !showReveal;
      r.btnReveal.disabled = isBusy || !canReveal(d);
      r.btnReveal.setAttribute('aria-label', 'Show ' + d.filename + ' in Finder');

      r.btnRemovePill.hidden = !showRemovePill;
      r.btnRemovePill.disabled = isBusy;
      r.btnRemovePill.setAttribute('aria-label', 'Remove ' + d.filename);

      r.btnRemove.hidden = !showRemoveIcon;
      r.btnRemove.disabled = isBusy;
      r.btnRemove.setAttribute('aria-label', 'Remove ' + d.filename + ' from history');

      r.btnMore.setAttribute('aria-label', 'More actions for ' + d.filename);
      r.btnMore.disabled = isBusy;
    }

    // The detail card is built once per selected download and updated in
    // place on every tick, for the same reason as the rows.
    function buildDetail(id) {
      const badge = createDownloadBadge('large');
      const c = detailCard(badge.wrap, '', '');
      const banner = el('div', 'lib-banner');
      banner.setAttribute('role', 'alert');
      const bannerText = el('span');
      banner.append(svg(ICON.warn), bannerText);
      const meter = el('div', 'lib-meter');
      const { track: bar, fill } = createProgressBar();
      const meterText = el('div', 'lib-meter-text num');
      const ml = el('span');
      const mr = el('span');
      meterText.append(ml, mr);
      meter.append(bar, meterText);
      const url = urlBox('');
      const f = factList([['status', 'Status', ''], ['size', 'Size', ''], ['from', 'From', ''], ['when', 'Started', '']]);
      const acts = el('div', 'lib-card-actions');
      const r = { id, d: null, root: c.root, title: c.title, host: c.host, badge, banner, bannerText, meter, bar, fill, ml, mr, url, f, buttons: {} };
      for (const a of ACTIONS) {
        const b = actionButton(a.label, null, () => act(id, a.key), a.primary);
        r.buttons[a.key] = b;
        acts.append(b);
      }
      r.peek = actionButton('Peek source', ICON.peek, () => peek(r.d.sourceUrl || r.d.url));
      r.copy = actionButton('Copy link', ICON.copy, () => copyUrl(r.d.url));
      r.remove = actionButton('Remove from list', ICON.trash, () => act(id, 'remove'));
      acts.append(r.peek, r.copy, r.remove);
      let libDlDrag = null;
      const armLibDrag = (elDrag) => {
        if (!elDrag) return;
        elDrag.addEventListener('pointerdown', (e) => {
          if (e.button !== 0 || !live || !r.d || !canDragFile(r.d)) return;
          libDlDrag = { id: r.d.id, x: e.clientX, y: e.clientY, sent: false };
        });
        elDrag.addEventListener('pointermove', (e) => {
          if (!libDlDrag || libDlDrag.sent) return;
          if (Math.hypot(e.clientX - libDlDrag.x, e.clientY - libDlDrag.y) > 6) {
            libDlDrag.sent = true;
            send('ass.downloads.startDrag', { id: libDlDrag.id }).catch(() => {});
            libDlDrag = null;
          }
        });
        elDrag.addEventListener('pointerup', () => { libDlDrag = null; });
        elDrag.addEventListener('pointercancel', () => { libDlDrag = null; });
      };
      armLibDrag(badge.wrap);
      armLibDrag(c.title);
      c.root.addEventListener('contextmenu', (ev) => {
        if (ev.target.closest && ev.target.closest('.lib-url, .lib-facts dd, button, select')) return;
        if (!r.d) return;
        ev.preventDefault();
        openContextMenu(r.d, rows.get(r.d.id)?.root || null, ev, null);
      });
      r.space = spaceRow(() => (r.d ? (r.d.sourceUrl || r.d.url) : ''));
      c.root.append(banner, meter, url, f.dl, acts, r.space);
      return r;
    }

    function updateDetail(r, d) {
      r.d = d;
      const danger = isDanger(d);
      const active = isActive(d);
      const gone = d.state === 'complete' && d.fileExternallyRemoved;
      const dim = d.state === 'cancelled' || d.state === 'interrupted' || gone;
      r.root.dataset.state = d.state;
      syncDownloadBadge(r.badge, d, active ? pctOf(d) : -2, active, danger, dim);
      r.title.textContent = d.filename;
      r.title.title = d.filename;
      r.host.textContent = d.host;
      r.host.hidden = !d.host;
      r.banner.hidden = !danger;
      r.bannerText.textContent = danger ? metaOf(d) : '';
      r.meter.hidden = !active;
      if (active) {
        const pct = pctOf(d);
        syncProgressBar(r.bar, r.fill, d);
        r.bar.setAttribute('aria-label', 'Progress of ' + d.filename);
        r.ml.textContent = sizeOf(d);
        r.mr.textContent = [d.state === 'in_progress' && d.speedBytesPerSec > 0 ? bytes(d.speedBytesPerSec) + '/s' : '', pct >= 0 ? pct + '%' : ''].filter(Boolean).join(' · ');
      }
      r.url.textContent = d.url;
      r.url.hidden = !d.url;
      setFact(r.f, 'status', statusOf(d));
      setFact(r.f, 'size', d.state === 'complete' ? bytes(d.totalBytes || d.receivedBytes) : sizeOf(d));
      setFact(r.f, 'from', d.host);
      setFact(r.f, 'when', when(d));

      // A focused button this update hides hands the keyboard to the next one
      // shown (Pause -> Resume).
      const focused = r.root.contains(document.activeElement) ? document.activeElement : null;
      let lost = false;
      for (const a of ACTIONS) {
        const b = r.buttons[a.key];
        const show = a.show(d);
        b.hidden = !show;
        b.disabled = (show && !a.enabled(d)) || busy.has(d.id);
        if (b === focused && (b.hidden || b.disabled)) lost = true;
        b.setAttribute('aria-label', a.label + ' ' + d.filename);
        if (a.key === 'open' && show && !a.enabled(d)) b.title = danger ? 'This file cannot be opened here.' : 'This file cannot be opened.';
        else b.removeAttribute('title');
      }
      r.remove.disabled = busy.has(d.id);
      r.remove.setAttribute('aria-label', 'Remove ' + d.filename + ' from the list');
      r.peek.disabled = !isWeb(d.sourceUrl || d.url);
      r.copy.disabled = !d.url;
      const sel = r.space.querySelector('select');
      if (sel && sel._sync) sel._sync();
      if (lost) (ACTIONS.map((a) => r.buttons[a.key]).find((b) => !b.hidden && !b.disabled) || r.remove).focus();
    }

    function renderDetail(instant) {
      const d = shown.find((x) => x.id === selected);
      detail.dataset.instant = instant ? 'true' : 'false';
      if (!d) {
        if (detailId !== 'empty') {
          detailId = 'empty';
          dref = null;
          detail.replaceChildren(detailEmpty(ICON.download, 'Nothing selected', items.length ? 'Pick a download to see it here.' : ''));
        }
        return;
      }
      if (detailId !== d.id) {
        detailId = d.id;
        dref = buildDetail(d.id);
        detail.replaceChildren(dref.root);
      }
      updateDetail(dref, d);
    }

    function clearExitLayer() {
      if (exitLayer) exitLayer.replaceChildren();
    }

    function render() {
      if (!loaded) return;
      const total = items.length;
      const clearable = items.some((d) => !isActive(d));
      clear.disabled = !clearable;
      if (!clearable) disarm();
      const missingCount = items.filter((d) => d.fileExternallyRemoved && !isActive(d)).length;
      if (removeMissingBtn) removeMissingBtn.hidden = missingCount === 0;
      for (const b of $('downloads-views').querySelectorAll('[data-dl-view]')) {
        b.setAttribute('aria-pressed', String(b.dataset.dlView === statusFilter));
      }
      for (const b of $('downloads-types').querySelectorAll('[data-dl-type]')) {
        b.setAttribute('aria-pressed', String(b.dataset.dlType === typeFilter));
      }
      const classify = window.assMotion && window.assMotion.classifyDownloadType
        ? window.assMotion.classifyDownloadType
        : (() => 'other');
      const matchesStatus = (d) => {
        if (statusFilter === 'active') return isActive(d);
        if (statusFilter === 'completed') return d.state === 'complete';
        if (statusFilter === 'failed') return d.state === 'cancelled' || d.state === 'interrupted';
        return true;
      };
      const q = filter.value.trim().toLowerCase();
      const filterKey = `${statusFilter}|${typeFilter}|${q}`;
      const filterChanged = hasRenderedOnce && filterKey !== lastFilterKey;
      lastFilterKey = filterKey;

      shown = items.filter((d) => (
        matchesStatus(d)
        && (typeFilter === 'all' || classify(d.filename, d.mimeType) === typeFilter)
        && (!q || [d.filename, d.host, d.url].some((s) => s.toLowerCase().includes(q)))
      ));

      const reduce = prefersReducedMotion();
      const canAnimateRows = hasRenderedOnce && !filterChanged && !document.hidden && !reduce;
      const prevVisibleNodes = [...list.children];
      const prevVisibleSet = new Set(prevVisibleNodes);
      const oldRects = new Map();
      if (canAnimateRows) {
        for (const n of prevVisibleNodes) oldRects.set(n, n.getBoundingClientRect());
      }
      if (filterChanged) clearExitLayer();

      const ids = new Set(items.map((d) => d.id));
      const shownIds = new Set(shown.map((d) => d.id));
      const nextNodes = [];
      const enteringNodes = [];
      for (const d of shown) {
        let r = rows.get(d.id);
        const isNewRow = !r;
        if (!r) r = createRow(d.id);
        updateRow(r, d);
        nextNodes.push(r.root);
        if (canAnimateRows && isNewRow) enteringNodes.push(r.root);
      }

      const nextSet = new Set(nextNodes);
      const scrollRect = canAnimateRows && scroller ? scroller.getBoundingClientRect() : null;
      for (const oldNode of prevVisibleNodes) {
        if (!nextSet.has(oldNode)) {
          if (canAnimateRows && nextNodes.length > 0 && exitLayer && scrollRect && oldNode.animate) {
            const rect = oldRects.get(oldNode);
            oldNode.classList.add('is-exiting');
            oldNode.style.position = 'absolute';
            oldNode.style.top = (rect.top - scrollRect.top + scroller.scrollTop) + 'px';
            oldNode.style.left = (rect.left - scrollRect.left) + 'px';
            oldNode.style.width = rect.width + 'px';
            oldNode.style.height = rect.height + 'px';
            exitLayer.append(oldNode);
            const anim = oldNode.animate(
              [
                { opacity: 1, transform: 'translate3d(0, 0, 0) scale(1)' },
                { opacity: 0, transform: 'translate3d(0, -2px, 0) scale(0.975)' },
              ],
              { duration: 150, easing: 'cubic-bezier(0.23, 1, 0.32, 1)', fill: 'forwards' },
            );
            anim.onfinish = () => oldNode.remove();
          } else {
            oldNode.remove();
          }
        }
      }
      for (const [id, r] of rows) {
        if (!ids.has(id)) {
          clearTimeout(justCompletedTimers.get(id));
          justCompletedTimers.delete(id);
          prevStates.delete(id);
          if (r.root.parentNode === list) r.root.remove();
          rows.delete(id);
        } else if (!shownIds.has(id) && r.root.parentNode === list) {
          r.root.remove();
        }
      }

      // In-place reorder, so focus and hover survive a snapshot.
      if (list.childElementCount === 0 && nextNodes.length > 0) {
        const frag = document.createDocumentFragment();
        for (const node of nextNodes) frag.append(node);
        list.append(frag);
      } else {
        nextNodes.forEach((node, i) => {
          if (list.children[i] !== node) list.insertBefore(node, list.children[i] || null);
        });
        while (list.children.length > nextNodes.length) list.lastElementChild.remove();
      }

      if (canAnimateRows) {
        for (const node of enteringNodes) {
          if (node.animate) {
            node.animate(
              [
                { opacity: 0, transform: 'translate3d(0, -8px, 0) scale(0.985)' },
                { opacity: 1, transform: 'translate3d(0, 0, 0) scale(1)' },
              ],
              { duration: 180, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
            );
          }
        }
        for (const node of nextNodes) {
          if (!prevVisibleSet.has(node) || !node.animate) continue;
          const prevRect = oldRects.get(node);
          if (!prevRect) continue;
          const nextRect = node.getBoundingClientRect();
          const dy = prevRect.top - nextRect.top;
          if (Math.abs(dy) >= 1) {
            node.animate(
              [
                { transform: `translate3d(0, ${dy.toFixed(1)}px, 0)` },
                { transform: 'translate3d(0, 0, 0)' },
              ],
              { duration: 180, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
            );
          }
        }
      } else if (filterChanged && !reduce && !document.hidden && list.animate && nextNodes.length > 0) {
        list.animate(
          [
            { opacity: 0.72, transform: 'translate3d(0, 3px, 0)' },
            { opacity: 1, transform: 'translate3d(0, 0, 0)' },
          ],
          { duration: 150, easing: 'cubic-bezier(0.23, 1, 0.32, 1)' },
        );
      }

      updateScrollFades(scroller);
      if (!total) showEmpty('downloads', 'No downloads yet', 'Files you download from the web appear here.');
      else if (!shown.length) showEmpty('downloads', q ? ('No download matches “' + filter.value.trim() + '”') : 'No downloads match this filter', '');
      else showEmpty('downloads', '', '');

      if (!shown.some((d) => d.id === selected)) selected = shown.length ? shown[0].id : null;
      markSelected(list, selected === null ? '' : String(selected));
      renderDetail(false);
      hasRenderedOnce = true;
    }
    filter.addEventListener('input', render);

    function select(key, instant) {
      selected = Number(key);
      markSelected(list, key);
      renderDetail(Boolean(instant));
    }
    wireListbox(list, select, (key) => act(Number(key), 'open'));

    function adopt(snapshot, at) {
      const next = normalize(snapshot);
      if (!next) return false;
      if (at < applied) return true;
      applied = at;
      items = next;
      loaded = true;
      render();
      return true;
    }

    const PREVIEW = {
      pause: (d) => ({ ...d, state: 'paused', speedBytesPerSec: 0, canResume: true }),
      resume: (d) => ({ ...d, state: 'in_progress', speedBytesPerSec: 1.2 * MB }),
      cancel: (d) => ({ ...d, state: 'cancelled', speedBytesPerSec: 0, canResume: false }),
    };

    function act(id, action) {
      const d = items.find((x) => x.id === id);
      const rule = ACTIONS.find((a) => a.key === action);
      if (!d || (rule && (!rule.show(d) || !rule.enabled(d)))) return;
      if (action === 'remove' || action === 'deleteFile') {
        // The selection moves to the row that takes this one's place.
        const rowNode = rows.get(id)?.root;
        const hadFocus = detail.contains(document.activeElement) || Boolean(rowNode && rowNode.contains(document.activeElement));
        if (selected === id) {
          const i = shown.findIndex((x) => x.id === id);
          const next = shown[i + 1] || shown[i - 1];
          selected = next ? next.id : null;
          markSelected(list, selected === null ? '' : String(selected));
          renderDetail();
        }
        if (hadFocus) focusSelected(list);
      }
      if (!live) {
        if (action === 'remove' || action === 'deleteFile') items = items.filter((x) => x.id !== d.id);
        else if (PREVIEW[action]) items = items.map((x) => (x.id === d.id ? PREVIEW[action](x) : x));
        render();
        preview(
          action === 'open' ? 'opens the file'
          : action === 'reveal' ? 'shows in Finder'
          : action === 'deleteFile' ? 'moved to Trash'
          : action === 'remove' ? 'removed from history'
          : 'not saved',
        );
        return;
      }
      const marks = action !== 'open' && action !== 'reveal';
      if (marks) {
        busy.add(d.id);
        render();
      }
      const at = ++seq;
      send('ass.downloads.' + action, { id: d.id }).then(
        (snapshot) => {
          busy.delete(d.id);
          if (!adopt(snapshot, at)) {
            render();
            failed(VERB[action], 'no answer from the browser');
          }
        },
        (reason) => {
          busy.delete(d.id);
          render();
          failed(VERB[action], reason);
        },
      );
    }

    // Clear completed: two clicks, the second within four seconds.
    function disarm() {
      if (!clearTimer) return false;
      clearTimeout(clearTimer);
      clearTimer = 0;
      clear.textContent = 'Clear completed';
      delete clear.dataset.confirm;
      clear.removeAttribute('aria-label');
      return true;
    }
    clear.addEventListener('blur', disarm);
    clear.addEventListener('click', () => {
      if (clear.disabled) return;
      if (!clearTimer) {
        clear.textContent = 'Confirm clear?';
        clear.dataset.confirm = 'true';
        clear.setAttribute('aria-label', 'Confirm clearing finished downloads from the list');
        clearTimer = setTimeout(disarm, CONFIRM_MS);
        return;
      }
      disarm();
      if (!live) {
        items = items.filter(isActive);
        render();
        preview('not cleared');
        return;
      }
      const at = ++seq;
      send('ass.downloads.clearCompleted').then(
        (snapshot) => {
          if (!adopt(snapshot, at)) failed('Not cleared', 'no answer from the browser');
          else setStatus('saved', 'Cleared from the list');
        },
        (reason) => failed('Not cleared', reason),
      );
    });

    function load() {
      if (!live) {
        adopt({ items: SAMPLE_DOWNLOADS }, ++seq);
        return;
      }
      const at = ++seq;
      send('ass.downloads.list').then(
        (snapshot) => {
          if (!adopt(snapshot, at)) failed('Could not load', 'no answer from the browser');
        },
        (reason) => failed('Could not load', reason),
      );
    }

    for (const b of $('downloads-views').querySelectorAll('[data-dl-view]')) {
      b.addEventListener('click', () => {
        statusFilter = b.dataset.dlView || 'all';
        render();
      });
    }
    for (const b of $('downloads-types').querySelectorAll('[data-dl-type]')) {
      b.addEventListener('click', () => {
        typeFilter = b.dataset.dlType || 'all';
        render();
      });
    }
    if (removeMissingBtn) {
      removeMissingBtn.addEventListener('click', () => {
        if (!live) {
          items = items.filter((d) => !d.fileExternallyRemoved || isActive(d));
          render();
          preview('removed missing');
          return;
        }
        const at = ++seq;
        send('ass.downloads.removeMissing').then(
          (snapshot) => {
            if (!adopt(snapshot, at)) failed('Not removed', 'no answer from the browser');
            else setStatus('saved', 'Removed missing files');
          },
          (reason) => failed('Not removed', reason),
        );
      });
    }

    function escape(e) {
      if (previewMenuCleanup) {
        closePreviewContextMenu();
        clearContextHighlight();
        return true;
      }
      clearContextHighlight();
      if (disarm()) return true;
      if (closeTools()) {
        toolsOpen.focus();
        return true;
      }
      if (e.target === filter && filter.value) {
        filter.value = '';
        render();
        return true;
      }
      return false;
    }

    assTheme.addWebUIListener('ass-downloads-changed', (snapshot) => adopt(snapshot, ++seq));
    return { load, escape, loaded: () => loaded, refreshScrollFades: () => updateScrollFades(scroller) };
  })();

  // ============================================================================
  // Routing (Air Traffic Control + External Link Default Target)
  // ============================================================================
  sections.routing = (() => {
    const filter = $('routing-filter');
    const scroller = $('routing-scroll');
    const newBtn = $('routing-new');
    const editor = $('routing-editor');
    const patInput = $('routing-pattern');
    const spaceSel = $('routing-space');
    const saveBtn = $('routing-save');
    const cancelBtn = $('routing-cancel');
    const errEl = $('routing-err');
    const countPill = $('routing-count');
    const rulesList = $('routing-rules-list');
    const defaultSel = $('routing-default-target');
    bindScrollFades(scroller, scroller, { vertical: true, horizontal: false });

    const SAMPLE_TOP = [
      { host: 'github.com', pattern: 'github.com', title: 'GitHub', source: 'open', visitCount: 24 },
      { host: 'figma.com', pattern: 'figma.com', title: 'Figma', source: 'history', visitCount: 15 },
      { host: 'docs.rs', pattern: 'docs.rs', title: 'docs.rs', source: 'bookmark', visitCount: 9 },
      { host: 'developer.apple.com', pattern: 'developer.apple.com', title: 'Apple Docs', source: 'open', visitCount: 7 },
    ];
    let loaded = false;
    let editingIndex = -1;
    let previewRules = SAMPLE_SPACES.routingRules.slice();
    let previewDefault = SAMPLE_SPACES.routingDefaultTarget;

    const getSpaces = () => (currentSpaces && Array.isArray(currentSpaces.spaces) ? currentSpaces.spaces : SAMPLE_SPACES.spaces);
    const getRules = () => (live ? (currentSpaces && Array.isArray(currentSpaces.routingRules) ? currentSpaces.routingRules : []) : previewRules);
    const getDefaultTarget = () => (live ? str(currentSpaces && currentSpaces.routingDefaultTarget, 'little_ass') : previewDefault);
    const findSpace = (id) => getSpaces().find((s) => s.id === id);

    function formatRulePattern(raw) {
      let s = String(raw || '').trim();
      s = s.replace(/^[a-z*]+:\/\//i, '');
      if (s.endsWith('/*') && s.indexOf('/') === s.length - 2) {
        s = s.slice(0, -2);
      } else if (s.endsWith('/') && s.indexOf('/') === s.length - 1) {
        s = s.slice(0, -1);
      }
      return s;
    }

    function saveRouting(patch) {
      if (!live) {
        if (Array.isArray(patch.rules)) previewRules = patch.rules;
        if (typeof patch.defaultTarget === 'string') previewDefault = patch.defaultTarget;
        render();
        preview('saved in preview');
        return Promise.resolve();
      }
      setStatus('saving', 'Saving…');
      return send('ass.routing.save', patch).then(
        (res) => {
          if (currentSpaces && res) {
            if (Array.isArray(res.rules)) currentSpaces.routingRules = res.rules;
            if (typeof res.defaultTarget === 'string') currentSpaces.routingDefaultTarget = res.defaultTarget;
          }
          render();
          setStatus('saved', 'Routing saved');
        },
        (reason) => failed('Not saved', reason),
      );
    }

    function openEditor(index = -1, prefillPattern = '', prefillSpace = '') {
      editingIndex = index;
      errEl.textContent = '';
      const spaces = getSpaces().filter((s) => !s.isDraft);
      spaceSel.replaceChildren(...spaces.map((s) => new Option(s.name, s.id)));
      const rules = getRules();
      if (index >= 0 && rules[index]) {
        patInput.value = formatRulePattern(rules[index].pattern || '');
        if (rules[index].spaceId && spaces.some((s) => s.id === rules[index].spaceId)) spaceSel.value = rules[index].spaceId;
      } else {
        patInput.value = formatRulePattern(prefillPattern || '');
        const activeId = currentSpaces && currentSpaces.activeSpaceId;
        if (prefillSpace && spaces.some((s) => s.id === prefillSpace)) spaceSel.value = prefillSpace;
        else if (activeId && spaces.some((s) => s.id === activeId)) spaceSel.value = activeId;
      }
      if (spaceSel._assSync) spaceSel._assSync();
      editor.hidden = false;
      newBtn.setAttribute('aria-expanded', 'true');
      patInput.focus();
    }

    function closeEditor() {
      editor.hidden = true;
      editingIndex = -1;
      newBtn.setAttribute('aria-expanded', 'false');
    }

    function loadSuggestions(query) {
      if (!live) {
        const needle = (query || '').toLowerCase();
        return Promise.resolve({
          suggestions: SAMPLE_TOP.filter((d) => !needle || d.host.includes(needle) || d.title.toLowerCase().includes(needle)),
          topDomains: SAMPLE_TOP,
        });
      }
      return send('ass.routing.suggest', { query, limit: 12 }).then(
        (res) => res || { suggestions: [], topDomains: [] },
        () => ({ suggestions: [], topDomains: [] }),
      );
    }

    function render() {
      const rules = getRules();
      const needle = filter.value.trim().toLowerCase();
      const visible = rules
        .map((r, idx) => ({ r, idx }))
        .filter(({ r }) => {
          if (!needle) return true;
          const displayPat = formatRulePattern(r.pattern);
          return [displayPat, r.pattern, spaceName(r.spaceId)].some((s) => String(s || '').toLowerCase().includes(needle));
        });
      countPill.hidden = rules.length === 0;
      countPill.textContent = fmtNum(rules.length) + (rules.length === 1 ? ' rule' : ' rules');

      const spaces = getSpaces().filter((s) => !s.isDraft);
      const defTarget = getDefaultTarget();
      defaultSel.replaceChildren(
        new Option('Little Ass (floating peek)', 'little_ass'),
        new Option('Current Space', 'active'),
        ...spaces.map((s) => new Option(s.name + ' Space', s.id)),
      );
      defaultSel.value = [...defaultSel.options].some((o) => o.value === defTarget) ? defTarget : 'little_ass';
      if (defaultSel._assSync) defaultSel._assSync();

      if (!visible.length) {
        const empty = el('div', 'lib-routing-empty');
        if (needle) {
          empty.append(el('p', '', 'No route matches “' + filter.value.trim() + '”.'));
        } else {
          empty.append(
            el('p', '', 'Routes send links to the space you keep them in.'),
            el('p', '', 'Add one for a site you always open in the same place.'),
          );
        }
        rulesList.replaceChildren(empty);
      } else {
        rulesList.replaceChildren(...visible.map(({ r, idx }) => {
          const displayPat = formatRulePattern(r.pattern);
          const row = el('div', 'lib-routing-row');
          row.setAttribute('role', 'listitem');
          const lead = el('div', 'lib-routing-row-lead');
          const pat = el('span', 'lib-routing-pat', displayPat);
          const sp = findSpace(r.spaceId);
          const spPill = el('span', 'lib-routing-space-pill');
          if (sp && window.assIcons) {
            spPill.append(svg(SPACE_ICONS.get(SPACE_ICON_ALIASES[sp.icon] || sp.icon) || 'circle'));
          }
          spPill.append(document.createTextNode(sp ? sp.name : spaceName(r.spaceId)));
          lead.append(pat, el('span', 'sh-dim', '→'), spPill);

          const acts = el('div', 'lib-routing-row-acts');
          const editBtn = actionButton('Edit', null, () => openEditor(idx));
          const rmBtn = actionButton('Delete', null, () => saveRouting({ rules: rules.filter((_, i) => i !== idx) }));
          const sw = button('switch');
          sw.setAttribute('role', 'switch');
          sw.setAttribute('aria-checked', String(r.enabled !== false));
          sw.setAttribute('aria-label', 'Enable route ' + displayPat);
          sw.append(el('span', 'switch-thumb'));
          sw.addEventListener('click', () => {
            saveRouting({ rules: rules.map((x, i) => (i === idx ? { ...x, enabled: x.enabled === false } : x)) });
          });
          acts.append(editBtn, rmBtn, sw);
          row.append(lead, acts);
          return row;
        }));
      }
    }

    newBtn.addEventListener('click', () => (editor.hidden ? openEditor(-1) : closeEditor()));
    cancelBtn.addEventListener('click', closeEditor);
    filter.addEventListener('input', render);
    defaultSel.addEventListener('change', () => saveRouting({ defaultTarget: defaultSel.value || 'little_ass' }));
    saveBtn.addEventListener('click', () => {
      const pattern = formatRulePattern(patInput.value);
      const spaceId = spaceSel.value || 'personal';
      if (!pattern || pattern.length > 160) {
        errEl.textContent = 'Enter a site or domain (e.g. github.com or *.github.com).';
        return;
      }
      const next = getRules().slice();
      const entry = {
        id: (editingIndex >= 0 && next[editingIndex] && next[editingIndex].id) ? next[editingIndex].id : ('atc_' + Date.now()),
        pattern,
        spaceId,
        enabled: editingIndex >= 0 && next[editingIndex] ? (next[editingIndex].enabled !== false) : true,
      };
      if (editingIndex >= 0 && editingIndex < next.length) next[editingIndex] = entry;
      else next.push(entry);
      closeEditor();
      saveRouting({ rules: next });
    });

    if (window.assMotion && window.assMotion.PatternSuggest) {
      window.assMotion.PatternSuggest(patInput, {
        spaceLabel: spaceName,
        fetchSuggestions: (q) => loadSuggestions(q),
      });
    }

    function load() {
      loaded = true;
      render();
    }
    function sync() {
      if (loaded) render();
    }
    function escape(e) {
      if (!editor.hidden) {
        closeEditor();
        newBtn.focus();
        return true;
      }
      if (e.target === filter && filter.value) {
        filter.value = '';
        render();
        return true;
      }
      return false;
    }
    return { load, sync, escape, loaded: () => loaded, refreshScrollFades: () => updateScrollFades(scroller) };
  })();

  // ============================================================================
  // Extensions
  // ============================================================================
  sections.extensions = (() => {
    const filter = $('extensions-filter');
    const scroller = $('extensions-scroll');
    bindScrollFades(scroller, scroller, { vertical: true, horizontal: false });
    let list = [];
    let loaded = false;
    let seq = 0;
    let applied = 0;
    let armed = '';
    let armTimer = 0;
    const busy = new Set();

    function normalize(snapshot) {
      const raw = snapshot && Array.isArray(snapshot.extensions) ? snapshot.extensions : null;
      if (!raw) return null;
      return raw
        .filter((e) => e && typeof e.id === 'string' && e.id)
        .map((e) => ({
          id: e.id,
          name: str(e.name, e.id),
          shortName: str(e.shortName) || str(e.name, e.id),
          version: str(e.version),
          description: str(e.description),
          enabled: e.enabled === true,
          pinned: e.pinned === true,
          mayDisable: e.mayDisable !== false,
        }))
        .sort((a, b) => a.name.localeCompare(b.name, undefined, { sensitivity: 'base' }));
    }
    function adopt(snapshot, at) {
      const next = normalize(snapshot);
      if (!next) return false;
      if (at < applied) return true;
      applied = at;
      list = next;
      loaded = true;
      render();
      return true;
    }
    const monogram = (s) => (graphemes(str(s)).filter((g) => /\p{L}|\p{N}/u.test(g)).slice(0, 2).join('') || '?').toLocaleUpperCase();

    // The extension's own icon from chrome://extension-icon, over its monogram.
    // Outside ass the monogram alone.
    function extIcon(x) {
      const m = el('span', 'lib-ext-mono', monogram(x.shortName));
      m.setAttribute('aria-hidden', 'true');
      if (!live) return m;
      const img = el('img');
      img.alt = '';
      img.width = 24;
      img.height = 24;
      img.decoding = 'async';
      img.addEventListener('load', () => m.classList.add('has-img'), { once: true });
      img.addEventListener('error', () => img.remove(), { once: true });
      m.append(img);
      img.src = 'chrome://extension-icon/' + encodeURIComponent(x.id) + '/32/0';
      return m;
    }

    function card(x) {
      const root = el('article', 'lib-ext');
      root.setAttribute('role', 'listitem');
      root.dataset.enabled = String(x.enabled);
      if (busy.has(x.id)) root.setAttribute('aria-busy', 'true');
      const head = el('div', 'lib-ext-head');
      const text = el('div', 'lib-ext-text');
      const title = el('div', 'lib-ext-title');
      const name = el('h3', 'lib-ext-name', x.name);
      name.setAttribute('dir', 'auto');
      name.title = x.name + '\n' + x.id;
      title.append(name);
      if (x.version) {
        const ver = el('span', 'lib-ext-ver num', x.version);
        ver.title = x.version;
        title.append(ver);
      }
      const desc = el('p', 'sh-dim lib-ext-desc', x.description || 'No description.');
      desc.setAttribute('dir', 'auto');
      desc.title = desc.textContent;
      text.append(title, desc);
      head.append(extIcon(x), text);

      const actions = el('div', 'lib-ext-actions');
      const pin = button('lib-act lib-pin');
      pin.dataset.key = 'pin:' + x.id;
      pin.setAttribute('aria-pressed', String(x.pinned));
      pin.setAttribute('aria-label', (x.pinned ? 'Unpin ' : 'Pin ') + x.name + (x.pinned ? ' from' : ' to') + ' the sidebar');
      pin.title = x.pinned ? 'Shown in your sidebar' : 'Show in your sidebar';
      pin.append(svg(ICON.pin, { variant: x.pinned ? 'fill' : 'outline', trigger: 'parent' }), el('span', '', x.pinned ? 'Pinned' : 'Pin'));
      pin.addEventListener('click', () => change(x, { pinned: !x.pinned }, 'ass.extensions.setPinned', x.pinned ? 'Not unpinned' : 'Not pinned'));

      const end = el('div', 'lib-ext-end');
      const remove = button('lib-act', armed === x.id ? 'Confirm remove?' : 'Remove');
      remove.dataset.key = 'remove:' + x.id;
      if (armed === x.id) remove.dataset.confirm = 'true';
      remove.disabled = !x.mayDisable;
      remove.setAttribute('aria-label', (armed === x.id ? 'Confirm removing ' : 'Remove ') + x.name);
      if (!x.mayDisable) remove.title = 'Installed by your organization. It cannot be removed here.';
      remove.addEventListener('click', () => onRemove(x));
      // A re-render swaps this button for a new one with the same key, which
      // takes the focus back; only a real move elsewhere disarms.
      remove.addEventListener('blur', () => {
        setTimeout(() => {
          const now = document.activeElement;
          if (armed === x.id && !(now && now.dataset && now.dataset.key === 'remove:' + x.id)) disarm();
        }, 0);
      });
      const sw = button('switch');
      sw.dataset.key = 'switch:' + x.id;
      sw.setAttribute('role', 'switch');
      sw.setAttribute('aria-checked', String(x.enabled));
      sw.setAttribute('aria-label', (x.enabled ? 'Turn off ' : 'Turn on ') + x.name);
      sw.disabled = !x.mayDisable;
      sw.title = x.mayDisable ? (x.enabled ? 'On' : 'Off') : 'Installed by your organization. It cannot be turned off here.';
      sw.append(el('span', 'switch-thumb'));
      sw.addEventListener('click', () => change(x, { enabled: !x.enabled }, 'ass.extensions.setEnabled', x.enabled ? 'Not turned off' : 'Not turned on'));
      end.append(remove, sw);
      actions.append(pin, end);
      root.append(head, actions);
      return root;
    }

    function render() {
      if (!loaded) return;
      const total = list.length;
      const q = filter.value.trim().toLowerCase();
      const shown = list.filter((e) => !q || [e.name, e.shortName, e.description, e.id].some((s) => s.toLowerCase().includes(q)));
      replaceKeepingFocus($('extensions-list'), shown.map(card), scroller);
      updateScrollFades(scroller);
      if (!total) showEmpty('extensions', 'No extensions yet', 'Extensions from the Chrome Web Store work in ass.');
      else if (!shown.length) showEmpty('extensions', 'No extension matches “' + filter.value.trim() + '”', '');
      else showEmpty('extensions', '', '');
    }
    filter.addEventListener('input', render);

    // Drawn at once, then the browser's snapshot is taken.
    function change(x, patch, method, verb) {
      const before = { ...x };
      const target = list.find((e) => e.id === x.id);
      if (!target) return;
      Object.assign(target, patch);
      if (!live) {
        render();
        preview('not saved');
        return;
      }
      busy.add(x.id);
      render();
      const at = ++seq;
      send(method, { id: x.id, ...patch }).then(
        (snapshot) => {
          busy.delete(x.id);
          if (!adopt(snapshot, at)) {
            render();
            failed(verb, 'no answer from the browser');
          }
        },
        (reason) => {
          busy.delete(x.id);
          const now = list.find((e) => e.id === x.id);
          if (now) Object.assign(now, before);
          render();
          failed(verb, reason);
        },
      );
    }

    function disarm() {
      if (!armed) return false;
      clearTimeout(armTimer);
      armed = '';
      render();
      return true;
    }
    function onRemove(x) {
      if (!x.mayDisable) return;
      if (armed !== x.id) {
        clearTimeout(armTimer);
        armed = x.id;
        armTimer = setTimeout(disarm, CONFIRM_MS);
        render();
        return;
      }
      clearTimeout(armTimer);
      armed = '';
      if (!live) {
        list = list.filter((e) => e.id !== x.id);
        render();
        filter.focus();
        preview('not removed');
        return;
      }
      busy.add(x.id);
      render();
      setStatus('saving', 'Removing…');
      const at = ++seq;
      send('ass.extensions.uninstall', { id: x.id }).then(
        (snapshot) => {
          busy.delete(x.id);
          if (!adopt(snapshot, at)) failed('Not removed', 'no answer from the browser');
          else if (list.some((e) => e.id === x.id)) failed('Not removed', 'the browser kept it');
          else {
            setStatus('saved', 'Removed ' + x.name);
            filter.focus();
          }
        },
        (reason) => {
          busy.delete(x.id);
          render();
          failed('Not removed', reason);
        },
      );
    }

    $('extensions-store').addEventListener('click', () => {
      if (live) chrome.send('ass.extensions.openStore', []);
      else preview('opens the Chrome Web Store and closes');
    });

    function load() {
      if (!live) {
        if (!loaded) adopt({ extensions: SAMPLE_EXTENSIONS }, ++seq);
        return;
      }
      const at = ++seq;
      send('ass.extensions.list').then(
        (snapshot) => {
          if (!adopt(snapshot, at)) failed('Could not load', 'no answer from the browser');
        },
        (reason) => failed('Could not load', reason),
      );
    }

    function escape(e) {
      if (disarm()) return true;
      if (e.target === filter && filter.value) {
        filter.value = '';
        render();
        return true;
      }
      return false;
    }
    // No listener for extensions: reload on show and when the page comes back.
    return { load, escape, loaded: () => loaded, reloadOnShow: true, refreshScrollFades: () => updateScrollFades(scroller) };
  })();

  // ---- Rail ---------------------------------------------------------------------
  const tabs = [...$('rail').querySelectorAll('[data-tab]')];
  const viewExitState = new WeakMap();

  function cancelViewExit(viewEl) {
    const state = viewEl ? viewExitState.get(viewEl) : null;
    if (!state) return;
    clearTimeout(state.timer);
    viewEl.removeEventListener('transitionend', state.onEnd);
    viewExitState.delete(viewEl);
  }

  function show(name, focusTab) {
    if (!TABS.includes(name)) name = 'spaces';
    const prevName = current;
    const prevView = prevName ? $('view-' + prevName) : null;
    const nextView = $('view-' + name);
    const wasDrawer = isFull && document.documentElement.dataset.layout === 'drawer';

    if (prevName === 'spaces' && name !== 'spaces' && sections.spaces.cancelDraft) {
      sections.spaces.cancelDraft();
    }
    current = name;
    const layoutMode = isFull && name !== 'spaces' ? 'drawer' : 'full';
    if (isFull) {
      document.documentElement.dataset.layout = layoutMode;
      for (const d of document.querySelectorAll('.lib-detail')) {
        d.inert = layoutMode === 'drawer';
      }
      if (live) {
        try { chrome.send('ass.library.setLayoutMode', [{ mode: layoutMode }]); } catch (_) {}
      }
    }

    const animateSwitch = Boolean(prevView && nextView && prevView !== nextView && !prefersReducedMotion());
    for (const t of tabs) {
      const on = t.dataset.tab === name;
      t.setAttribute('aria-selected', String(on));
      t.tabIndex = on ? 0 : -1;
      const viewEl = $('view-' + t.dataset.tab);
      if (!viewEl) continue;
      if (on) {
        cancelViewExit(viewEl);
        viewEl.hidden = false;
        viewEl.classList.remove('is-exiting');
        delete viewEl.dataset.wasDrawer;
        if (animateSwitch) {
          viewEl.classList.add('is-entering');
        } else {
          viewEl.classList.remove('is-entering');
        }
      } else if (animateSwitch && viewEl === prevView) {
        cancelViewExit(viewEl);
        viewEl.hidden = false;
        viewEl.dataset.wasDrawer = String(wasDrawer);
        viewEl.classList.remove('is-entering');
        void viewEl.offsetWidth;
        viewEl.classList.add('is-exiting');
        const finishExit = () => {
          cancelViewExit(viewEl);
          if (current !== t.dataset.tab) {
            viewEl.hidden = true;
            viewEl.classList.remove('is-exiting');
            delete viewEl.dataset.wasDrawer;
          }
        };
        const onEnd = (ev) => {
          if (ev.target === viewEl && ev.propertyName === 'opacity') finishExit();
        };
        viewEl.addEventListener('transitionend', onEnd);
        const timer = setTimeout(finishExit, 220);
        viewExitState.set(viewEl, { onEnd, timer });
      } else {
        cancelViewExit(viewEl);
        viewEl.hidden = true;
        viewEl.classList.remove('is-entering', 'is-exiting');
        delete viewEl.dataset.wasDrawer;
      }
    }

    if (animateSwitch && nextView) {
      void nextView.offsetWidth;
      nextView.classList.remove('is-entering');
    }

    if (isFull && document.documentElement.dataset.layoutReady !== 'true') {
      requestAnimationFrame(() => {
        document.documentElement.dataset.layoutReady = 'true';
      });
    }

    if (focusTab) tabs.find((t) => t.dataset.tab === name).focus();
    const s = sections[name];
    if (!s.loaded() || s.reloadOnShow) s.load();
    if (name === 'spaces' && sections.spaces.redrawArt) {
      requestAnimationFrame(() => sections.spaces.redrawArt());
    }
    if (s && s.refreshScrollFades) {
      requestAnimationFrame(() => s.refreshScrollFades());
    }
  }

  for (const t of tabs) t.addEventListener('click', () => show(t.dataset.tab, false));
  $('rail').addEventListener('keydown', (e) => {
    const i = tabs.indexOf(e.target);
    if (i < 0) return;
    let next = -1;
    if (e.key === 'ArrowDown') next = (i + 1) % tabs.length;
    else if (e.key === 'ArrowUp') next = (i - 1 + tabs.length) % tabs.length;
    else if (e.key === 'Home') next = 0;
    else if (e.key === 'End') next = tabs.length - 1;
    if (next < 0) return;
    e.preventDefault();
    show(tabs[next].dataset.tab, true);
  });

  // ---- Rail foot: Back, Theme, Settings ---------------------------------------------
  function closeSelf() {
    if (live) chrome.send('ass.closeSelf', []);
  }
  // Back closes the modal, or leaves the ass://library tab for the browser.
  function goBack() {
    if (sections.spaces.cancelDraft) sections.spaces.cancelDraft();
    if (!live) {
      preview('returns to the browser');
      return;
    }
    try {
      chrome.send('ass.library.close', []);
    } catch (_) {
      closeSelf();
    }
  }
  // OpenOrFocusAssPage hands the page to the window's modal host when one is
  // bound, so no ass.closeSelf follows: it could close the page just opened.
  function openPage(page) {
    if (live) chrome.send('ass.start.openPage', [{ page }]);
    else preview('opens ' + page[0].toUpperCase() + page.slice(1));
  }
  $('back').addEventListener('click', goBack);
  $('open-theme').addEventListener('click', () => openPage('theme'));
  $('open-settings').addEventListener('click', () => openPage('settings'));

  // Esc unwinds what is open in the section first, then closes the Library.
  // preventDefault tells apply.js's modal handler not to close it a second time.
  addEventListener('keydown', (e) => {
    if (e.key !== 'Escape' || e.isComposing || e.defaultPrevented) return;
    e.preventDefault();
    if (sections.spaces.cancelDrag && sections.spaces.cancelDrag()) return;
    const s = sections[current];
    if (s && s.escape(e)) return;
    goBack();
  });

  // In Full-Browser / Drawer Library mode, swiping toward the outer screen edge smoothly
  // slides Library out back to Space 0 (1:1 native macOS phases + wheel fallback).
  if (isFull) {
    let swipeAcc = 0;
    let swipeTimer = 0;
    let swipeClosed = false;
    let lastBoardScrollTs = 0;
    let lastArtScrollTs = 0;
    let lastSidebarSide = 'left';
    const boardEl = $('spaces');
    const artsEl = $('space-arts');
    let prevBoardScrollLeft = boardEl ? boardEl.scrollLeft : 0;
    if (boardEl) {
      boardEl.addEventListener('scroll', () => {
        if (Math.abs(boardEl.scrollLeft - prevBoardScrollLeft) > 0.5) {
          prevBoardScrollLeft = boardEl.scrollLeft;
          lastBoardScrollTs = performance.now();
        }
      }, { passive: true });
    }
    let prevArtScrollLeft = artsEl ? artsEl.scrollLeft : 0;
    if (artsEl) {
      artsEl.addEventListener('scroll', () => {
        if (Math.abs(artsEl.scrollLeft - prevArtScrollLeft) > 0.5) {
          prevArtScrollLeft = artsEl.scrollLeft;
          lastArtScrollTs = performance.now();
        }
      }, { passive: true });
    }
    const libSwipe = {
      active: false,
      mode: 'undecided', // 'undecided' | 'vertical' | 'board-scroll' | 'close'
      sidebarSide: 'left',
      closeSign: 1,
      rawX: 0,
      rawY: 0,
      velX: 0,
      lastTs: 0,
      lastNativeTs: 0,
      started: false,
      overBoard: false,
      inArtStrip: false,
      boardScrollable: false,
      gestureStartedAtCloseEdge: false,
      closeOriginX: 0,
      spanW: 0,
    };
    function getCloseSpanW() {
      if (isFull && current === 'spaces') {
        return Math.max(620, Math.min(960, (window.innerWidth || 1280) * 0.72));
      }
      return Math.max(240, Math.min(window.innerWidth || 384, 480) * 0.8);
    }
    function canNodeScrollHoriz(elNode, closeSign) {
      if (!(elNode instanceof Element)) return false;
      if (elNode.scrollWidth <= elNode.clientWidth + 4) return false;
      const st = getComputedStyle(elNode);
      if (st.overflowX !== 'auto' && st.overflowX !== 'scroll') return false;
      const isRtl = st.direction === 'rtl';
      if (closeSign > 0) {
        return isRtl
          ? elNode.scrollLeft < -2
          : elNode.scrollLeft + elNode.clientWidth < elNode.scrollWidth - 2;
      }
      return isRtl
        ? Math.abs(elNode.scrollLeft) + elNode.clientWidth < elNode.scrollWidth - 2
        : elNode.scrollLeft > 2;
    }
    function canScrollAtPoint(x, y, closeSign) {
      const hit = document.elementFromPoint(x, y);
      for (let elNode = hit instanceof Element ? hit : null; elNode; elNode = elNode.parentElement) {
        if (canNodeScrollHoriz(elNode, closeSign)) return true;
      }
      return false;
    }
    function canScrollInSwipeDirection(target, closeSign) {
      for (let elNode = target instanceof Element ? target : null; elNode; elNode = elNode.parentElement) {
        if (canNodeScrollHoriz(elNode, closeSign)) return true;
      }
      return false;
    }
    function onLibraryWheelPhase(ev) {
      if (!ev || !live) return;
      const now = performance.now();
      libSwipe.lastNativeTs = now;
      if (ev.momentumPhase && ev.momentumPhase !== 'none') return;

      const phase = ev.phase || 'none';
      if (phase === 'may_begin') return;
      const dx = Number(ev.dx) || 0;
      const dy = Number(ev.dy) || 0;
      const x = Number(ev.x) || 0;
      const y = Number(ev.y) || 0;
      const ts = Number(ev.ts) || now;
      const hasNativeRaw = Number.isFinite(ev.rawX);
      const hasNativeRawY = Number.isFinite(ev.rawY);
      const hasNativeVel = Number.isFinite(ev.velX);

      if (phase === 'began') {
        const side = ev.sidebarSide === 'right' ? 'right' : 'left';
        const closeSign = side === 'right' ? -1 : 1;
        lastSidebarSide = side;

        const hit = document.elementFromPoint(x, y);
        const inRail = hit instanceof Element ? Boolean(hit.closest('.lib-rail')) : x < 84;
        const inInspector = hit instanceof Element ? Boolean(hit.closest('.lib-inspector')) : false;
        const inArtStrip = hit instanceof Element ? Boolean(hit.closest('.lib-art-strip')) : false;
        const overBoard = !inRail && !inInspector && current === 'spaces' && Boolean(boardEl)
          && (hit instanceof Element ? boardEl.contains(hit) : x >= 84);
        const boardScrollable = Boolean(boardEl && boardEl.scrollWidth > boardEl.clientWidth + 2);
        const atCloseEdge = !overBoard || !boardScrollable || !canNodeScrollHoriz(boardEl, closeSign);

        libSwipe.active = true;
        libSwipe.mode = 'undecided';
        libSwipe.sidebarSide = side;
        libSwipe.closeSign = closeSign;
        libSwipe.rawX = hasNativeRaw ? Number(ev.rawX) : 0;
        libSwipe.rawY = hasNativeRawY ? Number(ev.rawY) : 0;
        libSwipe.velX = hasNativeVel ? Number(ev.velX) : 0;
        libSwipe.lastTs = ts;
        libSwipe.started = false;
        libSwipe.overBoard = overBoard;
        libSwipe.inArtStrip = inArtStrip;
        libSwipe.boardScrollable = boardScrollable;
        libSwipe.gestureStartedAtCloseEdge = atCloseEdge;
        libSwipe.closeOriginX = 0;
        libSwipe.spanW = getCloseSpanW();
        // NEVER hijack horizontal scrolling over .lib-board or #space-inspector .lib-art-strip.
        if (
          (overBoard && boardScrollable && (!atCloseEdge || now - lastBoardScrollTs < 350))
          || (inArtStrip && (canScrollAtPoint(x, y, closeSign) || now - lastArtScrollTs < 350))
        ) {
          libSwipe.mode = 'board-scroll';
        }
      }
      if (!libSwipe.active) return;

      const spanW = libSwipe.spanW || getCloseSpanW();
      const closeSign = libSwipe.closeSign || 1;

      if (phase === 'began' || phase === 'changed' || phase === 'stationary') {
        if (sections.spaces.isDragging && sections.spaces.isDragging()) {
          libSwipe.mode = 'vertical';
          return;
        }
        const dtSec = Math.max(0.006, Math.min(0.08, Math.max(ts - libSwipe.lastTs, 6) / 1000));
        libSwipe.lastTs = ts;
        if (hasNativeRaw) {
          libSwipe.rawX = Number(ev.rawX);
        } else {
          libSwipe.rawX += dx;
        }
        if (hasNativeRawY) {
          libSwipe.rawY = Number(ev.rawY);
        } else {
          libSwipe.rawY += dy;
        }
        libSwipe.velX = hasNativeVel
          ? Number(ev.velX)
          : (libSwipe.velX * 0.55 + (dx / dtSec) * 0.45);

        const closeDelta = libSwipe.rawX * closeSign;
        if (libSwipe.mode === 'undecided') {
          const mag = Math.hypot(libSwipe.rawX, libSwipe.rawY);
          // Protect vertical & diagonal column/list scrolling from horizontal swipe capture.
          if (mag >= 8 && Math.abs(libSwipe.rawY) >= Math.abs(libSwipe.rawX) * 0.9) {
            libSwipe.mode = 'vertical';
            return;
          }
          if (closeDelta < -2) {
            libSwipe.mode = libSwipe.overBoard || libSwipe.inArtStrip ? 'board-scroll' : 'vertical';
            return;
          }
          if (canScrollAtPoint(x, y, closeSign)) {
            libSwipe.mode = 'board-scroll';
            return;
          }
          if (libSwipe.inArtStrip && now - lastArtScrollTs < 350) {
            libSwipe.mode = 'board-scroll';
            return;
          }
          if (libSwipe.overBoard) {
            if (libSwipe.boardScrollable && (!libSwipe.gestureStartedAtCloseEdge || now - lastBoardScrollTs < 350)) {
              libSwipe.mode = 'board-scroll';
              return;
            }
            if (closeDelta <= 14 || closeDelta <= Math.abs(libSwipe.rawY) * 1.4) return;
            libSwipe.mode = 'close';
            libSwipe.started = true;
            libSwipe.closeOriginX = libSwipe.rawX;
          } else {
            if (mag < 4) return;
            if (closeDelta <= 6 || closeDelta <= Math.abs(libSwipe.rawY) * 1.15) return;
            libSwipe.mode = 'close';
            libSwipe.started = true;
            libSwipe.closeOriginX = 0;
          }
          if (!prefersReducedMotion()) {
            chrome.send('ass.library.swipe', [{ action: 'start', progress: 1, velocity: 0 }]);
          }
        }

        if (libSwipe.mode !== 'close' || prefersReducedMotion()) return;
        const sensGain = swipeSensitivityPref / 0.72;
        const effectiveX = Math.max(0, (libSwipe.rawX - libSwipe.closeOriginX) * closeSign * sensGain);
        const progress = 1 - effectiveX / spanW;
        chrome.send('ass.library.swipe', [{ action: 'progress', progress, velocity: 0 }]);
        return;
      }

      if (phase === 'ended' || phase === 'cancelled') {
        const wasClose = libSwipe.mode === 'close' && libSwipe.started;
        const finalRawX = hasNativeRaw ? Number(ev.rawX) : libSwipe.rawX;
        const finalVelX = phase === 'cancelled' ? 0 : (hasNativeVel ? Number(ev.velX) : libSwipe.velX);
        const closeOriginX = libSwipe.closeOriginX;
        libSwipe.active = false;
        libSwipe.mode = 'undecided';
        libSwipe.sidebarSide = 'left';
        libSwipe.closeSign = 1;
        libSwipe.rawX = 0;
        libSwipe.rawY = 0;
        libSwipe.velX = 0;
        libSwipe.started = false;
        libSwipe.overBoard = false;
        libSwipe.inArtStrip = false;
        libSwipe.boardScrollable = false;
        libSwipe.gestureStartedAtCloseEdge = false;
        libSwipe.closeOriginX = 0;
        libSwipe.spanW = 0;
        if (wasClose) {
          const sensGain = swipeSensitivityPref / 0.72;
          const effectiveX = Math.max(0, (finalRawX - closeOriginX) * closeSign * sensGain);
          const closeVel = finalVelX * closeSign * sensGain;
          if (prefersReducedMotion()) {
            if (phase === 'ended' && (effectiveX >= spanW * 0.28 || (effectiveX > 24 && closeVel > 240))) {
              goBack();
            }
            return;
          }
          const progress = 1 - effectiveX / spanW;
          const vel = -closeVel / spanW; // negative moves toward 0 (closed)
          chrome.send('ass.library.swipe', [{
            action: phase === 'cancelled' ? 'cancel' : 'end',
            progress,
            velocity: vel,
          }]);
        }
      }
    }
    assTheme.addWebUIListener('ass-wheel-phase', onLibraryWheelPhase);
    assTheme.addWebUIListener('ass-library-show', (payload) => {
      swipeClosed = false;
      swipeAcc = 0;
      const wantTab = payload && typeof payload.tab === 'string' && TABS.includes(payload.tab)
        ? payload.tab
        : current;
      show(wantTab, false);
      const sec = sections[current];
      if (sec) sec.load();
      if (current !== 'spaces') sections.spaces.load();
    });

    addEventListener('wheel', (e) => {
      if (performance.now() - libSwipe.lastNativeTs < 400) {
        if (libSwipe.active && libSwipe.mode === 'close') e.preventDefault();
        return;
      }
      if (sections.spaces.isDragging && sections.spaces.isDragging()) return;
      if (swipeClosed || performance.now() - mountTs < 350) return;
      const closeSign = lastSidebarSide === 'right' ? -1 : 1;
      const signedDeltaX = e.deltaX * closeSign;
      const inBoard = Boolean(boardEl && e.target instanceof Element && boardEl.contains(e.target));
      const inArtStrip = Boolean(artsEl && e.target instanceof Element && artsEl.contains(e.target));
      if (inBoard) {
        if (signedDeltaX <= 0 || Math.abs(e.deltaX) <= Math.abs(e.deltaY) * 1.4) {
          if (signedDeltaX < -4) swipeAcc = 0;
          return;
        }
        if (canScrollInSwipeDirection(e.target, closeSign)) {
          lastBoardScrollTs = performance.now();
          swipeAcc = 0;
          return;
        }
        if (performance.now() - lastBoardScrollTs < 350) {
          swipeAcc = 0;
          return;
        }
      } else {
        if (Math.abs(e.deltaY) >= Math.abs(e.deltaX) * 0.9 || signedDeltaX <= 0) {
          if (signedDeltaX < -4) swipeAcc = 0;
          return;
        }
        if (canScrollInSwipeDirection(e.target, closeSign)) {
          if (inArtStrip) lastArtScrollTs = performance.now();
          swipeAcc = 0;
          return;
        }
        if (inArtStrip && performance.now() - lastArtScrollTs < 350) {
          swipeAcc = 0;
          return;
        }
      }
      swipeAcc += signedDeltaX;
      clearTimeout(swipeTimer);
      swipeTimer = setTimeout(() => { swipeAcc = 0; }, 110);
      const commitPx = Math.round(72 * (0.72 / swipeSensitivityPref));
      if (swipeAcc >= commitPx) {
        swipeClosed = true;
        clearTimeout(swipeTimer);
        goBack();
      }
    }, { passive: false });
  }

  // ---- Start ------------------------------------------------------------------------
  const syncSpacesForTheme = (reload = true) => {
    if (sections.spaces.refreshTheme) sections.spaces.refreshTheme({ reload });
    else if (sections.spaces.redrawArt) sections.spaces.redrawArt();
  };
  assTheme.addWebUIListener('ass-theme-changed', (t) => {
    assTheme.apply(t);
    syncSpacesForTheme(true);
  });
  if (typeof matchMedia === 'function') {
    const schemeMq = matchMedia('(prefers-color-scheme: dark)');
    if (typeof schemeMq.addEventListener === 'function') {
      schemeMq.addEventListener('change', () => syncSpacesForTheme(true));
    }
  }
  if (live) {
    send('ass.getTheme').then((t) => {
      assTheme.apply(t);
      syncSpacesForTheme(false);
    }, () => {});
    document.addEventListener('visibilitychange', () => {
      if (!document.hidden && current === 'extensions') sections.extensions.load();
    });
  }
  show(params.get('tab'), false);
  // Every detail pane offers "Open in Space", so the Spaces snapshot loads
  // whichever section opened first (show() already loaded it for Spaces).
  if (current !== 'spaces') sections.spaces.load();
