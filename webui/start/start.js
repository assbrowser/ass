// ass://start — New Tab.
//
// Registered messages on this page: ass.getTheme, ass.getStartPrefs,
// ass.start.navigate, ass.start.query, ass.start.activateTab,
// ass.start.selectSpace, ass.start.openPage, ass.openCommandBar; listeners
// 'ass-theme-changed' and 'ass-start-prefs-changed'.
// Typing opens a list under the field (tabs, Spaces, bookmarks, history and
// ass's pages, from ass.start.query). Enter runs the highlighted row; with
// nothing listed it sends what was typed to ass.start.navigate, which opens a
// web address, a file path or a search in this tab. ⌘K, or the ⌘K key in the
// field, opens the browser's command bar; '/' brings the keyboard to the field.
//
// A standalone preview (no browser behind it) takes ?tone=light|dark,
// ?art=<any id in ART_CATALOG, custom-image or custom-photo>,
// ?look=halftone|stipple|grid, ?motion=gentle|still, ?clock=1 and ?links=0.
// The two custom styles show a built-in test scene there.
//
// The art moves while the pointer does and for ART_REST_S after; then it eases
// to a stop and nothing is drawn until the pointer moves again. A converted
// picture ('custom-image') is one frame, and a picture shown as it is
// ('custom-photo') is an <img>, so neither runs a frame at rest.

import {
  startLoop,
  ART_STYLES,
  ART_BACKDROP,
  DOT_BACKDROP_ASPECT,
  demoScenePixels,
  dotGridFromPixels,
} from '../dot-art.js';

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const body = document.body;
const params = new URLSearchParams(location.search);

if (!live) {
  const tone = params.get('tone');
  if (tone === 'light' || tone === 'dark') {
    assTheme.apply({ ...assTheme.DEFAULT, tone });
  }
}

// ---- Preferences ------------------------------------------------------------
const ART_REST_S = 8;
const DEFAULT_PREFS = Object.freeze({
  art_style: 'mark',
  art_motion: 'gentle',
  show_clock: false,
  show_shortcuts: true,
  image_grid: null,
  image_data_url: null,
});

// A picture style without its picture falls back: the photo to its dots, the
// dots to the mark.
const checkedPrefs = (p) => {
  const image_grid = assTheme.sanitizeImageGrid(p && (p.image_grid || p.imageGrid));
  const image_data_url = assTheme.sanitizeImageDataUrl(p && p.image_data_url);
  let art_style = p && p.art_style;
  if (art_style === 'custom-photo' && !image_data_url) art_style = 'custom-image';
  if (art_style === 'custom-image' && !image_grid) art_style = DEFAULT_PREFS.art_style;
  if (art_style !== 'custom-photo' && art_style !== 'custom-image' && !ART_STYLES.includes(art_style)) {
    art_style = DEFAULT_PREFS.art_style;
  }
  return {
    art_style,
    art_motion: p && p.art_motion === 'still' ? 'still' : 'gentle',
    show_clock: p && typeof p.show_clock === 'boolean' ? p.show_clock : DEFAULT_PREFS.show_clock,
    show_shortcuts:
      p && typeof p.show_shortcuts === 'boolean' ? p.show_shortcuts : DEFAULT_PREFS.show_shortcuts,
    image_grid,
    image_data_url,
  };
};

// The test scene a standalone preview shows for the two picture styles.
function previewPicture(style) {
  const w = 640;
  const h = 400;
  const pixels = demoScenePixels(w, h);
  if (style === 'custom-image') {
    const look = params.get('look') || 'halftone';
    return { image_grid: dotGridFromPixels(pixels, w, h, { look, density: 'fine', aspect: DOT_BACKDROP_ASPECT }) };
  }
  const canvas = document.createElement('canvas');
  canvas.width = w;
  canvas.height = h;
  canvas.getContext('2d').putImageData(new ImageData(pixels, w, h), 0, 0);
  return { image_data_url: canvas.toDataURL('image/png') };
}

const previewPrefs = () => {
  const art_style = params.get('art') || DEFAULT_PREFS.art_style;
  return {
    art_style,
    art_motion: params.get('motion') || DEFAULT_PREFS.art_motion,
    show_clock: params.get('clock') === '1',
    show_shortcuts: params.get('links') !== '0',
    ...(art_style === 'custom-image' || art_style === 'custom-photo' ? previewPicture(art_style) : null),
  };
};

// The photo is up to 750,000 characters, so it is compared as a string and
// never serialized again.
const samePrefs = (a, b) =>
  a.art_style === b.art_style &&
  a.art_motion === b.art_motion &&
  a.show_clock === b.show_clock &&
  a.show_shortcuts === b.show_shortcuts &&
  a.image_data_url === b.image_data_url &&
  JSON.stringify(a.image_grid) === JSON.stringify(b.image_grid);

let prefs = null;

// ---- Art --------------------------------------------------------------------
let stopArt = () => {};
let artSpecKey = '';
let artInk = '';

const resolvedThemeInk = () => {
  const t = assTheme.current;
  if (t && t.colors && t.colors.artInk) return t.colors.artInk;
  if (!t.colors && t.tone === 'system') return null;
  const cs = getComputedStyle(document.documentElement);
  return cs.getPropertyValue('--art-ink').trim() || cs.getPropertyValue('--ink').trim() || null;
};

// A picture shown as it is: an <img> over the page, under the scrim. It fades
// in once decoded; one that cannot be decoded gives way to the next style.
const photo = $('photo');
let photoUrl = null;
function showPhoto(url) {
  body.toggleAttribute('data-photo', Boolean(url));
  $('scrim').hidden = !url;
  if (url === photoUrl) return;
  photoUrl = url;
  photo.removeAttribute('data-shown');
  photo.hidden = !url;
  if (!url) {
    photo.removeAttribute('src');
    return;
  }
  photo.decoding = 'async';
  photo.src = url;
  photo.decode().then(
    () => {
      if (photoUrl === url) photo.setAttribute('data-shown', '');
    },
    () => {
      if (photoUrl === url) applyPrefs({ ...prefs, image_data_url: null });
    },
  );
}

// Restarts the art only when what it draws changed, so its motion runs on.
function drawArt() {
  const style = prefs.art_style;
  const isPhoto = style === 'custom-photo';
  showPhoto(isPhoto ? prefs.image_data_url : null);
  if (isPhoto) {
    if (artSpecKey === 'photo') return;
    artSpecKey = 'photo';
    stopArt();
    stopArt = () => {};
    $('hero').hidden = true;
    $('field').hidden = true;
    return;
  }
  const t = assTheme.current;
  const isMark = style === 'mark';
  const opts = {
    motion: prefs.art_motion,
    rest: ART_REST_S,
    pattern: isMark ? 'honeycomb' : t.pattern,
    shape: isMark ? 'round' : t.shape,
    density: t.density,
    imageGrid: style === 'custom-image' ? prefs.image_grid : null,
  };
  const ink = resolvedThemeInk();
  const specKey = JSON.stringify([
    style,
    opts.motion,
    opts.pattern,
    opts.shape,
    opts.density,
    isMark && body.hasAttribute('data-clock'),
    opts.imageGrid,
  ]);
  if (specKey === artSpecKey) {
    if (ink === artInk) return;
    artInk = ink;
    if (typeof stopArt.setInk === 'function') {
      stopArt.setInk(ink);
      return;
    }
    if (typeof stopArt.update === 'function') {
      stopArt.update({ ink });
      return;
    }
  }
  artSpecKey = specKey;
  artInk = ink;
  stopArt();
  stopArt = () => {};
  const hero = $('hero');
  const field = $('field');
  // Shown before starting, so each canvas is measured at its real size.
  hero.hidden = !isMark;
  field.hidden = isMark || style === 'none';
  if (isMark) stopArt = startLoop(hero, 'mark', { ...opts, ink });
  else if (style !== 'none') stopArt = startLoop(field, style, { ...opts, ink, ...ART_BACKDROP });
}

// ---- Clock ------------------------------------------------------------------
const timeFormat = new Intl.DateTimeFormat(undefined, { hour: 'numeric', minute: '2-digit' });
const dateFormat = new Intl.DateTimeFormat(undefined, {
  weekday: 'short',
  month: 'short',
  day: 'numeric',
});
const two = (n) => String(n).padStart(2, '0');
let clockTimer = 0;

function tick() {
  const now = new Date();
  const parts = timeFormat.formatToParts(now);
  const part = (type) => (parts.find((p) => p.type === type) || { value: '' }).value;
  const hourIdx = parts.findIndex((p) => p.type === 'hour');
  const sepPart = hourIdx >= 0 ? parts.slice(hourIdx + 1).find((p) => p.type === 'literal') : null;
  const sep = (sepPart && sepPart.value) || part('literal') || ':';
  const time = $('clock-time');
  time.textContent = part('hour') + sep + part('minute');
  time.dateTime = two(now.getHours()) + ':' + two(now.getMinutes());
  $('clock-date').textContent = dateFormat.format(now);
}

function syncClockTimer() {
  clearInterval(clockTimer);
  clockTimer = 0;
  if (prefs && prefs.show_clock) {
    tick();
    if (!document.hidden) clockTimer = setInterval(tick, 15000);
  }
}

function applyPrefs(next) {
  const p = checkedPrefs(next);
  if (prefs && samePrefs(p, prefs)) return;
  prefs = p;
  $('clock').hidden = !p.show_clock;
  body.toggleAttribute('data-clock', p.show_clock);
  syncClockTimer();
  $('extras').hidden = !p.show_shortcuts;
  drawArt();
}

// ---- Theme ------------------------------------------------------------------
let lastServerTheme = null;
let blendActive = false;
let blendTimer = 0;
const applyTheme = (next) => {
  lastServerTheme = next;
  if (blendActive) return;
  if (assTheme.apply(next)) {
    if (prefs) drawArt();
  }
};
const finishLiveBlend = () => {
  clearTimeout(blendTimer);
  blendTimer = 0;
  blendActive = false;
  assTheme.clearLiveBlend(lastServerTheme);
  const restoredInk = resolvedThemeInk();
  artInk = restoredInk;
  if (typeof stopArt.setInk === 'function') {
    stopArt.setInk(restoredInk);
  }
  if (prefs) drawArt();
};

// ---- The field ----------------------------------------------------------------
const q = $('q');

const openCommandBar = () => {
  if (live) chrome.send('ass.openCommandBar', []);
  else q.focus();
};

// A typed web address, or null. Used only by a standalone preview, where no
// browser is behind the page to resolve what was typed.
const webAddress = (text) => {
  if (!text || /\s/.test(text)) return null;
  if (/^https?:\/\//i.test(text)) {
    try {
      return new URL(text).href;
    } catch {
      return null;
    }
  }
  if (/^[a-z][a-z0-9+.-]*:/i.test(text) && !/^[^:/]+:\d+(\/|$)/.test(text)) return null;
  const host = text.split(/[/?#]/)[0];
  const loopback = /^(localhost|127\.0\.0\.1)(:\d+)?$/i.test(host);
  if (!loopback && !/^[a-z0-9-]+(\.[a-z0-9-]+)+(:\d+)?$/i.test(host)) return null;
  try {
    return new URL((loopback ? 'http://' : 'https://') + text).href;
  } catch {
    return null;
  }
};

const send = (method, payload) => {
  if (live) chrome.send(method, [payload]);
};

// Opens what was typed, or an address picked from the list, in this tab.
// `newTab` is sent for ⌘+Enter; the browser decides whether it honours it.
function go(input, newTab = false) {
  if (live) {
    send('ass.start.navigate', { input, newTab });
    return;
  }
  const url = webAddress(input);
  if (url) location.assign(url);
}

$('ask').addEventListener('submit', (e) => {
  e.preventDefault();
  const input = q.value.trim();
  if (input) go(input);
});
$('cmdk').addEventListener('click', openCommandBar);
// The whole pill is the field: a click anywhere on it brings the caret.
$('ask').addEventListener('click', (e) => {
  if (e.target !== q && !$('cmdk').contains(e.target)) q.focus();
});

// ---- Suggestions under the field -------------------------------------------
// As the command bar does: what was typed first, then open tabs, Spaces,
// bookmarks, history and ass's own pages. ass.start.query answers with every
// tab and Space, so those are matched here; bookmarks and history come matched
// by the browser and are matched again while a newer answer is on its way.

const SVG_NS = 'http://www.w3.org/2000/svg';
// Paths on a 16 px grid, the same as the command bar's.
const ICON = {
  search: [['circle', { cx: 7, cy: 7, r: 4.3 }], ['path', { d: 'M10.2 10.2 13.4 13.4' }]],
  url: [
    ['circle', { cx: 8, cy: 8, r: 5.5 }],
    ['path', { d: 'M2.8 8h10.4M8 2.5a8.2 8.2 0 0 1 0 11M8 2.5a8.2 8.2 0 0 0 0 11' }],
  ],
  file: [['path', { d: 'M4 2.6h4.9l3.1 3.1v7.7H4Z' }], ['path', { d: 'M8.8 2.6v3.2H12' }]],
  tab: [['rect', { x: 2.5, y: 3.5, width: 11, height: 9, rx: 1.8 }], ['path', { d: 'M2.5 6.5h11' }]],
  space: [
    ['path', { d: 'M8 2.8 13.2 5.8 8 8.8 2.8 5.8 8 2.8Z' }],
    ['path', { d: 'M2.8 8.4 8 11.4l5.2-3M2.8 10.8 8 13.8l5.2-3' }],
  ],
  bookmark: [['path', { d: 'M8 2.6l1.65 3.4 3.75.52-2.72 2.62.66 3.7L8 11.08l-3.34 1.76.66-3.7L2.6 6.52l3.75-.52Z' }]],
  history: [['circle', { cx: 8, cy: 8, r: 5.5 }], ['path', { d: 'M8 5v3.2l2.1 1.3' }]],
  theme: [
    ['path', { d: 'M8 2.6a5.4 5.4 0 1 0 0 10.8c.9 0 1.3-.6 1.3-1.2 0-.9-.8-1.2-.8-2 0-.6.5-1 1.1-1h1.6a2.2 2.2 0 0 0 2.2-2.2C13.4 4.6 11 2.6 8 2.6Z' }],
    ['circle', { cx: 5.4, cy: 7.2, r: 0.8 }],
    ['circle', { cx: 8, cy: 5.2, r: 0.8 }],
  ],
  settings: [
    ['circle', { cx: 8, cy: 8, r: 2 }],
    ['path', { d: 'M8 2.4v1.8M8 11.8v1.8M2.4 8h1.8M11.8 8h1.8M4 4l1.3 1.3M10.7 10.7 12 12M4 12l1.3-1.3M10.7 5.3 12 4' }],
  ],
  agents: [['rect', { x: 3, y: 4.6, width: 10, height: 8, rx: 2 }], ['path', { d: 'M8 2.4v2.2M6 8.2v.8M10 8.2v.8' }]],
  downloads: [['path', { d: 'M8 2.8v7.4M5 7.4l3 3 3-3M3 11.6v.8a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-.8' }]],
  extensions: [['path', { d: 'M3 5.4h2.4a1.4 1.4 0 1 1 2.8 0H10.6v2.4a1.4 1.4 0 1 1 0 2.8V13H3Z' }]],
};

const ENGINES = {
  google: 'Google',
  duckduckgo: 'DuckDuckGo',
  kagi: 'Kagi',
  brave: 'Brave',
  perplexity: 'Perplexity',
};

const PAGES = [
  { page: 'theme', title: 'Theme & Artwork', words: 'colors dots art appearance customize start page background image photo wallpaper' },
  { page: 'settings', title: 'Settings', words: 'preferences options search engine' },
  { page: 'agents', title: 'AI Agents', words: 'mcp automation agent' },
  { page: 'history', title: 'History', words: 'browsing recent visited' },
  { page: 'downloads', title: 'Downloads', words: 'files saved' },
  { page: 'extensions', title: 'Extensions', words: 'addons plugins' },
];

const QUERY_DEBOUNCE_MS = 60;
const MAX_ROWS = 14;

const wrap = $('ask-wrap');
const panel = $('suggest');
let found = { query: null, tabs: [], spaces: [], activeSpaceId: '', bookmarks: [], history: [], engine: 'google' };
let items = [];
let selected = 0;
let querySeq = 0;
let queryTimer = 0;

function icon(name) {
  const node = document.createElementNS(SVG_NS, 'svg');
  node.setAttribute('viewBox', '0 0 16 16');
  node.setAttribute('aria-hidden', 'true');
  for (const [tag, attrs] of ICON[name] || ICON.search) {
    const child = document.createElementNS(SVG_NS, tag);
    for (const [k, v] of Object.entries(attrs)) child.setAttribute(k, String(v));
    node.append(child);
  }
  return node;
}

function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

const isFileInput = (s) => /^(\/|~\/|file:\/\/)/i.test(s);
const isUrlInput = (s) => {
  if (/\s/.test(s)) return false;
  if (/^(https?|ass|chrome|about):/i.test(s)) return true;
  if (/^localhost(:\d+)?([/?#]|$)/i.test(s)) return true;
  if (/^\d{1,3}(\.\d{1,3}){3}(:\d+)?([/?#]|$)/.test(s)) return true;
  return /^([a-z0-9-]+\.)+[a-z]{2,}(:\d+)?([/?#].*)?$/i.test(s);
};

// A substring match, ranked by where it starts: the start of the text, then
// the start of a word, then anywhere. Null when the text does not contain it.
const BOUNDARY = /[\s\-_./:?=&#]/;
function match(needle, text) {
  const t = String(text || '').toLowerCase();
  const at = t.indexOf(needle);
  if (!needle || at < 0) return null;
  const edge = at === 0 ? 60 : BOUNDARY.test(t[at - 1]) ? 30 : 0;
  return { score: 100 + edge - Math.min(at, 30), hits: [at, at + needle.length] };
}

const cleanHost = (entry) =>
  String(entry.host || '').replace(/^www\./i, '') ||
  String(entry.url || '').replace(/^[a-z]+:\/\//i, '').replace(/\/$/, '');

// One spelling per page, so a bookmark of an open tab is not listed twice.
function urlKey(u) {
  try {
    const url = new URL(u);
    url.hash = '';
    return url.href.replace(/\/$/, '');
  } catch {
    return String(u).replace(/#.*$/, '').replace(/\/$/, '');
  }
}

const ranked = (list, limit) =>
  list
    .filter((x) => x.m)
    .sort((a, b) => b.m.score - a.m.score)
    .slice(0, limit);

function primaryItem(raw) {
  if (isFileInput(raw) || isUrlInput(raw)) {
    return {
      key: 'primary',
      group: '',
      icon: isFileInput(raw) ? 'file' : 'url',
      verb: 'Open',
      title: raw,
      hint: 'Open',
      run: (newTab) => go(raw, newTab),
    };
  }
  return {
    key: 'primary',
    group: '',
    icon: 'search',
    verb: 'Search ' + (ENGINES[found.engine] || ENGINES.google) + ' for',
    title: '“' + raw + '”',
    hint: 'Search',
    run: (newTab) => go(raw, newTab),
  };
}

function buildItems(raw) {
  const needle = raw.toLowerCase();
  const out = [primaryItem(raw)];
  const spaceName = (id) => (found.spaces.find((s) => s.id === id) || {}).name || '';

  const tabs = ranked(
    found.tabs.map((tab) => {
      const title = tab.title || cleanHost(tab) || 'Untitled';
      const mt = match(needle, title);
      const mu = match(needle, tab.url);
      const m = mt || (mu && { score: mu.score * 0.9, hits: null });
      return { tab, title, m };
    }),
    4,
  );
  const seen = new Set();
  for (const { tab, title, m } of tabs) {
    seen.add(urlKey(tab.url));
    const elsewhere = tab.spaceId && tab.spaceId !== found.activeSpaceId ? spaceName(tab.spaceId) : '';
    out.push({
      key: 'tab:' + tab.index,
      group: 'Open Tabs',
      icon: 'tab',
      title,
      hits: m.hits,
      sub: elsewhere ? cleanHost(tab) + ' · ' + elsewhere : cleanHost(tab),
      hint: 'Switch to tab',
      run: () => {
        if (tab.spaceId && tab.spaceId !== found.activeSpaceId) {
          send('ass.start.selectSpace', { id: tab.spaceId });
        }
        send('ass.start.activateTab', { index: tab.index });
      },
    });
  }

  if (found.spaces.length > 1) {
    for (const { space, m } of ranked(found.spaces.map((space) => ({ space, m: match(needle, space.name) })), 3)) {
      const current = space.id === found.activeSpaceId;
      out.push({
        key: 'space:' + space.id,
        group: 'Spaces',
        icon: 'space',
        title: space.name || 'Space',
        hits: m.hits,
        hint: current ? 'Current Space' : 'Switch Space',
        run: () => send('ass.start.selectSpace', { id: space.id }),
      });
    }
  }

  // The browser's answer is for found.query; for any other text, only rows
  // that still match are kept.
  const fresh = found.query === needle;
  for (const [list, group, kind] of [
    [found.bookmarks, 'Bookmarks', 'bookmark'],
    [found.history, 'History', 'history'],
  ]) {
    let n = 0;
    for (const entry of list) {
      if (n >= 4) break;
      const k = urlKey(entry.url);
      if (seen.has(k)) continue;
      const title = entry.title || cleanHost(entry) || entry.url;
      const m = match(needle, title);
      if (!fresh && !m && !match(needle, entry.url)) continue;
      seen.add(k);
      n++;
      out.push({
        key: kind + ':' + k,
        group,
        icon: kind,
        title,
        hits: m ? m.hits : null,
        sub: cleanHost(entry),
        hint: 'Open',
        run: (newTab) => go(entry.url, newTab),
      });
    }
  }

  const pages = PAGES.map((p) => {
    const mt = match(needle, p.title);
    const mw = match(needle, p.words);
    return { p, m: mt || (mw && { score: mw.score * 0.8, hits: null }) };
  });
  for (const { p, m } of ranked(pages, 4)) {
    out.push({
      key: 'page:' + p.page,
      group: 'Quick Actions',
      icon: p.page,
      title: p.title,
      hits: m.hits,
      hint: 'Open',
      run: () => send('ass.start.openPage', { page: p.page }),
    });
  }
  return out.slice(0, MAX_ROWS);
}

function titleNode(item) {
  const node = el('span', 'row-title');
  if (item.verb) node.append(el('span', 'row-verb', item.verb + ' '));
  const text = item.title;
  if (!item.hits) {
    node.append(document.createTextNode(text));
    return node;
  }
  const [a, b] = item.hits;
  node.append(
    document.createTextNode(text.slice(0, a)),
    el('mark', '', text.slice(a, b)),
    document.createTextNode(text.slice(b)),
  );
  return node;
}

function rowFor(item, i) {
  const row = el('div', 'row');
  row.id = 'suggest-' + i;
  row.setAttribute('role', 'option');
  row.setAttribute('aria-selected', 'false');
  row.dataset.index = String(i);
  const ico = el('span', 'row-ico');
  ico.append(icon(item.icon));
  const text = el('span', 'row-text');
  text.append(titleNode(item));
  if (item.sub) text.append(el('span', 'row-sub', item.sub));
  row.append(ico, text, el('span', 'row-hint', item.hint));
  return row;
}

const isOpen = () => !panel.hidden;

// The list never runs past the bottom of the window; past that it scrolls.
function fitPanel() {
  const room = innerHeight - wrap.getBoundingClientRect().bottom - 24;
  panel.style.setProperty('--room', Math.max(72, Math.min(440, room)) + 'px');
}

function closePanel() {
  clearTimeout(queryTimer);
  querySeq++;
  if (!isOpen()) return;
  panel.hidden = true;
  panel.replaceChildren();
  items = [];
  q.setAttribute('aria-expanded', 'false');
  q.removeAttribute('aria-activedescendant');
}

function render() {
  const raw = q.value.trim();
  if (!raw) {
    closePanel();
    return;
  }
  const prevKey = items[selected] && items[selected].key;
  items = buildItems(raw);
  const groups = [];
  let current = null;
  items.forEach((item, i) => {
    if (!current || current.name !== item.group) {
      current = { name: item.group, node: el('div', 'group') };
      current.node.setAttribute('role', 'group');
      if (item.group) {
        const label = el('div', 'group-label', item.group);
        label.id = 'suggest-group-' + groups.length;
        label.setAttribute('aria-hidden', 'true');
        current.node.setAttribute('aria-labelledby', label.id);
        current.node.append(label);
      }
      groups.push(current);
    }
    current.node.append(rowFor(item, i));
  });
  panel.replaceChildren(...groups.map((g) => g.node));
  if (!isOpen()) {
    fitPanel();
    panel.hidden = false;
    q.setAttribute('aria-expanded', 'true');
  }
  const keep = prevKey ? items.findIndex((it) => it.key === prevKey) : -1;
  select(keep >= 0 ? keep : 0, false);
}

function select(i, scroll) {
  if (!items.length) return;
  selected = (i + items.length) % items.length;
  for (const row of panel.querySelectorAll('.row[aria-selected="true"]')) {
    row.setAttribute('aria-selected', 'false');
  }
  const row = $('suggest-' + selected);
  if (!row) return;
  row.setAttribute('aria-selected', 'true');
  q.setAttribute('aria-activedescendant', row.id);
  if (scroll) row.scrollIntoView({ block: 'nearest' });
}

const asList = (v) => (Array.isArray(v) ? v : []);
const entries = (v) =>
  asList(v)
    .filter((e) => e && typeof e.url === 'string' && e.url)
    .map((e) => ({
      title: typeof e.title === 'string' ? e.title : '',
      url: e.url,
      host: typeof e.host === 'string' ? e.host : '',
    }));

// Only the answer to the latest request is kept; an older one is dropped,
// since a tab's index may have changed since it was asked.
function query(immediate) {
  clearTimeout(queryTimer);
  if (!live) return;
  const ask = () => {
    const seq = ++querySeq;
    const sent = q.value.trim();
    if (!sent) return;
    assTheme.sendWithPromise('ass.start.query', { query: sent }).then((res) => {
      if (seq !== querySeq || !res || typeof res !== 'object') return;
      found = {
        query: sent.toLowerCase(),
        tabs: asList(res.tabs).filter((t) => t && Number.isInteger(t.index) && typeof t.url === 'string'),
        spaces: asList(res.spaces).filter((s) => s && typeof s.id === 'string'),
        activeSpaceId: typeof res.activeSpaceId === 'string' ? res.activeSpaceId : '',
        bookmarks: entries(res.bookmarks),
        history: entries(res.history),
        engine: ENGINES[res.searchEngine] ? res.searchEngine : 'google',
      };
      render();
    }, () => {});
  };
  if (immediate) ask();
  else queryTimer = setTimeout(ask, QUERY_DEBOUNCE_MS);
}

// Runs a row. A row that leaves the page for another tab, Space or a modal
// leaves the field empty behind it.
function execute(item, newTab) {
  if (!item) return;
  const stays = !item.key.startsWith('primary') && !item.key.startsWith('bookmark:') && !item.key.startsWith('history:');
  item.run(newTab);
  closePanel();
  if (stays) {
    q.value = '';
    q.blur();
  }
}

q.addEventListener('input', () => {
  render();
  panel.scrollTop = 0;
  query(false);
});
const askForm = $('ask');
const syncAskBeam = (active) => {
  if (askForm) askForm.dataset.beamActive = active ? 'true' : 'false';
};
if (askForm) {
  askForm.addEventListener('pointerdown', (e) => {
    if (e.target !== $('cmdk') && !e.target.closest?.('#cmdk')) syncAskBeam(true);
  });
}
q.addEventListener('focus', () => {
  syncAskBeam(true);
  if (!q.value.trim()) return;
  render();
  query(true);
});
// A click outside the field, or the window losing focus, closes the list.
q.addEventListener('blur', () => {
  syncAskBeam(false);
  closePanel();
});
addEventListener('resize', () => {
  if (isOpen()) fitPanel();
});
addEventListener(
  'scroll',
  () => {
    if (isOpen()) fitPanel();
  },
  { passive: true },
);

q.addEventListener('keydown', (e) => {
  if (e.isComposing) return;
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault();
    if (!isOpen()) {
      render();
      query(true);
      return;
    }
    select(selected + (e.key === 'ArrowDown' ? 1 : -1), true);
  } else if (e.key === 'Enter') {
    const raw = q.value.trim();
    if (!raw) return;
    e.preventDefault();
    execute(isOpen() ? items[selected] : primaryItem(raw), e.metaKey);
  } else if (e.key === 'Escape') {
    // First the list closes, then the text clears, then the field lets go.
    e.preventDefault();
    if (isOpen()) closePanel();
    else if (q.value) q.value = '';
    else q.blur();
  }
});

// The field keeps the keyboard while the pointer picks a row.
panel.addEventListener('mousedown', (e) => e.preventDefault());
panel.addEventListener('mousemove', (e) => {
  const row = e.target instanceof Element ? e.target.closest('.row') : null;
  if (row && Number(row.dataset.index) !== selected) select(Number(row.dataset.index), false);
});
panel.addEventListener('click', (e) => {
  const row = e.target instanceof Element ? e.target.closest('.row') : null;
  if (row) execute(items[Number(row.dataset.index)], e.metaKey);
});

// Theme, Settings, AI Agents and Customize open as the browser's own floating
// windows. The links' addresses stay for a standalone preview.
for (const link of document.querySelectorAll('[data-page]')) {
  link.addEventListener('click', (e) => {
    if (!live) return;
    e.preventDefault();
    const payload = { page: link.dataset.page };
    if (link.dataset.query) payload.query = link.dataset.query;
    send('ass.start.openPage', payload);
  });
}

document.addEventListener('keydown', (e) => {
  if (e.isComposing || e.defaultPrevented) return;
  if (e.metaKey && !e.ctrlKey && !e.altKey && e.key.toLowerCase() === 'k') {
    e.preventDefault();
    openCommandBar();
    return;
  }
  if (e.target === q || e.metaKey || e.ctrlKey || e.altKey) return;
  if (e.key === '/') {
    e.preventDefault();
    q.focus();
    return;
  }
  const printable = e.key.length === 1 && e.key !== ' ';
  if (!printable) return;
  if (e.target instanceof Element && e.target.closest('a, button, input, textarea, select')) return;
  // Focus before the key's default action, so the character lands in the field.
  q.focus();
});

// ---- Start --------------------------------------------------------------------
assTheme.addWebUIListener('ass-theme-changed', applyTheme);
assTheme.addWebUIListener('ass-theme-blend', (blend) => {
  if (!blend || blend.clear) {
    finishLiveBlend();
    return;
  }
  if (typeof blend.ink !== 'string' || typeof blend.ground !== 'string') return;
  blendActive = true;
  clearTimeout(blendTimer);
  blendTimer = setTimeout(finishLiveBlend, 2500);
  assTheme.applyLiveBlend(blend);
  const nextArtInk = typeof blend.artInk === 'string' && blend.artInk ? blend.artInk : blend.ink;
  if (nextArtInk !== artInk) {
    artInk = nextArtInk;
    if (typeof stopArt.setInk === 'function') {
      stopArt.setInk(nextArtInk);
    }
  }
});
// Art, motion, clock and shortcuts changed on the Theme page apply at once.
assTheme.addWebUIListener('ass-start-prefs-changed', applyPrefs);

const loadPrefs = () =>
  live
    ? assTheme.sendWithPromise('ass.getStartPrefs').then(applyPrefs, () => {})
    : Promise.resolve(applyPrefs(previewPrefs()));
const loadTheme = () => assTheme.sendWithPromise('ass.getTheme').then(applyTheme, () => {});

// The page shows once both have answered, or after 80 ms at most.
Promise.race([
  Promise.all([loadTheme(), loadPrefs()]),
  new Promise((resolve) => setTimeout(resolve, 80)),
]).then(() => {
  if (!prefs) applyPrefs(DEFAULT_PREFS);
  body.setAttribute('data-ready', '');
});

// The search engine's name for the first row, before anything is typed.
if (live) {
  assTheme.sendWithPromise('ass.start.query', { query: '' }).then((res) => {
    if (res && ENGINES[res.searchEngine]) found.engine = res.searchEngine;
  }, () => {});
}

// Preferences changed on the Theme page reach this tab when it comes back.
document.addEventListener('visibilitychange', () => {
  if (document.hidden) {
    clearInterval(clockTimer);
    clockTimer = 0;
    return;
  }
  if (!prefs) return;
  syncClockTimer();
  if (live) assTheme.sendWithPromise('ass.getStartPrefs').then(applyPrefs, () => {});
});
addEventListener('pagehide', () => {
  clearInterval(clockTimer);
  clockTimer = 0;
});
addEventListener('pageshow', (e) => {
  if (e.persisted && !document.hidden && prefs) syncClockTimer();
});
