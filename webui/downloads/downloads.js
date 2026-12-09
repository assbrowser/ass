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

  const RING_R = 17.5;
  const RING_C = +(2 * Math.PI * RING_R).toFixed(2);
  const AUDIO_EXTS = new Set(['mp3', 'wav', 'flac', 'aac', 'm4a', 'ogg', 'opus', 'aiff']);
  const VIDEO_EXTS = new Set(['mp4', 'mov', 'mkv', 'webm', 'avi', 'm4v']);
  const IMAGE_EXTS = new Set(['png', 'jpg', 'jpeg', 'gif', 'webp', 'svg', 'heic', 'avif', 'ico', 'tiff', 'bmp']);
  const ARCHIVE_EXTS = new Set(['zip', 'tar', 'gz', 'tgz', 'bz2', 'xz', '7z', 'rar', 'dmg', 'pkg', 'iso', 'deb', 'rpm']);
  const CODE_EXTS = new Set(['js', 'ts', 'jsx', 'tsx', 'mjs', 'cjs', 'py', 'rs', 'go', 'c', 'cpp', 'h', 'cc', 'css', 'scss', 'html', 'json', 'yaml', 'yml', 'toml', 'xml', 'sh', 'sql', 'swift', 'rb', 'php']);
  const DOC_EXTS = new Set(['pdf', 'doc', 'docx', 'xls', 'xlsx', 'ppt', 'pptx', 'txt', 'md', 'csv', 'rtf', 'pages', 'numbers', 'key', 'epub']);

  const iconSvg = (name, opts) => window.assIcons.create(name || 'file', opts);
  const pauseIcon = () => {
    const s = document.createElementNS(SVG_NS, 'svg');
    s.setAttribute('viewBox', '0 0 24 24');
    s.setAttribute('aria-hidden', 'true');
    const p = document.createElementNS(SVG_NS, 'path');
    p.setAttribute('d', 'M9 6.5V17.5M15 6.5V17.5');
    p.setAttribute('stroke-width', '2');
    s.append(p);
    return s;
  };
  const extOf = (d) => {
    const explicit = str(d.ext).replace(/^\./, '').trim();
    if (/^[a-z0-9]{1,4}$/i.test(explicit)) return explicit.toUpperCase();
    const fn = str(d.filename);
    const dot = fn.lastIndexOf('.');
    if (dot <= 0 || dot >= fn.length - 1) return '';
    const raw = fn.slice(dot + 1);
    return /^[a-z0-9]{1,4}$/i.test(raw) ? raw.toUpperCase() : '';
  };
  const categoryIconFor = (d, danger) => {
    if (danger) return 'triangle-alert';
    const ext = extOf(d).toLowerCase();
    const m = str(d.mimeType).toLowerCase();
    if (m.startsWith('audio/') || AUDIO_EXTS.has(ext)) return 'music';
    if (m.startsWith('video/') || VIDEO_EXTS.has(ext)) return 'play';
    if (m.startsWith('image/') || IMAGE_EXTS.has(ext)) return 'camera';
    if (ARCHIVE_EXTS.has(ext) || m.includes('zip') || m.includes('gzip') || m.includes('tar') || m.includes('diskimage')) return 'layers';
    if (CODE_EXTS.has(ext)) return 'code';
    if (m.startsWith('text/') || m === 'application/pdf' || DOC_EXTS.has(ext)) return 'file-text';
    return 'file';
  };
  const warnIcon = () => window.assIcons.create('triangle-alert');

  // ---- Sample data for the standalone preview --------------------------------
  const MB = 1e6;
  const NOW = Date.now();
  const MIN_MS = 60000;
  const DAY_MS = 86400000;
  const SAMPLES = [
    { id: 1, filename: 'Docker.dmg', url: 'https://desktop.docker.com/mac/main/arm64/Docker.dmg', sourceUrl: 'https://www.docker.com/products/docker-desktop/', mimeType: 'application/x-apple-diskimage', ext: 'dmg', state: 'in_progress', receivedBytes: 4.2 * MB, totalBytes: 84.2 * MB, speedBytesPerSec: 1.4 * MB, timeLabel: '5:21 AM', dateLabel: 'Today', startTimeMs: NOW - 2 * MIN_MS },
    { id: 2, filename: 'chromium-src-snapshot.tar.gz', url: 'https://storage.googleapis.com/chromium-browser-snapshots/src.tar.gz', sourceUrl: 'https://commondatastorage.googleapis.com/chromium-browser-snapshots/', mimeType: 'application/gzip', ext: 'gz', state: 'in_progress', receivedBytes: 312 * MB, totalBytes: 0, speedBytesPerSec: 6.8 * MB, timeLabel: '5:20 AM', dateLabel: 'Today', startTimeMs: NOW - 5 * MIN_MS },
    { id: 3, filename: 'design-assets-v4.zip', url: 'https://www.figma.com/exports/design-assets-v4.zip', sourceUrl: 'https://www.figma.com/', mimeType: 'application/zip', ext: 'zip', state: 'paused', receivedBytes: 38.5 * MB, totalBytes: 121 * MB, canResume: true, timeLabel: '5:12 AM', dateLabel: 'Today', startTimeMs: NOW - 15 * MIN_MS },
    { id: 4, filename: 'Rust Programming Language (2nd ed).pdf', url: 'https://doc.rust-lang.org/book/book.pdf', sourceUrl: 'https://doc.rust-lang.org/book/', mimeType: 'application/pdf', ext: 'pdf', state: 'complete', receivedBytes: 6.3 * MB, totalBytes: 6.3 * MB, timeLabel: '5:18 AM', dateLabel: 'Today', startTimeMs: NOW - 30 * MIN_MS },
    { id: 5, filename: 'ambient-session-mix.mp3', url: 'https://media.example.com/tracks/ambient-session-mix.mp3', sourceUrl: 'https://media.example.com/', mimeType: 'audio/mpeg', ext: 'mp3', state: 'complete', receivedBytes: 9.4 * MB, totalBytes: 9.4 * MB, timeLabel: '4:40 AM', dateLabel: 'Today', startTimeMs: NOW - 60 * MIN_MS },
    { id: 6, filename: 'screenshot-dark-2x.png', url: 'https://github.com/ass-browser/ass/raw/main/design/screenshot-dark-2x.png', sourceUrl: 'https://github.com/ass-browser/ass', mimeType: 'image/png', ext: 'png', state: 'complete', receivedBytes: 842000, totalBytes: 842000, timeLabel: '4:02 AM', dateLabel: 'Today', startTimeMs: NOW - 90 * MIN_MS },
    { id: 7, filename: 'installer-helper.pkg', url: 'http://files.example-mirror.net/installer-helper.pkg', sourceUrl: 'http://files.example-mirror.net/', mimeType: 'application/octet-stream', ext: 'pkg', state: 'complete', receivedBytes: 2.1 * MB, totalBytes: 2.1 * MB, isDangerous: true, dangerLabel: 'This file may harm your Mac', timeLabel: '3:47 AM', dateLabel: 'Today', startTimeMs: NOW - 120 * MIN_MS },
    { id: 8, filename: 'quarterly-report.xlsx', url: 'https://drive.example.com/files/quarterly-report.xlsx', sourceUrl: 'https://drive.example.com/', mimeType: 'application/vnd.ms-excel', ext: 'xlsx', state: 'complete', receivedBytes: 214000, totalBytes: 214000, fileExternallyRemoved: true, exists: false, timeLabel: '9:15 PM', dateLabel: 'Yesterday', startTimeMs: NOW - DAY_MS },
    { id: 9, filename: 'node-v24.1.0.pkg', url: 'https://nodejs.org/dist/v24.1.0/node-v24.1.0.pkg', sourceUrl: 'https://nodejs.org/en/download', mimeType: 'application/octet-stream', ext: 'pkg', state: 'interrupted', receivedBytes: 41 * MB, totalBytes: 76 * MB, canResume: true, interruptReason: 'Network error', timeLabel: '7:30 PM', dateLabel: 'Yesterday', startTimeMs: NOW - DAY_MS - 3600000 },
    { id: 10, filename: 'ubuntu-26.04-desktop-arm64.iso', url: 'https://releases.ubuntu.com/26.04/ubuntu-26.04-desktop-arm64.iso', sourceUrl: 'https://ubuntu.com/download', mimeType: 'application/x-iso9660-image', ext: 'iso', state: 'cancelled', receivedBytes: 120 * MB, totalBytes: 5800 * MB, timeLabel: '10 days ago', dateLabel: '10 days ago', startTimeMs: NOW - 10 * DAY_MS },
  ].map((d) => ({
    guid: 'sample-' + d.id,
    host: new URL(d.url).hostname.replace(/^www\./, ''),
    percent: d.totalBytes > 0 ? Math.round((d.receivedBytes / d.totalBytes) * 100) : -1,
    speedBytesPerSec: 0,
    fileExternallyRemoved: false,
    exists: d.fileExternallyRemoved !== true,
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
  let typeFilter = 'all';
  let loaded = false;
  let hasRenderedOnce = false;
  let lastFilterKey = '';
  let seq = 0;
  let applied = 0;
  let clearTimer = 0;
  let visibleLimit = PAGE_SIZE;
  const busyIds = new Set();
  const cards = new Map(); // key -> card parts
  const prevStates = new Map();
  const justCompletedTimers = new Map();
  let contextCleanup = null;
  let previewMenuCleanup = null;

  const str = (v, fallback = '') => (typeof v === 'string' ? v : fallback);
  const num = (v) => (Number.isFinite(v) ? v : 0);
  const isWeb = (url) => /^https?:\/\//i.test(url);
  const STATES = ['in_progress', 'paused', 'complete', 'cancelled', 'interrupted'];
  const keyOf = (d) => String(d.id);

  function normalize(snapshot) {
    const raw = snapshot && Array.isArray(snapshot.items) ? snapshot.items : null;
    if (!raw) return null;
    return raw
      .filter((d) => d && (typeof d.id === 'number' || typeof d.id === 'string') && STATES.includes(d.state))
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
          receivedBytes: Math.max(0, num(d.receivedBytes)),
          totalBytes: Math.max(0, num(d.totalBytes)),
          percent: Number.isFinite(d.percent) ? d.percent : -1,
          speedBytesPerSec: Math.max(0, num(d.speedBytesPerSec)),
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

  // ---- Rules for each action (as the browser grants them) -----------------------
  const isActive = (d) => d.state === 'in_progress' || d.state === 'paused';
  const canOpenFile = (d) =>
    d.state === 'complete' && d.canOpen && !d.fileExternallyRemoved && !d.isDangerous && !d.isInsecure;
  const canReveal = (d) => d.state === 'complete' && d.canShowInFolder && !d.fileExternallyRemoved && !d.isDangerous;
  const canDragFile = (d) => d.state === 'complete' && !d.fileExternallyRemoved && !d.isDangerous;
  const ACTIONS = [
    { key: 'open', label: 'Open', primary: true, show: () => false, enabled: canOpenFile },
    { key: 'reveal', label: 'Show in Finder', icon: 'folder-open', show: (d) => d.state === 'complete' && !d.fileExternallyRemoved, enabled: canReveal },
    { key: 'pause', label: 'Pause', pause: true, show: (d) => d.state === 'in_progress', enabled: () => true },
    { key: 'resume', label: 'Resume', icon: 'play', primary: true, show: (d) => (d.state === 'paused' || d.state === 'interrupted') && d.canResume, enabled: () => true },
    { key: 'cancel', label: 'Cancel', icon: 'x', show: isActive, enabled: () => true },
    { key: 'deleteFile', label: 'Delete', show: () => false, enabled: (d) => d.state === 'complete' && !d.fileExternallyRemoved },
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
        if (d.fileExternallyRemoved) return 'Moved or deleted';
        return [bytes(d.totalBytes || d.receivedBytes), d.host, when(d)].filter(Boolean).join(' · ');
      case 'cancelled':
        return ['Cancelled', d.host].filter(Boolean).join(' · ');
      default:
        return [d.interruptReason || 'Failed', d.host].filter(Boolean).join(' · ');
    }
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

  function copyDownloadUrl(url) {
    const clip = navigator.clipboard;
    if (!url || !clip || typeof clip.writeText !== 'function') {
      failed('Not copied', 'no clipboard');
      return;
    }
    clip.writeText(url).then(
      () => setStatus('saved', 'Download link copied'),
      (reason) => failed('Not copied', reason && reason.message ? reason.message : reason),
    );
  }

  function clearContextHighlight() {
    if (contextCleanup) {
      contextCleanup();
      contextCleanup = null;
    }
    for (const n of document.querySelectorAll('.dl-card.is-context-open')) {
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
    const key = keyOf(d);
    const entries = [
      { label: 'Open', icon: 'external-link', disabled: !canOpenFile(d), run: () => act(key, 'open') },
      { label: 'Show in Finder', icon: 'folder-open', disabled: !canReveal(d), run: () => act(key, 'reveal') },
      { label: 'Go to Download Page', icon: 'arrow-up-right', disabled: !isWeb(source), run: () => setStatus('preview', 'Preview only · opens ' + source) },
      { label: 'Copy Download Link', icon: 'copy', disabled: !d.url, run: () => copyDownloadUrl(d.url) },
      { sep: true },
      { label: 'Delete', icon: 'trash', disabled: isActive(d) || d.fileExternallyRemoved, run: () => act(key, 'deleteFile') },
      { label: 'Remove from History', icon: 'x', disabled: false, run: () => onRemove(key) },
    ];
    const btns = [];
    for (const item of entries) {
      if (item.sep) {
        const sep = el('div', 'ass-dl-ctx-sep');
        sep.setAttribute('role', 'separator');
        menu.append(sep);
        continue;
      }
      const b = el('button', 'ass-dl-ctx-item');
      b.type = 'button';
      b.setAttribute('role', 'menuitem');
      b.disabled = Boolean(item.disabled);
      b.append(iconSvg(item.icon), el('span', '', item.label));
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

  function openContextMenu(d, cardNode, ev, anchorEl) {
    if (!d) return;
    clearContextHighlight();
    if (cardNode) cardNode.classList.add('is-context-open');

    let x = 0;
    let y = 0;
    let isKeyboard = false;
    if (anchorEl) {
      const rect = anchorEl.getBoundingClientRect();
      x = Math.round(rect.left + rect.width / 2);
      y = Math.round(rect.bottom + 4);
      isKeyboard = ev && ev.type === 'click' ? ev.detail === 0 : true;
    } else if (ev && ev.type === 'keydown') {
      const rect = cardNode.getBoundingClientRect();
      x = Math.round(rect.left + Math.min(rect.width * 0.55, 220));
      y = Math.round(rect.top + rect.height / 2);
      isKeyboard = true;
    } else if (ev) {
      isKeyboard = ev.button !== 2;
      if (ev.clientX === 0 && ev.clientY === 0 && cardNode) {
        const rect = cardNode.getBoundingClientRect();
        x = Math.round(rect.left + Math.min(rect.width * 0.55, 220));
        y = Math.round(rect.top + rect.height / 2);
        isKeyboard = true;
      } else {
        x = Math.round(ev.clientX);
        y = Math.round(ev.clientY);
      }
    }

    if (!live) {
      openPreviewContextMenu(d, x, y, () => {
        if (cardNode) cardNode.classList.remove('is-context-open');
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
    if (scrollBox) scrollBox.addEventListener('scroll', onDismiss, { passive: true, once: true });
    contextCleanup = () => {
      clearTimeout(timer);
      document.removeEventListener('pointerdown', onDismiss, true);
      document.removeEventListener('keydown', onKey, true);
      window.removeEventListener('focus', onFocus);
      if (scrollBox) scrollBox.removeEventListener('scroll', onDismiss);
    };
  }

  function triggerCompletionPulse(key, cardRoot) {
    clearTimeout(justCompletedTimers.get(key));
    if (cardRoot) cardRoot.classList.add('is-just-completed');
    const t = setTimeout(() => {
      justCompletedTimers.delete(key);
      if (cardRoot) cardRoot.classList.remove('is-just-completed');
    }, 920);
    justCompletedTimers.set(key, t);
  }

  // ---- Cards ---------------------------------------------------------------------------
  function createCard(key) {
    const root = el('article', 'dl-card');
    root.setAttribute('role', 'listitem');
    root.tabIndex = 0;

    const badge = el('span', 'dl-badge');
    badge.setAttribute('aria-hidden', 'true');
    const badgeIco = el('span', 'dl-badge-ico');
    const extTag = el('span', 'dl-ext-tag');
    const ringSvg = document.createElementNS(SVG_NS, 'svg');
    ringSvg.setAttribute('class', 'dl-ring');
    ringSvg.setAttribute('viewBox', '0 0 40 40');
    const ringTrack = document.createElementNS(SVG_NS, 'circle');
    ringTrack.setAttribute('class', 'dl-ring-track');
    ringTrack.setAttribute('cx', '20');
    ringTrack.setAttribute('cy', '20');
    ringTrack.setAttribute('r', String(RING_R));
    const ringArc = document.createElementNS(SVG_NS, 'circle');
    ringArc.setAttribute('class', 'dl-ring-arc');
    ringArc.setAttribute('cx', '20');
    ringArc.setAttribute('cy', '20');
    ringArc.setAttribute('r', String(RING_R));
    ringSvg.append(ringTrack, ringArc);
    ringSvg.setAttribute('hidden', '');
    const badgeCheck = el('span', 'dl-check');
    badgeCheck.append(iconSvg('check', { stroke: 2 }));
    badge.append(badgeIco, extTag, ringSvg, badgeCheck);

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
    body.append(name, meta);

    const track = el('div', 'dl-track');
    track.setAttribute('role', 'progressbar');
    track.setAttribute('aria-valuemin', '0');
    track.setAttribute('aria-valuemax', '100');
    const fill = el('span', 'dl-fill');
    track.append(fill);

    const actions = el('div', 'dl-actions');
    const buttons = {};
    for (const a of ACTIONS) {
      if (a.key === 'open' || a.key === 'deleteFile') continue;
      const b = el('button', 'dl-act' + (a.primary ? ' primary' : '') + (a.icon || a.pause ? ' has-ico' : ''));
      b.type = 'button';
      if (a.pause) b.append(pauseIcon());
      else if (a.icon) b.append(iconSvg(a.icon, { stroke: 2, trigger: 'parent' }));
      b.append(document.createTextNode(a.label));
      b.addEventListener('click', (ev) => {
        ev.stopPropagation();
        act(key, a.key);
      });
      buttons[a.key] = b;
      actions.append(b);
    }
    const more = el('button', 'icon-btn dl-more');
    more.type = 'button';
    more.title = 'More actions';
    more.append(iconSvg('more-horizontal', { stroke: 2, trigger: 'parent' }));
    more.addEventListener('click', (ev) => {
      ev.stopPropagation();
      const cur = find(key);
      if (cur) openContextMenu(cur, root, ev, more);
    });
    const removePill = el('button', 'dl-act dl-remove-pill', 'Remove');
    removePill.type = 'button';
    removePill.title = 'Remove from history';
    removePill.addEventListener('click', (ev) => {
      ev.stopPropagation();
      onRemove(key);
    });
    const remove = el('button', 'icon-btn dl-remove');
    remove.type = 'button';
    remove.title = 'Remove from history';
    remove.append(window.assIcons.create('x', { stroke: 2, trigger: 'parent' }));
    remove.addEventListener('click', (ev) => {
      ev.stopPropagation();
      onRemove(key);
    });
    actions.append(removePill, more, remove);

    let dlDrag = null;
    let dlDraggedUntil = 0;
    root.addEventListener('pointerdown', (e) => {
      if (e.button !== 0 || (e.target.closest && e.target.closest('.dl-actions button'))) return;
      const d = find(key);
      if (!d || !canDragFile(d)) return;
      dlDrag = { id: d.id, x: e.clientX, y: e.clientY, sent: false };
    });
    root.addEventListener('pointermove', (e) => {
      if (!dlDrag || dlDrag.sent) return;
      if (Math.hypot(e.clientX - dlDrag.x, e.clientY - dlDrag.y) > 6) {
        dlDrag.sent = true;
        dlDraggedUntil = performance.now() + 450;
        root.classList.add('is-dragging');
        setTimeout(() => root.classList.remove('is-dragging'), 380);
        if (live) send('ass.downloads.startDrag', { id: dlDrag.id }).catch(() => {});
        else setStatus('preview', 'Preview only · drags ' + (find(key)?.filename || 'file'));
        dlDrag = null;
      }
    });
    const stopDrag = () => {
      dlDrag = null;
      root.classList.remove('is-dragging');
    };
    root.addEventListener('pointerup', stopDrag);
    root.addEventListener('pointercancel', stopDrag);

    name.addEventListener('click', (e) => {
      e.stopPropagation();
      if (performance.now() < dlDraggedUntil) return;
      act(key, 'open');
    });
    root.addEventListener('dblclick', (e) => {
      if (e.target.closest && e.target.closest('.dl-actions button')) return;
      if (performance.now() < dlDraggedUntil) return;
      act(key, 'open');
    });
    root.addEventListener('contextmenu', (e) => {
      e.preventDefault();
      e.stopPropagation();
      const d = find(key);
      if (d) openContextMenu(d, root, e, null);
    });
    root.addEventListener('keydown', (e) => {
      if (e.key === 'ContextMenu' || (e.shiftKey && e.key === 'F10')) {
        e.preventDefault();
        e.stopPropagation();
        const d = find(key);
        if (d) openContextMenu(d, root, e, null);
        return;
      }
      if (e.target === root && e.key === 'Enter') {
        e.preventDefault();
        act(key, 'open');
        return;
      }
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        const listEl = $('list');
        const all = listEl ? [...listEl.children] : [];
        const idx = all.indexOf(root);
        if (idx < 0) return;
        const nextIdx = e.key === 'ArrowDown' ? Math.min(idx + 1, all.length - 1) : Math.max(idx - 1, 0);
        if (nextIdx !== idx && all[nextIdx]) {
          e.preventDefault();
          all[nextIdx].focus();
          all[nextIdx].scrollIntoView({ block: 'nearest' });
        }
      }
    });

    root.append(badge, body, actions, track);
    const card = {
      root, badge, badgeIco, extTag, ringSvg, ringArc, iconName: '', ext: '',
      name, nameStart, nameEnd, metaIco, metaText, track, fill, buttons, more, removePill, remove, sig: '',
    };
    cards.set(key, card);
    return card;
  }

  function cardSig(d, isBusy) {
    return [
      d.state, d.filename, d.url, d.sourceUrl, d.host, d.mimeType, d.ext, d.receivedBytes, d.totalBytes, d.percent,
      d.speedBytesPerSec, d.startTimeMs, d.timeLabel, d.dateLabel,
      d.fileExternallyRemoved, d.canOpen, d.canShowInFolder, d.canResume,
      d.isDangerous, d.isInsecure, d.dangerLabel, d.interruptReason, isBusy,
    ].join('|');
  }

  function updateCard(card, d) {
    const key = keyOf(d);
    const isBusy = busyIds.has(key);
    const prevState = prevStates.get(key);
    prevStates.set(key, d.state);
    if (hasRenderedOnce && (prevState === 'in_progress' || prevState === 'paused') && d.state === 'complete') {
      triggerCompletionPulse(key, card.root);
    }

    const nextSig = cardSig(d, isBusy);
    if (card.sig === nextSig) return;
    card.sig = nextSig;

    const danger = d.isDangerous || d.isInsecure;
    const gone = d.state === 'complete' && d.fileExternallyRemoved;
    const running = isActive(d);
    const pct = pctOf(d);

    card.root.dataset.state = d.state;
    card.root.dataset.danger = String(danger);
    card.root.dataset.gone = String(gone);
    card.root.dataset.draggable = String(canDragFile(d));
    const hoverActions = !running && !gone && !(d.state === 'interrupted' && d.canResume);
    card.root.dataset.hoverActions = String(hoverActions);
    card.root.toggleAttribute('aria-busy', isBusy);

    const iconName = categoryIconFor(d, danger);
    const ext = extOf(d);
    if (card.iconName !== iconName) {
      card.iconName = iconName;
      card.badgeIco.replaceChildren(iconSvg(iconName));
    }
    if (card.ext !== ext) {
      card.ext = ext;
      card.extTag.textContent = ext;
      card.extTag.hidden = !ext;
    }
    card.badge.dataset.ring = String(running);
    const indet = running && pct < 0 && d.state === 'in_progress';
    card.badge.dataset.indeterminate = String(indet);
    card.ringSvg.toggleAttribute('hidden', !running);
    if (running) {
      if (indet) {
        card.ringArc.style.strokeDasharray = `${(RING_C * 0.28).toFixed(1)} ${(RING_C * 0.72).toFixed(1)}`;
        card.ringArc.style.strokeDashoffset = '0';
      } else {
        const frac = Math.max(0.03, Math.min(1, (pct >= 0 ? pct : 0) / 100));
        card.ringArc.style.strokeDasharray = String(RING_C);
        card.ringArc.style.strokeDashoffset = (RING_C * (1 - frac)).toFixed(2);
      }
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

    card.track.hidden = !running;
    if (running) {
      card.track.setAttribute('aria-label', d.filename);
      if (pct >= 0) {
        card.track.dataset.indeterminate = 'false';
        card.fill.style.transform = `scaleX(${Math.max(0, Math.min(1, pct / 100)).toFixed(4)})`;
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
      if (!b) continue;
      const show = a.show(d);
      b.hidden = !show;
      b.disabled = (show && !a.enabled(d)) || isBusy;
      if (b === focused && (b.hidden || b.disabled)) lost = true;
      b.setAttribute('aria-label', a.label + ' ' + d.filename);
      if (a.key === 'reveal' && b.disabled) b.title = 'This file cannot be shown in Finder.';
      else b.removeAttribute('title');
    }
    card.removePill.hidden = !gone;
    card.removePill.disabled = isBusy;
    card.removePill.setAttribute('aria-label', 'Remove ' + d.filename + ' from history');

    const showRemoveIcon = !running && !gone;
    card.remove.hidden = !showRemoveIcon;
    card.remove.disabled = isBusy;
    card.remove.setAttribute('aria-label', 'Remove ' + d.filename + ' from history');

    card.more.disabled = isBusy;
    card.more.setAttribute('aria-label', 'More actions for ' + d.filename);

    if (lost) firstAction(card).focus();
  }

  const firstAction = (card) =>
    ACTIONS.map((a) => card.buttons[a.key]).find((b) => b && !b.hidden && !b.disabled)
    || (!card.removePill.hidden ? card.removePill : null)
    || (!card.remove.hidden ? card.remove : card.more);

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
  const exitLayer = el('div', 'dl-exit-layer');
  exitLayer.setAttribute('aria-hidden', 'true');
  if (scrollBox && !scrollBox.querySelector('.dl-exit-layer')) scrollBox.prepend(exitLayer);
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
    const tbOpen = $('toolbar-open');
    if (tbOpen) tbOpen.hidden = !has;
    if (!has) closeToolbar();
    $('empty').hidden = has;

    const clearable = items.some((d) => !isActive(d));
    $('clear').disabled = !clearable;
    if (!clearable) disarmClear();
    const missingCount = items.filter((d) => d.fileExternallyRemoved && !isActive(d)).length;
    const rmMissing = $('remove-missing');
    if (rmMissing) rmMissing.hidden = missingCount === 0;

    const counts = Object.fromEntries(Object.entries(VIEWS).map(([k, fn]) => [k, items.filter(fn).length]));
    for (const n of document.querySelectorAll('[data-n]')) n.textContent = fmtNum(counts[n.dataset.n]);
    for (const b of document.querySelectorAll('[data-view]')) {
      b.setAttribute('aria-pressed', String(b.dataset.view === view));
    }
    for (const b of document.querySelectorAll('[data-type]')) {
      b.setAttribute('aria-pressed', String(b.dataset.type === typeFilter));
    }

    const q = $('filter').value.trim().toLowerCase();
    const filterKey = `${view}|${typeFilter}|${q}|${visibleLimit}`;
    const filterChanged = hasRenderedOnce && filterKey !== lastFilterKey;
    lastFilterKey = filterKey;

    const classify = window.assMotion && window.assMotion.classifyDownloadType
      ? window.assMotion.classifyDownloadType
      : (() => 'other');
    const shown = items.filter((d) => (
      VIEWS[view](d)
      && (typeFilter === 'all' || classify(d.filename, d.mimeType) === typeFilter)
      && (!q || [d.filename, d.host, d.url].some((s) => s.toLowerCase().includes(q)))
    ));
    const paged = shown.slice(0, visibleLimit);
    const remaining = Math.max(0, shown.length - paged.length);

    const list = $('list');
    const reduce = prefersReducedMotion();
    const canAnimateRows = hasRenderedOnce && !filterChanged && !document.hidden && !reduce;
    const prevVisibleNodes = [...list.children];
    const prevVisibleSet = new Set(prevVisibleNodes);
    const oldRects = new Map();
    if (canAnimateRows) {
      for (const n of prevVisibleNodes) oldRects.set(n, n.getBoundingClientRect());
    }
    if (filterChanged) exitLayer.replaceChildren();

    const allKeys = new Set(items.map(keyOf));
    const pagedKeys = new Set(paged.map(keyOf));
    const nextNodes = [];
    const enteringNodes = [];
    for (const d of paged) {
      const k = keyOf(d);
      let card = cards.get(k);
      const isNew = !card;
      if (!card) card = createCard(k);
      updateCard(card, d);
      nextNodes.push(card.root);
      if (canAnimateRows && isNew) enteringNodes.push(card.root);
    }

    const nextSet = new Set(nextNodes);
    const scrollRect = canAnimateRows && scrollBox ? scrollBox.getBoundingClientRect() : null;
    for (const oldNode of prevVisibleNodes) {
      if (!nextSet.has(oldNode)) {
        if (canAnimateRows && nextNodes.length > 0 && scrollRect && oldNode.animate) {
          const rect = oldRects.get(oldNode);
          oldNode.classList.add('is-exiting');
          oldNode.style.position = 'absolute';
          oldNode.style.top = (rect.top - scrollRect.top + scrollBox.scrollTop) + 'px';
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
    for (const [k, card] of cards) {
      if (!allKeys.has(k)) {
        clearTimeout(justCompletedTimers.get(k));
        justCompletedTimers.delete(k);
        prevStates.delete(k);
        if (card.root.parentNode === list) card.root.remove();
        cards.delete(k);
      } else if (!pagedKeys.has(k) && card.root.parentNode === list) {
        card.root.remove();
      }
    }

    // Keyed, in-place reorder so focus survives a snapshot.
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
    none.textContent = (q || typeFilter !== 'all')
      ? 'No download matches the active filter.'
      : NONE_TEXT[view];
    requestAnimationFrame(updateScrollFades);
    hasRenderedOnce = true;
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
  for (const b of document.querySelectorAll('[data-type]')) {
    b.addEventListener('click', () => {
      typeFilter = b.dataset.type || 'all';
      visibleLimit = PAGE_SIZE;
      render();
    });
  }
  if ($('remove-missing')) {
    $('remove-missing').addEventListener('click', () => {
      if (!live) {
        items = items.filter((d) => !d.fileExternallyRemoved || isActive(d));
        render();
        setStatus('preview', 'Preview only · removed missing');
        return;
      }
      setStatus('saving', 'Removing missing…');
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
  const toolbarEl = $('toolbar');
  const toolbarOpener = $('toolbar-open');
  const toolbarDone = $('toolbar-done');
  let toolbarCloseTimer = 0;
  const prefersReducedMotion = () => (
    typeof matchMedia === 'function' && matchMedia('(prefers-reduced-motion: reduce)').matches
  );
  function closeToolbar() {
    if (!toolbarEl || !toolbarOpener) return false;
    if (toolbarEl.dataset.open !== 'true' && toolbarEl.hidden) return false;
    clearTimeout(toolbarCloseTimer);
    toolbarCloseTimer = 0;
    toolbarEl.dataset.open = 'false';
    toolbarOpener.setAttribute('aria-expanded', 'false');
    const finish = () => {
      clearTimeout(toolbarCloseTimer);
      toolbarCloseTimer = 0;
      toolbarEl.removeEventListener('transitionend', onEnd);
      if (toolbarEl.dataset.open !== 'true') toolbarEl.hidden = true;
    };
    const onEnd = (ev) => {
      if (ev.target === toolbarEl && ev.propertyName === 'grid-template-rows') finish();
    };
    toolbarEl.addEventListener('transitionend', onEnd);
    toolbarCloseTimer = setTimeout(finish, prefersReducedMotion() ? 160 : 260);
    return true;
  }
  function toggleToolbar() {
    if (!toolbarEl || !toolbarOpener) return;
    if (toolbarEl.dataset.open === 'true') {
      closeToolbar();
      return;
    }
    clearTimeout(toolbarCloseTimer);
    toolbarCloseTimer = 0;
    const wasHidden = toolbarEl.hidden;
    toolbarEl.hidden = false;
    if (wasHidden) {
      toolbarEl.dataset.open = 'false';
      toolbarEl.getBoundingClientRect();
    }
    toolbarEl.dataset.open = 'true';
    toolbarOpener.setAttribute('aria-expanded', 'true');
  }
  if (toolbarOpener) toolbarOpener.addEventListener('click', toggleToolbar);
  if (toolbarDone) toolbarDone.addEventListener('click', closeToolbar);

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
    deleteFile: 'Not deleted',
  };

  function act(key, action) {
    const d = find(key);
    const rule = ACTIONS.find((a) => a.key === action);
    if (!d || !rule || (action !== 'open' && action !== 'deleteFile' && !rule.show(d)) || !rule.enabled(d)) return;
    if (!live) {
      if (action === 'deleteFile') {
        const card = cards.get(key);
        const index = card ? [...$('list').children].indexOf(card.root) : -1;
        const hadFocus = card && card.root.contains(document.activeElement);
        items = items.filter((x) => keyOf(x) !== key);
        render();
        if (hadFocus) focusAfterRemoval(Math.max(index, 0), true);
        setStatus('preview', 'Preview only · moved to Trash');
        return;
      }
      if (PREVIEW[action]) {
        items = items.map((x) => (keyOf(x) === key ? PREVIEW[action](x) : x));
        render();
      }
      setStatus('preview', action === 'reveal' ? 'Preview only · shows in Finder' : action === 'open' ? 'Preview only · opens the file' : 'Preview only · not saved');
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
  function focusAfterRemoval(index, preferCardRoot) {
    const list = $('list');
    const next = list.children[index] || list.children[index - 1];
    const card = next && [...cards.values()].find((c) => c.root === next);
    if (card) (preferCardRoot ? card.root : firstAction(card)).focus();
    else filter.focus();
  }

  function onRemove(key) {
    const d = find(key);
    if (!d) return;
    const card = cards.get(key);
    const index = card ? [...$('list').children].indexOf(card.root) : -1;
    const hadFocus = card && card.root.contains(document.activeElement);
    const preferRoot = hadFocus && document.activeElement === card.root;
    const done = () => {
      if (hadFocus) focusAfterRemoval(Math.max(index, 0), preferRoot);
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
    if (previewMenuCleanup) {
      closePreviewContextMenu();
      clearContextHighlight();
      return;
    }
    clearContextHighlight();
    if (disarmClear()) return;
    if (closeToolbar()) {
      if (toolbarOpener) toolbarOpener.focus();
      return;
    }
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
