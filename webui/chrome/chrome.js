// ass browser chrome (`chrome://ass-chrome/`).
//
// Renders the three host geometries of `AssSidebarView` (sidebar, collapsed,
// top) from the live C++ state pushed on `ass-chrome-state`. Every node is
// built with createElement / createElementNS and textContent: the page runs
// under `trusted-types 'none'`.
//
// Opened without `chrome.send` (loopback preview), it renders a local sample
// state instead, selected with ?mode=sidebar|collapsed|top, ?tone=dark|light,
// ?private=1, ?fullscreen=1, ?insecure=1, ?approval=1, ?download=1,
// ?side=right, ?ext=1 and ?open=menu. With the bridge present it never shows
// sample data.
//
// Space create / edit, site controls and tab memory open in the native
// floating popover (`chrome://ass-popover/`, webui/popover/) through
// `ass.chrome.openPopover`; this page only anchors them.

import {
  mountThinkingOrb,
  updateThinkingOrb,
  unmountThinkingOrb,
  orbStateFromAction,
} from '../thinking-orb.js';

const SVG_NS = 'http://www.w3.org/2000/svg';
const MAX_SPACES = 12;
const APPROVAL_DEAD_MS = 500;
const TOAST_MS = 1600;

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];

// --------------------------------------------------------------------------
// Icons. Each entry is a list of [tag, attributes] drawn on a 16 px grid.
// --------------------------------------------------------------------------
// The 36 Space icons backed by vendored MIT Kubai Line icons. Identical map in
// webui/popover/popover.js, webui/cmdk/cmdk.js, and webui/library/library.js.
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
// Spaces saved before the 36-icon set used `spark`.
const SPACE_ICON_ALIASES = { spark: 'sparkle' };

const ICON = {
  close: 'x',
  minus: 'minus',
  plus: 'plus',
  pin: 'pin',
  unpin: 'x',
  sound: 'volume-2',
  muted: 'volume-x',
  reload: 'rotate-cw',
  swap: 'arrow-left-right',
  unsplit: 'columns-2',
  more: 'more-horizontal',
  orbital: 'orbit',
  check: 'check',
};

function svg(name, className, opts) {
  return window.assIcons.create(name || 'circle', { className, ...(opts || {}) });
}

function spaceIcon(id, className) {
  const key = SPACE_ICON_ALIASES[id] || id;
  const found = SPACE_ICON_LIST.find((i) => i[0] === key) || SPACE_ICON_LIST[0];
  return svg(found[2], className);
}

function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function button(className, label, title) {
  const b = el('button', className);
  b.type = 'button';
  if (label) b.setAttribute('aria-label', label);
  if (title) b.title = title;
  return b;
}

// --------------------------------------------------------------------------
// Turned ass mark: crisp inline SVG using `currentColor` so it tracks `--ink`
// synchronously at 120 Hz even mid-swipe. Same construction as `dot-art.js`
// (bowl p=2.5 over two lobes p=2.4, width = 1.18 x height, 19% bottom cleft).
// --------------------------------------------------------------------------
const ASS_MARK_PATH =
  'M21.00,11.69L20.96,10.11L20.85,8.94L20.65,7.91L20.39,6.98L20.04,6.12L19.63,5.34L19.14,4.63' +
  'L18.58,3.99L17.95,3.42L17.25,2.92L16.48,2.50L15.64,2.15L14.72,1.88L13.71,1.68L12.56,1.56' +
  'L11.00,1.53L9.44,1.56L8.29,1.68L7.28,1.88L6.36,2.15L5.52,2.50L4.75,2.92L4.05,3.42' +
  'L3.42,3.99L2.86,4.63L2.37,5.34L1.96,6.12L1.61,6.98L1.35,7.91L1.15,8.94L1.04,10.11' +
  'L1.00,11.69L1.02,12.55L1.06,13.21L1.14,13.81L1.24,14.36L1.38,14.88L1.54,15.36L1.73,15.81' +
  'L1.95,16.23L2.20,16.62L2.47,16.97L2.77,17.28L3.10,17.56L3.45,17.80L3.83,18.01L4.23,18.18' +
  'L4.66,18.31L5.13,18.41L5.65,18.46L6.36,18.47L6.97,18.45L7.48,18.39L7.94,18.29L8.36,18.14' +
  'L8.76,17.97L9.13,17.75L9.48,17.50L9.80,17.21L10.09,16.89L10.36,16.53L10.60,16.14L10.81,15.71' +
  'L11.00,15.25L11.19,15.71L11.40,16.14L11.64,16.53L11.91,16.89L12.20,17.21L12.52,17.50' +
  'L12.87,17.75L13.24,17.97L13.64,18.14L14.06,18.29L14.52,18.39L15.03,18.45L15.64,18.47' +
  'L16.35,18.46L16.87,18.41L17.34,18.31L17.77,18.18L18.17,18.01L18.55,17.80L18.90,17.56' +
  'L19.23,17.28L19.53,16.97L19.80,16.62L20.05,16.23L20.27,15.81L20.46,15.36L20.62,14.88' +
  'L20.76,14.36L20.86,13.81L20.94,13.21L20.98,12.55Z';

function makeMark() {
  const s = document.createElementNS(SVG_NS, 'svg');
  s.setAttribute('class', 'ass-mark');
  s.setAttribute('viewBox', '0 0 22 20');
  s.setAttribute('aria-hidden', 'true');
  const p = document.createElementNS(SVG_NS, 'path');
  p.setAttribute('d', ASS_MARK_PATH);
  s.append(p);
  return s;
}

// --------------------------------------------------------------------------
// Bridge
// --------------------------------------------------------------------------
const hasBridge = typeof chrome !== 'undefined' && typeof chrome.send === 'function';

function send(method, payload) {
  if (hasBridge) {
    chrome.send(method, payload === undefined ? [] : [payload]);
  } else {
    preview.handle(method, payload);
  }
}

// --------------------------------------------------------------------------
// State
// --------------------------------------------------------------------------
const EMPTY_STATE = {
  chromeMode: 'sidebar',
  isPrivate: false,
  isFullscreen: false,
  spaceGlass: false,
  ramInspector: true,
  totalRamMb: 0,
  recentDownload: null,
  canGoBack: false,
  canGoForward: false,
  isLoading: false,
  isInsecure: false,
  addressDisplay: '',
  addressEdit: '',
  activeAssHost: '',
  spaces: [{ id: 'personal', name: 'Personal', icon: 'circle', profileLabel: 'Personal', themeId: 'inherit' }],
  activeSpaceId: 'personal',
  shieldLevel: 'standard',
  tabs: [],
  pendingApproval: null,
  activeAgentTab: null,
  restorePrompt: null,
  sidebarSide: 'left',
  swipeSensitivity: 0.72,
  pinnedExtensions: [],
};

const PRIVATE_ID = 'private';
// The one pane a private window draws in place of the Space carousel.
const PRIVATE_PANE = { id: PRIVATE_ID, name: 'Private', icon: 'circle' };

let state = EMPTY_STATE;
let lastJson = '';
let pendingState = null;

function normalize(raw) {
  const s = { ...EMPTY_STATE, ...(raw && typeof raw === 'object' ? raw : {}) };
  if (!['sidebar', 'collapsed', 'top'].includes(s.chromeMode)) s.chromeMode = 'sidebar';
  s.spaces = (Array.isArray(s.spaces) ? s.spaces : [])
    .filter((x) => x && typeof x.id === 'string' && x.id)
    .map((x) => ({
      ...x,
      name: typeof x.name === 'string' && x.name ? x.name : x.id,
      pinnedExtensions: Array.isArray(x.pinnedExtensions)
        ? x.pinnedExtensions
            .filter((e) => e && typeof e.id === 'string' && e.id)
            .map((e) => ({ ...e, name: typeof e.name === 'string' && e.name ? e.name : e.id }))
        : null,
    }));
  s.isPrivate = s.isPrivate === true;
  if (s.isPrivate) {
    // A private window has no Spaces: one ephemeral list, never `Personal`.
    s.spaces = [];
    s.activeSpaceId = PRIVATE_ID;
  } else {
    if (!s.spaces.length) s.spaces = EMPTY_STATE.spaces;
    if (!s.spaces.some((x) => x.id === s.activeSpaceId)) s.activeSpaceId = s.spaces[0].id;
  }
  s.tabs = Array.isArray(s.tabs) ? s.tabs.filter((t) => t && Number.isInteger(t.index)) : [];
  s.pinTree = Array.isArray(s.pinTree) ? s.pinTree : [];
  s.archivedTabs = Array.isArray(s.archivedTabs) ? s.archivedTabs : [];
  s.mruTabs = Array.isArray(s.mruTabs) ? s.mruTabs : [];
  if (!['standard', 'strict', 'off'].includes(s.shieldLevel)) s.shieldLevel = 'standard';
  s.ramInspector = s.ramInspector !== false;
  s.spaceGlass = s.spaceGlass === true;
  s.totalRamMb = Number.isFinite(s.totalRamMb) && s.totalRamMb > 0 ? Math.round(s.totalRamMb) : 0;
  const dl = s.recentDownload;
  s.recentDownload = dl && typeof dl === 'object' && Number.isInteger(dl.id) && dl.id >= 0 ? dl : null;
  const rp = s.restorePrompt;
  s.restorePrompt = rp && typeof rp === 'object' && Number.isInteger(rp.tabCount) && rp.tabCount > 0
    ? { tabCount: rp.tabCount, spaceCount: Number.isInteger(rp.spaceCount) ? Math.max(1, rp.spaceCount) : 1 }
    : null;
  s.sidebarSide = s.sidebarSide === 'right' ? 'right' : 'left';
  s.swipeSensitivity = typeof s.swipeSensitivity === 'number' && Number.isFinite(s.swipeSensitivity)
    ? Math.max(0.45, Math.min(1.5, s.swipeSensitivity))
    : 0.72;
  // C++ sends [] today; an item is assumed to carry { id, name, icon }.
  s.pinnedExtensions = (Array.isArray(s.pinnedExtensions) ? s.pinnedExtensions : [])
    .filter((x) => x && typeof x.id === 'string' && x.id)
    .map((x) => ({ ...x, name: typeof x.name === 'string' && x.name ? x.name : x.id }));
  return s;
}

// A Space chosen here is shown at once; a push sent before C++ took the
// choice would still carry the old one and snap the track back. For a short
// while such a push keeps the chosen Space; then the last push wins.
const PENDING_SPACE_MS = 700;
let pendingSpace = null;
let lastPushed = null;

function holdPendingSpace(next) {
  if (!pendingSpace) return next;
  if (next.activeSpaceId === pendingSpace.id || !next.spaces.some((x) => x.id === pendingSpace.id)) {
    clearTimeout(pendingSpace.timer);
    pendingSpace = null;
    return next;
  }
  return { ...next, activeSpaceId: pendingSpace.id };
}

function isRenderDeferred() {
  return Boolean(drag || isSpaceReordering() || isExtReordering() || nativeSwipe.active || spaceSpring.raf);
}

function flushPendingState() {
  if (!pendingState || isRenderDeferred()) return;
  const next = holdPendingSpace(pendingState);
  pendingState = null;
  render(next);
}

function receiveState(raw) {
  const json = JSON.stringify(raw);
  if (json === lastJson) return;
  lastJson = json;
  lastPushed = normalize(raw);
  const next = holdPendingSpace(lastPushed);
  if (isRenderDeferred()) {
    pendingState = next;
    return;
  }
  render(next);
}

const tabsOfSpace = (s, id) => s.tabs.filter((t) => !t.pinned && t.spaceId === id);
// The shared empty Start canvas is a C++ placeholder, not a tab a person
// opened: the sidebar list, the empty state and the RAM pill leave it out.
const realTabs = (s) => s.tabs.filter((t) => !t.isBlankStart && !t.dormant);
const realTabsOfSpace = (s, id) => tabsOfSpace(s, id).filter((t) => !t.isBlankStart);
const pinnedTabsOfSpace = (s, id) =>
  s.isPrivate
    ? s.tabs.filter((t) => t.pinned)
    : s.tabs.filter((t) => t.pinned && (t.spaceId || 'personal') === id);
const pinnedTabs = (s) => pinnedTabsOfSpace(s, s.activeSpaceId);
const spaceById = (id) => state.spaces.find((x) => x.id === id);
// What the carousel draws: the Spaces, or the single private list.
const paneSpaces = (s) => (s.isPrivate ? [PRIVATE_PANE] : s.spaces);

// --------------------------------------------------------------------------
// Render
// --------------------------------------------------------------------------
function observeResizeRaf(target, fn) {
  let raf = 0;
  new ResizeObserver(() => {
    if (raf) return;
    raf = requestAnimationFrame(() => {
      raf = 0;
      fn();
    });
  }).observe(target);
}

const body = document.body;
const carousel = $('.spaces-carousel');
const track = $('.spaces-track');
const spaceStrip = $('.space-strip-icons');
let spaceDots = $('.space-dots');
let topTabs = $('.top-tabs');
let topPinned = $('.top-pinned');
const mediaDock = $('.media-dock');
const whisperBar = $('.whisper-bar');
const approvalCard = $('.approval-card');
const downloadChip = $('.download-chip');
const ramPill = $('[data-ram-pill]');
const restoreToastEl = $('.chrome-restore-toast');
const restoreMsgEl = $('[data-restore-msg]');
const restoreBtnEl = $('[data-restore-previous]');
const restoreDismissEl = $('[data-restore-dismiss]');
const toastEl = $('.chrome-toast');

// The compact sidebar's floating hover card loads this page with ?overlay=1.
if (new URLSearchParams(location.search).get('overlay') === '1') body.dataset.compactOverlay = 'true';

// Endless animations (spinning glyphs, the equalizer, loading pulses) pause
// while the page is not shown, so an idle window costs no frames.
function syncDocHidden() {
  document.documentElement.dataset.docHidden = String(document.hidden);
}
document.addEventListener('visibilitychange', syncDocHidden);
syncDocHidden();

let spaceCtrls = [];
let wireStaticControls = null;
let didInitialEnter = false;
let enterCleanupTimer = 0;

function clearChromeEntrance() {
  if (enterCleanupTimer) {
    clearTimeout(enterCleanupTimer);
    enterCleanupTimer = 0;
  }
  body.classList.remove('is-entering');
}

function startChromeEntrance() {
  if (didInitialEnter) return;
  didInitialEnter = true;
  body.dataset.hydrated = 'true';
  if (body.dataset.compactOverlay === 'true' || reducedMotion.matches) return;
  const curPane = $('.space-pane.is-current');
  if (curPane) {
    const entries = $$('.tab-list > .tab-row, .tab-list > .split-pair', curPane);
    for (let i = 0; i < entries.length && i < 6; i += 1) {
      entries[i].style.setProperty('--enter-i', String(i));
    }
  }
  const topTabNodes = $$('.top-tabs > .top-tab');
  for (let i = 0; i < topTabNodes.length && i < 6; i += 1) {
    topTabNodes[i].style.setProperty('--enter-i', String(i));
  }
  body.classList.add('is-entering');
  clearTimeout(enterCleanupTimer);
  enterCleanupTimer = setTimeout(clearChromeEntrance, 380);
}

function ensureModeDom(mode) {
  if (mode === 'collapsed' && !$('.hbar')) {
    const tmpl = $('#tmpl-hbar');
    if (tmpl) {
      body.insertBefore(tmpl.content.cloneNode(true), tabMenu);
      const hbarEl = $('.hbar');
      if (hbarEl && wireStaticControls) wireStaticControls(hbarEl);
    }
  } else if (mode === 'top' && !$('.top-chrome')) {
    const tmpl = $('#tmpl-top-chrome');
    if (tmpl) {
      body.insertBefore(tmpl.content.cloneNode(true), tabMenu);
      topExtItems = $('.top-ext-items');
      topPinned = $('.top-pinned');
      topTabs = $('.top-tabs');
      spaceDots = $('.space-dots');
      const topEl = $('.top-chrome');
      if (topEl && wireStaticControls) wireStaticControls(topEl);
      if (topExtItems) wireExtDrag(topExtItems, 'top-ext-btn');
      if (topTabs) {
        topTabs.addEventListener('scroll', updateTopTabsOverflow, { passive: true });
        observeResizeRaf(topTabs, updateTopTabsOverflow);
        wireTabDrag(topTabs, 'x');
      }
      if (spaceDots) {
        spaceCtrls.push(attachSpaceStrip({ strip: spaceDots, indicatorClass: 'space-dots-indicator', btnClass: 'space-dot-btn' }));
      }
    }
  }
}

function render(next) {
  const prev = state;
  state = next;

  ensureModeDom(state.chromeMode);
  const modeChanged = prev !== EMPTY_STATE && prev.chromeMode !== state.chromeMode;
  if (modeChanged) clearChromeEntrance();
  body.dataset.mode = state.chromeMode;
  body.dataset.compactHover = String(Boolean(state.isCompactHover));
  body.dataset.private = String(Boolean(state.isPrivate));
  body.dataset.fullscreen = state.isFullscreen ? 'true' : 'false';
  body.dataset.agent = state.tabs.some((t) => t.isAgent) ? 'working' : 'idle';
  document.documentElement.dataset.sidebarSide = state.sidebarSide;
  if (state.spaceGlass) document.documentElement.dataset.spaceGlass = '1';
  else delete document.documentElement.dataset.spaceGlass;
  if (!hasBridge && modeChanged && !reducedMotion.matches && !document.hidden) {
    const surface = state.chromeMode === 'sidebar'
      ? $('.sidebar')
      : (state.chromeMode === 'top' ? $('.top-chrome') : $('.hbar'));
    if (surface && surface.animate) {
      const dx = state.chromeMode === 'sidebar' ? (state.sidebarSide === 'right' ? 10 : -10) : 0;
      const dy = state.chromeMode === 'sidebar' ? 0 : -6;
      surface.animate(
        [
          { opacity: 0.72, transform: `translate3d(${dx}px, ${dy}px, 0) scale(0.992)` },
          { opacity: 1, transform: 'translate3d(0, 0, 0) scale(1)' },
        ],
        { duration: 230, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
      );
    }
  }
  // A tab menu acts on a tab index: any change in the strip's shape voids it.
  if (menu && (state.chromeMode !== 'sidebar' || (menu.shape !== null && stripShape(state) !== menu.shape))) {
    closeMenu(false);
  }

  renderNav();
  renderAddress(prev);
  renderExtensions();
  renderPinned();
  renderCarousel();
  const committedDraft = prev.activeSpaceId === '__draft__'
    && !state.spaces.some((s) => s.id === '__draft__')
    && spaceIndex(state.activeSpaceId) === paneSpaces(prev).findIndex((s) => s.id === '__draft__');
  const slideSpace = prev !== EMPTY_STATE && prev.chromeMode === state.chromeMode
    && prev.isPrivate === state.isPrivate && prev.activeSpaceId !== state.activeSpaceId
    && !committedDraft;
  renderSpaceSwitchers(slideSpace);
  renderTopStrip();
  renderMedia();
  renderWhisperBar();
  renderApproval();
  renderDownload();
  renderRam();
  renderRestorePrompt();
  guardApprovalPosition();
  if (!didInitialEnter && prev === EMPTY_STATE) {
    startChromeEntrance();
  }

  const spaceLimitReached = state.spaces.length >= MAX_SPACES;
  for (const addBtn of $$('[data-space-new]')) {
    addBtn.disabled = spaceLimitReached;
    addBtn.title = spaceLimitReached ? 'Up to 12 Spaces' : 'New Space';
  }

  for (const b of $$('[data-open-page]')) {
    if (b.dataset.openPage === state.activeAssHost) b.setAttribute('aria-current', 'page');
    else b.removeAttribute('aria-current');
  }

  // Slide only when the Space changed within an active sidebar surface.
  // In collapsed (compact-hover) / top-bar mode the sidebar carousel is hidden,
  // and Space swipes + live color blends are driven by the overlay (?overlay=1).
  // Running a hidden carousel spring in .hbar would fight previewChromeBlend IPC
  // and block `ass-theme-blend` listeners.
  const slide = prev !== EMPTY_STATE && state.chromeMode === 'sidebar'
    && prev.chromeMode === state.chromeMode
    && prev.isPrivate === state.isPrivate && prev.activeSpaceId !== state.activeSpaceId;
  carousel.classList.toggle('is-single', paneSpaces(state).length <= 1);
  if (wheelSwipe.phase !== 'swiping' && !nativeSwipe.active && (!spaceSpring.raf || slide)) {
    alignCarousel(slide);
  }
}

// ---- Pinned extensions row (per-Space in sidebar, hidden when 0 pinned) ---
let topExtItems = $('.top-ext-items');
let extReorder = null;
let suppressExtClickUntil = 0;

function pinnedExtensionsOfSpace(s, space) {
  if (s.isPrivate || !space) return [];
  if (Array.isArray(space.pinnedExtensions)) return space.pinnedExtensions;
  return space.id === s.activeSpaceId ? s.pinnedExtensions : [];
}

function isExtReordering() {
  return Boolean(extReorder && (extReorder.active || extReorder.settling));
}

function updateExtButton(b, ext) {
  b.setAttribute('aria-label', ext.name);
  b.title = ext.name;
  const rawIcon = ext.iconUrl || ext.icon;
  const icon = typeof rawIcon === 'string' && /^(data:image\/|chrome:\/\/extension-icon\/|chrome-extension:\/\/)/i.test(rawIcon)
    ? rawIcon
    : '';
  const cur = b.firstElementChild;
  const letter = (ext.name.match(/[\p{L}\p{N}]/u) || ['·'])[0].toUpperCase();
  if (icon) {
    if (cur && cur.tagName === 'IMG') {
      if (cur.getAttribute('src') !== icon) cur.src = icon;
    } else {
      const img = el('img', 'favicon');
      img.alt = '';
      img.draggable = false;
      img.addEventListener('error', () => {
        if (img.parentNode === b) b.replaceChildren(el('span', 'monogram', letter));
      });
      img.src = icon;
      b.replaceChildren(img);
    }
  } else {
    if (cur && cur.classList.contains('monogram')) cur.textContent = letter;
    else b.replaceChildren(el('span', 'monogram', letter));
  }
}

function renderExtensions() {
  if (state.chromeMode !== 'top' || !topExtItems) return;
  const list = state.isPrivate ? [] : state.pinnedExtensions;
  topExtItems.hidden = list.length === 0;
  if (!isExtReordering() || (extReorder && extReorder.container !== topExtItems)) {
    syncList(topExtItems, list, () => createExtButton('top-ext-btn'), updateExtButton);
  }
}

function createExtButton(cls) {
  const b = button(cls);
  b.addEventListener('click', () => {
    if (isExtReordering() || performance.now() < suppressExtClickUntil) return;
    if (b._d && b._d.id) {
      const r = b.getBoundingClientRect();
      send('ass.chrome.openExtension', {
        id: b._d.id,
        x: Math.round(r.left),
        y: Math.round(r.bottom + 6),
      });
    }
  });
  return b;
}

function flipMoveExtButton(r, targetIdx) {
  const siblings = $$(r.btnSel, r.container).filter((b) => b !== r.btn);
  const firstRects = new Map();
  for (const b of siblings) {
    const rect = b.getBoundingClientRect();
    firstRects.set(b, { left: rect.left, top: rect.top });
  }
  const beforeNode = siblings[targetIdx] || null;
  if (beforeNode) r.container.insertBefore(r.btn, beforeNode);
  else r.container.append(r.btn);
  r.curIdx = targetIdx;

  for (const b of siblings) {
    b.style.transition = 'none';
    b.style.transform = 'none';
  }
  if (reducedMotion.matches || document.hidden) {
    for (const b of siblings) {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
    return;
  }
  const animated = [];
  for (const b of siblings) {
    const first = firstRects.get(b);
    const last = b.getBoundingClientRect();
    const dx = first.left - last.left;
    const dy = first.top - last.top;
    if (Math.abs(dx) > 0.5 || Math.abs(dy) > 0.5) {
      b.style.transform = `translate3d(${dx.toFixed(2)}px, ${dy.toFixed(2)}px, 0)`;
      animated.push(b);
    } else {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
  }
  if (animated.length) {
    void r.container.offsetWidth;
    for (const b of animated) {
      b.style.removeProperty('transition');
      b.style.transform = 'translate3d(0px, 0px, 0)';
    }
  }
}

function updateExtReorderDrag(r) {
  if (!r || !r.active) return;
  const rawLeft = r.origLeft + (r.lastClientX - r.startX);
  const maxLeft = Math.max(0, r.containerWidth - r.btnWidth);
  const visualLeft = Math.max(0, Math.min(maxLeft, rawLeft));
  const dragCenterX = visualLeft + r.btnWidth / 2;
  const dragCenterY = r.btn.offsetTop + r.btn.offsetHeight / 2;

  let targetIdx = r.curIdx;
  let bestDist = Infinity;
  for (let i = 0; i < r.slotBoxes.length; i += 1) {
    const sb = r.slotBoxes[i];
    const dist = Math.hypot(dragCenterX - sb.cx, (dragCenterY - sb.cy) * 1.4);
    if (dist < bestDist) {
      bestDist = dist;
      targetIdx = i;
    }
  }
  if (targetIdx !== r.curIdx) flipMoveExtButton(r, targetIdx);

  const localDx = visualLeft - r.btn.offsetLeft;
  r.btn.style.transform = `translate3d(${localDx.toFixed(2)}px, 0px, 0) scale(1.06)`;
}

function finishExtReorder(commit) {
  const r = extReorder;
  if (!r || r.settling) return;
  if (!r.active) {
    extReorder = null;
    return;
  }
  r.active = false;
  suppressExtClickUntil = performance.now() + 260;
  try {
    if (r.container.hasPointerCapture(r.pointerId)) r.container.releasePointerCapture(r.pointerId);
  } catch {}

  if (!commit && r.curIdx !== r.origIdx) {
    flipMoveExtButton(r, r.origIdx);
  }
  if (commit && r.curIdx !== r.origIdx) {
    const ids = $$(r.btnSel, r.container).map((b) => b._d && b._d.id).filter(Boolean);
    const byId = new Map(state.pinnedExtensions.map((x) => [x.id, x]));
    const reordered = ids.map((id) => byId.get(id)).filter(Boolean);
    if (reordered.length === state.pinnedExtensions.length) {
      const activeSpace = state.spaces.find((s) => s.id === state.activeSpaceId);
      const activeProf = activeSpace ? (activeSpace.profileLabel || 'Personal') : 'Personal';
      state = {
        ...state,
        pinnedExtensions: reordered,
        spaces: state.spaces.map((sp) =>
          (sp.profileLabel || 'Personal') === activeProf ? { ...sp, pinnedExtensions: reordered } : sp
        ),
      };
      lastJson = '';
    }
    send('ass.chrome.reorderPinnedExtensions', { ids });
  }

  const completeSettle = () => {
    if (r.settled) return;
    r.settled = true;
    clearTimeout(r.settleTimer);
    r.btn.removeEventListener('transitionend', onSettleEnd);
    r.container.classList.remove('is-reordering');
    r.btn.classList.remove('is-dragging-ext', 'is-settling-ext');
    r.btn.style.removeProperty('transform');
    r.btn.style.removeProperty('transition');
    for (const b of $$(r.btnSel, r.container)) {
      b.style.removeProperty('transform');
      b.style.removeProperty('transition');
    }
    if (extReorder === r) extReorder = null;
    renderExtensions();
    flushPendingState();
  };
  const onSettleEnd = (e) => {
    if (e.target === r.btn && e.propertyName === 'transform') completeSettle();
  };
  r.completeSettle = completeSettle;

  const hasTransform = Boolean(r.btn.style.transform && r.btn.style.transform !== 'none');
  if (reducedMotion.matches || !hasTransform) {
    completeSettle();
    return;
  }
  r.settling = true;
  void r.btn.offsetWidth;
  r.btn.classList.remove('is-dragging-ext');
  r.btn.classList.add('is-settling-ext');
  r.btn.style.transform = 'translate3d(0px, 0px, 0) scale(1)';
  r.btn.addEventListener('transitionend', onSettleEnd);
  r.settleTimer = setTimeout(completeSettle, 220);
}

function wireExtDrag(container, btnClass) {
  if (!container) return;
  const btnSel = `.${btnClass}`;
  container.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 || dragCandidate || drag || isSpaceReordering() || nativeSwipe.active) return;
    if (extReorder && extReorder.settling && typeof extReorder.completeSettle === 'function') {
      extReorder.completeSettle();
    }
    if (extReorder) return;
    const btn = e.target.closest && e.target.closest(btnSel);
    if (!btn || !container.contains(btn) || !btn._d) return;
    const btns = $$(btnSel, container);
    const origIdx = btns.indexOf(btn);
    if (origIdx < 0 || btns.length < 2) return;
    extReorder = {
      container,
      btnSel,
      btn,
      pointerId: e.pointerId,
      startX: e.clientX,
      startY: e.clientY,
      lastClientX: e.clientX,
      active: false,
      settling: false,
      settled: false,
      settleTimer: 0,
      completeSettle: null,
      btns,
      origIdx,
      curIdx: origIdx,
      origLeft: btn.offsetLeft,
      btnWidth: btn.offsetWidth,
      containerWidth: container.clientWidth,
      slotBoxes: [],
    };
  });
}

if (topExtItems) wireExtDrag(topExtItems, 'top-ext-btn');

document.addEventListener('pointermove', (e) => {
  const r = extReorder;
  if (!r || r.settling || e.pointerId !== r.pointerId) return;
  r.lastClientX = e.clientX;
  if (!r.active) {
    if (Math.hypot(e.clientX - r.startX, e.clientY - r.startY) <= DRAG_THRESHOLD_PX) return;
    r.active = true;
    closeMenu(false);
    resetWheelSwipePreview();
    try {
      r.container.setPointerCapture(r.pointerId);
    } catch {}
    r.slotBoxes = r.btns.map((b) => ({
      left: b.offsetLeft,
      top: b.offsetTop,
      width: b.offsetWidth,
      height: b.offsetHeight,
      cx: b.offsetLeft + b.offsetWidth / 2,
      cy: b.offsetTop + b.offsetHeight / 2,
    }));
    r.origLeft = r.btn.offsetLeft;
    r.btnWidth = r.btn.offsetWidth;
    r.containerWidth = r.container.clientWidth;
    r.container.classList.add('is-reordering');
    r.btn.classList.add('is-dragging-ext');
  }
  updateExtReorderDrag(r);
});

document.addEventListener('pointerup', (e) => {
  if (extReorder && !extReorder.settling && e.pointerId === extReorder.pointerId) {
    finishExtReorder(true);
  }
});

document.addEventListener('pointercancel', (e) => {
  if (extReorder && !extReorder.settling && e.pointerId === extReorder.pointerId) {
    finishExtReorder(false);
  }
});

document.addEventListener('lostpointercapture', (e) => {
  if (extReorder && extReorder.active && e.pointerId === extReorder.pointerId && e.target === extReorder.container) {
    finishExtReorder(false);
  }
}, true);

function renderNav() {
  for (const b of $$('[data-nav="back"]')) b.disabled = !state.canGoBack;
  for (const b of $$('[data-nav="forward"]')) b.disabled = !state.canGoForward;
  for (const b of $$('[data-nav="reload"]')) {
    b.classList.toggle('is-loading', Boolean(state.isLoading));
    b.setAttribute('aria-label', state.isLoading ? 'Stop' : 'Reload');
    b.title = state.isLoading ? 'Stop loading (Esc)' : 'Reload (⌘R)';
  }
}

// Address field: at rest the display form; on focus the full URL, selected.
let editingInput = null;

function renderAddress(prev) {
  const tabChanged = prev.addressEdit !== state.addressEdit;
  for (const addr of $$('[data-addr]')) {
    addr.dataset.insecure = String(Boolean(state.isInsecure));
    addr.dataset.empty = String(!state.addressEdit);
    const mark = $('.ass-mark', addr);
    if (mark) mark.classList.toggle('is-loading', Boolean(state.isLoading));
    const input = $('[data-addr-input]', addr);
    if (input !== editingInput) {
      input.value = state.addressDisplay || '';
    } else if (tabChanged) {
      input.value = state.addressEdit || '';
      input.select();
    }
  }
  for (const b of $$('.top-addr .site-ctl-btn, .hbar .site-ctl-btn')) {
    b.title = state.isInsecure ? 'Not secure · Site settings' : 'Site settings';
  }
}

function focusAddress() {
  const scope = state.chromeMode === 'top' ? '.top-chrome' : state.chromeMode === 'collapsed' ? '.hbar' : '.sidebar';
  const input = $(`${scope} [data-addr-input]`);
  if (!input) return;
  input.focus();
  input.select();
}

function wireAddressControls(root = document) {
  for (const input of $$('[data-addr-input]', root)) {
    input.addEventListener('focus', () => {
      editingInput = input;
      input.value = state.addressEdit || '';
      requestAnimationFrame(() => {
        if (document.activeElement === input) input.select();
      });
    });
    input.addEventListener('blur', () => {
      if (editingInput === input) editingInput = null;
      input.value = state.addressDisplay || '';
    });
    input.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' && !e.isComposing) {
        e.preventDefault();
        const value = input.value.trim();
        if (value) send('ass.chrome.navigate', { input: value });
        input.blur();
      } else if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        if (input.value !== (state.addressEdit || '')) {
          input.value = state.addressEdit || '';
          input.select();
        } else {
          input.blur();
        }
      }
    });
  }
  for (const addr of $$('[data-addr]', root)) {
    const input = $('[data-addr-input]', addr);
    addr.addEventListener('mousedown', (e) => {
      if (opensCommandBar(e, input)) e.preventDefault();
    });
    addr.addEventListener('click', (e) => {
      if (!opensCommandBar(e, input)) return;
      e.preventDefault();
      send('ass.chrome.openCommandBar', { mode: 'navigate', prefillUrl: true });
    });
  }
}

// A click on the pill opens the floating command bar, as Cmd+L does. The
// inline field stays for Shift+click, the keyboard (Tab, Cmd+L focus push)
// and the bridge-less preview. Buttons inside the pill keep their own action.
function opensCommandBar(e, input) {
  return hasBridge && e.button === 0 && !e.shiftKey && document.activeElement !== input
    && !(e.target.closest && e.target.closest('button'));
}

if (hasBridge) document.documentElement.dataset.cmdbar = 'true';

function openNewTabBar() {
  send('ass.chrome.openCommandBar', { mode: 'new_tab', prefillUrl: false });
}

// The site's icon, best first: the 2x bitmap C++ encodes, then Chromium's
// favicon service at 32 px. A source that failed to load is not tried again
// for that holder; `fallback` draws what shows instead.
const failedIcons = new Set();

function faviconSrc(tab) {
  const candidates = [
    typeof tab.favicon === 'string' && tab.favicon.startsWith('data:image/') ? tab.favicon : '',
    typeof tab.favicon2 === 'string' && tab.favicon2.startsWith('chrome://favicon2/') ? tab.favicon2 : '',
    typeof tab.faviconFallback === 'string' && tab.faviconFallback.startsWith('data:image/') ? tab.faviconFallback : '',
  ];
  return candidates.find((src) => src && !failedIcons.has(src)) || '';
}

function syncIcon(holder, tab, fallback = syncMark) {
  const src = faviconSrc(tab);
  const cur = holder.firstElementChild;
  if (!src) {
    fallback(holder, tab);
    return;
  }
  if (cur && cur.tagName === 'IMG') {
    if (cur.getAttribute('src') !== src) cur.src = src;
    holder._fallback = fallback;
    holder._tab = tab;
    return;
  }
  const img = el('img', 'favicon');
  img.alt = '';
  img.draggable = false;
  img.decoding = 'async';
  holder._fallback = fallback;
  holder._tab = tab;
  img.addEventListener('error', () => {
    const bad = img.getAttribute('src');
    if (bad) failedIcons.add(bad);
    if (img.parentNode !== holder) return;
    // Try the next source, or the holder's fallback.
    img.remove();
    syncIcon(holder, holder._tab, holder._fallback);
  });
  img.src = src;
  holder.replaceChildren(img);
}

function syncMark(holder) {
  const cur = holder.firstElementChild;
  if (!cur || cur.tagName.toLowerCase() !== 'svg' || !cur.classList.contains('ass-mark')) {
    holder.replaceChildren(makeMark());
  }
}

// Reuses children by position; each node carries its current data in `_d`,
// read at event time so a click never acts on a stale tab index.
function syncList(container, items, create, update, selector) {
  const nodes = selector ? $$(selector, container) : [...container.children];
  for (let i = 0; i < items.length; i += 1) {
    let node = nodes[i];
    if (!node) {
      node = create();
      container.append(node);
    }
    node._d = items[i];
    update(node, items[i], i);
  }
  for (let i = items.length; i < nodes.length; i += 1) nodes[i].remove();
}

// ---- Pinned tabs (responsive 60-col FLIP grid + top strip) ---------------
function pinColsForWidth(w) {
  if (!w || w <= 0) return 3;
  return Math.max(2, Math.min(5, Math.floor((w + 6) / 68)));
}

function flipAnimatePinnedGrid(gridEl, firstRects, skipNode = null) {
  if (!gridEl || !firstRects || !firstRects.size) return;
  const tiles = $$('.pin-tile', gridEl).filter((t) => t !== skipNode && !t.hidden && firstRects.has(t));
  for (const t of tiles) {
    t.style.transition = 'none';
    t.style.transform = 'none';
  }
  if (reducedMotion.matches || document.hidden) {
    for (const t of tiles) {
      t.style.removeProperty('transition');
      t.style.removeProperty('transform');
      t.style.removeProperty('transform-origin');
    }
    return;
  }
  const animated = [];
  for (const t of tiles) {
    const first = firstRects.get(t);
    const last = t.getBoundingClientRect();
    if (!first || last.width <= 0 || last.height <= 0) continue;
    const dx = first.left - last.left;
    const dy = first.top - last.top;
    const sx = first.width / last.width;
    const sy = first.height / last.height;
    if (Math.abs(dx) > 0.5 || Math.abs(dy) > 0.5 || Math.abs(sx - 1) > 0.015 || Math.abs(sy - 1) > 0.015) {
      t.style.transformOrigin = 'top left';
      t.style.transform = `translate3d(${dx.toFixed(2)}px, ${dy.toFixed(2)}px, 0) scale(${sx.toFixed(4)}, ${sy.toFixed(4)})`;
      animated.push(t);
    } else {
      t.style.removeProperty('transition');
      t.style.removeProperty('transform');
      t.style.removeProperty('transform-origin');
    }
  }
  if (animated.length) {
    void gridEl.offsetWidth;
    for (const t of animated) {
      t.style.transition = 'transform 220ms cubic-bezier(0.22, 1, 0.36, 1)';
      t.style.transform = 'translate3d(0px, 0px, 0) scale(1, 1)';
      if (t._pinFlipTimer) clearTimeout(t._pinFlipTimer);
      const cleanup = () => {
        if (t._pinFlipTimer) {
          clearTimeout(t._pinFlipTimer);
          t._pinFlipTimer = 0;
        }
        t.style.removeProperty('transition');
        t.style.removeProperty('transform');
        t.style.removeProperty('transform-origin');
      };
      t.addEventListener('transitionend', (ev) => {
        if (ev.target === t && ev.propertyName === 'transform') cleanup();
      }, { once: true });
      t._pinFlipTimer = setTimeout(cleanup, 250);
    }
  }
}

function layoutPinnedGrid(gridEl, animateFlip = false, skipNode = null) {
  if (!gridEl) return 3;
  const items = [...gridEl.children].filter(
    (c) => !c.hidden && !c.classList.contains('is-pin-collapsed')
      && (c.classList.contains('pin-tile') || c.classList.contains('pin-placeholder')),
  );
  const w = gridEl.clientWidth || (carousel ? Math.max(0, carousel.clientWidth - 20) : 0);
  const cols = pinColsForWidth(w);
  const effectiveCols = items.length ? (items.length <= cols ? items.length : cols) : cols;
  gridEl.dataset.cols = String(cols);
  if (!items.length) {
    gridEl.style.setProperty('--pin-cols', String(cols));
    return cols;
  }

  let firstRects = null;
  if (animateFlip && !reducedMotion.matches && !document.hidden) {
    firstRects = new Map();
    for (const t of items) {
      if (t === skipNode || !t.classList.contains('pin-tile')) continue;
      const r = t.getBoundingClientRect();
      if (r.width > 0 && r.height > 0) firstRects.set(t, r);
    }
  }

  gridEl.style.setProperty('--pin-cols', String(effectiveCols));
  for (const item of items) {
    item.dataset.rowCols = String(effectiveCols);
  }

  if (firstRects && firstRects.size) {
    flipAnimatePinnedGrid(gridEl, firstRects, skipNode);
  }
  return cols;
}

function renderPinnedGrid(gridEl, pins) {
  if (!gridEl) return;
  const hasPlaceholder = Boolean(gridEl.querySelector('.pin-placeholder'));
  gridEl.hidden = pins.length === 0 && !hasPlaceholder;
  // Preserve any active live drag placeholder while syncing real tiles.
  const ph = gridEl.querySelector('.pin-placeholder');
  if (ph) ph.remove();
  syncList(gridEl, pins, createPinTile, updatePinTile);
  if (ph) gridEl.append(ph);
  layoutPinnedGrid(gridEl, false);
}

function renderPinned() {
  if (state.chromeMode !== 'top' || !topPinned) return;
  const pins = pinnedTabs(state);
  syncList(topPinned, pins, createTopPin, updateTopPin);
}

function splitPinnedTreeForSpace(s, spaceId) {
  const flatPins = pinnedTabsOfSpace(s, spaceId);
  const byPinId = new Map();
  for (const t of flatPins) {
    if (t.pinId) byPinId.set(t.pinId, t);
  }
  const tree = s.isPrivate ? [] : (Array.isArray(s.pinTree) ? s.pinTree : []);
  const folders = [];
  const rootPins = [];
  const consumedIds = new Set();

  const nodeKind = (n) => (n && (n.kind || n.type)) || '';
  const markConsumed = (node) => {
    if (!node || typeof node !== 'object') return;
    const nk = nodeKind(node);
    if (nk === 'folder' && Array.isArray(node.children)) {
      for (const c of node.children) markConsumed(c);
    } else if (nk === 'tab' && node.id) {
      consumedIds.add(node.id);
    }
  };

  for (const node of tree) {
    if (!node || typeof node !== 'object') continue;
    const sp = node.spaceId || 'personal';
    if (sp !== spaceId) continue;
    const nk = nodeKind(node);
    if (nk === 'folder') {
      folders.push(node);
      markConsumed(node);
    } else if (nk === 'tab' && node.id) {
      consumedIds.add(node.id);
      if (byPinId.has(node.id)) {
        rootPins.push(byPinId.get(node.id));
      } else {
        let host = '';
        try {
          host = new URL(node.url || '').hostname || '';
        } catch {}
        rootPins.push({
          index: -1,
          pinId: node.id,
          pinned: true,
          dormant: true,
          active: false,
          spaceId,
          url: node.url || '',
          host,
          title: node.title || host || 'Pinned tab',
          favicon: node.favicon || '',
        });
      }
    }
  }
  for (const t of flatPins) {
    if (!t.pinId || !consumedIds.has(t.pinId)) {
      rootPins.push(t);
    }
  }
  return { folders, rootPins, byPinId };
}

function collectFoldersInSpace(nodes, spaceId, out = []) {
  for (const node of (Array.isArray(nodes) ? nodes : [])) {
    if (!node || (node.kind || node.type) !== 'folder') continue;
    if ((node.spaceId || 'personal') === spaceId) {
      out.push(node);
    }
    if (Array.isArray(node.children)) {
      collectFoldersInSpace(node.children, spaceId, out);
    }
  }
  return out;
}

function resolveFolderChildTab(node, byPinId, spaceId) {
  if (node.id && byPinId.has(node.id)) return byPinId.get(node.id);
  let host = '';
  try {
    host = new URL(node.url || '').hostname || '';
  } catch {}
  return {
    index: -1,
    pinId: node.id || '',
    pinned: true,
    dormant: true,
    active: false,
    spaceId,
    url: node.url || '',
    host,
    title: node.title || host || 'Pinned tab',
    favicon: node.favicon || '',
  };
}

function countFolderTabs(node) {
  if (!node || (node.kind || node.type) !== 'folder' || !Array.isArray(node.children)) return 0;
  let total = 0;
  for (const ch of node.children) {
    if (!ch) continue;
    const k = ch.kind || ch.type;
    if (k === 'folder') total += countFolderTabs(ch);
    else if (k === 'tab') total += 1;
  }
  return total;
}

function startInlineFolderRename(folderRow, folder) {
  if (!folderRow || !folder) return;
  const titleSpan = $('.pin-folder-title', folderRow);
  if (!titleSpan) return;
  const existing = $('.pin-folder-rename', folderRow);
  if (existing) {
    existing.focus();
    return;
  }
  const input = el('input', 'pin-folder-rename');
  input.type = 'text';
  input.maxLength = 40;
  input.value = folder.title || 'Folder';
  input.setAttribute('aria-label', 'Rename folder');
  titleSpan.hidden = true;
  titleSpan.after(input);
  let finished = false;
  const done = (save) => {
    if (finished) return;
    finished = true;
    const nextTitle = input.value.trim();
    input.remove();
    titleSpan.hidden = false;
    if (save && nextTitle && nextTitle !== folder.title) {
      send('ass.chrome.renamePinFolder', { id: folder.id, title: nextTitle });
    }
  };
  input.addEventListener('click', (e) => e.stopPropagation());
  input.addEventListener('pointerdown', (e) => e.stopPropagation());
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') {
      e.preventDefault();
      done(true);
    } else if (e.key === 'Escape') {
      e.preventDefault();
      done(false);
    }
  });
  input.addEventListener('blur', () => done(true), { once: true });
  input.focus();
  input.select();
}

function reconcileDirectChildren(container, desired) {
  let cursor = container.firstElementChild;
  for (const elNode of desired) {
    if (cursor === elNode) {
      cursor = cursor.nextElementSibling;
      continue;
    }
    container.insertBefore(elNode, cursor);
  }
  while (cursor) {
    const nxt = cursor.nextElementSibling;
    if (!desired.includes(cursor)) cursor.remove();
    cursor = nxt;
  }
}

function createPinFolderTabRow(t, folderId, childList) {
  const row = button(`pin-folder-tab${t.active ? ' active' : ''}${t.dormant ? ' is-dormant' : ''}`, t.title || 'Pinned tab', t.title || '');
  row._d = t;
  row.dataset.parentId = folderId;
  const ico = el('span', 'tab-ico');
  syncPinIcon(ico, t);
  const title = el('span', 'tab-title', t.title || t.host || 'Pinned tab');
  const unpin = el('span', 'tab-close');
  unpin.setAttribute('role', 'button');
  unpin.setAttribute('aria-label', 'Unpin tab');
  unpin.title = 'Unpin tab';
  unpin.append(svg(ICON.minus, null, { stroke: 2, trigger: 'parent' }));
  unpin.addEventListener('click', (ev) => {
    ev.stopPropagation();
    unpinPinOrTab(row._d);
  });
  row.append(ico, title, unpin);
  row.addEventListener('click', () => {
    if (performance.now() < suppressTabClickUntil) return;
    activatePinOrTab(row._d);
  });
  row.addEventListener('pointerdown', (ev) => {
    if (ev.button !== 0 || dragCandidate || isSpaceReordering() || nativeSwipe.active) return;
    if (ev.target.closest && ev.target.closest('.tab-close')) return;
    if (drag && drag.settling && typeof drag.completeSettle === 'function') drag.completeSettle();
    if (drag) return;
    dragCandidate = {
      kind: 'pinned',
      axis: 'xy',
      reorder: false,
      fromFolderId: row.dataset.parentId || folderId,
      item: row,
      list: childList,
      scrollEl: null,
      pointerId: ev.pointerId,
      startX: ev.clientX,
      startY: ev.clientY,
      lastClientX: ev.clientX,
      lastClientY: ev.clientY,
      shiftKey: ev.shiftKey,
    };
  });
  return row;
}

function syncPinFolderElement(wrap, folder, byPinId, spaceId, depth = 0) {
  const open = folder.expanded !== false;
  wrap.classList.toggle('is-open', open);
  wrap.dataset.folderId = folder.id;
  wrap._folder = folder;
  wrap._spaceId = spaceId;

  const head = wrap._head;
  head.dataset.folderId = folder.id;
  head.setAttribute('aria-expanded', String(open));
  head.setAttribute('aria-label', `${folder.title || 'Folder'} folder`);
  const nextIconName = open ? 'folder-open' : 'folder';
  if (wrap._ico && wrap._ico.getAttribute('name') !== nextIconName) {
    wrap._ico.setAttribute('name', nextIconName);
  }
  if (wrap._title) wrap._title.textContent = folder.title || 'Folder';
  if (wrap._count) wrap._count.textContent = String(countFolderTabs(folder));

  const bodyWrap = wrap._bodyWrap;
  const inner = wrap._inner;
  const childList = wrap._childList;
  bodyWrap.setAttribute('aria-hidden', String(!open));
  childList.dataset.folderId = folder.id;

  const existingFolders = new Map();
  for (const elChild of [...inner.children]) {
    if (elChild.classList.contains('pin-folder') && elChild.dataset.folderId) {
      existingFolders.set(elChild.dataset.folderId, elChild);
    }
  }
  const existingTabs = new Map();
  for (const elTab of [...childList.children]) {
    const tid = elTab._d && elTab._d.pinId;
    if (tid) existingTabs.set(tid, elTab);
  }

  const desiredInner = [];
  const desiredTabs = [];
  for (const ch of (Array.isArray(folder.children) ? folder.children : [])) {
    if (!ch) continue;
    const chKind = ch.kind || ch.type;
    if (chKind === 'folder' && depth < 3) {
      const subWrap = existingFolders.get(ch.id) || createPinFolderElement();
      syncPinFolderElement(subWrap, ch, byPinId, spaceId, depth + 1);
      desiredInner.push(subWrap);
    } else if (chKind === 'tab') {
      const t = resolveFolderChildTab(ch, byPinId, spaceId);
      let row = t.pinId ? existingTabs.get(t.pinId) : null;
      if (!row) {
        row = createPinFolderTabRow(t, folder.id, childList);
      } else {
        row._d = t;
        row.dataset.parentId = folder.id;
        row.className = `pin-folder-tab${t.active ? ' active' : ''}${t.dormant ? ' is-dormant' : ''}`;
        row.setAttribute('aria-label', t.title || 'Pinned tab');
        row.title = t.title || '';
        const ico = $('.tab-ico', row);
        if (ico) syncPinIcon(ico, t);
        const titleEl = $('.tab-title', row);
        if (titleEl) titleEl.textContent = t.title || t.host || 'Pinned tab';
      }
      desiredTabs.push(row);
    }
  }
  reconcileDirectChildren(childList, desiredTabs);
  desiredInner.push(childList);
  reconcileDirectChildren(inner, desiredInner);
  return wrap;
}

function createPinFolderElement() {
  const wrap = el('div', 'pin-folder');

  const head = el('div', 'pin-folder-head');
  head.setAttribute('role', 'button');
  head.setAttribute('tabindex', '0');
  const toggleBtn = el('span', 'pin-folder-left');
  const icoEl = svg('folder', 'pin-folder-ico', { trigger: 'parent' });
  const titleEl = el('span', 'pin-folder-title', 'Folder');
  toggleBtn.append(icoEl, titleEl);
  const countEl = el('span', 'pin-folder-count num', '0');
  const moreBtn = button('pin-folder-more', 'Folder options', 'Folder options');
  moreBtn.append(svg(ICON.more, null, { trigger: 'parent' }));
  moreBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    const r = moreBtn.getBoundingClientRect();
    openMenu(pinFolderMenuSpec(wrap._folder, wrap._spaceId, wrap), moreBtn, r.right, r.bottom + 2, false);
  });
  head.append(toggleBtn, countEl, moreBtn);

  const toggle = () => {
    if (!wrap._folder) return;
    const nextOpen = !wrap.classList.contains('is-open');
    wrap.classList.toggle('is-open', nextOpen);
    head.setAttribute('aria-expanded', String(nextOpen));
    wrap._bodyWrap.setAttribute('aria-hidden', String(!nextOpen));
    const nextIcon = nextOpen ? 'folder-open' : 'folder';
    if (icoEl.getAttribute('name') !== nextIcon) icoEl.setAttribute('name', nextIcon);
    send('ass.chrome.togglePinFolder', { id: wrap._folder.id, expanded: nextOpen });
  };
  head.addEventListener('click', (e) => {
    if (e.target.closest('.pin-folder-rename, .pin-folder-more')) return;
    toggle();
  });
  head.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' || e.key === ' ') {
      if (e.target.closest('.pin-folder-rename')) return;
      e.preventDefault();
      toggle();
    }
  });
  head.addEventListener('contextmenu', (e) => {
    e.preventDefault();
    e.stopPropagation();
    openMenu(pinFolderMenuSpec(wrap._folder, wrap._spaceId, wrap), head, e.clientX, e.clientY, false);
  });

  const bodyWrap = el('div', 'pin-folder-body');
  const inner = el('div', 'pin-folder-inner');
  const childList = el('div', 'pin-folder-tabs');
  inner.append(childList);
  bodyWrap.append(inner);
  wrap.append(head, bodyWrap);

  wrap._head = head;
  wrap._ico = icoEl;
  wrap._title = titleEl;
  wrap._count = countEl;
  wrap._bodyWrap = bodyWrap;
  wrap._inner = inner;
  wrap._childList = childList;
  return wrap;
}

function renderPinFolders(container, folders, byPinId, spaceId) {
  if (!container) return;
  const list = state.isPrivate ? [] : folders;
  container.hidden = list.length === 0;
  if (!list.length) {
    if (container.childElementCount) container.replaceChildren();
    return;
  }
  const existing = new Map();
  for (const child of [...container.children]) {
    if (child.dataset && child.dataset.folderId) existing.set(child.dataset.folderId, child);
  }
  const desired = list.map((f) => {
    const wrap = existing.get(f.id) || createPinFolderElement();
    return syncPinFolderElement(wrap, f, byPinId, spaceId, 0);
  });
  reconcileDirectChildren(container, desired);
}

function formatArchiveAge(tsMs) {
  if (!Number.isFinite(tsMs) || tsMs <= 0) return '';
  const diffMin = Math.max(1, Math.round((Date.now() - tsMs) / 60000));
  if (diffMin < 60) return `${diffMin}m`;
  const hrs = Math.round(diffMin / 60);
  if (hrs < 48) return `${hrs}h`;
  return `${Math.round(hrs / 24)}d`;
}

function renderArchivedBox(box, items, spaceId) {
  if (!box) return;
  const list = state.isPrivate ? [] : items;
  box.hidden = list.length === 0;
  if (!list.length) return;
  const countEl = $('.archived-count', box);
  if (countEl) countEl.textContent = String(list.length);
  const listEl = $('.archived-list', box);
  if (!listEl) return;
  const rows = list.map((a) => {
    const row = button('archived-row', `Restore ${a.title || a.host || 'tab'}`, a.url || a.title || '');
    row._a = a;
    const ico = el('span', 'tab-ico');
    syncIcon(ico, { favicon: a.favicon, url: a.url, host: a.host, title: a.title });
    const title = el('span', 'tab-title', a.title || a.host || 'Archived tab');
    const age = el('span', 'archived-age num', formatArchiveAge(a.archivedAtMs));
    const dismiss = el('span', 'tab-close');
    dismiss.setAttribute('role', 'button');
    dismiss.setAttribute('aria-label', 'Remove from archive');
    dismiss.title = 'Remove';
    dismiss.append(svg(ICON.close, null, { stroke: 2, trigger: 'parent' }));
    dismiss.addEventListener('click', (e) => {
      e.stopPropagation();
      send('ass.chrome.dismissArchivedTab', { id: a.id });
    });
    row.append(ico, title, age, dismiss);
    row.addEventListener('click', () => {
      send('ass.chrome.restoreArchivedTab', { id: a.id });
    });
    return row;
  });
  listEl.replaceChildren(...rows);
  box.dataset.spaceId = spaceId;
}

function activatePinOrTab(tab) {
  if (!tab) return;
  if (tab.pinId && (tab.dormant || tab.index < 0)) {
    send('ass.chrome.activatePin', { id: tab.pinId });
  } else if (tab.index >= 0) {
    send('ass.chrome.activateTab', { index: tab.index });
  }
}

function unpinPinOrTab(tab) {
  if (!tab) return;
  if (tab.pinId) send('ass.chrome.unpinPin', { id: tab.pinId, index: tab.index });
  else if (tab.index >= 0) send('ass.chrome.togglePin', { index: tab.index });
}

function unloadPinOrTab(tab) {
  if (!tab || tab.dormant || tab.index < 0) return;
  if (tab.pinId) send('ass.chrome.unloadPin', { id: tab.pinId, index: tab.index });
  else send('ass.chrome.closeTab', { index: tab.index });
}

function createPinTile() {
  const tile = button('pin-tile');
  tile.setAttribute('role', 'tab');
  const ico = el('span', 'tab-ico');
  const unpin = el('span', 'pin-unpin');
  unpin.setAttribute('role', 'button');
  unpin.setAttribute('aria-label', 'Close pinned tab');
  unpin.title = 'Close tab (keep pinned)';
  unpin.append(svg(ICON.minus, null, { stroke: 2, trigger: 'parent' }));
  unpin.addEventListener('click', (e) => {
    e.stopPropagation();
    unloadPinOrTab(tile._d);
  });
  tile.append(ico, unpin);
  tile.addEventListener('click', () => {
    if (performance.now() < suppressTabClickUntil) return;
    activatePinOrTab(tile._d);
  });
  tile.addEventListener('auxclick', (e) => {
    if (e.button === 1) unloadPinOrTab(tile._d);
  });
  tile.addEventListener('mousedown', (e) => {
    if (e.button === 1) e.preventDefault();
  });
  return tile;
}

function updatePinTile(tile, tab) {
  const dormant = Boolean(tab.dormant || tab.index < 0);
  tile.classList.toggle('active', Boolean(tab.active));
  tile.classList.toggle('is-dormant', dormant);
  tile.setAttribute('aria-selected', String(Boolean(tab.active)));
  tile.setAttribute('aria-label', tab.title || 'Pinned tab');
  tile.title = tab.title || '';
  syncPinIcon(tile.firstElementChild, tab);
  const closeBtn = $('.pin-unpin', tile);
  if (closeBtn) closeBtn.hidden = dormant;
}

function syncPinIcon(holder, tab) {
  syncIcon(holder, tab, syncMonogram);
}

function syncMonogram(holder, tab) {
  const letter = monogramLetter(tab);
  const cur = holder.firstElementChild;
  if (cur && cur.classList.contains('monogram')) {
    if (cur.textContent !== letter) cur.textContent = letter;
  } else {
    holder.replaceChildren(el('span', 'monogram', letter));
  }
}

function monogramLetter(tab) {
  const src = (tab.host || tab.title || '').replace(/^www\./, '').trim();
  return (src.match(/[\p{L}\p{N}]/u) || ['·'])[0].toUpperCase();
}

function createTopPin() {
  const b = button('top-pin-btn');
  b.setAttribute('role', 'tab');
  b.append(el('span', 'tab-ico'));
  b.addEventListener('click', () => activatePinOrTab(b._d));
  b.addEventListener('auxclick', (e) => {
    if (e.button === 1) unloadPinOrTab(b._d);
  });
  b.addEventListener('mousedown', (e) => {
    if (e.button === 1) e.preventDefault();
  });
  return b;
}

function updateTopPin(b, tab) {
  b.classList.toggle('active', Boolean(tab.active));
  b.classList.toggle('is-dormant', Boolean(tab.dormant));
  b.setAttribute('aria-selected', String(Boolean(tab.active)));
  b.setAttribute('aria-label', tab.title || 'Pinned tab');
  b.title = tab.title || '';
  syncPinIcon(b.firstElementChild, tab);
}

// ---- Spaces carousel ------------------------------------------------------
function renderCarousel() {
  syncList(track, paneSpaces(state), createPane, updatePane);
}

function createPane() {
  const pane = el('section', 'space-pane');

  const head = el('div', 'space-head');
  const id = el('div', 'space-head-id');
  const icoHolder = el('span', 'space-head-ico-holder');
  const name = el('span', 'space-head-name');
  const agentBadge = el('span', 'space-agent-badge', 'Agents');
  agentBadge.title = 'Approved agents can access tabs in this Space';
  agentBadge.hidden = true;
  id.append(icoHolder, name, agentBadge);
  const edit = button('space-edit-btn', 'Edit Space', 'Edit Space');
  edit.setAttribute('aria-haspopup', 'dialog');
  edit.setAttribute('aria-expanded', 'false');
  edit.append(svg(ICON.more, null, { trigger: 'parent' }));
  edit.addEventListener('click', (e) => {
    e.stopPropagation();
    openPopover('space-edit', pane._d.id, edit);
  });
  head.append(id, edit);

  // Hairline between the Space header and its tabs. Clear sits on its right
  // end and shows on hover. It closes the active Space's unpinned tabs except
  // the current one (C++ acts on the active Space only, so only there).
  const rule = el('div', 'space-rule');
  const clear = button('archive-btn', 'Clear tabs in this Space', 'Close other tabs in this Space');
  clear.textContent = 'Clear';
  clear.addEventListener('click', () => {
    if (pane._d.id !== state.activeSpaceId) return;
    send('ass.chrome.clearSpaceTabs');
  });
  rule.append(clear);

  const scroll = el('div', 'tabs-scroll');
  const list = el('div', 'tab-list');
  list.setAttribute('role', 'tablist');
  const archiveBox = el('section', 'archived-box');
  archiveBox.hidden = true;
  const archiveHead = el('div', 'archived-head');
  const archiveToggle = button('archived-toggle', 'Toggle archived tabs');
  archiveToggle.setAttribute('aria-expanded', 'false');
  archiveToggle.append(
    svg('history', 'archived-ico', { trigger: 'parent' }),
    el('span', 'archived-label', 'Archived'),
    el('span', 'archived-count num', '0'),
  );
  const archiveClear = button('archived-clear', 'Clear archived tabs', 'Clear all archived tabs');
  archiveClear.textContent = 'Clear';
  archiveHead.append(archiveToggle, archiveClear);
  const archiveBody = el('div', 'archived-body');
  archiveBody.setAttribute('aria-hidden', 'true');
  const archiveInner = el('div', 'archived-inner');
  const archiveList = el('div', 'archived-list');
  archiveInner.append(archiveList);
  archiveBody.append(archiveInner);
  archiveToggle.addEventListener('click', () => {
    const next = !archiveBox.classList.contains('is-open');
    archiveBox.classList.toggle('is-open', next);
    archiveToggle.setAttribute('aria-expanded', String(next));
    archiveBody.setAttribute('aria-hidden', String(!next));
  });
  archiveClear.addEventListener('click', (e) => {
    e.stopPropagation();
    if (pane._d) send('ass.chrome.clearArchivedTabs', { spaceId: pane._d.id });
  });
  archiveBox.append(archiveHead, archiveBody);

  const newRow = button('new-tab-row');
  newRow.append(svg(ICON.plus, null, { trigger: 'parent' }), el('span', '', 'New tab'), el('kbd', '', '⌘T'));
  newRow.addEventListener('click', () => {
    const id = pane._d.id;
    if (id !== state.activeSpaceId) {
      // Selecting an empty Space already opens its first tab in C++.
      const empty = tabsOfSpace(state, id).length === 0;
      requestSpace(id, false);
      if (empty) return;
    }
    openNewTabBar();
  });
  scroll.append(list, archiveBox);
  scroll.addEventListener('scroll', () => updateTabsScrollOverflow(scroll), { passive: true });
  observeResizeRaf(scroll, () => updateTabsScrollOverflow(scroll));
  wireTabDrag(list, 'y');

  const paneExtBar = el('div', 'side-ext-bar');
  paneExtBar.setAttribute('aria-label', 'Extensions');
  paneExtBar.hidden = true;
  const paneExtItems = el('div', 'side-ext-items');
  wireExtDrag(paneExtItems, 'side-ext-btn');
  const paneExtManage = button('side-ext-manage');
  paneExtManage.setAttribute('aria-label', 'Extensions');
  paneExtManage.title = 'Extensions';
  paneExtManage.append(svg('puzzle', null, { trigger: 'parent' }));
  paneExtManage.addEventListener('click', () => send('ass.chrome.openExtensions'));
  paneExtBar.append(paneExtItems, paneExtManage);

  const panePinDrop = el('div', 'pin-drop');
  panePinDrop.setAttribute('aria-hidden', 'true');
  const pinDropTitle = el('span', 'pin-drop-title', 'Drop to pin');
  const pinDropSub = el('span', 'pin-drop-sub', 'Keep your favorite tabs a click away');
  panePinDrop.append(svg(ICON.pin), pinDropTitle, pinDropSub);

  const paneFolders = el('div', 'pin-folders');
  paneFolders.hidden = true;

  const panePins = el('div', 'pinned-grid');
  panePins.setAttribute('role', 'tablist');
  panePins.setAttribute('aria-label', 'Pinned tabs');
  panePins.hidden = true;
  wirePinDrag(panePins);
  let lastPinCols = 0;
  observeResizeRaf(panePins, () => {
    if (panePins.hidden) return;
    const nextCols = pinColsForWidth(panePins.clientWidth);
    if (lastPinCols && nextCols !== lastPinCols) {
      layoutPinnedGrid(panePins, true, drag && drag.active ? drag.item : null);
    } else if (!lastPinCols) {
      layoutPinnedGrid(panePins, false);
    }
    lastPinCols = nextCols;
  });

  pane.append(paneExtBar, head, panePinDrop, paneFolders, panePins, rule, newRow, scroll);
  return pane;
}

function updateTabsScrollOverflow(scrollEl) {
  if (!scrollEl) return;
  const maxScroll = Math.max(0, scrollEl.scrollHeight - scrollEl.clientHeight);
  scrollEl.dataset.overflowTop = String(maxScroll > 2 && scrollEl.scrollTop > 2);
  scrollEl.dataset.overflowBottom = String(maxScroll > 2 && scrollEl.scrollTop < maxScroll - 2);
}

function updatePane(pane, space) {
  pane.classList.toggle('is-current', space.id === state.activeSpaceId);
  pane.setAttribute('aria-label', state.isPrivate ? 'Private tabs' : `${space.name} Space`);
  pane.dataset.spaceId = space.id;
  const exts = pinnedExtensionsOfSpace(state, space);
  const paneExtBar = $('.side-ext-bar', pane);
  const paneExtItems = $('.side-ext-items', pane);
  if (paneExtBar && paneExtItems) {
    paneExtBar.hidden = exts.length === 0;
    if (exts.length > 0 && (!isExtReordering() || (extReorder && extReorder.container !== paneExtItems))) {
      syncList(paneExtItems, exts, () => createExtButton('side-ext-btn'), updateExtButton);
    }
  }
  const holder = $('.space-head-ico-holder', pane);
  if (holder.dataset.icon !== space.icon) {
    holder.dataset.icon = space.icon;
    holder.replaceChildren(spaceIcon(space.icon, 'space-head-ico'));
  }
  $('.space-head-name', pane).textContent = space.name;
  const agentBadge = $('.space-agent-badge', pane);
  if (agentBadge) {
    agentBadge.hidden = !(state.agentEnabled && !state.isPrivate && Boolean(space.allowAgents) && !space.isAgentSpace);
  }
  const edit = $('.space-edit-btn', pane);
  edit.setAttribute('aria-label', `Edit ${space.name} Space`);
  const { folders, rootPins, byPinId } = splitPinnedTreeForSpace(state, space.id);
  pane.dataset.hasPins = String(folders.length > 0 || rootPins.length > 0);
  renderPinFolders($('.pin-folders', pane), folders, byPinId, space.id);
  renderPinnedGrid($('.pinned-grid', pane), rootPins);
  const archived = state.isPrivate
    ? []
    : (state.archivedTabs || []).filter((a) => (a.spaceId || 'personal') === space.id);
  renderArchivedBox($('.archived-box', pane), archived, space.id);
  const tabs = realTabsOfSpace(state, space.id);
  const hasClearable = tabs.some((t) => !t.active);
  $('.archive-btn', pane).hidden = state.isPrivate || !hasClearable || space.id !== state.activeSpaceId;
  const list = $('.tab-list', pane);
  list.setAttribute('aria-label', state.isPrivate ? 'Private tabs' : `${space.name} tabs`);
  syncEntries(list, listEntries(tabs));
  updateTabsScrollOverflow($('.tabs-scroll', pane));
}

// ---- Tab list entries: single rows and split pairs -------------------------
// Two tabs of one split that both show in this list draw as one capsule,
// left pane first. A split whose partner is filtered out (pinned, another
// Space, the blank Start canvas) draws as a plain row.
function listEntries(tabs) {
  const bySplit = new Map();
  for (const t of tabs) {
    if (typeof t.splitId === 'string' && t.splitId) {
      if (!bySplit.has(t.splitId)) bySplit.set(t.splitId, []);
      bySplit.get(t.splitId).push(t);
    }
  }
  const out = [];
  const done = new Set();
  for (const t of tabs) {
    const group = t.splitId ? bySplit.get(t.splitId) : null;
    if (group && group.length === 2) {
      if (done.has(t.splitId)) continue;
      done.add(t.splitId);
      const [a, b] = [...group].sort((x, y) => (x.splitIndex || 0) - (y.splitIndex || 0) || x.index - y.index);
      out.push({ kind: 'pair', a, b });
    } else {
      out.push({ kind: 'tab', tab: t });
    }
  }
  return out;
}

// Reuses a node only when it is of the entry's kind; the drop line, while it
// is in the list, is not an entry.
function syncEntries(list, entries) {
  const nodes = [...list.children].filter((n) => n.matches('.tab-row, .split-pair'));
  for (let i = 0; i < entries.length; i += 1) {
    const entry = entries[i];
    const want = entry.kind === 'pair' ? 'split-pair' : 'tab-row';
    let node = nodes[i];
    if (!node || !node.classList.contains(want)) {
      const fresh = entry.kind === 'pair' ? createSplitPair() : createTabRow();
      if (node) node.replaceWith(fresh);
      else list.append(fresh);
      nodes[i] = fresh;
      node = fresh;
    }
    if (entry.kind === 'pair') {
      node._d = entry.a;
      node._last = entry.b;
      updateSplitPair(node, entry.a, entry.b);
    } else {
      node._d = entry.tab;
      node._last = null;
      updateTabRow(node, entry.tab);
    }
  }
  for (let i = entries.length; i < nodes.length; i += 1) nodes[i].remove();
}

function createSplitPair() {
  const pair = el('div', 'split-pair');
  pair.setAttribute('role', 'presentation');
  const swap = button('split-swap', 'Swap split panes', 'Swap panes');
  swap.tabIndex = -1;
  swap.append(svg(ICON.swap));
  swap.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.swapSplit', { index: pair._d.index });
  });
  pair.append(createSplitHalf(), createSplitHalf(), swap);
  return pair;
}

function createSplitHalf() {
  const half = el('div', 'split-half');
  half.setAttribute('role', 'tab');
  half.tabIndex = 0;
  const ico = el('span', 'tab-ico');
  const title = el('span', 'tab-title');
  const actions = el('span', 'split-actions');
  const unsplit = button('tab-act', 'Unsplit tab', 'Unsplit');
  unsplit.append(svg(ICON.unsplit));
  unsplit.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.unsplitTab', { index: half._d.index });
  });
  const close = button('tab-act', 'Close tab', 'Close tab (⌘W)');
  close.append(svg(ICON.close));
  close.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.closeTab', { index: half._d.index });
  });
  for (const b of [unsplit, close]) b.tabIndex = -1;
  actions.append(unsplit, close);
  half.append(ico, title, actions);
  wireTabActivation(half);
  return half;
}

function updateSplitPair(pair, a, b) {
  const [left, right] = $$('.split-half', pair);
  pair.classList.toggle('has-active', Boolean(a.active || b.active));
  for (const [half, tab] of [[left, a], [right, b]]) {
    half._d = tab;
    half.classList.toggle('active', Boolean(tab.active));
    half.classList.toggle('loading', Boolean(tab.isLoading));
    half.setAttribute('aria-selected', String(Boolean(tab.active)));
    const text = tab.title || 'New tab';
    half.title = text;
    syncIcon(half.firstElementChild, tab);
    const title = $('.tab-title', half);
    if (title.textContent !== text) title.textContent = text;
  }
}

function createTabRow() {
  const row = el('div', 'tab-row');
  row.setAttribute('role', 'tab');
  row.tabIndex = 0;

  const ico = el('span', 'tab-ico');
  const audio = button('tab-audio');
  audio.append(svg(ICON.sound, 'ico-sound'), svg(ICON.muted, 'ico-muted'));
  audio.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.toggleMuteTab', { index: row._d.index });
  });
  const main = el('span', 'tab-main');
  const title = el('span', 'tab-title');
  const sleep = el('span', 'sleep-dot');
  sleep.setAttribute('aria-hidden', 'true');
  main.append(title, sleep);
  const pill = createAgentPill(row);

  const actions = el('span', 'tab-actions');
  const pin = button('tab-act', 'Pin tab', 'Pin tab');
  pin.append(svg(ICON.pin));
  pin.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.togglePin', { index: row._d.index });
  });
  const close = button('tab-act', 'Close tab', 'Close tab (⌘W)');
  close.append(svg(ICON.close));
  close.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.closeTab', { index: row._d.index });
  });
  actions.append(pin, close);
  for (const b of [audio, pin, close]) b.tabIndex = -1;

  row.append(ico, audio, main, pill, actions);
  wireTabActivation(row);
  return row;
}

// Agent tab: always-visible pill. At rest "Agent"; on hover or focus it
// reads "Take over" and one click hands the tab back. Fixed width, so the
// label swap never moves the title.
function createAgentPill(owner) {
  const pill = button('agent-pill');
  const rest = el('span', 'agent-pill-rest');
  const orb = document.createElement('canvas');
  orb.className = 'thinking-orb agent-pill-orb';
  orb.width = 14;
  orb.height = 14;
  rest.append(orb, el('span', 'agent-pill-label', 'Agent'));
  pill.append(rest, el('span', 'agent-pill-act', 'Take over'));
  pill.addEventListener('click', (e) => {
    e.stopPropagation();
    if (owner._d.isShared) {
      send('ass.chrome.shareTabWithAgent', { index: owner._d.index, shared: false });
    } else if (Number.isInteger(owner._d.agentTabId)) {
      send('ass.chrome.takeOverTab', { tabId: owner._d.agentTabId });
    }
  });
  return pill;
}

function updateAgentPill(pill, tab) {
  const show = Boolean(tab.isAgent || tab.isShared);
  pill.hidden = !show;
  const canTake = Number.isInteger(tab.agentTabId);
  pill.disabled = !(tab.isShared || canTake);
  pill.dataset.shared = tab.isShared ? 'true' : 'false';
  const restLabel = $('.agent-pill-label', pill);
  if (restLabel) restLabel.textContent = tab.isAgent ? 'Agent' : 'Shared';
  const actLabel = $('.agent-pill-act', pill);
  if (actLabel) actLabel.textContent = tab.isShared ? 'Stop sharing' : 'Take over';
  const label = tab.isShared
    ? 'Stop sharing tab with agent'
    : (canTake ? 'Take over from agent' : 'Agent is using this tab');
  pill.setAttribute('aria-label', label);
  pill.title = label;
  const orb = $('.agent-pill-orb', pill);
  if (orb) {
    if (show) {
      const ab = state.activeAgentTab;
      const paused = Boolean(ab && ab.paused);
      const orbState = tab.isAgent
        ? orbStateFromAction(ab && ab.liveAction, paused)
        : 'connecting';
      updateThinkingOrb(orb, {
        size: 20,
        displaySize: 13,
        invert: Boolean(tab.isAgent),
        speed: 0.55,
        state: orbState,
        paused: tab.isAgent ? paused : false,
      });
    } else {
      unmountThinkingOrb(orb);
    }
  }
}

function syncAgentTabBeam(node, isAgent) {
  if (isAgent) {
    node.dataset.beam = 'sm';
    node.dataset.beamActive = 'true';
    const paused = Boolean(state.activeAgentTab && state.activeAgentTab.paused);
    node.dataset.beamPaused = paused ? 'true' : 'false';
    if (!node.querySelector(':scope > .ass-beam-bloom')) {
      const bloom = el('span', 'ass-beam-bloom');
      bloom.setAttribute('aria-hidden', 'true');
      node.append(bloom);
    }
  } else if (node.dataset.beam) {
    node.dataset.beamActive = 'false';
    delete node.dataset.beamPaused;
  }
}

function updateTabRow(row, tab) {
  row.classList.toggle('active', Boolean(tab.active));
  row.classList.toggle('loading', Boolean(tab.isLoading));
  row.classList.toggle('is-agent', Boolean(tab.isAgent));
  row.classList.toggle('is-shared', Boolean(tab.isShared));
  syncAgentTabBeam(row, Boolean(tab.isAgent));
  const sleeping = Boolean(tab.isDiscarded) && !tab.active;
  row.classList.toggle('sleeping', sleeping);
  row.setAttribute('aria-selected', String(Boolean(tab.active)));
  row.title = sleeping ? `${tab.title || 'New tab'} — sleeping, click to wake` : tab.title || 'New tab';
  syncIcon(row.firstElementChild, tab);
  const title = $('.tab-title', row);
  if (title.textContent !== (tab.title || 'New tab')) title.textContent = tab.title || 'New tab';
  $('.sleep-dot', row).hidden = !sleeping;
  updateAgentPill($('.agent-pill', row), tab);
  syncAudio($('.tab-audio', row), tab);
}

function syncAudio(btn, tab) {
  const show = Boolean(tab.isAudible || tab.isMuted);
  btn.hidden = !show;
  if (!show) return;
  btn.dataset.muted = String(Boolean(tab.isMuted));
  btn.setAttribute('aria-label', tab.isMuted ? 'Unmute tab' : 'Mute tab');
  btn.title = tab.isMuted ? 'Unmute tab' : 'Mute tab';
}

function wireTabActivation(node) {
  node.addEventListener('click', () => {
    if (performance.now() < suppressTabClickUntil) return;
    send('ass.chrome.activateTab', { index: node._d.index });
  });
  node.addEventListener('keydown', (e) => {
    if (e.target !== node) return;
    if (e.key === 'Enter' || e.key === ' ') {
      e.preventDefault();
      send('ass.chrome.activateTab', { index: node._d.index });
    }
  });
  node.addEventListener('mousedown', (e) => {
    if (e.button === 1) e.preventDefault();
  });
  node.addEventListener('auxclick', (e) => {
    if (e.button === 1) send('ass.chrome.closeTab', { index: node._d.index });
  });
}

// ---- Pointer-capture Zen-grade drag (tabs, split-pairs, pins, Spaces) ----
let drag = null;
let dragCandidate = null;
let clearDraggingTimer = 0;
let suppressTabClickUntil = 0;
const DRAG_THRESHOLD_PX = 5;
const SPACE_DWELL_MS = 240;
const EDGE_DWELL_MS = 320;
const EDGE_ZONE_PX = 28;
const dragSwitch = { timer: 0, key: '' };
const edgeHints = { left: null, right: null };

function setDragEdgeHint(dir) {
  if (!edgeHints.left) {
    edgeHints.left = el('div', 'drag-edge-hint is-left');
    edgeHints.left.setAttribute('aria-hidden', 'true');
    edgeHints.right = el('div', 'drag-edge-hint is-right');
    edgeHints.right.setAttribute('aria-hidden', 'true');
    body.append(edgeHints.left, edgeHints.right);
  }
  edgeHints.left.classList.toggle('is-visible', dir === -1);
  edgeHints.right.classList.toggle('is-visible', dir === 1);
}

function ensureTabDropIndicator(d, listEl) {
  if (!d || !listEl) return null;
  if (!d.dropLine) {
    d.dropLine = el('div', 'tab-drop-indicator');
    d.dropLine.setAttribute('aria-hidden', 'true');
  }
  if (d.dropLine.parentElement !== listEl) {
    listEl.append(d.dropLine);
  }
  return d.dropLine;
}

function showTabDropIndicator(d, listEl, lineY) {
  const line = ensureTabDropIndicator(d, listEl);
  if (!line) return;
  line.style.transform = `translate3d(0px, ${Math.round(lineY)}px, 0)`;
  line.classList.add('is-visible');
}

function hideTabDropIndicator(d) {
  if (d && d.dropLine) {
    d.dropLine.classList.remove('is-visible');
  }
}

function removeTabDropIndicator(d) {
  if (d && d.dropLine) {
    d.dropLine.remove();
    d.dropLine = null;
  }
}

function computeTabDropSlot(listEl, clientY, skipNode, liveTabs, fromIdx, isSameSpace) {
  const rows = $$('.tab-row, .split-pair', listEl).filter((n) => n !== skipNode);
  const lr = listEl.getBoundingClientRect();
  if (!rows.length) {
    const firstUnpinned = liveTabs.findIndex((t) => !t.pinned);
    return {
      domIdx: 0,
      lineY: 0,
      modelToIndex: firstUnpinned >= 0 ? firstUnpinned : liveTabs.length,
      isNoOp: isSameSpace,
    };
  }
  let domIdx = rows.length;
  for (let i = 0; i < rows.length; i += 1) {
    const r = rows[i].getBoundingClientRect();
    if (clientY < r.top + r.height * 0.5) {
      domIdx = i;
      break;
    }
  }
  let lineY = 0;
  if (domIdx === 0) {
    lineY = Math.max(-1, rows[0].getBoundingClientRect().top - lr.top - 1);
  } else if (domIdx >= rows.length) {
    lineY = rows[rows.length - 1].getBoundingClientRect().bottom - lr.top;
  } else {
    const prevBot = rows[domIdx - 1].getBoundingClientRect().bottom;
    const nextTop = rows[domIdx].getBoundingClientRect().top;
    lineY = ((prevBot + nextTop) * 0.5) - lr.top - 1;
  }

  let modelToIndex = -1;
  if (domIdx < rows.length) {
    const next = rows[domIdx];
    const nextIdx = next._last ? Math.min(next._d.index, next._last.index) : next._d.index;
    modelToIndex = (isSameSpace && nextIdx > fromIdx) ? nextIdx - 1 : nextIdx;
  } else {
    const tail = rows[rows.length - 1];
    const lastIdx = tail._last ? Math.max(tail._d.index, tail._last.index) : tail._d.index;
    modelToIndex = (isSameSpace && lastIdx > fromIdx) ? lastIdx : lastIdx + 1;
  }
  const isNoOp = isSameSpace && (modelToIndex < 0 || modelToIndex === fromIdx);
  return { domIdx, lineY, modelToIndex, isNoOp };
}

function ensureDragGhost(d) {
  if (d.ghost) return d.ghost;
  const tab = d.item._d;
  const ghost = el('div', `drag-ghost ${d.pinned ? 'is-pin-ghost' : 'is-tab-ghost'}`);
  ghost.setAttribute('aria-hidden', 'true');
  const iconHolder = el('span', 'drag-ghost-ico');
  syncIcon(iconHolder, tab, syncMonogram);
  const titleEl = el('span', 'drag-ghost-title', tab && tab.title ? tab.title : 'Tab');
  ghost.append(iconHolder, titleEl);
  ghost.style.width = `${Math.max(54, Math.min(240, Math.round(d.itemWidth)))}px`;
  ghost.style.height = `${Math.max(32, Math.round(d.itemHeight))}px`;
  body.append(ghost);
  d.ghost = ghost;
  return ghost;
}

function positionDragGhost(d, target) {
  const ghost = ensureDragGhost(d);
  const isPinPreview = !d.pinned && target && target.kind === 'pin';
  const isUnpinPreview = d.pinned && target && target.kind === 'unpin-zone';
  ghost.classList.toggle('is-pin-preview', Boolean(isPinPreview));
  ghost.classList.toggle('is-unpin-preview', Boolean(isUnpinPreview));
  const gw = isPinPreview ? 60 : (isUnpinPreview ? Math.max(164, d.listWidth || 184) : Math.max(54, Math.min(240, d.itemWidth)));
  const gh = isPinPreview ? 44 : (isUnpinPreview ? 32 : Math.max(32, d.itemHeight));
  const rawGx = (isPinPreview || d.pinned)
    ? d.lastClientX - gw * 0.5
    : d.lastClientX - (d.grabRatioX * gw);
  const rawGy = (isPinPreview || d.pinned)
    ? d.lastClientY - gh * 0.5
    : d.lastClientY - Math.min(gh - 4, Math.max(4, d.grabOffsetY));
  const viewW = Math.max(gw + 8, window.innerWidth || 256);
  const minX = 4;
  const maxX = Math.max(minX, viewW - gw - 4);
  let gx = rawGx;
  if (rawGx < minX) gx = minX + (rawGx - minX) * 0.16;
  else if (rawGx > maxX) gx = maxX + (rawGx - maxX) * 0.16;
  const gy = Math.max(4, Math.min(Math.max(4, (window.innerHeight || 700) - gh - 4), rawGy));
  d.lastGhostX = gx;
  d.lastGhostY = gy;
  ghost.style.transform = `translate3d(${gx.toFixed(1)}px, ${gy.toFixed(1)}px, 0) scale(1.02)`;
  ghost.hidden = false;
  d.item.classList.add('is-drag-detached');
  d.item.style.removeProperty('transform');
}

function hideDragGhost(d) {
  if (d && d.ghost) d.ghost.hidden = true;
  if (d && d.item) d.item.classList.remove('is-drag-detached');
}

function removeDragGhost(d, animateSettle = false) {
  if (d && d.ghost) {
    const ghost = d.ghost;
    d.ghost = null;
    if (animateSettle && !reducedMotion.matches && !document.hidden) {
      ghost.classList.add('is-settling-ghost');
      ghost.style.transform = `translate3d(${(d.lastGhostX || 0).toFixed(1)}px, ${(d.lastGhostY || 0).toFixed(1)}px, 0) scale(0.98)`;
      setTimeout(() => ghost.remove(), 180);
    } else {
      ghost.remove();
    }
  }
  if (d && d.item) d.item.classList.remove('is-drag-detached');
}

function syncPinPlaceholder(d, gridEl, targetIdx) {
  if (!d || !gridEl) return;
  const tiles = $$('.pin-tile', gridEl);
  const clamped = Math.max(0, Math.min(tiles.length, targetIdx));
  if (d.pinPlaceholder && d.pinPlaceholder.parentElement === gridEl && d.pinPlaceholderIdx === clamped) {
    return;
  }
  const firstRects = new Map();
  for (const t of tiles) {
    const r = t.getBoundingClientRect();
    if (r.width > 0 && r.height > 0) firstRects.set(t, r);
  }
  if (!d.pinPlaceholder) {
    d.pinPlaceholder = el('div', 'pin-placeholder');
    d.pinPlaceholder.setAttribute('aria-hidden', 'true');
  }
  const refNode = tiles[clamped] || null;
  if (refNode) gridEl.insertBefore(d.pinPlaceholder, refNode);
  else gridEl.append(d.pinPlaceholder);
  d.pinPlaceholderIdx = clamped;
  layoutPinnedGrid(gridEl, false);
  flipAnimatePinnedGrid(gridEl, firstRects);
}

function clearPinPlaceholder(d, animate = true) {
  if (!d || !d.pinPlaceholder) return;
  const ph = d.pinPlaceholder;
  const gridEl = ph.parentElement;
  d.pinPlaceholder = null;
  d.pinPlaceholderIdx = -1;
  if (!gridEl) {
    ph.remove();
    return;
  }
  const firstRects = new Map();
  if (animate) {
    for (const t of $$('.pin-tile', gridEl)) {
      const r = t.getBoundingClientRect();
      if (r.width > 0 && r.height > 0) firstRects.set(t, r);
    }
  }
  ph.remove();
  layoutPinnedGrid(gridEl, false);
  if (animate && firstRects.size) {
    flipAnimatePinnedGrid(gridEl, firstRects);
  }
}

function setPinnedItemCollapsed(d, collapsed) {
  if (!d || !d.pinned || !d.list) return;
  const already = d.item.classList.contains('is-pin-collapsed');
  if (already === collapsed) return;
  const siblings = $$('.pin-tile', d.list).filter((t) => t !== d.item);
  const firstRects = new Map();
  for (const t of siblings) {
    const r = t.getBoundingClientRect();
    if (r.width > 0 && r.height > 0) firstRects.set(t, r);
  }
  d.item.classList.toggle('is-pin-collapsed', collapsed);
  layoutPinnedGrid(d.list, false, d.item);
  if (firstRects.size) {
    flipAnimatePinnedGrid(d.list, firstRects, d.item);
  }
}

function computePinInsertIndex(gridEl, x, y) {
  const tiles = $$('.pin-tile', gridEl);
  if (!tiles.length) return 0;
  let bestIdx = tiles.length;
  let bestDist = Infinity;
  for (let i = 0; i < tiles.length; i += 1) {
    const r = tiles[i].getBoundingClientRect();
    if (r.width <= 0 || r.height <= 0) continue;
    const cx = r.left + r.width * 0.5;
    const cy = r.top + r.height * 0.5;
    const dist = Math.hypot(x - cx, (y - cy) * 1.45);
    if (dist < bestDist) {
      bestDist = dist;
      bestIdx = x > cx + r.width * 0.14 ? i + 1 : i;
    }
  }
  return Math.max(0, Math.min(tiles.length, bestIdx));
}

// Shape of the tab strip (count, pinned, identity and Space per item). A drop
// is sent only if this is unchanged since drag start; titles may tick meanwhile.
function stripShape(s) {
  return s.tabs.map((t) => `${t.pinned ? 1 : 0}:${t.index}:${t.pinId || ''}:${t.spaceId}`).join(',');
}

function resolveLiveDragTab(d = drag) {
  if (!d) return null;
  const live = pendingState || state;
  if (!live || !Array.isArray(live.tabs)) return null;
  if (d.pinId) {
    const byPin = live.tabs.find((x) => x.pinId === d.pinId);
    if (byPin && Boolean(byPin.pinned) === d.pinned && byPin.spaceId === d.spaceId) return byPin;
    return null;
  }
  const exact = live.tabs.find(
    (x) => x.index === d.from && Boolean(x.pinned) === d.pinned && x.spaceId === d.spaceId
      && (!d.url || x.url === d.url),
  );
  if (exact) return exact;
  if (d.url) {
    const shifted = live.tabs.find(
      (x) => Boolean(x.pinned) === d.pinned && x.spaceId === d.spaceId && x.url === d.url,
    );
    if (shifted) return shifted;
  }
  const byIdx = live.tabs.find((x) => x.index === d.from);
  return byIdx && Boolean(byIdx.pinned) === d.pinned && byIdx.spaceId === d.spaceId ? byIdx : null;
}

function dragIsLive(d = drag) {
  return Boolean(resolveLiveDragTab(d));
}

function armDragSwitch(key, ms, fn) {
  if (dragSwitch.key === key) return;
  clearTimeout(dragSwitch.timer);
  dragSwitch.key = key;
  dragSwitch.timer = setTimeout(() => {
    dragSwitch.key = '';
    dragSwitch.timer = 0;
    if (drag && drag.active) fn();
  }, ms);
}

function cancelDragSwitch(key) {
  if (key && dragSwitch.key !== key) return;
  clearTimeout(dragSwitch.timer);
  dragSwitch.timer = 0;
  dragSwitch.key = '';
}

function canSplitRows(dragRow, targetRow) {
  if (!dragRow || !targetRow || dragRow === targetRow) return false;
  if (!dragRow.classList.contains('tab-row') || !targetRow.classList.contains('tab-row')) return false;
  const a = targetRow._d;
  const b = (pendingState || state).tabs.find((t) => t.index === dragRow._d.index);
  if (!a || !b) return false;
  return !a.pinned && !b.pinned && !a.isBlankStart && !b.isBlankStart && !a.splitId && !b.splitId;
}

function flipMoveDragItem(d, targetIdx) {
  if (!d.itemSel) return;
  const siblings = $$(d.itemSel, d.list).filter((it) => it !== d.item);
  const firstRects = new Map();
  for (const b of siblings) {
    const r = b.getBoundingClientRect();
    firstRects.set(b, { left: r.left, top: r.top });
  }
  const beforeNode = siblings[targetIdx] || null;
  if (beforeNode) d.list.insertBefore(d.item, beforeNode);
  else d.list.append(d.item);
  d.curIdx = targetIdx;

  if (d.kind === 'pinned') {
    layoutPinnedGrid(d.list, false, d.item);
    // Refresh live slot centers after layout reflow so multi-row drags track exact centers.
    const liveTiles = $$(d.itemSel, d.list);
    d.slotBoxes = liveTiles.map((it) => ({
      left: it.offsetLeft,
      top: it.offsetTop,
      width: it.offsetWidth,
      height: it.offsetHeight,
      cx: it.offsetLeft + it.offsetWidth / 2,
      cy: it.offsetTop + it.offsetHeight / 2,
    }));
    d.listWidth = d.list.offsetWidth;
    d.listHeight = d.list.offsetHeight;
  }

  for (const b of siblings) {
    b.style.transition = 'none';
    b.style.transform = 'none';
  }

  if (reducedMotion.matches || document.hidden) {
    for (const b of siblings) {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
    return;
  }

  const animated = [];
  for (const b of siblings) {
    const first = firstRects.get(b);
    const last = b.getBoundingClientRect();
    const dx = first.left - last.left;
    const dy = first.top - last.top;
    if (Math.abs(dx) > 0.5 || Math.abs(dy) > 0.5) {
      b.style.transform = `translate3d(${dx.toFixed(2)}px, ${dy.toFixed(2)}px, 0)`;
      animated.push(b);
    } else {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
  }
  if (animated.length) {
    void d.list.offsetWidth;
    for (const b of animated) {
      b.style.removeProperty('transition');
      b.style.transform = 'translate3d(0px, 0px, 0)';
    }
  }
}

function setDragSplitTarget(d, row) {
  if (d.splitTarget === row) return;
  if (d.splitTarget) d.splitTarget.classList.remove('is-split-target');
  d.splitTarget = row;
  if (row) row.classList.add('is-split-target');
}

function resolveExternalDropTarget(d) {
  const x = d.lastClientX;
  const y = d.lastClientY;
  let target = null;
  const curPane = body.dataset.mode === 'sidebar' ? $('.space-pane.is-current', track) : null;

  // When dragging a pinned tile inside its own pinned-grid, stay in 2D FLIP reorder mode!
  if (body.dataset.mode === 'sidebar' && d.pinned && d.list) {
    const gr = d.list.getBoundingClientRect();
    const activeRule = curPane ? $('.space-rule', curPane) : null;
    const ruleGuard = activeRule ? activeRule.getBoundingClientRect().top - 2 : gr.bottom + 6;
    if (
      gr.width > 0 &&
      x >= gr.left - 12 && x <= gr.right + 12 &&
      y >= gr.top - 10 && y <= Math.min(gr.bottom + 6, ruleGuard)
    ) {
      setPinnedItemCollapsed(d, false);
      if (d.dropTarget) {
        d.dropTarget.node.classList.remove('is-drop-target', 'is-unpin-target');
        d.dropTarget = null;
      }
      if (dragSwitch.key.startsWith('space:')) cancelDragSwitch();
      return null;
    }
  }

  if (body.dataset.mode === 'sidebar' && curPane && curPane._d) {
    const folderHeads = $$('.pin-folder-head', curPane);
    for (const fh of folderHeads) {
      const fid = fh.dataset.folderId;
      if (!fid || fid === d.fromFolderId) continue;
      const fr = fh.getBoundingClientRect();
      if (fr.width > 0 && x >= fr.left && x <= fr.right && y >= fr.top && y <= fr.bottom) {
        target = { kind: 'pin-folder', node: fh.closest('.pin-folder') || fh, folderId: fid, space: curPane._d };
        break;
      }
    }
  }

  // Dragging an unpinned tab UP onto the current visible Space's pinned-grid
  // (live FLIP placeholder!) or empty pin-drop overlay. Works in BOTH the
  // source Space AND any target Space you switched into while dragging!
  let showEmptyPinDrop = false;
  if (!target && body.dataset.mode === 'sidebar' && (!d.pinned || d.fromFolderId) && curPane && curPane._d) {
    const activePins = $('.pinned-grid', curPane);
    const activePinDrop = $('.pin-drop', curPane);
    const activeRule = $('.space-rule', curPane);
    const paneRect = (carousel || curPane).getBoundingClientRect();
    const ruleTop = activeRule ? activeRule.getBoundingClientRect().top : paneRect.top + 48;

    if (activePins && !activePins.hidden) {
      const r = activePins.getBoundingClientRect();
      const maxPinY = d.fromFolderId ? (ruleTop - 2) : (Math.max(r.bottom, ruleTop) + 8);
      if (
        r.width > 0 &&
        x >= paneRect.left - 6 && x <= paneRect.right + 6 &&
        y >= Math.min(r.top, paneRect.top) - 8 && y <= maxPinY
      ) {
        const toIndex = computePinInsertIndex(activePins, x, y);
        syncPinPlaceholder(d, activePins, toIndex);
        target = { kind: d.fromFolderId ? 'pin-root' : 'pin', node: activePins, space: curPane._d, toIndex };
      } else {
        clearPinPlaceholder(d, true);
      }
    } else if (activePinDrop && curPane._d.id === d.spaceId && !d.fromFolderId) {
      clearPinPlaceholder(d, false);
      const dr = activePinDrop.getBoundingClientRect();
      const topEdge = Math.min(paneRect.top, dr.top > 0 ? dr.top : paneRect.top) - 6;
      const botEdge = Math.max(ruleTop, dr.bottom > 0 ? dr.bottom : ruleTop) + 10;
      const inX = x >= paneRect.left - 6 && x <= paneRect.right + 6;
      showEmptyPinDrop = inX && y >= topEdge - 24 && y <= botEdge + 18;
      if (inX && y >= topEdge && y <= botEdge) {
        target = { kind: d.fromFolderId ? 'pin-root' : 'pin', node: activePinDrop, space: curPane._d, toIndex: 0 };
      }
    } else {
      clearPinPlaceholder(d, true);
    }
  } else if (d.pinPlaceholder) {
    clearPinPlaceholder(d, true);
  }
  if (showEmptyPinDrop) body.dataset.pinIntent = 'true';
  else delete body.dataset.pinIntent;

  // Hovering a Space button in the bottom strip (or top-bar dots) to move/switch.
  if (!target && !state.isPrivate) {
    const isSidebar = body.dataset.mode === 'sidebar';
    const stripRect = isSidebar && spaceStrip ? spaceStrip.getBoundingClientRect() : null;
    const spaceBtns = isSidebar
      ? $$('.space-strip-btn', spaceStrip)
      : body.dataset.mode === 'top'
        ? $$('.space-dot-btn', spaceDots)
        : [];
    const inStrip = !stripRect || (
      stripRect.width > 0 &&
      x >= stripRect.left - 2 && x <= stripRect.right + 2 &&
      y >= stripRect.top - 6 && y <= stripRect.bottom + 6
    );
    if (inStrip) {
      for (const b of spaceBtns) {
        const r = b.getBoundingClientRect();
        const hitLeft = stripRect ? Math.max(stripRect.left, r.left - 1.5) : r.left - 1.5;
        const hitRight = stripRect ? Math.min(stripRect.right, r.right + 1.5) : r.right + 1.5;
        if (r.width > 0 && hitRight > hitLeft && x >= hitLeft && x <= hitRight && y >= r.top - 4 && y <= r.bottom + 4) {
          if (b._d && (d.pinned || b._d.id !== d.spaceId)) {
            target = { kind: 'space-btn', node: b, space: b._d };
            armDragSwitch(`space:${b._d.id}`, SPACE_DWELL_MS, () => {
              requestSpace(b._d.id, true, null, true);
              if (drag && drag.active) updatePointerDrag(drag);
            });
          }
          break;
        }
      }
    }
  }
  if ((!target || target.kind !== 'space-btn') && dragSwitch.key.startsWith('space:')) {
    cancelDragSwitch();
  }

  // Dragging a pinned tile DOWN into the current Space's tab area unpins it cleanly;
  // dragging onto a different Space pane moves it there (with exact insertion slot).
  // Use the fixed carousel viewport rect so dropping mid-Space-slide never misses.
  if (!target && body.dataset.mode === 'sidebar' && curPane && curPane._d) {
    const r = (carousel || curPane).getBoundingClientRect();
    if (r.width > 0 && x >= r.left - 16 && x <= r.right + 16 && y >= r.top && y <= r.bottom) {
      if (d.pinned && curPane._d.id === d.spaceId) {
        const activeRule = $('.space-rule', curPane);
        const unpinTop = activeRule ? activeRule.getBoundingClientRect().top - 4 : (d.list ? d.list.getBoundingClientRect().bottom + 4 : r.top + 60);
        if (y >= unpinTop) {
          const tabList = $('.tab-list', curPane) || $('.tabs-scroll', curPane) || curPane;
          const live = pendingState || state;
          const realList = $('.tab-list', curPane);
          const slot = realList
            ? computeTabDropSlot(realList, y, null, live.tabs, d.from, d.from >= 0)
            : null;
          target = { kind: 'unpin-zone', node: tabList, space: curPane._d, tabList: realList, slot };
        }
      } else if (curPane._d.id !== d.spaceId) {
        const tabList = $('.tab-list', curPane);
        const live = pendingState || state;
        const slot = tabList
          ? computeTabDropSlot(tabList, y, null, live.tabs, d.from, false)
          : null;
        target = { kind: 'pane', node: curPane, space: curPane._d, tabList, slot };
      }
    }
  }

  if (body.dataset.mode === 'sidebar' && !state.isPrivate) {
    const cr = carousel.getBoundingClientRect();
    const inY = cr.width > 0 && y >= cr.top && y <= cr.bottom;
    const rawDir = inY ? (x < cr.left + EDGE_ZONE_PX ? -1 : x > cr.right - EDGE_ZONE_PX ? 1 : 0) : 0;
    const list = paneSpaces(state);
    const curIdx = list.findIndex((s) => s.id === state.activeSpaceId);
    const hasNeighbor = rawDir !== 0 && Boolean(list[curIdx + rawDir]);
    const canEdgeSwitch = !target || target.kind === 'pane';
    if (!rawDir || !canEdgeSwitch || !hasNeighbor) {
      if (!rawDir) d.edgeReady = true;
      setDragEdgeHint(0);
      if (dragSwitch.key.startsWith('edge:')) cancelDragSwitch();
    } else if (d.edgeReady) {
      setDragEdgeHint(rawDir);
      armDragSwitch(`edge:${rawDir}`, EDGE_DWELL_MS, () => {
        const curList = paneSpaces(state);
        const next = curList[curList.findIndex((s) => s.id === state.activeSpaceId) + rawDir];
        if (next) {
          requestSpace(next.id, true, null, true);
          if (drag && drag.active) updatePointerDrag(drag);
        }
      });
    }
  } else {
    setDragEdgeHint(0);
  }

  if (d.dropTarget && d.dropTarget.node !== (target && target.node)) {
    d.dropTarget.node.classList.remove('is-drop-target', 'is-unpin-target');
  }
  if (target) {
    target.node.classList.add(target.kind === 'unpin-zone' ? 'is-unpin-target' : 'is-drop-target');
  }
  d.dropTarget = target;
  return target;
}

function updatePointerDrag(d) {
  if (!d || !d.active) return;
  const x = d.lastClientX;
  const y = d.lastClientY;
  const target = resolveExternalDropTarget(d);

  // Unified Zen-style 1:1 floating ghost for sidebar normal tabs & split halves:
  // follows X+Y immediately with zero wall/teleport, morphs seamlessly into a
  // square pin tile over pinned-grid, and drives the crisp drop-line indicator
  // both in the current Space AND in any target Space you switch into!
  if (body.dataset.mode === 'sidebar' && (d.kind === 'tab' || d.kind === 'split-half')) {
    d.reorderSlot = null;
    if (!target && d.kind === 'tab' && state.activeSpaceId === d.spaceId) {
      const live = pendingState || state;
      // Optional Shift+hover split with an adjacent tab row; normal drag always reorders cleanly.
      let hoverRow = null;
      if (d.shiftKey) {
        for (const node of $$('.tab-row', d.list)) {
          if (node === d.item) continue;
          const nr = node.getBoundingClientRect();
          if (y >= nr.top && y <= nr.bottom && canSplitRows(d.item, node)) {
            hoverRow = node;
            break;
          }
        }
      }
      setDragSplitTarget(d, hoverRow);
      if (!hoverRow) {
        const slot = computeTabDropSlot(d.list, y, d.item, live.tabs, d.from, true);
        d.reorderSlot = slot;
        showTabDropIndicator(d, d.list, slot.lineY);
      } else {
        hideTabDropIndicator(d);
      }
    } else {
      setDragSplitTarget(d, null);
      if (target && target.kind === 'pane' && target.tabList && target.slot) {
        showTabDropIndicator(d, target.tabList, target.slot.lineY);
      } else {
        hideTabDropIndicator(d);
      }
    }
    positionDragGhost(d, target);
    return;
  }

  let inOwnList = false;
  if (!target && d.reorder) {
    if (d.kind === 'top-tab') {
      const sr = d.list.getBoundingClientRect();
      inOwnList = x >= sr.left - 16 && x <= sr.right + 16
        && y >= sr.top - 12 && y <= sr.bottom + 12;
    } else if (d.kind === 'pinned') {
      const gr = d.list.getBoundingClientRect();
      inOwnList = x >= gr.left - 12 && x <= gr.right + 12
        && y >= gr.top - 10 && y <= gr.bottom + 8;
    }
  }

  if (!inOwnList || !d.reorder) {
    setDragSplitTarget(d, null);
    if (d.reorder && d.curIdx !== d.origIdx) {
      flipMoveDragItem(d, d.origIdx);
    }
    if (d.pinned && target && target.kind === 'unpin-zone') {
      setPinnedItemCollapsed(d, true);
    } else if (d.pinned) {
      setPinnedItemCollapsed(d, false);
    }
    if (body.dataset.mode === 'sidebar' && d.kind === 'pinned') {
      if (target && (target.kind === 'pane' || target.kind === 'unpin-zone') && target.tabList && target.slot) {
        showTabDropIndicator(d, target.tabList, target.slot.lineY);
      } else {
        hideTabDropIndicator(d);
      }
      positionDragGhost(d, target);
      return;
    }
    if (d.axis === 'x') {
      const scrollDeltaX = d.list.scrollLeft - d.startScrollLeft;
      const rawDx = (x - d.startX) + scrollDeltaX;
      const visLeft = Math.max(0, d.list.scrollLeft);
      const visRight = Math.max(
        visLeft,
        Math.min(d.list.scrollWidth - d.itemWidth, d.list.scrollLeft + d.list.clientWidth - d.itemWidth),
      );
      const visualLeft = Math.max(visLeft, Math.min(visRight, d.origLeft + rawDx));
      const localDx = visualLeft - d.item.offsetLeft;
      d.item.style.transform = `translate3d(${localDx.toFixed(2)}px, 0px, 0) scale(${d.dragScale})`;
    }
    return;
  }

  hideDragGhost(d);
  hideTabDropIndicator(d);

  if (d.axis === 'x') {
    const scrollDeltaX = d.list.scrollLeft - d.startScrollLeft;
    const rawDx = (x - d.startX) + scrollDeltaX;
    const visLeft = Math.max(0, d.list.scrollLeft);
    const visRight = Math.max(
      visLeft,
      Math.min(d.list.scrollWidth - d.itemWidth, d.list.scrollLeft + d.list.clientWidth - d.itemWidth),
    );
    const visualLeft = Math.max(visLeft, Math.min(visRight, d.origLeft + rawDx));
    const dragCenterX = visualLeft + d.itemWidth / 2;

    let targetIdx = d.curIdx;
    for (let k = 0; k < d.curIdx; k += 1) {
      if (dragCenterX < d.slotBoxes[k].cx) {
        targetIdx = k;
        break;
      }
    }
    if (targetIdx === d.curIdx) {
      for (let k = d.curIdx + 1; k < d.slotBoxes.length; k += 1) {
        if (dragCenterX > d.slotBoxes[k].cx) targetIdx = k;
      }
    }
    if (targetIdx !== d.curIdx) flipMoveDragItem(d, targetIdx);

    const localDx = visualLeft - d.item.offsetLeft;
    d.item.style.transform = `translate3d(${localDx.toFixed(2)}px, 0px, 0) scale(${d.dragScale})`;
  } else if (d.axis === 'xy') {
    const gr = d.list.getBoundingClientRect();
    const pointerGridX = x - gr.left;
    const pointerGridY = y - gr.top;
    let targetIdx = d.curIdx;
    let bestDist = Infinity;
    for (let k = 0; k < d.slotBoxes.length; k += 1) {
      const dist = Math.hypot(pointerGridX - d.slotBoxes[k].cx, (pointerGridY - d.slotBoxes[k].cy) * 1.4);
      if (dist < bestDist) {
        bestDist = dist;
        targetIdx = k;
      }
    }
    if (targetIdx !== d.curIdx) flipMoveDragItem(d, targetIdx);

    const curW = d.item.offsetWidth;
    const curH = d.item.offsetHeight;
    const rawLeft = pointerGridX - d.grabRatioX * curW;
    const rawTop = pointerGridY - d.grabOffsetY;
    const visualLeft = Math.max(0, Math.min(Math.max(0, d.listWidth - curW), rawLeft));
    const visualTop = Math.max(0, Math.min(Math.max(0, d.listHeight - curH), rawTop));
    const localDx = visualLeft - d.item.offsetLeft;
    const localDy = visualTop - d.item.offsetTop;
    d.item.style.transform = `translate3d(${localDx.toFixed(2)}px, ${localDy.toFixed(2)}px, 0) scale(${d.dragScale})`;
  }
}

function syncDragAutoScroll(d) {
  if (!d || !d.active) return;
  let speed = 0;
  let scrollTarget = null;
  const x = d.lastClientX;
  const y = d.lastClientY;

  if (body.dataset.mode === 'sidebar' && !state.isPrivate && spaceStrip) {
    const sr = spaceStrip.getBoundingClientRect();
    const maxStrip = Math.max(0, spaceStrip.scrollWidth - spaceStrip.clientWidth);
    if (maxStrip > 1 && y >= sr.top - 10 && y <= sr.bottom + 10) {
      if (x >= sr.left - 8 && x < sr.left + 26 && spaceStrip.scrollLeft > 0) {
        speed = -Math.ceil(Math.min(1, (sr.left + 26 - x) / 34) * 5);
        scrollTarget = 'space-strip';
      } else if (x > sr.right - 26 && x <= sr.right + 8 && spaceStrip.scrollLeft < maxStrip) {
        speed = Math.ceil(Math.min(1, (x - (sr.right - 26)) / 34) * 5);
        scrollTarget = 'space-strip';
      }
    }
  }

  if (!scrollTarget && d.scrollEl && d.reorder && !d.dropTarget && !d.splitTarget) {
    if (d.axis === 'y' && state.activeSpaceId === d.spaceId) {
      const sr = d.scrollEl.getBoundingClientRect();
      const maxScroll = Math.max(0, d.scrollEl.scrollHeight - d.scrollEl.clientHeight);
      if (maxScroll > 1 && x >= sr.left - 16 && x <= sr.right + 16) {
        if (y >= sr.top - 8 && y < sr.top + 28 && d.scrollEl.scrollTop > 0) {
          speed = -Math.ceil(Math.min(1, (sr.top + 28 - y) / 36) * 6);
          scrollTarget = 'y';
        } else if (y > sr.bottom - 28 && y <= sr.bottom + 8 && d.scrollEl.scrollTop < maxScroll) {
          speed = Math.ceil(Math.min(1, (y - (sr.bottom - 28)) / 36) * 6);
          scrollTarget = 'y';
        }
      }
    } else if (d.axis === 'x') {
      const sr = d.scrollEl.getBoundingClientRect();
      const maxScroll = Math.max(0, d.scrollEl.scrollWidth - d.scrollEl.clientWidth);
      if (maxScroll > 1 && y >= sr.top - 12 && y <= sr.bottom + 12) {
        if (x >= sr.left - 16 && x < sr.left + 28 && d.scrollEl.scrollLeft > 0) {
          speed = -Math.ceil(Math.min(1, (sr.left + 28 - x) / 44) * 6);
          scrollTarget = 'x';
        } else if (x > sr.right - 28 && x <= sr.right + 16 && d.scrollEl.scrollLeft < maxScroll) {
          speed = Math.ceil(Math.min(1, (x - (sr.right - 28)) / 44) * 6);
          scrollTarget = 'x';
        }
      }
    }
  }
  d.scrollSpeed = speed;
  d.scrollTarget = scrollTarget;
  if (speed !== 0 && !d.scrollRaf) {
    const tick = () => {
      if (!d.active || d.scrollSpeed === 0 || !d.scrollTarget) {
        d.scrollRaf = 0;
        return;
      }
      if (d.scrollTarget === 'space-strip' && spaceStrip) {
        const maxStrip = Math.max(0, spaceStrip.scrollWidth - spaceStrip.clientWidth);
        const next = Math.max(0, Math.min(maxStrip, spaceStrip.scrollLeft + d.scrollSpeed));
        if (next === spaceStrip.scrollLeft) {
          d.scrollRaf = 0;
          d.scrollSpeed = 0;
          return;
        }
        spaceStrip.scrollLeft = next;
      } else if (d.scrollTarget === 'y') {
        const maxScroll = Math.max(0, d.scrollEl.scrollHeight - d.scrollEl.clientHeight);
        const next = Math.max(0, Math.min(maxScroll, d.scrollEl.scrollTop + d.scrollSpeed));
        if (next === d.scrollEl.scrollTop) {
          d.scrollRaf = 0;
          d.scrollSpeed = 0;
          return;
        }
        d.scrollEl.scrollTop = next;
        updateTabsScrollOverflow(d.scrollEl);
      } else if (d.scrollTarget === 'x') {
        const maxScroll = Math.max(0, d.scrollEl.scrollWidth - d.scrollEl.clientWidth);
        const next = Math.max(0, Math.min(maxScroll, d.scrollEl.scrollLeft + d.scrollSpeed));
        if (next === d.scrollEl.scrollLeft) {
          d.scrollRaf = 0;
          d.scrollSpeed = 0;
          return;
        }
        d.scrollEl.scrollLeft = next;
        updateTopTabsOverflow();
      }
      updatePointerDrag(d);
      d.scrollRaf = requestAnimationFrame(tick);
    };
    d.scrollRaf = requestAnimationFrame(tick);
  } else if (speed === 0 && d.scrollRaf) {
    cancelAnimationFrame(d.scrollRaf);
    d.scrollRaf = 0;
  }
}

function activatePointerDrag(c, e) {
  const item = c.item;
  dragCandidate = null;
  if (!item || !item.isConnected || !item._d) return;
  clearTimeout(clearDraggingTimer);
  clearDraggingTimer = 0;
  closeMenu(false);
  resetWheelSwipePreview();
  // Capture on documentElement so sliding Space panes off-screen never
  // detaches or fires lostpointercapture mid-drag across Spaces!
  const captureEl = document.documentElement;
  try {
    captureEl.setPointerCapture(c.pointerId);
  } catch {}

  const itemSel = c.kind === 'tab'
    ? '.tab-row, .split-pair'
    : c.kind === 'top-tab'
      ? '.top-tab'
      : c.kind === 'pinned'
        ? '.pin-tile'
        : '';
  const items = itemSel ? $$(itemSel, c.list) : [];
  const origIdx = items.indexOf(item);
  if (c.reorder && origIdx < 0) return;

  const slotBoxes = items.map((it) => ({
    left: it.offsetLeft,
    top: it.offsetTop,
    width: it.offsetWidth,
    height: it.offsetHeight,
    cx: it.offsetLeft + it.offsetWidth / 2,
    cy: it.offsetTop + it.offsetHeight / 2,
  }));
  const listRect = c.list.getBoundingClientRect();
  const scrollRect = c.scrollEl ? c.scrollEl.getBoundingClientRect() : null;
  const startScrollLeft = c.scrollEl ? c.scrollEl.scrollLeft : 0;
  const startScrollTop = c.scrollEl ? c.scrollEl.scrollTop : 0;
  const listTopInScroll = (c.scrollEl && c.scrollEl !== c.list) ? (listRect.top - scrollRect.top + startScrollTop) : 0;
  const grabOffsetX = c.startX - (listRect.left + item.offsetLeft);
  const grabOffsetY = c.startY - (listRect.top + item.offsetTop);

  const crInit = body.dataset.mode === 'sidebar' && carousel ? carousel.getBoundingClientRect() : null;
  const startedAtEdge = Boolean(
    crInit && crInit.width > 0 &&
    (c.startX < crInit.left + EDGE_ZONE_PX || c.startX > crInit.right - EDGE_ZONE_PX),
  );
  drag = {
    from: item._d.index,
    url: item._d.url || '',
    pinId: item._d.pinId || '',
    fromFolderId: c.fromFolderId || '',
    pinned: Boolean(item._d.pinned),
    dormant: Boolean(item._d.dormant),
    spaceId: item._d.spaceId,
    shape: stripShape(state),
    kind: c.kind,
    axis: c.axis,
    reorder: Boolean(c.reorder),
    item,
    captureEl,
    list: c.list,
    scrollEl: c.scrollEl,
    itemSel,
    slotBoxes,
    origIdx,
    curIdx: origIdx,
    origLeft: item.offsetLeft,
    origTop: item.offsetTop,
    itemWidth: item.offsetWidth,
    itemHeight: item.offsetHeight,
    listWidth: c.list.offsetWidth,
    listHeight: c.list.offsetHeight,
    startScrollLeft,
    startScrollTop,
    listTopInScroll,
    grabRatioX: Math.max(0, Math.min(1, grabOffsetX / Math.max(1, item.offsetWidth))),
    grabOffsetY,
    pointerId: c.pointerId,
    startX: c.startX,
    startY: c.startY,
    lastClientX: e.clientX,
    lastClientY: e.clientY,
    shiftKey: e.shiftKey,
    dragScale: c.kind === 'pinned' ? 1.04 : c.kind === 'top-tab' ? 1.02 : c.kind === 'split-half' ? 1 : 1.015,
    active: true,
    settling: false,
    settled: false,
    settleTimer: 0,
    scrollRaf: 0,
    scrollSpeed: 0,
    scrollTarget: null,
    completeSettle: null,
    splitTarget: null,
    dropTarget: null,
    edgeReady: !startedAtEdge,
  };

  if (drag.from >= 0) send('ass.chrome.setDraggingTab', { index: drag.from });
  if (drag.reorder) drag.list.classList.add('is-reordering');
  drag.item.classList.add('is-dragging-item');
  const srcPane = drag.item.closest && drag.item.closest('.space-pane');
  if (srcPane) srcPane.classList.add('is-drag-source');
  body.dataset.drag = drag.pinned ? 'pinned' : 'tab';
  updatePointerDrag(drag);
  syncDragAutoScroll(drag);
}

function finishPointerDrag(commit) {
  const d = drag;
  if (!d || d.settling) return;
  if (!d.active) {
    drag = null;
    return;
  }
  d.active = false;
  suppressTabClickUntil = performance.now() + 260;
  cancelDragSwitch();
  if (d.scrollRaf) {
    cancelAnimationFrame(d.scrollRaf);
    d.scrollRaf = 0;
  }
  try {
    if (d.captureEl && d.captureEl.hasPointerCapture(d.pointerId)) d.captureEl.releasePointerCapture(d.pointerId);
  } catch {}

  clearTimeout(clearDraggingTimer);
  clearDraggingTimer = setTimeout(() => {
    clearDraggingTimer = 0;
    if (!drag || drag.settling) send('ass.chrome.setDraggingTab', { index: -1 });
  }, 250);

  const live = pendingState || state;
  if (commit) resolveExternalDropTarget(d);
  const target = commit ? d.dropTarget : null;
  const splitWith = commit && !target ? d.splitTarget : null;
  const reorderSlot = commit && !target && !splitWith ? d.reorderSlot : null;
  const okShape = stripShape(live) === d.shape;
  const liveTab = resolveLiveDragTab(d);
  const liveIdx = liveTab ? liveTab.index : d.from;
  const isLive = Boolean(liveTab);

  setDragEdgeHint(0);
  removeTabDropIndicator(d);
  for (const n of $$('.is-drop-target, .is-unpin-target, .is-split-target, .is-drag-source')) {
    n.classList.remove('is-drop-target', 'is-unpin-target', 'is-split-target', 'is-drag-source');
  }
  clearPinPlaceholder(d, false);
  setPinnedItemCollapsed(d, false);
  removeDragGhost(d, true);
  delete body.dataset.drag;
  delete body.dataset.pinIntent;

  if ((!commit || target || splitWith) && d.reorder && d.curIdx !== d.origIdx) {
    flipMoveDragItem(d, d.origIdx);
  }

  let didExternalOrSplit = false;
  let switchedSpaceId = '';
  if (commit && target && (isLive || (d.pinned && d.pinId) || d.fromFolderId || target.kind === 'pin-folder' || target.kind === 'pin-root')) {
    didExternalOrSplit = true;
    if (target.kind === 'pin-folder') {
      if (d.pinned && d.pinId) {
        send('ass.chrome.movePinNode', { id: d.pinId, parentId: target.folderId, toIndex: -1, spaceId: target.space.id });
      } else if (isLive && liveIdx >= 0) {
        send('ass.chrome.setTabPinned', { index: liveIdx, pinned: true, parentId: target.folderId });
      }
    } else if (target.kind === 'pin-root') {
      if (d.pinId) {
        send('ass.chrome.movePinNode', { id: d.pinId, parentId: '', toIndex: target.toIndex >= 0 ? target.toIndex : -1, spaceId: target.space.id });
      }
    } else if (target.kind === 'pin') {
      const targetSpId = target.space ? target.space.id : d.spaceId;
      if (targetSpId !== d.spaceId) {
        switchedSpaceId = targetSpId;
        const payload = { index: liveIdx, spaceId: targetSpId, pin: true };
        if (Number.isInteger(target.toIndex) && target.toIndex >= 0) payload.pinToIndex = target.toIndex;
        send('ass.chrome.moveTabToSpace', payload);
      } else {
        const payload = { index: liveIdx, pinned: true };
        if (Number.isInteger(target.toIndex) && target.toIndex >= 0) payload.toIndex = target.toIndex;
        send('ass.chrome.setTabPinned', payload);
      }
    } else if (target.kind === 'unpin-zone') {
      const payload = { id: d.pinId || '', index: liveIdx, pinned: false };
      if (target.slot && Number.isInteger(target.slot.modelToIndex) && target.slot.modelToIndex >= 0) {
        payload.toIndex = target.slot.modelToIndex;
      }
      send('ass.chrome.setTabPinned', payload);
    } else if (target.kind === 'space-btn') {
      switchedSpaceId = target.space.id;
      const payload = { index: liveIdx, spaceId: target.space.id };
      if (d.pinId) payload.pinId = d.pinId;
      send('ass.chrome.moveTabToSpace', payload);
    } else if (target.kind === 'pane') {
      if (d.pinned && d.spaceId === target.space.id) {
        const payload = { id: d.pinId || '', index: liveIdx, pinned: false };
        if (target.slot && Number.isInteger(target.slot.modelToIndex) && target.slot.modelToIndex >= 0) {
          payload.toIndex = target.slot.modelToIndex;
        }
        send('ass.chrome.setTabPinned', payload);
      } else {
        switchedSpaceId = target.space.id;
        const payload = { index: liveIdx, spaceId: target.space.id };
        if (d.pinId) payload.pinId = d.pinId;
        if (target.slot && Number.isInteger(target.slot.modelToIndex) && target.slot.modelToIndex >= 0) {
          payload.toIndex = target.slot.modelToIndex;
        }
        send('ass.chrome.moveTabToSpace', payload);
      }
    }
  } else if (commit && splitWith && okShape && splitWith._d) {
    didExternalOrSplit = true;
    send('ass.chrome.splitTabs', { indexA: splitWith._d.index, indexB: d.from });
  } else if (commit && reorderSlot && !reorderSlot.isNoOp && isLive) {
    didExternalOrSplit = true;
    const to = reorderSlot.modelToIndex;
    if (to >= 0 && to !== liveIdx && to < live.tabs.length) {
      send('ass.chrome.moveTab', { fromIndex: liveIdx, toIndex: to });
    }
  } else if (commit && d.reorder && d.curIdx !== d.origIdx) {
    if (d.kind === 'pinned') {
      if (d.pinId) {
        send('ass.chrome.reorderPin', { id: d.pinId, toIndex: d.curIdx });
      } else if (okShape && d.from >= 0) {
        const pins = pinnedTabs(live);
        const targetTab = pins[d.curIdx];
        if (targetTab && targetTab.index >= 0 && targetTab.index !== d.from) {
          send('ass.chrome.moveTab', { fromIndex: d.from, toIndex: targetTab.index });
        }
      }
    } else if (okShape) {
      const items = d.itemSel ? $$(d.itemSel, d.list).filter((it) => it !== d.item) : [];
      let next = d.item.nextElementSibling;
      while (next && !next.matches(d.itemSel)) next = next.nextElementSibling;
      const from = d.from;
      let to = -1;
      if (next && next._d) {
        const nextIdx = next._last ? Math.min(next._d.index, next._last.index) : next._d.index;
        to = nextIdx > from ? nextIdx - 1 : nextIdx;
      } else if (items.length) {
        const tail = items[items.length - 1];
        // A pair ends at its larger tab index.
        const last = tail._last ? Math.max(tail._d.index, tail._last.index) : tail._d.index;
        to = last > from ? last : last + 1;
      }
      if (to >= 0 && to !== from && to < live.tabs.length) {
        send('ass.chrome.moveTab', { fromIndex: from, toIndex: to });
      }
    }
  }

  // On cross-Space drop: latch `pendingSpace` and discard stale pre-drop
  // `pendingState` so the sidebar never flashes back to the source Space
  // while waiting for C++'s `ass-chrome-state` + `ass-theme-changed`.
  if (switchedSpaceId) {
    pendingState = null;
    clearTimeout(pendingSpace && pendingSpace.timer);
    pendingSpace = {
      id: switchedSpaceId,
      timer: setTimeout(() => {
        pendingSpace = null;
        if (lastPushed && lastPushed.activeSpaceId !== state.activeSpaceId) {
          if (isRenderDeferred()) pendingState = lastPushed;
          else render(lastPushed);
        }
      }, PENDING_SPACE_MS),
    };
    if (state.activeSpaceId !== switchedSpaceId) {
      requestSpace(switchedSpaceId, true, null, true);
    } else {
      const targetSp = spaceById(switchedSpaceId);
      if (targetSp) {
        applyLiveColorBlend(targetSp, targetSp, 1, true);
        clearTimeout(blendClearTimer);
        blendClearTimer = setTimeout(() => {
          blendClearTimer = 0;
          if (!nativeSwipe.active && !spaceSpring.raf && !(drag && drag.active)) {
            clearLiveColorBlend(true, true);
          }
        }, 600);
      }
    }
  } else if (state.activeSpaceId !== d.spaceId) {
    // User previewed another Space and cancelled/dropped without moving there:
    // glide smoothly back to the source Space and restore its canonical theme.
    requestSpace(d.spaceId, true, null, true);
  } else if (isColorBlending) {
    clearLiveColorBlend(true, true);
  }

  const completeSettle = () => {
    if (d.settled) return;
    d.settled = true;
    clearTimeout(d.settleTimer);
    d.item.removeEventListener('transitionend', onSettleEnd);
    d.list.classList.remove('is-reordering');
    d.item.classList.remove('is-dragging-item', 'is-settling-item');
    d.item.style.removeProperty('transform');
    d.item.style.removeProperty('transition');
    if (d.itemSel) {
      for (const b of $$(d.itemSel, d.list)) {
        b.style.removeProperty('transform');
        b.style.removeProperty('transition');
      }
    }
    for (const pane of track.children) pane.inert = !pane.classList.contains('is-current');
    if (drag === d) drag = null;
    flushPendingState();
  };
  const onSettleEnd = (ev) => {
    if (ev.target === d.item && ev.propertyName === 'transform') completeSettle();
  };
  d.completeSettle = completeSettle;

  const hasTransform = Boolean(d.item.style.transform && d.item.style.transform !== 'none');
  if (reducedMotion.matches || didExternalOrSplit || !hasTransform) {
    completeSettle();
    return;
  }

  d.settling = true;
  void d.item.offsetWidth;
  d.item.classList.remove('is-dragging-item');
  d.item.classList.add('is-settling-item');
  d.item.style.transform = 'translate3d(0px, 0px, 0) scale(1)';
  d.item.addEventListener('transitionend', onSettleEnd);
  d.settleTimer = setTimeout(completeSettle, 220);
}

document.addEventListener('pointermove', (e) => {
  if (dragCandidate && e.pointerId === dragCandidate.pointerId) {
    dragCandidate.lastClientX = e.clientX;
    dragCandidate.lastClientY = e.clientY;
    dragCandidate.shiftKey = e.shiftKey;
    if (Math.hypot(e.clientX - dragCandidate.startX, e.clientY - dragCandidate.startY) <= DRAG_THRESHOLD_PX) return;
    activatePointerDrag(dragCandidate, e);
    return;
  }
  if (drag && drag.active && e.pointerId === drag.pointerId) {
    if (e.isTrusted && e.buttons === 0) {
      finishPointerDrag(true);
      return;
    }
    drag.lastClientX = e.clientX;
    drag.lastClientY = e.clientY;
    drag.shiftKey = e.shiftKey;
    updatePointerDrag(drag);
    syncDragAutoScroll(drag);
  }
});

document.addEventListener('pointerup', (e) => {
  if (dragCandidate && e.pointerId === dragCandidate.pointerId) {
    dragCandidate = null;
    return;
  }
  if (drag && drag.active && e.pointerId === drag.pointerId) {
    finishPointerDrag(true);
  }
});

document.addEventListener('pointercancel', (e) => {
  if (dragCandidate && e.pointerId === dragCandidate.pointerId) {
    dragCandidate = null;
    return;
  }
  if (drag && drag.active && e.pointerId === drag.pointerId) {
    finishPointerDrag(false);
  }
});

document.addEventListener('lostpointercapture', (e) => {
  if (drag && drag.active && e.pointerId === drag.pointerId && e.target === drag.captureEl) {
    finishPointerDrag(false);
  }
}, true);

function wirePinDrag(grid) {
  grid.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 || dragCandidate || isSpaceReordering() || nativeSwipe.active) return;
    if (e.target.closest && e.target.closest('.pin-unpin')) return;
    const item = e.target.closest && e.target.closest('.pin-tile');
    if (!item || !grid.contains(item) || !item._d) return;
    if (drag && drag.settling && typeof drag.completeSettle === 'function') drag.completeSettle();
    if (drag) return;
    dragCandidate = {
      kind: 'pinned',
      axis: 'xy',
      reorder: true,
      item,
      list: grid,
      scrollEl: null,
      pointerId: e.pointerId,
      startX: e.clientX,
      startY: e.clientY,
      lastClientX: e.clientX,
      lastClientY: e.clientY,
      shiftKey: e.shiftKey,
    };
  });
}

function wireTabDrag(list, axis) {
  // A split pair's halves drag only onto a Space or the pin zone, not within the list.
  const targetSel = axis === 'y' ? '.tab-row, .split-half' : '.top-tab';
  list.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 || dragCandidate || isSpaceReordering() || nativeSwipe.active) return;
    if (e.target.closest && e.target.closest('button')) return;
    const item = e.target.closest && e.target.closest(targetSel);
    if (!item || !list.contains(item) || !item._d) return;
    if (drag && drag.settling && typeof drag.completeSettle === 'function') drag.completeSettle();
    if (drag) return;
    const isHalf = item.classList.contains('split-half');
    dragCandidate = {
      kind: isHalf ? 'split-half' : axis === 'y' ? 'tab' : 'top-tab',
      axis: isHalf ? 'none' : axis,
      reorder: !isHalf,
      item,
      list,
      scrollEl: axis === 'y' ? list.closest('.tabs-scroll') : list,
      pointerId: e.pointerId,
      startX: e.clientX,
      startY: e.clientY,
      lastClientX: e.clientX,
      lastClientY: e.clientY,
      shiftKey: e.shiftKey,
    };
  });
}

// ---- Space switching (1:1 finger-tracked scrub, color blend bridge,
//      native macOS gesture phases, 120 Hz spring, Library slide-in, Ctrl+1..9) ----
const DEFAULT_SWIPE_SENS = 0.72;
const SWIPE_SUCCESS_THRESHOLD = 0.26;
const SWIPE_VELOCITY_WEIGHT = 0.42;
const SPACE_SPRING_STIFFNESS = 470;
const SPACE_SPRING_DAMPING = 27.2;
const SPACE_SPRING_MASS = 1.0;
const RUBBER_STRENGTH = 0.35;
const RUBBER_MAX_PX = 56;
const WHEEL_START_PX = 8;
const WHEEL_COMMIT_PX = 52;
const WHEEL_PREVIEW_MAX_PX = 76;
const WHEEL_IDLE_RESET_MS = 90;
const WHEEL_LATCH_QUIET_MS = 220;
const WHEEL_LATCH_MIN_MS = 280;
const swipeSens = () => (
  typeof state.swipeSensitivity === 'number' && Number.isFinite(state.swipeSensitivity)
    ? Math.max(0.45, Math.min(1.5, state.swipeSensitivity))
    : DEFAULT_SWIPE_SENS
);
const reducedMotion = matchMedia('(prefers-reduced-motion: reduce)');
const wheelSwipe = {
  phase: 'idle', // 'idle' | 'swiping' | 'locked'
  accX: 0,
  idleTimer: 0,
  lockTimer: 0,
  commitTs: 0,
};
const nativeSwipe = {
  active: false,
  mode: 'undecided', // 'undecided' | 'vertical' | 'spaces' | 'library'
  rawX: 0,
  rawY: 0,
  velX: 0,
  lastTs: 0,
  lastNativeTs: 0,
  changedCount: 0,
  syntheticEndTimer: 0,
  syntheticLatchUntil: 0,
  libraryStarted: false,
  basePos: null,
};
let canonicalTheme = null;
let canonicalThemeDirty = false;
let spaceColorSnapshot = null;
let isColorBlending = false;
let externalBlendActive = false;
let externalBlendTimer = 0;
let blendClearTimer = 0;
let blendRaf = 0;
let pendingChromeBlend = null;
let lastSentBlendKey = 'CLEAR';
let spaceReorder = null;
let suppressSpaceClickUntil = 0;

function isSpaceReordering() {
  return Boolean(spaceReorder && (spaceReorder.active || spaceReorder.settling));
}

function isHexColor(hex) {
  return typeof hex === 'string' && /^#[0-9a-f]{6}$/i.test(hex);
}
function resolveSpaceColorsLive(sp) {
  if (!sp || typeof sp !== 'object') return null;
  if (isHexColor(sp.ink) && isHexColor(sp.ground)) {
    const ink = sp.ink.toLowerCase();
    const ground = sp.ground.toLowerCase();
    const artInk = isHexColor(sp.artInk)
      ? sp.artInk.toLowerCase()
      : isHexColor(sp.customArtInk)
        ? sp.customArtInk.toLowerCase()
        : ink;
    return { ink, ground, artInk };
  }
  if (isHexColor(sp.customInk) && isHexColor(sp.customGround)) {
    const ink = sp.customInk.toLowerCase();
    const ground = sp.customGround.toLowerCase();
    const artInk = isHexColor(sp.customArtInk) ? sp.customArtInk.toLowerCase() : ink;
    return { ink, ground, artInk };
  }
  if (canonicalTheme && canonicalTheme.colors && isHexColor(canonicalTheme.colors.ink) && isHexColor(canonicalTheme.colors.ground)) {
    const ink = canonicalTheme.colors.ink.toLowerCase();
    const ground = canonicalTheme.colors.ground.toLowerCase();
    const artInk = isHexColor(canonicalTheme.colors.artInk) ? canonicalTheme.colors.artInk.toLowerCase() : ink;
    return { ink, ground, artInk };
  }
  const dark = canonicalTheme && window.assTheme && typeof window.assTheme.isDark === 'function'
    ? window.assTheme.isDark(canonicalTheme)
    : matchMedia('(prefers-color-scheme: dark)').matches;
  const ink = dark ? '#ffffff' : '#000000';
  const ground = dark ? '#000000' : '#ffffff';
  return { ink, ground, artInk: ink };
}
function resolveSpaceColors(sp) {
  if (spaceColorSnapshot && sp && spaceColorSnapshot.has(sp.id)) {
    return spaceColorSnapshot.get(sp.id);
  }
  return resolveSpaceColorsLive(sp);
}
function snapshotSpaceColors() {
  if (spaceColorSnapshot || state.isPrivate) return;
  const snap = new Map();
  for (const sp of state.spaces) {
    const pair = resolveSpaceColorsLive(sp);
    if (pair) snap.set(sp.id, pair);
  }
  spaceColorSnapshot = snap;
}
function rubberBand(offset, dimension, constant = 0.45) {
  if (!offset || !dimension) return 0;
  return dimension * (1 - Math.exp(-(Math.abs(offset) * constant) / dimension)) * Math.sign(offset);
}
function blendPayloadKey(payload) {
  if (!payload || payload.clear) return 'CLEAR';
  return `${payload.chrome || ''}|${payload.ink || ''}|${payload.ground || ''}|${payload.artInk || ''}`;
}
function flushChromeBlendIpc() {
  blendRaf = 0;
  if (pendingChromeBlend === null) return;
  const payload = pendingChromeBlend;
  pendingChromeBlend = null;
  const key = blendPayloadKey(payload);
  if (key === lastSentBlendKey) return;
  lastSentBlendKey = key;
  send('ass.chrome.previewChromeBlend', payload);
}
function scheduleChromeBlendIpc(blendOrClear, immediate = false) {
  // Only an active sidebar surface (docked sidebar or compact-hover overlay)
  // drives live Space-swipe color blends; passive collapsed/top bars listen to
  // `ass-theme-blend` instead of competing over IPC. Still allow a trailing
  // `{ clear: true }` if this surface previously sent a live blend before
  // switching modes.
  const isClear = !blendOrClear || Boolean(blendOrClear.clear);
  if (state.chromeMode !== 'sidebar' && body.dataset.compactOverlay !== 'true') {
    if (!isClear || lastSentBlendKey === 'CLEAR') return;
  }
  pendingChromeBlend = blendOrClear;
  if (immediate) {
    if (blendRaf) {
      cancelAnimationFrame(blendRaf);
      blendRaf = 0;
    }
    flushChromeBlendIpc();
    return;
  }
  if (!blendRaf) blendRaf = requestAnimationFrame(flushChromeBlendIpc);
}
function applyLiveColorBlend(fromSpace, toSpace, t, immediateIpc = false) {
  const api = window.assTheme;
  if (!api || typeof api.blendPalettes !== 'function' || typeof api.applyLiveBlend !== 'function') return;
  const fromTheme = resolveSpaceColors(fromSpace);
  const toTheme = resolveSpaceColors(toSpace);
  if (!fromTheme || !toTheme) return;
  if (!isColorBlending && fromTheme.ink === toTheme.ink && fromTheme.ground === toTheme.ground && fromTheme.artInk === toTheme.artInk) return;
  const pal = api.blendPalettes(fromTheme, toTheme, t);
  api.applyLiveBlend(pal);
  document.documentElement.classList.add('is-blending');
  isColorBlending = true;
  clearTimeout(blendClearTimer);
  blendClearTimer = 0;
  scheduleChromeBlendIpc(
    {
      chrome: pal.chrome,
      ink: pal.ink,
      ground: pal.ground,
      artInk: pal.artInk,
      page: pal.page,
      raised: pal.raised,
      muted: pal.muted,
      dark: pal.dark,
    },
    immediateIpc,
  );
}
function applyColorBlendAtPos(posFloat, immediateIpc = false) {
  if (state.isPrivate) return;
  const list = paneSpaces(state);
  if (list.length <= 1) return;
  if (spaceSpring.blend && spaceSpring.blend.toSpace) {
    const { fromSpace, toSpace, startPos } = spaceSpring.blend;
    const span = spaceSpring.target - startPos;
    const t = Math.abs(span) < 0.001 ? 1 : Math.max(0, Math.min(1, (posFloat - startPos) / span));
    applyLiveColorBlend(fromSpace, toSpace, t, immediateIpc);
    return;
  }
  const clamped = Math.max(0, Math.min(list.length - 1, posFloat));
  const lo = Math.floor(clamped);
  const hi = Math.min(list.length - 1, lo + 1);
  const frac = clamped - lo;
  applyLiveColorBlend(list[lo], list[hi], frac, immediateIpc);
}
function clearLiveColorBlend(restoreCanonical = true, immediateIpc = false) {
  clearTimeout(blendClearTimer);
  blendClearTimer = 0;
  spaceColorSnapshot = null;
  const wasBlending = isColorBlending;
  isColorBlending = false;
  canonicalThemeDirty = false;
  scheduleChromeBlendIpc({ clear: true }, immediateIpc);
  const api = window.assTheme;
  if (restoreCanonical && api) {
    if (typeof api.clearLiveBlend === 'function') {
      if (wasBlending || canonicalTheme) api.clearLiveBlend(canonicalTheme);
    } else if (canonicalTheme) {
      api.apply(canonicalTheme);
    }
  } else if (wasBlending) {
    document.documentElement.classList.remove('is-blending');
  }
}
function settleLiveColorBlendAfterSpring() {
  const activeDirectBlend = spaceSpring.blend;
  const previewingDrag = Boolean(drag && drag.active);
  if (!isColorBlending && !activeDirectBlend) {
    spaceColorSnapshot = null;
    if (!previewingDrag && canonicalThemeDirty && canonicalTheme && window.assTheme) {
      canonicalThemeDirty = false;
      window.assTheme.apply(canonicalTheme);
    }
    return;
  }
  // While dragging a tab across Spaces (preview-only), keep the previewed
  // Space's exact OKLab palette locked until drop/cancel — never snap back
  // to the source Space's `canonicalTheme` after 250ms!
  if (previewingDrag) {
    applyColorBlendAtPos(spaceSpring.target, true);
    spaceSpring.blend = null;
    spaceColorSnapshot = null;
    clearTimeout(blendClearTimer);
    blendClearTimer = 0;
    return;
  }
  if (canonicalThemeDirty || !spaceSpring.switchedSpace) {
    spaceSpring.blend = null;
    clearLiveColorBlend(true, true);
    return;
  }
  if (!hasBridge) {
    applyColorBlendAtPos(spaceSpring.target, true);
    spaceSpring.blend = null;
    clearLiveColorBlend(false, true);
    return;
  }
  // Live bridge switched Spaces and spring settled before `ass-theme-changed` arrived:
  // hold the exact target Space palette + `.is-blending` until `ass-theme-changed`
  // arrives or the fallback timer clears it cleanly.
  applyColorBlendAtPos(spaceSpring.target, true);
  spaceSpring.blend = null;
  spaceColorSnapshot = null;
  clearTimeout(blendClearTimer);
  blendClearTimer = setTimeout(() => {
    blendClearTimer = 0;
    if (!nativeSwipe.active && !spaceSpring.raf && !(drag && drag.active)) {
      clearLiveColorBlend(true, true);
    }
  }, 250);
}
const currentSpaceId = () => state.activeSpaceId;

function spaceIndex(id) {
  return Math.max(0, paneSpaces(state).findIndex((s) => s.id === id));
}

const spaceSpring = {
  pos: 0,
  vel: 0,
  target: 0,
  raf: 0,
  lastTs: 0,
  switchedSpace: false,
  blend: null,
};

function renderCarouselAtPos(pos) {
  track.style.transform = `translate3d(${(-pos * 100).toFixed(4)}%, 0, 0)`;
}

function setSpaceStripsSwiping(on) {
  spaceStrip.classList.toggle('is-swiping', on);
  if (spaceDots) spaceDots.classList.toggle('is-swiping', on);
}

function positionStripAtFloat(posFloat) {
  const count = state.spaces.length;
  if (!count) return;
  if (count === 1) {
    updateSpaceStripSwipe(0, 0, 0);
    return;
  }
  if (posFloat < 0) {
    updateSpaceStripSwipe(0, 1, Math.max(-0.08, posFloat));
    return;
  }
  if (posFloat > count - 1) {
    updateSpaceStripSwipe(count - 2, count - 1, Math.min(1.08, 1 + (posFloat - (count - 1))));
    return;
  }
  const lo = Math.floor(posFloat);
  const hi = Math.min(count - 1, lo + 1);
  const frac = posFloat - lo;
  updateSpaceStripSwipe(lo, hi, frac);
}

function stopSpaceSpring() {
  if (spaceSpring.raf) {
    cancelAnimationFrame(spaceSpring.raf);
    spaceSpring.raf = 0;
  }
}

function flushAfterSwipeNoSpring() {
  invalidateSpaceStripSwipeCache();
  if (!nativeSwipe.active && !spaceSpring.raf && canonicalThemeDirty && canonicalTheme && window.assTheme) {
    canonicalThemeDirty = false;
    clearLiveColorBlend(true, true);
  }
  flushPendingState();
}

function stepSpaceSpring(now) {
  const dt = Math.max(0.001, Math.min(0.032, (now - spaceSpring.lastTs) / 1000));
  spaceSpring.lastTs = now;
  const disp = spaceSpring.pos - spaceSpring.target;
  if (Math.abs(disp) <= 0.0008 && Math.abs(spaceSpring.vel) <= 0.005) {
    spaceSpring.pos = spaceSpring.target;
    spaceSpring.vel = 0;
    spaceSpring.raf = 0;
    track.classList.remove('is-swiping');
    setSpaceStripsSwiping(false);
    invalidateSpaceStripSwipeCache();
    renderCarouselAtPos(spaceSpring.pos);
    syncSpaceStrip(false);
    settleLiveColorBlendAfterSpring();
    spaceSpring.switchedSpace = false;
    flushPendingState();
    return;
  }
  const accel =
    (-SPACE_SPRING_STIFFNESS * disp - SPACE_SPRING_DAMPING * spaceSpring.vel) /
    SPACE_SPRING_MASS;
  spaceSpring.vel += accel * dt;
  spaceSpring.pos += spaceSpring.vel * dt;
  renderCarouselAtPos(spaceSpring.pos);
  positionStripAtFloat(spaceSpring.pos);
  applyColorBlendAtPos(spaceSpring.pos, false);
  spaceSpring.raf = requestAnimationFrame(stepSpaceSpring);
}

function animateSpaceSpringTo(targetIdx, initialVel = 0, switchedSpace = false, directBlend = null) {
  spaceSpring.target = targetIdx;
  spaceSpring.switchedSpace = Boolean(switchedSpace);
  spaceSpring.blend = directBlend;
  if (reducedMotion.matches || document.hidden) {
    stopSpaceSpring();
    spaceSpring.pos = targetIdx;
    spaceSpring.vel = 0;
    spaceSpring.blend = null;
    track.classList.remove('is-swiping');
    setSpaceStripsSwiping(false);
    invalidateSpaceStripSwipeCache();
    renderCarouselAtPos(targetIdx);
    syncSpaceStrip(false);
    clearLiveColorBlend(true, true);
    spaceSpring.switchedSpace = false;
    flushPendingState();
    return;
  }
  snapshotSpaceColors();
  prepareSpaceStripSwipeCache();
  // When a Space switch starts directly (e.g. clicking a Space icon in the
  // compact-hover overlay rather than dragging first), publish the initial
  // blend frame synchronously before `ass.chrome.selectSpace` so `.hbar` and
  // Start Page enter blend-hold mode before `ass-theme-changed` arrives.
  if (switchedSpace && !isColorBlending) {
    applyColorBlendAtPos(spaceSpring.pos, true);
  }
  spaceSpring.vel = Math.max(-5.2, Math.min(5.2, initialVel));
  track.classList.add('is-swiping');
  setSpaceStripsSwiping(true);
  if (!spaceSpring.raf) {
    spaceSpring.lastTs = performance.now();
    spaceSpring.raf = requestAnimationFrame(stepSpaceSpring);
  }
}

function alignCarousel(smooth, initialVel = null, switchedSpace = false, directBlend = null) {
  const i = spaceIndex(state.activeSpaceId);
  if (!smooth || reducedMotion.matches) {
    stopSpaceSpring();
    spaceSpring.pos = i;
    spaceSpring.target = i;
    spaceSpring.vel = 0;
    spaceSpring.switchedSpace = false;
    spaceSpring.blend = null;
    track.classList.remove('is-swiping');
    setSpaceStripsSwiping(false);
    invalidateSpaceStripSwipeCache();
    track.classList.add('is-instant');
    renderCarouselAtPos(i);
    syncSpaceStrip(false);
    void track.offsetWidth;
    track.classList.remove('is-instant');
    if (!nativeSwipe.active && !externalBlendActive) {
      if (drag && drag.active) {
        applyColorBlendAtPos(i, true);
      } else {
        if (canonicalThemeDirty || isColorBlending) {
          clearLiveColorBlend(true, true);
        }
        flushPendingState();
      }
    }
    return;
  }
  track.classList.remove('is-instant');
  animateSpaceSpringTo(i, initialVel !== null ? initialVel : spaceSpring.vel, switchedSpace, directBlend);
}

function unlockWheelSwipe() {
  clearTimeout(wheelSwipe.lockTimer);
  wheelSwipe.lockTimer = 0;
  wheelSwipe.phase = 'idle';
  wheelSwipe.accX = 0;
}

function resetWheelSwipePreview() {
  clearTimeout(wheelSwipe.idleTimer);
  wheelSwipe.idleTimer = 0;
  if (wheelSwipe.phase === 'locked') return;
  wheelSwipe.phase = 'idle';
  wheelSwipe.accX = 0;
  track.classList.remove('is-swiping');
  if (!spaceSpring.raf && !nativeSwipe.active) {
    renderCarouselAtPos(spaceIndex(state.activeSpaceId));
  }
}

function commitWheelSwipe(dir) {
  clearTimeout(wheelSwipe.idleTimer);
  wheelSwipe.idleTimer = 0;
  wheelSwipe.accX = 0;
  wheelSwipe.phase = 'locked';
  wheelSwipe.commitTs = performance.now();
  clearTimeout(wheelSwipe.lockTimer);
  wheelSwipe.lockTimer = setTimeout(unlockWheelSwipe, WHEEL_LATCH_MIN_MS);
  track.classList.remove('is-swiping');

  const list = paneSpaces(state);
  const curIdx = spaceIndex(state.activeSpaceId);
  if (curIdx === 0 && dir === -1 && !state.isPrivate) {
    alignCarousel(false);
    send('ass.chrome.openPage', { page: 'library', query: 'tab=spaces&fromSwipe=1' });
    return;
  }
  const target = list[curIdx + dir];
  if (target) {
    requestSpace(target.id, true);
  } else {
    renderCarouselAtPos(curIdx);
  }
}

function requestSpace(id, slide = true, initialVel = null, previewOnly = false) {
  const targetSpace = spaceById(id);
  if (!targetSpace) return;
  const isDragPreview = Boolean(previewOnly || (drag && drag.active));
  if (id === state.activeSpaceId) {
    alignCarousel(slide, initialVel, false);
    return;
  }
  const fromSpace = spaceById(state.activeSpaceId);
  const fromIdx = spaceIndex(state.activeSpaceId);
  const startPos = spaceSpring.raf || nativeSwipe.active ? spaceSpring.pos : fromIdx;
  snapshotSpaceColors();
  clearTimeout(pendingSpace && pendingSpace.timer);
  if (!isDragPreview) {
    pendingSpace = {
      id,
      timer: setTimeout(() => {
        pendingSpace = null;
        if (lastPushed && lastPushed.activeSpaceId !== state.activeSpaceId) {
          if (isRenderDeferred()) pendingState = lastPushed;
          else render(lastPushed);
        }
      }, PENDING_SPACE_MS),
    };
  }
  state = { ...state, activeSpaceId: id };
  lastJson = '';
  const isSidebarSurface = state.chromeMode === 'sidebar' || body.dataset.compactOverlay === 'true';
  const slideCarousel = Boolean(slide && isSidebarSurface);
  const targetIdx = spaceIndex(id);
  const directBlend = slideCarousel && initialVel === null && fromSpace && Math.abs(targetIdx - startPos) > 1.05
    ? { fromSpace, toSpace: targetSpace, startPos }
    : null;
  alignCarousel(slideCarousel, slideCarousel ? initialVel : null, slideCarousel, directBlend);
  renderSpaceSwitchers(slide);
  if (!isDragPreview) {
    send('ass.chrome.selectSpace', { id });
  }
}

function handleDiscreteWheel(dx) {
  if (wheelSwipe.phase === 'locked') {
    clearTimeout(wheelSwipe.lockTimer);
    const remain = Math.max(0, wheelSwipe.commitTs + WHEEL_LATCH_MIN_MS - performance.now());
    wheelSwipe.lockTimer = setTimeout(unlockWheelSwipe, Math.max(WHEEL_LATCH_QUIET_MS, remain));
    return;
  }

  wheelSwipe.accX += dx * (swipeSens() / DEFAULT_SWIPE_SENS);
  clearTimeout(wheelSwipe.idleTimer);
  wheelSwipe.idleTimer = setTimeout(resetWheelSwipePreview, WHEEL_IDLE_RESET_MS);

  if (wheelSwipe.phase === 'idle' && Math.abs(wheelSwipe.accX) >= WHEEL_START_PX) {
    wheelSwipe.phase = 'swiping';
    track.classList.add('is-swiping');
  }

  if (wheelSwipe.phase === 'swiping') {
    const list = paneSpaces(state);
    const curIdx = spaceIndex(state.activeSpaceId);
    let dragPx = -wheelSwipe.accX;
    if (curIdx === 0 && wheelSwipe.accX < 0) {
      dragPx = Math.min(54, -wheelSwipe.accX * 0.65);
    } else if (curIdx >= list.length - 1 && wheelSwipe.accX > 0) {
      dragPx = Math.max(-28, -wheelSwipe.accX * 0.3);
    } else {
      dragPx = Math.max(-WHEEL_PREVIEW_MAX_PX, Math.min(WHEEL_PREVIEW_MAX_PX, dragPx));
    }
    track.style.transform = `translate3d(calc(${-curIdx * 100}% + ${Math.round(dragPx)}px), 0, 0)`;

    if (Math.abs(wheelSwipe.accX) >= WHEEL_COMMIT_PX) {
      commitWheelSwipe(wheelSwipe.accX > 0 ? 1 : -1);
    }
  }
}

function isPointInCarousel(x, y) {
  const r = carousel.getBoundingClientRect();
  return r.width > 0 && r.height > 0 && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

function onNativeWheelPhase(ev) {
  if (!ev || body.dataset.mode !== 'sidebar' || isSpaceReordering()) return;
  nativeSwipe.lastNativeTs = performance.now();

  if (ev.phase === 'lib_progress') {
    const libBtn = $('[data-open-library]');
    if (libBtn) libBtn.dataset.swipeTarget = String(Number(ev.progress) > 0.05);
    return;
  }

  // Strictly ignore macOS momentum tail: 1 finger gesture = at most 1 Space,
  // zero inertia bleed, zero artificial cooldown blocking your next gesture.
  if (ev.momentumPhase && ev.momentumPhase !== 'none') {
    return;
  }

  const phase = ev.phase || 'none';
  if (phase === 'may_begin') {
    // Finger contact only: never lock, never skip hit-testing, never arm timers.
    return;
  }

  const dx = Number(ev.dx) || 0;
  const dy = Number(ev.dy) || 0;
  const ts = Number(ev.ts) || performance.now();
  const hasNativeRaw = Number.isFinite(ev.rawX);
  const hasNativeVel = Number.isFinite(ev.velX);
  const stripW = Math.max(180, carousel.clientWidth || 256);
  const list = paneSpaces(state);
  const curIdx = spaceIndex(state.activeSpaceId);
  const maxIdx = Math.max(0, list.length - 1);

  if (phase === 'began') {
    if (!hasNativeRaw && !isPointInCarousel(Number(ev.x) || 0, Number(ev.y) || 0)) {
      nativeSwipe.active = false;
      nativeSwipe.mode = 'vertical';
      flushAfterSwipeNoSpring();
      return;
    }
    const midSpring = Boolean(spaceSpring.raf || Math.abs(spaceSpring.pos - curIdx) > 0.002);
    stopSpaceSpring();
    spaceSpring.blend = null;
    clearTimeout(blendClearTimer);
    blendClearTimer = 0;
    snapshotSpaceColors();
    prepareSpaceStripSwipeCache();
    nativeSwipe.active = true;
    nativeSwipe.basePos = midSpring ? Math.max(-0.5, Math.min(maxIdx + 0.5, spaceSpring.pos)) : null;
    resetWheelSwipePreview();
    unlockWheelSwipe();
    nativeSwipe.mode = hasNativeRaw ? 'spaces' : 'undecided';
    nativeSwipe.rawX = hasNativeRaw ? Number(ev.rawX) : 0;
    nativeSwipe.rawY = 0;
    nativeSwipe.velX = hasNativeVel ? Number(ev.velX) : 0;
    nativeSwipe.lastTs = ts;
    nativeSwipe.changedCount = 0;
    nativeSwipe.libraryStarted = false;
    if (hasNativeRaw) {
      track.classList.add('is-swiping');
      setSpaceStripsSwiping(true);
    }
  }

  if (!nativeSwipe.active) return;

  if (phase === 'began' || phase === 'changed' || phase === 'stationary') {
    const dtMs = ts - nativeSwipe.lastTs;
    nativeSwipe.lastTs = ts;
    if (hasNativeRaw) {
      nativeSwipe.rawX = Number(ev.rawX);
    } else {
      nativeSwipe.rawX += dx;
      nativeSwipe.rawY += dy;
    }
    if (hasNativeVel) {
      nativeSwipe.velX = Number(ev.velX);
      if (phase === 'changed') nativeSwipe.changedCount += 1;
    } else if (phase === 'changed') {
      nativeSwipe.changedCount += 1;
      if (dx !== 0 && nativeSwipe.velX !== 0 && Math.sign(dx) !== Math.sign(nativeSwipe.velX)) {
        nativeSwipe.velX = 0;
      }
      const dtSec = Math.max(0.008, Math.min(0.08, Math.max(dtMs, 8) / 1000));
      nativeSwipe.velX = nativeSwipe.velX * 0.55 + (dx / dtSec) * 0.45;
    }

    if (nativeSwipe.mode === 'undecided') {
      if (Math.hypot(nativeSwipe.rawX, nativeSwipe.rawY) < 4) return;
      if (Math.abs(nativeSwipe.rawY) > Math.abs(nativeSwipe.rawX) * 1.1) {
        nativeSwipe.mode = 'vertical';
        return;
      }
      if (curIdx === 0 && nativeSwipe.rawX < 0 && !state.isPrivate) {
        nativeSwipe.mode = 'library';
        nativeSwipe.libraryStarted = true;
        send('ass.chrome.librarySwipe', { action: 'start', progress: 0, velocity: 0 });
      } else {
        nativeSwipe.mode = 'spaces';
        track.classList.add('is-swiping');
        setSpaceStripsSwiping(true);
      }
    }

    if (nativeSwipe.mode === 'vertical') return;

    if (nativeSwipe.mode === 'library') {
      const libProgress = -nativeSwipe.rawX / (stripW * 0.85);
      send('ass.chrome.librarySwipe', {
        action: 'progress',
        progress: libProgress,
        velocity: 0,
      });
      return;
    }

    // Legacy JS-only fallback handoff into Library when AssWheelMonitorMac didn't claim it.
    if (!hasNativeRaw && curIdx === 0 && nativeSwipe.rawX < -4 && !state.isPrivate) {
      track.classList.remove('is-swiping');
      setSpaceStripsSwiping(false);
      nativeSwipe.basePos = null;
      spaceSpring.pos = curIdx;
      spaceSpring.target = curIdx;
      renderCarouselAtPos(curIdx);
      clearLiveColorBlend(true);
      syncSpaceStrip(false);
      nativeSwipe.mode = 'library';
      nativeSwipe.libraryStarted = true;
      send('ass.chrome.librarySwipe', { action: 'start', progress: 0, velocity: 0 });
      send('ass.chrome.librarySwipe', {
        action: 'progress',
        progress: -nativeSwipe.rawX / (stripW * 0.85),
        velocity: 0,
      });
      return;
    }

    const anchorPos = nativeSwipe.basePos !== null ? nativeSwipe.basePos : curIdx;
    const rawPos = anchorPos + (nativeSwipe.rawX * swipeSens()) / stripW;
    let clampedPos = rawPos;
    if (rawPos < 0) {
      clampedPos = rubberBand(rawPos * stripW, RUBBER_MAX_PX, RUBBER_STRENGTH) / stripW;
    } else if (rawPos > maxIdx) {
      clampedPos = maxIdx + rubberBand((rawPos - maxIdx) * stripW, RUBBER_MAX_PX, RUBBER_STRENGTH) / stripW;
    } else {
      const loClamp = nativeSwipe.basePos !== null
        ? Math.max(0, Math.min(anchorPos, curIdx) - 1)
        : Math.max(0, curIdx - 1);
      const hiClamp = nativeSwipe.basePos !== null
        ? Math.min(maxIdx, Math.max(anchorPos, curIdx) + 1)
        : Math.min(maxIdx, curIdx + 1);
      clampedPos = Math.max(loClamp, Math.min(hiClamp, rawPos));
    }
    spaceSpring.pos = clampedPos;
    spaceSpring.target = spaceSpring.pos;
    spaceSpring.vel = 0;
    renderCarouselAtPos(spaceSpring.pos);

    // Live OKLab per-Space color blend bridge + 1:1 bottom Space icon strip tracking.
    applyColorBlendAtPos(spaceSpring.pos, false);
    positionStripAtFloat(spaceSpring.pos);
    return;
  }

  if (phase === 'ended' || phase === 'cancelled') {
    const mode = nativeSwipe.mode;
    const basePos = nativeSwipe.basePos;
    const finalRawX = hasNativeRaw ? Number(ev.rawX) : nativeSwipe.rawX;
    const idleMs = ts - nativeSwipe.lastTs;
    const finalVelX = phase === 'cancelled'
      ? 0
      : (hasNativeVel ? Number(ev.velX) : (idleMs > 60 ? 0 : nativeSwipe.velX));
    const wasZeroDurationPulse =
      !hasNativeRaw && phase === 'ended' && nativeSwipe.changedCount === 0 && Math.abs(idleMs) < 1;
    nativeSwipe.active = false;
    nativeSwipe.mode = 'undecided';
    nativeSwipe.rawX = 0;
    nativeSwipe.rawY = 0;
    nativeSwipe.velX = 0;
    nativeSwipe.changedCount = 0;
    nativeSwipe.basePos = null;

    if (wasZeroDurationPulse && (mode === 'spaces' || mode === 'library')) {
      track.classList.remove('is-swiping');
      setSpaceStripsSwiping(false);
      if (mode === 'library' && nativeSwipe.libraryStarted) {
        nativeSwipe.libraryStarted = false;
        send('ass.chrome.librarySwipe', { action: 'cancel', progress: 0, velocity: 0 });
      }
      clearLiveColorBlend(true);
      syncSpaceStrip(false);
      handleDiscreteWheel(finalRawX);
      if (!spaceSpring.raf) flushAfterSwipeNoSpring();
      return;
    }

    if (mode === 'library' && nativeSwipe.libraryStarted) {
      nativeSwipe.libraryStarted = false;
      const libProgress = -finalRawX / (stripW * 0.85);
      const libVel = -finalVelX / (stripW * 0.85);
      send('ass.chrome.librarySwipe', {
        action: phase === 'cancelled' ? 'cancel' : 'end',
        progress: libProgress,
        velocity: libVel,
      });
      flushAfterSwipeNoSpring();
      return;
    }

    if (mode === 'spaces') {
      const sens = swipeSens();
      const effRawX = finalRawX * sens;
      const effVelX = finalVelX * sens;
      const amount = Math.max(-1, Math.min(1, effRawX / stripW));
      const velNorm = Math.max(-6, Math.min(6, effVelX / stripW));
      const score = phase === 'cancelled' ? 0 : (amount + velNorm * SWIPE_VELOCITY_WEIGHT);
      const canPrev = curIdx > 0;
      const canNext = curIdx < maxIdx;
      let dir = 0;
      if (basePos !== null) {
        const projected = Math.max(0, Math.min(maxIdx, spaceSpring.pos + (phase === 'cancelled' ? 0 : velNorm * SWIPE_VELOCITY_WEIGHT * 0.6)));
        const loIdx = Math.max(0, Math.min(Math.floor(basePos), curIdx - 1));
        const hiIdx = Math.min(maxIdx, Math.max(Math.ceil(basePos), curIdx + 1));
        const targetIdx = Math.max(loIdx, Math.min(hiIdx, Math.round(projected)));
        dir = targetIdx - curIdx;
      } else if (effRawX > 0 && score >= SWIPE_SUCCESS_THRESHOLD && canNext) {
        dir = 1;
      } else if (effRawX < 0 && score <= -SWIPE_SUCCESS_THRESHOLD && canPrev) {
        dir = -1;
      }

      const nextIdx = Math.max(0, Math.min(maxIdx, curIdx + dir));
      const hittingStartRubber = (dir === 0 && !canPrev && velNorm < 0) || (spaceSpring.pos < 0 && velNorm < 0);
      const hittingEndRubber = (dir === 0 && !canNext && velNorm > 0) || (spaceSpring.pos > maxIdx && velNorm > 0);
      const releaseVel = (hittingStartRubber || hittingEndRubber)
        ? velNorm * 0.25
        : velNorm;

      if (dir !== 0 && list[nextIdx]) {
        requestSpace(list[nextIdx].id, true, releaseVel);
        if (drag && drag.active) updatePointerDrag(drag);
      } else {
        alignCarousel(true, releaseVel, false);
      }
      if (!spaceSpring.raf) flushAfterSwipeNoSpring();
      return;
    }
    if (!spaceSpring.raf) flushAfterSwipeNoSpring();
  }
}

carousel.addEventListener('wheel', (e) => {
  if (body.dataset.mode !== 'sidebar' || isSpaceReordering()) return;
  // When native macOS wheel phases are driving this gesture, suppress DOM
  // horizontal/diagonal scroll drift and let onNativeWheelPhase own physics.
  if (nativeSwipe.active || performance.now() - nativeSwipe.lastNativeTs < 400) {
    if (nativeSwipe.active && (nativeSwipe.mode === 'spaces' || nativeSwipe.mode === 'library')) {
      e.preventDefault();
    } else if (Math.abs(e.deltaX) > Math.abs(e.deltaY) * 0.9 && Math.abs(e.deltaX) > 4) {
      e.preventDefault();
    }
    return;
  }
  if (e.momentumPhase && e.momentumPhase !== 'none') return;

  // Fallback for discrete mouse tilt-wheels & synthetic CDP wheel events.
  const dx = e.deltaX;
  const dy = e.deltaY;
  if (Math.abs(dy) > Math.abs(dx) * 1.25) {
    if (wheelSwipe.phase === 'swiping' && Math.abs(dy) > 8) resetWheelSwipePreview();
    return;
  }
  if (Math.abs(dx) < 4 && wheelSwipe.phase !== 'swiping') return;
  e.preventDefault();
  handleDiscreteWheel(dx);
}, { passive: false });

let lastCarouselWidth = 0;
observeResizeRaf(carousel, () => {
  const w = carousel.clientWidth;
  if (w > 0) {
    if (w !== lastCarouselWidth) {
      lastCarouselWidth = w;
      alignCarousel(false);
      for (const gridEl of $$('.pinned-grid', track)) {
        if (!gridEl.hidden) {
          const prevCols = Number(gridEl.dataset.cols) || 0;
          const nextCols = pinColsForWidth(gridEl.clientWidth || Math.max(0, w - 20));
          if (prevCols !== nextCols) {
            layoutPinnedGrid(gridEl, prevCols > 0, drag && drag.active ? drag.item : null);
          }
        }
      }
    }
    return;
  }
  lastCarouselWidth = 0;
  resetWheelSwipePreview();
  unlockWheelSwipe();
});

function attachSpaceStrip({ strip, indicatorClass, btnClass }) {
  const btnSel = `.${btnClass}`;
  const indicator = el('span', indicatorClass);
  indicator.setAttribute('aria-hidden', 'true');
  strip.append(indicator);
  let swipeCache = null;

  const applyOverflowFlags = (scrollLeftVal, maxScrollVal) => {
    const leftStr = String(maxScrollVal > 2 && scrollLeftVal > 2);
    const rightStr = String(maxScrollVal > 2 && scrollLeftVal < maxScrollVal - 2);
    if (strip.dataset.overflowLeft !== leftStr) strip.dataset.overflowLeft = leftStr;
    if (strip.dataset.overflowRight !== rightStr) strip.dataset.overflowRight = rightStr;
  };

  const updateOverflow = () => {
    if (swipeCache && (nativeSwipe.active || spaceSpring.raf)) {
      applyOverflowFlags(swipeCache.lastScroll, swipeCache.maxScroll);
      return;
    }
    const maxScroll = Math.max(0, strip.scrollWidth - strip.clientWidth);
    applyOverflowFlags(strip.scrollLeft, maxScroll);
  };

  const centerScrollForBtn = (btn) => {
    if (!btn) return 0;
    const maxScroll = Math.max(0, strip.scrollWidth - strip.clientWidth);
    if (maxScroll <= 0) return 0;
    const ideal = btn.offsetLeft + btn.offsetWidth / 2 - strip.clientWidth / 2;
    return Math.max(0, Math.min(maxScroll, ideal));
  };

  const captureSwipeCache = () => {
    const btns = $$(btnSel, strip);
    const clientW = strip.clientWidth;
    const scrollW = strip.scrollWidth;
    const maxScroll = Math.max(0, scrollW - clientW);
    const slots = btns.map((b) => {
      const left = b.offsetLeft;
      const ideal = left + b.offsetWidth / 2 - clientW / 2;
      const centerScroll = maxScroll <= 0 ? 0 : Math.max(0, Math.min(maxScroll, ideal));
      return { left, centerScroll };
    });
    return { slots, maxScroll, lastScroll: strip.scrollLeft };
  };

  const prepareSwipeCache = () => {
    swipeCache = captureSwipeCache();
  };

  const invalidateSwipeCache = () => {
    swipeCache = null;
  };

  const sync = (smooth) => {
    swipeCache = null;
    const btns = $$(btnSel, strip);
    if (!btns.length) {
      indicator.style.opacity = '0';
      updateOverflow();
      return;
    }
    const active = btns.find((b) => b.getAttribute('aria-selected') === 'true') || btns[0];
    indicator.style.opacity = '1';
    if (!smooth || reducedMotion.matches) {
      strip.classList.add('is-instant');
      indicator.style.setProperty('--indicator-x', `${active.offsetLeft}px`);
      void indicator.offsetWidth;
      strip.classList.remove('is-instant');
    } else {
      strip.classList.remove('is-instant');
      indicator.style.setProperty('--indicator-x', `${active.offsetLeft}px`);
    }
    const targetLeft = centerScrollForBtn(active);
    if (Math.abs(strip.scrollLeft - targetLeft) > 1) {
      if (smooth && !reducedMotion.matches) {
        strip.scrollTo({ left: targetLeft, behavior: 'smooth' });
      } else {
        strip.scrollLeft = targetLeft;
      }
    }
    updateOverflow();
  };

  const swipe = (fromIdx, toIdx, t) => {
    const cache = swipeCache || (swipeCache = captureSwipeCache());
    const fromSlot = cache.slots[fromIdx];
    const toSlot = cache.slots[toIdx] || fromSlot;
    if (!fromSlot || !toSlot) return;
    const k = fromIdx === toIdx ? 0 : Math.max(-0.08, Math.min(1.08, t));
    const x = fromSlot.left + (toSlot.left - fromSlot.left) * k;
    if (indicator.style.opacity !== '1') indicator.style.opacity = '1';
    indicator.style.setProperty('--indicator-x', `${x.toFixed(1)}px`);
    if (cache.maxScroll > 0) {
      const targetScroll = fromSlot.centerScroll + (toSlot.centerScroll - fromSlot.centerScroll) * k;
      const clampedScroll = Math.max(0, Math.min(cache.maxScroll, targetScroll));
      if (Math.abs(cache.lastScroll - clampedScroll) >= 0.5) {
        cache.lastScroll = clampedScroll;
        strip.scrollLeft = clampedScroll;
      }
      applyOverflowFlags(clampedScroll, cache.maxScroll);
    } else {
      applyOverflowFlags(0, 0);
    }
  };

  strip.addEventListener('scroll', updateOverflow, { passive: true });
  strip.addEventListener('mouseover', (e) => {
    if (drag || nativeSwipe.active || isSpaceReordering() || wheelSwipe.phase === 'swiping' || spaceSpring.raf) return;
    const btn = e.target.closest && e.target.closest(btnSel);
    if (btn && strip.scrollWidth > strip.clientWidth + 2) {
      btn.scrollIntoView({ behavior: reducedMotion.matches ? 'auto' : 'smooth', inline: 'nearest', block: 'nearest' });
    }
  });
  observeResizeRaf(strip, () => {
    if (nativeSwipe.active || spaceSpring.raf) {
      swipeCache = captureSwipeCache();
      applyOverflowFlags(swipeCache.lastScroll, swipeCache.maxScroll);
    } else if (!isSpaceReordering()) {
      swipeCache = null;
      sync(false);
    } else {
      swipeCache = null;
      updateOverflow();
    }
  });

  strip.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 || state.isPrivate || state.spaces.length <= 1 || drag || nativeSwipe.active) return;
    if (spaceReorder && spaceReorder.settling && typeof spaceReorder.completeSettle === 'function') {
      spaceReorder.completeSettle();
    }
    const btn = e.target.closest && e.target.closest(btnSel);
    if (!btn || !strip.contains(btn) || !btn._d) return;
    const btns = $$(btnSel, strip);
    const origIdx = btns.indexOf(btn);
    if (origIdx < 0 || btns.length < 2) return;
    const activeBtn = btns.find((b) => b.getAttribute('aria-selected') === 'true') || null;
    spaceReorder = {
      ctrl,
      strip,
      indicator,
      btnSel,
      btn,
      pointerId: e.pointerId,
      startX: e.clientX,
      lastClientX: e.clientX,
      startScrollLeft: strip.scrollLeft,
      scrollRaf: 0,
      lastScrollTs: 0,
      active: false,
      settling: false,
      settled: false,
      settleTimer: 0,
      completeSettle: null,
      btns,
      origIdx,
      curIdx: origIdx,
      origLeft: btn.offsetLeft,
      lastTotalDx: 0,
      slotLefts: [],
      slotContentCenters: [],
      activeBtn,
      isDraggingActive: btn === activeBtn,
    };
  });

  strip.addEventListener('pointermove', (e) => {
    const r = spaceReorder;
    if (!r || r.strip !== strip || r.settling || e.pointerId !== r.pointerId) return;
    r.lastClientX = e.clientX;
    const rawDx = e.clientX - r.startX;
    if (!r.active) {
      if (Math.abs(rawDx) <= 5) return;
      r.active = true;
      try {
        strip.setPointerCapture(r.pointerId);
      } catch {}
      r.startScrollLeft = strip.scrollLeft;
      r.slotLefts = r.btns.map((b) => b.offsetLeft);
      r.slotContentCenters = r.btns.map((b) => b.offsetLeft + b.offsetWidth / 2);
      r.origLeft = r.btn.offsetLeft;
      strip.classList.add('is-reordering');
      if (r.isDraggingActive) strip.classList.add('is-reordering-active');
      r.btn.classList.add('is-dragging-space');
      resetWheelSwipePreview();
    }
    updateSpaceReorderDrag(r);
    syncSpaceReorderAutoScroll(r);
  });

  strip.addEventListener('pointerup', (e) => {
    if (spaceReorder && spaceReorder.strip === strip && e.pointerId === spaceReorder.pointerId) finishSpaceReorder(true);
  });
  strip.addEventListener('pointercancel', (e) => {
    if (spaceReorder && spaceReorder.strip === strip && e.pointerId === spaceReorder.pointerId) finishSpaceReorder(false);
  });
  strip.addEventListener('lostpointercapture', (e) => {
    if (spaceReorder && spaceReorder.strip === strip && e.target === strip && e.pointerId === spaceReorder.pointerId) finishSpaceReorder(false);
  });

  const ctrl = {
    strip,
    indicator,
    btnSel,
    updateOverflow,
    sync,
    swipe,
    prepareSwipeCache,
    invalidateSwipeCache,
  };
  return ctrl;
}

spaceCtrls = [
  attachSpaceStrip({ strip: spaceStrip, indicatorClass: 'space-strip-indicator', btnClass: 'space-strip-btn' }),
  ...(spaceDots ? [attachSpaceStrip({ strip: spaceDots, indicatorClass: 'space-dots-indicator', btnClass: 'space-dot-btn' })] : []),
];

function syncSpaceStrip(smooth) {
  for (const c of spaceCtrls) c.sync(smooth);
}

function updateSpaceStripSwipe(fromIdx, toIdx, t) {
  for (const c of spaceCtrls) c.swipe(fromIdx, toIdx, t);
}

function prepareSpaceStripSwipeCache() {
  for (const c of spaceCtrls) c.prepareSwipeCache();
}

function invalidateSpaceStripSwipeCache() {
  for (const c of spaceCtrls) c.invalidateSwipeCache();
}

// ---- Space strip horizontal drag-to-reorder (real FLIP + release glide) ----
function flipMoveSpaceButton(r, targetIdx) {
  const siblings = $$(r.btnSel, r.strip).filter((b) => b !== r.btn);
  const firstRects = new Map();
  for (const b of siblings) {
    firstRects.set(b, b.getBoundingClientRect().left);
  }
  const beforeNode = siblings[targetIdx] || null;
  if (beforeNode) r.strip.insertBefore(r.btn, beforeNode);
  else r.strip.append(r.btn);
  r.curIdx = targetIdx;

  if (reducedMotion.matches || document.hidden) {
    for (const b of siblings) {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
    return;
  }

  const animated = [];
  for (const b of siblings) {
    const firstLeft = firstRects.get(b);
    b.style.transition = 'none';
    b.style.transform = 'none';
    const lastLeft = b.getBoundingClientRect().left;
    const deltaX = firstLeft - lastLeft;
    if (Math.abs(deltaX) > 0.5) {
      b.style.transform = `translate3d(${deltaX.toFixed(2)}px, 0, 0)`;
      animated.push(b);
    } else {
      b.style.removeProperty('transition');
      b.style.removeProperty('transform');
    }
  }
  if (animated.length) {
    void r.strip.offsetWidth;
    for (const b of animated) {
      b.style.removeProperty('transition');
      b.style.transform = 'translate3d(0px, 0, 0)';
    }
  }
}

function updateSpaceReorderDrag(r) {
  if (!r || !r.active) return;
  const rawDx = (r.lastClientX - r.startX) + (r.strip.scrollLeft - r.startScrollLeft);
  const minDx = r.slotLefts[0] - r.origLeft - 4;
  const maxDx = r.slotLefts[r.slotLefts.length - 1] - r.origLeft + 4;
  const totalDx = Math.max(minDx, Math.min(maxDx, rawDx));
  r.lastTotalDx = totalDx;

  const curCenter = r.slotContentCenters[r.origIdx] + totalDx;
  let targetIdx = r.curIdx;
  let bestDist = Infinity;
  for (let i = 0; i < r.slotContentCenters.length; i += 1) {
    const dist = Math.abs(curCenter - r.slotContentCenters[i]);
    if (dist < bestDist) {
      bestDist = dist;
      targetIdx = i;
    }
  }
  if (targetIdx !== r.curIdx) {
    flipMoveSpaceButton(r, targetIdx);
  }

  const localDx = (r.origLeft + totalDx) - r.btn.offsetLeft;
  r.btn.style.setProperty('--drag-x', `${localDx.toFixed(2)}px`);

  if (r.isDraggingActive) {
    r.indicator.style.setProperty('--indicator-x', `${(r.origLeft + totalDx).toFixed(2)}px`);
  } else if (r.activeBtn) {
    r.indicator.style.setProperty('--indicator-x', `${r.activeBtn.offsetLeft}px`);
  }
}

function stepSpaceReorderAutoScroll(now) {
  const r = spaceReorder;
  if (!r || !r.active || r.settling) {
    if (r) r.scrollRaf = 0;
    return;
  }
  const maxScroll = Math.max(0, r.strip.scrollWidth - r.strip.clientWidth);
  if (maxScroll <= 1) {
    r.scrollRaf = 0;
    return;
  }
  const rect = r.strip.getBoundingClientRect();
  const edge = Math.min(24, rect.width * 0.22);
  let speed = 0;
  if (r.lastClientX < rect.left + edge && r.strip.scrollLeft > 0) {
    const t = Math.max(0, Math.min(1, (rect.left + edge - r.lastClientX) / edge));
    speed = -180 * (0.25 + 0.75 * t);
  } else if (r.lastClientX > rect.right - edge && r.strip.scrollLeft < maxScroll) {
    const t = Math.max(0, Math.min(1, (r.lastClientX - (rect.right - edge)) / edge));
    speed = 180 * (0.25 + 0.75 * t);
  }
  if (!speed) {
    r.scrollRaf = 0;
    return;
  }
  const dt = r.lastScrollTs ? Math.min(0.05, Math.max(0.004, (now - r.lastScrollTs) / 1000)) : 0.016;
  r.lastScrollTs = now;
  const prev = r.strip.scrollLeft;
  r.strip.scrollLeft = Math.max(0, Math.min(maxScroll, prev + speed * dt));
  if (r.strip.scrollLeft !== prev) {
    r.ctrl.updateOverflow();
    updateSpaceReorderDrag(r);
  }
  if (
    (speed < 0 && r.strip.scrollLeft > 0)
    || (speed > 0 && r.strip.scrollLeft < maxScroll)
  ) {
    r.scrollRaf = requestAnimationFrame(stepSpaceReorderAutoScroll);
  } else {
    r.scrollRaf = 0;
  }
}

function syncSpaceReorderAutoScroll(r) {
  if (!r || !r.active || r.settling) return;
  const maxScroll = Math.max(0, r.strip.scrollWidth - r.strip.clientWidth);
  if (maxScroll <= 1) {
    if (r.scrollRaf) {
      cancelAnimationFrame(r.scrollRaf);
      r.scrollRaf = 0;
    }
    return;
  }
  const rect = r.strip.getBoundingClientRect();
  const edge = Math.min(24, rect.width * 0.22);
  const nearLeft = r.lastClientX < rect.left + edge && r.strip.scrollLeft > 0;
  const nearRight = r.lastClientX > rect.right - edge && r.strip.scrollLeft < maxScroll;
  if ((nearLeft || nearRight) && !r.scrollRaf) {
    r.lastScrollTs = performance.now();
    r.scrollRaf = requestAnimationFrame(stepSpaceReorderAutoScroll);
  } else if (!nearLeft && !nearRight && r.scrollRaf) {
    cancelAnimationFrame(r.scrollRaf);
    r.scrollRaf = 0;
  }
}

function finishSpaceReorder(commit) {
  const r = spaceReorder;
  if (!r || r.settling) return;
  if (r.scrollRaf) {
    cancelAnimationFrame(r.scrollRaf);
    r.scrollRaf = 0;
  }
  if (!r.active) {
    spaceReorder = null;
    return;
  }
  r.active = false;
  suppressSpaceClickUntil = performance.now() + 260;
  try {
    if (r.strip.hasPointerCapture(r.pointerId)) r.strip.releasePointerCapture(r.pointerId);
  } catch {}

  if (!commit && r.curIdx !== r.origIdx) {
    const visualLeft = r.origLeft + r.lastTotalDx;
    flipMoveSpaceButton(r, r.origIdx);
    const localDx = visualLeft - r.btn.offsetLeft;
    r.btn.style.setProperty('--drag-x', `${localDx.toFixed(2)}px`);
  }

  if (commit && r.curIdx !== r.origIdx) {
    const orderedBtns = $$(r.btnSel, r.strip);
    const ids = orderedBtns.map((b) => b._d && b._d.id).filter(Boolean);
    const byId = new Map(state.spaces.map((s) => [s.id, s]));
    const reordered = ids.map((id) => byId.get(id)).filter(Boolean);
    if (reordered.length === state.spaces.length) {
      state = { ...state, spaces: reordered };
      lastJson = '';
      renderCarousel();
      alignCarousel(false);
    }
    send('ass.chrome.reorderSpaces', { ids });
  }

  const completeSettle = () => {
    if (r.settled) return;
    r.settled = true;
    clearTimeout(r.settleTimer);
    r.btn.removeEventListener('transitionend', onSettleEnd);
    r.strip.classList.remove('is-reordering', 'is-reordering-active', 'is-settling-active');
    r.btn.classList.remove('is-dragging-space', 'is-settling-space');
    r.btn.style.removeProperty('--drag-x');
    for (const b of $$(r.btnSel, r.strip)) {
      b.style.removeProperty('transform');
      b.style.removeProperty('transition');
    }
    if (spaceReorder === r) spaceReorder = null;
    renderSpaceSwitchers(false);
    flushPendingState();
  };
  const onSettleEnd = (e) => {
    if (e.target === r.btn && e.propertyName === 'transform') completeSettle();
  };
  r.completeSettle = completeSettle;

  if (reducedMotion.matches || document.hidden) {
    completeSettle();
    return;
  }

  r.settling = true;
  void r.btn.offsetWidth;
  r.btn.classList.remove('is-dragging-space');
  r.btn.classList.add('is-settling-space');
  r.btn.style.removeProperty('--drag-x');
  if (r.isDraggingActive) {
    r.strip.classList.remove('is-reordering-active');
    r.strip.classList.add('is-settling-active');
    r.indicator.style.setProperty('--indicator-x', `${r.btn.offsetLeft}px`);
  } else if (r.activeBtn) {
    r.indicator.style.setProperty('--indicator-x', `${r.activeBtn.offsetLeft}px`);
  }
  r.btn.addEventListener('transitionend', onSettleEnd);
  r.settleTimer = setTimeout(completeSettle, 230);
}

function renderSpaceSwitchers(smoothStrip = false) {
  const shown = currentSpaceId();
  for (const pane of track.children) {
    const current = Boolean(pane._d) && pane._d.id === shown;
    pane.classList.toggle('is-current', current);
    if (!drag) pane.inert = !current;
  }
  if (!isSpaceReordering() || (spaceReorder && spaceReorder.strip !== spaceStrip)) {
    syncList(spaceStrip, state.spaces, () => createSpaceButton('space-strip-btn'), updateSpaceButton, '.space-strip-btn');
  }
  if (state.chromeMode === 'top' && spaceDots && (!isSpaceReordering() || (spaceReorder && spaceReorder.strip !== spaceDots))) {
    syncList(spaceDots, state.spaces, () => createSpaceButton('space-dot-btn'), updateSpaceButton, '.space-dot-btn');
  }
  if (!nativeSwipe.active && !spaceSpring.raf && !isSpaceReordering()) {
    syncSpaceStrip(smoothStrip);
  }
  if (state.chromeMode === 'top') {
    const cur = spaceById(shown) || state.spaces[0];
    const name = cur ? cur.name : 'Private';
    const prof = cur && cur.profileLabel && cur.profileLabel !== cur.name ? ` · ${cur.profileLabel}` : '';
    const spaceAvatarEl = $('[data-space-avatar]');
    if (spaceAvatarEl) spaceAvatarEl.textContent = (name.match(/[\p{L}\p{N}]/u) || ['·'])[0].toUpperCase();
    const spaceChipEl = $('[data-space-chip]');
    if (spaceChipEl) spaceChipEl.textContent = name + prof;
  }
}

function createSpaceButton(className) {
  const b = button(className);
  b.setAttribute('role', 'tab');
  b.addEventListener('click', () => {
    if (isSpaceReordering() || performance.now() < suppressSpaceClickUntil) return;
    requestSpace(b._d.id);
  });
  b.addEventListener('contextmenu', (e) => {
    e.preventDefault();
    if (b._d) openPopover('space-edit', b._d.id, b);
  });
  return b;
}

function updateSpaceButton(b, space, i) {
  const current = space.id === currentSpaceId();
  b.setAttribute('aria-selected', String(current));
  b.setAttribute('aria-label', `${space.name} Space`);
  b.title = i < 9 ? `${space.name} (Ctrl ${i + 1})` : space.name;
  if (b.dataset.icon !== space.icon) {
    b.dataset.icon = space.icon;
    b.replaceChildren(spaceIcon(space.icon));
  }
}

// ---- Top tab strip ---------------------------------------------------------
function updateTopTabsOverflow() {
  if (!topTabs) return;
  const maxScroll = Math.max(0, topTabs.scrollWidth - topTabs.clientWidth);
  topTabs.dataset.overflowLeft = String(maxScroll > 2 && topTabs.scrollLeft > 2);
  topTabs.dataset.overflowRight = String(maxScroll > 2 && topTabs.scrollLeft < maxScroll - 2);
}

if (topTabs) {
  topTabs.addEventListener('scroll', updateTopTabsOverflow, { passive: true });
  observeResizeRaf(topTabs, updateTopTabsOverflow);
  wireTabDrag(topTabs, 'x');
}

function renderTopStrip() {
  if (state.chromeMode !== 'top' || !topTabs) return;
  const tabs = tabsOfSpace(state, state.activeSpaceId);
  syncList(topTabs, tabs, createTopTab, updateTopTab, '.top-tab');
  // Two neighbours of one split read as one joined pill.
  const nodes = $$('.top-tab', topTabs);
  nodes.forEach((n, i) => {
    const id = n._d.splitId;
    const prevSame = Boolean(id) && i > 0 && nodes[i - 1]._d.splitId === id;
    const nextSame = Boolean(id) && i < nodes.length - 1 && nodes[i + 1]._d.splitId === id;
    n.classList.toggle('split-l', nextSame && !prevSame);
    n.classList.toggle('split-r', prevSame);
  });
  const active = topTabs.querySelector('.top-tab.active');
  if (active && body.dataset.mode === 'top') active.scrollIntoView({ block: 'nearest', inline: 'nearest' });
  updateTopTabsOverflow();
}

function createTopTab() {
  const t = el('div', 'top-tab');
  t.setAttribute('role', 'tab');
  t.tabIndex = 0;
  const ico = el('span', 'tab-ico');
  const title = el('span', 'tab-title');
  const pill = createAgentPill(t);
  const audio = button('tab-audio');
  audio.tabIndex = -1;
  audio.append(svg(ICON.sound, 'ico-sound'), svg(ICON.muted, 'ico-muted'));
  audio.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.toggleMuteTab', { index: t._d.index });
  });
  const close = button('top-tab-close', 'Close tab', 'Close tab (⌘W)');
  close.tabIndex = -1;
  close.append(svg(ICON.close));
  close.addEventListener('click', (e) => {
    e.stopPropagation();
    send('ass.chrome.closeTab', { index: t._d.index });
  });
  t.append(ico, title, pill, audio, close);
  wireTabActivation(t);
  return t;
}

function updateTopTab(t, tab) {
  t.classList.toggle('active', Boolean(tab.active));
  t.classList.toggle('loading', Boolean(tab.isLoading));
  t.classList.toggle('sleeping', Boolean(tab.isDiscarded) && !tab.active);
  t.classList.toggle('is-agent', Boolean(tab.isAgent));
  t.classList.toggle('is-shared', Boolean(tab.isShared));
  syncAgentTabBeam(t, Boolean(tab.isAgent));
  t.setAttribute('aria-selected', String(Boolean(tab.active)));
  t.title = tab.title || 'New tab';
  syncIcon(t.firstElementChild, tab);
  const title = $('.tab-title', t);
  if (title.textContent !== (tab.title || 'New tab')) title.textContent = tab.title || 'New tab';
  updateAgentPill($('.agent-pill', t), tab);
  syncAudio($('.tab-audio', t), tab);
}

// ---- Media dock (real audible or muted tab only) ---------------------------
function renderMedia() {
  const tab = state.tabs.find((t) => t.isAudible && !t.isMuted)
    || state.tabs.find((t) => t.isAudible)
    || state.tabs.find((t) => t.isMuted);
  mediaDock.hidden = !tab;
  mediaDock._d = tab || null;
  if (!tab) return;
  const playing = Boolean(tab.isAudible) && !tab.isMuted;
  mediaDock.dataset.playing = String(playing);
  mediaDock.dataset.muted = String(Boolean(tab.isMuted));
  $('[data-media-title]').textContent = tab.title || tab.host || 'Audio';
  const host = (tab.host || '').replace(/^www\./, '');
  $('[data-media-sub]').textContent = [host, tab.isMuted ? 'Muted' : 'Playing'].filter(Boolean).join(' · ');
  const mute = $('[data-media-mute]');
  mute.setAttribute('aria-label', tab.isMuted ? 'Unmute tab' : 'Mute tab');
  mute.title = tab.isMuted ? 'Unmute tab' : 'Mute tab';
}

$('[data-media-mute]').addEventListener('click', () => {
  if (mediaDock._d) send('ass.chrome.toggleMuteTab', { index: mediaDock._d.index });
});
$('[data-media-jump]').addEventListener('click', () => {
  if (mediaDock._d) send('ass.chrome.activateTab', { index: mediaDock._d.index });
});

// ---- Monochrome Whisper Bar (live agent tab controls) ----------------------
function renderWhisperBar() {
  const ab = state.activeAgentTab;
  const orb = $('[data-whisper-orb]', whisperBar);
  if (!ab || !ab.agentId) {
    whisperBar.hidden = true;
    whisperBar._d = null;
    if (orb) unmountThinkingOrb(orb);
    return;
  }
  whisperBar._d = ab;
  whisperBar.hidden = false;
  whisperBar.dataset.paused = String(Boolean(ab.paused));
  if (orb) {
    updateThinkingOrb(orb, {
      size: 20,
      displaySize: 20,
      speed: 0.55,
      state: orbStateFromAction(ab.liveAction, Boolean(ab.paused)),
      paused: Boolean(ab.paused),
    });
  }
  $('[data-whisper-name]', whisperBar).textContent = ab.clientName || 'Local agent';
  const liveAct = (ab.liveAction || '').trim();
  let sub = 'Controlling this tab';
  if (ab.paused) {
    sub = 'Paused · waiting to resume';
  } else if (ab.isBackground) {
    const n = Number(ab.activeTabCount) || 0;
    const prefix = n > 0 ? `Background (${n} ${n === 1 ? 'tab' : 'tabs'})` : 'Background';
    sub = liveAct ? `${prefix} · ${liveAct}` : prefix;
  } else if (liveAct) {
    sub = liveAct;
  }
  $('[data-whisper-sub]', whisperBar).textContent = sub;
  const pauseBtn = $('[data-whisper-pause]', whisperBar);
  pauseBtn.textContent = ab.paused ? 'Resume' : 'Pause';
  pauseBtn.setAttribute('aria-pressed', String(Boolean(ab.paused)));
  const takeBtn = $('[data-whisper-takeover]', whisperBar);
  if (takeBtn) {
    takeBtn.hidden = !ab.tabId;
  }
}

$('[data-whisper-pause]', whisperBar).addEventListener('click', () => {
  const d = whisperBar._d;
  if (!d) return;
  send('ass.chrome.setAgentPaused', { agentId: d.agentId, paused: !d.paused });
});
$('[data-whisper-takeover]', whisperBar).addEventListener('click', () => {
  const d = whisperBar._d;
  if (!d) return;
  send('ass.chrome.takeOverTab', { tabId: d.tabId });
});
$('[data-whisper-stop]', whisperBar).addEventListener('click', () => {
  const d = whisperBar._d;
  if (!d) return;
  send('ass.chrome.stopAgent', { agentId: d.agentId });
});

// ---- Agent approval card ---------------------------------------------------
// Armed only when 500 ms have passed since it appeared AND the pointer has
// freshly entered a button after arming (a pointer already resting on a button
// when the card appears must leave and come back). Keyboard activation needs
// only the dead time. C++ enforces its own 500 ms + active-window gate.
let approval = { key: null, kind: 'connection', id: null, handoffId: null, actionId: null, shownAt: 0, timer: 0 };

function renderApproval() {
  const p = state.pendingApproval;
  const kind = p && (p.kind === 'handoff' || p.kind === 'action') ? p.kind : 'connection';
  const key = !p ? null : kind === 'handoff'
    ? (p.handoffId ? `handoff:${p.handoffId}` : null)
    : kind === 'action'
    ? (p.actionId ? `action:${p.actionId}` : null)
    : (p.agentId ? `conn:${p.agentId}` : null);
  const approvalOrb = $('[data-approval-orb]', approvalCard);
  if (!key) {
    approvalCard.hidden = true;
    if (approvalOrb) unmountThinkingOrb(approvalOrb);
    clearTimeout(approval.timer);
    approval = { key: null, kind: 'connection', id: null, handoffId: null, actionId: null, shownAt: 0, timer: 0 };
    return;
  }
  const allowBtn = $('[data-approve="true"]', approvalCard);
  approvalCard.dataset.kind = kind;
  if (kind === 'handoff') {
    const label = p.fromPrivateSpace
      ? `${p.clientName || 'An agent'} wants private cookies from ${p.fromSpace || 'a Space'}`
      : `${p.clientName || 'An agent'} wants session cookies`;
    $('.approval-title', approvalCard).textContent = label;
    $('.approval-peer', approvalCard).textContent = p.peerSummary || `${p.fromSpace || ''} → ${p.toSpace || ''}`;
    if (allowBtn) allowBtn.textContent = 'Approve';
  } else if (kind === 'action') {
    $('.approval-title', approvalCard).textContent = `${p.clientName || 'An agent'} wants to run a ${p.reason || 'high-risk action'}`;
    $('.approval-peer', approvalCard).textContent = p.peerSummary || '';
    if (allowBtn) allowBtn.textContent = 'Approve';
  } else {
    $('.approval-title', approvalCard).textContent = `${p.clientName || 'An agent'} wants to control this browser`;
    $('.approval-peer', approvalCard).textContent = p.peerSummary || '';
    if (allowBtn) allowBtn.textContent = 'Allow';
  }
  const keyChanged = approval.key !== key;
  if (keyChanged) {
    clearTimeout(approval.timer);
    approval = {
      key,
      kind,
      id: p.agentId || null,
      handoffId: p.handoffId || null,
      actionId: p.actionId || null,
      shownAt: performance.now(),
      timer: 0,
    };
    approvalCard.hidden = false;
    for (const b of $$('[data-approve]', approvalCard)) b._freshEnter = false;
    setArmed(false);
    approval.timer = setTimeout(() => setArmed(true), APPROVAL_DEAD_MS);
  }
  // Mount/update AFTER `approvalCard.hidden = false` so IntersectionObserver
  // sees the rendered layout rect instead of pausing on `display: none`.
  if (approvalOrb) {
    mountThinkingOrb(approvalOrb, {
      size: 20,
      displaySize: 20,
      speed: 0.72,
      state: orbStateFromAction('', false, kind),
    });
  }
}

function deadTimePassed() {
  return approval.key !== null && performance.now() - approval.shownAt >= APPROVAL_DEAD_MS;
}

function restartApprovalDeadTime() {
  if (approval.key === null || approvalCard.hidden) return;
  clearTimeout(approval.timer);
  approval.shownAt = performance.now();
  for (const b of $$('[data-approve]', approvalCard)) b._freshEnter = false;
  setArmed(false);
  approval.timer = setTimeout(() => setArmed(true), APPROVAL_DEAD_MS);
}

window.addEventListener('focus', restartApprovalDeadTime);
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible') {
    restartApprovalDeadTime();
  } else if (approval.key !== null) {
    clearTimeout(approval.timer);
    setArmed(false);
  }
});

// The download chip, RAM pill and Space strip sit below the card, so a page
// that starts a download can move Deny / Allow under a resting pointer. Any
// move of the card restarts the dead time and asks for a fresh pointer entry.
function guardApprovalPosition() {
  if (approval.key === null || approvalCard.hidden) return;
  const r = approvalCard.getBoundingClientRect();
  const at = `${Math.round(r.top)}:${Math.round(r.left)}:${Math.round(r.width)}`;
  if (approval.at !== undefined && approval.at !== at) {
    restartApprovalDeadTime();
  }
  approval.at = at;
}

// ---- Download chip (Zen circular progress -> compact file badge -> hover pill) ----
let dlAnim = null;
let dlExitTimer = 0;
let dlAutoPeekTimer = 0;
let dlLastId = null;
let dlWasInProgress = false;
let dlAutoPeekUntil = 0;
let dlMenuOpen = false;
let dlHovered = false;

function formatBytes(n) {
  if (!Number.isFinite(n) || n <= 0) return '';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0;
  let v = n;
  while (v >= 1000 && i < units.length - 1) {
    v /= 1000;
    i += 1;
  }
  return `${i === 0 || v >= 100 ? Math.round(v) : v.toFixed(1)} ${units[i]}`;
}

function downloadFileExt(name) {
  if (typeof name !== 'string') return '';
  const dot = name.lastIndexOf('.');
  if (dot <= 0 || dot >= name.length - 1) return '';
  const ext = name.slice(dot + 1).trim();
  return /^[A-Za-z0-9]{1,4}$/.test(ext) ? ext : '';
}

function downloadHostLabel(url) {
  if (typeof url !== 'string' || !/^https?:/i.test(url)) return '';
  try {
    return new URL(url).hostname.replace(/^www\./i, '');
  } catch {
    return '';
  }
}

function middleTruncateFilename(name, maxLen = 26) {
  if (typeof name !== 'string' || name.length <= maxLen) return name || 'Download';
  const dot = name.lastIndexOf('.');
  const hasExt = dot > 0 && name.length - dot <= 8;
  const ext = hasExt ? name.slice(dot) : '';
  const stem = hasExt ? name.slice(0, dot) : name;
  const tailLen = hasExt ? Math.min(4, Math.max(0, stem.length - 6)) : 5;
  const headLen = Math.max(6, maxLen - ext.length - tailLen - 1);
  if (headLen + tailLen + 1 >= stem.length) return name;
  const tail = tailLen > 0 ? stem.slice(-tailLen) : '';
  return `${stem.slice(0, headLen)}…${tail}${ext}`;
}

function isDownloadImage(dl, ext) {
  if (dl && typeof dl.mimeType === 'string' && /^image\//i.test(dl.mimeType)) return true;
  return /^(png|jpe?g|webp|gif|svg|avif|heic|bmp|ico)$/i.test(ext || '');
}

function makeDownloadIcon(ext, inProgress, isImg) {
  if (inProgress) {
    const wrap = document.createElementNS(SVG_NS, 'svg');
    wrap.setAttribute('class', 'dl-ring-svg');
    wrap.setAttribute('viewBox', '0 0 28 28');
    wrap.setAttribute('aria-hidden', 'true');

    const trackCircle = document.createElementNS(SVG_NS, 'circle');
    trackCircle.setAttribute('class', 'dl-ring-track');
    trackCircle.setAttribute('cx', '14');
    trackCircle.setAttribute('cy', '14');
    trackCircle.setAttribute('r', '10.5');

    const fillCircle = document.createElementNS(SVG_NS, 'circle');
    fillCircle.setAttribute('class', 'dl-ring-fill');
    fillCircle.setAttribute('cx', '14');
    fillCircle.setAttribute('cy', '14');
    fillCircle.setAttribute('r', '10.5');

    const stem = document.createElementNS(SVG_NS, 'path');
    stem.setAttribute('class', 'dl-ring-arrow');
    stem.setAttribute('d', 'M14 9.5V17.4');

    const head = document.createElementNS(SVG_NS, 'path');
    head.setAttribute('class', 'dl-ring-arrow');
    head.setAttribute('d', 'M11 14.6L14 17.6L17 14.6');

    wrap.append(trackCircle, fillCircle, stem, head);
    return wrap;
  }

  const doc = document.createElementNS(SVG_NS, 'svg');
  doc.setAttribute('class', 'dl-doc-svg');
  doc.setAttribute('viewBox', '0 0 22 26');
  doc.setAttribute('aria-hidden', 'true');

  const bodyPath = document.createElementNS(SVG_NS, 'path');
  bodyPath.setAttribute('class', 'dl-doc-body');
  bodyPath.setAttribute('d', 'M5 2H13.5L19 7.5V21.2C19 22.75 17.75 24 16.2 24H5C3.45 24 2.2 22.75 2.2 21.2V4.8C2.2 3.25 3.45 2 5 2Z');

  const fold = document.createElementNS(SVG_NS, 'path');
  fold.setAttribute('class', 'dl-doc-fold');
  fold.setAttribute('d', 'M13.4 2V6C13.4 6.85 14.08 7.55 14.95 7.55H19');

  doc.append(bodyPath, fold);
  if (isImg) {
    const frame = document.createElementNS(SVG_NS, 'rect');
    frame.setAttribute('class', 'dl-doc-img-frame');
    frame.setAttribute('x', '5');
    frame.setAttribute('y', '11');
    frame.setAttribute('width', '11.2');
    frame.setAttribute('height', '9');
    frame.setAttribute('rx', '1.6');
    const sun = document.createElementNS(SVG_NS, 'circle');
    sun.setAttribute('class', 'dl-doc-img-glyph');
    sun.setAttribute('cx', '8');
    sun.setAttribute('cy', '14');
    sun.setAttribute('r', '1.15');
    const hill = document.createElementNS(SVG_NS, 'path');
    hill.setAttribute('class', 'dl-doc-img-glyph');
    hill.setAttribute('d', 'M6 19L9.2 15.6L11.4 17.8L13 16.2L15.2 19Z');
    doc.append(frame, sun, hill);
  } else if (ext) {
    const badge = document.createElementNS(SVG_NS, 'rect');
    badge.setAttribute('class', 'dl-doc-badge');
    badge.setAttribute('x', '4.35');
    badge.setAttribute('y', '13.5');
    badge.setAttribute('width', '12.5');
    badge.setAttribute('height', '6.6');
    badge.setAttribute('rx', '1.8');

    const label = document.createElementNS(SVG_NS, 'text');
    label.setAttribute('class', 'dl-doc-ext');
    label.setAttribute('x', '10.6');
    label.setAttribute('y', '18.4');
    label.textContent = ext.toUpperCase();
    doc.append(badge, label);
  } else {
    const l1 = document.createElementNS(SVG_NS, 'path');
    l1.setAttribute('class', 'dl-doc-line');
    l1.setAttribute('d', 'M6 13H15.2');
    const l2 = document.createElementNS(SVG_NS, 'path');
    l2.setAttribute('class', 'dl-doc-line');
    l2.setAttribute('d', 'M6 16.8H12.8');
    doc.append(l1, l2);
  }
  return doc;
}

function syncDownloadExpanded() {
  clearTimeout(dlAutoPeekTimer);
  dlAutoPeekTimer = 0;
  if (!downloadChip._d || downloadChip.dataset.dlState === 'exiting') {
    delete downloadChip.dataset.dlExpanded;
    return;
  }
  const peekActive = !downloadChip._d.inProgress && performance.now() < dlAutoPeekUntil;
  const expanded = dlHovered || dlMenuOpen || peekActive;
  downloadChip.dataset.dlExpanded = expanded ? 'true' : 'false';
  if (peekActive && !dlHovered && !dlMenuOpen) {
    const wait = Math.max(80, Math.round(dlAutoPeekUntil - performance.now()));
    dlAutoPeekTimer = setTimeout(() => {
      dlAutoPeekTimer = 0;
      syncDownloadExpanded();
    }, wait);
  }
}

function finishDownloadExit() {
  clearTimeout(dlExitTimer);
  dlExitTimer = 0;
  clearTimeout(dlAutoPeekTimer);
  dlAutoPeekTimer = 0;
  dlAnim = null;
  if (downloadChip.dataset.dlState !== 'exiting') return;
  downloadChip.hidden = true;
  delete downloadChip.dataset.dlState;
  delete downloadChip.dataset.dlExpanded;
  downloadChip.style.removeProperty('--dl-progress');
  dlLastId = null;
  dlWasInProgress = false;
  dlAutoPeekUntil = 0;
}

function renderDownload() {
  const dl = state.recentDownload;
  const wasHidden = downloadChip.hidden;
  const wasExiting = downloadChip.dataset.dlState === 'exiting';
  downloadChip._d = dl;
  if (!dl) {
    if (wasHidden || wasExiting) return;
    downloadChip.dataset.dlState = 'exiting';
    downloadChip.removeAttribute('data-in-progress');
    downloadChip.removeAttribute('data-indeterminate');
    clearTimeout(dlAutoPeekTimer);
    dlAutoPeekTimer = 0;
    if (dlAnim) {
      dlAnim.cancel();
      dlAnim = null;
    }
    if (!document.hidden && downloadChip.animate) {
      const frames = reducedMotion.matches
        ? [{ opacity: 1 }, { opacity: 0 }]
        : [
            { opacity: 1, transform: 'translate3d(0, 0, 0) scale(1)' },
            { opacity: 0, transform: 'translate3d(0, 8px, 0) scale(0.92)' },
          ];
      dlAnim = downloadChip.animate(frames, {
        duration: reducedMotion.matches ? 130 : 165,
        easing: 'cubic-bezier(0.23, 1, 0.32, 1)',
        fill: 'forwards',
      });
      dlAnim.onfinish = finishDownloadExit;
      dlExitTimer = setTimeout(finishDownloadExit, 200);
    } else {
      finishDownloadExit();
    }
    return;
  }

  clearTimeout(dlExitTimer);
  dlExitTimer = 0;
  if (dlAnim) {
    dlAnim.cancel();
    dlAnim = null;
  }
  downloadChip.hidden = false;
  downloadChip.dataset.dlState = 'open';

  const name = typeof dl.filename === 'string' && dl.filename ? dl.filename : 'Download';
  const ext = downloadFileExt(name);
  const isImg = isDownloadImage(dl, ext);
  const recv = Number.isFinite(dl.receivedBytes) ? dl.receivedBytes : dl.bytes;
  const total = Number.isFinite(dl.totalBytes) ? dl.totalBytes : 0;
  const inProgress = Boolean(dl.inProgress);
  const justCompleted = !inProgress && ((dlLastId === dl.id && dlWasInProgress) || ((wasHidden || wasExiting) && dlLastId === null));
  dlLastId = dl.id;
  dlWasInProgress = inProgress;

  if (inProgress) {
    dlAutoPeekUntil = 0;
  } else if (justCompleted) {
    dlAutoPeekUntil = performance.now() + 3400;
  }

  const hasKnownTotal = inProgress && total > 0;
  const pct = hasKnownTotal ? Math.max(0.03, Math.min(1, recv / total)) : 0;
  downloadChip.dataset.inProgress = String(inProgress);
  downloadChip.dataset.indeterminate = String(inProgress && !hasKnownTotal);
  downloadChip.style.setProperty('--dl-progress', String(hasKnownTotal ? pct : (inProgress ? 0.3 : 1)));

  const icoHolder = $('.dl-ico', downloadChip);
  const icoKey = inProgress ? '__progress__' : `file:${isImg ? 'IMG' : ext.toUpperCase()}`;
  if (icoHolder && icoHolder.dataset.dlIcoKey !== icoKey) {
    icoHolder.dataset.dlIcoKey = icoKey;
    icoHolder.replaceChildren(makeDownloadIcon(ext, inProgress, isImg));
  }

  const size = formatBytes(recv);
  $('[data-dl-name]').textContent = middleTruncateFilename(name, 26);
  if (hasKnownTotal) {
    $('[data-dl-size]').textContent = `${size} / ${formatBytes(total)} · ${Math.round(pct * 100)}%`;
  } else if (inProgress) {
    $('[data-dl-size]').textContent = [size, 'Downloading…'].filter(Boolean).join(' · ');
  } else {
    const detail = ext ? ext.toLowerCase() : (downloadHostLabel(dl.url) || 'Done');
    $('[data-dl-size]').textContent = [size, detail].filter(Boolean).join(' · ');
  }
  const open = $('[data-dl-open]');
  open.setAttribute('aria-label', inProgress ? `${name}, downloading` : `Open ${name}`);
  open.title = inProgress ? `${name} (downloading)` : `Click to open ${name} · Drag out to share · Right-click for options`;
  syncDownloadExpanded();

  if ((wasHidden || wasExiting || justCompleted) && !document.hidden && downloadChip.animate) {
    const frames = reducedMotion.matches
      ? [{ opacity: 0 }, { opacity: 1 }]
      : justCompleted && !wasHidden
        ? [
            { transform: 'scale(0.88)' },
            { transform: 'scale(1.06)', offset: 0.56 },
            { transform: 'scale(1)' },
          ]
        : [
            { opacity: 0, transform: 'translate3d(0, 10px, 0) scale(0.9)' },
            { opacity: 1, transform: 'translate3d(0, -1px, 0) scale(1.04)', offset: 0.68 },
            { opacity: 1, transform: 'translate3d(0, 0, 0) scale(1)' },
          ];
    dlAnim = downloadChip.animate(frames, {
      duration: reducedMotion.matches ? 140 : 280,
      easing: 'cubic-bezier(0.22, 1, 0.36, 1)',
    });
    dlAnim.onfinish = () => { dlAnim = null; };
  }
}

function downloadMenuSpec(dl) {
  if (!dl) return null;
  const canShow = !dl.inProgress && dl.canShowInFolder !== false;
  const hasSource = Boolean(
    (typeof dl.referrer === 'string' && dl.referrer)
    || (typeof dl.url === 'string' && dl.url),
  );
  const hasLink = Boolean(typeof dl.url === 'string' && dl.url);
  return {
    shape: `download:${dl.id}`,
    items: [
      mItem('Show in Finder', 'ass.chrome.openDownload', { id: dl.id, reveal: true }, { disabled: !canShow }),
      SEP,
      mItem('Go To Download Page', 'ass.chrome.openDownloadSource', { id: dl.id }, { disabled: !hasSource }),
      mItem('Copy Download Link', 'ass.chrome.copyDownloadLink', { id: dl.id }, { disabled: !hasLink }),
      SEP,
      mItem('Delete', 'ass.chrome.deleteDownloadFile', { id: dl.id }, { disabled: dl.inProgress || Boolean(dl.fileExternallyRemoved) }),
      mItem('Remove from History', 'ass.chrome.removeDownloadFromHistory', { id: dl.id }),
      mItem('Clear Download Preview', 'ass.chrome.dismissDownload', { id: dl.id }),
    ],
  };
}

let dlDrag = null;
let dlDraggedUntil = 0;
downloadChip.addEventListener('pointerenter', () => {
  dlHovered = true;
  syncDownloadExpanded();
});
downloadChip.addEventListener('pointerleave', () => {
  dlHovered = false;
  if (downloadChip._d && !downloadChip._d.inProgress && dlAutoPeekUntil > performance.now()) {
    dlAutoPeekUntil = Math.min(dlAutoPeekUntil, performance.now() + 700);
  }
  syncDownloadExpanded();
});
downloadChip.addEventListener('focusin', () => {
  syncDownloadExpanded();
});
downloadChip.addEventListener('focusout', () => {
  if (!downloadChip.contains(document.activeElement)) syncDownloadExpanded();
});
const dlOpenBtn = $('[data-dl-open]');
dlOpenBtn.addEventListener('pointerdown', (e) => {
  if (e.button !== 0 || !downloadChip._d || downloadChip._d.inProgress) return;
  dlDrag = { id: downloadChip._d.id, x: e.clientX, y: e.clientY, sent: false };
});
dlOpenBtn.addEventListener('pointermove', (e) => {
  if (!dlDrag || dlDrag.sent) return;
  if (Math.hypot(e.clientX - dlDrag.x, e.clientY - dlDrag.y) > 6) {
    dlDrag.sent = true;
    dlDraggedUntil = performance.now() + 450;
    send('ass.chrome.startDownloadDrag', { id: dlDrag.id });
    dlDrag = null;
  }
});
dlOpenBtn.addEventListener('pointerup', () => { dlDrag = null; });
dlOpenBtn.addEventListener('pointercancel', () => { dlDrag = null; });
dlOpenBtn.addEventListener('click', () => {
  if (performance.now() < dlDraggedUntil) return;
  if (!downloadChip._d) return;
  if (downloadChip._d.inProgress) {
    dlHovered = !dlHovered;
    syncDownloadExpanded();
    return;
  }
  send('ass.chrome.openDownload', { id: downloadChip._d.id, reveal: false });
});
$('[data-dl-dismiss]').addEventListener('click', () => {
  if (downloadChip._d) send('ass.chrome.dismissDownload', { id: downloadChip._d.id });
});

// ---- RAM pill (the list opens in the native popover) ----------------------
// Counts only real tabs: the shared empty Start canvas is not one, so an
// empty Space reads 0 MB · 0 tabs.
function realRamMb() {
  const real = realTabs(state);
  if (!real.length) return 0;
  return Math.max(0, Math.round(state.totalRamMb));
}

// 842 MB; from 1000 MB on, 1.2 GB (1024 MB to the GB).
function formatRamMb(mb) {
  return mb < 1000 ? `${mb} MB` : `${(mb / 1024).toFixed(1)} GB`;
}

function renderRam() {
  const on = state.ramInspector;
  const total = formatRamMb(realRamMb());
  const count = realTabs(state).length;
  const noun = count === 1 ? 'tab' : 'tabs';
  ramPill.hidden = !on;
  $('[data-ram-summary]').textContent = `${total} · ${count} ${noun}`;
  ramPill.setAttribute('aria-label', `Tab memory: ${total} across ${count} ${noun}`);
  const readout = $('[data-ram-readout]');
  if (readout) {
    readout.hidden = !on;
    readout.textContent = total;
    const top = realTabs(state)
      .filter((t) => !t.isDiscarded && Number.isFinite(t.ramMb) && t.ramMb > 0)
      .sort((a, b) => b.ramMb - a.ramMb);
    readout.title = top.slice(0, 3).map((t) => `${t.title || t.host} · ${t.ramMb} MB`).join('\n') || 'Tab memory';
  }
}

ramPill.addEventListener('click', () => openPopover('ram', '', ramPill));

function setArmed(on) {
  approvalCard.dataset.armed = String(on);
  for (const b of $$('[data-approve]', approvalCard)) b.setAttribute('aria-disabled', String(!on));
}

for (const b of $$('[data-approve]', approvalCard)) {
  b.addEventListener('pointerenter', () => {
    if (deadTimePassed()) b._freshEnter = true;
  });
  b.addEventListener('pointerleave', () => {
    b._freshEnter = false;
  });
  b.addEventListener('click', (e) => {
    if (!deadTimePassed()) return;
    const byPointer = e.detail > 0;
    if (byPointer && !b._freshEnter) return;
    if (approval.kind === 'handoff') {
      send('ass.chrome.decideApproval', {
        kind: 'handoff',
        handoffId: approval.handoffId,
        approve: b.dataset.approve === 'true',
      });
    } else if (approval.kind === 'action') {
      send('ass.chrome.decideApproval', {
        kind: 'action',
        actionId: approval.actionId,
        approve: b.dataset.approve === 'true',
      });
    } else {
      send('ass.chrome.decideApproval', {
        kind: 'connection',
        agentId: approval.id,
        approve: b.dataset.approve === 'true',
      });
    }
  });
}

// --------------------------------------------------------------------------
// Popovers. Each opens in a native floating widget over the web content
// (`chrome://ass-popover/?kind=…&param=…`), anchored at the trigger's top
// right corner; C++ places it and closes it. Nothing is drawn in this page.
// --------------------------------------------------------------------------
function openPopover(kind, param, trigger) {
  const r = trigger.getBoundingClientRect();
  const isBar = state.chromeMode !== 'sidebar';
  openPopoverAt(kind, param, r.right, isBar ? r.bottom + 6 : r.top);
}

function openPopoverAt(kind, param, x, y) {
  send('ass.chrome.openPopover', {
    kind,
    param: param || '',
    anchorX: Math.round(x),
    anchorY: Math.round(y),
  });
}

function openLibrary() {
  send('ass.chrome.openPage', { page: 'library', query: state.isPrivate ? 'tab=history' : 'tab=spaces' });
}

// --------------------------------------------------------------------------
// Context menus. One serializable spec per menu, built here from the live
// state: the tab menu, the sidebar's own menu and the toolbar menu. In
// sidebar mode it is drawn in this page (instant, clamped inside the
// sidebar). The 38 px and 74 px bars are too short to hold it, so there the
// same spec opens in the native popover (`kind=menu`, webui/popover/), which
// maps each item's method through its own allowlist. A tab menu carries the
// strip's shape and is voided by any change of it before a pick.
// --------------------------------------------------------------------------
const tabMenu = $('.tab-menu');
const MENU_EDGE = 6;
let menu = null;

const SEP = { type: 'sep' };
const mItem = (label, method, payload, opts = {}) => ({ type: 'item', label, method, payload, ...opts });
const cmd = (label, command, opts = {}) => {
  const payload = opts.arg ? { command, arg: opts.arg } : { command };
  return mItem(label, 'ass.chrome.runCommand', payload, opts);
};
const isWebUrl = (url) => /^https?:\/\//i.test(url || '');

function extMenuSpec(ext) {
  return {
    shape: null,
    items: [
      mItem('Open extension', 'ass.chrome.openExtension', { id: ext.id }),
      mItem('Unpin from sidebar', 'ass.chrome.setExtensionPinned', { id: ext.id, pinned: false }),
      SEP,
      mItem('Manage extensions', 'ass.chrome.openExtensions'),
    ],
  };
}

function pinFolderMenuSpec(folder, spaceId, folderEl) {
  return {
    shape: null,
    items: [
      mItem('New Subfolder', 'ass.chrome.createPinFolder', { title: 'New Folder', spaceId, parentId: folder.id }),
      {
        label: 'Rename Folder…',
        onClick: () => startInlineFolderRename(folderEl, folder),
      },
      SEP,
      mItem('Delete Folder (Keep Tabs)', 'ass.chrome.deletePinFolder', { id: folder.id, unpinChildren: false }),
      mItem('Delete Folder & Unpin', 'ass.chrome.deletePinFolder', { id: folder.id, unpinChildren: true }),
    ],
  };
}

function tabMenuSpec(tab) {
  const i = tab.index;
  const spFolders = state.isPrivate ? [] : collectFoldersInSpace(state.pinTree, tab.spaceId || state.activeSpaceId);
  if (tab.pinned && (tab.dormant || i < 0)) {
    const items = [
      mItem('Open Pinned Tab', 'ass.chrome.activatePin', { id: tab.pinId || '' }),
      mItem('Unpin Tab', 'ass.chrome.unpinPin', { id: tab.pinId || '', index: -1 }),
    ];
    if (spFolders.length && tab.pinId) {
      items.push(SEP, { type: 'head', label: 'Move to Folder' });
      items.push(mItem('Top Level', 'ass.chrome.movePinNode', { id: tab.pinId, parentId: '', toIndex: -1 }));
      for (const f of spFolders) {
        items.push(mItem(f.title || 'Folder', 'ass.chrome.movePinNode', { id: tab.pinId, parentId: f.id, toIndex: -1 }));
      }
    }
    const targets = state.isPrivate ? [] : state.spaces;
    if (targets.length) {
      items.push(SEP, { type: 'head', label: 'Move to Space' });
      for (const s of targets) {
        items.push(mItem(s.name, 'ass.chrome.moveTabToSpace', { pinId: tab.pinId || '', index: -1, spaceId: s.id }));
      }
    }
    return { shape: stripShape(state), items };
  }
  const items = [
    mItem('Peek', 'ass.chrome.peekTab', { index: i }, { disabled: tab.isBlankStart || !isWebUrl(tab.url) }),
  ];
  const active = state.tabs.find((t) => t.active);
  if (active && active.index !== i && !active.isBlankStart && !tab.isBlankStart && !tab.splitId && !active.splitId) {
    items.push(mItem('Split with Active Tab', 'ass.chrome.splitTabs', { indexA: active.index, indexB: i }));
  }
  if (tab.splitId) {
    items.push(
      mItem('Swap Split Panes', 'ass.chrome.swapSplit', { index: i }),
      mItem('Unsplit Tab', 'ass.chrome.unsplitTab', { index: i }),
    );
  }
  items.push(
    SEP,
    tab.pinned
      ? mItem('Unload Pin', 'ass.chrome.unloadPin', { id: tab.pinId || '', index: i })
      : null,
    mItem(tab.pinned ? 'Unpin Tab' : 'Pin Tab', 'ass.chrome.setTabPinned', { id: tab.pinId || '', index: i, pinned: !tab.pinned }),
    mItem('Duplicate Tab', 'ass.chrome.duplicateTab', { index: i }),
    mItem(tab.isMuted ? 'Unmute Tab' : 'Mute Tab', 'ass.chrome.toggleMuteTab', { index: i }),
    mItem('Copy Clean URL', 'ass.chrome.copyCleanUrl', { index: i },
      { disabled: tab.isBlankStart || !tab.url }),
    mItem('Copy for AI', 'ass.chrome.copyForAi', { index: i },
      { disabled: tab.isBlankStart || !tab.url }),
    state.agentEnabled && !tab.isBlankStart && /^https?:/i.test(tab.url || '')
      ? (tab.isAgent || tab.isShared
        ? mItem('Stop Sharing Tab with Agent', 'ass.chrome.shareTabWithAgent', { index: i, shared: false })
        : mItem('Share Tab with Agent', 'ass.chrome.shareTabWithAgent', { index: i, shared: true }))
      : null,
  );
  const filteredItems = items.filter(Boolean);
  const targets = state.isPrivate ? [] : state.spaces.filter((s) => tab.pinned || s.id !== tab.spaceId);
  if (targets.length) {
    filteredItems.push(SEP, { type: 'head', label: 'Move to Space' });
    for (const s of targets) {
      filteredItems.push(mItem(s.name, 'ass.chrome.moveTabToSpace', { index: i, spaceId: s.id }));
    }
  }
  const others = state.tabs.some((t) => !t.pinned && !t.isBlankStart && t.index !== i && t.spaceId === tab.spaceId);
  if (!tab.pinned) {
    filteredItems.push(
      SEP,
      !state.isPrivate && !tab.isBlankStart
        ? mItem('Archive Tab', 'ass.chrome.archiveTab', { index: i })
        : null,
      mItem('Close Tab', 'ass.chrome.closeTab', { index: i }),
      mItem('Close Other Tabs', 'ass.chrome.closeOtherTabs', { index: i }, { disabled: !others }),
    );
  }
  if (tab.pinned && tab.pinId && spFolders.length) {
    filteredItems.push(SEP, { type: 'head', label: 'Move to Folder' });
    filteredItems.push(mItem('Top Level', 'ass.chrome.movePinNode', { id: tab.pinId, parentId: '', toIndex: -1 }));
    for (const f of spFolders) {
      filteredItems.push(mItem(f.title || 'Folder', 'ass.chrome.movePinNode', { id: tab.pinId, parentId: f.id, toIndex: -1 }));
    }
  }
  return { shape: stripShape(state), items: filteredItems.filter(Boolean) };
}

const libraryArg = () => (state.isPrivate ? 'history' : 'spaces');

function sidebarMenuSpec(spaceId) {
  const right = state.sidebarSide === 'right';
  const items = [
    cmd('New Tab', 'new_tab'),
    cmd('New Little Window', 'open_little_window'),
    cmd('Reopen Closed Tab', 'reopen_closed_tab'),
    !state.isPrivate
      ? mItem('New Pinned Folder', 'ass.chrome.createPinFolder', { title: 'New Folder', spaceId })
      : null,
    SEP,
    cmd('Compact Mode', 'toggle_compact', { checked: Boolean(state.isCompactHover) }),
    cmd('Switch to Top Bar', 'layout_top'),
    cmd(right ? 'Move Sidebar to Left' : 'Move Sidebar to Right', 'flip_sidebar_side'),
    SEP,
  ];
  if (!state.isPrivate && spaceById(spaceId)) {
    items.push(cmd('Edit Space…', 'open_space_edit', { arg: spaceId }));
  }
  items.push(
    cmd('Theme…', 'open_theme'),
    cmd('Library…', 'open_library', { arg: libraryArg() }),
    cmd('Settings…', 'open_settings'),
    SEP,
    cmd('New Private Window', 'new_private_window'),
    cmd('Toggle Full Screen', 'toggle_fullscreen'),
  );
  return { shape: null, items: items.filter(Boolean) };
}

function barMenuSpec() {
  const top = state.chromeMode === 'top';
  const items = [
    cmd('New Tab', 'new_tab'),
    cmd('Reopen Closed Tab', 'reopen_closed_tab'),
    SEP,
  ];
  if (top) {
    items.push(
      cmd('Switch to Sidebar', 'layout_sidebar'),
      cmd('Compact Mode', 'toggle_compact'),
    );
  } else if (state.isCompactHover) {
    items.push(
      cmd('Compact Mode', 'toggle_compact', { checked: true }),
      cmd('Switch to Sidebar', 'layout_sidebar'),
      cmd('Switch to Top Bar', 'layout_top'),
    );
  } else {
    items.push(
      cmd('Show Sidebar', 'toggle_collapse'),
      cmd('Compact Mode', 'toggle_compact'),
      cmd('Switch to Top Bar', 'layout_top'),
    );
  }
  items.push(
    SEP,
    cmd('Theme…', 'open_theme'),
    cmd('Library…', 'open_library', { arg: libraryArg() }),
    cmd('Settings…', 'open_settings'),
    SEP,
    cmd('New Private Window', 'new_private_window'),
    cmd('Toggle Full Screen', 'toggle_fullscreen'),
  );
  return { shape: null, items };
}

// Draws a spec into the in-page menu. Every pick re-checks the shape.
function renderMenu(spec, at) {
  const checks = spec.items.some((x) => x.type === 'item' && x.checked !== undefined);
  tabMenu.classList.toggle('has-checks', checks);
  const nodes = spec.items.map((x) => {
    if (x.type === 'sep') {
      const s = el('div', 'tab-menu-sep');
      s.setAttribute('role', 'separator');
      return s;
    }
    if (x.type === 'head') return el('div', 'tab-menu-head', x.label);
    const b = el('button', 'tab-menu-item');
    b.type = 'button';
    b.tabIndex = -1;
    b.setAttribute('role', x.checked !== undefined ? 'menuitemcheckbox' : 'menuitem');
    if (x.checked !== undefined) b.setAttribute('aria-checked', String(Boolean(x.checked)));
    if (checks) {
      const mark = el('span', 'tab-menu-check');
      if (x.checked) mark.append(svg(ICON.check));
      b.append(mark);
    }
    b.append(el('span', 'tab-menu-text', x.label));
    if (x.disabled) b.disabled = true;
    b.addEventListener('click', () => {
      const live = menu && (spec.shape === null || stripShape(state) === spec.shape);
      closeMenu(false);
      if (!live) return;
      if (x.local === 'editSpace') {
        // Anchored as the … button is, so the popover opens beside the sidebar.
        const pane = [...track.children].find((p) => p._d && p._d.id === x.spaceId);
        const btn = pane && $('.space-edit-btn', pane);
        if (btn) openPopover('space-edit', x.spaceId, btn);
        else openPopoverAt('space-edit', x.spaceId, at.x, at.y);
        return;
      }
      send(x.method, x.payload);
    });
    return b;
  });
  tabMenu.replaceChildren(...nodes);
}

// In the bars the spec goes to the native popover; local items stay here.
function openNativeMenu(spec, x, y) {
  const items = spec.items
    .filter((it) => !it.local)
    .map(({ toast: _t, ...rest }) => rest);
  openPopoverAt('menu', JSON.stringify({ shape: spec.shape, items }), x, y);
}

function menuItems() {
  return $$('.tab-menu-item:not(:disabled)', tabMenu);
}

function openMenu(spec, trigger, x, y, byKeyboard) {
  if (hasBridge || state.chromeMode !== 'sidebar') {
    openNativeMenu(spec, x, y);
    return;
  }
  clearTimeout(tabMenu._hideTimer);
  dlMenuOpen = Boolean(trigger && trigger.closest && trigger.closest('.download-chip'));
  syncDownloadExpanded();
  menu = { shape: spec.shape, trigger };
  renderMenu(spec, { x, y });
  tabMenu.hidden = false;
  // Measure, then clamp inside the sidebar viewport; flip at the edges.
  const w = tabMenu.offsetWidth;
  const h = tabMenu.offsetHeight;
  const flipX = x + w > innerWidth - MENU_EDGE;
  const flipY = y + h > innerHeight - MENU_EDGE;
  const left = Math.max(MENU_EDGE, Math.min(flipX ? x - w : x, innerWidth - w - MENU_EDGE));
  const top = Math.max(MENU_EDGE, Math.min(flipY ? y - h : y, innerHeight - h - MENU_EDGE));
  tabMenu.style.setProperty('--menu-x', `${Math.round(left)}px`);
  tabMenu.style.setProperty('--menu-y', `${Math.round(top)}px`);
  tabMenu.style.setProperty('--menu-origin', `${flipY ? 'bottom' : 'top'} ${flipX ? 'right' : 'left'}`);
  void tabMenu.offsetWidth;
  tabMenu.classList.add('open');
  const first = menuItems()[0];
  if (byKeyboard && first) first.focus();
  else tabMenu.focus({ preventScroll: true });
}

function closeMenu(restoreFocus) {
  if (!menu) return;
  const trigger = menu.trigger;
  menu = null;
  if (dlMenuOpen) {
    dlMenuOpen = false;
    syncDownloadExpanded();
  }
  tabMenu.classList.remove('open');
  tabMenu._hideTimer = setTimeout(() => {
    tabMenu.hidden = true;
    tabMenu.replaceChildren();
  }, 150);
  if (restoreFocus && trigger && trigger.isConnected) trigger.focus();
}

// One handler for every surface. A text field keeps its own editing menu;
// a Space button keeps its edit popover (it handles the event first).
document.addEventListener('contextmenu', (e) => {
  const t = e.target;
  if (e.defaultPrevented || !(t instanceof Element)) return;
  if (t.closest('input, textarea, [contenteditable="true"]')) return;
  if (tabMenu.contains(t)) {
    e.preventDefault();
    return;
  }
  const extNode = t.closest('.side-ext-btn, .top-ext-btn');
  const tabNode = t.closest('.tab-row, .pin-tile, .pin-folder-tab, .split-half, .top-tab, .top-pin-btn');
  const dlNode = t.closest('.download-chip');
  let spec = null;
  let anchor = extNode || tabNode || dlNode;
  if (extNode && extNode._d) {
    if (hasBridge) {
      e.preventDefault();
      closeMenu(false);
      send('ass.chrome.openExtensionMenu', {
        id: extNode._d.id,
        x: Math.round(e.clientX),
        y: Math.round(e.clientY),
      });
      return;
    }
    spec = extMenuSpec(extNode._d);
  } else if (tabNode && tabNode._d) {
    spec = tabMenuSpec(tabNode._d);
  } else if (dlNode && dlNode._d) {
    spec = downloadMenuSpec(dlNode._d);
  } else if (t.closest('.sidebar')) {
    const pane = t.closest('.space-pane');
    spec = sidebarMenuSpec(pane && pane._d ? pane._d.id : state.activeSpaceId);
    anchor = t.closest('button, .space-pane, .sidebar');
  } else if (t.closest('.top-chrome, .hbar')) {
    spec = barMenuSpec();
    anchor = t.closest('button, .top-chrome, .hbar');
  }
  if (!spec) return;
  e.preventDefault();
  // Ctrl+click on macOS arrives as button 0 with ctrlKey; the menu key does not.
  const byKeyboard = (e.button !== 2 && !e.ctrlKey) || (e.clientX === 0 && e.clientY === 0);
  if (byKeyboard && anchor) {
    const r = anchor.getBoundingClientRect();
    openMenu(spec, anchor, r.left + 12, Math.min(r.bottom - 4, innerHeight - 4), true);
  } else {
    openMenu(spec, anchor, e.clientX, e.clientY, false);
  }
});

tabMenu.addEventListener('keydown', (e) => {
  const items = menuItems();
  const at = items.indexOf(document.activeElement);
  let next = -1;
  if (e.key === 'ArrowDown') next = (at + 1) % items.length;
  else if (e.key === 'ArrowUp') next = at <= 0 ? items.length - 1 : at - 1;
  else if (e.key === 'Home') next = 0;
  else if (e.key === 'End') next = items.length - 1;
  else if (e.key === 'Escape') {
    e.preventDefault();
    e.stopPropagation();
    closeMenu(true);
    return;
  } else if (e.key === 'Tab') {
    e.preventDefault();
    closeMenu(true);
    return;
  }
  if (next >= 0 && items[next]) {
    e.preventDefault();
    items[next].focus();
  }
});
tabMenu.addEventListener('pointermove', (e) => {
  const item = e.target.closest && e.target.closest('.tab-menu-item');
  if (item && !item.disabled && document.activeElement !== item) item.focus({ preventScroll: true });
});
document.addEventListener('pointerdown', (e) => {
  if (menu && !tabMenu.contains(e.target)) closeMenu(false);
}, true);
window.addEventListener('blur', () => {
  closeMenu(false);
  if (dragCandidate) dragCandidate = null;
  // Never abort an active pointer drag on sidebar WebView blur (e.g. if web
  // viewport focus shifts); pointerup / pointercancel / Escape / buttons===0
  // own drag termination cleanly.
  if (spaceReorder && spaceReorder.active) finishSpaceReorder(false);
  if (extReorder) finishExtReorder(false);
});
window.addEventListener('resize', () => closeMenu(false));
document.addEventListener('scroll', (e) => {
  if (e.target !== tabMenu) closeMenu(false);
}, { capture: true, passive: true });

// --------------------------------------------------------------------------
// Toast
// --------------------------------------------------------------------------
let toastTimer = 0;
function toast() {
  clearTimeout(toastTimer);
  toastTimer = 0;
  if (toastEl) {
    toastEl.classList.remove('show');
    toastEl.hidden = true;
  }
}

function renderRestorePrompt() {
  if (!restoreToastEl) return;
  const rp = !state.isPrivate ? state.restorePrompt : null;
  const show = Boolean(rp && rp.tabCount > 0);
  if (show && restoreMsgEl) {
    const noun = rp.tabCount === 1 ? 'tab' : 'tabs';
    restoreMsgEl.textContent = `Session paused · ${rp.tabCount} ${noun}`;
  }
  restoreToastEl.inert = !show;
  restoreToastEl.setAttribute('aria-hidden', String(!show));
  restoreToastEl.classList.toggle('show', show);
}

restoreBtnEl?.addEventListener('click', () => {
  send('ass.chrome.restorePreviousSession');
});
restoreDismissEl?.addEventListener('click', () => {
  send('ass.chrome.dismissRestorePrompt');
});

// --------------------------------------------------------------------------
// Static controls (wired per root so lazily-mounted modes wire once cleanly)
// --------------------------------------------------------------------------
function flashDone(b) {
  if (!b.closest('.addr-actions')) return;
  b.classList.add('is-done');
  clearTimeout(b._doneTimer);
  b._doneTimer = setTimeout(() => b.classList.remove('is-done'), 1200);
}
wireStaticControls = function wireStaticRoot(root) {
  if (!root || root.dataset.wiredStatic === '1') return;
  root.dataset.wiredStatic = '1';
  wireAddressControls(root);
  for (const b of $$('[data-open-library]', root)) b.addEventListener('click', openLibrary);
  for (const b of $$('[data-site-controls]', root)) {
    b.addEventListener('click', () => openPopover('site', '', b));
  }
  for (const b of $$('[data-space-new]', root)) {
    b.addEventListener('click', (e) => {
      if (state.spaces.length >= MAX_SPACES) return;
      send('ass.chrome.beginDraftSpace', {});
      openPopover('space-new', '__draft__', e.currentTarget);
    });
  }
  for (const b of $$('[data-open-extensions]', root)) {
    b.addEventListener('click', () => send('ass.chrome.openExtensions'));
  }
  for (const b of $$('[data-nav]', root)) {
    b.addEventListener('click', () => send('ass.chrome.nav', { action: b.dataset.nav }));
  }
  for (const b of $$('[data-toggle-sidebar]', root)) b.addEventListener('click', () => send('ass.chrome.toggleSidebar'));
  for (const b of $$('[data-use-sidebar]', root)) b.addEventListener('click', () => send('ass.chrome.setLayout', { layout: 'sidebar' }));
  for (const b of $$('[data-new-tab]', root)) b.addEventListener('click', openNewTabBar);
  for (const b of $$('[data-open-page]', root)) {
    b.addEventListener('click', () => send('ass.chrome.openPage', { page: b.dataset.openPage }));
  }
  for (const b of $$('.addr-actions [data-copy-clean], .addr-actions [data-copy-ai]', root)) {
    b.firstElementChild.classList.add('ico-main');
    b.append(svg(ICON.check, 'ico-check'));
  }
  for (const b of $$('[data-copy-clean]', root)) {
    b.addEventListener('click', (e) => {
      e.stopPropagation();
      if (!state.addressEdit) return;
      send('ass.chrome.copyCleanUrl');
      flashDone(b);
    });
  }
  for (const b of $$('[data-copy-ai]', root)) {
    b.addEventListener('click', (e) => {
      e.stopPropagation();
      if (!state.addressEdit) return;
      send('ass.chrome.copyForAi');
      flashDone(b);
    });
  }
};
wireStaticControls($('.sidebar'));
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    if (drag && drag.active) {
      e.preventDefault();
      finishPointerDrag(false);
      return;
    }
    if (spaceReorder && spaceReorder.active) {
      e.preventDefault();
      finishSpaceReorder(false);
      return;
    }
    if (extReorder && extReorder.active) {
      e.preventDefault();
      finishExtReorder(false);
      return;
    }
    if (menu) {
      e.preventDefault();
      closeMenu(true);
      return;
    }
  }
  if (e.ctrlKey && !e.metaKey && !e.altKey && /^[1-9]$/.test(e.key)) {
    const sp = state.spaces[Number(e.key) - 1];
    if (sp) {
      e.preventDefault();
      requestSpace(sp.id, false);
    }
  }
});

// --------------------------------------------------------------------------
// Preview (no bridge): a local sample state for headless rendering only.
// --------------------------------------------------------------------------
const preview = {
  state: null,
  handle(method, p = {}) {
    const s = this.state;
    if (!s) return;
    console.debug(`preview ${method} ${JSON.stringify(p)}`);
    const tab = (i) => s.tabs.find((t) => t.index === i);
    const reindex = () => s.tabs.forEach((t, i) => { t.index = i; });
    const activate = (i) => s.tabs.forEach((t) => { t.active = t.index === i; });
    switch (method) {
      case 'ass.chrome.activateTab': activate(p.index); break;
      case 'ass.chrome.closeTab': s.tabs = s.tabs.filter((t) => t.index !== p.index); reindex(); break;
      case 'ass.chrome.togglePin': if (tab(p.index)) tab(p.index).pinned = !tab(p.index).pinned; break;
      case 'ass.chrome.setTabPinned': if (tab(p.index)) tab(p.index).pinned = p.pinned; break;
      case 'ass.chrome.moveTabToSpace':
        if (tab(p.index)) Object.assign(tab(p.index), { pinned: false, spaceId: p.spaceId });
        break;
      case 'ass.chrome.shareTabWithAgent':
        if (tab(p.index)) {
          const on = p.shared !== false;
          tab(p.index).isShared = on;
          if (!on) tab(p.index).isAgent = false;
        }
        break;
      case 'ass.chrome.duplicateTab': {
        const src = tab(p.index);
        if (!src) return;
        s.tabs.splice(p.index + 1, 0, { ...src, pinned: false });
        reindex();
        activate(p.index + 1);
        break;
      }
      case 'ass.chrome.closeOtherTabs': {
        const keep = tab(p.index);
        if (!keep) return;
        s.tabs = s.tabs.filter((t) => t === keep || t.pinned || t.spaceId !== keep.spaceId);
        reindex();
        break;
      }
      case 'ass.chrome.openCommandBar':
        if (p.mode === 'new_tab') this.handle('ass.chrome.newTab');
        else focusAddress();
        return;
      case 'ass.chrome.toggleMuteTab': if (tab(p.index)) tab(p.index).isMuted = !tab(p.index).isMuted; break;
      case 'ass.chrome.moveTab': {
        const [m] = s.tabs.splice(p.fromIndex, 1);
        s.tabs.splice(p.toIndex, 0, m);
        reindex();
        break;
      }
      case 'ass.chrome.newTab':
        s.tabs.push({ index: 0, spaceId: s.activeSpaceId, title: 'New tab', url: 'ass://start', host: '', pinned: false, active: false });
        reindex();
        activate(s.tabs.length - 1);
        break;
      case 'ass.chrome.selectSpace': s.activeSpaceId = p.id; break;
      case 'ass.chrome.restorePreviousSession':
      case 'ass.chrome.dismissRestorePrompt':
        s.restorePrompt = null;
        break;
      case 'ass.chrome.beginDraftSpace': break;
      case 'ass.chrome.reorderSpaces': {
        if (Array.isArray(p.ids)) {
          const byId = new Map(s.spaces.map((sp) => [sp.id, sp]));
          const nextSpaces = p.ids.map((id) => byId.get(id)).filter(Boolean);
          if (nextSpaces.length === s.spaces.length) s.spaces = nextSpaces;
        }
        break;
      }
      case 'ass.chrome.createSpace': {
        const id = p.name.toLowerCase().replace(/[^a-z0-9]+/g, '-');
        s.spaces.push({ id, ...p });
        s.activeSpaceId = id;
        break;
      }
      case 'ass.chrome.updateSpace': Object.assign(s.spaces.find((x) => x.id === p.id) || {}, p); break;
      case 'ass.chrome.deleteSpace':
        s.spaces = s.spaces.filter((x) => x.id !== p.id);
        s.tabs.forEach((t) => { if (t.spaceId === p.id) t.spaceId = 'personal'; });
        if (s.activeSpaceId === p.id) s.activeSpaceId = 'personal';
        break;
      case 'ass.chrome.splitTabs': {
        const a = tab(p.indexA);
        const b = tab(p.indexB);
        if (!a || !b) return;
        Object.assign(a, { splitId: `s${p.indexA}`, splitIndex: 0 });
        Object.assign(b, { splitId: `s${p.indexA}`, splitIndex: 1, spaceId: a.spaceId, pinned: false });
        s.tabs.splice(s.tabs.indexOf(b), 1);
        s.tabs.splice(s.tabs.indexOf(a) + 1, 0, b);
        reindex();
        break;
      }
      case 'ass.chrome.unsplitTab': {
        const a = tab(p.index);
        if (!a || !a.splitId) return;
        for (const x of s.tabs.filter((y) => y.splitId === a.splitId)) {
          delete x.splitId;
          delete x.splitIndex;
        }
        break;
      }
      case 'ass.chrome.swapSplit': {
        const a = tab(p.index);
        if (!a || !a.splitId) return;
        for (const x of s.tabs.filter((y) => y.splitId === a.splitId)) x.splitIndex = x.splitIndex ? 0 : 1;
        break;
      }
      case 'ass.chrome.runCommand':
        if (p.command === 'layout_top') {
          s.chromeMode = 'top';
          s.isCompactHover = false;
        } else if (p.command === 'layout_sidebar') {
          s.chromeMode = 'sidebar';
          s.isCompactHover = false;
        } else if (p.command === 'toggle_collapse') {
          if (s.isCompactHover) {
            s.isCompactHover = false;
            s.chromeMode = 'sidebar';
          } else {
            s.chromeMode = s.chromeMode === 'sidebar' ? 'collapsed' : 'sidebar';
          }
        } else if (p.command === 'toggle_compact') {
          s.isCompactHover = !s.isCompactHover;
          s.chromeMode = s.isCompactHover ? 'collapsed' : 'sidebar';
        } else if (p.command === 'flip_sidebar_side') {
          s.sidebarSide = s.sidebarSide === 'right' ? 'left' : 'right';
        } else {
          return;
        }
        break;
      case 'ass.chrome.toggleSidebar':
        s.isCompactHover = false;
        s.chromeMode = s.chromeMode === 'sidebar' ? 'collapsed' : 'sidebar';
        break;
      case 'ass.chrome.setLayout':
        s.isCompactHover = false;
        s.chromeMode = p.layout;
        break;
      case 'ass.chrome.setShieldLevel': s.shieldLevel = p.level; break;
      case 'ass.chrome.decideApproval': s.pendingApproval = null; break;
      case 'ass.chrome.setAgentPaused':
        if (s.activeAgentTab) s.activeAgentTab.paused = Boolean(arg?.paused);
        break;
      case 'ass.chrome.stopAgent':
        s.activeAgentTab = null;
        break;
      case 'ass.chrome.dismissDownload': s.recentDownload = null; break;
      case 'ass.chrome.createPinFolder': {
        if (!Array.isArray(s.pinTree)) s.pinTree = [];
        s.pinTree.push({
          id: `fld_preview_${Date.now()}`,
          kind: 'folder',
          title: p.title || 'New Folder',
          spaceId: p.spaceId || s.activeSpaceId,
          expanded: true,
          children: [],
        });
        break;
      }
      case 'ass.chrome.togglePinFolder': {
        const flip = (nodes) => {
          for (const n of (nodes || [])) {
            if ((n.kind || n.type) === 'folder' && n.id === p.id) n.expanded = Boolean(p.expanded);
            if (n.children) flip(n.children);
          }
        };
        flip(s.pinTree);
        break;
      }
      case 'ass.chrome.archiveTab': {
        const cur = tab(p.index);
        if (cur && !cur.pinned) {
          if (!Array.isArray(s.archivedTabs)) s.archivedTabs = [];
          s.archivedTabs.unshift({
            id: `arc_${Date.now()}`,
            title: cur.title,
            url: cur.url,
            host: cur.host,
            spaceId: cur.spaceId,
            archivedAtMs: Date.now(),
          });
          s.tabs = s.tabs.filter((x) => x !== cur);
          reindex();
        }
        break;
      }
      case 'ass.chrome.restoreArchivedTab': {
        const a = (s.archivedTabs || []).find((x) => x.id === p.id);
        if (a) {
          s.archivedTabs = s.archivedTabs.filter((x) => x.id !== p.id);
          s.tabs.push({
            index: s.tabs.length,
            spaceId: a.spaceId || s.activeSpaceId,
            title: a.title,
            host: a.host,
            url: a.url,
            pinned: false,
            active: true,
          });
          reindex();
        }
        break;
      }
      case 'ass.chrome.dismissArchivedTab':
        s.archivedTabs = (s.archivedTabs || []).filter((x) => x.id !== p.id);
        break;
      case 'ass.chrome.clearArchivedTabs':
        s.archivedTabs = (s.archivedTabs || []).filter((x) => (x.spaceId || 'personal') !== p.spaceId);
        break;
      case 'ass.chrome.clearSpaceTabs':
        s.tabs = s.tabs.filter((t) => t.pinned || t.active || t.spaceId !== s.activeSpaceId);
        reindex();
        break;
      case 'ass.chrome.openExtension':
        return;
      case 'ass.chrome.openExtensions':
        return;
      case 'ass.chrome.setExtensionPinned':
        if (!p.pinned) s.pinnedExtensions = s.pinnedExtensions.filter((x) => x.id !== p.id);
        break;
      case 'ass.chrome.reorderPinnedExtensions': {
        const ids = Array.isArray(p.ids) ? p.ids : [];
        const byId = new Map(s.pinnedExtensions.map((x) => [x.id, x]));
        const next = ids.map((id) => byId.get(id)).filter(Boolean);
        if (next.length === s.pinnedExtensions.length) s.pinnedExtensions = next;
        break;
      }
      default: return;
    }
    receiveState(JSON.parse(JSON.stringify(s)));
  },
  start() {
    const q = new URLSearchParams(location.search);
    const tone = q.get('tone');
    if (window.assTheme && (tone === 'light' || tone === 'dark')) {
      window.assTheme.apply({ ...window.assTheme.DEFAULT, tone });
    }
    const mode = ['sidebar', 'collapsed', 'top'].includes(q.get('mode')) ? q.get('mode') : 'sidebar';
    const t = (spaceId, title, host, ramMb, extra = {}) => ({
      index: 0, spaceId, title, host, url: `https://${host}/`, pinned: false, active: false,
      isLoading: false, isAudible: false, isMuted: false, isDiscarded: false, isAgent: false, ramMb, ...extra,
    });
    const priv = q.get('private') === '1';
    const split = q.get('split') === '1';
    const tabs = priv
      ? [
        t('private', 'Chromium Code Search', 'source.chromium.org', 142, { active: true }),
        t('private', 'Weekend reading list', 'reader.example', 61),
      ]
      : [
        t('personal', 'GitHub', 'github.com', 96, { pinned: true }),
        t('personal', 'Calendar', 'calendar.example', 61, { pinned: true }),
        t('personal', 'Mail', 'mail.example', 74, { pinned: true }),
        t('personal', 'Chromium Code Search', 'source.chromium.org', 142, { active: true }),
        t('personal', 'Lo-fi radio — live', 'www.youtube.com', 238, { isAudible: true }),
        ...(split
          ? [
            t('personal', 'Notion — Degen Mode', 'notion.so', 120, { splitId: 's1', splitIndex: 0 }),
            t('personal', 'Bullet on X', 'x.com', 98, { splitId: 's1', splitIndex: 1 }),
          ]
          : []),
        t('personal', 'Pricing — Acme Compute with a long title that truncates', 'acme.dev', 118, { isAgent: true, agentTabId: 7 }),
        t('personal', 'Rust reference: ownership', 'doc.rust-lang.org', 54, { isLoading: true }),
        t('personal', 'Weekend reading list', 'reader.example', 0, { isDiscarded: true }),
        t('work', 'Quarterly plan', 'docs.example', 88),
        t('work', 'Design review notes', 'notes.example', 67, { isMuted: true }),
        t('research', 'Scroll snap — MDN', 'developer.mozilla.org', 79),
      ];
    tabs.forEach((x, i) => { x.index = i; });
    this.state = {
      chromeMode: mode,
      isPrivate: q.get('private') === '1',
      isFullscreen: q.get('fullscreen') === '1',
      ramInspector: true,
      totalRamMb: tabs.reduce((n, x) => n + x.ramMb, 0),
      recentDownload: q.get('download') === '1'
        ? { id: 3, filename: 'ass-chromium-158-arm64.dmg', bytes: 84200000, inProgress: false }
        : null,
      canGoBack: true,
      canGoForward: false,
      isLoading: false,
      isInsecure: q.get('insecure') === '1',
      addressDisplay: q.get('insecure') === '1' ? 'Not secure · source.chromium.org' : 'source.chromium.org/chromium',
      addressEdit: `${q.get('insecure') === '1' ? 'http' : 'https'}://source.chromium.org/chromium/chromium/src`,
      activeAssHost: '',
      // A private window's wire shape: no Spaces, every tab in 'private'.
      spaces: priv ? [] : [
        { id: 'personal', name: 'Personal', icon: 'circle', profileLabel: 'Personal', themeId: 'inherit' },
        { id: 'work', name: 'Work', icon: 'briefcase', profileLabel: 'Work', themeId: 'inherit' },
        { id: 'research', name: 'Research', icon: 'spark', profileLabel: 'Personal', themeId: 'inherit' },
      ],
      profiles: priv ? [] : ['Personal', 'Work'],
      activeSpaceId: priv ? 'private' : 'personal',
      isCompactHover: q.get('compact') === '1',
      shieldLevel: 'standard',
      tabs,
      activeAgentTab: q.get('whisper') === '1'
        ? { agentId: '42', tabId: 7, clientName: 'Claude Code', paused: q.get('paused') === '1' }
        : null,
      pendingApproval: q.get('handoff') === '1'
        ? {
            kind: 'handoff',
            handoffId: '9',
            agentId: '42',
            clientName: 'Claude Code',
            fromSpace: 'personal',
            toSpace: 'agent',
            peerSummary: 'personal → agent · https://github.com',
          }
        : q.get('approval') === '1'
        ? { kind: 'connection', agentId: '42', clientName: 'Agent CLI', peerSummary: 'agent-cli · PID 4242' }
        : null,
      restorePrompt: q.get('restore') === '1'
        ? { tabCount: 3, spaceCount: 2 }
        : null,
      sidebarSide: q.get('side') === 'right' ? 'right' : 'left',
      pinnedExtensions: q.get('ext') === '1'
        ? [
          { id: 'passwords', name: '1Password' },
          { id: 'blocker', name: 'uBlock Origin Lite' },
          { id: 'notes', name: 'React DevTools' },
        ]
        : [],
    };
    receiveState(JSON.parse(JSON.stringify(this.state)));
    const open = q.get('open');
    requestAnimationFrame(() => {
      if (open === 'menu') {
        const row = $('.space-pane.is-current .tab-row.active');
        if (row) {
          const r = row.getBoundingClientRect();
          openMenu(tabMenuSpec(row._d), row, r.left + 40, r.top + r.height / 2, false);
        }
      } else if (open === 'sidemenu') {
        const pane = $('.space-pane.is-current');
        if (pane) {
          const r = pane.getBoundingClientRect();
          openMenu(sidebarMenuSpec(pane._d.id), pane, r.left + 24, r.bottom - 140, false);
        }
      }
    });
  },
};

// --------------------------------------------------------------------------
// Start
// --------------------------------------------------------------------------
if (hasBridge) {
  document.documentElement.dataset.live = '1';
  // Live app: never sample data. Without the theme bridge nothing renders.
  const api = window.assTheme;
  if (!api) throw new Error('ass-chrome: apply.js bridge missing');
  const finishExternalBlend = () => {
    clearTimeout(externalBlendTimer);
    externalBlendTimer = 0;
    externalBlendActive = false;
    isColorBlending = false;
    canonicalThemeDirty = false;
    if (typeof api.clearLiveBlend === 'function') api.clearLiveBlend(canonicalTheme);
    else if (canonicalTheme) api.apply(canonicalTheme);
    document.documentElement.classList.remove('is-blending');
  };
  api.addWebUIListener('ass-theme-changed', (theme) => {
    canonicalTheme = theme;
    if (nativeSwipe.active || spaceSpring.raf || externalBlendActive || (drag && drag.active)) {
      canonicalThemeDirty = true;
      return;
    }
    clearTimeout(blendClearTimer);
    blendClearTimer = 0;
    canonicalThemeDirty = false;
    const wasBlending = isColorBlending;
    isColorBlending = false;
    spaceColorSnapshot = null;
    if (wasBlending) {
      scheduleChromeBlendIpc({ clear: true }, true);
      if (typeof api.clearLiveBlend === 'function') {
        api.clearLiveBlend(theme);
      } else {
        api.apply(theme);
      }
      document.documentElement.classList.remove('is-blending');
    } else {
      api.apply(theme);
    }
  });
  api.addWebUIListener('ass-theme-blend', (blend) => {
    if (body.dataset.compactOverlay === 'true' || state.chromeMode === 'sidebar' || nativeSwipe.active || spaceSpring.raf) return;
    if (!blend || blend.clear) {
      finishExternalBlend();
      return;
    }
    externalBlendActive = true;
    isColorBlending = true;
    clearTimeout(externalBlendTimer);
    externalBlendTimer = setTimeout(finishExternalBlend, 2500);
    if (typeof api.applyLiveBlend === 'function') api.applyLiveBlend(blend);
  });
  api.addWebUIListener('ass-chrome-state', receiveState);
  api.addWebUIListener('ass-wheel-phase', onNativeWheelPhase);
  api.sendWithPromise('ass.getTheme').then((theme) => {
    canonicalTheme = theme;
    api.apply(theme);
  }).catch(() => {});
  api.sendWithPromise('ass.chrome.getState').then(receiveState).catch(() => {});
  setTimeout(() => { body.dataset.hydrated = 'true'; }, 120);
} else {
  preview.start();
}
