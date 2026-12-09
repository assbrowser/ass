// ass://settings — Settings.
//
// Registered messages on this page: ass.getTheme, ass.setTheme, ass.resetTheme,
// ass.getSettings, ass.setSettings, ass.stopAllAgents, ass.getAgentAuditLog,
// ass.importBrowser, ass.import.scan, ass.import.openSafariPrivacy,
// ass.import.pickHtml, ass.import.pickPasswordsCsv, ass.getInstalledBrowsers, ass.exportBundle,
// ass.clearBrowsingData, ass.openCommandBar,
// ass.getStartPrefs, ass.start.openPage, ass.openNativePage,
// ass.setDefaultBrowser, ass.chooseDownloadDir, ass.getStorageUsage,
// ass.clearSiteDataForHost, ass.getPermissionExceptions,
// ass.removePermissionException, ass.sync.*, ass.updater.*, ass.passwords.*.
// Listeners: 'ass-settings-changed', 'ass-theme-changed'.

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
const initialSettingsPromise = live ? send('ass.getSettings') : null;

if (!live) {
  const tone = new URLSearchParams(location.search).get('tone');
  if (tone === 'light' || tone === 'dark') assTheme.apply({ ...assTheme.DEFAULT, tone });
}

const frame = document.querySelector('.sh-frame');
if (frame && assTheme.isModal) {
  frame.setAttribute('role', 'dialog');
  frame.setAttribute('aria-modal', 'true');
  frame.setAttribute('aria-labelledby', 'title');
}

// Browser defaults (BuildSettingsSnapshot), also used for bridge-less preview.
const PREVIEW = {
  default_browser_state: 'not_default',
  startup_behavior: 'restore',
  confirm_before_quit: true,
  hardware_acceleration: true,
  copy_clean_url: true,
  copy_markdown: true,
  reader_font: 'serif',
  reader_auto_clean: false,
  tab_layout: 'sidebar',
  compact_hover: false,
  spaceGlass: false,
  sidebar_width: 260,
  sidebar_side: 'left',
  swipe_sensitivity: 0.72,
  art_style: 'mark',
  art_motion: 'gentle',
  auto_archive: '24h',
  peek_enabled: true,
  peek_trigger: 'alt_click',
  split_edge_drag: true,
  sleep_policy: 'balanced',
  duplicate_shield: true,
  open_links_next_to_active: true,
  tab_close_mru: true,
  ctrl_tab_mru: true,
  pinned_reset_on_close: false,
  pip_auto: true,
  smooth_scroll: true,
  air_traffic_rules: [],
  air_traffic_default_target: 'little_ass',
  spaces: [
    { id: 'personal', name: 'Personal' },
    { id: 'work', name: 'Work' },
    { id: 'research', name: 'Research' },
  ],
  allow_mv2_extensions: false,
  search_engine: 'google',
  custom_search_engines: [
    { name: 'GitHub', keyword: '@gh', url: 'https://github.com/search?q=%s', enabled: true },
    { name: 'MDN Web Docs', keyword: '@mdn', url: 'https://developer.mozilla.org/en-US/search?q=%s', enabled: true },
    { name: 'Wikipedia', keyword: '@wiki', url: 'https://en.wikipedia.org/w/index.php?search=%s', enabled: false },
  ],
  search_suggestions: true,
  search_suggestions_private: false,
  omnibox_history: true,
  omnibox_bookmarks: true,
  omnibox_open_tabs: true,
  omnibox_clipboard: false,
  download_dir: '~/Downloads',
  download_ask_where: false,
  download_delete_private: true,
  download_drag_autoclear: true,
  pdf_open_in_browser: true,
  shield_level: 'standard',
  shield_blocked_total: 1482,
  strip_tracking_params: true,
  private_strict_shield: true,
  gpc_enabled: true,
  strict_pq_mode: false,
  strict_pq_allowlist: [],
  pq_cnsa2_enabled: false,
  secure_dns_mode: 'automatic',
  secure_dns_templates: '',
  ech_enabled: true,
  clear_cookies_on_close: false,
  history_mode: 'remember',
  permissions: {
    location: 'ask',
    camera: 'ask',
    microphone: 'ask',
    notifications: 'ask',
    autoplay: 'block',
    popups: 'block',
    sound: 'allow',
    clipboard: 'ask',
    usb: 'ask',
  },
  pw_ask_save: true,
  pw_auto_signin: true,
  pw_leak_detection: true,
  autofill_payments: true,
  autofill_addresses: true,
  default_zoom: 100,
  font_size: 16,
  font_standard: 'System UI',
  font_serif: 'New York',
  font_sans: 'San Francisco',
  font_mono: 'SF Mono',
  caret_browsing: false,
  accept_languages: ['en-US', 'en-GB'],
  spellcheck_enabled: true,
  ram_inspector: false,
  mtc_enabled: true,
  agent_enabled: false,
  agent_scope: 'this_tab',
  connections: [],
  audit_log: [
    { ts: '14:02:11', tool: 'browser.snapshot', host: 'github.com', outcome: 'approved' },
    { ts: '14:01:48', tool: 'browser.read_page', host: 'localhost:3000', outcome: 'approved' },
  ],
  sync_server_url: '',
  sync_device_name: 'macbook-pro',
  sync_last_revision: 0,
  sync_last_tls: '',
  sync_paired: false,
  sync_kdf: 'argon2id',
  shortcut_sidebar: true,
  shortcut_command_bar: true,
  custom_shortcuts: {},
};

const PREVIEW_STORAGE = {
  cache_bytes: 94_200_000,
  site_data_bytes: 38_600_000,
  history_bytes: 11_400_000,
  total_bytes: 144_200_000,
  sites: [
    { host: 'github.com', bytes: 24_800_000 },
    { host: 'youtube.com', bytes: 19_100_000 },
    { host: 'figma.com', bytes: 14_500_000 },
    { host: 'linear.app', bytes: 8_200_000 },
  ],
};

const PREVIEW_EXCEPTIONS = {
  location: [{ origin: 'https://maps.apple.com', setting: 'allow' }],
  camera: [{ origin: 'https://meet.google.com', setting: 'allow' }],
  microphone: [{ origin: 'https://meet.google.com', setting: 'allow' }],
  notifications: [{ origin: 'https://news.ycombinator.com', setting: 'block' }],
};

const PREVIEW_LOGINS = [
  {
    id: 'preview-1',
    origin: 'https://github.com',
    signon_realm: 'https://github.com/',
    username: 'alex@assbrowser.com',
    password: 'ghp_sampleVaultToken92',
    blocked_by_user: false,
    date_created_ms: Date.now() - 86400_000 * 12,
  },
  {
    id: 'preview-2',
    origin: 'https://linear.app',
    signon_realm: 'https://linear.app/',
    username: 'alex@studio.dev',
    password: 'lin-passphrase-example',
    blocked_by_user: false,
    date_created_ms: Date.now() - 86400_000 * 3,
  },
  {
    id: 'preview-3',
    origin: 'https://bank.example.com',
    signon_realm: 'https://bank.example.com/',
    username: '',
    password: '',
    blocked_by_user: true,
    date_created_ms: Date.now() - 86400_000 * 20,
  },
];

const ENGINES = {
  google: 'https://www.google.com/search?q=',
  duckduckgo: 'https://duckduckgo.com/?q=',
  kagi: 'https://kagi.com/search?q=',
  startpage: 'https://www.startpage.com/do/search?q=',
  brave: 'https://search.brave.com/search?q=',
};

const SCOPE_NOTES = {
  this_tab: 'Each agent works in one tab of its own, after you approve it.',
  localhost: 'Agents open only 127.0.0.1 and localhost addresses, in up to 8 tabs of their own.',
  full_session: 'Agents open any web address, in up to 8 tabs of their own.',
};

const DOH_NOTES = {
  automatic: 'Encrypts your website lookups automatically whenever your Wi-Fi or provider supports it.',
  secure: 'Always routes website lookups privately through the provider you choose above.',
  off: 'Uses your Mac’s default network lookup. Your Wi-Fi or ISP can see which sites you visit.',
};

const INFO_TIPS = {
  strip_links: {
    body: 'Strips hidden tracking codes from links when you open or copy them so advertisers can’t follow where you clicked from.',
    tech: 'Under the hood: removes utm_*, fbclid, gclid, and similar parameters',
    href: 'https://assbrowser.com/docs/privacy#clean-links',
  },
  strict_pq: {
    body: 'Attackers can record encrypted web traffic today and unlock it with future quantum computers. Turning this on stops before any data leaves your Mac on older sites—without making your browser stand out.',
    tech: 'Under the hood: post-handshake check (X25519MLKEM768 / ML-KEM-1024)',
    href: 'https://assbrowser.com/docs/security#quantum-safe-browsing',
  },
  cnsa2: {
    body: 'Asks websites for heavier government-grade quantum encryption whenever they support it, and falls back smoothly on normal sites.',
    tech: 'Under the hood: CNSA 2.0 profile (ML-KEM-1024 + AES-256-GCM)',
    href: 'https://assbrowser.com/docs/security#maximum-encryption',
  },
  doh: {
    body: 'Hides which websites you visit from public Wi-Fi and your internet provider by encrypting both address lookups and site names during connection setup.',
    tech: 'Under the hood: DNS-over-HTTPS (DoH) + Encrypted Client Hello (ECH)',
    href: 'https://assbrowser.com/docs/privacy#private-dns',
  },
  sync_pair: {
    body: 'In-person link creates a one-time code to paste on a nearby Mac. Remote link lets you pair safely over chat or email using a short shared PIN.',
    tech: 'Under the hood: 256-bit local URI + SAS · remote ML-KEM-1024 + ML-DSA-87',
    href: 'https://assbrowser.com/docs/sync#linking-devices',
  },
  sync_crypto: {
    body: 'Your sync password unlocks a random key on your Mac using a memory-hard lock that resists guessing, and sync traffic uses quantum-safe encryption.',
    tech: 'Under the hood: Vault v2 · Argon2id (64 MiB) + ChaCha20-Poly1305 + PQ TLS',
    href: 'https://assbrowser.com/docs/sync#encryption',
  },
  agent_sock: {
    body: 'Lets local AI tools on this Mac ask for permission to help in your tabs. Nothing is exposed to your Wi-Fi or the internet, and every connection asks you first.',
    tech: 'Under the hood: local Unix socket agent.sock (mode 0600, user-only)',
    href: 'https://assbrowser.com/docs/agents',
  },
  updates: {
    body: 'Every update must pass two completely different quantum-safe locks before installing, so even a future math breakthrough can’t sneak in a fake update or older vulnerable build.',
    tech: 'Under the hood: dual required ML-DSA-87 + SLH-DSA-SHAKE-256f signatures',
    href: 'https://assbrowser.com/docs/security#updates',
  },
  mtc: {
    body: 'Website ID cards (certificates) will transition to quantum-safe Merkle Tree Certificates starting in 2027. Ass already includes the engine support so you’re ready as sites roll it out.',
    tech: 'Under the hood: Chrome Root Store (compiled in) · kVerifyMTCs ready',
    href: 'https://assbrowser.com/docs/security#quantum-certificates',
  },
};

const ART_NAMES = {
  mark: 'ass Mark',
  topo: 'Topo',
  orbital: 'Orbital',
  waves: 'Waves',
  grid: 'Grid',
  constellation: 'Constellation',
  dunes: 'Dunes',
  helix: 'Helix',
  moire: 'Moiré',
  prism: 'Prism',
  radar: 'Radar',
  ripple: 'Ripple',
  horizon: 'Horizon',
  lissajous: 'Lissajous',
  spiral: 'Spiral',
  aurora: 'Aurora',
  caustics: 'Caustics',
  eclipse: 'Eclipse',
  pendulum: 'Pendulum',
  vortex: 'Vortex',
  flock: 'Flock',
  quasicrystal: 'Quasicrystal',
  rings: 'Rings',
  turing: 'Turing',
  rain: 'Rain',
  'custom-image': 'Your picture, as dots',
  'custom-photo': 'Your picture',
  none: 'Minimal',
};

const LAYOUT_PRESETS = {
  left: { tab_layout: 'sidebar', sidebar_side: 'left', compact_hover: false, note: 'Vertical sidebar on the left' },
  right: { tab_layout: 'sidebar', sidebar_side: 'right', compact_hover: false, note: 'Vertical sidebar on the right' },
  top: { tab_layout: 'top', compact_hover: false, note: 'Classic horizontal tab strip on top' },
  compact: { tab_layout: 'sidebar', compact_hover: true, note: 'Auto-hiding sidebar on edge hover' },
};

const FONT_STACKS = {
  'System UI': 'system-ui, -apple-system, "Segoe UI", sans-serif',
  'San Francisco': '-apple-system, BlinkMacSystemFont, sans-serif',
  Helvetica: 'Helvetica, "Helvetica Neue", Arial, sans-serif',
  'Helvetica Neue': '"Helvetica Neue", Helvetica, Arial, sans-serif',
  Inter: 'Inter, -apple-system, sans-serif',
  Times: 'Times, "Times New Roman", serif',
  'Times New Roman': '"Times New Roman", Times, serif',
  'New York': '"New York", Georgia, serif',
  Georgia: 'Georgia, serif',
  Charter: 'Charter, Georgia, serif',
  Palatino: 'Palatino, "Palatino Linotype", serif',
  'Avenir Next': '"Avenir Next", Avenir, sans-serif',
  'SF Mono': '"SF Mono", ui-monospace, Menlo, monospace',
  Menlo: 'Menlo, Monaco, monospace',
  Monaco: 'Monaco, Menlo, monospace',
  Courier: 'Courier, "Courier New", monospace',
  'Courier New': '"Courier New", Courier, monospace',
};

const COMMON_LANGUAGES = [
  { code: 'en-US', name: 'English (United States)' },
  { code: 'en-GB', name: 'English (United Kingdom)' },
  { code: 'ja', name: 'Japanese' },
  { code: 'ko', name: 'Korean' },
  { code: 'zh-CN', name: 'Chinese (Simplified)' },
  { code: 'zh-TW', name: 'Chinese (Traditional)' },
  { code: 'vi', name: 'Vietnamese' },
  { code: 'fr', name: 'French' },
  { code: 'de', name: 'German' },
  { code: 'es', name: 'Spanish' },
  { code: 'pt-BR', name: 'Portuguese (Brazil)' },
  { code: 'it', name: 'Italian' },
  { code: 'nl', name: 'Dutch' },
  { code: 'sv', name: 'Swedish' },
  { code: 'pl', name: 'Polish' },
  { code: 'ru', name: 'Russian' },
  { code: 'ar', name: 'Arabic' },
  { code: 'hi', name: 'Hindi' },
  { code: 'th', name: 'Thai' },
];

const LANG_LABELS = Object.fromEntries(COMMON_LANGUAGES.map((l) => [l.code, l.name]));

const PERMISSION_DEFS = [
  { key: 'location', label: 'Location', icon: 'map-pin' },
  { key: 'camera', label: 'Camera', icon: 'camera' },
  { key: 'microphone', label: 'Microphone', icon: 'mic' },
  { key: 'notifications', label: 'Notifications', icon: 'bell' },
  { key: 'autoplay', label: 'Autoplay', icon: 'play' },
  { key: 'popups', label: 'Pop-ups & redirects', icon: 'external-link' },
  { key: 'sound', label: 'Sound', icon: 'volume-2' },
  { key: 'clipboard', label: 'Clipboard', icon: 'clipboard' },
  { key: 'usb', label: 'USB devices', icon: 'usb' },
];

const SHORTCUT_DEFS = [
  { id: 'sidebar', label: 'Show or hide the sidebar', def: '⌘S' },
  { id: 'command_bar', label: 'Command bar', def: '⌘K' },
  { id: 'address_bar', label: 'Go to the address field', def: '⌘L' },
  { id: 'new_tab', label: 'New tab', def: '⌘T' },
  { id: 'close_tab', label: 'Close tab', def: '⌘W' },
  { id: 'settings', label: 'Settings', def: '⌘,' },
  { id: 'copy_clean_url', label: 'Copy Clean URL', def: '⌘⇧C' },
  { id: 'copy_for_ai', label: 'Copy for AI', def: '⌘⇧A' },
  { id: 'link_peek', label: 'Peek at a link', def: '⌥ Click' },
  { id: 'switch_space', label: 'Switch to Space 1 to 9', def: '⌃1 – ⌃9' },
];

let snap = null;
let initialSettingsDone = !live;
const preLoadDirtyKeys = new Set();
let storageData = { ...PREVIEW_STORAGE };
const openExceptions = new Set();
const exceptionsCache = new Map();
let recordingShortcutId = null;
let editingEngineIndex = -1;

// ---- Status chip ------------------------------------------------------------
const status = $('status');
let statusTimer = 0;
function setStatus(state, text) {
  clearTimeout(statusTimer);
  status.dataset.state = state;
  status.textContent = text;
  status.title = text;
}
const saved = (text = 'Saved locally') => setStatus('saved', text);
const failed = (what, reason) => setStatus('error', what + ': ' + String(reason));

// ---- Native page navigation & Closing ---------------------------------------
function openNativePage(page, hash = '') {
  if (!page) return;
  if (!live) {
    setStatus('preview', 'Preview only · would open ' + page);
    return;
  }
  if (page === 'agents') {
    chrome.send('ass.start.openPage', [{ page }]);
    return;
  }
  const arg = hash ? { page, hash } : page;
  send('ass.openNativePage', arg).catch((reason) => failed('Could not open page', reason));
}

function closeSelf() {
  if (live) chrome.send('ass.closeSelf', []);
}
for (const b of $$('[data-close]')) b.addEventListener('click', closeSelf);
for (const a of $$('[data-open-page]')) {
  a.addEventListener('click', (e) => {
    e.preventDefault();
    const rawHref = a.getAttribute('href') || '';
    const hashIdx = rawHref.indexOf('#');
    const hash = hashIdx >= 0 ? rawHref.slice(hashIdx) : '';
    openNativePage(a.dataset.openPage, hash);
  });
}

// ---- Sections & Keyboard Tab Navigation -------------------------------------
const tabs = $$('.sh-tab');
const panes = new Map(tabs.map((t) => [t.dataset.pane, $('pane-' + t.dataset.pane)]));
let activePaneId = 'general';

function select(id, { focus = false, hash = true, clearSearch = true } = {}) {
  if (typeof closeInfoPop === 'function') closeInfoPop();
  if (typeof closeLangPop === 'function') closeLangPop();
  if (!panes.has(id)) id = 'general';
  activePaneId = id;
  if (clearSearch && $('settings-search').value) {
    $('settings-search').value = '';
    updateSearch();
  }
  for (const t of tabs) {
    const on = t.dataset.pane === id;
    t.setAttribute('aria-selected', String(on));
    t.tabIndex = on ? 0 : -1;
    if (on) {
      t.scrollIntoView({ block: 'nearest' });
      if (focus) t.focus();
    }
  }
  const searching = Boolean($('settings-search').value.trim());
  for (const [key, pane] of panes) pane.hidden = searching || key !== id;
  const pane = panes.get(id);
  $('title').textContent = pane.dataset.title;
  $('sub').textContent = pane.dataset.sub;
  $('sub').title = pane.dataset.sub;
  $('body').scrollTop = 0;
  if (hash && location.hash.slice(1) !== id) history.replaceState(null, '', '#' + id);
  if (id === 'import') loadBrowsers();
  if (id === 'permissions') loadStorageUsage();
  if (id === 'passwords') loadPasswords();
  if (id === 'agents') loadAgentAudit();
}

for (const t of tabs) t.addEventListener('click', () => select(t.dataset.pane));
$('tabs').addEventListener('keydown', (e) => {
  const i = tabs.indexOf(document.activeElement);
  if (i < 0) return;
  let j = -1;
  if (e.key === 'ArrowDown') j = (i + 1) % tabs.length;
  else if (e.key === 'ArrowUp') j = (i - 1 + tabs.length) % tabs.length;
  else if (e.key === 'Home') j = 0;
  else if (e.key === 'End') j = tabs.length - 1;
  if (j < 0) return;
  e.preventDefault();
  select(tabs[j].dataset.pane, { focus: true });
});
addEventListener('hashchange', () => select(location.hash.slice(1), { hash: false }));

const formatRangeOut = (key, value) => {
  if (key === 'swipe_sensitivity') return Math.round(Number(value) * 100) + '%';
  if (key === 'default_zoom') return Math.round(Number(value)) + '%';
  return value + ' px';
};

// ---- Helpers ----------------------------------------------------------------
function formatBytes(bytes) {
  const n = Math.max(0, Number(bytes) || 0);
  if (n >= 1e9) return (n / 1e9).toFixed(2) + ' GB';
  if (n >= 1e6) return (n / 1e6).toFixed(1) + ' MB';
  if (n >= 1e3) return Math.round(n / 1e3) + ' KB';
  return n + ' B';
}

function makeSvgIcon(def) {
  return window.assIcons.create(def.icon || 'shield', { size: def.size, trigger: def.trigger });
}

// ---- Saving settings --------------------------------------------------------
function savePatch(patch) {
  if (!snap) snap = { ...PREVIEW };
  const prev = { ...snap };
  if (!initialSettingsDone) {
    for (const k of Object.keys(patch)) preLoadDirtyKeys.add(k);
  }
  snap = { ...snap, ...patch };
  render();
  if (!live) {
    setStatus('preview', 'Preview only · not saved');
    return Promise.resolve();
  }
  setStatus('saving', 'Saving…');
  return send('ass.setSettings', patch).then(
    (next) => {
      if (initialSettingsDone) {
        snap = { ...snap, ...next };
      } else {
        const merged = { ...PREVIEW, ...next };
        for (const k of preLoadDirtyKeys) {
          if (Object.prototype.hasOwnProperty.call(snap, k)) merged[k] = snap[k];
        }
        snap = merged;
      }
      render();
      saved();
    },
    (reason) => {
      snap = prev;
      render();
      failed('Not saved', reason);
    },
  );
}

function save(key, value) {
  return savePatch({ [key]: value });
}

// ---- Renderers for dynamic sections -----------------------------------------
function activeLayoutPreset(s) {
  if (s.tab_layout === 'top') return 'top';
  if (s.compact_hover) return 'compact';
  return s.sidebar_side === 'right' ? 'right' : 'left';
}

function renderDefaultBrowser() {
  const state = snap.default_browser_state || 'not_default';
  const isDefault = state === 'default' || state === true;
  const checking = state === 'checking';
  const titleEl = $('default-browser-title');
  const subEl = $('default-browser-sub');
  const btn = $('default-browser-btn');
  const badge = $('default-browser-badge');
  const webBadge = $('handler-web-badge');

  if (isDefault) {
    titleEl.textContent = 'Ass is your default browser';
    subEl.textContent = 'HTTP/HTTPS links and HTML files open automatically in Ass.';
    badge.hidden = false;
    btn.hidden = true;
    if (webBadge) webBadge.textContent = 'Ass (Default)';
  } else if (checking) {
    titleEl.textContent = 'Checking default browser status…';
    subEl.textContent = 'Asking macOS LaunchServices for the current handler.';
    badge.hidden = true;
    btn.hidden = false;
    btn.disabled = true;
    if (webBadge) webBadge.textContent = 'Checking…';
  } else {
    titleEl.textContent = 'Ass is not your default browser';
    subEl.textContent = 'Make Ass your default to open web links and HTML files here automatically.';
    badge.hidden = true;
    btn.hidden = false;
    btn.disabled = false;
    if (webBadge) webBadge.textContent = 'Another browser';
  }
}

function renderLayoutCards() {
  const preset = activeLayoutPreset(snap);
  for (const card of $$('[data-layout-preset]')) {
    card.setAttribute('aria-checked', String(card.dataset.layoutPreset === preset));
  }
  const info = LAYOUT_PRESETS[preset] || LAYOUT_PRESETS.left;
  $('layout-picker-note').textContent = info.note;
}

function resolveEngineIconKey(eng) {
  if (!eng) return 'custom';
  if (typeof eng === 'string') return eng.toLowerCase();
  const kw = String(eng.keyword || '').trim().toLowerCase();
  const text = `${eng.name || ''} ${eng.url || ''}`.toLowerCase();
  if (kw === '@g' || text.includes('google')) return 'google';
  if (kw === '@ddg' || text.includes('duckduckgo')) return 'duckduckgo';
  if (kw === '@kagi' || text.includes('kagi')) return 'kagi';
  if (kw === '@sp' || text.includes('startpage')) return 'startpage';
  if (kw === '@brave' || text.includes('brave')) return 'brave';
  if (kw === '@pplx' || text.includes('perplexity')) return 'perplexity';
  if (kw === '@wiki' || text.includes('wikipedia')) return 'wikipedia';
  if (kw === '@gh' || text.includes('github')) return 'github';
  if (kw === '@mdn' || text.includes('mdn') || text.includes('developer.mozilla.org')) return 'mdn';
  return 'custom';
}

const ENGINE_ICON_SHAPES = {
  google: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M12.48 10.92v3.28h7.84c-.24 1.84-.853 3.187-1.787 4.133-1.147 1.147-2.933 2.4-6.053 2.4-4.827 0-8.6-3.893-8.6-8.72s3.773-8.72 8.6-8.72c2.6 0 4.507 1.027 5.907 2.347l2.307-2.307C18.747 1.44 16.133 0 12.48 0 5.867 0 .307 5.387.307 12s5.56 12 12.173 12c3.573 0 6.267-1.173 8.373-3.36 2.16-2.16 2.84-5.213 2.84-7.667 0-.76-.053-1.467-.173-2.053H12.48z' }],
    ],
  },
  duckduckgo: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M12 0C5.37 0 0 5.37 0 12s5.37 12 12 12 12-5.37 12-12S18.63 0 12 0zm0 .984C18.083.984 23.016 5.916 23.016 12S18.084 23.016 12 23.016.984 18.084.984 12C.984 5.917 5.916.984 12 .984zm0 .938C6.434 1.922 1.922 6.434 1.922 12c0 4.437 2.867 8.205 6.85 9.55-.237-.82-.776-2.753-1.6-6.052-1.184-4.741-2.064-8.606 2.379-9.813.047-.011.064-.064.03-.093-.514-.467-1.382-.548-2.233-.38a.06.06 0 0 1-.07-.058c0-.011 0-.023.011-.035.205-.286.572-.507.822-.64a1.843 1.843 0 0 0-.607-.335c-.059-.022-.059-.12-.006-.144.006-.006.012-.012.024-.012 1.749-.233 3.586.292 4.49 1.448.011.011.023.017.035.023 2.968.635 3.509 4.837 3.328 5.998a9.607 9.607 0 0 0 2.346-.576c.746-.286 1.008-.222 1.101-.053.1.193-.018.513-.28.81-.496.567-1.393 1.01-2.974 1.137-.546.044-1.029.024-1.445.006-.789-.035-1.339-.059-1.633.39-.192.298-.041.998 1.487 1.22 1.09.157 2.078.047 2.798-.034.643-.07 1.073-.118 1.172.069.21.402-.996 1.207-3.066 1.224-.158 0-.315-.006-.467-.011-1.283-.065-2.227-.414-2.816-.735a.094.094 0 0 1-.035-.017c-.105-.059-.31.045-.188.267.07.134.444.478 1.004.776-.058.466.087 1.184.338 2l.088-.016c.041-.009.087-.019.134-.025.507-.082.775.012.926.175.717-.536 1.913-1.294 2.03-1.154.583.694.66 2.332.53 2.99-.004.012-.017.024-.04.035-.274.117-1.783-.296-1.783-.511-.059-1.075-.26-1.173-.493-1.225h-.156c.006.006.012.018.018.03l.052.12c.093.257.24 1.063.13 1.26-.112.199-.835.297-1.284.303-.443.006-.543-.158-.637-.408-.07-.204-.103-.675-.103-.95a.857.857 0 0 1 .012-.216c-.134.058-.333.193-.397.281-.017.262-.017.682.123 1.149.07.221-1.518 1.164-1.74.99-.227-.181-.634-1.952-.459-2.67-.187.017-.338.075-.42.191-.367.508.093 2.933.582 3.248.257.169 1.54-.553 2.176-1.095.105.145.305.158.553.158.326-.012.782-.06 1.103-.158.192.45.423.972.613 1.388 4.47-1.032 7.803-5.037 7.803-9.82 0-5.566-4.512-10.078-10.078-10.078zm1.791 5.646c-.42 0-.678.146-.795.332-.023.047.047.094.094.07.14-.075.357-.161.701-.156.328.006.516.09.67.159l.023.01c.041.017.088-.03.059-.065-.134-.18-.332-.35-.752-.35zm-5.078.198a1.24 1.24 0 0 0-.522.082c-.454.169-.67.526-.67.76 0 .051.112.057.141.011.081-.123.21-.31.617-.478.408-.17.73-.146.951-.094.047.012.083-.041.041-.07a.989.989 0 0 0-.558-.211zm5.434 1.423a.651.651 0 0 0-.655.647.652.652 0 0 0 1.307 0 .646.646 0 0 0-.652-.647zm.283.262h.008a.17.17 0 0 1 .17.17c0 .093-.077.17-.17.17a.17.17 0 0 1-.17-.17c0-.09.072-.165.162-.17zm-5.358.076a.752.752 0 0 0-.758.758c0 .42.338.758.758.758s.758-.337.758-.758a.756.756 0 0 0-.758-.758zm.328.303h.01c.112 0 .2.089.2.2 0 .11-.088.197-.2.197a.195.195 0 0 1-.197-.198c0-.107.082-.194.187-.199z' }],
    ],
  },
  kagi: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M14.4829 18.392h-5.109c-1.3827 0-1.6231-1.5076-1.3827-2.1106.1203-.3015.4208-.7236.6612-1.0251.9618.5427 2.1039.8442 3.306.8442 3.847 0 6.9126-3.1357 6.9126-6.9347 0-2.0502-.9016-3.8593-2.2843-5.186l.1805-.1808c.3605-.3618.9016-.603 1.4426-.5427l.8414.0603V0h-1.4425c-1.683 0-3.0656 1.0251-3.6667 2.4724-.6011-.181-1.2622-.3016-1.9234-.3016-3.847 0-6.9126 3.1357-6.9126 6.9347 0 1.5076.481 2.9548 1.3225 4.1005-.1203.1206-.3005.2412-.4208.3015l-.1803.181c-1.3826 1.3266-2.0436 3.015-1.6832 4.9448.1805 1.025 1.0821 2.1105 1.9838 2.7134.601.4222 1.3824.6031 2.1637.6031l5.7706-.2413c.6612 0 1.2623.3015 1.6228.9046L16.4065 24l3.5464-1.206-.6011-1.3268c-.9016-1.8692-2.765-3.0752-4.869-3.0752M12.0186 5.8493c1.8033 0 3.306 1.5075 3.306 3.3165s-1.5027 3.3166-3.306 3.3166-3.306-1.5075-3.306-3.3166c0-1.8693 1.4426-3.3166 3.306-3.3166' }],
    ],
  },
  startpage: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'm16.885 14.254.04-.06a8.723 8.723 0 0 0 1.851-4.309c-1.334 0-2.648 0-3.982.04a4.901 4.901 0 0 1-4.758 3.696 4.948 4.948 0 0 1-4.56-3.044 89.632 89.632 0 0 0-3.941.514c1.035 3.697 4.46 6.405 8.501 6.405a8.76 8.76 0 0 0 3.743-.83l.06-.02.04.04 5.455 6.603c.378.454.916.711 1.513.711.458 0 .896-.158 1.234-.435.399-.336.657-.79.697-1.304.04-.514-.1-1.009-.438-1.424zM5.118 8.56c.1-2.59 2.27-4.685 4.918-4.685a4.911 4.911 0 0 1 4.898 4.389c1.314.02 2.608.04 3.922.099C18.616 3.717 14.754 0 10.036 0c-4.858 0-8.82 3.934-8.82 8.758v.178a86.7 86.7 0 0 1 3.902-.376z' }],
    ],
  },
  brave: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M15.68 0l2.096 2.38s1.84-.512 2.709.358c.868.87 1.584 1.638 1.584 1.638l-.562 1.381.715 2.047s-2.104 7.98-2.35 8.955c-.486 1.919-.818 2.66-2.198 3.633-1.38.972-3.884 2.66-4.293 2.916-.409.256-.92.692-1.38.692-.46 0-.97-.436-1.38-.692a185.796 185.796 0 01-4.293-2.916c-1.38-.973-1.712-1.714-2.197-3.633-.247-.975-2.351-8.955-2.351-8.955l.715-2.047-.562-1.381s.716-.768 1.585-1.638c.868-.87 2.708-.358 2.708-.358L8.321 0h7.36zm-3.679 14.936c-.14 0-1.038.317-1.758.69-.72.373-1.242.637-1.409.742-.167.104-.065.301.087.409.152.107 2.194 1.69 2.393 1.866.198.175.489.464.687.464.198 0 .49-.29.688-.464.198-.175 2.24-1.759 2.392-1.866.152-.108.254-.305.087-.41-.167-.104-.689-.368-1.41-.741-.72-.373-1.617-.69-1.757-.69zm0-11.278s-.409.001-1.022.206-1.278.46-1.584.46c-.307 0-2.581-.434-2.581-.434S4.119 7.152 4.119 7.849c0 .697.339.881.68 1.243l2.02 2.149c.192.203.59.511.356 1.066-.235.555-.58 1.26-.196 1.977.384.716 1.042 1.194 1.464 1.115.421-.08 1.412-.598 1.776-.834.364-.237 1.518-1.19 1.518-1.554 0-.365-1.193-1.02-1.413-1.168-.22-.15-1.226-.725-1.247-.95-.02-.227-.012-.293.284-.851.297-.559.831-1.304.742-1.8-.089-.495-.95-.753-1.565-.986-.615-.232-1.799-.671-1.947-.74-.148-.068-.11-.133.339-.175.448-.043 1.719-.212 2.292-.052.573.16 1.552.403 1.632.532.079.13.149.134.067.579-.081.445-.5 2.581-.541 2.96-.04.38-.12.63.288.724.409.094 1.097.256 1.333.256s.924-.162 1.333-.256c.408-.093.329-.344.288-.723-.04-.38-.46-2.516-.541-2.961-.082-.445-.012-.45.067-.579.08-.129 1.059-.372 1.632-.532.573-.16 1.845.009 2.292.052.449.042.487.107.339.175-.148.069-1.332.508-1.947.74-.615.233-1.476.49-1.565.986-.09.496.445 1.241.742 1.8.297.558.304.624.284.85-.02.226-1.026.802-1.247.95-.22.15-1.413.804-1.413 1.169 0 .364 1.154 1.317 1.518 1.554.364.236 1.355.755 1.776.834.422.079 1.08-.4 1.464-1.115.384-.716.039-1.422-.195-1.977-.235-.555.163-.863.355-1.066l2.02-2.149c.341-.362.68-.546.68-1.243 0-.697-2.695-3.96-2.695-3.96s-2.274.436-2.58.436c-.307 0-.972-.256-1.585-.461-.613-.205-1.022-.206-1.022-.206z' }],
    ],
  },
  perplexity: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M22.3977 7.0896h-2.3106V.0676l-7.5094 6.3542V.1577h-1.1554v6.1966L4.4904 0v7.0896H1.6023v10.3976h2.8882V24l6.932-6.3591v6.2005h1.1554v-6.0469l6.9318 6.1807v-6.4879h2.8882V7.0896zm-3.4657-4.531v4.531h-5.355l5.355-4.531zm-13.2862.0676 4.8691 4.4634H5.6458V2.6262zM2.7576 16.332V8.245h7.8476l-6.1149 6.1147v1.9723H2.7576zm2.8882 5.0404v-3.8852h.0001v-2.6488l5.7763-5.7764v7.0111l-5.7764 5.2993zm12.7086.0248-5.7766-5.1509V9.0618l5.7766 5.7766v6.5588zm2.8882-5.0652h-1.733v-1.9723L13.3948 8.245h7.8478v8.087z' }],
    ],
  },
  wikipedia: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M12.09 13.119c-.936 1.932-2.217 4.548-2.853 5.728-.616 1.074-1.127.931-1.532.029-1.406-3.321-4.293-9.144-5.651-12.409-.251-.601-.441-.987-.619-1.139-.181-.15-.554-.24-1.122-.271C.103 5.033 0 4.982 0 4.898v-.455l.052-.045c.924-.005 5.401 0 5.401 0l.051.045v.434c0 .119-.075.176-.225.176l-.564.031c-.485.029-.727.164-.727.436 0 .135.053.33.166.601 1.082 2.646 4.818 10.521 4.818 10.521l.136.046 2.411-4.81-.482-1.067-1.658-3.264s-.318-.654-.428-.872c-.728-1.443-.712-1.518-1.447-1.617-.207-.023-.313-.05-.313-.149v-.468l.06-.045h4.292l.113.037v.451c0 .105-.076.15-.227.15l-.308.047c-.792.061-.661.381-.136 1.422l1.582 3.252 1.758-3.504c.293-.64.233-.801.111-.947-.07-.084-.305-.22-.812-.24l-.201-.021c-.052 0-.098-.015-.145-.051-.045-.031-.067-.076-.067-.129v-.427l.061-.045c1.247-.008 4.043 0 4.043 0l.059.045v.436c0 .121-.059.178-.193.178-.646.03-.782.095-1.023.439-.12.186-.375.589-.646 1.039l-2.301 4.273-.065.135 2.792 5.712.17.048 4.396-10.438c.154-.422.129-.722-.064-.895-.197-.172-.346-.273-.857-.295l-.42-.016c-.061 0-.105-.014-.152-.045-.043-.029-.072-.075-.072-.119v-.436l.059-.045h4.961l.041.045v.437c0 .119-.074.18-.209.18-.648.03-1.127.18-1.443.421-.314.255-.557.616-.736 1.067 0 0-4.043 9.258-5.426 12.339-.525 1.007-1.053.917-1.503-.031-.571-1.171-1.773-3.786-2.646-5.71l.053-.036z' }],
    ],
  },
  github: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M12 .297c-6.63 0-12 5.373-12 12 0 5.303 3.438 9.8 8.205 11.385.6.113.82-.258.82-.577 0-.285-.01-1.04-.015-2.04-3.338.724-4.042-1.61-4.042-1.61C4.422 18.07 3.633 17.7 3.633 17.7c-1.087-.744.084-.729.084-.729 1.205.084 1.838 1.236 1.838 1.236 1.07 1.835 2.809 1.305 3.495.998.108-.776.417-1.305.76-1.605-2.665-.3-5.466-1.332-5.466-5.93 0-1.31.465-2.38 1.235-3.22-.135-.303-.54-1.523.105-3.176 0 0 1.005-.322 3.3 1.23.96-.267 1.98-.399 3-.405 1.02.006 2.04.138 3 .405 2.28-1.552 3.285-1.23 3.285-1.23.645 1.653.24 2.873.12 3.176.765.84 1.23 1.91 1.23 3.22 0 4.61-2.805 5.625-5.475 5.92.42.36.81 1.096.81 2.22 0 1.606-.015 2.896-.015 3.286 0 .315.21.69.825.57C20.565 22.092 24 17.592 24 12.297c0-6.627-5.373-12-12-12' }],
    ],
  },
  mdn: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'm21.538 1.1-6.745 21.8h-2.77L18.77 1.1ZM24 1.1v21.8h-2.462V1.1Zm-12 0v21.8H9.538V1.1Zm-2.462 0L2.77 22.9H0L6.746 1.1Z' }],
    ],
  },
  custom: {
    viewBox: '0 0 16 16',
    shapes: [
      ['circle', 'ico-stroke', { cx: '8', cy: '8', r: '5.5' }],
      ['ellipse', 'ico-stroke', { cx: '8', cy: '8', rx: '2.4', ry: '5.5' }],
      ['path', 'ico-stroke', { d: 'M2.8 8h10.4' }],
    ],
  },
};

function makeEngineIcon(keyOrEng) {
  const ns = 'http://www.w3.org/2000/svg';
  const key = resolveEngineIconKey(keyOrEng);
  const spec = ENGINE_ICON_SHAPES[key] || ENGINE_ICON_SHAPES.custom;
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('class', 'eng-ico');
  svg.setAttribute('viewBox', spec.viewBox);
  svg.setAttribute('aria-hidden', 'true');
  if (spec.viewBox === '0 0 24 24') svg.setAttribute('fill', 'currentColor');
  for (const [tag, cls, attrs] of spec.shapes) {
    const el = document.createElementNS(ns, tag);
    el.setAttribute('class', cls);
    for (const [k, v] of Object.entries(attrs)) el.setAttribute(k, v);
    svg.appendChild(el);
  }
  return svg;
}

function renderCustomEngines() {
  const list = $('custom-engines-list');
  const engines = Array.isArray(snap.custom_search_engines) ? snap.custom_search_engines : [];
  if (!engines.length) {
    const empty = document.createElement('span');
    empty.className = 'sh-dim';
    empty.textContent = 'No custom @keywords yet. Add one below.';
    list.replaceChildren(empty);
    return;
  }
  list.replaceChildren(...engines.map((eng, idx) => {
    const row = document.createElement('div');
    row.className = 'engine-row';
    row.setAttribute('role', 'listitem');

    const lead = document.createElement('div');
    lead.className = 'engine-lead';

    const badge = document.createElement('span');
    badge.className = 'engine-ico-badge';
    badge.setAttribute('aria-hidden', 'true');
    badge.appendChild(makeEngineIcon(eng));

    const meta = document.createElement('div');
    meta.className = 'engine-meta';
    const titleLine = document.createElement('div');
    titleLine.className = 'engine-title-line';
    const kw = document.createElement('kbd');
    kw.className = 'key';
    kw.textContent = eng.keyword;
    const name = document.createElement('span');
    name.className = 'sh-lab';
    name.textContent = eng.name;
    titleLine.append(kw, name);
    const url = document.createElement('span');
    url.className = 'engine-url';
    url.textContent = eng.url;
    meta.append(titleLine, url);

    lead.append(badge, meta);

    const acts = document.createElement('div');
    acts.className = 'engine-acts';

    const editBtn = document.createElement('button');
    editBtn.type = 'button';
    editBtn.className = 'sh-btn pq-clear-btn';
    editBtn.textContent = 'Edit';
    editBtn.addEventListener('click', () => openEngineEditor(idx));

    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'sh-btn pq-clear-btn';
    delBtn.textContent = 'Remove';
    delBtn.setAttribute('aria-label', 'Remove ' + eng.name);
    delBtn.addEventListener('click', () => {
      const next = engines.filter((_, i) => i !== idx);
      save('custom_search_engines', next);
    });

    const sw = document.createElement('button');
    sw.type = 'button';
    sw.className = 'switch';
    sw.setAttribute('role', 'switch');
    sw.setAttribute('aria-checked', String(eng.enabled !== false));
    sw.setAttribute('aria-label', 'Enable ' + eng.name);
    const thumb = document.createElement('span');
    thumb.className = 'switch-thumb';
    sw.appendChild(thumb);
    sw.addEventListener('click', () => {
      const next = engines.map((item, i) => (i === idx ? { ...item, enabled: item.enabled === false } : item));
      save('custom_search_engines', next);
    });

    acts.append(editBtn, delBtn, sw);
    row.append(lead, acts);
    return row;
  }));
}

function renderStorage() {
  const cache = Math.max(0, Number(storageData.cache_bytes) || 0);
  const cookies = Math.max(0, Number(storageData.site_data_bytes ?? storageData.cookies_bytes) || 0);
  const history = Math.max(0, Number(storageData.history_bytes) || 0);
  const sum = cache + cookies + history;
  const total = Math.max(sum, Number(storageData.total_bytes) || 0);

  $('storage-total').textContent = formatBytes(total);
  $('storage-cache-val').textContent = formatBytes(cache);
  $('storage-cookies-val').textContent = formatBytes(cookies);
  $('storage-history-val').textContent = formatBytes(history);

  const safeTotal = sum || 1;
  $('seg-cache').style.flexGrow = String(cache > 0 ? Math.max(cache / safeTotal, 0.03) : 0);
  $('seg-cookies').style.flexGrow = String(cookies > 0 ? Math.max(cookies / safeTotal, 0.03) : 0);
  $('seg-history').style.flexGrow = String(history > 0 ? Math.max(history / safeTotal, 0.03) : 0);
  $('seg-cache').hidden = cache === 0;
  $('seg-cookies').hidden = cookies === 0;
  $('seg-history').hidden = history === 0;

  const sites = Array.isArray(storageData.sites) ? storageData.sites : [];
  $('storage-sites-count').textContent = sites.length ? sites.length + ' shown' : 'None';
  const list = $('storage-sites-list');
  if (!sites.length) {
    const empty = document.createElement('span');
    empty.className = 'sh-dim';
    empty.textContent = 'No per-site storage recorded.';
    list.replaceChildren(empty);
    return;
  }
  list.replaceChildren(...sites.map((site) => {
    const row = document.createElement('div');
    row.className = 'storage-site-row';
    row.setAttribute('role', 'listitem');
    const host = document.createElement('span');
    host.className = 'storage-site-host';
    host.textContent = site.host;

    const right = document.createElement('div');
    right.className = 'storage-site-right';
    const sz = document.createElement('span');
    sz.className = 'sh-dim num';
    sz.textContent = formatBytes(site.bytes);
    const clr = document.createElement('button');
    clr.type = 'button';
    clr.className = 'sh-btn pq-clear-btn';
    clr.textContent = 'Clear';
    clr.setAttribute('aria-label', 'Clear data for ' + site.host);
    clr.addEventListener('click', () => {
      if (!live) {
        const prevSiteData = Number(storageData.site_data_bytes ?? storageData.cookies_bytes) || 0;
        const nextSiteData = Math.max(0, prevSiteData - (site.bytes || 0));
        storageData = {
          ...storageData,
          site_data_bytes: nextSiteData,
          total_bytes: Math.max(0, (Number(storageData.cache_bytes) || 0) + nextSiteData + (Number(storageData.history_bytes) || 0)),
          sites: sites.filter((s) => s.host !== site.host),
        };
        renderStorage();
        setStatus('preview', 'Preview only · cleared ' + site.host);
        return;
      }
      clr.disabled = true;
      send('ass.clearSiteDataForHost', site.host).then(
        () => {
          saved('Cleared ' + site.host);
          loadStorageUsage();
        },
        (reason) => {
          clr.disabled = false;
          failed('Could not clear site', reason);
        },
      );
    });
    right.append(sz, clr);
    row.append(host, right);
    return row;
  }));
}

function renderPermissions() {
  const grid = $('permissions-grid');
  const perms = (snap && snap.permissions) || {};
  grid.replaceChildren(...PERMISSION_DEFS.map((def) => {
    const val = perms[def.key] || (def.key === 'autoplay' || def.key === 'popups' ? 'block' : def.key === 'sound' ? 'allow' : 'ask');
    const item = document.createElement('div');
    item.className = 'perm-item';

    const main = document.createElement('div');
    main.className = 'perm-main';

    const idWrap = document.createElement('div');
    idWrap.className = 'perm-id';
    idWrap.appendChild(makeSvgIcon(def));
    const lab = document.createElement('span');
    lab.textContent = def.label;
    idWrap.appendChild(lab);

    const ctls = document.createElement('div');
    ctls.className = 'perm-controls';

    const seg = document.createElement('div');
    seg.className = 'sh-seg';
    seg.setAttribute('role', 'group');
    seg.setAttribute('aria-label', def.label + ' policy');
    const opts = def.key === 'sound'
      ? [['allow', 'Allow'], ['block', 'Mute']]
      : [['ask', 'Ask'], ['allow', 'Allow'], ['block', 'Block']];
    for (const [optVal, optLabel] of opts) {
      const b = document.createElement('button');
      b.type = 'button';
      b.textContent = optLabel;
      b.setAttribute('aria-pressed', String(val === optVal));
      b.addEventListener('click', () => {
        const nextPerms = { ...perms, [def.key]: optVal };
        snap = { ...snap, permissions: nextPerms };
        renderPermissions();
        if (!live) {
          setStatus('preview', 'Preview only · not saved');
          return;
        }
        setStatus('saving', 'Saving…');
        send('ass.setSettings', { permissions_patch: { [def.key]: optVal } }).then(
          (next) => { snap = { ...snap, ...next }; render(); saved(); },
          (reason) => { snap = { ...snap, permissions: perms }; renderPermissions(); failed('Not saved', reason); },
        );
      });
      seg.appendChild(b);
    }

    const excBtn = document.createElement('button');
    excBtn.type = 'button';
    excBtn.className = 'sh-btn pq-clear-btn';
    const isOpen = openExceptions.has(def.key);
    excBtn.setAttribute('aria-expanded', String(isOpen));
    excBtn.textContent = isOpen ? 'Hide sites' : 'Exceptions';
    excBtn.addEventListener('click', () => {
      if (openExceptions.has(def.key)) {
        openExceptions.delete(def.key);
        renderPermissions();
      } else {
        openExceptions.add(def.key);
        loadPermissionExceptions(def.key);
      }
    });

    ctls.append(seg, excBtn);
    main.append(idWrap, ctls);
    item.appendChild(main);

    if (isOpen) {
      const wrap = document.createElement('div');
      wrap.className = 'perm-exc-wrap';
      const rows = exceptionsCache.get(def.key) || [];
      if (!rows.length) {
        const none = document.createElement('span');
        none.className = 'sh-dim';
        none.textContent = 'No site exceptions for ' + def.label.toLowerCase() + '.';
        wrap.appendChild(none);
      } else {
        for (const exc of rows) {
          const er = document.createElement('div');
          er.className = 'perm-exc-row';
          const orig = document.createElement('span');
          orig.textContent = exc.origin;
          const right = document.createElement('div');
          right.className = 'clear-actions';
          const badge = document.createElement('span');
          badge.className = 'sh-dim';
          badge.textContent = exc.setting;
          const rm = document.createElement('button');
          rm.type = 'button';
          rm.className = 'sh-btn pq-clear-btn';
          rm.textContent = 'Remove';
          rm.addEventListener('click', () => {
            if (!live) {
              exceptionsCache.set(def.key, rows.filter((x) => x.origin !== exc.origin));
              renderPermissions();
              setStatus('preview', 'Preview only · removed exception');
              return;
            }
            send('ass.removePermissionException', def.key, exc.origin).then(
              () => loadPermissionExceptions(def.key),
              (reason) => failed('Not removed', reason),
            );
          });
          right.append(badge, rm);
          er.append(orig, right);
          wrap.appendChild(er);
        }
      }
      item.appendChild(wrap);
    }
    return item;
  }));
}

function renderSpecimen() {
  const card = $('specimen-card');
  if (!card || !snap) return;
  const zoom = Number(snap.default_zoom) || 100;
  const fontSize = Number(snap.font_size) || 16;
  const std = FONT_STACKS[snap.font_standard] || FONT_STACKS['System UI'];
  const serif = FONT_STACKS[snap.font_serif] || FONT_STACKS['New York'];
  const sans = FONT_STACKS[snap.font_sans] || FONT_STACKS['San Francisco'];
  const mono = FONT_STACKS[snap.font_mono] || FONT_STACKS['SF Mono'];

  card.style.setProperty('--spec-scale', String(zoom / 100));
  card.style.setProperty('--spec-size', fontSize + 'px');
  card.style.setProperty('--spec-std', std);
  card.style.setProperty('--spec-serif', serif);
  card.style.setProperty('--spec-sans', sans);
  card.style.setProperty('--spec-mono', mono);

  $('specimen-badge').textContent = Math.round(zoom) + '% · ' + fontSize + ' px';
  $('specimen-mono').textContent = `const zoom = ${(zoom / 100).toFixed(2)}; // ${snap.font_mono || 'SF Mono'}`;

  for (const b of $$('#zoom-presets [data-zoom]')) {
    b.setAttribute('aria-pressed', String(Number(b.dataset.zoom) === zoom));
  }
}

function renderLanguages() {
  const list = $('lang-list');
  const langs = Array.isArray(snap.accept_languages) && snap.accept_languages.length
    ? snap.accept_languages
    : ['en-US'];
  list.replaceChildren(...langs.map((code, idx) => {
    const pill = document.createElement('div');
    pill.className = 'lang-pill';
    pill.setAttribute('role', 'listitem');

    const name = document.createElement('div');
    name.className = 'lang-name';
    const rank = document.createElement('span');
    rank.className = 'sh-dim num';
    rank.textContent = String(idx + 1) + '.';
    const label = document.createElement('span');
    label.textContent = LANG_LABELS[code] || code;
    const tag = document.createElement('code');
    tag.textContent = code;
    name.append(rank, label, tag);

    const acts = document.createElement('div');
    acts.className = 'lang-acts';
    if (idx > 0) {
      const up = document.createElement('button');
      up.type = 'button';
      up.className = 'sh-btn pq-clear-btn';
      up.textContent = 'Move up';
      up.addEventListener('click', () => {
        const next = [...langs];
        [next[idx - 1], next[idx]] = [next[idx], next[idx - 1]];
        save('accept_languages', next);
      });
      acts.appendChild(up);
    }
    if (langs.length > 1) {
      const rm = document.createElement('button');
      rm.type = 'button';
      rm.className = 'sh-btn pq-clear-btn';
      rm.textContent = 'Remove';
      rm.addEventListener('click', () => {
        save('accept_languages', langs.filter((_, i) => i !== idx));
      });
      acts.appendChild(rm);
    }

    pill.append(name, acts);
    return pill;
  }));
  if (langPop && langPop.dataset.open === 'true') renderLangOptions();
}

function renderAuditLog() {
  const list = $('agent-audit-list');
  const summary = $('agent-audit-summary');
  const entries = Array.isArray(snap.audit_log) ? snap.audit_log : [];
  summary.textContent = entries.length ? entries.length + ' recent events' : 'No recent activity';
  if (!entries.length) {
    const empty = document.createElement('span');
    empty.className = 'sh-dim';
    empty.textContent = 'Actions appear here once a connected AI agent runs.';
    list.replaceChildren(empty);
    return;
  }
  list.replaceChildren(...entries.slice(0, 12).map((item) => {
    const row = document.createElement('div');
    row.className = 'audit-row';
    row.setAttribute('role', 'listitem');
    const left = document.createElement('span');
    left.className = 'audit-tool';
    let host = item.host || '';
    if (!host && item.address) {
      try { host = new URL(item.address).host; } catch { host = item.address; }
    }
    const label = String(item.tool || item.method || 'action').replace(/_/g, ' ');
    left.textContent = host ? `${label} · ${host}` : label;
    const right = document.createElement('span');
    right.className = 'sh-dim num';
    let when = item.ts || item.time || '';
    if (when) {
      const d = new Date(when);
      if (!Number.isNaN(d.getTime())) {
        when = d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
      }
    }
    const outcome = item.outcome === 'ok' ? 'Done' : (item.outcome || item.status || '');
    right.textContent = [outcome, when].filter(Boolean).join(' · ');
    row.append(left, right);
    return row;
  }));
}

function renderShortcuts() {
  const grid = $('kbd-grid');
  const custom = (snap && snap.custom_shortcuts) || {};
  grid.replaceChildren(...SHORTCUT_DEFS.map((def) => {
    const row = document.createElement('div');
    row.className = 'sh-kbd-row';
    const label = document.createElement('span');
    label.textContent = def.label;
    const chip = document.createElement('button');
    chip.type = 'button';
    chip.className = 'kbd-chip';
    const isRec = recordingShortcutId === def.id;
    chip.dataset.recording = String(isRec);
    chip.textContent = isRec ? 'Press keys…' : (custom[def.id] || def.def);
    chip.setAttribute('aria-label', def.label + ' shortcut: ' + (custom[def.id] || def.def));
    chip.addEventListener('click', () => {
      recordingShortcutId = recordingShortcutId === def.id ? null : def.id;
      renderShortcuts();
    });
    row.append(label, chip);
    return row;
  }));
}

// ---- Main Render ------------------------------------------------------------
function render() {
  if (!snap) return;
  for (const sw of $$('.switch[data-key]')) {
    sw.setAttribute('aria-checked', String(snap[sw.dataset.key] === true));
  }
  const normalizedArchive = snap.auto_archive === 'never' ? 'off' : snap.auto_archive;
  for (const seg of $$('.sh-seg[data-key]')) {
    const rawVal = seg.dataset.key === 'auto_archive' ? normalizedArchive : snap[seg.dataset.key];
    const val = seg.dataset.type === 'bool'
      ? String(rawVal === true)
      : (typeof rawVal === 'boolean' ? String(rawVal) : rawVal);
    for (const b of seg.querySelectorAll('button')) {
      b.setAttribute('aria-pressed', String(b.dataset.value === val));
    }
  }
  for (const range of $$('input[type="range"][data-key]')) {
    if (document.activeElement !== range) range.value = String(snap[range.dataset.key] ?? range.min);
    const out = document.querySelector(`[data-out="${range.dataset.key}"]`);
    if (out) out.textContent = formatRangeOut(range.dataset.key, range.value);
  }
  for (const sel of $$('select.sh-select[data-key]')) {
    if (document.activeElement !== sel && snap[sel.dataset.key]) {
      const val = String(snap[sel.dataset.key]);
      if (!Array.from(sel.options).some((o) => o.value === val)) {
        sel.appendChild(new Option(val, val));
      }
      sel.value = val;
    }
  }
  for (const input of $$('input.sh-input[data-key]')) {
    if (document.activeElement !== input) {
      input.value = String(snap[input.dataset.key] ?? '');
      input.removeAttribute('aria-invalid');
    }
  }

  renderDefaultBrowser();
  renderLayoutCards();
  renderAirTrafficRules();
  renderCustomEngines();
  renderPermissions();
  renderSpecimen();
  renderLanguages();
  renderAuditLog();
  renderShortcuts();

  $('download-dir-val').textContent = snap.download_dir || '~/Downloads';
  $('handler-pdf-badge').textContent = snap.pdf_open_in_browser !== false ? 'Built-in viewer' : 'System Preview';

  $('engine-preview').textContent =
    (ENGINES[snap.search_engine] || ENGINES.google) + 'ass+browser';
  $('art-badge').textContent =
    (ART_NAMES[snap.art_style] || ART_NAMES.mark) +
    (snap.art_style === 'custom-image' || snap.art_style === 'custom-photo'
      ? ''
      : ' · ' + (snap.art_motion === 'still' ? 'Still' : 'Gentle'));
  $('scope-note').textContent = SCOPE_NOTES[snap.agent_scope] || '';

  // Shield & Post-Quantum Hero Card
  const blocked = Number(snap.shield_blocked_total) || 0;
  $('shield-blocked-count').textContent = blocked.toLocaleString();
  const lvl = snap.shield_level || 'standard';
  $('shield-hero-level').textContent = lvl === 'strict' ? 'Strict' : lvl === 'off' ? 'Off' : 'Standard';
  $('shield-hero-pq').textContent = snap.pq_cnsa2_enabled ? 'CNSA 2.0 · ML-KEM-1024' : 'ML-KEM-768 active';

  // Strict PQ per-site allowlist
  const allow = Array.isArray(snap.strict_pq_allowlist) ? snap.strict_pq_allowlist : [];
  const allowWrap = $('pq-allow-wrap');
  const allowList = $('pq-allow-list');
  allowWrap.hidden = allow.length === 0;
  allowList.replaceChildren(...allow.map((host) => {
    const chip = document.createElement('span');
    chip.className = 'pq-chip';
    chip.setAttribute('role', 'listitem');
    const name = document.createElement('span');
    name.className = 'pq-chip-host';
    name.textContent = host;
    const rm = document.createElement('button');
    rm.type = 'button';
    rm.className = 'pq-chip-rm';
    rm.setAttribute('aria-label', 'Remove ' + host);
    rm.title = 'Remove ' + host;
    rm.textContent = '×';
    rm.addEventListener('click', () => {
      if (!live) {
        snap = { ...snap, strict_pq_allowlist: allow.filter((h) => h !== host) };
        render();
        setStatus('preview', 'Preview only · not saved');
        return;
      }
      setStatus('saving', 'Saving…');
      send('ass.setSettings', { strict_pq_allowlist_remove: host }).then(
        (next) => { snap = next; render(); saved(); },
        (reason) => failed('Not saved', reason),
      );
    });
    chip.append(name, rm);
    return chip;
  }));

  // Secure DNS
  const dnsMode = snap.secure_dns_mode || 'automatic';
  $('doh-custom-wrap').hidden = dnsMode !== 'secure';
  $('doh-note').textContent = DOH_NOTES[dnsMode] || DOH_NOTES.automatic;
  const tpl = String(snap.secure_dns_templates || '').trim();
  for (const btn of $$('#doh-presets [data-doh]')) {
    btn.classList.toggle('solid', btn.dataset.doh === tpl);
  }

  // AI Agents
  const conns = Array.isArray(snap.connections) ? snap.connections : [];
  const approved = conns.filter((c) => c.approved).length;
  const waiting = conns.filter((c) => c.pending_approval).length;
  let summary;
  if (!snap.agent_enabled) summary = 'Agents are off. No agent can connect.';
  else if (!conns.length) summary = 'No agent is connected.';
  else {
    summary = approved + ' connected';
    if (waiting) summary += ' · ' + waiting + ' waiting for your approval';
  }
  $('clients-summary').textContent = summary;
  $('stop-all').disabled = !live || conns.length === 0;

  // Sync status
  const syncStatus = $('sync-status');
  if (syncStatus) {
    const rev = Number(snap.sync_last_revision) || 0;
    const tls = String(snap.sync_last_tls || '').trim();
    if (rev > 0) {
      syncStatus.textContent = tls ? `Rev ${rev} · ${tls}` : `Synced · Rev ${rev}`;
    } else if (snap.sync_paired) {
      syncStatus.textContent = 'Device paired (256-bit vault key ready)';
    } else {
      syncStatus.textContent = 'Not synced yet';
    }
  }

  // Updates (clean arc/zen status without manifest URL noise)
  const verEl = $('updater-version');
  const curVer = String(snap.updater_current_version || '0.1.0').trim();
  if (verEl) verEl.textContent = `v${curVer}`;

  const availVer = String(snap.updater_available_version || '').trim();
  const stagedVer = String(snap.updater_staged_version || '').trim();
  const stagedStatus = String(snap.updater_staged_status || '').trim();
  const checkBtn = $('updater-check');
  const stageBtn = $('updater-stage');
  const applyBtn = $('updater-apply');
  if (stageBtn) {
    const showStage = Boolean(availVer && availVer !== curVer && stagedStatus !== 'staged');
    stageBtn.hidden = !showStage;
    if (showStage) stageBtn.textContent = `Download v${availVer}`;
  }
  if (applyBtn) {
    const showApply = stagedStatus === 'staged';
    applyBtn.hidden = !showApply;
    if (showApply) {
      applyBtn.textContent = stagedVer ? `Update ready — Restart to update (v${stagedVer})` : 'Update ready — Restart to update';
    }
  }
  if (checkBtn) {
    checkBtn.hidden = stagedStatus === 'staged';
  }

  const mtcEl = $('updater-mtc');
  if (mtcEl && snap.updater_mtc) {
    const crs = Number(snap.updater_mtc.crsVersion) || 0;
    const anchors = Number(snap.updater_mtc.anchorCount) || 0;
    if (snap.updater_mtc.enabled && anchors > 0) {
      mtcEl.textContent = `Active · ${anchors} quantum roots`;
    } else {
      mtcEl.textContent = crs > 0 ? `Ready (trust store v${crs}) · waiting for 2027 web rollout` : 'Ready · waiting for 2027 web rollout';
    }
  }
  const updStatus = $('updater-status');
  if (updStatus && !updStatus.dataset.liveMessage) {
    const rbReason = String(snap.updater_rollback_reason || '').trim();
    if (stagedStatus === 'rolled_back') {
      updStatus.textContent = rbReason
        ? `Rolled back to v${curVer} · ${rbReason}`
        : `Rolled back cleanly to v${curVer}`;
    } else if (stagedStatus === 'staged' && stagedVer) {
      updStatus.textContent = `v${stagedVer} ready to install`;
    } else if (availVer && availVer !== curVer) {
      updStatus.textContent = `v${availVer} available`;
    } else {
      updStatus.textContent = 'Up to date';
    }
  }
}

// ---- Generic Control Bindings -----------------------------------------------
for (const sw of $$('.switch[data-key]')) {
  sw.addEventListener('click', () => {
    if (snap) save(sw.dataset.key, snap[sw.dataset.key] !== true);
  });
}
for (const seg of $$('.sh-seg[data-key]')) {
  for (const b of seg.querySelectorAll('button')) {
    b.addEventListener('click', () => {
      const val = seg.dataset.type === 'bool' ? b.dataset.value === 'true' : b.dataset.value;
      save(seg.dataset.key, val);
    });
  }
}
for (const range of $$('input[type="range"][data-key]')) {
  const out = document.querySelector(`[data-out="${range.dataset.key}"]`);
  range.addEventListener('input', () => {
    const val = Number(range.value);
    if (out) out.textContent = formatRangeOut(range.dataset.key, val);
    if (snap && (range.dataset.key === 'default_zoom' || range.dataset.key === 'font_size')) {
      snap = { ...snap, [range.dataset.key]: val };
      renderSpecimen();
    }
  });
  range.addEventListener('change', () => save(range.dataset.key, Number(range.value)));
}
for (const sel of $$('select.sh-select[data-key]')) {
  sel.addEventListener('change', () => save(sel.dataset.key, sel.value));
}

// ---- Signature Card Actions -------------------------------------------------
$('default-browser-btn').addEventListener('click', () => {
  if (!live) {
    snap = { ...snap, default_browser_state: 'default' };
    renderDefaultBrowser();
    setStatus('preview', 'Preview only · set as default');
    return;
  }
  const btn = $('default-browser-btn');
  btn.disabled = true;
  send('ass.setDefaultBrowser').then(
    (res) => {
      btn.disabled = false;
      const nextState = (res && (res.state || res.default_browser_state)) || 'default';
      snap = { ...snap, default_browser_state: nextState };
      renderDefaultBrowser();
      saved(nextState === 'default' ? 'Ass set as default browser' : 'Default browser status updated');
    },
    (reason) => {
      btn.disabled = false;
      failed('Could not set default browser', reason);
    },
  );
});

for (const card of $$('[data-layout-preset]')) {
  card.addEventListener('click', () => {
    const preset = card.dataset.layoutPreset;
    if (preset === 'left') savePatch({ tab_layout: 'sidebar', sidebar_side: 'left', compact_hover: false });
    else if (preset === 'right') savePatch({ tab_layout: 'sidebar', sidebar_side: 'right', compact_hover: false });
    else if (preset === 'top') savePatch({ tab_layout: 'top', compact_hover: false });
    else if (preset === 'compact') savePatch({ tab_layout: 'sidebar', compact_hover: true });
  });
}

// ---- Search Tab: Custom Search Engines --------------------------------------
const engEditor = $('engine-editor');
function openEngineEditor(index = -1) {
  editingEngineIndex = index;
  $('eng-err').textContent = '';
  const engines = Array.isArray(snap && snap.custom_search_engines) ? snap.custom_search_engines : [];
  if (index >= 0 && engines[index]) {
    $('eng-name').value = engines[index].name || '';
    $('eng-kw').value = engines[index].keyword || '';
    $('eng-url').value = engines[index].url || '';
  } else {
    $('eng-name').value = '';
    $('eng-kw').value = '';
    $('eng-url').value = '';
  }
  engEditor.hidden = false;
  $('eng-name').focus();
}

$('eng-add-btn').addEventListener('click', () => openEngineEditor(-1));
$('eng-cancel-btn').addEventListener('click', () => { engEditor.hidden = true; });
$('eng-save-btn').addEventListener('click', () => {
  const name = $('eng-name').value.trim();
  let keyword = $('eng-kw').value.trim();
  const url = $('eng-url').value.trim();
  const err = $('eng-err');
  if (!name) { err.textContent = 'Enter an engine name.'; return; }
  if (!keyword) { err.textContent = 'Enter a keyword (e.g. @gh).'; return; }
  if (!keyword.startsWith('@')) keyword = '@' + keyword;
  let parsed;
  try { parsed = new URL(url.replace('%s', 'query')); } catch { parsed = null; }
  if (!parsed || (parsed.protocol !== 'https:' && parsed.protocol !== 'http:') || !url.includes('%s')) {
    err.textContent = 'Enter an https:// URL containing %s.';
    return;
  }
  const list = Array.isArray(snap && snap.custom_search_engines) ? [...snap.custom_search_engines] : [];
  const item = { name, keyword, url, enabled: true };
  if (editingEngineIndex >= 0 && editingEngineIndex < list.length) {
    item.enabled = list[editingEngineIndex].enabled !== false;
    list[editingEngineIndex] = item;
  } else {
    list.push(item);
  }
  engEditor.hidden = true;
  save('custom_search_engines', list);
});

// ---- Tabs: Air Traffic Control Routing -------------------------------------
let editingAtcIndex = -1;
let desiredAtcSpaceId = '';
const atcEditor = $('atc-editor');
const atcSpaceSel = $('atc-space');
const atcDefaultSel = $('atc-default-target');
const atcTestInput = $('atc-test-url');
const atcTestOut = $('atc-test-out');
if (atcSpaceSel && typeof HTMLSelectElement === 'function') {
  const valueDesc = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'value');
  if (valueDesc && valueDesc.get && valueDesc.set) {
    Object.defineProperty(atcSpaceSel, 'value', {
      configurable: true,
      get() {
        const cur = valueDesc.get.call(this);
        return cur || desiredAtcSpaceId || '';
      },
      set(v) {
        const next = String(v ?? '');
        desiredAtcSpaceId = next;
        if (next && ![...this.options].some((o) => o.value === next)) {
          this.appendChild(new Option(next, next));
        }
        valueDesc.set.call(this, next);
      },
    });
    atcSpaceSel.addEventListener('change', () => {
      desiredAtcSpaceId = valueDesc.get.call(atcSpaceSel) || '';
    });
  }
}
const SAMPLE_ROUTING_HOSTS = [
  { host: 'github.com', pattern: 'github.com', title: 'GitHub', source: 'open', visitCount: 24 },
  { host: 'linear.app', pattern: 'linear.app', title: 'Linear', source: 'pinned', visitCount: 16 },
  { host: 'figma.com', pattern: 'figma.com', title: 'Figma', source: 'history', visitCount: 11 },
  { host: 'docs.rs', pattern: 'docs.rs', title: 'Rust Docs', source: 'bookmark', visitCount: 8 },
];

function formatAtcPattern(raw) {
  let s = String(raw || '').trim();
  s = s.replace(/^[a-z*]+:\/\//i, '');
  if (s.endsWith('/*') && s.indexOf('/') === s.length - 2) {
    s = s.slice(0, -2);
  } else if (s.endsWith('/') && s.indexOf('/') === s.length - 1) {
    s = s.slice(0, -1);
  }
  return s;
}

function availableSpacesList() {
  const sp = Array.isArray(snap && snap.spaces) && snap.spaces.length
    ? snap.spaces
    : PREVIEW.spaces;
  return sp.filter((x) => x && typeof x.id === 'string' && x.id);
}

function spaceNameForId(id) {
  const found = availableSpacesList().find((x) => x.id === id);
  return found ? (found.name || found.id) : id;
}

function matchAtcGlob(patternRaw, urlRaw) {
  let pat = formatAtcPattern(patternRaw).toLowerCase();
  if (!pat) return false;
  let parsed;
  try {
    const candidate = /^https?:\/\//i.test(urlRaw) ? urlRaw : ('https://' + String(urlRaw || '').trim());
    parsed = new URL(candidate);
  } catch {
    return false;
  }
  const host = (parsed.hostname || '').toLowerCase();
  const hostPort = (parsed.host || host).toLowerCase();
  const target = host + (parsed.pathname || '/');
  const slash = pat.indexOf('/');
  const hasPath = slash >= 0;
  const hostPat = hasPath ? pat.slice(0, slash) : pat;
  const globMatch = (pattern, text) => {
    const esc = pattern.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*');
    return new RegExp('^' + esc + '$', 'i').test(text);
  };
  if (hasPath) {
    return globMatch(pat, target) || globMatch(pat, hostPort + (parsed.pathname || '/'));
  }
  if (hostPat.startsWith('*.')) {
    const bare = hostPat.slice(2);
    return host === bare || host.endsWith('.' + bare);
  }
  if (hostPat.includes('*')) {
    return globMatch(hostPat, host) || globMatch(hostPat, hostPort);
  }
  return host === hostPat || hostPort === hostPat || host.endsWith('.' + hostPat);
}

function updateAtcTestResult() {
  if (!atcTestInput || !atcTestOut) return;
  const raw = atcTestInput.value.trim();
  if (!raw) {
    atcTestOut.textContent = 'Type a URL to test';
    return;
  }
  const rules = Array.isArray(snap && snap.air_traffic_rules) ? snap.air_traffic_rules : [];
  const hit = rules.find((r) => r && r.enabled !== false && matchAtcGlob(r.pattern, raw));
  atcTestOut.textContent = hit ? ('→ ' + spaceNameForId(hit.spaceId)) : 'No match (stays active Space)';
}

function renderAirTrafficRules() {
  const list = $('atc-rules-list');
  if (!list) return;
  const spaces = availableSpacesList();
  if (atcSpaceSel) {
    const curVal = desiredAtcSpaceId || atcSpaceSel.value;
    const spaceOpts = spaces.map((sp) => new Option(sp.name || sp.id, sp.id));
    if (atcEditor && !atcEditor.hidden && curVal && !spaces.some((sp) => sp.id === curVal)) {
      spaceOpts.push(new Option(curVal, curVal));
    }
    atcSpaceSel.replaceChildren(...spaceOpts);
    if (curVal && (spaces.some((sp) => sp.id === curVal) || (atcEditor && !atcEditor.hidden))) {
      atcSpaceSel.value = curVal;
    }
    if (atcSpaceSel._assSync) atcSpaceSel._assSync();
  }
  if (atcDefaultSel) {
    const targetVal = (snap && typeof snap.air_traffic_default_target === 'string' && snap.air_traffic_default_target)
      ? snap.air_traffic_default_target
      : 'little_ass';
    const opts = [
      new Option('Little Ass (floating peek)', 'little_ass'),
      new Option('Current Space', 'active'),
      ...spaces.map((sp) => new Option((sp.name || sp.id) + ' Space', sp.id)),
    ];
    atcDefaultSel.replaceChildren(...opts);
    atcDefaultSel.value = [...atcDefaultSel.options].some((o) => o.value === targetVal) ? targetVal : 'little_ass';
    if (atcDefaultSel._assSync) atcDefaultSel._assSync();
  }
  const rules = Array.isArray(snap && snap.air_traffic_rules) ? snap.air_traffic_rules : [];
  if (!rules.length) {
    const empty = document.createElement('span');
    empty.className = 'sh-dim';
    empty.textContent = 'No rules yet. Matching links open in their assigned Space.';
    list.replaceChildren(empty);
    updateAtcTestResult();
    return;
  }
  list.replaceChildren(...rules.map((rule, idx) => {
    const displayPat = formatAtcPattern(rule.pattern);
    const row = document.createElement('div');
    row.className = 'atc-row';
    row.setAttribute('role', 'listitem');

    const lead = document.createElement('div');
    lead.className = 'atc-lead';
    const pat = document.createElement('span');
    pat.className = 'atc-domain';
    pat.textContent = displayPat;
    const arrow = document.createElement('span');
    arrow.className = 'sh-dim';
    arrow.textContent = '→';
    const spPill = document.createElement('span');
    spPill.className = 'atc-space-pill';
    spPill.textContent = spaceNameForId(rule.spaceId);
    lead.append(pat, arrow, spPill);

    const acts = document.createElement('div');
    acts.className = 'atc-acts';
    const editBtn = document.createElement('button');
    editBtn.type = 'button';
    editBtn.className = 'sh-btn';
    editBtn.textContent = 'Edit';
    editBtn.addEventListener('click', () => openAtcEditor(idx));

    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'sh-btn';
    delBtn.textContent = 'Delete';
    delBtn.addEventListener('click', () => {
      save('air_traffic_rules', rules.filter((_, i) => i !== idx));
    });

    const sw = document.createElement('button');
    sw.type = 'button';
    sw.className = 'switch';
    sw.setAttribute('role', 'switch');
    sw.setAttribute('aria-checked', String(rule.enabled !== false));
    sw.setAttribute('aria-label', 'Enable routing rule ' + displayPat);
    const thumb = document.createElement('span');
    thumb.className = 'switch-thumb';
    sw.appendChild(thumb);
    sw.addEventListener('click', () => {
      const next = rules.map((r, i) => (i === idx ? { ...r, enabled: r.enabled === false } : r));
      save('air_traffic_rules', next);
    });
    acts.append(editBtn, delBtn, sw);
    row.append(lead, acts);
    return row;
  }));
  updateAtcTestResult();
}

function openAtcEditor(index = -1) {
  editingAtcIndex = index;
  desiredAtcSpaceId = '';
  $('atc-err').textContent = '';
  const spaces = availableSpacesList();
  const rules = Array.isArray(snap && snap.air_traffic_rules) ? snap.air_traffic_rules : [];
  if (index >= 0 && rules[index] && rules[index].spaceId) {
    desiredAtcSpaceId = rules[index].spaceId;
  }
  if (atcSpaceSel) {
    const spaceOpts = spaces.map((sp) => new Option(sp.name || sp.id, sp.id));
    if (desiredAtcSpaceId && !spaces.some((sp) => sp.id === desiredAtcSpaceId)) {
      spaceOpts.push(new Option(desiredAtcSpaceId, desiredAtcSpaceId));
    }
    atcSpaceSel.replaceChildren(...spaceOpts);
    if (desiredAtcSpaceId) atcSpaceSel.value = desiredAtcSpaceId;
    if (atcSpaceSel._assSync) atcSpaceSel._assSync();
  }
  if (index >= 0 && rules[index]) {
    $('atc-pattern').value = formatAtcPattern(rules[index].pattern || '');
  } else {
    $('atc-pattern').value = '';
  }
  atcEditor.hidden = false;
  $('atc-pattern').focus();
}

if (atcDefaultSel) {
  atcDefaultSel.addEventListener('change', () => {
    save('air_traffic_default_target', atcDefaultSel.value || 'little_ass');
  });
}
if ($('atc-pattern') && window.assMotion && window.assMotion.PatternSuggest) {
  window.assMotion.PatternSuggest($('atc-pattern'), {
    spaceLabel: spaceNameForId,
    fetchSuggestions: (query) => {
      if (!live) {
        const needle = (query || '').toLowerCase();
        return {
          suggestions: SAMPLE_ROUTING_HOSTS.filter((x) => !needle || x.host.includes(needle) || x.title.toLowerCase().includes(needle)),
        };
      }
      return send('ass.routing.suggest', { query, limit: 10 }).catch(() => ({ suggestions: [] }));
    },
  });
}
if ($('atc-add-btn')) $('atc-add-btn').addEventListener('click', () => openAtcEditor(-1));
if ($('atc-cancel-btn')) $('atc-cancel-btn').addEventListener('click', () => { atcEditor.hidden = true; });
if (atcTestInput) atcTestInput.addEventListener('input', updateAtcTestResult);
if ($('atc-save-btn')) {
  $('atc-save-btn').addEventListener('click', () => {
    const pattern = formatAtcPattern($('atc-pattern').value);
    const spaceId = atcSpaceSel ? atcSpaceSel.value : 'personal';
    const err = $('atc-err');
    if (!pattern || pattern.length > 160) {
      err.textContent = 'Enter a site or domain (e.g. github.com or *.github.com).';
      return;
    }
    const rules = Array.isArray(snap && snap.air_traffic_rules) ? [...snap.air_traffic_rules] : [];
    const entry = {
      id: (editingAtcIndex >= 0 && rules[editingAtcIndex] && rules[editingAtcIndex].id)
        ? rules[editingAtcIndex].id
        : ('atc_' + Date.now()),
      pattern,
      spaceId,
      enabled: true,
    };
    if (editingAtcIndex >= 0 && editingAtcIndex < rules.length) {
      entry.enabled = rules[editingAtcIndex].enabled !== false;
      rules[editingAtcIndex] = entry;
    } else {
      rules.push(entry);
    }
    atcEditor.hidden = true;
    save('air_traffic_rules', rules);
  });
}

// ---- Downloads --------------------------------------------------------------
$('choose-download-dir').addEventListener('click', () => {
  if (!live) {
    const next = snap.download_dir === '~/Downloads' ? '~/Desktop' : '~/Downloads';
    snap = { ...snap, download_dir: next };
    render();
    setStatus('preview', 'Preview only · folder set to ' + next);
    return;
  }
  send('ass.chooseDownloadDir').then(
    (res) => {
      const dir = (res && (res.download_dir || res.path)) || (typeof res === 'string' ? res : null);
      if (dir) {
        snap = { ...snap, download_dir: dir };
        render();
        saved('Download folder updated');
      }
    },
    (reason) => failed('Folder not changed', reason),
  );
});

// ---- Storage & Permissions --------------------------------------------------
function loadStorageUsage() {
  if (!live) {
    renderStorage();
    return;
  }
  send('ass.getStorageUsage').then(
    (res) => {
      if (res && typeof res === 'object') {
        storageData = res;
        renderStorage();
      }
    },
    () => renderStorage(),
  );
}

$('storage-refresh').addEventListener('click', () => {
  if (!live) {
    renderStorage();
    setStatus('preview', 'Preview only · refreshed');
    return;
  }
  loadStorageUsage();
});

function loadPermissionExceptions(type) {
  if (!live) {
    if (!exceptionsCache.has(type)) {
      exceptionsCache.set(type, [...(PREVIEW_EXCEPTIONS[type] || [])]);
    }
    renderPermissions();
    return;
  }
  send('ass.getPermissionExceptions', type).then(
    (res) => {
      const rows = Array.isArray(res) ? res : (res && Array.isArray(res.exceptions) ? res.exceptions : []);
      exceptionsCache.set(type, rows);
      renderPermissions();
    },
    () => {
      exceptionsCache.set(type, []);
      renderPermissions();
    },
  );
}

// ---- Passwords Vault & Accessibility ----------------------------------------
let passwordLogins = null;
let passwordsLoading = false;
const revealedPasswordKeys = new Set();
const revealedPasswordValues = new Map();

document.addEventListener('visibilitychange', () => {
  if (document.visibilityState !== 'visible' && revealedPasswordKeys.size) {
    revealedPasswordKeys.clear();
    revealedPasswordValues.clear();
    renderPasswords();
  }
});

function revealSinglePassword(item) {
  const key = loginKey(item);
  if (revealedPasswordValues.has(key)) {
    return Promise.resolve(revealedPasswordValues.get(key));
  }
  if (!live) {
    const val = item.password || '';
    revealedPasswordValues.set(key, val);
    return Promise.resolve(val);
  }
  return send('ass.passwords.reveal', {
    signon_realm: item.signon_realm || item.origin || '',
    username: item.username || '',
    blocked_by_user: Boolean(item.blocked_by_user),
  }).then((res) => {
    const val = res && typeof res.password === 'string' ? res.password : '';
    revealedPasswordValues.set(key, val);
    return val;
  });
}

function loginKey(item) {
  return item.id || `${item.signon_realm || item.origin || ''}\0${item.username || ''}`;
}

function formatLoginHost(item) {
  const raw = item.origin || item.signon_realm || '';
  try {
    return new URL(raw).hostname.replace(/^www\./, '') || raw;
  } catch {
    return raw.replace(/^https?:\/\//, '').replace(/\/.*$/, '') || 'Saved site';
  }
}

function makeEyeSvg(revealed) {
  return window.assIcons.create(revealed ? 'eye-off' : 'eye', { size: 13, trigger: 'parent' });
}

function flashCopyButton(btn, label) {
  const prev = btn.dataset.origLabel || btn.textContent;
  btn.dataset.origLabel = prev;
  btn.textContent = 'Copied';
  clearTimeout(Number(btn.dataset.copyTimer || 0));
  btn.dataset.copyTimer = String(setTimeout(() => {
    btn.textContent = prev;
  }, 1100));
  saved(label);
}

function removePasswordEntry(item) {
  const payload = {
    signon_realm: item.signon_realm || item.origin || '',
    username: item.username || '',
    blocked_by_user: Boolean(item.blocked_by_user),
  };
  if (!live) {
    passwordLogins = (passwordLogins || []).filter((x) => loginKey(x) !== loginKey(item));
    renderPasswords();
    setStatus('preview', 'Preview only · removed login');
    return;
  }
  setStatus('saving', 'Removing…');
  send('ass.passwords.remove', payload).then(
    (res) => {
      passwordLogins = Array.isArray(res && res.logins) ? res.logins : [];
      renderPasswords();
      saved('Password removed');
    },
    (reason) => failed('Could not remove password', reason),
  );
}

function renderPasswords() {
  const listEl = $('pw-list');
  const countEl = $('pw-count');
  const neverWrap = $('pw-never-wrap');
  const neverList = $('pw-never-list');
  const neverCount = $('pw-never-count');
  if (!listEl) return;

  const all = Array.isArray(passwordLogins) ? passwordLogins : [];
  const savedLogins = all.filter((x) => x.blocked_by_user !== true);
  const blockedLogins = all.filter((x) => x.blocked_by_user === true);

  countEl.textContent = `${savedLogins.length} saved`;

  const q = ($('pw-search').value || '').trim().toLowerCase();
  const filtered = q
    ? savedLogins.filter((item) => {
      const hay = `${formatLoginHost(item)} ${item.origin || ''} ${item.signon_realm || ''} ${item.username || ''}`.toLowerCase();
      return hay.includes(q);
    })
    : savedLogins;

  if (passwordsLoading && passwordLogins === null) {
    const loading = document.createElement('div');
    loading.className = 'pw-empty';
    const msg = document.createElement('span');
    msg.className = 'sh-dim';
    msg.textContent = 'Loading saved passwords…';
    loading.appendChild(msg);
    listEl.replaceChildren(loading);
  } else if (!filtered.length) {
    const empty = document.createElement('div');
    empty.className = 'pw-empty';
    empty.appendChild(makeSvgIcon({ icon: 'key', size: 18 }));
    const title = document.createElement('span');
    title.className = 'sh-lab';
    title.textContent = savedLogins.length ? 'No matching logins' : 'No saved passwords yet';
    const sub = document.createElement('span');
    sub.className = 'sh-dim';
    sub.textContent = savedLogins.length
      ? `Nothing matched “${$('pw-search').value.trim()}”.`
      : 'Passwords you save in Ass appear here, or add one above.';
    empty.append(title, sub);
    listEl.replaceChildren(empty);
  } else {
    listEl.replaceChildren(...filtered.map((item) => {
      const key = loginKey(item);
      const host = formatLoginHost(item);
      const revealed = revealedPasswordKeys.has(key);

      const row = document.createElement('div');
      row.className = 'pw-row';
      row.setAttribute('role', 'listitem');

      const lead = document.createElement('div');
      lead.className = 'pw-lead';

      const mono = document.createElement('span');
      mono.className = 'pw-monogram';
      mono.setAttribute('aria-hidden', 'true');
      const letterMatch = host.match(/[a-z0-9]/i);
      mono.textContent = letterMatch ? letterMatch[0].toUpperCase() : '•';

      const info = document.createElement('div');
      info.className = 'pw-info';
      const hostEl = document.createElement('span');
      hostEl.className = 'pw-host';
      hostEl.textContent = host;
      const userEl = document.createElement('span');
      userEl.className = 'pw-user';
      userEl.textContent = item.username || '(no username)';
      info.append(hostEl, userEl);
      lead.append(mono, info);

      const right = document.createElement('div');
      right.className = 'pw-right';

      const secretWrap = document.createElement('div');
      secretWrap.className = 'pw-secret-wrap';
      const secret = document.createElement('span');
      secret.className = 'pw-secret';
      secret.dataset.masked = String(!revealed);
      const revealedVal = revealedPasswordValues.has(key)
        ? revealedPasswordValues.get(key)
        : (item.password || '');
      secret.textContent = revealed ? revealedVal : '••••••••';

      const eyeBtn = document.createElement('button');
      eyeBtn.type = 'button';
      eyeBtn.className = 'pw-reveal-btn';
      eyeBtn.setAttribute('aria-pressed', String(revealed));
      eyeBtn.setAttribute('aria-label', (revealed ? 'Hide' : 'Show') + ' password for ' + host);
      eyeBtn.appendChild(makeEyeSvg(revealed));
      eyeBtn.addEventListener('click', () => {
        if (revealedPasswordKeys.has(key)) {
          revealedPasswordKeys.delete(key);
          revealedPasswordValues.delete(key);
          renderPasswords();
          return;
        }
        eyeBtn.disabled = true;
        revealSinglePassword(item).then(
          () => {
            revealedPasswordKeys.add(key);
            renderPasswords();
          },
          (reason) => failed('Authentication required', reason),
        ).finally(() => {
          eyeBtn.disabled = false;
        });
      });
      secretWrap.append(secret, eyeBtn);

      const copyUserBtn = document.createElement('button');
      copyUserBtn.type = 'button';
      copyUserBtn.className = 'sh-btn pq-clear-btn';
      copyUserBtn.textContent = 'Copy user';
      copyUserBtn.disabled = !item.username;
      copyUserBtn.addEventListener('click', () => {
        if (!item.username) return;
        navigator.clipboard.writeText(item.username).then(
          () => flashCopyButton(copyUserBtn, 'Username copied'),
          () => failed('Clipboard unavailable', 'Could not copy username'),
        );
      });

      const copyPassBtn = document.createElement('button');
      copyPassBtn.type = 'button';
      copyPassBtn.className = 'sh-btn pq-clear-btn';
      copyPassBtn.textContent = 'Copy pass';
      copyPassBtn.disabled = item.has_password === false && !item.password;
      copyPassBtn.addEventListener('click', () => {
        copyPassBtn.disabled = true;
        revealSinglePassword(item).then(
          (val) => {
            if (!val) return;
            return navigator.clipboard.writeText(val).then(
              () => flashCopyButton(copyPassBtn, 'Password copied'),
              () => failed('Clipboard unavailable', 'Could not copy password'),
            );
          },
          (reason) => failed('Authentication required', reason),
        ).finally(() => {
          copyPassBtn.disabled = item.has_password === false && !item.password;
        });
      });

      const delBtn = document.createElement('button');
      delBtn.type = 'button';
      delBtn.className = 'sh-btn pq-clear-btn';
      delBtn.textContent = 'Delete';
      delBtn.setAttribute('aria-label', 'Delete login for ' + host);
      delBtn.addEventListener('click', () => removePasswordEntry(item));

      right.append(secretWrap, copyUserBtn, copyPassBtn, delBtn);
      row.append(lead, right);
      return row;
    }));
  }

  neverWrap.hidden = blockedLogins.length === 0;
  neverCount.textContent = String(blockedLogins.length);
  neverList.replaceChildren(...blockedLogins.map((item) => {
    const row = document.createElement('div');
    row.className = 'pw-never-row';
    row.setAttribute('role', 'listitem');
    const host = document.createElement('span');
    host.className = 'pw-host';
    host.textContent = formatLoginHost(item);
    const rm = document.createElement('button');
    rm.type = 'button';
    rm.className = 'sh-btn pq-clear-btn';
    rm.textContent = 'Remove';
    rm.setAttribute('aria-label', 'Remove never-saved site ' + host.textContent);
    rm.addEventListener('click', () => removePasswordEntry(item));
    row.append(host, rm);
    return row;
  }));
}

function loadPasswords() {
  if (!live) {
    if (passwordLogins === null) passwordLogins = [...PREVIEW_LOGINS];
    renderPasswords();
    return;
  }
  passwordsLoading = true;
  renderPasswords();
  send('ass.passwords.list').then(
    (res) => {
      passwordsLoading = false;
      passwordLogins = Array.isArray(res && res.logins) ? res.logins : [];
      renderPasswords();
    },
    (reason) => {
      passwordsLoading = false;
      if (passwordLogins === null) passwordLogins = [];
      renderPasswords();
      failed('Could not load passwords', reason);
    },
  );
}

function setAddPasswordOpen(open) {
  const card = $('pw-add-card');
  const toggle = $('pw-add-toggle');
  if (!card || !toggle) return;
  card.hidden = !open;
  toggle.setAttribute('aria-expanded', String(open));
  $('pw-add-err').textContent = '';
  if (open) {
    $('pw-add-origin').focus();
  } else {
    $('pw-add-origin').value = '';
    $('pw-add-user').value = '';
    $('pw-add-pass').value = '';
    $('pw-add-pass').type = 'password';
    $('pw-add-eye').setAttribute('aria-pressed', 'false');
    $('pw-add-eye').setAttribute('aria-label', 'Show password');
    $('pw-add-eye').querySelector('.pw-eye-open').hidden = false;
    $('pw-add-eye').querySelector('.pw-eye-closed').hidden = true;
  }
}

$('pw-search').addEventListener('input', renderPasswords);
$('pw-add-toggle').addEventListener('click', () => {
  setAddPasswordOpen($('pw-add-card').hidden);
});
$('pw-add-cancel').addEventListener('click', () => {
  setAddPasswordOpen(false);
  $('pw-add-toggle').focus();
});
$('pw-add-card').addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    e.preventDefault();
    e.stopPropagation();
    setAddPasswordOpen(false);
    $('pw-add-toggle').focus();
  }
});
$('pw-add-eye').addEventListener('click', () => {
  const inp = $('pw-add-pass');
  const btn = $('pw-add-eye');
  const show = inp.type === 'password';
  inp.type = show ? 'text' : 'password';
  btn.setAttribute('aria-pressed', String(show));
  btn.setAttribute('aria-label', show ? 'Hide password' : 'Show password');
  btn.querySelector('.pw-eye-open').hidden = show;
  btn.querySelector('.pw-eye-closed').hidden = !show;
});
$('pw-add-save').addEventListener('click', () => {
  const err = $('pw-add-err');
  let rawOrigin = $('pw-add-origin').value.trim();
  const username = $('pw-add-user').value.trim();
  const password = $('pw-add-pass').value;
  if (!rawOrigin) { err.textContent = 'Enter a website URL.'; $('pw-add-origin').focus(); return; }
  if (!/^[a-z][a-z0-9+.-]*:\/\//i.test(rawOrigin)) rawOrigin = 'https://' + rawOrigin;
  let parsed;
  try { parsed = new URL(rawOrigin); } catch { parsed = null; }
  if (!parsed || (parsed.protocol !== 'https:' && parsed.protocol !== 'http:') || !parsed.hostname) {
    err.textContent = 'Enter a valid https:// website address.';
    $('pw-add-origin').focus();
    return;
  }
  if (!password) { err.textContent = 'Enter a password.'; $('pw-add-pass').focus(); return; }

  const origin = parsed.origin;
  if (!live) {
    const next = [
      {
        id: 'preview-' + Date.now(),
        origin,
        signon_realm: origin + '/',
        username,
        password,
        blocked_by_user: false,
        date_created_ms: Date.now(),
      },
      ...(passwordLogins || []),
    ];
    passwordLogins = next;
    setAddPasswordOpen(false);
    renderPasswords();
    setStatus('preview', 'Preview only · added login');
    return;
  }
  const saveBtn = $('pw-add-save');
  saveBtn.disabled = true;
  setStatus('saving', 'Saving…');
  send('ass.passwords.add', { origin, username, password }).then(
    (res) => {
      passwordLogins = Array.isArray(res && res.logins) ? res.logins : [];
      setAddPasswordOpen(false);
      renderPasswords();
      saved('Password saved');
    },
    (reason) => {
      err.textContent = String(reason);
      failed('Could not save password', reason);
    },
  ).finally(() => {
    saveBtn.disabled = false;
  });
});
$('pw-never-toggle').addEventListener('click', () => {
  const btn = $('pw-never-toggle');
  const open = btn.getAttribute('aria-expanded') !== 'true';
  btn.setAttribute('aria-expanded', String(open));
  $('pw-never-list').hidden = !open;
});

for (const b of $$('#zoom-presets [data-zoom]')) {
  b.addEventListener('click', () => save('default_zoom', Number(b.dataset.zoom)));
}

// ---- Custom Monochrome Add-Language Popover ---------------------------------
const langTrigger = $('lang-add-trigger');
const langPop = $('lang-popover');
const langFilter = $('lang-filter');
const langPopList = $('lang-pop-list');
let langFiltered = [];
let langActiveIndex = 0;

function renderLangOptions() {
  if (!langPopList) return;
  const added = new Set(Array.isArray(snap && snap.accept_languages) ? snap.accept_languages : ['en-US']);
  const q = (langFilter.value || '').trim().toLowerCase();
  const available = COMMON_LANGUAGES.filter((l) => !added.has(l.code));
  langFiltered = q
    ? available.filter((l) => l.name.toLowerCase().includes(q) || l.code.toLowerCase().includes(q))
    : available;

  if (!langFiltered.length) {
    langActiveIndex = -1;
    const empty = document.createElement('div');
    empty.className = 'lang-pop-empty';
    empty.textContent = available.length ? 'No matching languages.' : 'All common languages added.';
    langPopList.replaceChildren(empty);
    return;
  }

  if (langActiveIndex < 0 || langActiveIndex >= langFiltered.length) langActiveIndex = 0;
  langPopList.replaceChildren(...langFiltered.map((lang, idx) => {
    const opt = document.createElement('button');
    opt.type = 'button';
    opt.className = 'lang-opt' + (idx === langActiveIndex ? ' is-active' : '');
    opt.setAttribute('role', 'option');
    opt.setAttribute('aria-selected', String(idx === langActiveIndex));
    opt.dataset.code = lang.code;

    const name = document.createElement('span');
    name.className = 'lang-opt-name';
    name.textContent = lang.name;
    const code = document.createElement('code');
    code.className = 'lang-opt-code';
    code.textContent = lang.code;
    opt.append(name, code);

    opt.addEventListener('mouseenter', () => {
      langActiveIndex = idx;
      for (const [j, el] of [...langPopList.children].entries()) {
        el.classList.toggle('is-active', j === idx);
        el.setAttribute('aria-selected', String(j === idx));
      }
    });
    opt.addEventListener('click', () => chooseLanguage(lang.code));
    return opt;
  }));
}

function chooseLanguage(code) {
  if (!code || !snap) return;
  const cur = Array.isArray(snap.accept_languages) ? snap.accept_languages : ['en-US'];
  if (!cur.includes(code)) {
    save('accept_languages', [...cur, code]);
  }
  closeLangPop({ restoreFocus: true });
}

function positionLangPop() {
  if (!langTrigger || !langPop) return;
  const r = langTrigger.getBoundingClientRect();
  const popW = Math.min(276, window.innerWidth - 24);
  const left = Math.max(12, Math.min(r.left, window.innerWidth - popW - 12));
  const spaceBelow = window.innerHeight - r.bottom - 12;
  const spaceAbove = r.top - 12;
  const flip = spaceBelow < 220 && spaceAbove > spaceBelow;
  langPop.dataset.flip = String(flip);
  langPop.style.left = `${Math.round(left)}px`;
  if (flip) {
    langPop.style.top = 'auto';
    langPop.style.bottom = `${Math.round(window.innerHeight - r.top + 6)}px`;
  } else {
    langPop.style.bottom = 'auto';
    langPop.style.top = `${Math.round(r.bottom + 6)}px`;
  }
}

function openLangPop() {
  if (!langPop || !langTrigger) return;
  if (typeof closeInfoPop === 'function') closeInfoPop();
  langFilter.value = '';
  langActiveIndex = 0;
  renderLangOptions();
  positionLangPop();
  langPop.inert = false;
  langPop.setAttribute('aria-hidden', 'false');
  langPop.dataset.open = 'true';
  langTrigger.setAttribute('aria-expanded', 'true');
  requestAnimationFrame(() => langFilter.focus({ preventScroll: true }));
}

function closeLangPop({ restoreFocus = false } = {}) {
  if (!langPop || !langTrigger) return;
  if (langPop.dataset.open !== 'true') return;
  langPop.dataset.open = 'false';
  langPop.setAttribute('aria-hidden', 'true');
  langPop.inert = true;
  langTrigger.setAttribute('aria-expanded', 'false');
  if (restoreFocus) langTrigger.focus({ preventScroll: true });
}

if (langTrigger && langPop) {
  langTrigger.addEventListener('click', (e) => {
    e.stopPropagation();
    if (langPop.dataset.open === 'true') closeLangPop();
    else openLangPop();
  });
  langFilter.addEventListener('input', () => {
    langActiveIndex = 0;
    renderLangOptions();
  });
  langPop.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      e.preventDefault();
      e.stopPropagation();
      closeLangPop({ restoreFocus: true });
      return;
    }
    if (!langFiltered.length) return;
    if (e.key === 'ArrowDown') {
      e.preventDefault();
      langActiveIndex = (langActiveIndex + 1) % langFiltered.length;
      renderLangOptions();
      const active = langPopList.children[langActiveIndex];
      if (active) active.scrollIntoView({ block: 'nearest' });
    } else if (e.key === 'ArrowUp') {
      e.preventDefault();
      langActiveIndex = (langActiveIndex - 1 + langFiltered.length) % langFiltered.length;
      renderLangOptions();
      const active = langPopList.children[langActiveIndex];
      if (active) active.scrollIntoView({ block: 'nearest' });
    } else if (e.key === 'Enter') {
      e.preventDefault();
      const chosenLang = langFiltered[langActiveIndex];
      if (chosenLang) chooseLanguage(chosenLang.code);
    }
  });
  document.addEventListener('click', (e) => {
    if (langPop.dataset.open !== 'true') return;
    if (langPop.contains(e.target) || langTrigger.contains(e.target)) return;
    closeLangPop();
  });
  window.addEventListener('resize', () => {
    if (langPop.dataset.open === 'true') positionLangPop();
  });
}

// ---- Shortcuts Rebinding ----------------------------------------------------
$('shortcuts-reset').addEventListener('click', () => {
  recordingShortcutId = null;
  save('custom_shortcuts', {});
});

function formatShortcutCombo(e) {
  const mods = [];
  if (e.ctrlKey) mods.push('⌃');
  if (e.altKey) mods.push('⌥');
  if (e.shiftKey) mods.push('⇧');
  if (e.metaKey) mods.push('⌘');
  const ignore = new Set(['Meta', 'Control', 'Alt', 'Shift', 'CapsLock']);
  if (ignore.has(e.key)) return null;
  if (!e.metaKey && !e.ctrlKey && !e.altKey && !/^F\d+$/.test(e.key)) return null;
  const key = e.key.length === 1 ? e.key.toUpperCase() : e.key;
  return mods.join('') + key;
}

// ---- Sticky Find in Settings ------------------------------------------------
const searchInput = $('settings-search');
const searchResults = $('search-results');
const searchResultsHead = $('search-results-head');
const searchList = $('search-results-list');
const searchEmpty = $('search-empty');
const searchCount = $('search-count');
const searchHint = $('search-hint');
const searchClear = $('search-clear');

function makeHighlightedSpan(text, query) {
  const span = document.createElement('span');
  if (!query) {
    span.textContent = text;
    return span;
  }
  const lower = text.toLowerCase();
  const idx = lower.indexOf(query);
  if (idx < 0) {
    span.textContent = text;
    return span;
  }
  if (idx > 0) span.appendChild(document.createTextNode(text.slice(0, idx)));
  const mark = document.createElement('mark');
  mark.className = 'srch-mark';
  mark.textContent = text.slice(idx, idx + query.length);
  span.appendChild(mark);
  if (idx + query.length < text.length) {
    span.appendChild(document.createTextNode(text.slice(idx + query.length)));
  }
  return span;
}

function describeNodeValue(node) {
  const sw = node.querySelector('.switch[data-key]');
  if (sw) return sw.getAttribute('aria-checked') === 'true' ? 'On' : 'Off';
  const seg = node.querySelector('.sh-seg[data-key]');
  if (seg) {
    const active = seg.querySelector('button[aria-pressed="true"]');
    if (active) return active.textContent.trim();
  }
  const out = node.querySelector('output.range-out');
  if (out) return out.textContent.trim();
  const card = node.querySelector('.layout-card[aria-checked="true"] .layout-name');
  if (card) return card.textContent.trim();
  return '';
}

function extractNodeLabel(node) {
  const lab = node.querySelector('.sh-lab, .hero-title, h3');
  if (lab) return lab.textContent.trim();
  const firstSpan = node.querySelector('span');
  return firstSpan ? firstSpan.textContent.trim() : 'Setting';
}

function extractNodeSub(node) {
  const dim = node.querySelector('.sh-dim');
  return dim ? dim.textContent.trim() : '';
}

function updateSearch() {
  const raw = searchInput.value;
  const q = raw.trim().toLowerCase();
  const hasQ = q.length > 0;

  searchClear.hidden = !hasQ;
  searchHint.hidden = hasQ;

  if (!hasQ) {
    searchResults.hidden = true;
    searchResultsHead.hidden = true;
    searchCount.hidden = true;
    for (const [key, pane] of panes) pane.hidden = key !== activePaneId;
    return;
  }

  for (const [, pane] of panes) pane.hidden = true;
  searchResults.hidden = false;

  const groups = [];
  let total = 0;
  for (const [paneId, pane] of panes) {
    const candidates = $$('[data-search]', pane);
    const hits = [];
    for (const node of candidates) {
      const hay = (node.dataset.search + ' ' + node.textContent).toLowerCase();
      if (hay.includes(q)) hits.push(node);
    }
    if (hits.length) {
      groups.push({ paneId, title: pane.dataset.title, hits });
      total += hits.length;
    }
  }

  searchResultsHead.hidden = total === 0;
  searchCount.hidden = total === 0;
  searchCount.textContent = total === 1 ? '1 match' : `${total} matches`;
  if (!total) {
    searchList.replaceChildren();
    searchEmpty.hidden = false;
    return;
  }
  searchEmpty.hidden = true;

  searchList.replaceChildren(...groups.map((grp) => {
    const wrap = document.createElement('div');
    wrap.className = 'srch-group';

    const head = document.createElement('div');
    head.className = 'srch-group-head';
    const gTitle = document.createElement('span');
    gTitle.textContent = grp.title;
    const gCount = document.createElement('span');
    gCount.className = 'num';
    gCount.textContent = String(grp.hits.length);
    head.append(gTitle, gCount);

    const card = document.createElement('div');
    card.className = 'srch-card';
    for (const node of grp.hits) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'srch-item';

      const main = document.createElement('div');
      main.className = 'srch-item-main';
      const t = document.createElement('div');
      t.className = 'srch-item-title';
      t.appendChild(makeHighlightedSpan(extractNodeLabel(node), q));
      main.appendChild(t);
      const subText = extractNodeSub(node);
      if (subText) {
        const s = document.createElement('div');
        s.className = 'srch-item-sub';
        s.appendChild(makeHighlightedSpan(subText, q));
        main.appendChild(s);
      }

      const right = document.createElement('div');
      right.className = 'srch-item-right';
      const val = describeNodeValue(node);
      if (val) {
        const pill = document.createElement('span');
        pill.className = 'srch-val num';
        pill.textContent = val;
        right.appendChild(pill);
      }
      const go = document.createElement('span');
      go.className = 'sh-dim';
      go.textContent = '→';
      right.appendChild(go);

      btn.append(main, right);
      btn.addEventListener('click', () => {
        searchInput.value = '';
        updateSearch();
        select(grp.paneId, { clearSearch: false });
        requestAnimationFrame(() => {
          node.scrollIntoView({ block: 'center', behavior: 'instant' });
          node.classList.add('is-found');
          setTimeout(() => node.classList.remove('is-found'), 900);
        });
      });
      card.appendChild(btn);
    }

    wrap.append(head, card);
    return wrap;
  }));
}

searchInput.addEventListener('input', updateSearch);
searchClear.addEventListener('click', () => {
  searchInput.value = '';
  updateSearch();
  searchInput.focus();
});
$('search-empty-clear').addEventListener('click', () => {
  searchInput.value = '';
  updateSearch();
  searchInput.focus();
});

// ---- Global Keyboard Shortcuts (Shortcut recording, ⌘F / `/`, Esc) ----------
addEventListener('keydown', (e) => {
  if (recordingShortcutId) {
    e.preventDefault();
    e.stopPropagation();
    if (e.key === 'Escape') {
      recordingShortcutId = null;
      renderShortcuts();
      return;
    }
    const combo = formatShortcutCombo(e);
    if (!combo) return;
    const id = recordingShortcutId;
    recordingShortcutId = null;
    const next = { ...(snap && snap.custom_shortcuts ? snap.custom_shortcuts : {}), [id]: combo };
    save('custom_shortcuts', next);
    return;
  }

  const inInput = e.target instanceof Element && e.target.closest('input, textarea, select');
  if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'f') {
    e.preventDefault();
    searchInput.focus();
    searchInput.select();
    return;
  }
  if (e.key === '/' && !e.metaKey && !e.ctrlKey && !e.altKey && !inInput) {
    e.preventDefault();
    searchInput.focus();
    searchInput.select();
    return;
  }
  if (e.key === 'Escape' && !e.defaultPrevented) {
    if (langPop && langPop.dataset.open === 'true') {
      e.preventDefault();
      closeLangPop({ restoreFocus: true });
      return;
    }
    if (searchInput.value.trim()) {
      e.preventDefault();
      searchInput.value = '';
      updateSearch();
      return;
    }
    if (e.target === searchInput) {
      e.preventDefault();
      searchInput.blur();
      return;
    }
    if (inInput) return;
    e.preventDefault();
    closeSelf();
  }
});

// ---- Sync Server & Device Pairing -------------------------------------------
function syncUrlProblem(v) {
  if (!v) return null;
  let u;
  try { u = new URL(v); } catch { return 'Enter a full address, like https://sync.example.com'; }
  if (u.protocol === 'https:' && u.hostname) return null;
  if (u.protocol === 'http:' && (u.hostname === '127.0.0.1' || u.hostname === 'localhost')) return null;
  return 'Use https://, or http:// on 127.0.0.1 or localhost';
}

const syncUrl = $('sync-url');
syncUrl.addEventListener('change', () => {
  const v = syncUrl.value.trim();
  const problem = syncUrlProblem(v);
  if (problem) {
    syncUrl.setAttribute('aria-invalid', 'true');
    failed('Not saved', problem);
    return;
  }
  syncUrl.removeAttribute('aria-invalid');
  if (!snap) return;
  const before = snap.sync_server_url;
  if (!live) {
    snap = { ...snap, sync_server_url: v };
    setStatus('preview', 'Preview only · not saved');
    return;
  }
  setStatus('saving', 'Saving…');
  send('ass.setSettings', { sync_server_url: v }).then(
    (next) => { snap = next; syncUrl.value = next.sync_server_url; render(); saved(); },
    (reason) => { snap = { ...snap, sync_server_url: before }; syncUrl.setAttribute('aria-invalid', 'true'); failed('Not saved', reason); },
  );
});

const deviceName = $('device-name');
deviceName.addEventListener('change', () => {
  const v = deviceName.value.trim();
  if (!v || v.length > 64) {
    deviceName.setAttribute('aria-invalid', 'true');
    failed('Not saved', 'a device name has 1 to 64 characters');
    return;
  }
  deviceName.removeAttribute('aria-invalid');
  save('sync_device_name', v).then(() => { if (snap) deviceName.value = snap.sync_device_name; });
});
for (const input of [syncUrl, deviceName]) {
  input.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') input.blur();
    else if (e.key === 'Escape' && snap) {
      e.preventDefault();
      input.value = String(snap[input.dataset.key] ?? '');
      input.removeAttribute('aria-invalid');
      input.blur();
    }
  });
}

// ---- Strict PQ allowlist & Secure DNS ---------------------------------------
$('pq-allow-clear').addEventListener('click', () => {
  if (!snap) return;
  if (!live) {
    snap = { ...snap, strict_pq_allowlist: [] };
    render();
    setStatus('preview', 'Preview only · not saved');
    return;
  }
  setStatus('saving', 'Saving…');
  send('ass.setSettings', { strict_pq_allowlist_clear: true }).then(
    (next) => { snap = next; render(); saved(); },
    (reason) => failed('Not saved', reason),
  );
});

const dohTemplates = $('doh-templates');
function saveDohTemplates(v) {
  const trimmed = v.trim();
  if (!trimmed && snap && snap.secure_dns_mode === 'secure') {
    dohTemplates.setAttribute('aria-invalid', 'true');
    failed('Not saved', 'Enter a DoH URL or switch Secure DNS to Automatic');
    return;
  }
  if (trimmed) {
    let u;
    try { u = new URL(trimmed.split(/\s+/)[0]); } catch {
      dohTemplates.setAttribute('aria-invalid', 'true');
      failed('Not saved', 'Enter a full https:// DoH template URL');
      return;
    }
    if (u.protocol !== 'https:' || !u.hostname) {
      dohTemplates.setAttribute('aria-invalid', 'true');
      failed('Not saved', 'DoH provider URL must start with https://');
      return;
    }
  }
  dohTemplates.removeAttribute('aria-invalid');
  if (!snap) return;
  if (!live) {
    snap = { ...snap, secure_dns_templates: trimmed };
    render();
    setStatus('preview', 'Preview only · not saved');
    return;
  }
  setStatus('saving', 'Saving…');
  send('ass.setSettings', { secure_dns_templates: trimmed }).then(
    (next) => { snap = next; dohTemplates.value = next.secure_dns_templates; render(); saved(); },
    (reason) => { dohTemplates.setAttribute('aria-invalid', 'true'); failed('Not saved', reason); },
  );
}
dohTemplates.addEventListener('change', () => saveDohTemplates(dohTemplates.value));
dohTemplates.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') dohTemplates.blur();
  else if (e.key === 'Escape' && snap) {
    e.preventDefault();
    dohTemplates.value = String(snap.secure_dns_templates ?? '');
    dohTemplates.removeAttribute('aria-invalid');
    dohTemplates.blur();
  }
});
for (const btn of $$('#doh-presets [data-doh]')) {
  btn.addEventListener('click', () => {
    const url = btn.dataset.doh;
    dohTemplates.value = url;
    if (!snap) return;
    if (!live) {
      snap = { ...snap, secure_dns_mode: 'secure', secure_dns_templates: url };
      render();
      setStatus('preview', 'Preview only · not saved');
      return;
    }
    setStatus('saving', 'Saving…');
    send('ass.setSettings', { secure_dns_mode: 'secure', secure_dns_templates: url }).then(
      (next) => { snap = next; render(); saved(); },
      (reason) => failed('Not saved', reason),
    );
  });
}

// ---- Vault v2 Sync & Device Pairing -----------------------------------------
const syncNowBtn = $('sync-now-btn');
const syncStatusEl = $('sync-status');
const pairOutBox = $('pair-output');
const pairOutTitle = $('pair-output-title');
const pairSasEl = $('pair-sas');
const pairOutVal = $('pair-output-val');
const pairOutNote = $('pair-output-note');
const pairResEl = $('pair-result');

syncNowBtn.addEventListener('click', () => {
  if (!live) {
    syncStatusEl.textContent = 'Preview · Rev 1 · TLS 1.3 · X25519MLKEM768';
    return;
  }
  const passphrase = $('sync-passphrase').value;
  const bearer_token = $('sync-token').value.trim();
  syncNowBtn.disabled = true;
  syncStatusEl.textContent = 'Syncing over PQ TLS…';
  send('ass.sync.now', { passphrase, bearer_token }).then(
    (res) => {
      syncNowBtn.disabled = false;
      $('sync-passphrase').value = '';
      snap = {
        ...snap,
        sync_last_revision: res.revision || 0,
        sync_last_tls: res.tls || '',
        sync_paired: true,
      };
      render();
      saved(`Synced rev ${res.revision}`);
    },
    (reason) => {
      syncNowBtn.disabled = false;
      syncStatusEl.textContent = String(reason);
      failed('Sync failed', reason);
    },
  );
});

$('pair-local-btn').addEventListener('click', () => {
  if (!live) {
    pairOutBox.hidden = false;
    pairOutTitle.textContent = 'Local 256-bit pairing URI';
    pairSasEl.textContent = 'SAS 482910';
    pairOutVal.value = 'ass-pair://v1?s=preview&k=preview&t=preview&c=482910';
    pairOutNote.textContent = 'Matches 6-digit SAS code on the receiving device.';
    return;
  }
  const bearer_token = $('sync-token').value.trim();
  send('ass.sync.createLocalPair', { bearer_token }).then(
    (res) => {
      pairOutBox.hidden = false;
      pairOutTitle.textContent = 'Local 256-bit pairing URI';
      pairSasEl.textContent = res.sas_code ? 'SAS ' + res.sas_code : '';
      pairOutVal.value = res.uri || '';
      pairOutNote.textContent = 'Transfer locally. Confirm the 6-digit SAS code matches on the other device.';
    },
    (reason) => { pairResEl.textContent = String(reason); failed('Pairing failed', reason); },
  );
});

$('pair-pq-start-btn').addEventListener('click', () => {
  if (!live) {
    pairOutBox.hidden = false;
    pairOutTitle.textContent = 'Remote PQ pairing request (ML-KEM-1024 + ML-DSA-87)';
    pairSasEl.textContent = 'SAS 731042';
    pairOutVal.value = 'preview-mlkem1024-mldsa87-request';
    pairOutNote.textContent = 'Send to your existing device with a shared 6+ character PIN.';
    return;
  }
  send('ass.sync.pqPairStart', {}).then(
    (res) => {
      pairOutBox.hidden = false;
      pairOutTitle.textContent = 'Remote PQ request (' + (res.alg || 'ML-KEM-1024 + ML-DSA-87') + ')';
      pairSasEl.textContent = res.sas_code ? 'SAS ' + res.sas_code : '';
      pairOutVal.value = res.request_b64 || '';
      pairOutNote.textContent = 'Send to your existing device and confirm SAS code matches.';
    },
    (reason) => { pairResEl.textContent = String(reason); failed('PQ pairing failed', reason); },
  );
});

$('pair-copy-btn').addEventListener('click', () => {
  if (!pairOutVal.value) return;
  navigator.clipboard.writeText(pairOutVal.value).then(() => saved('Pairing code copied'), () => {});
});

$('pair-import-btn').addEventListener('click', () => {
  const uri = $('pair-import-input').value.trim();
  if (!uri) return;
  if (!live) {
    pairResEl.textContent = 'Preview · paired (SAS verified)';
    return;
  }
  send('ass.sync.importLocalPair', { uri }).then(
    (res) => {
      $('pair-import-input').value = '';
      if (res.settings) snap = res.settings;
      render();
      pairResEl.textContent = `Paired to ${res.server_url} · SAS ${res.sas_code}`;
      saved('Device paired');
    },
    (reason) => { pairResEl.textContent = String(reason); failed('Pairing failed', reason); },
  );
});

// ---- Appearance & Canvases (Mark + Shield Dot-Art) --------------------------
const wireTheme = (t) => ({
  colors: t.colors ? { ink: t.colors.ink, ground: t.colors.ground } : null,
  pattern: t.pattern,
  shape: t.shape,
  density: t.density,
  radius: t.radius,
});
let savedTheme = wireTheme(assTheme.current);
let settingsColorStudio = null;
let pickerSyncing = false;

function syncColorStudio(t) {
  if (!settingsColorStudio || pickerSyncing) return;
  pickerSyncing = true;
  try {
    settingsColorStudio.setValue(
      t.colors ? { mode: 'custom', ink: t.colors.ink, ground: t.colors.ground } : { mode: 'system' },
    );
  } finally {
    pickerSyncing = false;
  }
}

function drawFilledMark(canvas) {
  if (!canvas) return;
  const dpr = Math.min(devicePixelRatio || 1, 3);
  const w = canvas.clientWidth || 26;
  const h = canvas.clientHeight || 22;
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
  const depth = 0.21;
  const ratio = (1 - (1 - depth / 0.4) ** pt) ** (1 / pt);
  const c = ratio / (1 + ratio);
  const a = 1 - c;
  const y0 = lobeH - H / 2;
  const pw = (v, p) => Math.sign(v) * Math.abs(v) ** (2 / p);
  const steps = 48;
  ctx.beginPath();
  let started = false;
  const add = (x, y) => {
    const sx = cx + x * scale;
    const sy = cy - y * scale;
    if (started) ctx.lineTo(sx, sy);
    else { ctx.moveTo(sx, sy); started = true; }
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

// Monochrome dot-art Shield emblem (honeycomb round dots, cushion-lit, pure --ink).
function drawShieldDotArt() {
  const canvas = $('shield-dot-canvas');
  if (!canvas) return;
  const dpr = Math.min(devicePixelRatio || 1, 3);
  const w = canvas.clientWidth || 112;
  const h = canvas.clientHeight || 118;
  canvas.width = Math.round(w * dpr);
  canvas.height = Math.round(h * dpr);
  const ctx = canvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);

  const ink = getComputedStyle(document.documentElement).getPropertyValue('--ink').trim();
  ctx.fillStyle = ink;

  // Normalized shield half-width and vertical SDF in [-1, 1] space
  const insideShield = (nx, ny) => {
    if (ny < -0.92 || ny > 0.96) return 0;
    const topArch = -0.92 + 0.14 * Math.abs(nx) ** 1.6;
    if (ny < topArch) return 0;
    let halfW;
    if (ny < -0.15) {
      halfW = 0.84;
    } else {
      const t = (ny + 0.15) / 1.11;
      halfW = 0.84 * Math.max(0, 1 - t ** 1.65);
    }
    const ax = Math.abs(nx);
    if (ax > halfW) return 0;
    const edgeDist = Math.min(halfW - ax, ny - topArch, (0.96 - ny) * 0.8);
    // Subtle inner shield cutout channel for editorial depth
    const innerHalf = halfW * 0.62;
    const innerTop = topArch + 0.22;
    const inInner = ny > innerTop && ax < innerHalf && ny < 0.56;
    const ringBoost = inInner ? 0.55 : 1.0;
    return Math.min(1, edgeDist / 0.14) * ringBoost;
  };

  const cols = 15;
  const pitch = (w * 0.86) / cols;
  const rowStep = pitch * 0.8660254;
  const rows = Math.ceil((h * 0.9) / rowStep) + 2;
  const ox = w / 2;
  const oy = h / 2;
  const rx = w * 0.43;
  const ry = h * 0.45;
  const maxR = pitch * 0.42;

  for (let row = -Math.floor(rows / 2); row <= Math.floor(rows / 2); row++) {
    const shift = (Math.abs(row) % 2) * 0.5;
    for (let col = -Math.floor(cols / 2) - 1; col <= Math.floor(cols / 2) + 1; col++) {
      const px = ox + (col + shift) * pitch;
      const py = oy + row * rowStep;
      const nx = (px - ox) / rx;
      const ny = (py - oy) / ry;
      const cov = insideShield(nx, ny);
      if (cov <= 0.04) continue;
      const r2 = Math.min(1, nx * nx + ny * ny);
      const nz = Math.sqrt(Math.max(0, 1 - r2 * 0.65));
      const light = 0.52 + 0.48 * nz;
      const rad = maxR * Math.sqrt(cov * light);
      if (rad < 0.45) continue;
      ctx.beginPath();
      ctx.arc(px, py, rad, 0, Math.PI * 2);
      ctx.fill();
    }
  }
}

function renderTheme(opts = {}) {
  const t = assTheme.current;
  if (opts.syncPicker !== false) syncColorStudio(t);
  $('pair-note').textContent = t.colors
    ? t.colors.ink + ' on ' + t.colors.ground + ' · ' +
    (Math.floor(assTheme.ratio(t.colors.ink, t.colors.ground) * 10) / 10).toFixed(1) + ' : 1'
    : 'Black and white, following the system';
  const radius = $('radius');
  if (document.activeElement !== radius) radius.value = String(t.radius);
  $('radius-out').textContent = radius.value + ' px';
  drawFilledMark($('mark'));
  drawFilledMark($('banner-mark'));
  drawShieldDotArt();
}

const major = (navigator.userAgent.match(/Chrome\/(\d+)/) || [])[1];

const adoptTheme = (t) => {
  if (!assTheme.apply(t)) return;
  savedTheme = wireTheme(assTheme.current);
  renderTheme();
};

function commitTheme(next) {
  assTheme.apply({ ...next, muted: undefined });
  renderTheme();
  if (!live) {
    savedTheme = next;
    setStatus('preview', 'Preview only · not saved');
    return;
  }
  setStatus('saving', 'Saving…');
  send('ass.setTheme', next).then(
    (result) => { adoptTheme(result); saved(); },
    (reason) => { assTheme.apply({ ...savedTheme, muted: undefined }); renderTheme(); failed('Theme not saved', reason); },
  );
}

const studioHost = $('settings-color-studio');
if (studioHost && window.assColorPicker) {
  const t0 = assTheme.current;
  settingsColorStudio = window.assColorPicker.mount(studioHost, {
    compact: true,
    allowInherit: false,
    value: t0.colors ? { mode: 'custom', ink: t0.colors.ink, ground: t0.colors.ground } : { mode: 'system' },
    onPreview: (v) => {
      if (pickerSyncing) return;
      const colors = v && v.ink && v.ground ? { ink: v.ink, ground: v.ground } : null;
      assTheme.apply({ ...wireTheme(assTheme.current), colors, muted: undefined });
      renderTheme({ syncPicker: false });
    },
    onChange: (v) => {
      if (pickerSyncing) return;
      const colors = v && v.ink && v.ground ? { ink: v.ink, ground: v.ground } : null;
      commitTheme({ ...wireTheme(assTheme.current), colors });
    },
  });
}
$('radius').addEventListener('input', () => {
  const r = Number($('radius').value);
  assTheme.apply({ ...wireTheme(assTheme.current), radius: r, muted: undefined });
  $('radius-out').textContent = r + ' px';
});
$('radius').addEventListener('change', () => {
  commitTheme({ ...wireTheme(assTheme.current), radius: Number($('radius').value) });
});

// ---- Clear browsing data (4-checkbox + confirm flow) ------------------------
const KINDS = {
  cache: 'cached files',
  cookies: 'cookies and site data',
  history: 'history',
  downloads: 'download history',
};
const chosen = () =>
  Object.fromEntries($$('[data-clear]').map((c) => [c.dataset.clear, c.checked]));

function closeConfirm() {
  $('clear-confirm').hidden = true;
  $('clear-idle').hidden = false;
}

$('clear-ask').addEventListener('click', () => {
  const pick = chosen();
  const names = Object.keys(pick).filter((k) => pick[k]).map((k) => KINDS[k]);
  if (!names.length) {
    $('clear-result').textContent = 'Choose at least one kind of data.';
    return;
  }
  $('clear-result').textContent = '';
  $('clear-question').textContent =
    'Clear ' + names.join(', ') + ' from all time? This cannot be undone.';
  $('clear-idle').hidden = true;
  $('clear-confirm').hidden = false;
  $('clear-cancel').focus();
});
$('clear-cancel').addEventListener('click', () => {
  closeConfirm();
  $('clear-ask').focus();
});
$('clear-confirm').addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    e.preventDefault();
    closeConfirm();
    $('clear-ask').focus();
  }
});
$('clear-go').addEventListener('click', () => {
  const go = $('clear-go');
  if (!live) {
    closeConfirm();
    $('clear-result').textContent = 'Preview only. Nothing was cleared.';
    return;
  }
  go.disabled = true;
  $('clear-cancel').disabled = true;
  go.textContent = 'Clearing…';
  send('ass.clearBrowsingData', chosen()).then(
    () => {
      $('clear-result').textContent = 'Cleared at ' + new Date().toLocaleTimeString() + '.';
      loadStorageUsage();
    },
    (reason) => {
      $('clear-result').textContent = 'Not cleared: ' + String(reason);
    },
  ).finally(() => {
    go.disabled = false;
    $('clear-cancel').disabled = false;
    go.textContent = 'Clear';
    closeConfirm();
    $('clear-ask').focus();
  });
});

// ---- AI Agents (Audit Log + Snippet Copy) -----------------------------------
$('stop-all').addEventListener('click', () => {
  setStatus('saving', 'Stopping agents…');
  send('ass.stopAllAgents').then(
    (next) => { snap = next; render(); saved('All agents stopped'); },
    (reason) => failed('Not stopped', reason),
  );
});

$('copy-mcp-snippet').addEventListener('click', () => {
  const txt = $('mcp-snippet-code').textContent;
  navigator.clipboard.writeText(txt).then(() => saved('MCP snippet copied'), () => {});
});

function loadAgentAudit() {
  if (!live) {
    renderAuditLog();
    return;
  }
  send('ass.getAgentAuditLog').then(
    (entries) => {
      if (snap) {
        snap = { ...snap, audit_log: Array.isArray(entries) ? entries : (entries && entries.entries) || [] };
        renderAuditLog();
      }
    },
    () => renderAuditLog(),
  );
}
$('agent-audit-refresh').addEventListener('click', () => {
  if (!live) {
    renderAuditLog();
    setStatus('preview', 'Preview only · audit refreshed');
    return;
  }
  loadAgentAudit();
});

// ---- Import & Handover (Visual-First 1-Click Onboarding) --------------------
const importGrid = $('import-browser-grid');
const importStage = $('import-stage');
const importScanNote = $('import-scan-note');
const importRescanBtn = $('import-rescan');
const importStageIco = $('import-stage-ico');
const importStageName = $('import-stage-name');
const importStageSummary = $('import-stage-summary');
const importTargetBadge = $('import-target-badge');
const importSafariFda = $('import-safari-fda');
const importSafariPrivacyBtn = $('import-safari-privacy');
const importSafariHtmlBtn = $('import-safari-html');
const importProfilesRow = $('import-profiles-row');
const importProfilesHint = $('import-profiles-hint');
const importProfilesList = $('import-profiles-list');
const importCategoriesWrap = $('import-categories-wrap');
const importCategories = $('import-categories');
const importHonestNote = $('import-honest-note');
const importPasswordsNote = $('import-passwords-note');
const importPasswordsText = $('import-passwords-text');
const importPasswordsCsvBtn = $('import-passwords-csv-btn');
const importCsvBtn = $('import-csv-btn');
const importProgressWrap = $('import-progress-wrap');
const importProgressBar = $('import-progress-bar');
const importProgressFill = $('import-progress-fill');
const importProgressLabel = $('import-progress-label');
const importGoBtn = $('import-go');
const importHint = $('import-hint');
const importResultCard = $('import-result-card');
const importResultBadge = $('import-result-badge');
const importResultTitle = $('import-result-title');
const importResult = $('import-result');
const importResultMetrics = $('import-result-metrics');
const importResultExtensions = $('import-result-extensions');
const importHtmlBtn = $('import-html-btn');

const IMPORT_BROWSER_ICONS = {
  chrome: '../icons/chrome.svg',
  safari: '../icons/safari.svg',
  dia: '../icons/dia.svg',
  arc: '../icons/arc.svg',
  zen: '../icons/zen.svg',
};

const IMPORT_BROWSER_SHAPES = {
  brave: ENGINE_ICON_SHAPES.brave,
  firefox: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M12 1.5C6.2 1.5 1.5 6.2 1.5 12S6.2 22.5 12 22.5 22.5 17.8 22.5 12c0-2.1-.6-4.1-1.7-5.8-.3 1.4-1.3 2.5-2.7 2.8.8-1.3.8-2.9 0-4.3-1.4-1-3-1.5-4.7-1.6.9.7 1.4 1.8 1.3 3-.9-.6-2.1-.7-3.1-.3-1.2.5-2 1.6-2.1 2.9-.1 1.7 1.2 3.2 2.9 3.4 1.1.1 2.1-.4 2.7-1.2.1 1.8-1.2 3.4-3 3.7-2.2.3-4.2-1.2-4.5-3.4-.2-1.4.4-2.8 1.5-3.7-.9-.2-1.8 0-2.6.5C5.2 9.4 4.8 12.1 5.9 14.5c1.3 2.9 4.5 4.5 7.6 3.9 3.4-.6 5.8-3.7 5.5-7.1-.1-.9-.3-1.7-.7-2.4-.5 2-2.2 3.5-4.2 3.7-.3 0-.6 0-.9-.1 2.1.1 4-1.3 4.5-3.3.3-1.3-.1-2.7-1-3.6C15.4 2.4 13.7 1.5 12 1.5z' }],
    ],
  },
  edge: {
    viewBox: '0 0 24 24',
    shapes: [
      ['path', 'ico-fill', { d: 'M21.8 14.3c-.7.4-1.5.6-2.4.7-2.6.2-5-1.5-5.6-4.1-.2-.8-.1-1.6.2-2.3.9.4 2 1.4 2.6 2.6 1.2-2.4.7-5.7-1.7-7.7C13 1.9 10.3 1.5 7.8 2.4 4.1 3.7 1.7 7.2 1.7 11.2c0 5.5 4.5 10 10.1 10 4.5 0 8.4-2.9 9.7-6.9h.3zM7.6 14.7c-.8-1.9.1-4.1 1.9-4.9.5-.2 1-.3 1.5-.3-.7 1.4-.5 3.1.4 4.4.9 1.2 2.4 2 4 2-2.7 1.7-6.3 1-7.8-1.2z' }],
    ],
  },
};

const PREVIEW_SCAN = {
  browsers: [
    {
      browserId: 'chrome',
      displayName: 'Chrome',
      installed: true,
      hasData: true,
      tccBlocked: false,
      bookmarksCount: 184,
      historyCount: 1420,
      extensionsCount: 6,
      passwordsCount: 24,
      spacesCount: 0,
      profiles: [
        { dirName: 'Default', displayName: 'Personal', email: 'you@example.com', isPrimary: true, bookmarksCount: 142, historyCount: 1120, extensionsCount: 4, passwordsCount: 18, spacesCount: 0 },
        { dirName: 'Profile 1', displayName: 'Work', email: 'you@company.com', isPrimary: false, bookmarksCount: 42, historyCount: 300, extensionsCount: 2, passwordsCount: 6, spacesCount: 0 },
      ],
    },
    {
      browserId: 'arc',
      displayName: 'Arc',
      installed: true,
      hasData: true,
      tccBlocked: false,
      bookmarksCount: 68,
      historyCount: 640,
      extensionsCount: 3,
      passwordsCount: 0,
      spacesCount: 3,
      profiles: [
        { dirName: 'Default', displayName: 'Personal', email: '', isPrimary: true, bookmarksCount: 68, historyCount: 640, extensionsCount: 3, passwordsCount: 0, spacesCount: 3 },
      ],
    },
    {
      browserId: 'safari',
      displayName: 'Safari',
      installed: true,
      hasData: true,
      tccBlocked: true,
      bookmarksCount: 0,
      historyCount: 0,
      extensionsCount: 0,
      passwordsCount: 0,
      spacesCount: 0,
      profiles: [],
    },
  ],
  safariTccBlocked: true,
};

let scannedBrowsers = [];
let scanInFlight = false;
let scanLoaded = false;
let selectedBrowserId = null;
let selectedProfileDirs = new Set();
let selectedCategories = { bookmarks: true, history: true, spaces: true, extensions: true };
let userTouchedCategories = new Set();
let importRunning = false;

function formatCount(n) {
  const v = Math.max(0, Number(n) || 0);
  if (v >= 1000) return v.toLocaleString('en-US');
  return String(v);
}

function makeInlineSvg(def, className) {
  const svgNS = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(svgNS, 'svg');
  svg.setAttribute('viewBox', def.viewBox || '0 0 24 24');
  svg.setAttribute('aria-hidden', 'true');
  if (className) svg.setAttribute('class', className);
  for (const [tag, cls, attrs] of def.shapes) {
    const node = document.createElementNS(svgNS, tag);
    if (cls) node.setAttribute('class', cls);
    for (const [k, v] of Object.entries(attrs)) node.setAttribute(k, v);
    svg.appendChild(node);
  }
  return svg;
}

function makeKubaiIcon(name, size = 14, className = '') {
  const ico = document.createElement('kubai-icon');
  ico.setAttribute('name', name);
  ico.setAttribute('size', String(size));
  if (className) ico.className = className;
  return ico;
}

function makeCheckSvg() {
  const svgNS = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(svgNS, 'svg');
  svg.setAttribute('viewBox', '0 0 16 16');
  svg.setAttribute('aria-hidden', 'true');
  const poly = document.createElementNS(svgNS, 'polyline');
  poly.setAttribute('points', '3.2 8.4 6.5 11.7 13 4.5');
  svg.appendChild(poly);
  return svg;
}

function makeBrowserGraphic(browserId) {
  if (IMPORT_BROWSER_ICONS[browserId]) {
    const img = document.createElement('img');
    img.src = IMPORT_BROWSER_ICONS[browserId];
    img.alt = '';
    img.width = 22;
    img.height = 22;
    return img;
  }
  const def = IMPORT_BROWSER_SHAPES[browserId] || IMPORT_BROWSER_SHAPES.edge;
  return makeInlineSvg(def);
}

function selectedBrowserObj() {
  return scannedBrowsers.find((b) => b.browserId === selectedBrowserId) || null;
}

function formatBrowserList(names) {
  if (names.length === 0) return '';
  if (names.length === 1) return names[0];
  if (names.length === 2) return `${names[0]} and ${names[1]}`;
  return `${names.slice(0, -1).join(', ')}, and ${names[names.length - 1]}`;
}

function computeSelectedStats(browser) {
  if (!browser) return { bookmarks: 0, history: 0, extensions: 0, passwords: 0, spaces: 0, profileCount: 0 };
  const profs = Array.isArray(browser.profiles) ? browser.profiles : [];
  if (!profs.length) {
    return {
      bookmarks: Number(browser.bookmarksCount) || 0,
      history: Number(browser.historyCount) || 0,
      extensions: Number(browser.extensionsCount) || 0,
      passwords: Number(browser.passwordsCount) || 0,
      spaces: Number(browser.spacesCount) || 0,
      profileCount: 0,
    };
  }
  const active = profs.filter((p) => selectedProfileDirs.has(p.dirName));
  const useList = active.length ? active : profs;
  return useList.reduce((acc, p) => ({
    bookmarks: acc.bookmarks + (Number(p.bookmarksCount) || 0),
    history: acc.history + (Number(p.historyCount) || 0),
    extensions: acc.extensions + (Number(p.extensionsCount) || 0),
    passwords: acc.passwords + (Number(p.passwordsCount) || 0),
    spaces: acc.spaces + (Number(p.spacesCount) || 0),
    profileCount: acc.profileCount + 1,
  }), { bookmarks: 0, history: 0, extensions: 0, passwords: 0, spaces: 0, profileCount: 0 });
}

function summarizeBrowserCard(b) {
  if (b.tccBlocked) return 'Permission needed';
  const profs = Array.isArray(b.profiles) ? b.profiles : [];
  if (profs.length > 1) return `${profs.length} profiles`;
  const totalItems = (Number(b.bookmarksCount) || 0) + (Number(b.historyCount) || 0);
  if (totalItems > 0) return `${formatCount(totalItems)} items`;
  if (Number(b.spacesCount) > 0) return `${formatCount(b.spacesCount)} Spaces`;
  return 'Ready';
}

function choosePrimaryProfilesForBrowser(browser) {
  selectedProfileDirs = new Set();
  if (!browser || !Array.isArray(browser.profiles) || !browser.profiles.length) return;
  const primary = browser.profiles.find((p) => p.isPrimary) || browser.profiles[0];
  if (primary && primary.dirName) selectedProfileDirs.add(primary.dirName);
}

function syncCategoriesToSelectedProfiles(browser) {
  if (!browser) return;
  const stats = computeSelectedStats(browser);
  const defaults = {
    bookmarks: stats.bookmarks > 0,
    history: stats.history > 0,
    spaces: stats.spaces > 0 || selectedProfileDirs.size > 1,
    extensions: stats.extensions > 0,
  };
  for (const [k, v] of Object.entries(defaults)) {
    if (!userTouchedCategories.has(k)) {
      selectedCategories[k] = v;
    }
  }
}

function selectImportBrowser(browserId) {
  selectedBrowserId = browserId;
  userTouchedCategories = new Set();
  choosePrimaryProfilesForBrowser(selectedBrowserObj());
  syncCategoriesToSelectedProfiles(selectedBrowserObj());
  renderImportGallery();
  renderImportStage();
}

function renderImportGallery() {
  if (!importGrid) return;
  const installed = scannedBrowsers.filter((b) => b.installed);
  if (!installed.length) {
    importGrid.classList.add('is-empty');
    const empty = document.createElement('div');
    empty.className = 'import-empty-card';
    const title = document.createElement('span');
    title.className = 'import-empty-title';
    title.textContent = scanInFlight ? 'Checking installed browsers…' : 'No other desktop browsers found on this Mac';
    const sub = document.createElement('span');
    sub.className = 'sh-dim';
    sub.textContent = 'You can still import a Bookmarks HTML file, Passwords CSV, or ass_bundle archive below.';
    empty.append(title, sub);
    importGrid.replaceChildren(empty);
    return;
  }
  importGrid.classList.remove('is-empty');

  const score = (item) => (item.hasData && !item.tccBlocked ? 3 : 0) + (item.tccBlocked ? 1 : 0);
  const ordered = [...installed].sort((a, b) => score(b) - score(a));

  importGrid.replaceChildren(...ordered.map((b) => {
    const card = document.createElement('button');
    card.type = 'button';
    card.className = 'import-card' + (b.tccBlocked ? ' is-blocked' : '');
    const selected = b.browserId === selectedBrowserId;
    card.setAttribute('role', 'radio');
    card.setAttribute('aria-checked', String(selected));
    card.dataset.source = b.browserId;

    const ico = document.createElement('span');
    ico.className = 'import-card-ico';
    ico.appendChild(makeBrowserGraphic(b.browserId));

    const meta = document.createElement('div');
    meta.className = 'import-card-meta';
    const name = document.createElement('span');
    name.className = 'import-card-name';
    name.textContent = b.displayName || b.browserId;
    const sub = document.createElement('span');
    sub.className = 'import-card-sub num';
    sub.textContent = summarizeBrowserCard(b);
    meta.append(name, sub);

    const check = document.createElement('span');
    check.className = 'import-card-check';
    check.setAttribute('aria-hidden', 'true');
    check.appendChild(makeCheckSvg());

    card.append(ico, meta, check);
    card.addEventListener('click', () => {
      if (!importRunning) selectImportBrowser(b.browserId);
    });
    return card;
  }));
}

function renderImportStage() {
  if (!importStage) return;
  const b = selectedBrowserObj();
  if (!b) {
    importStage.hidden = true;
    if (importGoBtn) importGoBtn.disabled = true;
    return;
  }
  const prevBrowser = importStage.dataset.browser || '';
  importStage.hidden = false;
  importStage.dataset.browser = b.browserId;
  if (prevBrowser && prevBrowser !== b.browserId) {
    importStage.classList.remove('is-entering');
    void importStage.offsetWidth;
    importStage.classList.add('is-entering');
  }

  importStageIco.replaceChildren(makeBrowserGraphic(b.browserId));
  importStageName.textContent = b.displayName || b.browserId;

  const stats = computeSelectedStats(b);
  const summaryParts = [];
  if (stats.bookmarks > 0) summaryParts.push(`${formatCount(stats.bookmarks)} bookmarks`);
  if (stats.history > 0) summaryParts.push(`${formatCount(stats.history)} history`);
  if (stats.spaces > 0) summaryParts.push(`${formatCount(stats.spaces)} Spaces`);
  if (stats.extensions > 0) summaryParts.push(`${formatCount(stats.extensions)} extensions`);
  if (b.tccBlocked) {
    importStageSummary.textContent = 'Needs permission in macOS Privacy settings';
  } else if (summaryParts.length) {
    importStageSummary.textContent = summaryParts.join(' · ');
  } else {
    importStageSummary.textContent = 'Ready to check for bookmarks and history';
  }

  if (importTargetBadge && importTargetBadge.parentElement) {
    importTargetBadge.parentElement.hidden = Boolean(b.tccBlocked);
  }
  const profs = Array.isArray(b.profiles) ? b.profiles : [];
  if (selectedProfileDirs.size > 1) {
    importTargetBadge.textContent = 'New Space per profile';
  } else {
    importTargetBadge.textContent = 'Into Active Space';
  }

  importSafariFda.hidden = !b.tccBlocked;
  importCategoriesWrap.hidden = Boolean(b.tccBlocked);

  // Profiles
  const showProfiles = !b.tccBlocked && profs.length > 0;
  importProfilesRow.hidden = !showProfiles;
  if (showProfiles) {
    if (profs.length > 1) {
      importProfilesHint.textContent = selectedProfileDirs.size > 1
        ? `${selectedProfileDirs.size} profiles create ${selectedProfileDirs.size} Spaces`
        : 'Select additional profiles to bring them into separate Spaces';
    } else {
      importProfilesHint.textContent = profs[0].email || 'Single profile';
    }
    importProfilesList.replaceChildren(...profs.map((prof) => {
      const chip = document.createElement('button');
      chip.type = 'button';
      chip.className = 'import-profile-chip';
      const active = selectedProfileDirs.has(prof.dirName);
      chip.setAttribute('aria-pressed', String(active));

      const label = document.createElement('span');
      label.className = 'import-profile-name';
      label.textContent = prof.displayName || prof.profileName || prof.dirName;
      chip.appendChild(label);

      const detail = prof.email || (prof.isPrimary && profs.length > 1 ? 'Primary' : '');
      if (detail) {
        const meta = document.createElement('span');
        meta.className = 'import-profile-chip-meta';
        meta.textContent = detail;
        chip.appendChild(meta);
      }

      chip.addEventListener('click', () => {
        if (importRunning) return;
        if (selectedProfileDirs.has(prof.dirName)) {
          if (selectedProfileDirs.size > 1) selectedProfileDirs.delete(prof.dirName);
        } else {
          selectedProfileDirs.add(prof.dirName);
        }
        syncCategoriesToSelectedProfiles(b);
        renderImportStage();
      });
      return chip;
    }));
  } else {
    importProfilesList.replaceChildren();
  }

  // Categories checklist rows
  const catDefs = [
    {
      id: 'bookmarks',
      icon: 'bookmark',
      label: 'Bookmarks',
      note: 'Organized into an imported folder',
      count: stats.bookmarks,
      unit: 'item',
      alwaysShow: true,
    },
    {
      id: 'history',
      icon: 'history',
      label: 'Browsing history',
      note: 'Recent visits for instant address bar suggestions',
      count: stats.history,
      unit: 'visit',
      alwaysShow: true,
    },
    {
      id: 'spaces',
      icon: 'layers',
      label: 'Spaces',
      note: selectedProfileDirs.size > 1 ? 'Creates one Ass Space per profile' : 'Imports saved sidebar Spaces',
      count: stats.spaces > 0 ? stats.spaces : (selectedProfileDirs.size > 1 ? selectedProfileDirs.size : 0),
      unit: 'Space',
      alwaysShow: false,
    },
    {
      id: 'extensions',
      icon: 'puzzle',
      label: 'Extensions',
      note: 'Listed with Chrome Web Store links after import',
      count: stats.extensions,
      unit: 'add-on',
      alwaysShow: false,
    },
  ];
  const visibleCats = catDefs.filter((c) => c.alwaysShow || c.count > 0);
  importCategories.replaceChildren(...visibleCats.map((c) => {
    const row = document.createElement('button');
    row.type = 'button';
    row.className = 'import-cat-pill';
    const available = c.count > 0;
    const pressed = available && Boolean(selectedCategories[c.id]);
    row.setAttribute('aria-pressed', String(pressed));
    row.disabled = !available || importRunning;

    const lead = document.createElement('div');
    lead.className = 'import-cat-lead';

    const box = document.createElement('span');
    box.className = 'import-cat-check';
    box.appendChild(makeCheckSvg());

    const ico = makeKubaiIcon(c.icon, 14, 'import-row-ico');

    const copy = document.createElement('div');
    copy.className = 'import-cat-copy';
    const name = document.createElement('span');
    name.className = 'import-row-title';
    name.textContent = c.label;
    const sub = document.createElement('span');
    sub.className = 'sh-dim';
    sub.textContent = c.note;
    copy.append(name, sub);

    lead.append(box, ico, copy);
    row.appendChild(lead);

    const cnt = document.createElement('span');
    cnt.className = 'import-cat-count num';
    cnt.textContent = available ? formatCount(c.count) : 'None';
    row.appendChild(cnt);

    row.addEventListener('click', () => {
      if (importRunning || !available) return;
      userTouchedCategories.add(c.id);
      selectedCategories[c.id] = !selectedCategories[c.id];
      renderImportStage();
    });
    return row;
  }));

  if (importHonestNote) {
    importHonestNote.hidden = true;
    importHonestNote.textContent = '';
  }

  if (importPasswordsNote && importPasswordsText) {
    const showPwBox = !b.tccBlocked && stats.passwords > 0;
    importPasswordsNote.hidden = !showPwBox;
    if (showPwBox) {
      importPasswordsText.textContent = `${formatCount(stats.passwords)} saved logins in macOS Keychain. Export a CSV to import.`;
    }
  }

  const anySelectedCategory =
    (selectedCategories.bookmarks && stats.bookmarks > 0) ||
    (selectedCategories.history && stats.history > 0) ||
    (selectedCategories.spaces && (stats.spaces > 0 || selectedProfileDirs.size > 1)) ||
    (selectedCategories.extensions && stats.extensions > 0);

  importGoBtn.disabled = importRunning || b.tccBlocked || !anySelectedCategory;
  if (b.tccBlocked) {
    importGoBtn.textContent = 'Import from ' + (b.displayName || 'Safari');
    importHint.textContent = 'Allow Full Disk Access above or import a Safari HTML file.';
  } else if (selectedProfileDirs.size > 1) {
    importGoBtn.textContent = `Import ${selectedProfileDirs.size} profiles`;
    importHint.textContent = `Creates ${selectedProfileDirs.size} isolated Ass Spaces from ${b.displayName || b.browserId}.`;
  } else {
    importGoBtn.textContent = 'Import from ' + (b.displayName || b.browserId);
    importHint.textContent = anySelectedCategory
      ? 'Duplicates are skipped without touching your original browser.'
      : 'Select at least one category above to continue.';
  }
}

function showImportResultCard({ ok, title, message, res }) {
  if (!importResultCard) return;
  importResultCard.hidden = false;
  importResultCard.classList.toggle('is-error', !ok);
  importResultBadge.replaceChildren(makeCheckSvg());
  importResultTitle.textContent = title || (ok ? 'Import complete' : 'Import paused');
  importResult.textContent = message || '';

  const metrics = [];
  if (res) {
    if (res.bookmarksImported > 0) metrics.push(`${formatCount(res.bookmarksImported)} bookmarks`);
    if (res.historyImported > 0) metrics.push(`${formatCount(res.historyImported)} history items`);
    if (res.spacesImported > 0) metrics.push(`${formatCount(res.spacesImported)} Spaces`);
    if (res.imported > 0) metrics.push(`${formatCount(res.imported)} passwords`);
    if (res.skipped > 0) metrics.push(`${formatCount(res.skipped)} duplicates skipped`);
    if (res.extensionsCount > 0) metrics.push(`${formatCount(res.extensionsCount)} extensions found`);
  }
  importResultMetrics.replaceChildren(...metrics.map((label) => {
    const pill = document.createElement('span');
    pill.className = 'import-metric-pill num';
    pill.textContent = label;
    return pill;
  }));
  importResultMetrics.hidden = metrics.length === 0;

  const exts = res && Array.isArray(res.extensionsDetected) ? res.extensionsDetected : [];
  if (exts.length > 0) {
    const head = document.createElement('span');
    head.className = 'sh-dim';
    head.textContent = 'Install matching Chrome Web Store extensions:';
    const list = document.createElement('div');
    list.className = 'import-ext-list';
    for (const ext of exts) {
      let safeHref = '';
      try {
        const u = new URL(String(ext.storeUrl || ''));
        if (u.protocol === 'https:') safeHref = u.href;
      } catch {}
      if (!safeHref) continue;
      const a = document.createElement('a');
      a.className = 'import-ext-chip';
      a.href = safeHref;
      a.target = '_blank';
      a.rel = 'noopener noreferrer';
      const label = document.createElement('span');
      label.textContent = String(ext.name || ext.id || 'Extension');
      a.append(label, makeKubaiIcon('arrow-up-right', 11.5));
      list.appendChild(a);
    }
    importResultExtensions.hidden = list.childElementCount === 0;
    importResultExtensions.replaceChildren(head, list);
  } else {
    importResultExtensions.hidden = true;
    importResultExtensions.replaceChildren();
  }
}

function setImportProgress(ratio, label) {
  const clamped = Math.min(1, Math.max(0, ratio));
  importProgressWrap.hidden = false;
  importProgressBar.setAttribute('aria-valuenow', String(Math.round(clamped * 100)));
  importProgressFill.style.transform = `scaleX(${clamped})`;
  importProgressLabel.textContent = label;
}

function applyScanResponse(data) {
  const list = data && Array.isArray(data.browsers) ? data.browsers : [];
  scannedBrowsers = list;
  const installed = list.filter((b) => b.installed);
  if (!live) {
    importScanNote.textContent = installed.length
      ? `Found ${formatBrowserList(installed.map((b) => b.displayName || b.browserId))} (preview)`
      : 'Preview data unavailable';
  } else if (installed.length) {
    const names = installed.map((b) => b.displayName || b.browserId);
    importScanNote.textContent = `Found ${formatBrowserList(names)} on this Mac`;
  } else {
    importScanNote.textContent = 'No supported desktop browser found on this Mac';
  }

  const stillValid = installed.some((b) => b.browserId === selectedBrowserId);
  if (!stillValid) {
    const best =
      installed.find((b) => b.hasData && !b.tccBlocked) ||
      installed.find((b) => b.installed) ||
      null;
    selectedBrowserId = best ? best.browserId : null;
    userTouchedCategories = new Set();
    choosePrimaryProfilesForBrowser(selectedBrowserObj());
    if (best) {
      syncCategoriesToSelectedProfiles(best);
    }
  }
  renderImportGallery();
  renderImportStage();
}

function loadBrowsers(force = false) {
  if (scanInFlight || (scanLoaded && !force)) return;
  scanLoaded = true;
  if (!live) {
    applyScanResponse(PREVIEW_SCAN);
    return;
  }
  scanInFlight = true;
  if (importRescanBtn) importRescanBtn.disabled = true;
  importScanNote.textContent = 'Scanning installed browsers…';
  send('ass.import.scan').then(
    (res) => applyScanResponse(res),
    () => {
      importScanNote.textContent = 'Could not scan installed browsers.';
      applyScanResponse({ browsers: [] });
    },
  ).finally(() => {
    scanInFlight = false;
    if (importRescanBtn) importRescanBtn.disabled = false;
  });
}

function runImport(from, button) {
  const label = (selectedBrowserObj() && selectedBrowserObj().browserId === from)
    ? (selectedBrowserObj().displayName || from)
    : from === 'ass_bundle'
      ? 'Ass Bundle'
      : 'Bookmarks HTML';

  if (!live) {
    showImportResultCard({
      ok: true,
      title: 'Preview only',
      message: 'Preview mode simulated importing from ' + label + '. Open in Ass to import real data.',
    });
    return;
  }

  importRunning = true;
  if (button) button.disabled = true;
  if (importGoBtn) importGoBtn.disabled = true;
  setImportProgress(0.24, `Reading ${label}…`);

  const progressTimer = setTimeout(() => {
    if (importRunning) setImportProgress(0.68, `Writing bookmarks and history into Ass…`);
  }, 220);

  const payload = { source: from };
  if (selectedBrowserObj() && selectedBrowserObj().browserId === from) {
    if (selectedProfileDirs.size > 0) {
      payload.profiles = Array.from(selectedProfileDirs);
    }
    payload.categories = { ...selectedCategories };
  }

  const finishUi = () => {
    clearTimeout(progressTimer);
    importRunning = false;
    if (button) button.disabled = false;
    renderImportStage();
  };

  send('ass.importBrowser', payload).then(
    (res) => {
      clearTimeout(progressTimer);
      setImportProgress(1, 'Done');
      const reduced = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
      setTimeout(() => {
        importProgressWrap.hidden = true;
        importProgressFill.style.transform = 'scaleX(0)';
        showImportResultCard({
          ok: true,
          title: 'Import complete',
          message: (res && res.message) || `Imported from ${label}.`,
          res,
        });
        finishUi();
      }, reduced ? 0 : 220);
    },
    (reason) => {
      clearTimeout(progressTimer);
      importProgressWrap.hidden = true;
      importProgressFill.style.transform = 'scaleX(0)';
      showImportResultCard({
        ok: false,
        title: 'Could not complete import',
        message: String(reason),
      });
      finishUi();
    },
  );
}

const newProfileWinBtn = $('new-profile-window-btn');
if (newProfileWinBtn) {
  newProfileWinBtn.addEventListener('click', () => {
    if (!live) return;
    newProfileWinBtn.disabled = true;
    send('ass.profiles.openNewWindow').catch(() => {}).finally(() => {
      newProfileWinBtn.disabled = false;
    });
  });
}

if (importRescanBtn) {
  importRescanBtn.addEventListener('click', () => loadBrowsers(true));
}
if (importSafariPrivacyBtn) {
  importSafariPrivacyBtn.addEventListener('click', () => {
    if (!live) return;
    send('ass.import.openSafariPrivacy').then(() => {
      importHint.textContent = 'System Settings opened. After allowing Ass under Full Disk Access, click Refresh.';
    }, () => {});
  });
}
const triggerHtmlPicker = () => {
  if (!live) {
    showImportResultCard({ ok: true, title: 'Preview only', message: 'Preview mode cannot open macOS file picker.' });
    return;
  }
  setImportProgress(0.3, 'Choose your bookmarks HTML file…');
  send('ass.import.pickHtml').then(
    (res) => {
      setImportProgress(1, 'Done');
      setTimeout(() => {
        importProgressWrap.hidden = true;
        importProgressFill.style.transform = 'scaleX(0)';
        showImportResultCard({
          ok: true,
          title: 'Import complete',
          message: (res && res.message) || 'Bookmarks imported.',
          res,
        });
      }, 180);
    },
    (reason) => {
      importProgressWrap.hidden = true;
      importProgressFill.style.transform = 'scaleX(0)';
      if (String(reason) !== 'cancelled') {
        showImportResultCard({ ok: false, title: 'Could not import HTML', message: String(reason) });
      }
    },
  );
};
if (importSafariHtmlBtn) importSafariHtmlBtn.addEventListener('click', triggerHtmlPicker);
if (importHtmlBtn) importHtmlBtn.addEventListener('click', triggerHtmlPicker);

const triggerCsvPasswordImport = () => {
  if (!live) {
    showImportResultCard({ ok: true, title: 'Preview only', message: 'Preview mode cannot open macOS file picker.' });
    return;
  }
  setImportProgress(0.3, 'Choose your passwords CSV file…');
  send('ass.import.pickPasswordsCsv').then(
    (res) => {
      setImportProgress(1, 'Done');
      const reduced = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
      setTimeout(() => {
        importProgressWrap.hidden = true;
        importProgressFill.style.transform = 'scaleX(0)';
        showImportResultCard({
          ok: !(res && res.ok === false),
          title: (res && res.imported > 0) ? 'Passwords imported' : 'Passwords check complete',
          message: (res && res.message) || 'Passwords CSV processed.',
          res,
        });
        loadPasswords();
      }, reduced ? 0 : 180);
    },
    (reason) => {
      importProgressWrap.hidden = true;
      importProgressFill.style.transform = 'scaleX(0)';
      if (String(reason) !== 'cancelled') {
        showImportResultCard({ ok: false, title: 'Could not import passwords CSV', message: String(reason) });
      }
    },
  );
};
if (importPasswordsCsvBtn) importPasswordsCsvBtn.addEventListener('click', triggerCsvPasswordImport);
if (importCsvBtn) importCsvBtn.addEventListener('click', triggerCsvPasswordImport);

if (importGoBtn) {
  importGoBtn.addEventListener('click', () => {
    if (selectedBrowserId) runImport(selectedBrowserId, importGoBtn);
  });
}
$('bundle-import').addEventListener('click', () => runImport('ass_bundle', $('bundle-import')));
$('bundle-export').addEventListener('click', () => {
  if (!live) {
    showImportResultCard({ ok: true, title: 'Preview only', message: 'Preview only. Nothing was exported.' });
    return;
  }
  const button = $('bundle-export');
  button.disabled = true;
  send('ass.exportBundle').then(
    (res) => showImportResultCard({ ok: true, title: 'Export complete', message: (res && res.message) || 'Bundle exported.' }),
    (reason) => showImportResultCard({ ok: false, title: 'Not exported', message: String(reason) }),
  ).finally(() => {
    button.disabled = false;
  });
});

// ---- Build & Dual PQ Updater ------------------------------------------------
$('build-info').textContent = major ? 'ass · web engine ' + major : 'ass';

const infoPop = $('info-pop');
const infoPopBody = $('info-pop-body');
const infoPopTech = $('info-pop-tech');
const infoPopLink = $('info-pop-link');
let activeInfoBtn = null;

function closeInfoPop() {
  if (!infoPop) return;
  if (activeInfoBtn) {
    activeInfoBtn.setAttribute('aria-expanded', 'false');
    activeInfoBtn = null;
  }
  infoPop.dataset.open = 'false';
  infoPop.dataset.instant = 'false';
  infoPop.inert = true;
  infoPop.setAttribute('aria-hidden', 'true');
}

function openInfoPop(btn) {
  if (!infoPop || !btn) return;
  if (typeof closeLangPop === 'function') closeLangPop();
  const key = btn.dataset.info;
  const spec = INFO_TIPS[key];
  if (!spec) return;
  const wasOpen = infoPop.dataset.open === 'true';
  if (activeInfoBtn === btn && wasOpen) {
    closeInfoPop();
    return;
  }
  if (activeInfoBtn) activeInfoBtn.setAttribute('aria-expanded', 'false');
  activeInfoBtn = btn;
  btn.setAttribute('aria-expanded', 'true');
  infoPopBody.textContent = spec.body;
  infoPopTech.textContent = spec.tech;
  infoPopLink.href = spec.href;

  infoPop.dataset.instant = wasOpen ? 'true' : 'false';
  const r = btn.getBoundingClientRect();
  const popW = Math.min(296, window.innerWidth - 24);
  const left = Math.max(12, Math.min(r.left, window.innerWidth - popW - 12));
  const below = r.bottom + 8;
  const top = below + 150 > window.innerHeight ? Math.max(12, r.top - 148) : below;
  infoPop.style.left = `${Math.round(left)}px`;
  infoPop.style.top = `${Math.round(top)}px`;
  infoPop.inert = false;
  infoPop.setAttribute('aria-hidden', 'false');
  infoPop.dataset.open = 'true';
}

for (const btn of $$('.info-btn')) {
  btn.addEventListener('click', (e) => { e.stopPropagation(); openInfoPop(btn); });
}
document.addEventListener('click', (e) => {
  if (!activeInfoBtn) return;
  if (infoPop.contains(e.target) || activeInfoBtn.contains(e.target)) return;
  closeInfoPop();
});
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && activeInfoBtn) {
    e.stopPropagation();
    const prev = activeInfoBtn;
    closeInfoPop();
    prev.focus({ preventScroll: true });
  }
});
const shBody = document.querySelector('.sh-body');
if (shBody) {
  shBody.addEventListener('scroll', () => {
    closeInfoPop();
    closeLangPop();
  }, { passive: true });
}

function runUpdaterAction(btn, busyText, method, ...args) {
  const out = $('updater-status');
  if (!live) {
    if (out) {
      out.dataset.liveMessage = '1';
      out.textContent = 'Preview only · no network request sent.';
    }
    return;
  }
  if (btn) {
    btn.disabled = true;
    btn.setAttribute('aria-busy', 'true');
  }
  if (out) {
    out.dataset.liveMessage = '1';
    out.textContent = busyText;
  }
  send(method, ...args).then(
    (res) => {
      if (res && res.settings) snap = res.settings;
      if (out) {
        if (res && res.ok) out.textContent = res.message || `Verified epoch ${res.epoch}`;
        else out.textContent = (res && res.message) ? res.message : 'Update action failed.';
      }
      render();
    },
    (reason) => {
      if (out) out.textContent = `Update action failed: ${String(reason)}`;
    },
  ).finally(() => {
    if (btn) {
      btn.disabled = false;
      btn.removeAttribute('aria-busy');
    }
  });
}

const updaterAutoSwitch = $('updater-auto');
const AUTO_UPDATE_KEY = 'ass.updater.auto';
function readAutoUpdatePref() {
  try {
    return localStorage.getItem(AUTO_UPDATE_KEY) !== 'false';
  } catch {
    return true;
  }
}
function writeAutoUpdatePref(enabled) {
  try {
    localStorage.setItem(AUTO_UPDATE_KEY, enabled ? 'true' : 'false');
  } catch {
    // Ignore storage quota / disabled storage.
  }
}
if (updaterAutoSwitch) {
  updaterAutoSwitch.setAttribute('aria-checked', String(readAutoUpdatePref()));
  updaterAutoSwitch.addEventListener('click', () => {
    const next = updaterAutoSwitch.getAttribute('aria-checked') !== 'true';
    updaterAutoSwitch.setAttribute('aria-checked', String(next));
    writeAutoUpdatePref(next);
    setStatus(live ? 'saved' : 'preview', next ? 'Automatic updates enabled' : 'Automatic updates paused');
  });
}

const updaterCheckBtn = $('updater-check');
if (updaterCheckBtn) {
  updaterCheckBtn.addEventListener('click', () => {
    runUpdaterAction(
      updaterCheckBtn,
      'Checking for updates…',
      'ass.updater.check',
    );
  });
}

const updaterStageBtn = $('updater-stage');
if (updaterStageBtn) {
  updaterStageBtn.addEventListener('click', () => {
    runUpdaterAction(
      updaterStageBtn,
      'Downloading update…',
      'ass.updater.stage',
    );
  });
}

const updaterApplyBtn = $('updater-apply');
if (updaterApplyBtn) {
  updaterApplyBtn.addEventListener('click', () => {
    runUpdaterAction(
      updaterApplyBtn,
      'Installing update and restarting…',
      'ass.updater.apply',
      { relaunch: true },
    );
  });
}

// ---- Start ------------------------------------------------------------------
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', renderTheme);
assTheme.addWebUIListener('ass-theme-changed', adoptTheme);
assTheme.addWebUIListener('ass-settings-changed', (next) => {
  if (initialSettingsDone) {
    snap = { ...snap, ...next };
  } else {
    const merged = { ...(snap || PREVIEW), ...next };
    if (snap) {
      for (const k of preLoadDirtyKeys) {
        if (Object.prototype.hasOwnProperty.call(snap, k)) merged[k] = snap[k];
      }
    }
    snap = merged;
  }
  render();
});

document.addEventListener('visibilitychange', () => {
  if (document.hidden || !live || !snap) return;
  send('ass.getStartPrefs').then(
    (p) => {
      if (!snap || !p) return;
      snap = { ...snap, art_style: p.art_style, art_motion: p.art_motion };
      render();
    },
    () => {},
  );
});

select(location.hash.slice(1), { hash: false });
renderTheme();

if (live) {
  setStatus('saving', 'Loading…');
  initialSettingsPromise.then(
    (s) => {
      const merged = { ...PREVIEW, ...s };
      if (snap) {
        for (const k of preLoadDirtyKeys) {
          if (Object.prototype.hasOwnProperty.call(snap, k)) merged[k] = snap[k];
        }
      }
      snap = merged;
      initialSettingsDone = true;
      if (s && s.theme) adoptTheme(s.theme);
      render();
      saved();
    },
    (reason) => failed('Could not load settings', reason),
  );
} else {
  snap = { ...PREVIEW };
  passwordLogins = [...PREVIEW_LOGINS];
  render();
  renderPasswords();
  renderStorage();
  setStatus('preview', 'Preview only');
}
