// ass://agents — AI Agents Control Sheet
//
// Registered messages: ass.getTheme, ass.getSettings, ass.setSettings,
// ass.stopAllAgents, ass.setAgentCapabilities, ass.setAgentPaused,
// ass.setAllAgentsPaused, ass.setSpaceAllowAgents, ass.openAgentSpace,
// ass.getAgentAuditLog, ass.listAgentReplays, ass.saveAgentReplay,
// ass.deleteAgentReplay, ass.runAgentReplay, ass.getAgentCliStatus,
// ass.installAgentCli, ass.configureAgentClient, ass.closeSelf.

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
  replay_run: 'Zero-token replay',
  consequential_action_gate: 'Safety check (HITL)',
  tab_recorded_actions: 'Record actions',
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
let logCleared = false;
let replays = [];
let recordedTabs = [];
const replayProgress = new Map();
const expandedReplays = new Set();
let hitlOnly = false;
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
  if (id === 'live') {
    refreshLog();
    refreshReplays();
  }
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
  if (!logCleared && Array.isArray(snap.audit_log)) {
    log = mergeAuditLogs(snap.audit_log, log);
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

function formatTokens(n) {
  const num = Number(n) || 0;
  if (num >= 1000000) return `${(num / 1000000).toFixed(1)}M`;
  if (num >= 1000) return `${(num / 1000).toFixed(1)}k`;
  return String(Math.round(num));
}

function renderTelemetry() {
  const actionsEl = $('stat-actions');
  const hitlEl = $('stat-hitl');
  const latEl = $('stat-latency');
  const tokEl = $('stat-tokens');
  if (!actionsEl) return;

  let hitlCount = 0;
  let totalTokens = 0;
  const latencies = [];
  for (const e of log) {
    if (e.hitl || e.tool === 'consequential_action_gate' || e.outcome === 'denied') hitlCount += 1;
    const tok = Number(e.tokens_saved) || 0;
    if (tok > 0) totalTokens += tok;
    const lat = Number(e.latency_ms) || 0;
    if (lat > 0) latencies.push(lat);
  }
  latencies.sort((a, b) => a - b);
  const median = latencies.length ? latencies[Math.floor(latencies.length / 2)] : 0;

  actionsEl.textContent = String(log.length);
  if (hitlEl) hitlEl.textContent = String(hitlCount);
  if (latEl) latEl.textContent = median > 0 ? `${median} ms` : '—';
  if (tokEl) tokEl.textContent = formatTokens(totalTokens);
}

function renderLog() {
  renderTelemetry();
  const q = $('filter').value.trim().toLowerCase();
  const entries = log.filter((e) => {
    if (hitlOnly && !(e.hitl || e.tool === 'consequential_action_gate' || e.outcome === 'denied')) {
      return false;
    }
    if (!q) return true;
    return (
      ['time', 'agent_id', 'client', 'domain', 'tool', 'tab', 'address', 'outcome', 'hitl', 'detail']
        .some((k) => String(e[k] ?? '').toLowerCase().includes(q)) ||
      friendlyTool(e.tool).toLowerCase().includes(q)
    );
  });

  const rows = entries.map((e) => {
    const li = el('li', 'ag-feed-row');
    const time = el('span', 'ag-feed-time num', formatTime(e.time));
    if (e.time) time.title = e.time;

    const actionWrap = el('div', 'ag-feed-action');
    const tool = el('span', 'ag-feed-tool', friendlyTool(e.tool));
    if (e.tool) tool.title = e.tool + (e.tab ? ` · tab ${e.tab}` : '');
    actionWrap.append(tool);
    if (e.client) {
      actionWrap.append(el('span', 'ag-feed-client', e.client));
    }

    const siteText = e.detail && e.tool === 'replay_run'
      ? `${e.detail}${e.domain ? ` · ${e.domain}` : ''}`
      : (e.domain || friendlyAddress(e.address));
    const addr = el('span', 'ag-feed-addr', siteText);
    if (e.address) addr.title = e.address;

    const meta = el('div', 'ag-feed-meta num');
    if (e.hitl) {
      const h = String(e.hitl).toLowerCase();
      const label = h.charAt(0).toUpperCase() + h.slice(1);
      const pill = el('span', 'ag-pill-hitl', `HITL ${label}`);
      pill.dataset.decision = h;
      meta.append(pill);
    }
    const lat = Number(e.latency_ms) || 0;
    if (lat > 0) meta.append(el('span', 'ag-pill-meta', `${lat} ms`));
    const tok = Number(e.tokens_saved) || 0;
    if (tok > 0) meta.append(el('span', 'ag-pill-meta', `-${formatTokens(tok)} tok`));

    const ok = !e.outcome || e.outcome === 'ok' || e.outcome === 'approved';
    const rawOut = String(e.outcome || 'ok');
    const prettyOut = ok ? (rawOut === 'approved' ? 'Approved' : 'Done') : rawOut.charAt(0).toUpperCase() + rawOut.slice(1).replace(/_/g, ' ');
    const outcome = el('span', 'ag-outcome', prettyOut);
    outcome.dataset.ok = String(ok);
    li.append(time, actionWrap, addr, meta, outcome);
    return li;
  });

  $('log-body').replaceChildren(...rows);
  const empty = $('log-empty');
  empty.hidden = rows.length > 0;
  empty.textContent = log.length
    ? 'No activity matches that filter.'
    : 'Nothing yet. Actions taken by connected agents appear here in real time.';
  $('log-count').textContent = log.length
    ? `${(q || hitlOnly) ? `${rows.length} of ` : ''}${log.length} ${log.length === 1 ? 'event' : 'events'} · live stream`
    : 'Local audit log rotated automatically at 1 MiB.';
}

function summarizeStepTarget(step) {
  if (!step || typeof step !== 'object') return '—';
  if (step.url) return friendlyAddress(step.url);
  if (step.role && step.name) {
    const base = `${step.role} "${step.name}"`;
    return step.text ? `${base} · "${step.text}"` : base;
  }
  if (step.ref) return step.text ? `${step.ref} · "${step.text}"` : String(step.ref);
  if (step.key) return `key ${step.key}`;
  if (step.direction) return `${step.direction} ${step.amount || 600}px`;
  if (step.seconds) return `${step.seconds}s`;
  return 'active tab';
}

function renderReplays() {
  const recWrap = $('recorded-tabs-wrap');
  const recList = $('recorded-tabs-list');
  if (recWrap && recList) {
    recWrap.hidden = recordedTabs.length === 0;
    recList.replaceChildren(
      ...recordedTabs.map((t) => {
        const row = el('div', 'ag-recorded-row');
        const info = el('div', 'ag-replay-info');
        info.append(
          el('span', 'ag-replay-title', t.title || `Tab ${t.tabId}`),
          el('span', 'ag-replay-meta num', `${friendlyAddress(t.url)} · ${t.stepCount} recorded ${t.stepCount === 1 ? 'step' : 'steps'}`),
        );
        const btn = el('button', 'ag-btn-quiet', 'Save as replay');
        btn.type = 'button';
        btn.addEventListener('click', () => saveRecordedTab(t.tabId, t.title || `tab-${t.tabId}`, btn));
        row.append(info, btn);
        return row;
      }),
    );
  }

  const list = $('replays-list');
  const empty = $('replays-empty');
  const countEl = $('replays-count');
  if (!list || !empty) return;

  if (countEl) {
    countEl.textContent = replays.length
      ? `${replays.length} saved ${replays.length === 1 ? 'recipe' : 'recipes'} · run locally in Agent Space with zero LLM tokens.`
      : 'Run recorded ass record recipes locally inside Agent Space with zero LLM tokens.';
  }

  const cards = replays.map((r) => {
    const id = String(r.id || 'recipe');
    const prog = replayProgress.get(id);
    const running = Boolean(prog && prog.status === 'running');
    const card = el('div', 'ag-replay-card');
    card.setAttribute('role', 'listitem');
    card.dataset.replayId = id;

    const head = el('div', 'ag-replay-head');
    const info = el('div', 'ag-replay-info');
    info.append(el('span', 'ag-replay-title', r.title || id));
    const stepsCount = Number(r.step_count) || (Array.isArray(r.steps) ? r.steps.length : 0);
    const estTok = Number(r.estimated_tokens_saved) || stepsCount * 1400;
    const metaParts = [];
    if (r.domain) metaParts.push(r.domain);
    metaParts.push(`${stepsCount} ${stepsCount === 1 ? 'step' : 'steps'}`);
    metaParts.push(`~${formatTokens(estTok)} tokens saved`);
    info.append(el('span', 'ag-replay-meta num', metaParts.join(' · ')));

    const actions = el('div', 'ag-replay-actions');
    const runBtn = el('button', 'ag-btn-solid');
    runBtn.type = 'button';
    runBtn.disabled = running;
    runBtn.dataset.replayRun = id;
    const playIcon = document.createElement('kubai-icon');
    playIcon.setAttribute('name', 'play');
    playIcon.setAttribute('size', '12');
    runBtn.append(playIcon, document.createTextNode(running ? 'Running…' : 'Run Replay'));
    runBtn.addEventListener('click', () => runSavedReplay(id));

    const expanded = expandedReplays.has(id);
    const stepsBtn = el('button', 'ag-btn-quiet', expanded ? 'Hide steps' : 'Steps');
    stepsBtn.type = 'button';
    stepsBtn.setAttribute('aria-expanded', String(expanded));
    stepsBtn.addEventListener('click', () => {
      if (expandedReplays.has(id)) expandedReplays.delete(id);
      else expandedReplays.add(id);
      renderReplays();
    });

    const delBtn = el('button', 'ag-btn-quiet', 'Delete');
    delBtn.type = 'button';
    delBtn.disabled = running;
    delBtn.addEventListener('click', () => deleteSavedReplay(id));

    actions.append(runBtn, stepsBtn, delBtn);
    head.append(info, actions);
    card.append(head);

    if (prog) {
      const pWrap = el('div', 'ag-replay-progress-wrap');
      const bar = el('div', 'ag-replay-bar');
      const fill = el('div', 'ag-replay-bar-fill');
      const total = Math.max(1, Number(prog.stepCount) || stepsCount || 1);
      const frac = prog.status === 'completed'
        ? 1
        : Math.max(0.08, Math.min(1, ((Number(prog.stepIndex) || 0) + (running ? 0.5 : 0)) / total));
      fill.style.transform = `scaleX(${frac})`;
      bar.append(fill);

      let statusText = prog.message || '';
      if (running) {
        statusText = `Step ${(Number(prog.stepIndex) || 0) + 1} of ${total} · ${prog.action || 'running'}`;
      } else if (prog.status === 'completed') {
        const ms = Number(prog.elapsedMs) || 0;
        const tok = Number(prog.tokensSaved) || estTok;
        statusText = `Completed in ${ms} ms · ${formatTokens(tok)} tokens saved · 0 LLM calls`;
      } else if (prog.status === 'failed') {
        statusText = `Stopped: ${prog.message || prog.error || 'step failed'}`;
      }
      pWrap.append(bar, el('span', 'ag-replay-status num', statusText));
      card.append(pWrap);
    }

    if (expanded && Array.isArray(r.steps)) {
      const ol = el('ol', 'ag-replay-steps');
      r.steps.forEach((step, idx) => {
        const row = el('li', 'ag-replay-step');
        row.append(
          el('span', 'ag-replay-step-idx num', `${idx + 1}.`),
          el('span', 'ag-replay-step-act', step.action || 'step'),
          el('span', 'ag-replay-step-target', summarizeStepTarget(step)),
        );
        ol.append(row);
      });
      card.append(ol);
    }

    return card;
  });

  list.replaceChildren(...cards);
  empty.hidden = cards.length > 0;
}

function refreshReplays() {
  if (!live) {
    renderReplays();
    return;
  }
  send('ass.listAgentReplays').then(
    (res) => {
      if (res && res.ok) {
        replays = Array.isArray(res.replays) ? res.replays : [];
        recordedTabs = Array.isArray(res.recordedTabs) ? res.recordedTabs : [];
        renderReplays();
      }
    },
    () => {},
  );
}

function saveRecordedTab(tabId, title, btn) {
  if (!live) {
    showToast('Preview only');
    return;
  }
  if (btn) btn.disabled = true;
  send('ass.saveAgentReplay', { tabId, title }).then(
    (res) => {
      if (res && res.ok) {
        showToast('Saved replay recipe');
        refreshReplays();
      } else {
        failed('Could not save replay', (res && res.error) || 'invalid recording');
      }
    },
    (err) => failed('Could not save replay', err),
  ).finally(() => {
    if (btn) btn.disabled = false;
  });
}

function deleteSavedReplay(id) {
  if (!live) {
    replays = replays.filter((r) => r.id !== id);
    renderReplays();
    return;
  }
  send('ass.deleteAgentReplay', { id }).then(
    () => {
      replayProgress.delete(id);
      expandedReplays.delete(id);
      showToast('Replay deleted');
      refreshReplays();
    },
    (err) => failed('Delete failed', err),
  );
}

function runSavedReplay(id) {
  if (!live) {
    replayProgress.set(id, { replayId: id, status: 'completed', stepIndex: 3, stepCount: 3, elapsedMs: 184, tokensSaved: 4200 });
    renderReplays();
    showToast('Preview: replay completed (0 tokens)');
    return;
  }
  replayProgress.set(id, { replayId: id, status: 'running', stepIndex: 0, stepCount: 1, action: 'starting' });
  renderReplays();
  send('ass.runAgentReplay', { id }).then(
    (res) => {
      if (res) {
        replayProgress.set(id, {
          replayId: id,
          status: res.ok ? 'completed' : 'failed',
          stepIndex: res.stepIndex ?? 0,
          stepCount: res.stepCount ?? 1,
          elapsedMs: res.elapsedMs ?? 0,
          tokensSaved: res.tokensSaved ?? 0,
          message: res.message || res.error || '',
        });
        renderReplays();
        if (res.ok) showToast(`Replay finished in ${res.elapsedMs || 0} ms · 0 tokens`);
        else failed('Replay stopped', res.error || res.message || 'failed');
      }
      refreshLog();
    },
    (err) => {
      replayProgress.set(id, { replayId: id, status: 'failed', message: String(err) });
      renderReplays();
      failed('Replay failed', err);
    },
  );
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

function auditLogKey(e) {
  if (!e || typeof e !== 'object') return '';
  return `${e.ts || e.time || ''}|${e.tool || ''}|${e.client || ''}|${e.detail || ''}`;
}

function mergeAuditLogs(incoming, current) {
  const nextArr = Array.isArray(incoming) ? incoming : [];
  const curArr = Array.isArray(current) ? current : [];
  const curKeys = new Set(curArr.map(auditLogKey).filter(Boolean));
  const merged = [];
  const seen = new Set();
  const push = (e) => {
    if (!e || typeof e !== 'object') return;
    const k = auditLogKey(e);
    if (!k || seen.has(k)) return;
    seen.add(k);
    merged.push(e);
  };
  const hasOverlap = nextArr.some((e) => {
    const k = auditLogKey(e);
    return Boolean(k && curKeys.has(k));
  });
  if (hasOverlap) {
    for (const e of nextArr) {
      const k = auditLogKey(e);
      if (k && curKeys.has(k)) break;
      push(e);
    }
  }
  for (const e of curArr) push(e);
  for (const e of nextArr) push(e);
  return merged.slice(0, 200);
}

function refreshLog() {
  if (!live) return;
  send('ass.getAgentAuditLog').then(
    (entries) => {
      const nextLog = Array.isArray(entries) ? entries : [];
      if (!logCleared) {
        log = mergeAuditLogs(nextLog, log);
      }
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
const filterHitlBtn = $('filter-hitl');
if (filterHitlBtn) {
  filterHitlBtn.addEventListener('click', () => {
    hitlOnly = !hitlOnly;
    filterHitlBtn.setAttribute('aria-pressed', String(hitlOnly));
    renderLog();
  });
}

const replayImportToggle = $('replay-import-toggle');
const replayImportPanel = $('replay-import-panel');
const replayCancelBtn = $('replay-cancel-btn');
const replaySaveBtn = $('replay-save-btn');
const replayRefreshBtn = $('replay-refresh');
const replayIdInput = $('replay-id-input');
const replayJsonInput = $('replay-json-input');
const replayImportStatus = $('replay-import-status');

if (replayImportToggle && replayImportPanel) {
  replayImportToggle.addEventListener('click', () => {
    replayImportPanel.hidden = !replayImportPanel.hidden;
    if (!replayImportPanel.hidden && replayJsonInput) replayJsonInput.focus();
  });
}
if (replayCancelBtn && replayImportPanel) {
  replayCancelBtn.addEventListener('click', () => {
    replayImportPanel.hidden = true;
    if (replayImportStatus) replayImportStatus.textContent = '';
  });
}
if (replayRefreshBtn) {
  replayRefreshBtn.addEventListener('click', refreshReplays);
}
if (replaySaveBtn && replayJsonInput) {
  replaySaveBtn.addEventListener('click', () => {
    const rawJson = replayJsonInput.value.trim();
    const id = replayIdInput ? replayIdInput.value.trim() : '';
    if (!rawJson) {
      if (replayImportStatus) replayImportStatus.textContent = 'Paste a version 1 replay recipe JSON first.';
      return;
    }
    if (!live) {
      try {
        const parsed = JSON.parse(rawJson);
        const steps = Array.isArray(parsed.steps) ? parsed.steps : [];
        replays.unshift({
          id: id || parsed.id || 'preview-flow',
          title: parsed.title || id || 'Preview Flow',
          domain: '127.0.0.1',
          step_count: steps.length,
          estimated_tokens_saved: steps.length * 1400,
          steps,
        });
        replayImportPanel.hidden = true;
        renderReplays();
      } catch {
        if (replayImportStatus) replayImportStatus.textContent = 'Invalid JSON.';
      }
      return;
    }
    replaySaveBtn.disabled = true;
    send('ass.saveAgentReplay', { id, rawJson }).then(
      (res) => {
        if (res && res.ok) {
          replayJsonInput.value = '';
          if (replayIdInput) replayIdInput.value = '';
          if (replayImportStatus) replayImportStatus.textContent = '';
          replayImportPanel.hidden = true;
          showToast('Replay recipe saved');
          refreshReplays();
        } else if (replayImportStatus) {
          replayImportStatus.textContent = (res && res.error) || 'Could not save recipe.';
        }
      },
      (err) => {
        if (replayImportStatus) replayImportStatus.textContent = String(err);
      },
    ).finally(() => {
      replaySaveBtn.disabled = false;
    });
  });
}

// ---- Start ------------------------------------------------------------------
assTheme.addWebUIListener('ass-theme-changed', (t) => assTheme.apply(t));
assTheme.addWebUIListener('ass-settings-changed', (next) => {
  snap = next;
  render();
});
assTheme.addWebUIListener('ass-agent-activity', (entry) => {
  if (!entry || typeof entry !== 'object') return;
  logCleared = false;
  log = mergeAuditLogs([], [entry, ...log]);
  renderLog();
});
assTheme.addWebUIListener('ass-agent-replay-progress', (ev) => {
  if (!ev || typeof ev !== 'object' || !ev.replayId) return;
  replayProgress.set(String(ev.replayId), ev);
  renderReplays();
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
      { time: '2026-12-05T14:21:08Z', agent_id: '1', client: 'Claude Desktop', tool: 'consequential_action_gate', tab: 4, domain: 'checkout.stripe.com', address: 'https://checkout.stripe.com/pay', hitl: 'denied', latency_ms: 412, outcome: 'denied' },
      { time: '2026-12-05T14:20:54Z', agent_id: '1', client: 'Claude Desktop', tool: 'tab_snapshot', tab: 4, domain: 'linear.app', address: 'https://linear.app/ass/sprint-14', latency_ms: 28, tokens_saved: 4180, outcome: 'ok' },
      { time: '2026-12-05T14:18:12Z', agent_id: '1', client: 'Zero-Token Replay · Daily Standup', tool: 'replay_run', tab: 2, domain: 'github.com', address: 'https://github.com/unrlzd', latency_ms: 196, tokens_saved: 4200, detail: 'Daily Standup', outcome: 'ok' },
    ],
  };
  replays = [
    {
      id: 'daily-standup',
      title: 'Daily Standup Triage',
      domain: 'linear.app',
      step_count: 3,
      estimated_tokens_saved: 4200,
      steps: [
        { action: 'open', url: 'https://linear.app/ass/sprint-14' },
        { action: 'wait', seconds: 2 },
        { action: 'snap' },
      ],
    },
  ];
  render();
  renderReplays();
}
