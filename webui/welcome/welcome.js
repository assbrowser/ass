// ass://welcome — First run.
//
// Registered messages on this page: ass.getTheme, ass.setTheme, ass.resetTheme,
// ass.getSettings, ass.setSettings, ass.importBrowser, ass.getInstalledBrowsers,
// ass.finishWelcome, ass.openCommandBar. Once welcome_completed is true every
// write here is refused, and the page sends the person on to the start page.
//
// This page cannot turn agents on: its handler has no agent writes. Choosing
// "Enable local agents" finishes with { open_agents: true }, and the browser
// answers with the AI Agents page, where the switch is.

import { mountDotArtScene } from '../dot-art.js';

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
const START = 'chrome://ass-start/';

if (!live) {
  const tone = new URLSearchParams(location.search).get('tone');
  if (tone === 'light' || tone === 'dark') assTheme.apply({ ...assTheme.DEFAULT, tone });
}

const SCENES = { 1: 'horizon', 2: 'converge', 3: 'shield', 4: 'orbital' };
const LAST = 4;

let step = 1;
let snap = {
  tab_layout: 'sidebar',
  shield_level: 'standard',
  sleep_policy: 'balanced',
  copy_clean_url: true,
  copy_markdown: true,
};
let source = 'fresh';
let agents = 'off';
let locked = false;
let finishing = false;

const note = $('note');
const hintText = note.textContent;
const say = (text) => {
  note.textContent = text;
};

// ---- Art ----------------------------------------------------------------------
const scene = mountDotArtScene($('scene'), {
  scene: 'horizon',
  pattern: assTheme.current.pattern,
  shape: assTheme.current.shape,
  tabLayout: 'sidebar',
  importSource: 'fresh',
  shieldEnabled: true,
  sleepPolicy: 'balanced',
  cleanUrls: true,
  agentState: 'paused',
  trackPointer: true,
});

function updateScene() {
  scene.update({
    scene: SCENES[step],
    pattern: assTheme.current.pattern,
    shape: assTheme.current.shape,
    tabLayout: snap.tab_layout,
    importSource: source,
    shieldEnabled: snap.shield_level !== 'off',
    sleepPolicy: snap.sleep_policy,
    cleanUrls: snap.copy_clean_url === true,
    agentState: agents === 'on' ? 'active' : 'paused',
  });
}

// ---- Steps ----------------------------------------------------------------------
const stepsWrap = document.querySelector('.steps');
const steps = $$('.step');

function go(n, { focus = true } = {}) {
  const nextStep = Math.min(LAST, Math.max(1, n));
  if (stepsWrap) stepsWrap.dataset.dir = nextStep < step ? 'back' : 'forward';
  step = nextStep;
  steps.forEach((s, i) => {
    const num = i + 1;
    const on = num === step;
    s.dataset.active = String(on);
    s.dataset.pos = num < step ? 'before' : num > step ? 'after' : 'active';
    s.inert = !on;
  });
  $$('.bar-seg').forEach((seg, i) => (seg.dataset.on = String(i < step)));
  const progress = $('progress');
  progress.setAttribute('aria-valuenow', String(step));
  progress.setAttribute('aria-valuetext', 'Step ' + step + ' of ' + LAST);
  $('count').textContent = '0' + step + ' / 0' + LAST;
  $('back').disabled = step === 1;
  renderNext();
  say(hintText);
  if (step === 2) loadBrowsers();
  updateScene();
  if (focus) $('h-' + step).focus({ preventScroll: true });
}
for (const h of $$('.step h1')) h.tabIndex = -1;

function renderNext() {
  const next = $('next');
  if (step < LAST) next.textContent = 'Continue';
  else next.textContent = agents === 'on' ? 'Finish and open AI Agents' : 'Finish';
  next.disabled = finishing;
}

$('back').addEventListener('click', () => go(step - 1));
$('next').addEventListener('click', () => (step < LAST ? go(step + 1) : finish(agents === 'on')));
$('skip').addEventListener('click', () => finish(false));

document.addEventListener('keydown', (e) => {
  if (e.metaKey || e.ctrlKey || e.altKey || e.isComposing || e.defaultPrevented) return;
  if (e.target instanceof HTMLInputElement) return;
  if (e.target instanceof Element && e.target.closest('[role="group"], [role="radiogroup"]')) return;
  if (e.key === 'ArrowRight' && step < LAST) {
    e.preventDefault();
    go(step + 1);
  } else if (e.key === 'ArrowLeft' && step > 1) {
    e.preventDefault();
    go(step - 1);
  }
});

// ---- Finishing --------------------------------------------------------------------
function finish(openAgents) {
  if (finishing) return;
  if (!live) {
    say(openAgents ? 'Preview: this would open AI Agents.' : 'Preview: this would open the start page.');
    return;
  }
  if (locked) {
    location.assign(START);
    return;
  }
  finishing = true;
  renderNext();
  $('skip').disabled = true;
  send('ass.finishWelcome', { open_agents: openAgents }).then(
    (res) => {
      location.assign(res && typeof res.redirect === 'string' ? res.redirect : START);
    },
    (reason) => {
      finishing = false;
      $('skip').disabled = false;
      renderNext();
      if (String(reason) === 'welcome already completed') {
        location.assign(START);
        return;
      }
      say('Could not finish: ' + String(reason));
    },
  );
}

// ---- Settings writes ----------------------------------------------------------------
function refused(reason) {
  if (String(reason) === 'welcome already completed') {
    locked = true;
    say('Setup was already finished. Change these in Settings.');
  } else {
    say('Not saved: ' + String(reason));
  }
}

function render() {
  for (const b of $$('#layouts .choice')) {
    b.setAttribute('aria-pressed', String(b.dataset.layout === snap.tab_layout));
  }
  for (const seg of $$('.sh-seg[data-key]')) {
    for (const b of seg.querySelectorAll('button')) {
      b.setAttribute('aria-pressed', String(b.dataset.value === snap[seg.dataset.key]));
    }
  }
  for (const sw of $$('.switch[data-key]')) {
    sw.setAttribute('aria-checked', String(snap[sw.dataset.key] === true));
  }
  updateScene();
}

function save(key, value) {
  const before = snap[key];
  snap = { ...snap, [key]: value };
  render();
  if (!live) return;
  send('ass.setSettings', { [key]: value }).then(
    (next) => {
      snap = next;
      render();
    },
    (reason) => {
      snap = { ...snap, [key]: before };
      render();
      refused(reason);
    },
  );
}

for (const b of $$('#layouts .choice')) {
  b.addEventListener('click', () => save('tab_layout', b.dataset.layout));
}
for (const seg of $$('.sh-seg[data-key]')) {
  for (const b of seg.querySelectorAll('button')) {
    b.addEventListener('click', () => save(seg.dataset.key, b.dataset.value));
  }
}
for (const sw of $$('.switch[data-key]')) {
  sw.addEventListener('click', () => save(sw.dataset.key, snap[sw.dataset.key] !== true));
}

// ---- Theme ------------------------------------------------------------------------------
const wireTheme = (t) => ({
  colors: t.colors ? { ink: t.colors.ink, ground: t.colors.ground } : null,
  pattern: t.pattern,
  shape: t.shape,
  density: t.density,
  radius: t.radius,
});
const themePills = $$('#themes .pill');
for (const b of themePills) {
  const sw = b.querySelector('.sw');
  if (b.dataset.ink) {
    sw.style.setProperty('--sw-ink', b.dataset.ink);
    sw.style.setProperty('--sw-ground', b.dataset.ground);
  }
}

function renderTheme() {
  const c = assTheme.current.colors;
  for (const b of themePills) {
    const on = b.dataset.theme === 'system'
      ? !c
      : !!c && c.ink === b.dataset.ink && c.ground === b.dataset.ground;
    b.setAttribute('aria-pressed', String(on));
  }
  updateScene();
}

const adoptTheme = (t) => {
  if (assTheme.apply(t)) renderTheme();
};

for (const b of themePills) {
  b.addEventListener('click', () => {
    const before = wireTheme(assTheme.current);
    const next = {
      ...before,
      colors: b.dataset.ink ? { ink: b.dataset.ink, ground: b.dataset.ground } : null,
    };
    assTheme.apply({ ...next, muted: undefined });
    renderTheme();
    if (!live) return;
    send('ass.setTheme', next).then(adoptTheme, (reason) => {
      assTheme.apply({ ...before, muted: undefined });
      renderTheme();
      refused(reason);
    });
  });
}

// ---- Import ---------------------------------------------------------------------------
const tiles = $$('.tile');
const importProfilesRow = $('import-profiles-row');
const importProfilesList = $('import-profiles-list');
let browsersLoaded = false;
let detectedProfiles = [];
let selectedProfileDirs = new Set();
let profileQuerySeq = 0;

function renderImportProfiles() {
  if (!importProfilesRow || !importProfilesList) return;
  importProfilesList.textContent = '';
  const show = Boolean(source !== 'fresh' && detectedProfiles.length > 1);
  importProfilesRow.hidden = !show;
  if (!show) return;
  for (const prof of detectedProfiles) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'import-profile-chip';
    btn.dataset.dir = prof.dirName;
    btn.setAttribute('aria-pressed', String(selectedProfileDirs.has(prof.dirName)));
    btn.textContent = prof.displayName || prof.dirName;
    btn.addEventListener('click', () => {
      if (selectedProfileDirs.has(prof.dirName)) {
        if (selectedProfileDirs.size > 1) selectedProfileDirs.delete(prof.dirName);
      } else {
        selectedProfileDirs.add(prof.dirName);
      }
      renderImportProfiles();
    });
    importProfilesList.appendChild(btn);
  }
}

function loadSourceProfiles(src) {
  detectedProfiles = [];
  selectedProfileDirs = new Set();
  renderImportProfiles();
  if (!live || !src || src === 'fresh' || !['chrome', 'brave', 'dia', 'arc', 'edge'].includes(src)) return;
  const seq = ++profileQuerySeq;
  send('ass.import.listProfiles', { source: src }).then((res) => {
    if (seq !== profileQuerySeq || source !== src) return;
    const list = (res && Array.isArray(res.profiles)) ? res.profiles : [];
    detectedProfiles = list;
    selectedProfileDirs = new Set(list.map((p) => p.dirName));
    renderImportProfiles();
  }, () => {});
}

function renderTiles() {
  for (const t of tiles) t.setAttribute('aria-pressed', String(t.dataset.source === source));
  const button = $('import-go');
  const tile = tiles.find((t) => t.dataset.source === source);
  const name = tile ? tile.querySelector('.tile-name').textContent : '';
  button.disabled = source === 'fresh';
  button.textContent = source === 'fresh' ? 'Import' : 'Import from ' + name;
  if (source === 'fresh') {
    $('import-result').textContent = 'Starting fresh. You can import later from Settings.';
  } else {
    $('import-result').textContent = 'Import from ' + name + ' on this Mac.';
  }
  updateScene();
}

function loadBrowsers() {
  if (browsersLoaded) return;
  browsersLoaded = true;
  const show = (found) => {
    for (const t of tiles) {
      if (t.dataset.source === 'fresh') continue;
      const known = found && typeof found[t.dataset.source] === 'boolean';
      const installed = known && found[t.dataset.source];
      t.dataset.installed = String(installed);
      t.disabled = !installed;
      t.querySelector('[data-badge]').textContent = known
        ? installed ? 'Installed' : 'Not installed'
        : 'Unknown';
    }
  };
  if (!live) {
    show(null);
    return;
  }
  send('ass.getInstalledBrowsers').then(show, () => show(null));
}

for (const t of tiles) {
  t.addEventListener('click', () => {
    source = t.dataset.source;
    loadSourceProfiles(source);
    renderTiles();
  });
}

$('import-go').addEventListener('click', () => {
  if (source === 'fresh') return;
  const result = $('import-result');
  if (!live) {
    result.textContent = 'Preview only. Nothing was imported.';
    return;
  }
  const button = $('import-go');
  button.disabled = true;
  result.textContent = 'Working…';
  const payload = { source };
  if (detectedProfiles.length > 1 && selectedProfileDirs.size > 0) {
    payload.profiles = Array.from(selectedProfileDirs);
  }
  send('ass.importBrowser', payload).then(
    (res) => {
      result.textContent = res && res.message ? res.message : 'The browser accepted the request.';
    },
    (reason) => {
      result.textContent = 'Not imported: ' + String(reason);
    },
  ).finally(() => {
    button.disabled = source === 'fresh';
  });
});

// ---- Agents choice ------------------------------------------------------------------------
const agentChoices = $$('#agent-choice .choice');
function renderAgents() {
  for (const b of agentChoices) b.setAttribute('aria-checked', String(b.dataset.agents === agents));
  renderNext();
  updateScene();
}
for (const b of agentChoices) {
  b.addEventListener('click', () => {
    agents = b.dataset.agents;
    renderAgents();
  });
}
$('agent-choice').addEventListener('keydown', (e) => {
  if (!['ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight'].includes(e.key)) return;
  e.preventDefault();
  e.stopPropagation();
  agents = agents === 'on' ? 'off' : 'on';
  renderAgents();
  agentChoices.find((b) => b.dataset.agents === agents).focus();
});

// ---- Start ------------------------------------------------------------------------------
assTheme.addWebUIListener('ass-theme-changed', adoptTheme);
assTheme.addWebUIListener('ass-settings-changed', (next) => {
  snap = next;
  render();
});

go(1, { focus: false });
render();
renderTheme();
renderTiles();
renderAgents();

if (live) {
  send('ass.getTheme').then(adoptTheme, () => {});
  send('ass.getSettings').then(
    (s) => {
      snap = s;
      if (s.welcome_completed === true) {
        locked = true;
        say('Setup was already finished. Change these in Settings.');
      }
      render();
    },
    () => {},
  );
} else {
  say('Preview only. Nothing is saved.');
}
