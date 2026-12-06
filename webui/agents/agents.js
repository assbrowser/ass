// ass://agents — AI Agents Control Sheet
//
// Registered messages: ass.getTheme, ass.getSettings, ass.setSettings,
// ass.stopAllAgents, ass.setAgentCapabilities, ass.setAgentPaused,
// ass.setAllAgentsPaused, ass.setSpaceAllowAgents, ass.openAgentSpace,
// ass.getAgentAuditLog, ass.getAgentCliStatus, ass.installAgentCli,
// ass.configureAgentClient, ass.closeSelf.

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);

document.documentElement.classList.add('is-booting');

if (!live) {
  const tone = new URLSearchParams(location.search).get('tone');
  if (tone === 'light' || tone === 'dark') {
    document.documentElement.dataset.polarity = tone;
    assTheme.apply({ ...assTheme.DEFAULT, tone });
  }
}

const frame = document.querySelector('.sh-frame');
if (frame && assTheme.isModal) {
  frame.setAttribute('role', 'dialog');
  frame.setAttribute('aria-modal', 'true');
  frame.setAttribute('aria-labelledby', 'ag-title');
}

const el = (tag, className, text) => {
  const n = document.createElement(tag);
  if (className) n.className = className;
  if (text !== undefined) n.textContent = text;
  return n;
};

const TOOL_LABELS = {
  tab_open: 'Open tab',
  tab_navigate: 'Navigate',
  tab_click: 'Click',
  tab_type: 'Type',
  tab_key: 'Press key',
  tab_scroll: 'Scroll',
  tab_read: 'Read page',
  tab_snapshot: 'Inspect page',
  tab_screenshot: 'Capture view',
  tab_close: 'Close tab',
  tab_split: 'Split view',
  tab_list: 'List tabs',
  tab_wait: 'Wait',
  space_list: 'List Spaces',
  space_create: 'Create Space',
  space_handoff: 'Share login',
  knowledge_search: 'Search history',
  webmcp_call: 'Run site action',
};

const CLIENT_LABELS = {
  'claude-desktop': 'Claude Desktop',
  cursor: 'Cursor',
  codex: 'Codex',
  gemini: 'Gemini CLI',
  antigravity: 'Antigravity',
};

const friendlyTool = (raw) => (!raw ? '—' : TOOL_LABELS[raw] || raw.replace(/_/g, ' '));
function friendlyAddress(raw) {
  if (!raw) return '—';
  try {
    const u = new URL(raw);
    const p = u.pathname && u.pathname !== '/' ? u.pathname : '';
    return u.host + p;
  } catch {
    return raw;
  }
}

function logoForClient(name) {
  const n = String(name || '').toLowerCase();
  if (n.includes('claude')) return { src: '../icons/claude.svg', mono: false };
  if (n.includes('cursor')) return { src: '../icons/cursor.svg', mono: true };
  if (n.includes('codex') || n.includes('openai')) return { src: '../icons/openai.svg', mono: true };
  if (n.includes('gemini')) return { src: '../icons/gemini.svg', mono: false };
  if (n.includes('antigravity')) return { src: '../icons/antigravity.svg', mono: false };
  return { src: '../icons/mcp.svg', mono: true };
}

let cliInfo = {
  bundled: false,
  bundled_path: '',
  link_path: '~/.local/bin/ass',
  in_path: false,
  installed: false,
};
let snap = null;
let log = [];
const configuredClients = new Set();

function resolvedCliCommand() {
  if (cliInfo.installed && cliInfo.in_path) return 'ass';
  if (cliInfo.installed && cliInfo.link_path) return cliInfo.link_path;
  if (cliInfo.bundled && cliInfo.bundled_path) return cliInfo.bundled_path;
  return '~/.local/bin/ass';
}

const shellSingleQuote = (s) => `'${String(s).replace(/'/g, `'\\''`)}'`;

function resolvedShellCli() {
  const cmd = resolvedCliCommand();
  return cmd.startsWith('~/')
    ? `"$HOME/${cmd.slice(2).replace(/(["\\$`])/g, '\\$1')}"`
    : shellSingleQuote(cmd);
}

// ---- Toast feedback ---------------------------------------------------------
const toastEl = $('status');
let toastTimer = 0;
function showToast(text, duration = 2200) {
  clearTimeout(toastTimer);
  toastEl.textContent = text;
  toastEl.classList.add('is-visible');
  toastEl.setAttribute('aria-hidden', 'false');
  toastTimer = setTimeout(() => {
    toastEl.classList.remove('is-visible');
    toastEl.setAttribute('aria-hidden', 'true');
  }, duration);
}
const failed = (what, reason) => showToast(`${what}: ${String(reason)}`, 3200);

// ---- Closing ----------------------------------------------------------------
function closeSelf() {
  if (live) chrome.send('ass.closeSelf', []);
}
for (const b of $$('[data-close]')) b.addEventListener('click', closeSelf);
addEventListener('keydown', (e) => {
  if (e.key !== 'Escape' || e.defaultPrevented) return;
  if (e.target instanceof Element && e.target.closest('input, textarea, select')) return;
  e.preventDefault();
  closeSelf();
});

// ---- Segmented Navigation (GPU sliding thumb) -------------------------------
const segNav = $('ag-seg');
const segThumb = $('ag-seg-thumb');
const segTabs = $$('.ag-seg-btn', segNav);

function positionSegThumb(activeBtn) {
  if (!activeBtn || !segThumb || !segNav) return;
  const navRect = segNav.getBoundingClientRect();
  const btnRect = activeBtn.getBoundingClientRect();
  if (!btnRect.width) return;
  segThumb.style.width = `${btnRect.width}px`;
  segThumb.style.transform = `translateX(${btnRect.left - navRect.left - 3}px)`;
}

function selectPane(rawId, { focus = false, hash = true } = {}) {
  let id = rawId || 'overview';
  if (id === 'studio' || id === 'connect') id = 'overview';
  if (id === 'permissions') id = 'spaces';
  if (id === 'activity') id = 'live';
  if (!['overview', 'spaces', 'live'].includes(id)) id = 'overview';

  let activeBtn = null;
  for (const btn of segTabs) {
    const on = btn.dataset.pane === id;
    btn.setAttribute('aria-selected', String(on));
    btn.tabIndex = on ? 0 : -1;
    if (on) {
      activeBtn = btn;
      if (focus) btn.focus();
    }
  }
  for (const pane of $$('.ag-body')) {
    pane.hidden = pane.id !== `pane-${id}`;
  }
  positionSegThumb(activeBtn);
  if (hash && location.hash.slice(1) !== id) history.replaceState(null, '', '#' + id);
  if (id === 'live') refreshLog();
}

for (const btn of segTabs) {
  btn.addEventListener('click', () => selectPane(btn.dataset.pane));
}

segNav.addEventListener('keydown', (e) => {
  const i = segTabs.indexOf(document.activeElement);
  if (i < 0) return;
  let j = -1;
  if (e.key === 'ArrowRight') j = (i + 1) % segTabs.length;
  else if (e.key === 'ArrowLeft') j = (i - 1 + segTabs.length) % segTabs.length;
  else if (e.key === 'Home') j = 0;
  else if (e.key === 'End') j = segTabs.length - 1;
  if (j < 0) return;
  e.preventDefault();
  selectPane(segTabs[j].dataset.pane, { focus: true });
});

addEventListener('hashchange', () => selectPane(location.hash.slice(1), { hash: false }));
addEventListener('resize', () => {
  positionSegThumb(segNav.querySelector('[aria-selected="true"]'));
});

// ---- Capability Rail & Scenes -----------------------------------------------
function selectCapability(cap, animate = true) {
  for (const item of $$('.ag-rail-item')) {
    const active = item.dataset.cap === cap;
    item.classList.toggle('is-active', active);
    item.setAttribute('aria-selected', String(active));
    item.tabIndex = active ? 0 : -1;
  }
  for (const scene of $$('.ag-scene')) {
    const show = scene.dataset.scene === cap;
    scene.hidden = !show;
    if (show && animate) {
      scene.classList.remove('is-entering');
      void scene.offsetWidth;
      scene.classList.add('is-entering');
    } else if (!show) {
      scene.classList.remove('is-entering');
    }
  }
}

for (const item of $$('.ag-rail-item')) {
  item.addEventListener('click', () => selectCapability(item.dataset.cap, true));
}

// ---- Render from live browser snapshot --------------------------------------
const connections = () => (snap && Array.isArray(snap.connections) ? snap.connections : []);

function isClientActiveOrConfigured(clientId, conns) {
  if (configuredClients.has(clientId)) return true;
  const needle = clientId === 'claude-desktop' ? 'claude' : clientId;
  return conns.some((c) => c.approved && String(c.client_name || '').toLowerCase().includes(needle));
}

function render() {
  if (!snap) return;
  const enabled = snap.agent_enabled === true;
  const conns = connections();
  const approved = conns.filter((c) => c.approved);
  const allPaused = approved.length > 0 && approved.every((c) => c.paused);

  $('ag-sheet').dataset.power = enabled ? 'on' : 'off';
  $('master').setAttribute('aria-checked', String(enabled));

  const stopTop = $('stop-all');
  stopTop.hidden = conns.length === 0;
  stopTop.disabled = !live || conns.length === 0;

  const badge = $('live-count');
  badge.hidden = conns.length === 0;
  badge.textContent = String(conns.length);

  // Sync top connected apps dock
  for (const appBtn of $$('.ag-app')) {
    const cid = appBtn.dataset.client;
    const connected = isClientActiveOrConfigured(cid, conns);
    appBtn.classList.toggle('is-connected', connected);
    appBtn.setAttribute('aria-pressed', String(connected));
    const st = appBtn.querySelector('[data-state-label]');
    if (st) st.textContent = connected ? 'Connected' : 'Connect';
  }

  // Sync scope controls (Overview + Spaces & Rules)
  const curScope = ['this_tab', 'localhost', 'full_session'].includes(snap.agent_scope)
    ? snap.agent_scope
    : 'this_tab';
  for (const btn of $$('[data-scope-val]')) {
    btn.setAttribute('aria-pressed', String(btn.dataset.scopeVal === curScope));
  }

  renderSpaces();

  // Live view controls
  $('live-global-actions').hidden = conns.length === 0;
  const pauseAllBtn = $('pause-all-btn');
  pauseAllBtn.textContent = allPaused ? 'Resume All' : 'Pause All';
  pauseAllBtn.dataset.paused = String(allPaused);
  pauseAllBtn.disabled = !live || approved.length === 0;
  $('stop-all-live').disabled = !live || conns.length === 0;

  renderClients(conns);
  if (Array.isArray(snap.audit_log)) {
    log = snap.audit_log;
    renderLog();
  }
}

function renderSpaces() {
  const list = $('spaces-list');
  const rawSpaces = Array.isArray(snap.agent_spaces) ? snap.agent_spaces : [];
  const hasAgent = rawSpaces.some((s) => s.id === 'agent' || s.isAgentSpace);
  const spaces = hasAgent
    ? [...rawSpaces].sort((a, b) => Number(Boolean(b.isAgentSpace || b.id === 'agent')) - Number(Boolean(a.isAgentSpace || a.id === 'agent')))
    : [{ id: 'agent', name: 'Agent Space', isAgentSpace: true, allowAgents: true }, ...rawSpaces];

  const rows = spaces.map((sp) => {
    const isAgent = Boolean(sp.isAgentSpace || sp.id === 'agent');
    const allowed = isAgent || Boolean(sp.allowAgents);
    const row = el('div', 'ag-row');
    row.setAttribute('role', 'listitem');

    const left = el('div', 'ag-row-left');
    left.append(el('span', isAgent ? 'ag-space-dot is-filled' : 'ag-space-dot'));

    const meta = el('div');
    const title = el('div', 'ag-row-title');
    title.append(document.createTextNode(sp.name || sp.id));
    if (isAgent) title.append(el('span', 'ag-tag-subtle', 'Dedicated'));
    else if (!allowed) title.append(el('span', 'ag-tag-subtle', 'Sealed'));
    meta.append(
      title,
      el('div', 'ag-row-sub', isAgent
        ? 'Isolated storage partition built specifically for AI workflows.'
        : allowed
          ? 'Agents can open and interact with tabs in this Space.'
          : 'Private to you. Agents cannot read tabs or storage here.'),
    );
    left.append(meta);
    row.append(left);

    if (isAgent) {
      const openBtn = el('button', 'ag-btn-quiet', 'Open →');
      openBtn.type = 'button';
      openBtn.addEventListener('click', openAgentSpace);
      row.append(openBtn);
    } else {
      const sw = el('button', 'ag-switch');
      sw.type = 'button';
      sw.setAttribute('role', 'switch');
      sw.setAttribute('aria-checked', String(allowed));
      sw.setAttribute('aria-label', `Allow agents in ${sp.name || sp.id} Space`);
      sw.append(el('span', 'ag-switch-thumb'));
      sw.addEventListener('click', () => toggleSpaceAllowed(sp.id, !allowed));
      row.append(sw);
    }
    return row;
  });

  list.replaceChildren(...rows);
}

function renderClients(conns) {
  const list = $('clients-list');
  const rows = conns.map((c) => {
    const row = el('div', 'ag-row ag-row-col');
    row.setAttribute('role', 'listitem');

    const head = el('div', 'ag-row-head');
    const left = el('div', 'ag-row-left');
    const logoInfo = logoForClient(c.client_name || c.peer_program);
    const logoWrap = el('span', logoInfo.mono ? 'ag-live-logo is-mono' : 'ag-live-logo');
    const img = document.createElement('img');
    img.src = logoInfo.src;
    img.alt = '';
    img.width = 20;
    img.height = 20;
    logoWrap.append(img);
    left.append(logoWrap);

    const meta = el('div');
    const title = el('div', 'ag-row-title');
    title.append(document.createTextNode(c.client_name || 'Connected app'));
    const stateText = c.paused ? 'Paused' : c.approved ? 'Active' : c.pending_approval ? 'Waiting' : 'Not approved';
    const stateBadge = el('span', 'ag-live-state', stateText);
    if (c.approved && !c.paused) stateBadge.dataset.state = 'active';
    title.append(stateBadge);
    const subParts = [];
    if (c.peer_program) subParts.push(c.peer_program);
    if (c.peer_pid) subParts.push(`PID ${c.peer_pid}`);
    meta.append(title, el('div', 'ag-row-sub num', subParts.join(' · ') || 'Local socket connection'));
    left.append(meta);
    head.append(left);

    const actions = el('div', 'ag-row-actions');
    if (c.approved) {
      const pauseBtn = el('button', 'ag-btn-quiet', c.paused ? 'Resume' : 'Pause');
      pauseBtn.type = 'button';
      pauseBtn.addEventListener('click', () => togglePaused(c.agent_id, !c.paused));
      actions.append(pauseBtn);
    }
    head.append(actions);
    row.append(head);

    const caps = { spaces: true, knowledge: false, handoff: true, domain_allowlist: '', ...(c.capabilities || {}) };
    const ctrl = el('div', 'ag-client-controls');
    const group = el('div', 'ag-cap-group');
    for (const [key, label, desc] of [
      ['spaces', 'Create Spaces', 'Let this app create isolated Spaces'],
      ['knowledge', 'History & Bookmarks', 'Let this app search your bookmarks and history'],
      ['handoff', 'Share Logins', 'Let this app request a login handoff (always asks you first)'],
    ]) {
      const btn = el('button', 'ag-cap-pill', label);
      btn.type = 'button';
      btn.setAttribute('aria-pressed', String(Boolean(caps[key])));
      btn.title = desc;
      btn.addEventListener('click', () => toggleCapability(c.agent_id, key, !caps[key]));
      group.append(btn);
    }
    ctrl.append(group);

    const allowInput = el('input', 'ag-input');
    allowInput.type = 'text';
    allowInput.value = caps.domain_allowlist || '';
    allowInput.placeholder = 'Limit to sites (e.g. github.com, *.linear.app)';
    allowInput.setAttribute('aria-label', `Allowed domains for ${c.client_name || 'agent'}`);
    allowInput.spellcheck = false;
    const saveAllow = () => {
      const nextVal = allowInput.value.trim();
      if (nextVal !== (caps.domain_allowlist || '')) {
        toggleCapability(c.agent_id, 'domain_allowlist', nextVal);
      }
    };
    allowInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        saveAllow();
      }
    });
    allowInput.addEventListener('blur', saveAllow);
    ctrl.append(allowInput);
    row.append(ctrl);

    return row;
  });

  list.replaceChildren(...rows);
  const empty = $('clients-empty');
  empty.hidden = rows.length > 0;
  if (rows.length === 0) {
    const enabled = snap.agent_enabled === true;
    $('clients-empty-title').textContent = enabled ? 'No AI app connected yet' : 'AI Agents are off';
    $('clients-empty-sub').textContent = enabled
      ? 'Connect Claude, Cursor, Codex, or Gemini in Overview to manage live sessions here.'
      : 'Turn on the switch in the header, then connect an AI app in one click.';
    $('empty-connect-btn').textContent = enabled ? 'Connect an AI' : 'Turn On Agents';
  }
}

function formatTime(raw) {
  if (!raw) return '—';
  const d = new Date(raw);
  if (Number.isNaN(d.getTime())) return raw;
  return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
}

function renderLog() {
  const q = $('filter').value.trim().toLowerCase();
  const entries = q
    ? log.filter((e) =>
      ['time', 'agent_id', 'tool', 'tab', 'address', 'outcome']
        .some((k) => String(e[k] ?? '').toLowerCase().includes(q)) ||
      friendlyTool(e.tool).toLowerCase().includes(q))
    : log;

  const rows = entries.map((e) => {
    const li = el('li', 'ag-feed-row');
    const time = el('span', 'ag-feed-time num', formatTime(e.time));
    if (e.time) time.title = e.time;
    const tool = el('span', 'ag-feed-tool', friendlyTool(e.tool));
    if (e.tool) tool.title = e.tool + (e.tab ? ` · tab ${e.tab}` : '');
    const addr = el('span', 'ag-feed-addr', friendlyAddress(e.address));
    if (e.address) addr.title = e.address;
    const ok = !e.outcome || e.outcome === 'ok';
    const rawOut = String(e.outcome || 'ok');
    const prettyOut = ok ? 'Done' : rawOut.charAt(0).toUpperCase() + rawOut.slice(1).replace(/_/g, ' ');
    const outcome = el('span', 'ag-outcome', prettyOut);
    outcome.dataset.ok = String(ok);
    li.append(time, tool, addr, outcome);
    return li;
  });

  $('log-body').replaceChildren(...rows);
  const empty = $('log-empty');
  empty.hidden = rows.length > 0;
  empty.textContent = log.length
    ? 'No activity matches that filter.'
    : 'Nothing yet. Actions taken by connected agents appear here in real time.';
  $('log-count').textContent = log.length
    ? `${q ? `${rows.length} of ` : ''}${log.length} ${log.length === 1 ? 'event' : 'events'} (keeps latest 100)`
    : 'Local audit log rotated automatically at 1 MiB.';
}

// ---- Backend actions --------------------------------------------------------
function save(key, value) {
  if (!snap) return;
  const before = snap[key];
  snap = { ...snap, [key]: value };
  render();
  if (!live) {
    showToast('Preview only');
    return;
  }
  send('ass.setSettings', { [key]: value }).then(
    (next) => {
      snap = next;
      render();
      if (next[key] !== value) failed('Not saved', 'the browser kept the old value');
      else showToast(key === 'agent_enabled' ? (value ? 'AI Agents turned on' : 'AI Agents turned off') : 'Saved');
    },
    (reason) => {
      snap = { ...snap, [key]: before };
      render();
      failed('Not saved', reason);
    },
  );
}

function toggleSpaceAllowed(spaceId, nextAllow) {
  if (!snap || !Array.isArray(snap.agent_spaces)) return;
  const sp = snap.agent_spaces.find((s) => s.id === spaceId);
  if (!sp) return;
  const prev = Boolean(sp.allowAgents);
  sp.allowAgents = nextAllow;
  renderSpaces();
  if (!live) {
    showToast('Preview only');
    return;
  }
  send('ass.setSpaceAllowAgents', { space_id: spaceId, allow_agents: nextAllow }).then(
    (next) => {
      snap = next;
      render();
      showToast(nextAllow ? `Agents allowed in ${sp.name}` : `${sp.name} sealed`);
    },
    (reason) => {
      sp.allowAgents = prev;
      renderSpaces();
      failed('Not saved', reason);
    },
  );
}

function openAgentSpace() {
  if (!live) {
    showToast('Preview: opens Agent Space');
    return;
  }
  chrome.send('ass.openAgentSpace', []);
}

function toggleCapability(agentId, key, nextVal) {
  if (!snap || !Array.isArray(snap.connections)) return;
  const conn = snap.connections.find((c) => String(c.agent_id) === String(agentId));
  if (!conn) return;
  const prevCaps = { spaces: true, knowledge: false, handoff: true, domain_allowlist: '', ...(conn.capabilities || {}) };
  const nextCaps = { ...prevCaps, [key]: nextVal };
  conn.capabilities = nextCaps;
  render();
  if (!live) {
    showToast('Preview only');
    return;
  }
  send('ass.setAgentCapabilities', { agent_id: String(agentId), ...nextCaps }).then(
    (next) => {
      snap = next;
      render();
      showToast('Permissions saved');
    },
    (reason) => {
      conn.capabilities = prevCaps;
      render();
      failed('Not saved', reason);
    },
  );
}

function togglePaused(agentId, nextPaused) {
  if (!snap || !Array.isArray(snap.connections)) return;
  const conn = snap.connections.find((c) => String(c.agent_id) === String(agentId));
  if (!conn) return;
  const prev = Boolean(conn.paused);
  conn.paused = nextPaused;
  render();
  if (!live) {
    showToast('Preview only');
    return;
  }
  send('ass.setAgentPaused', { agent_id: String(agentId), paused: nextPaused }).then(
    (next) => {
      snap = next;
      render();
      showToast(nextPaused ? 'Agent paused' : 'Agent resumed');
    },
    (reason) => {
      conn.paused = prev;
      render();
      failed('Not updated', reason);
    },
  );
}

function stopAll() {
  if (!live) return;
  send('ass.stopAllAgents').then(
    (next) => {
      snap = next;
      render();
      showToast('All agents stopped');
    },
    (reason) => failed('Not stopped', reason),
  );
}

let configuringClient = false;
function connectApp(clientId) {
  if (configuringClient) return;
  const name = CLIENT_LABELS[clientId] || clientId;
  if (!live) {
    if (configuredClients.has(clientId)) configuredClients.delete(clientId);
    else configuredClients.add(clientId);
    render();
    showToast(configuredClients.has(clientId) ? `Preview: connected ${name}` : `Preview: disconnected ${name}`);
    return;
  }
  configuringClient = true;
  showToast(`Connecting ${name}…`, 4000);
  send('ass.configureAgentClient', { client: clientId, command: resolvedCliCommand() }).then(
    (res) => {
      configuringClient = false;
      if (res && res.ok) {
        configuredClients.add(clientId);
        render();
        showToast(`Connected ${name}. Restart ${name} to use Ass.`, 3400);
      } else {
        failed('Could not connect', (res && res.error) || 'config write failed');
      }
    },
    (reason) => {
      configuringClient = false;
      failed('Could not connect', reason);
    },
  );
}

let installingCli = false;
function installCli() {
  if (installingCli) return;
  if (!live) {
    cliInfo = { ...cliInfo, installed: true, in_path: true };
    renderCliStatus();
    showToast('Preview: installed ~/.local/bin/ass');
    return;
  }
  installingCli = true;
  showToast('Installing ass CLI…', 4000);
  send('ass.installAgentCli').then(
    (res) => {
      installingCli = false;
      if (res && typeof res === 'object') cliInfo = { ...cliInfo, ...res };
      renderCliStatus();
      if (res && res.ok) showToast(`Installed at ${cliInfo.link_path || '~/.local/bin/ass'}`);
      else failed('CLI install failed', (res && res.error) || 'unknown error');
    },
    (reason) => {
      installingCli = false;
      failed('CLI install failed', reason);
    },
  );
}

function renderCliStatus() {
  const label = $('cli-install-label');
  if (label) label.textContent = cliInfo.installed ? 'ass CLI installed' : 'Install ass CLI';
  const cmd = resolvedCliCommand();
  const shellCmd = resolvedShellCli();
  $('code-claude-code').textContent = `claude mcp add ass -- ${shellCmd} mcp`;
  $('code-serve').textContent = `${cmd} serve --port 0`;
  $('code-mcp-json').textContent = JSON.stringify(
    { mcpServers: { ass: { command: cmd, args: ['mcp'] } } },
    null,
    2,
  );
}

function refreshCliStatus() {
  if (!live) {
    renderCliStatus();
    return;
  }
  send('ass.getAgentCliStatus').then(
    (info) => {
      if (info && typeof info === 'object') cliInfo = { ...cliInfo, ...info };
      renderCliStatus();
    },
    () => renderCliStatus(),
  );
}

function refreshLog() {
  if (!live) return;
  send('ass.getAgentAuditLog').then(
    (entries) => {
      log = Array.isArray(entries) ? entries : [];
      renderLog();
    },
    (reason) => failed('Log not read', reason),
  );
}

function copyText(text) {
  if (!navigator.clipboard || !navigator.clipboard.writeText) {
    showToast('Clipboard unavailable');
    return;
  }
  navigator.clipboard.writeText(text).then(
    () => showToast('Copied to clipboard'),
    () => showToast('Clipboard unavailable'),
  );
}

// ---- Wire DOM events --------------------------------------------------------
$('master').addEventListener('click', () => {
  if (snap) save('agent_enabled', snap.agent_enabled !== true);
});
$('stop-all').addEventListener('click', stopAll);
$('stop-all-live').addEventListener('click', stopAll);
$('install-cli').addEventListener('click', installCli);

$('pause-all-btn').addEventListener('click', () => {
  if (!live) return;
  const nextPaused = $('pause-all-btn').dataset.paused !== 'true';
  send('ass.setAllAgentsPaused', { paused: nextPaused }).then(
    (next) => {
      snap = next;
      render();
      showToast(nextPaused ? 'All agents paused' : 'All agents resumed');
    },
    (reason) => failed('Not updated', reason),
  );
});

for (const appBtn of $$('.ag-app')) {
  appBtn.addEventListener('click', () => connectApp(appBtn.dataset.client));
}

for (const btn of $$('[data-scope-val]')) {
  btn.addEventListener('click', () => save('agent_scope', btn.dataset.scopeVal));
}

for (const btn of $$('[data-action]')) {
  btn.addEventListener('click', () => {
    const act = btn.dataset.action;
    if (act === 'open-agent-space') openAgentSpace();
    else if (act === 'jump-spaces') selectPane('spaces', { focus: true });
    else if (act === 'jump-live') selectPane('live', { focus: true });
    else if (act === 'install-cli') installCli();
  });
}

$('empty-connect-btn').addEventListener('click', () => {
  if (snap && !snap.agent_enabled) save('agent_enabled', true);
  else selectPane('overview', { focus: true });
});

for (const btn of $$('[data-copy-cmd]')) {
  btn.addEventListener('click', () => {
    const cmd = resolvedCliCommand();
    const kind = btn.dataset.copyCmd;
    if (kind === 'worker-start') copyText(`${cmd} worker start research`);
    else if (kind === 'replay') copyText(`${cmd} record 1 recipe.json && ${cmd} replay recipe.json`);
    else if (kind === 'serve') copyText(`${cmd} serve --port 0`);
  });
}

for (const btn of $$('[data-copy-el]')) {
  btn.addEventListener('click', () => {
    const node = $(btn.dataset.copyEl);
    if (node) copyText(node.textContent);
  });
}

// Interactive replay preview
let replayTimer = 0;
$('btn-demo-replay').addEventListener('click', () => {
  const steps = $$('#vis-replay .vis-step');
  clearInterval(replayTimer);
  let idx = 0;
  const paint = () => {
    steps.forEach((s, i) => {
      s.classList.toggle('is-done', i < idx);
      s.classList.toggle('is-now', i === idx);
    });
  };
  paint();
  replayTimer = setInterval(() => {
    idx += 1;
    if (idx >= steps.length) {
      steps.forEach((s) => {
        s.classList.add('is-done');
        s.classList.remove('is-now');
      });
      clearInterval(replayTimer);
      showToast('Replayed 4 steps in 0.4s (0 tokens)');
      return;
    }
    paint();
  }, 420);
});

// Interactive 500ms HITL guard preview
$('btn-test-guard').addEventListener('click', () => {
  const guard = $('vis-guard');
  const timer = $('guard-timer');
  guard.classList.add('is-arming');
  timer.textContent = 'Arming · 500ms…';
  setTimeout(() => {
    guard.classList.remove('is-arming');
    timer.textContent = 'Armed · 500ms guard';
  }, 500);
});
$('guard-cancel').addEventListener('click', () => showToast('Action cancelled — page untouched'));
$('guard-allow').addEventListener('click', () => showToast('Allowed once for checkout.stripe.com'));

$('filter').addEventListener('input', renderLog);
$('refresh').addEventListener('click', refreshLog);

// ---- Start ------------------------------------------------------------------
assTheme.addWebUIListener('ass-theme-changed', (t) => assTheme.apply(t));
assTheme.addWebUIListener('ass-settings-changed', (next) => {
  snap = next;
  render();
});

const params = new URLSearchParams(location.search);
const initialTab = params.get('tab') || location.hash.slice(1) || 'overview';
const initialCap = params.get('cap');
if (initialCap) selectCapability(initialCap, false);
selectPane(initialTab, { hash: false });
refreshCliStatus();
requestAnimationFrame(() => {
  positionSegThumb(segNav.querySelector('[aria-selected="true"]'));
  requestAnimationFrame(() => document.documentElement.classList.remove('is-booting'));
});

if (live) {
  send('ass.getTheme').then((t) => assTheme.apply(t), () => {});
  send('ass.getSettings').then(
    (s) => {
      snap = s;
      render();
    },
    (reason) => failed('Could not load', reason),
  );
} else {
  const sampleSpaces = [
    { id: 'agent', name: 'Agent Space', isAgentSpace: true, allowAgents: true },
    { id: 'personal', name: 'Personal', isAgentSpace: false, allowAgents: false },
    { id: 'work', name: 'Work', isAgentSpace: false, allowAgents: true },
  ];
  configuredClients.add('claude-desktop');
  configuredClients.add('cursor');
  snap = {
    agent_enabled: true,
    agent_scope: 'localhost',
    agent_spaces: sampleSpaces,
    connections: [
      {
        agent_id: '1',
        client_name: 'Claude Desktop',
        peer_program: 'ass',
        peer_pid: 4242,
        approved: true,
        pending_approval: false,
        paused: false,
        capabilities: { spaces: true, knowledge: false, handoff: true, domain_allowlist: 'github.com, *.linear.app' },
      },
      {
        agent_id: '2',
        client_name: 'Cursor',
        peer_program: 'cursor-agent',
        peer_pid: 8810,
        approved: true,
        pending_approval: false,
        paused: true,
        capabilities: { spaces: true, knowledge: true, handoff: false, domain_allowlist: '' },
      },
    ],
    audit_log: [
      { time: '2026-12-05T14:21:08Z', agent_id: '1', tool: 'tab_click', tab: 4, address: 'https://checkout.stripe.com/pay', outcome: 'denied' },
      { time: '2026-12-05T14:20:54Z', agent_id: '1', tool: 'tab_split', tab: 4, address: 'https://linear.app/ass/sprint-14', outcome: 'ok' },
      { time: '2026-12-05T14:18:12Z', agent_id: '1', tool: 'space_handoff', tab: 2, address: 'https://github.com/unrlzd', outcome: 'ok' },
    ],
  };
  render();
}
