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
  const mode = params.get('mode') === 'new_tab' ? 'new_tab' : 'navigate';
  const wantPrefill = params.get('prefill') === '1';

  // ------------------------------------------------------------------ icons
  // Same 16-unit path data as webui/chrome/chrome.js (this host serves only
  // index.html, cmdk.css, cmdk.js and the shared resources).

  // The 36 Space icons. Identical list in webui/chrome/chrome.js and
  // webui/popover/popover.js: [id, label, parts on a 16 px grid].
  const SPACE_ICON_LIST = [
    ['circle', 'Circle', [['circle', { cx: 8, cy: 8, r: 5.2 }]]],
    ['briefcase', 'Briefcase', [
      ['rect', { x: 2.5, y: 5.2, width: 11, height: 7.6, rx: 1.5 }],
      ['path', { d: 'M5.8 5.2V3.8a1 1 0 0 1 1-1h2.4a1 1 0 0 1 1 1v1.4' }],
    ]],
    ['sparkle', 'Sparkle', [['path', { d: 'M8 2.4l1.35 3.65L13 7.4l-3.65 1.35L8 12.4l-1.35-3.65L3 7.4l3.65-1.35Z' }]]],
    ['code', 'Code', [['path', { d: 'M5.5 5 2.5 8l3 3M10.5 5l3 3-3 3M9 3.8 7 12.2' }]]],
    ['book', 'Book', [['path', { d: 'M3 3.8h3.8a1.7 1.7 0 0 1 1.2.5v8.2a1.7 1.7 0 0 0-1.2-.5H3zM13 3.8H9.2a1.7 1.7 0 0 0-1.2.5v8.2a1.7 1.7 0 0 1 1.2-.5H13z' }]]],
    ['globe', 'Globe', [
      ['circle', { cx: 8, cy: 8, r: 5.5 }],
      ['path', { d: 'M2.8 8h10.4M8 2.5a8.2 8.2 0 0 1 0 11M8 2.5a8.2 8.2 0 0 0 0 11' }],
    ]],
    ['layers', 'Layers', [
      ['path', { d: 'M8 2.8 13.2 5.8 8 8.8 2.8 5.8 8 2.8Z' }],
      ['path', { d: 'M2.8 8.4 8 11.4l5.2-3M2.8 10.8 8 13.8l5.2-3' }],
    ]],
    ['terminal', 'Terminal', [
      ['rect', { x: 2.4, y: 3.2, width: 11.2, height: 9.6, rx: 1.8 }],
      ['path', { d: 'M5 6.8 7 8.4 5 10M8.2 10h2.8' }],
    ]],
    ['compass', 'Compass', [
      ['circle', { cx: 8, cy: 8, r: 5.5 }],
      ['polygon', { points: '10.2,5.8 8.9,8.9 5.8,10.2 7.1,7.1' }],
    ]],
    ['flame', 'Flame', [['path', { d: 'M8 2.4c.5 2.3 3.9 3.7 3.9 7.1a3.9 3.9 0 0 1-7.8 0c0-1.7.9-2.8 1.9-3.6.1 1.3.7 2.1 1.5 2.4C7.1 6.6 7.3 4.3 8 2.4Z' }]]],
    ['star', 'Star', [['path', { d: 'M8 2.6l1.65 3.4 3.75.52-2.72 2.62.66 3.7L8 11.08l-3.34 1.76.66-3.7L2.6 6.52l3.75-.52Z' }]]],
    ['folder', 'Folder', [['path', { d: 'M2.5 4.9a1.1 1.1 0 0 1 1.1-1.1h2.7l1.5 1.6h4.6a1.1 1.1 0 0 1 1.1 1.1v5.6a1.1 1.1 0 0 1-1.1 1.1H3.6a1.1 1.1 0 0 1-1.1-1.1Z' }]]],
    ['home', 'Home', [['path', { d: 'M2.8 7.4 8 3l5.2 4.4v5.2a.9.9 0 0 1-.9.9H9.6V10H6.4v3.5H3.7a.9.9 0 0 1-.9-.9Z' }]]],
    ['heart', 'Heart', [['path', { d: 'M8 13.3C4.6 11.1 2.5 8.9 2.5 6.4a2.9 2.9 0 0 1 5.5-1.3 2.9 2.9 0 0 1 5.5 1.3c0 2.5-2.1 4.7-5.5 6.9Z' }]]],
    ['bolt', 'Bolt', [['path', { d: 'M9 2.5 3.8 9h4l-.8 4.5L12.2 7h-4Z' }]]],
    ['music', 'Music', [
      ['path', { d: 'M6 12V4.2l6.5-1.4v7.8' }],
      ['circle', { cx: 4.6, cy: 12, r: 1.4 }],
      ['circle', { cx: 11.1, cy: 10.6, r: 1.4 }],
    ]],
    ['camera', 'Camera', [
      ['rect', { x: 2.5, y: 4.8, width: 11, height: 8, rx: 1.6 }],
      ['path', { d: 'M6 4.8l.9-1.6h2.2l.9 1.6' }],
      ['circle', { cx: 8, cy: 8.8, r: 2.2 }],
    ]],
    ['pen', 'Pen', [['path', { d: 'M10.6 2.9l2.5 2.5-7.5 7.5-3 .5.5-3ZM9.3 4.2l2.5 2.5' }]]],
    ['shield', 'Shield', [['path', { d: 'M8 2.25 12.75 4v3.85c0 2.75-1.95 4.95-4.75 5.9-2.8-.95-4.75-3.15-4.75-5.9V4L8 2.25Z' }]]],
    ['rocket', 'Rocket', [
      ['path', { d: 'M8 2.4c2 1.6 2.8 3.8 2.6 6.6H5.4C5.2 6.2 6 4 8 2.4Z' }],
      ['path', { d: 'M5.4 9 3.8 11.2h2.1M10.6 9l1.6 2.2h-2.1M7 11.4l1 2.2 1-2.2' }],
      ['circle', { cx: 8, cy: 6.4, r: 1 }],
    ]],
    ['leaf', 'Leaf', [['path', { d: 'M3 13c0-6 3.8-9.6 10-10 .2 6.4-3.6 10-10 10ZM3 13l5.5-5.5' }]]],
    ['sun', 'Sun', [
      ['circle', { cx: 8, cy: 8, r: 2.6 }],
      ['path', { d: 'M8 1.9v1.4M8 12.7v1.4M1.9 8h1.4M12.7 8h1.4M3.7 3.7l1 1M11.3 11.3l1 1M3.7 12.3l1-1M11.3 4.7l1-1' }],
    ]],
    ['moon', 'Moon', [['path', { d: 'M12.8 9.6A5.2 5.2 0 0 1 6.4 3.2a5.2 5.2 0 1 0 6.4 6.4Z' }]]],
    ['cloud', 'Cloud', [['path', { d: 'M4.8 12.2h6.6a2.7 2.7 0 0 0 .3-5.4 3.8 3.8 0 0 0-7.3 1 2.2 2.2 0 0 0 .4 4.4Z' }]]],
    ['coffee', 'Coffee', [['path', { d: 'M3 6h8v3.6a3.2 3.2 0 0 1-3.2 3.2H6.2A3.2 3.2 0 0 1 3 9.6ZM11 7h.9a1.6 1.6 0 0 1 0 3.2H11M5.5 2.6v1.6M8 2.6v1.6' }]]],
    ['cube', 'Cube', [['path', { d: 'M8 2.4l5.2 2.8v5.6L8 13.6l-5.2-2.8V5.2ZM2.8 5.2 8 8l5.2-2.8M8 8v5.6' }]]],
    ['cpu', 'Chip', [
      ['rect', { x: 4, y: 4, width: 8, height: 8, rx: 1.4 }],
      ['rect', { x: 6.4, y: 6.4, width: 3.2, height: 3.2, rx: 0.5 }],
      ['path', { d: 'M6.4 2.2V4M9.6 2.2V4M6.4 12v1.8M9.6 12v1.8M2.2 6.4H4M2.2 9.6H4M12 6.4h1.8M12 9.6h1.8' }],
    ]],
    ['database', 'Database', [
      ['ellipse', { cx: 8, cy: 4.2, rx: 4.8, ry: 1.8 }],
      ['path', { d: 'M3.2 4.2v7.6c0 1 2.15 1.8 4.8 1.8s4.8-.8 4.8-1.8V4.2M3.2 8c0 1 2.15 1.8 4.8 1.8s4.8-.8 4.8-1.8' }],
    ]],
    ['mail', 'Mail', [
      ['rect', { x: 2.4, y: 3.6, width: 11.2, height: 8.8, rx: 1.6 }],
      ['path', { d: 'M2.8 4.6 8 8.6l5.2-4' }],
    ]],
    ['message', 'Message', [['path', { d: 'M3.6 3h8.8a1.2 1.2 0 0 1 1.2 1.2v5.6a1.2 1.2 0 0 1-1.2 1.2H7.2l-2.8 2.2V11h-.8a1.2 1.2 0 0 1-1.2-1.2V4.2A1.2 1.2 0 0 1 3.6 3Z' }]]],
    ['chart', 'Chart', [['path', { d: 'M2.8 13.2h10.4M4.6 13.2V9M8 13.2V4.6M11.4 13.2V7' }]]],
    ['calendar', 'Calendar', [
      ['rect', { x: 2.5, y: 3.6, width: 11, height: 9.8, rx: 1.6 }],
      ['path', { d: 'M2.5 6.8h11M5.6 2.2v2.6M10.4 2.2v2.6' }],
    ]],
    ['clock', 'Clock', [
      ['circle', { cx: 8, cy: 8, r: 5.5 }],
      ['path', { d: 'M8 5v3.2l2.2 1.4' }],
    ]],
    ['lock', 'Lock', [
      ['rect', { x: 3.5, y: 7.2, width: 9, height: 6.2, rx: 1.4 }],
      ['path', { d: 'M5.5 7.2V5.3a2.5 2.5 0 0 1 5 0v1.9' }],
    ]],
    ['map', 'Map', [['path', { d: 'M2.6 4.2 6 2.8l4 1.4 3.4-1.4v9L10 13.2l-4-1.4-3.4 1.4ZM6 2.8v9M10 4.2v9' }]]],
    ['wand', 'Wand', [['path', { d: 'M3 13l7.4-7.4M9.2 4.4l2.4 2.4M12.4 1.9v1.8M11.5 2.8h1.8M13.6 7.6V9M12.9 8.3h1.4M6.4 2.3v1.4M5.7 3h1.4' }]]],
  ];
  // Spaces saved before the 36-icon set used `spark`.
  const SPACE_ICON_ALIASES = { spark: 'sparkle' };
  const SPACE_ICONS = Object.fromEntries(SPACE_ICON_LIST.map(([id, , parts]) => [id, parts]));

  const ICON = {
    search: [
      ['circle', { cx: 7, cy: 7, r: 4.3 }],
      ['path', { d: 'M10.2 10.2 13.4 13.4' }],
    ],
    url: SPACE_ICONS.globe,
    file: [
      ['path', { d: 'M4 2.6h4.9l3.1 3.1v7.7H4Z' }],
      ['path', { d: 'M8.8 2.6v3.2H12' }],
    ],
    command: [['path', { d: 'M8.9 2.4 4 9h3.6l-.5 4.6L12 7H8.4Z' }]],
    home: [['path', { d: 'M2.8 7.4 8 3l5.2 4.4M4.4 6.2v6.8h7.2V6.2' }]],
    palette: [
      ['path', { d: 'M8 2.6a5.4 5.4 0 1 0 0 10.8c.9 0 1.3-.6 1.3-1.2 0-.9-.8-1.2-.8-2 0-.6.5-1 1.1-1h1.6a2.2 2.2 0 0 0 2.2-2.2C13.4 4.6 11 2.6 8 2.6Z' }],
      ['circle', { cx: 5.4, cy: 7.2, r: 0.8 }],
      ['circle', { cx: 8, cy: 5.2, r: 0.8 }],
    ],
    gear: [
      ['path', { d: 'M2.75 5h6M12.25 5h1M2.75 11h1M7.25 11h6' }],
      ['circle', { cx: 10.5, cy: 5, r: 1.6 }],
      ['circle', { cx: 5.5, cy: 11, r: 1.6 }],
    ],
    agent: [['path', { d: 'M8 2.5c.55 2.9 2.6 4.95 5.5 5.5-2.9.55-4.95 2.6-5.5 5.5-.55-2.9-2.6-4.95-5.5-5.5 2.9-.55 4.95-2.6 5.5-5.5Z' }]],
    sidebar: [
      ['rect', { x: 2.5, y: 3, width: 11, height: 10, rx: 1.8 }],
      ['path', { d: 'M6.2 3v10' }],
    ],
    top: [
      ['rect', { x: 2.5, y: 3, width: 11, height: 10, rx: 1.8 }],
      ['path', { d: 'M2.5 6.4h11' }],
    ],
    link: [['path', { d: 'M7 9a2.6 2.6 0 0 0 3.7 0l2-2a2.6 2.6 0 0 0-3.7-3.7l-.6.6M9 7a2.6 2.6 0 0 0-3.7 0l-2 2A2.6 2.6 0 0 0 7 12.7l.6-.6' }]],
    copy: [
      ['rect', { x: 5.4, y: 5.4, width: 7.6, height: 7.6, rx: 1.4 }],
      ['path', { d: 'M3 10.4V4.4A1.4 1.4 0 0 1 4.4 3h6' }],
    ],
    broom: [['path', { d: 'M3.5 5h9M6.2 5V3.6h3.6V5M4.6 5l.7 7.6h5.4l.7-7.6' }]],
    mask: [['path', { d: 'M2 8.5c2-3 10-3 12 0M5 11.5a2 2 0 1 0 0-4 2 2 0 0 0 0 4Zm6 0a2 2 0 1 0 0-4 2 2 0 0 0 0 4Z' }]],
    expand: [['path', { d: 'M3 6.4V3h3.4M13 6.4V3H9.6M3 9.6V13h3.4M13 9.6V13H9.6' }]],
    puzzle: [['path', { d: 'M3 5.4h2.4a1.4 1.4 0 1 1 2.8 0H10.6v2.4a1.4 1.4 0 1 1 0 2.8V13H3Z' }]],
    bookmark: [['path', { d: 'M4.2 2.8h7.6a1 1 0 0 1 1 1v9.8L8 10.6l-4.8 3V3.8a1 1 0 0 1 1-1Z' }]],
    history: [
      ['circle', { cx: 8, cy: 8, r: 5.5 }],
      ['path', { d: 'M8 5v3.2l2.1 1.3' }],
    ],
    download: [['path', { d: 'M8 2.8v7.4M5 7.4l3 3 3-3M3 11.6v.8a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-.8' }]],
  };

  function svg(parts, className) {
    const node = document.createElementNS(SVG_NS, 'svg');
    node.setAttribute('viewBox', '0 0 16 16');
    node.setAttribute('aria-hidden', 'true');
    if (className) node.setAttribute('class', className);
    for (const [tag, attrs] of parts) {
      const child = document.createElementNS(SVG_NS, tag);
      for (const [k, v] of Object.entries(attrs)) child.setAttribute(k, String(v));
      node.append(child);
    }
    return node;
  }

  const spaceIcon = (id, className) =>
    svg(SPACE_ICONS[SPACE_ICON_ALIASES[id] || id] || SPACE_ICONS.circle, className);

  function el(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== undefined) node.textContent = text;
    return node;
  }

  // -------------------------------------------------------------- commands

  const COMMANDS = [
    { action: 'new_start', title: 'Open Start Page', icon: 'home', words: 'new tab home' },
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

  let state = { tabs: [], spaces: [], activeSpaceId: '', addressEdit: '', chromeMode: 'sidebar' };
  let items = [];
  let selected = 0;
  let typed = false;
  let prefilled = false;
  let done = false;
  let kbNav = false;
  let lastPt = null;
  // Bookmarks and history from ass.cmdk.query. Only the answer to the latest
  // request (querySeq) is kept; an older one arriving late is dropped.
  let remote = { query: null, bookmarks: [], history: [] };
  let querySeq = 0;
  let queryTimer = 0;
  const QUERY_DEBOUNCE_MS = 65;
  const REMOTE_MAX = 5;

  const input = document.querySelector('[data-input]');
  const list = document.querySelector('[data-list]');
  const scrim = document.querySelector('[data-scrim]');
  const badge = document.querySelector('[data-mode-badge]');
  const fieldIco = document.querySelector('.field-ico');

  for (const kind of ['search', 'url', 'file', 'command']) {
    fieldIco.append(svg(ICON[kind], 'ico-' + kind));
  }
  badge.textContent = mode === 'new_tab' ? 'New Tab' : 'Go to';
  badge.hidden = false;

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

  // ------------------------------------------------------------ build items

  function primaryItem(raw) {
    const s = raw.trim();
    if (!s) return null;
    const kind = classify(s);
    const newTabMode = mode === 'new_tab';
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
      run: (force) => send('ass.cmdk.navigate', { input: s, newTab: force || newTabMode }),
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
        hint: tab.active ? 'Current' : 'Switch',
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
        icon: () => svg(ICON[kind]),
        hint: 'Open',
        run: (force) => send('ass.cmdk.navigate', { input: entry.url, newTab: force || mode === 'new_tab' }),
      });
    }
    return out;
  }

  function cleanEntries(entries) {
    if (!Array.isArray(entries)) return [];
    return entries
      .filter((e) => e && typeof e.url === 'string' && e.url)
      .map((e) => ({
        title: typeof e.title === 'string' ? e.title : '',
        url: e.url,
        host: typeof e.host === 'string' ? e.host : '',
      }));
  }

  function receiveRemote(sent, res) {
    if (typed) kbNav = true;
    remote = {
      query: sent.toLowerCase(),
      bookmarks: cleanEntries(res && res.bookmarks),
      history: cleanEntries(res && res.history),
    };
    render();
  }

  function query(immediate) {
    clearTimeout(queryTimer);
    if (!hasBridge) return;
    const run = () => {
      if (done) return;
      const seq = ++querySeq;
      const sent = input.value.trim();
      api.sendWithPromise('ass.cmdk.query', { query: sent }).then((res) => {
        if (seq !== querySeq || done) return;
        receiveRemote(sent, res);
      }).catch(() => {});
    };
    if (immediate) run();
    else queryTimer = setTimeout(run, QUERY_DEBOUNCE_MS);
  }

  function favicon(tab) {
    const fav = typeof tab.favicon === 'string' ? tab.favicon : '';
    if (fav.startsWith('data:image/')) {
      const img = el('img');
      img.alt = '';
      img.decoding = 'async';
      img.src = fav;
      img.addEventListener('error', () => img.replaceWith(el('span', 'fav-dot')), { once: true });
      return img;
    }
    return el('span', 'fav-dot');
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
    if (item.keys) for (const k of item.keys) end.append(el('kbd', 'key', k));
    else if (item.hint) end.append(el('span', 'row-hint', item.hint));

    row.append(ico, text, end);
    return row;
  }

  function render() {
    const raw = input.value;
    const q = raw.trim().toLowerCase();
    const prevKey = items[selected] && items[selected].key;

    const primary = primaryItem(raw);
    const tabs = tabItems(q);
    const seen = new Set(tabs.map((it) => urlKey(it.tab.url || '')));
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

    if (!items.length) {
      const empty = el('div', 'list-empty', 'Type to search, enter a URL, or run a command');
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
        send('ass.cmdk.navigate', { input: '', newTab: true });
      } else {
        close();
      }
      return;
    }
    if (item.kind !== 'tab' && item.kind !== 'space') done = true;
    item.run(forceNewTab);
  }

  // ----------------------------------------------------------------- events

  input.addEventListener('input', () => {
    typed = true;
    kbNav = true;
    delete fieldIco.dataset.nav;
    items = [];
    render();
    list.scrollTop = 0;
    query(false);
  });

  input.addEventListener('keydown', (e) => {
    if (e.isComposing || e.keyCode === 229) return;
    const ctrlOnly = e.ctrlKey && !e.metaKey && !e.altKey;
    if (e.key === 'ArrowDown' || (ctrlOnly && (e.key === 'n' || e.key === 'N'))) {
      e.preventDefault();
      kbNav = true;
      fieldIco.dataset.nav = 'true';
      select(selected + 1, true);
    } else if (e.key === 'ArrowUp' || (ctrlOnly && (e.key === 'p' || e.key === 'P'))) {
      e.preventDefault();
      kbNav = true;
      fieldIco.dataset.nav = 'true';
      select(selected - 1, true);
    } else if (e.key === 'Tab') {
      e.preventDefault();
      kbNav = true;
      fieldIco.dataset.nav = 'true';
      select(selected + (e.shiftKey ? -1 : 1), true);
    } else if (e.key === 'Enter') {
      e.preventDefault();
      execute(items[selected], e.metaKey || e.altKey);
    } else if (e.key === 'Escape') {
      e.preventDefault();
      close();
    }
  });

  // Escape when focus has somehow left the field (the native widget also
  // handles Escape as an accelerator).
  window.addEventListener('keydown', (e) => {
    if (e.target === input) return;
    if (e.key === 'Escape') {
      e.preventDefault();
      close();
    } else if (!e.metaKey && !e.ctrlKey && !e.altKey) {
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

  window.addEventListener('focus', () => input.focus());

  // ------------------------------------------------------------------ state

  function receive(s) {
    if (!s || typeof s !== 'object') return;
    state = {
      tabs: Array.isArray(s.tabs) ? s.tabs.filter((t) => t && Number.isInteger(t.index)) : [],
      spaces: Array.isArray(s.spaces) ? s.spaces.filter((sp) => sp && typeof sp.id === 'string') : [],
      activeSpaceId: typeof s.activeSpaceId === 'string' ? s.activeSpaceId : '',
      addressEdit: typeof s.addressEdit === 'string' ? s.addressEdit : '',
      chromeMode: s.chromeMode === 'top' || s.chromeMode === 'collapsed' ? s.chromeMode : 'sidebar',
    };
    if (!prefilled) {
      prefilled = true;
      if (wantPrefill && !typed && !isBlankAddress(state.addressEdit)) {
        input.value = state.addressEdit;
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
    api.sendWithPromise('ass.getTheme').then((theme) => api.apply(theme)).catch(() => {});
    api.sendWithPromise('ass.chrome.getState').then(receive).catch(() => {});
    query(true);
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
      typed = true;
      render();
    }
  }
})();
