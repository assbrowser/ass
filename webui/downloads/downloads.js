// ass://downloads — Downloads.
//
// Registered messages on this page: ass.getTheme, ass.downloads.list, and
// ass.downloads.open / reveal / pause / resume / cancel / remove {id} and
// ass.downloads.clearCompleted; each answers with a fresh {items} snapshot.
// ass.closeSelf takes no reply. Listeners: 'ass-theme-changed',
// 'ass-downloads-changed' ({items}).
//
// Opened outside ass (no chrome.send) it shows sample downloads; ?empty=1
// shows the empty state, ?q=… a filter and ?tone=light|dark picks the tone.

(() => {
  'use strict';

  const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
  const params = new URLSearchParams(location.search);
  const $ = (id) => document.getElementById(id);
  const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
  const SVG_NS = 'http://www.w3.org/2000/svg';
  const CONFIRM_MS = 4000;
  const PAGE_SIZE = 100;
  const SEVEN_DAYS_MS = 7 * 24 * 60 * 60 * 1000;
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
    if (tone === 'light' || tone === 'dark') assTheme.apply({ ...assTheme.DEFAULT, tone });
  }

  const el = (tag, className, text) => {
    const n = document.createElement(tag);
    if (className) n.className = className;
    if (text !== undefined) n.textContent = text;
    return n;
  };

  const fileIcon = () => window.assIcons.create('file');
  const warnIcon = () => window.assIcons.create('triangle-alert');

  // ---- Sample data for the standalone preview --------------------------------
  const MB = 1e6;
  const NOW = Date.now();
  const MIN_MS = 60000;
  const DAY_MS = 86400000;
  const SAMPLES = [
    { id: 1, filename: 'Docker.dmg', url: 'https://desktop.docker.com/mac/main/arm64/Docker.dmg', mimeType: 'application/x-apple-diskimage', state: 'in_progress', receivedBytes: 4.2 * MB, totalBytes: 84.2 * MB, speedBytesPerSec: 1.4 * MB, timeLabel: '5:21 AM', dateLabel: 'Today', startTimeMs: NOW - 2 * MIN_MS },
    { id: 2, filename: 'chromium-src-snapshot.tar.gz', url: 'https://storage.googleapis.com/chromium-browser-snapshots/src.tar.gz', mimeType: 'application/gzip', state: 'in_progress', receivedBytes: 312 * MB, totalBytes: 0, speedBytesPerSec: 6.8 * MB, timeLabel: '5:20 AM', dateLabel: 'Today', startTimeMs: NOW - 5 * MIN_MS },
    { id: 3, filename: 'design-assets-v4.zip', url: 'https://www.figma.com/exports/design-assets-v4.zip', mimeType: 'application/zip', state: 'paused', receivedBytes: 38.5 * MB, totalBytes: 121 * MB, canResume: true, timeLabel: '5:12 AM', dateLabel: 'Today', startTimeMs: NOW - 15 * MIN_MS },
    { id: 4, filename: 'Rust Programming Language (2nd ed).pdf', url: 'https://doc.rust-lang.org/book/book.pdf', mimeType: 'application/pdf', state: 'complete', receivedBytes: 6.3 * MB, totalBytes: 6.3 * MB, timeLabel: '5:18 AM', dateLabel: 'Today', startTimeMs: NOW - 30 * MIN_MS },
    { id: 5, filename: 'screenshot-dark-2x.png', url: 'https://github.com/ass-browser/ass/raw/main/design/screenshot-dark-2x.png', mimeType: 'image/png', state: 'complete', receivedBytes: 842000, totalBytes: 842000, timeLabel: '4:02 AM', dateLabel: 'Today', startTimeMs: NOW - 90 * MIN_MS },
    { id: 6, filename: 'installer-helper.pkg', url: 'http://files.example-mirror.net/installer-helper.pkg', mimeType: 'application/octet-stream', state: 'complete', receivedBytes: 2.1 * MB, totalBytes: 2.1 * MB, isDangerous: true, dangerLabel: 'This file may harm your Mac', timeLabel: '3:47 AM', dateLabel: 'Today', startTimeMs: NOW - 120 * MIN_MS },
    { id: 7, filename: 'quarterly-report.xlsx', url: 'https://drive.example.com/files/quarterly-report.xlsx', mimeType: 'application/vnd.ms-excel', state: 'complete', receivedBytes: 214000, totalBytes: 214000, fileExternallyRemoved: true, timeLabel: '9:15 PM', dateLabel: 'Yesterday', startTimeMs: NOW - DAY_MS },
    { id: 8, filename: 'node-v24.1.0.pkg', url: 'https://nodejs.org/dist/v24.1.0/node-v24.1.0.pkg', mimeType: 'application/octet-stream', state: 'interrupted', receivedBytes: 41 * MB, totalBytes: 76 * MB, canResume: true, interruptReason: 'Network error', timeLabel: '7:30 PM', dateLabel: 'Yesterday', startTimeMs: NOW - DAY_MS - 3600000 },
    { id: 9, filename: 'ubuntu-26.04-desktop-arm64.iso', url: 'https://releases.ubuntu.com/26.04/ubuntu-26.04-desktop-arm64.iso', mimeType: 'application/x-iso9660-image', state: 'cancelled', receivedBytes: 120 * MB, totalBytes: 5800 * MB, timeLabel: '10 days ago', dateLabel: '10 days ago', startTimeMs: NOW - 10 * DAY_MS },
  ].map((d) => ({
    guid: 'sample-' + d.id,
    host: new URL(d.url).hostname.replace(/^www\./, ''),
    percent: d.totalBytes > 0 ? Math.round((d.receivedBytes / d.totalBytes) * 100) : -1,
    speedBytesPerSec: 0,
    fileExternallyRemoved: false,
    canOpen: d.state === 'complete',
    canShowInFolder: d.state === 'complete',
    canResume: false,
    isDangerous: false,
    isInsecure: false,
    dangerLabel: '',
    interruptReason: '',
    ...d,
  }));

  // ---- State -----------------------------------------------------------------
  let items = [];
  let view = 'all';
  let loaded = false;
  let seq = 0;
  let applied = 0;
  let clearTimer = 0;
  let visibleLimit = PAGE_SIZE;
  const busyIds = new Set();
  const cards = new Map(); // key -> card parts

  const str = (v, fallback = '') => (typeof v === 'string' ? v : fallback);
  const num = (v) => (Number.isFinite(v) ? v : 0);
  const STATES = ['in_progress', 'paused', 'complete', 'cancelled', 'interrupted'];
  const keyOf = (d) => String(d.id);

  function normalize(snapshot) {
    const raw = snapshot && Array.isArray(snapshot.items) ? snapshot.items : null;
    if (!raw) return null;
    return raw
      .filter((d) => d && (typeof d.id === 'number' || typeof d.id === 'string') && STATES.includes(d.state))
      .map((d) => ({
        id: d.id,
        filename: str(d.filename) || 'Untitled download',
        url: str(d.url),
        host: str(d.host),
        state: d.state,
        receivedBytes: Math.max(0, num(d.receivedBytes)),
        totalBytes: Math.max(0, num(d.totalBytes)),
        percent: Number.isFinite(d.percent) ? d.percent : -1,
        speedBytesPerSec: Math.max(0, num(d.speedBytesPerSec)),
        startTimeMs: num(d.startTimeMs),
        timeLabel: str(d.timeLabel),
        dateLabel: str(d.dateLabel),
        fileExternallyRemoved: d.fileExternallyRemoved === true,
        canOpen: d.canOpen === true,
        canShowInFolder: d.canShowInFolder === true,
        canResume: d.canResume === true,
        isDangerous: d.isDangerous === true,
        isInsecure: d.isInsecure === true,
        dangerLabel: str(d.dangerLabel),
        interruptReason: str(d.interruptReason),
      }))
      .sort((a, b) => b.startTimeMs - a.startTimeMs);
  }

  // ---- Rules for each action (as the browser grants them) -----------------------
  const isActive = (d) => d.state === 'in_progress' || d.state === 'paused';
  const canOpenFile = (d) =>
    d.state === 'complete' && d.canOpen && !d.fileExternallyRemoved && !d.isDangerous && !d.isInsecure;
  const canReveal = (d) => d.state === 'complete' && d.canShowInFolder && !d.fileExternallyRemoved && !d.isDangerous;
  const ACTIONS = [
    { key: 'open', label: 'Open', primary: true, show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: canOpenFile },
    { key: 'reveal', label: 'Reveal in Finder', show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: canReveal },
    { key: 'pause', label: 'Pause', show: (d) => d.state === 'in_progress', enabled: () => true },
    { key: 'resume', label: 'Resume', primary: true, show: (d) => (d.state === 'paused' || d.state === 'interrupted') && d.canResume, enabled: () => true },
    { key: 'cancel', label: 'Cancel', show: isActive, enabled: () => true },
  ];

  // ---- Formatting ----------------------------------------------------------------
  function bytes(n) {
    const safe = Number.isFinite(n) ? Math.max(0, n) : 0;
    if (safe < 1000) return fmtNum(Math.round(safe)) + ' B';
    const units = ['KB', 'MB', 'GB', 'TB'];
    let v = safe;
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
    if (Date.now() - d.startTimeMs > SEVEN_DAYS_MS) return fmtDate(d.startTimeMs);
    return [d.dateLabel, d.timeLabel].filter((s, i, a) => s && a.indexOf(s) === i).join(' ');
  };

  function metaOf(d) {
    if (d.isDangerous || d.isInsecure) {
      return d.dangerLabel || (d.isDangerous ? 'This file may be harmful' : 'Downloaded over an insecure connection');
    }
    const pct = pctOf(d);
    switch (d.state) {
      case 'in_progress':
        return [sizeOf(d), d.speedBytesPerSec > 0 ? bytes(d.speedBytesPerSec) + '/s' : '', pct >= 0 ? fmtNum(pct) + '%' : '']
          .filter(Boolean)
          .join(' · ');
      case 'paused':
        return ['Paused', sizeOf(d), pct >= 0 ? fmtNum(pct) + '%' : ''].filter(Boolean).join(' · ');
      case 'complete':
        if (d.fileExternallyRemoved) return 'Removed from disk';
        return [bytes(d.totalBytes || d.receivedBytes), d.host, when(d)].filter(Boolean).join(' · ');
      case 'cancelled':
        return ['Cancelled', d.host].filter(Boolean).join(' · ');
      default:
        return [d.interruptReason || 'Failed', d.host].filter(Boolean).join(' · ');
    }
  }

  function badgeText(filename) {
    const dot = filename.lastIndexOf('.');
    if (dot <= 0 || dot === filename.length - 1) return '';
    const ext = filename.slice(dot + 1);
    return /^[a-z0-9]{1,4}$/i.test(ext) ? ext.toUpperCase() : '';
  }

  // ---- Status chip ---------------------------------------------------------------------
  const status = $('status');
  let statusTimer = 0;
  function setStatus(state, text) {
    clearTimeout(statusTimer);
    status.hidden = false;
    status.dataset.state = state;
    status.textContent = text;
    status.title = text;
    if (state !== 'error') statusTimer = setTimeout(() => (status.hidden = true), 1800);
  }
  const failed = (what, reason) => setStatus('error', what + ': ' + String(reason));

  // ---- Cards ---------------------------------------------------------------------------
  function createCard(key) {
    const root = el('article', 'dl-card');
    root.setAttribute('role', 'listitem');

    const badge = el('span', 'dl-badge');
    badge.setAttribute('aria-hidden', 'true');

    const body = el('div', 'dl-body');
    const name = el('button', 'dl-name');
    name.type = 'button';
    name.setAttribute('dir', 'auto');
    const nameStart = el('span', 'dl-name-start');
    const nameEnd = el('span', 'dl-name-end');
    name.append(nameStart, nameEnd);
    const meta = el('div', 'dl-meta');
    const metaIco = warnIcon();
    const metaText = el('span', 'dl-meta-text num');
    metaText.setAttribute('dir', 'auto');
    meta.append(metaIco, metaText);
    const track = el('div', 'dl-track');
    track.setAttribute('role', 'progressbar');
    track.setAttribute('aria-valuemin', '0');
    track.setAttribute('aria-valuemax', '100');
    const fill = el('span', 'dl-fill');
    track.append(fill);
    body.append(name, meta, track);

    const actions = el('div', 'dl-actions');
    const buttons = {};
    for (const a of ACTIONS) {
      const b = el('button', 'dl-act' + (a.primary ? ' primary' : ''), a.label);
      b.type = 'button';
      b.addEventListener('click', () => act(key, a.key));
      buttons[a.key] = b;
      actions.append(b);
    }
    const remove = el('button', 'icon-btn dl-remove');
    remove.type = 'button';
    remove.title = 'Remove from list';
    remove.append(window.assIcons.create('x', { stroke: 2, trigger: 'parent' }));
    remove.addEventListener('click', () => onRemove(key));
    actions.append(remove);

    let dlDrag = null;
    let dlDraggedUntil = 0;
    const armDrag = (elDrag) => {
      elDrag.addEventListener('pointerdown', (e) => {
        if (e.button !== 0 || !live) return;
        const d = items.find((x) => keyOf(x) === key);
        if (!d || d.state !== 'complete' || d.fileExternallyRemoved || d.isDangerous) return;
        dlDrag = { id: d.id, x: e.clientX, y: e.clientY, sent: false };
      });
      elDrag.addEventListener('pointermove', (e) => {
        if (!dlDrag || dlDrag.sent) return;
        if (Math.hypot(e.clientX - dlDrag.x, e.clientY - dlDrag.y) > 6) {
          dlDrag.sent = true;
          dlDraggedUntil = performance.now() + 450;
          send('ass.downloads.startDrag', { id: dlDrag.id }).catch(() => {});
          dlDrag = null;
        }
      });
      elDrag.addEventListener('pointerup', () => { dlDrag = null; });
      elDrag.addEventListener('pointercancel', () => { dlDrag = null; });
    };
    armDrag(badge);
    armDrag(name);
    name.addEventListener('click', () => {
      if (performance.now() < dlDraggedUntil) return;
      act(key, 'open');
    });

    root.append(badge, body, actions);
    const card = { root, badge, name, nameStart, nameEnd, metaIco, metaText, track, fill, buttons, remove, sig: '' };
    cards.set(key, card);
    return card;
  }

  function cardSig(d, isBusy) {
    return [
      d.state, d.filename, d.url, d.host, d.receivedBytes, d.totalBytes, d.percent,
      d.speedBytesPerSec, d.startTimeMs, d.timeLabel, d.dateLabel,
      d.fileExternallyRemoved, d.canOpen, d.canShowInFolder, d.canResume,
      d.isDangerous, d.isInsecure, d.dangerLabel, d.interruptReason, isBusy,
    ].join('|');
  }

  function updateCard(card, d) {
    const key = keyOf(d);
    const isBusy = busyIds.has(key);
    const nextSig = cardSig(d, isBusy);
    if (card.sig === nextSig) return;
    card.sig = nextSig;

    const danger = d.isDangerous || d.isInsecure;
    card.root.dataset.state = d.state;
    card.root.dataset.danger = String(danger);
    card.root.dataset.gone = String(d.state === 'complete' && d.fileExternallyRemoved);
    card.root.toggleAttribute('aria-busy', isBusy);

    const ext = badgeText(d.filename);
    if (card.badge.dataset.ext !== ext || !card.badge.firstChild) {
      card.badge.dataset.ext = ext;
      card.badge.replaceChildren(ext ? document.createTextNode(ext) : fileIcon());
    }

    const [startPart, endPart] = splitFileName(d.filename);
    card.nameStart.textContent = startPart;
    card.nameEnd.textContent = endPart;
    card.nameEnd.hidden = !endPart;
    card.name.title = d.filename + (d.url ? '\n' + d.url : '');
    card.name.disabled = !canOpenFile(d);
    card.name.setAttribute('aria-label', canOpenFile(d) ? 'Open ' + d.filename : d.filename);

    const metaStr = metaOf(d);
    card.metaIco.toggleAttribute('hidden', !danger); // SVG has no .hidden property
    card.metaText.textContent = metaStr;
    card.metaText.title = metaStr;

    const running = isActive(d);
    card.track.hidden = !running;
    if (running) {
      const pct = pctOf(d);
      card.track.setAttribute('aria-label', d.filename);
      if (pct >= 0) {
        card.track.dataset.indeterminate = 'false';
        card.fill.style.transform = 'scaleX(' + (pct / 100) + ')';
        card.track.setAttribute('aria-valuenow', String(pct));
      } else {
        card.track.dataset.indeterminate = String(d.state === 'in_progress');
        card.fill.style.transform = d.state === 'in_progress' ? '' : 'scaleX(0)';
        card.track.removeAttribute('aria-valuenow');
      }
    }

    // A focused button that this update hides hands the keyboard to the next
    // one shown in the same card (Pause -> Resume).
    const focused = card.root.contains(document.activeElement) ? document.activeElement : null;
    let lost = false;
    for (const a of ACTIONS) {
      const b = card.buttons[a.key];
      const show = a.show(d);
      b.hidden = !show;
      b.disabled = show && !a.enabled(d);
      if (b === focused && (b.hidden || b.disabled)) lost = true;
      b.setAttribute('aria-label', a.label + ' ' + d.filename);
      if (a.key === 'open' && b.disabled) b.title = d.isDangerous ? 'This file may be harmful. It cannot be opened here.' : d.isInsecure ? 'Downloaded over an insecure connection. It cannot be opened here.' : 'This file cannot be opened.';
      else if (a.key === 'reveal' && b.disabled) b.title = 'This file cannot be shown in Finder.';
      else b.removeAttribute('title');
    }
    card.remove.setAttribute('aria-label', 'Remove ' + d.filename + ' from the list');
    if (lost) firstAction(card).focus();
  }

  const firstAction = (card) =>
    ACTIONS.map((a) => card.buttons[a.key]).find((b) => !b.hidden && !b.disabled) || card.remove;

  // ---- Rendering --------------------------------------------------------------------------
  const VIEWS = {
    all: () => true,
    active: isActive,
    completed: (d) => d.state === 'complete',
    stopped: (d) => d.state === 'cancelled' || d.state === 'interrupted',
  };
  const NONE_TEXT = {
    all: 'No download matches the filter.',
    active: 'Nothing is downloading right now.',
    completed: 'No completed downloads.',
    stopped: 'No cancelled or failed downloads.',
  };

  const scrollBox = $('scroll');
  function updateScrollFades() {
    if (!scrollBox) return;
    scrollBox.dataset.canScrollTop = String(scrollBox.scrollTop > 2);
    scrollBox.dataset.canScrollBottom = String(scrollBox.scrollTop + scrollBox.clientHeight < scrollBox.scrollHeight - 2);
  }
  if (scrollBox) {
    scrollBox.addEventListener('scroll', updateScrollFades, { passive: true });
    if (typeof ResizeObserver === 'function') new ResizeObserver(updateScrollFades).observe(scrollBox);
  }

  function render() {
    if (!loaded) return;
    const total = items.length;
    const active = items.filter(isActive).length;
    const count = $('count');
    count.hidden = total === 0;
    count.textContent = active > 0
      ? fmtNum(active) + ' active · ' + fmtNum(total) + ' total'
      : plural(total, 'file', 'files');

    const has = total > 0;
    $('toolbar').hidden = !has;
    $('empty').hidden = has;

    const clearable = items.some((d) => !isActive(d));
    $('clear').disabled = !clearable;
    if (!clearable) disarmClear();

    const counts = Object.fromEntries(Object.entries(VIEWS).map(([k, fn]) => [k, items.filter(fn).length]));
    for (const n of document.querySelectorAll('[data-n]')) n.textContent = fmtNum(counts[n.dataset.n]);
    for (const b of document.querySelectorAll('[data-view]')) {
      b.setAttribute('aria-pressed', String(b.dataset.view === view));
    }

    const q = $('filter').value.trim().toLowerCase();
    const shown = items.filter(
      (d) => VIEWS[view](d) && (!q || [d.filename, d.host, d.url].some((s) => s.toLowerCase().includes(q))),
    );
    const paged = shown.slice(0, visibleLimit);
    const remaining = Math.max(0, shown.length - paged.length);

    const visibleKeys = new Set(paged.map(keyOf));
    for (const [key, card] of cards) {
      if (!visibleKeys.has(key)) {
        card.root.remove();
        cards.delete(key);
      }
    }

    // Keyed, in-place reorder so focus survives a snapshot.
    const list = $('list');
    const nodes = paged.map((d) => {
      const card = cards.get(keyOf(d)) || createCard(keyOf(d));
      updateCard(card, d);
      return card.root;
    });
    nodes.forEach((node, i) => {
      if (list.children[i] !== node) list.insertBefore(node, list.children[i] || null);
    });
    while (list.children.length > nodes.length) list.lastElementChild.remove();

    const moreWrap = $('more-wrap');
    const showMore = $('show-more');
    moreWrap.hidden = remaining === 0;
    if (remaining > 0) {
      const step = Math.min(PAGE_SIZE, remaining);
      showMore.textContent = 'Show ' + fmtNum(step) + ' more (' + fmtNum(remaining) + ' remaining)';
    }

    const none = $('none');
    none.hidden = !has || shown.length > 0;
    none.setAttribute('dir', 'auto');
    none.textContent = q ? 'No download matches “' + $('filter').value.trim() + '”.' : NONE_TEXT[view];
    requestAnimationFrame(updateScrollFades);
  }

  $('show-more').addEventListener('click', () => {
    visibleLimit += PAGE_SIZE;
    render();
  });

  for (const b of document.querySelectorAll('[data-view]')) {
    b.addEventListener('click', () => {
      view = b.dataset.view in VIEWS ? b.dataset.view : 'all';
      visibleLimit = PAGE_SIZE;
      render();
    });
  }
  const filter = $('filter');
  if (params.get('q')) filter.value = params.get('q');
  filter.addEventListener('input', () => {
    visibleLimit = PAGE_SIZE;
    render();
  });

  // ---- Snapshots ------------------------------------------------------------------------------
  function adopt(snapshot, at) {
    const next = normalize(snapshot);
    if (!next) return false;
    if (at < applied) return true; // an older answer than one already shown
    applied = at;
    items = next;
    loaded = true;
    render();
    return true;
  }

  const find = (key) => items.find((d) => keyOf(d) === key);

  // Preview stand-ins for what the browser does.
  const PREVIEW = {
    pause: (d) => ({ ...d, state: 'paused', speedBytesPerSec: 0, canResume: true }),
    resume: (d) => ({ ...d, state: 'in_progress', speedBytesPerSec: 1.2 * MB }),
    cancel: (d) => ({ ...d, state: 'cancelled', speedBytesPerSec: 0, canResume: false }),
  };
  const VERB = {
    open: 'Not opened',
    reveal: 'Not shown in Finder',
    pause: 'Not paused',
    resume: 'Not resumed',
    cancel: 'Not cancelled',
  };

  function act(key, action) {
    const d = find(key);
    const rule = ACTIONS.find((a) => a.key === action);
    if (!d || !rule || !rule.show(d) || !rule.enabled(d)) return;
    if (!live) {
      if (PREVIEW[action]) {
        items = items.map((x) => (keyOf(x) === key ? PREVIEW[action](x) : x));
        render();
      }
      setStatus('preview', action === 'reveal' ? 'Preview only · reveals in Finder' : action === 'open' ? 'Preview only · opens the file' : 'Preview only · not saved');
      return;
    }
    const card = cards.get(key);
    const busy = action !== 'open' && action !== 'reveal';
    if (busy) {
      busyIds.add(key);
      if (card) updateCard(card, d);
    }
    const at = ++seq;
    send('ass.downloads.' + action, { id: d.id }).then(
      (snapshot) => {
        busyIds.delete(key);
        if (!adopt(snapshot, at)) {
          const c = cards.get(key);
          if (c) updateCard(c, find(key) || d);
          failed(VERB[action], 'no answer from the browser');
        } else {
          render();
        }
      },
      (reason) => {
        busyIds.delete(key);
        const c = cards.get(key);
        if (c) updateCard(c, find(key) || d);
        failed(VERB[action], reason);
      },
    );
  }

  // ---- Remove one -----------------------------------------------------------------------------
  function focusAfterRemoval(index) {
    const list = $('list');
    const next = list.children[index] || list.children[index - 1];
    const card = next && [...cards.values()].find((c) => c.root === next);
    if (card) firstAction(card).focus();
    else filter.focus();
  }

  function onRemove(key) {
    const d = find(key);
    if (!d) return;
    const card = cards.get(key);
    const index = card ? [...$('list').children].indexOf(card.root) : -1;
    const hadFocus = card && card.root.contains(document.activeElement);
    const done = () => {
      if (hadFocus) focusAfterRemoval(Math.max(index, 0));
    };
    if (!live) {
      items = items.filter((x) => keyOf(x) !== key);
      render();
      done();
      setStatus('preview', 'Preview only · not removed');
      return;
    }
    busyIds.add(key);
    if (card) updateCard(card, d);
    const at = ++seq;
    send('ass.downloads.remove', { id: d.id }).then(
      (snapshot) => {
        busyIds.delete(key);
        if (!adopt(snapshot, at)) {
          const c = cards.get(key);
          if (c) updateCard(c, find(key) || d);
          failed('Not removed', 'no answer from the browser');
        } else if (find(key)) {
          render();
          failed('Not removed', 'the browser kept it');
        } else {
          render();
          done();
        }
      },
      (reason) => {
        busyIds.delete(key);
        const c = cards.get(key);
        if (c) updateCard(c, find(key) || d);
        failed('Not removed', reason);
      },
    );
  }

  // ---- Clear completed: two clicks, the second within four seconds -------------------------------
  const clear = $('clear');
  function disarmClear() {
    if (!clearTimer) return false;
    clearTimeout(clearTimer);
    clearTimer = 0;
    clear.textContent = 'Clear completed';
    delete clear.dataset.confirm;
    clear.removeAttribute('aria-label');
    return true;
  }
  function armClear() {
    clear.textContent = 'Confirm clear?';
    clear.dataset.confirm = 'true';
    clear.setAttribute('aria-label', 'Confirm clearing completed, cancelled and failed downloads from the list');
    clearTimer = setTimeout(disarmClear, CONFIRM_MS);
  }
  clear.addEventListener('blur', disarmClear);
  clear.addEventListener('click', () => {
    if (clear.disabled) return;
    if (!clearTimer) {
      armClear();
      return;
    }
    disarmClear();
    if (!live) {
      items = items.filter(isActive);
      render();
      setStatus('preview', 'Preview only · not cleared');
      return;
    }
    setStatus('saving', 'Clearing…');
    const at = ++seq;
    send('ass.downloads.clearCompleted').then(
      (snapshot) => {
        if (!adopt(snapshot, at)) failed('Not cleared', 'no answer from the browser');
        else setStatus('saved', 'Cleared from the list');
      },
      (reason) => failed('Not cleared', reason),
    );
  });

  // ---- Closing ------------------------------------------------------------------------------------
  function closeSelf() {
    if (live) chrome.send('ass.closeSelf', []);
  }
  $('close').addEventListener('click', closeSelf);

  addEventListener('keydown', (e) => {
    if (e.key !== 'Escape' || e.isComposing || e.defaultPrevented) return;
    e.preventDefault();
    if (disarmClear()) return;
    if (e.target === filter && filter.value) {
      filter.value = '';
      render();
      return;
    }
    closeSelf();
  });

  // ---- Start ----------------------------------------------------------------------------------------
  assTheme.addWebUIListener('ass-theme-changed', (t) => assTheme.apply(t));
  // A pushed snapshot is the newest state at the moment it arrives.
  assTheme.addWebUIListener('ass-downloads-changed', (snapshot) => adopt(snapshot, ++seq));

  if (live) {
    send('ass.getTheme').then((t) => assTheme.apply(t), () => {});
    const at = ++seq;
    send('ass.downloads.list').then(
      (snapshot) => {
        if (!adopt(snapshot, at)) failed('Could not load', 'no answer from the browser');
      },
      (reason) => failed('Could not load', reason),
    );
  } else {
    items = params.get('empty') === '1' ? [] : normalize({ items: SAMPLES });
    loaded = true;
    render();
  }
})();
