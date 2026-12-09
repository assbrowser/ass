// ass command bar (chrome://ass-cmdk/?mode=navigate|new_tab&prefill=0|1).
//
// One input over the browser window: go to an address, open a local file,
// search, switch to an open tab in any Space, open a bookmark or a page from
// history, switch Space, or run a command.
// Every node is built with createElement / textContent (trusted-types 'none').
//
// Messages sent: ass.getTheme, ass.chrome.getState, ass.cmdk.query (promise,
// via apply.js), ass.cmdk.navigate, ass.cmdk.runAction, ass.cmdk.close,
// ass.chrome.activateTab, ass.chrome.selectSpace.
// Listens to: ass-chrome-state, ass-theme-changed.
//
// Opened without chrome.send (file:// or loopback preview), it renders sample
// tabs, Spaces, bookmarks and history so the page can be screenshotted on its own.

(() => {
  'use strict';

  const SVG_NS = 'http://www.w3.org/2000/svg';
  const api = window.assTheme;
  const hasBridge = typeof chrome !== 'undefined' && typeof chrome.send === 'function';

  const params = new URLSearchParams(location.search);
  const rawMode = params.get('mode');
  const isMruMode = rawMode === 'mru';
  const mruDir = params.get('dir') === 'prev' ? -1 : 1;
  const mode = rawMode === 'new_tab' ? 'new_tab' : isMruMode ? 'mru' : 'navigate';
  const wantPrefill = !isMruMode && params.get('prefill') === '1';

  // ------------------------------------------------------------------ icons
  // Same 16-unit path data as webui/chrome/chrome.js (this host serves only
  // index.html, cmdk.css, cmdk.js and the shared resources).

  // The 36 Space icons backed by vendored MIT Kubai Line icons. Identical map in
  // webui/chrome/chrome.js, webui/popover/popover.js, and webui/library/library.js.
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
  const SPACE_ICON_ALIASES = { spark: 'sparkle' };
  const SPACE_ICONS = Object.fromEntries(SPACE_ICON_LIST.map(([id, , k]) => [id, k]));

  const ICON = {
    search: 'search',
    url: 'globe',
    file: 'file',
    command: 'zap',
    home: 'home',
    palette: 'contrast',
    gear: 'settings',
    agent: 'orbit',
    sidebar: 'sidebar',
    top: 'app-window',
    link: 'link-2',
    copy: 'copy',
    broom: 'brush-cleaning',
    mask: 'glasses',
    expand: 'expand',
    puzzle: 'puzzle',
    bookmark: 'bookmark',
    history: 'history',
    download: 'download',
  };

  function svg(iconName, className) {
    return window.assIcons.create(iconName || 'circle', { className });
  }

  const spaceIcon = (id, className) =>
    svg(SPACE_ICONS[SPACE_ICON_ALIASES[id] || id] || SPACE_ICONS.circle, className);

  function arrowRightSvg() {
    const node = document.createElementNS(SVG_NS, 'svg');
    node.setAttribute('viewBox', '0 0 16 16');
    node.setAttribute('aria-hidden', 'true');
    const path = document.createElementNS(SVG_NS, 'path');
    path.setAttribute('d', 'M3 8h10M9 4l4 4-4 4');
    node.append(path);
    return node;
  }

  function el(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== undefined) node.textContent = text;
    return node;
  }

  // -------------------------------------------------------------- commands

  const COMMANDS = [
    { action: 'new_start', title: 'Open Start Page', icon: 'home', words: 'new tab home' },
    { action: 'little_window', title: 'Open Little Window', icon: 'top', keys: ['⌘', '⌥', 'N'], words: 'mini floating little ass peek' },
    { action: 'theme', title: 'Customize Theme & Art', icon: 'palette', words: 'colors dots appearance ass://theme' },
    { action: 'settings', title: 'Open Settings', icon: 'gear', keys: ['⌘', ','], words: 'preferences options' },
    { action: 'agents', title: 'AI Agents & MCP', icon: 'agent', words: 'mcp agent automation ass://agents' },
    { action: 'toggle_sidebar', title: 'Toggle Sidebar', icon: 'sidebar', keys: ['⌘', 'S'], words: 'hide show collapse' },
    { action: 'layout_top', title: 'Switch to Top Tabs', icon: 'top', words: 'layout horizontal tab strip', when: (s) => s.chromeMode !== 'top' },
    { action: 'layout_sidebar', title: 'Switch to Sidebar Tabs', icon: 'sidebar', words: 'layout vertical', when: (s) => s.chromeMode === 'top' },
    { action: 'copy_clean', title: 'Copy Clean URL', icon: 'link', keys: ['⌘', '⇧', 'C'], words: 'link share tracking' },
    { action: 'copy_ai', title: 'Copy Page for AI', icon: 'copy', keys: ['⌘', '⇧', 'A'], words: 'markdown llm text' },
    { action: 'clear_space', title: 'Clear Unpinned Tabs', icon: 'broom', words: 'close tidy clean space' },
    { action: 'new_private', title: 'New Private Window', icon: 'mask', keys: ['⌘', '⇧', 'N'], words: 'incognito' },
    { action: 'fullscreen', title: 'Toggle Full Screen', icon: 'expand', keys: ['⌃', '⌘', 'F'], words: 'full screen' },
    { action: 'extensions', title: 'Manage Extensions', icon: 'puzzle', words: 'addons plugins' },
    { action: 'history', title: 'Open History', icon: 'history', keys: ['⌘', 'Y'], words: 'browsing recent visited ass://history' },
    { action: 'downloads', title: 'Open Downloads', icon: 'download', keys: ['⌘', '⇧', 'J'], words: 'files saved downloads ass://downloads' },
  ];

  // ----------------------------------------------------------------- state

  let state = { tabs: [], mruTabs: [], spaces: [], activeSpaceId: '', addressEdit: '', chromeMode: 'sidebar', isPrivate: false };
  let items = [];
  let selected = 0;
  let mruInitialized = false;
  let typed = false;
  let prefilled = false;
  let done = false;
  let kbNav = false;
  let userNavigatedList = false;
  let lastPt = null;
  // Bookmarks, history, and ranked results from ass.cmdk.query. Only the
  // answer to the latest request (querySeq) is kept; late responses drop.
  let remote = { query: null, results: [], bookmarks: [], history: [] };
  let querySeq = 0;
  let queryTimer = 0;
  const QUERY_DEBOUNCE_MS = 65;
  const REMOTE_MAX = 5;

  // Inline URL autocomplete state: while active, input.value is
  // autoComplete.completed with [typed.length, completed.length] highlighted.
  let autoComplete = null;
  let isComposing = false;
  let suppressAutocomplete = false;
  let lastInputForward = false;
  let lastKeyWasDelete = false;
  let prevTypedValue = '';

  const input = document.querySelector('[data-input]');
  const list = document.querySelector('[data-list]');
  const scrim = document.querySelector('[data-scrim]');
  const badge = document.querySelector('[data-mode-badge]');
  const fieldIco = document.querySelector('.field-ico');

  for (const kind of ['search', 'url', 'file', 'command']) {
    fieldIco.append(svg(ICON[kind], 'ico-' + kind));
  }
  badge.textContent = isMruMode ? 'Recent Tabs' : mode === 'new_tab' ? 'New Tab' : 'Go to';
  badge.hidden = false;
  if (isMruMode) {
    document.documentElement.dataset.mru = '1';
    const palette = document.querySelector('.palette');
    if (palette) palette.setAttribute('aria-label', 'Recent Tabs Switcher');
    input.readOnly = true;
    input.value = 'Recent Tabs';
    input.setAttribute('aria-label', 'Recent Tabs Switcher');
    const escKey = document.querySelector('.key-esc');
    if (escKey) escKey.textContent = '⌃tab';
    const foot = document.querySelector('.foot');
    if (foot) {
      foot.replaceChildren(
        (() => {
          const h = el('span', 'hint');
          h.append(el('kbd', 'key', '⌃Tab'), document.createTextNode('Cycle'));
          return h;
        })(),
        (() => {
          const h = el('span', 'hint');
          h.append(el('kbd', 'key', '↵'), document.createTextNode('Switch'));
          return h;
        })(),
        (() => {
          const h = el('span', 'hint');
          h.append(el('kbd', 'key', 'esc'), document.createTextNode('Cancel'));
          return h;
        })(),
      );
    }
  }

  function send(method, payload) {
    if (hasBridge) chrome.send(method, payload === undefined ? [] : [payload]);
    else console.info('[cmdk preview]', method, payload === undefined ? '' : JSON.stringify(payload));
  }

  // Navigate and runAction close the bar from the native side; tab and Space
  // switches close it here.
  function close() {
    if (done) return;
    done = true;
    send('ass.cmdk.close');
  }

  // ------------------------------------------------------------ classifying

  function isFileInput(s) {
    return /^(\/|~\/|file:\/\/)/i.test(s);
  }

  function isUrlInput(s) {
    if (/\s/.test(s)) return false;
    if (/^(https?|ass|chrome|about):/i.test(s)) return true;
    if (/^localhost(:\d+)?([/?#]|$)/i.test(s)) return true;
    if (/^\d{1,3}(\.\d{1,3}){3}(:\d+)?([/?#]|$)/.test(s)) return true;
    return /^([a-z0-9-]+\.)+[a-z]{2,}(:\d+)?([/?#].*)?$/i.test(s);
  }

  function classify(s) {
    if (!s) return 'search';
    if (isFileInput(s)) return 'file';
    if (isUrlInput(s)) return 'url';
    return 'search';
  }

  // --------------------------------------------------------------- matching
  // Substring first (prefix and word starts rank higher), then an in-order
  // character match with few separate runs. Returns null when it does not match.

  const BOUNDARY = /[\s\-_./:?=&#]/;

  function match(q, text) {
    if (!q) return { score: 0, hits: [] };
    const t = String(text || '').toLowerCase();
    if (!t) return null;
    const at = t.indexOf(q);
    if (at >= 0) {
      const edge = at === 0 ? 60 : BOUNDARY.test(t[at - 1]) ? 30 : 0;
      return {
        score: 100 + edge - Math.min(at, 30) - t.length / 200,
        hits: [[at, at + q.length]],
        word: edge > 0,
      };
    }
    const chars = q.replace(/\s+/g, '');
    const hits = [];
    let from = 0;
    let score = 0;
    for (const ch of chars) {
      const found = t.indexOf(ch, from);
      if (found < 0) return null;
      const last = hits[hits.length - 1];
      if (last && last[1] === found) {
        last[1] = found + 1;
        score += 3;
      } else {
        hits.push([found, found + 1]);
        score += found === 0 || BOUNDARY.test(t[found - 1]) ? 2 : -1;
      }
      from = found + 1;
    }
    if (hits.length > Math.max(2, Math.ceil(chars.length / 3))) return null;
    return { score: score - t.length / 200, hits };
  }

  const best = (...ms) => ms.filter(Boolean).sort((a, b) => b.score - a.score)[0] || null;

  // ----------------------------------------------------------- data helpers

  const spaceById = (id) => state.spaces.find((s) => s.id === id);

  function cleanHost(tab) {
    const host = String(tab.host || '').replace(/^www\./i, '');
    if (host) return host;
    const url = String(tab.url || '');
    return url.replace(/^[a-z]+:\/\//i, '').replace(/\/$/, '');
  }

  function isBlankAddress(s) {
    return !s || /^(ass:\/\/start|chrome:\/\/newtab)\/?$/i.test(s.trim());
  }

  function activeTypedRaw() {
    if (autoComplete && input.value === autoComplete.completed) {
      return autoComplete.typed;
    }
    return input.value;
  }

  function buildUrlCompletion(rawTyped, entry) {
    if (!entry || entry.isBlankStart || typeof entry.url !== 'string') return null;
    if (!/^https?:\/\//i.test(entry.url)) return null;
    let parsed;
    try {
      parsed = new URL(entry.url);
    } catch {
      return null;
    }
    const qLower = rawTyped.toLowerCase();
    const hostPort = parsed.host.toLowerCase();
    if (!hostPort) return null;

    if (/^https?:\/\//i.test(rawTyped)) {
      const schemePrefix = parsed.protocol.toLowerCase() + '//';
      if (!qLower.startsWith(schemePrefix)) return null;
      const afterScheme = qLower.slice(schemePrefix.length);
      if (!afterScheme) return null;
      const displayHost = afterScheme.startsWith('www.') ? hostPort : hostPort.replace(/^www\./, '');
      const target = afterScheme.includes('/')
        ? displayHost + (parsed.pathname || '/') + (parsed.search || '')
        : displayHost + '/';
      if (!target.toLowerCase().startsWith(afterScheme) || target.length <= afterScheme.length) {
        return null;
      }
      return { typed: rawTyped, completed: rawTyped + target.slice(afterScheme.length), entry };
    }

    const displayHost = qLower.startsWith('www.') ? hostPort : hostPort.replace(/^www\./, '');
    if (!qLower.includes('/')) {
      if (!displayHost.startsWith(qLower)) return null;
      const hostAndSlash = displayHost + '/';
      if (hostAndSlash.length <= rawTyped.length) return null;
      return { typed: rawTyped, completed: rawTyped + hostAndSlash.slice(rawTyped.length), entry };
    }

    const fullDisplay = displayHost + (parsed.pathname || '/') + (parsed.search || '');
    if (!fullDisplay.toLowerCase().startsWith(qLower) || fullDisplay.length <= rawTyped.length) {
      return null;
    }
    return { typed: rawTyped, completed: rawTyped + fullDisplay.slice(rawTyped.length), entry };
  }

  function matchUrlAutocomplete(rawTyped) {
    if (!rawTyped || /\s/.test(rawTyped) || isFileInput(rawTyped)) return null;
    const qLower = rawTyped.toLowerCase();
    const pinnedTabs = state.tabs.filter((t) => t && t.pinned && !t.isBlankStart);
    const openTabs = state.tabs.filter((t) => t && !t.isBlankStart);
    const pool =
      remote.query === qLower
        ? [...remote.results, ...openTabs, ...remote.bookmarks, ...remote.history]
        : [...pinnedTabs, ...remote.results, ...openTabs, ...remote.bookmarks, ...remote.history];
    for (const entry of pool) {
      const m = buildUrlCompletion(rawTyped, entry);
      if (m) return m;
    }
    return null;
  }

  function applyUrlAutocomplete(rawTyped) {
    const next = matchUrlAutocomplete(rawTyped);
    if (!next) return false;
    if (autoComplete && autoComplete.typed === next.typed && autoComplete.completed === next.completed) {
      autoComplete = next;
      return true;
    }
    autoComplete = next;
    input.value = next.completed;
    try {
      input.setSelectionRange(next.typed.length, next.completed.length);
    } catch {
      // Ignore if input is non-selectable or detached.
    }
    return true;
  }

  // ------------------------------------------------------------ build items

  function primaryItem(raw, acMatch) {
    const s = raw.trim();
    if (!s) return null;
    const kind = classify(s);
    const newTabMode = mode === 'new_tab';
    if (acMatch && acMatch.entry && kind === 'url') {
      const entry = acMatch.entry;
      const entryTitle = entry.title && entry.title.trim() ? entry.title.trim() : '';
      const host = cleanHost(entry);
      const distinctTitle =
        entryTitle && entryTitle.toLowerCase() !== host.toLowerCase() ? entryTitle : '';
      return {
        key: 'primary',
        group: '',
        kind: 'url',
        verb: distinctTitle ? '' : newTabMode ? 'Open in new tab' : 'Go to',
        title: distinctTitle || s,
        sub: distinctTitle ? s : '',
        hits: [],
        icon: () => favicon(entry, ICON.url),
        hint: newTabMode ? 'New tab' : 'Open',
        run: (force) =>
          send('ass.cmdk.navigate', {
            input: s,
            newTab: Boolean(force) || newTabMode,
            forceNewTab: Boolean(force),
          }),
      };
    }
    let verb;
    let value = s;
    if (kind === 'file') verb = 'Open local file';
    else if (kind === 'url') verb = newTabMode ? 'Open in new tab' : 'Go to';
    else {
      verb = 'Search for';
      value = '“' + s + '”';
    }
    return {
      key: 'primary',
      group: '',
      kind,
      verb,
      title: value,
      hits: [],
      icon: () => svg(ICON[kind]),
      hint: newTabMode ? 'New tab' : 'Open',
      run: (force) =>
        send('ass.cmdk.navigate', {
          input: s,
          newTab: Boolean(force) || newTabMode,
          forceNewTab: Boolean(force),
        }),
    };
  }

  function tabItems(q) {
    const multiSpace = state.spaces.length > 1;
    const scored = [];
    for (const tab of state.tabs) {
      // The shared empty Start canvas is not a tab a person opened.
      if (tab.isBlankStart) continue;
      if (!q && (tab.active || (tab.spaceId && tab.spaceId !== state.activeSpaceId))) continue;
      const title = tab.title || cleanHost(tab) || 'Untitled';
      const mt = match(q, title);
      const mu = match(q, tab.url);
      const m = best(mt, mu && { score: mu.score * 0.9, hits: [] });
      if (!m) continue;
      scored.push({ tab, title, m: { score: m.score, hits: m === mt ? mt.hits : [] } });
    }
    if (q) scored.sort((a, b) => b.m.score - a.m.score);
    return scored.slice(0, 6).map(({ tab, title, m }) => {
      const other = multiSpace && tab.spaceId && tab.spaceId !== state.activeSpaceId ? spaceById(tab.spaceId) : null;
      return {
        key: 'tab:' + tab.index,
        group: 'Open Tabs',
        kind: 'tab',
        title,
        hits: m.hits,
        sub: cleanHost(tab),
        tab,
        space: other,
        icon: () => favicon(tab),
        switchTab: !tab.active,
        hint: tab.active ? 'Current' : '',
        run: () => {
          if (tab.spaceId && tab.spaceId !== state.activeSpaceId) {
            send('ass.chrome.selectSpace', { id: tab.spaceId });
          }
          send('ass.chrome.activateTab', { index: tab.index });
          close();
        },
      };
    });
  }

  function spaceItems(q) {
    if (state.spaces.length < 2) return [];
    const scored = [];
    for (const space of state.spaces) {
      if (!q && space.id === state.activeSpaceId) continue;
      const m = match(q, space.name);
      if (m) scored.push({ space, m });
    }
    if (q) scored.sort((a, b) => b.m.score - a.m.score);
    return scored.slice(0, 4).map(({ space, m }) => ({
      key: 'space:' + space.id,
      group: 'Spaces',
      kind: 'space',
      title: space.name || 'Space',
      hits: m.hits,
      icon: () => spaceIcon(space.icon),
      hint: space.id === state.activeSpaceId ? 'Current' : 'Switch space',
      run: () => {
        send('ass.chrome.selectSpace', { id: space.id });
        close();
      },
    }));
  }

  function commandItems(q) {
    const scored = [];
    for (const c of COMMANDS) {
      if (c.when && !c.when(state)) continue;
      const mt = match(q, c.title);
      const mw = match(q, c.words);
      const m = best(mt, mw && { score: mw.score * 0.8, hits: [] });
      if (!m) continue;
      scored.push({ c, m: { score: m.score, hits: m === mt ? mt.hits : [], word: m === mt && mt.word } });
    }
    if (q) scored.sort((a, b) => b.m.score - a.m.score);
    return scored.slice(0, q ? 6 : COMMANDS.length).map(({ c, m }) => ({
      key: 'cmd:' + c.action,
      group: 'Quick Actions',
      kind: 'command',
      title: c.title,
      hits: m.hits,
      strong: !!m.word,
      keys: c.keys,
      icon: () => svg(ICON[c.icon]),
      run: () => send('ass.cmdk.runAction', { action: c.action }),
    }));
  }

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

  // Bookmarks or history, matched by the browser for remote.query. While the
  // answer for newer text is on its way they are matched again here, so no
  // row shows that the current text does not match.
  function remoteItems(q, entries, kind, group, seen) {
    const stale = remote.query !== q;
    const out = [];
    for (const entry of entries) {
      if (out.length >= REMOTE_MAX) break;
      const k = urlKey(entry.url);
      if (seen.has(k)) continue;
      const title = entry.title || cleanHost(entry) || entry.url;
      const mt = match(q, title);
      if (stale && !mt && !match(q, entry.url)) continue;
      seen.add(k);
      out.push({
        key: kind + ':' + k,
        group,
        kind,
        title,
        hits: mt ? mt.hits : [],
        sub: cleanHost(entry),
        icon: () => favicon(entry, ICON[kind]),
        hint: mode === 'new_tab' ? 'New tab' : 'Open',
        run: (force) =>
          send('ass.cmdk.navigate', {
            input: entry.url,
            newTab: Boolean(force) || mode === 'new_tab',
            forceNewTab: Boolean(force),
          }),
      });
    }
    return out;
  }

  function cleanEntries(entries) {
    if (!Array.isArray(entries)) return [];
    return entries
      .filter((e) => e && typeof e.url === 'string' && e.url)
      .map((e) => ({
        kind: typeof e.kind === 'string' ? e.kind : '',
        title: typeof e.title === 'string' ? e.title : '',
        url: e.url,
        host: typeof e.host === 'string' ? e.host : '',
        spaceId: typeof e.spaceId === 'string' ? e.spaceId : '',
        index: Number.isInteger(e.index) ? e.index : -1,
        favicon: typeof e.favicon === 'string' ? e.favicon : '',
      }));
  }

  function receiveRemote(sent, res) {
    if (typed) kbNav = true;
    remote = {
      query: sent.toLowerCase(),
      results: cleanEntries(res && res.results),
      bookmarks: cleanEntries(res && res.bookmarks),
      history: cleanEntries(res && res.history),
    };
    if (
      typed &&
      !isMruMode &&
      !isComposing &&
      !suppressAutocomplete &&
      lastInputForward &&
      !userNavigatedList &&
      document.activeElement === input
    ) {
      const currentTyped = activeTypedRaw();
      if (currentTyped.trim().toLowerCase() === remote.query) {
        applyUrlAutocomplete(currentTyped);
      }
    }
    render();
  }

  function query(immediate) {
    clearTimeout(queryTimer);
    if (!hasBridge) return;
    const run = () => {
      if (done) return;
      const seq = ++querySeq;
      const sent = activeTypedRaw().trim();
      api.sendWithPromise('ass.cmdk.query', { query: sent }).then((res) => {
        if (seq !== querySeq || done) return;
        receiveRemote(sent, res);
      }).catch(() => {});
    };
    if (immediate) run();
    else queryTimer = setTimeout(run, QUERY_DEBOUNCE_MS);
  }

  function faviconFallback(fallbackIconName) {
    return fallbackIconName ? svg(fallbackIconName) : el('span', 'fav-dot');
  }

  function favicon(entry, fallbackIconName) {
    if (!entry) return faviconFallback(fallbackIconName);
    const urls = [];
    const fav = typeof entry.favicon === 'string' ? entry.favicon : '';
    if (fav.startsWith('data:image/')) urls.push(fav);
    if (
      hasBridge &&
      !state.isPrivate &&
      typeof entry.url === 'string' &&
      /^https?:\/\//i.test(entry.url)
    ) {
      urls.push(
        'chrome://favicon2/?size=32&scaleFactor=2x&allowGoogleServerFallback=0&forceEmptyDefaultFavicon=1&pageUrl=' +
          encodeURIComponent(entry.url),
      );
    }
    if (!urls.length) return faviconFallback(fallbackIconName);
    const img = el('img');
    img.alt = '';
    img.decoding = 'async';
    let idx = 0;
    const fail = () => {
      idx += 1;
      if (idx < urls.length) img.src = urls[idx];
      else img.replaceWith(faviconFallback(fallbackIconName));
    };
    img.addEventListener('error', fail);
    img.addEventListener('load', () => {
      if (img.naturalWidth === 0) fail();
    });
    img.src = urls[0];
    return img;
  }

  // ----------------------------------------------------------------- render

  function highlighted(text, hits) {
    const node = el('span', 'row-title');
    if (!hits.length) {
      node.textContent = text;
      return node;
    }
    let at = 0;
    for (const [a, b] of hits) {
      if (a > at) node.append(document.createTextNode(text.slice(at, a)));
      node.append(el('mark', '', text.slice(a, b)));
      at = b;
    }
    if (at < text.length) node.append(document.createTextNode(text.slice(at)));
    return node;
  }

  function rowFor(item, i) {
    const row = el('div', 'row');
    row.id = 'cmdk-opt-' + i;
    row.setAttribute('role', 'option');
    row.setAttribute('aria-selected', 'false');
    row.dataset.index = String(i);

    const ico = el('span', 'row-ico');
    ico.append(item.icon());

    const text = el('span', 'row-text');
    const title = highlighted(item.title, item.hits);
    if (item.verb) title.prepend(el('span', 'row-verb', item.verb + ' '));
    text.append(title);
    if (item.sub) text.append(el('span', 'row-sub', item.sub));

    const end = el('span', 'row-end');
    if (item.space) {
      const b = el('span', 'space-badge');
      b.append(
        spaceIcon(item.space.icon),
        el('span', 'space-badge-label', item.space.name || 'Space'),
      );
      end.append(b);
    }
    if (item.switchTab) {
      const sw = el('span', 'tab-switch-badge');
      const arrow = el('span', 'key tab-switch-arrow');
      arrow.setAttribute('aria-hidden', 'true');
      arrow.append(arrowRightSvg());
      sw.append(el('span', 'tab-switch-label', 'Switch to Tab'), arrow);
      end.append(sw);
    } else if (item.keys) {
      for (const k of item.keys) end.append(el('kbd', 'key', k));
    } else if (item.hint) {
      end.append(el('span', 'row-hint', item.hint));
    }

    row.append(ico, text, end);
    return row;
  }

  function buildMruItems() {
    const source = Array.isArray(state.mruTabs) && state.mruTabs.length
      ? state.mruTabs
      : state.tabs.filter((t) => t && !t.dormant && t.index >= 0);
    return source.map((t, idx) => ({
      key: `mru:${t.index}:${idx}`,
      kind: 'mru',
      tab: t,
      group: 'Recent Tabs',
      title: t.title || cleanHost(t) || 'New Tab',
      sub: cleanHost(t),
      hint: t.active ? 'Current' : '',
      space: spaceById(t.spaceId),
      hits: [],
      icon: () => favicon(t),
      run: () => {
        done = true;
        send('ass.chrome.cmdkCommitMru', { index: t.index });
      },
    }));
  }

  function stepMru(delta) {
    if (!isMruMode || !items.length || done) return;
    kbNav = true;
    const next = (selected + delta + items.length) % items.length;
    select(next, true);
  }

  function commitMruSelection() {
    if (!isMruMode || done) return;
    const target = items[selected] || items[0];
    if (target) {
      execute(target, false);
    } else {
      close();
    }
  }

  function render() {
    const rawDisplay = input.value;
    const rawTyped = activeTypedRaw();
    const q = rawTyped.trim().toLowerCase();
    const prevKey = items[selected] && items[selected].key;

    if (isMruMode) {
      items = buildMruItems();
    } else {
      const acMatch = autoComplete && autoComplete.completed === rawDisplay ? autoComplete : null;
      const primary = primaryItem(rawDisplay, acMatch);
      const tabs = tabItems(q);
      const seen = new Set(tabs.map((it) => urlKey(it.tab.url || '')));
      if (acMatch && acMatch.entry && classify(rawDisplay.trim()) === 'url') {
        const acKey = urlKey(acMatch.entry.url);
        const rawUrl = rawDisplay.trim();
        const normUrl = /^https?:\/\//i.test(rawUrl) ? rawUrl : 'https://' + rawUrl;
        if (acKey === urlKey(normUrl)) seen.add(acKey);
      }
      const pages = [
        ...remoteItems(q, remote.bookmarks, 'bookmark', 'Bookmarks', seen),
        ...remoteItems(q, remote.history, 'history', 'History', seen),
      ];
      const commands = commandItems(q);
      // Three or more letters matching a command title at a word start put
      // Quick Actions above bookmarks and history.
      const commandFirst = q.length >= 3 && commands.length > 0 && commands[0].strong;
      items = [
        ...(primary ? [primary] : []),
        ...tabs,
        ...spaceItems(q),
        ...(commandFirst ? [...commands, ...pages] : [...pages, ...commands]),
      ];
    }

    if (!items.length) {
      const empty = el('div', 'list-empty', isMruMode ? 'No open tabs to switch between' : 'Type to search, enter a URL, or run a command');
      empty.setAttribute('role', 'status');
      list.replaceChildren(empty);
    } else {
      const groups = [];
      let current = null;
      items.forEach((item, i) => {
        if (!current || current.name !== item.group) {
          current = { name: item.group, node: el('div', 'group') };
          current.node.setAttribute('role', 'group');
          if (item.group) {
            const label = el('div', 'group-label', item.group);
            label.id = 'cmdk-group-' + groups.length;
            current.node.setAttribute('aria-labelledby', label.id);
            current.node.append(label);
          }
          groups.push(current);
        }
        current.node.append(rowFor(item, i));
      });
      list.replaceChildren(...groups.map((g) => g.node));
    }

    if (isMruMode) {
      let idx = 0;
      if (!mruInitialized && items.length > 0) {
        mruInitialized = true;
        idx = items.length > 1 ? (mruDir < 0 ? items.length - 1 : 1) : 0;
      } else {
        const keep = prevKey ? items.findIndex((it) => it.key === prevKey) : -1;
        idx = keep >= 0 ? keep : 0;
      }
      select(idx, true);
      return;
    }

    const keep = prevKey ? items.findIndex((it) => it.key === prevKey) : -1;
    select(keep >= 0 ? keep : 0, keep >= 0 ? false : true);
  }

  function select(i, scroll) {
    if (!items.length) {
      selected = 0;
      input.removeAttribute('aria-activedescendant');
      syncIcon();
      return;
    }
    selected = Math.max(0, Math.min(items.length - 1, i));
    for (const row of list.querySelectorAll('.row[aria-selected="true"]')) {
      row.setAttribute('aria-selected', 'false');
    }
    const row = list.querySelector('.row[data-index="' + selected + '"]');
    if (row) {
      row.setAttribute('aria-selected', 'true');
      input.setAttribute('aria-activedescendant', row.id);
      if (scroll) row.scrollIntoView({ block: 'nearest' });
    }
    syncIcon();
  }

  function syncIcon() {
    const item = items[selected];
    const kind = item && item.kind === 'command' ? 'command' : classify(input.value.trim());
    if (fieldIco.dataset.kind !== kind) fieldIco.dataset.kind = kind;
  }

  function execute(item, forceNewTab) {
    if (done) return;
    if (!item) {
      if (mode === 'new_tab') {
        done = true;
        send('ass.cmdk.navigate', { input: '', newTab: true, forceNewTab: true });
      } else {
        close();
      }
      return;
    }
    if (item.kind !== 'tab' && item.kind !== 'space') done = true;
    item.run(forceNewTab);
  }

  // ----------------------------------------------------------------- events

  input.addEventListener('compositionstart', () => {
    isComposing = true;
    autoComplete = null;
    lastInputForward = false;
  });

  input.addEventListener('compositionend', () => {
    isComposing = false;
    const raw = input.value;
    const atEnd =
      input.selectionStart === raw.length && input.selectionEnd === raw.length;
    autoComplete = null;
    suppressAutocomplete = false;
    lastInputForward = atEnd && raw.length > 0;
    if (lastInputForward) applyUrlAutocomplete(raw);
    prevTypedValue = activeTypedRaw();
    items = [];
    render();
    list.scrollTop = 0;
    query(false);
  });

  input.addEventListener('input', (e) => {
    typed = true;
    kbNav = true;
    userNavigatedList = false;
    delete fieldIco.dataset.nav;
    const raw = input.value;
    const inputType = typeof e.inputType === 'string' ? e.inputType : '';
    const isDelete =
      inputType.startsWith('delete') ||
      inputType === 'historyUndo' ||
      (!inputType && (lastKeyWasDelete || raw.length <= prevTypedValue.length));
    lastKeyWasDelete = false;
    autoComplete = null;

    if (isComposing || e.isComposing) {
      lastInputForward = false;
      prevTypedValue = raw;
    } else if (isDelete || !raw) {
      suppressAutocomplete = Boolean(raw);
      lastInputForward = false;
      prevTypedValue = raw;
    } else {
      const forwardType =
        inputType === 'insertText' ||
        inputType === 'insertCompositionText' ||
        (!inputType && raw.length > prevTypedValue.length);
      const atEnd =
        input.selectionStart === raw.length && input.selectionEnd === raw.length;
      suppressAutocomplete = false;
      lastInputForward = forwardType && atEnd;
      if (lastInputForward) applyUrlAutocomplete(raw);
      prevTypedValue = activeTypedRaw();
    }

    items = [];
    render();
    list.scrollTop = 0;
    query(false);
  });

  input.addEventListener('keydown', (e) => {
    if (e.isComposing || e.keyCode === 229) return;
    lastKeyWasDelete = e.key === 'Backspace' || e.key === 'Delete';
    const ctrlOnly = e.ctrlKey && !e.metaKey && !e.altKey;
    if (e.key === 'ArrowDown' || (ctrlOnly && (e.key === 'n' || e.key === 'N'))) {
      e.preventDefault();
      kbNav = true;
      userNavigatedList = true;
      fieldIco.dataset.nav = 'true';
      select(selected + 1, true);
    } else if (e.key === 'ArrowUp' || (ctrlOnly && (e.key === 'p' || e.key === 'P'))) {
      e.preventDefault();
      kbNav = true;
      userNavigatedList = true;
      fieldIco.dataset.nav = 'true';
      select(selected - 1, true);
    } else if (e.key === 'Tab') {
      e.preventDefault();
      kbNav = true;
      userNavigatedList = true;
      fieldIco.dataset.nav = 'true';
      if (isMruMode) stepMru(e.shiftKey ? -1 : 1);
      else select(selected + (e.shiftKey ? -1 : 1), true);
    } else if (e.key === 'Enter') {
      e.preventDefault();
      execute(items[selected], e.metaKey || e.altKey);
    } else if (e.key === 'Escape') {
      e.preventDefault();
      close();
    }
  });

  const syncCollapsedCompletion = () => {
    if (!autoComplete || input.value !== autoComplete.completed) return;
    if (
      input.selectionStart !== autoComplete.typed.length ||
      input.selectionEnd !== autoComplete.completed.length
    ) {
      autoComplete = null;
      lastInputForward = false;
      prevTypedValue = input.value;
      render();
      query(false);
    }
  };
  input.addEventListener('keyup', (e) => {
    if (
      e.key === 'ArrowLeft' ||
      e.key === 'ArrowRight' ||
      e.key === 'Home' ||
      e.key === 'End'
    ) {
      syncCollapsedCompletion();
    }
  });
  input.addEventListener('mouseup', syncCollapsedCompletion);

  // Escape when focus has somehow left the field (the native widget also
  // handles Escape as an accelerator).
  window.addEventListener('keydown', (e) => {
    if (e.target === input) return;
    if (e.key === 'Escape') {
      e.preventDefault();
      close();
    } else if (isMruMode && e.key === 'Tab') {
      e.preventDefault();
      stepMru(e.shiftKey ? -1 : 1);
    } else if (isMruMode && (e.key === 'ArrowDown' || e.key === 'ArrowUp')) {
      e.preventDefault();
      stepMru(e.key === 'ArrowDown' ? 1 : -1);
    } else if (isMruMode && e.key === 'Enter') {
      e.preventDefault();
      commitMruSelection();
    } else if (!isMruMode && !e.metaKey && !e.ctrlKey && !e.altKey) {
      input.focus();
    }
  });

  list.addEventListener('pointermove', (e) => {
    if (kbNav) {
      if (!lastPt) {
        lastPt = { x: e.clientX, y: e.clientY };
        return;
      }
      if (Math.hypot(e.clientX - lastPt.x, e.clientY - lastPt.y) < 3) return;
      kbNav = false;
    }
    lastPt = { x: e.clientX, y: e.clientY };
    const row = e.target.closest('.row');
    if (!row) return;
    const i = Number(row.dataset.index);
    if (i !== selected) {
      fieldIco.dataset.nav = 'true';
      select(i, false);
    }
  });

  list.addEventListener('mousedown', (e) => {
    if (e.target.closest('.row')) e.preventDefault();
  });

  list.addEventListener('click', (e) => {
    const row = e.target.closest('.row');
    if (!row) return;
    execute(items[Number(row.dataset.index)], e.metaKey || e.altKey);
  });

  scrim.addEventListener('click', (e) => {
    if (e.target === scrim) close();
  });

  window.addEventListener('focus', () => {
    if (document.activeElement !== input) input.focus();
  });

  // ------------------------------------------------------------------ state

  function receive(s) {
    if (!s || typeof s !== 'object') return;
    state = {
      tabs: Array.isArray(s.tabs) ? s.tabs.filter((t) => t && Number.isInteger(t.index)) : [],
      mruTabs: Array.isArray(s.mruTabs) ? s.mruTabs.filter((t) => t && Number.isInteger(t.index)) : [],
      spaces: Array.isArray(s.spaces) ? s.spaces.filter((sp) => sp && typeof sp.id === 'string') : [],
      activeSpaceId: typeof s.activeSpaceId === 'string' ? s.activeSpaceId : '',
      addressEdit: typeof s.addressEdit === 'string' ? s.addressEdit : '',
      chromeMode: s.chromeMode === 'top' || s.chromeMode === 'collapsed' ? s.chromeMode : 'sidebar',
      isPrivate: Boolean(s.isPrivate),
    };
    if (!prefilled) {
      prefilled = true;
      if (wantPrefill && !typed && !isBlankAddress(state.addressEdit)) {
        input.value = state.addressEdit;
        prevTypedValue = state.addressEdit;
        render();
        input.select();
        query(true);
        return;
      }
    }
    render();
  }

  input.focus();
  render();

  if (hasBridge) {
    if (!api) throw new Error('ass-cmdk: apply.js bridge missing');
    api.addWebUIListener('ass-theme-changed', (theme) => api.apply(theme));
    api.addWebUIListener('ass-chrome-state', receive);
    api.addWebUIListener('ass-mru-step', (dir) => stepMru(dir === 'prev' ? -1 : 1));
    api.addWebUIListener('ass-mru-commit', () => commitMruSelection());
    api.sendWithPromise('ass.getTheme').then((theme) => api.apply(theme)).catch(() => {});
    api.sendWithPromise('ass.chrome.getState').then(receive).catch(() => {});
    if (!isMruMode) query(true);
  } else {
    // ------------------------------------------------------------- preview
    const tone = params.get('tone');
    if (api && (tone === 'light' || tone === 'dark')) api.apply({ ...api.DEFAULT, tone });
    const tab = (index, spaceId, title, host, extra = {}) => ({
      index, spaceId, title, host, url: 'https://' + host + '/', pinned: false, active: false, ...extra,
    });
    const page = (title, host, path) => ({ title, host, url: 'https://' + host + path });
    // Entries whose page is a listed open tab (Linear; MDN once typed for) are
    // left out, as they are in the live bar.
    remote = {
      bookmarks: [
        page('Linear — Inbox', 'linear.app', '/'),
        page('Figma — ass shell UI', 'www.figma.com', '/design/ass-shell'),
        page('docs.rs — tokio', 'docs.rs', '/tokio/latest/tokio/'),
        page('Hacker News', 'news.ycombinator.com', '/'),
        page('Apple Human Interface Guidelines', 'developer.apple.com', '/design/human-interface-guidelines/'),
      ],
      history: [
        page('Issues · ass-browser/ass', 'github.com', '/ass-browser/ass/issues'),
        page('CSS color-mix() — MDN', 'developer.mozilla.org', '/'),
        page('Trusted Types — web.dev', 'web.dev', '/articles/trusted-types'),
        page('10-day forecast — Weather', 'weather.com', '/weather/tenday/'),
        page('The Rust Programming Language', 'doc.rust-lang.org', '/book/'),
        page('Google Meet', 'meet.google.com', '/'),
      ],
    };
    receive({
      activeSpaceId: 'work',
      chromeMode: 'sidebar',
      addressEdit: 'https://github.com/ass-browser/ass/pulls',
      spaces: [
        { id: 'work', name: 'Work', icon: 'briefcase' },
        { id: 'personal', name: 'Personal', icon: 'star' },
        { id: 'research', name: 'Research', icon: 'book' },
      ],
      tabs: [
        tab(0, 'work', 'Pull requests · ass-browser/ass', 'github.com', { active: true, pinned: true }),
        tab(1, 'work', 'Linear — Inbox', 'linear.app'),
        tab(2, 'work', 'Chromium Code Search', 'source.chromium.org'),
        tab(3, 'work', 'views::Widget class reference', 'chromium.googlesource.com'),
        tab(4, 'personal', 'Weekend trip — Google Maps', 'www.google.com'),
        tab(5, 'personal', 'Recipes to try', 'www.nytimes.com'),
        tab(6, 'research', 'Rust async book', 'rust-lang.github.io'),
        tab(7, 'research', 'CSS color-mix() — MDN', 'developer.mozilla.org'),
      ],
    });
    const q = params.get('q');
    if (q) {
      input.value = q;
      prevTypedValue = q;
      typed = true;
      lastInputForward = true;
      applyUrlAutocomplete(q);
      render();
    }
  }
})();
