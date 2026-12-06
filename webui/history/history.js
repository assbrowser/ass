// ass://history — History.
//
// Registered messages on this page: ass.getTheme, ass.history.query
// {query, maxCount} -> {entries, isPrivate, hasMore}, ass.history.deleteItem
// {url, visitTimeMs}, ass.history.clearAll {range}. ass.history.open
// [{url, newTab}] and ass.closeSelf take no reply. Listeners:
// 'ass-theme-changed', 'ass-history-changed'.
//
// Opened outside ass (no chrome.send) it shows sample visits; ?empty=1 shows
// the empty state, ?private=1 the Private window state, ?q=… a search and
// ?tone=light|dark picks the tone.

(() => {
  'use strict';

  const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
  const params = new URLSearchParams(location.search);
  const $ = (id) => document.getElementById(id);
  const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
  const SVG_NS = 'http://www.w3.org/2000/svg';
  const MAX_COUNT = 250;
  const DEBOUNCE_MS = 120;
  const SEVEN_DAYS_MS = 7 * 24 * 60 * 60 * 1000;
  const numFmt = new Intl.NumberFormat();
  const pluralRules = new Intl.PluralRules();
  const graphemeSeg = typeof Intl !== 'undefined' && Intl.Segmenter
    ? new Intl.Segmenter(undefined, { granularity: 'grapheme' })
    : null;
  const prefersReducedMotion = () => matchMedia('(prefers-reduced-motion: reduce)').matches;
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
  const dateLabelOf = (e) => {
    if (!Number.isFinite(e.visitTimeMs) || e.visitTimeMs <= 0) return '';
    if (Date.now() - e.visitTimeMs > SEVEN_DAYS_MS) return fmtDate(e.visitTimeMs);
    return e.dateLabel;
  };
  const timeLabelOf = (e) => (Number.isFinite(e.visitTimeMs) && e.visitTimeMs > 0 ? e.timeLabel : '');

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

  const icon = (d) => {
    const svg = document.createElementNS(SVG_NS, 'svg');
    svg.setAttribute('viewBox', '0 0 16 16');
    svg.setAttribute('aria-hidden', 'true');
    const p = document.createElementNS(SVG_NS, 'path');
    p.setAttribute('d', d);
    svg.append(p);
    return svg;
  };

  // ---- Sample data for the standalone preview --------------------------------
  const sample = (group, timeLabel, title, url, extra = {}) => {
    const host = new URL(url).hostname.replace(/^www\./, '');
    const dateLabel = { today: 'Today', yesterday: 'Yesterday' }[group] || extra.dateLabel || '';
    return { url, title, host, group, timeLabel, dateLabel, visitCount: 1, ...extra };
  };
  const NOW = Date.now();
  const HOUR_MS = 3600000;
  const DAY_MS = 86400000;
  const SAMPLES = [
    sample('today', '5:18 AM', 'Pull requests · ass-browser/ass', 'https://github.com/ass-browser/ass/pulls', { visitCount: 6, visitTimeMs: NOW - 1 * HOUR_MS }),
    sample('today', '5:02 AM', 'CSS color-mix() — MDN', 'https://developer.mozilla.org/en-US/docs/Web/CSS/color_value/color-mix', { visitTimeMs: NOW - 2 * HOUR_MS }),
    sample('today', '4:47 AM', 'Trusted Types — web.dev', 'https://web.dev/articles/trusted-types', { visitTimeMs: NOW - 3 * HOUR_MS }),
    sample('today', '4:31 AM', 'Linear — Inbox', 'https://linear.app/ass/inbox', { visitCount: 3, visitTimeMs: NOW - 4 * HOUR_MS }),
    sample('today', '1:12 AM', 'Chromium Code Search', 'https://source.chromium.org/chromium/chromium/src', { visitTimeMs: NOW - 5 * HOUR_MS }),
    sample('yesterday', '11:58 PM', 'The Rust Programming Language', 'https://doc.rust-lang.org/book/', { visitTimeMs: NOW - DAY_MS }),
    sample('yesterday', '9:40 PM', 'Hacker News', 'https://news.ycombinator.com/', { visitCount: 4, visitTimeMs: NOW - DAY_MS - 2 * HOUR_MS }),
    sample('yesterday', '6:15 PM', '10-day forecast — Weather', 'https://weather.com/weather/tenday/', { visitTimeMs: NOW - DAY_MS - 4 * HOUR_MS }),
    sample('yesterday', '2:03 PM', '', 'https://example.com/untitled', { visitTimeMs: NOW - DAY_MS - 6 * HOUR_MS }),
    sample('earlier', '8:22 PM', 'Apple Human Interface Guidelines', 'https://developer.apple.com/design/human-interface-guidelines/', { dateLabel: '9 days ago', visitTimeMs: NOW - 9 * DAY_MS }),
    sample('earlier', '3:10 PM', 'docs.rs — tokio', 'https://docs.rs/tokio/latest/tokio/', { dateLabel: '10 days ago', visitTimeMs: NOW - 10 * DAY_MS }),
    sample('earlier', '10:44 AM', 'Figma — ass shell UI', 'https://www.figma.com/design/ass-shell', { dateLabel: '12 days ago', visitTimeMs: NOW - 12 * DAY_MS }),
    sample('earlier', '7:05 PM', 'views::Widget class reference', 'https://chromium.googlesource.com/chromium/src/+/main/ui/views/widget/', { dateLabel: '15 days ago', visitTimeMs: NOW - 15 * DAY_MS }),
  ].map((e) => ({ ...e, dateKey: e.dateLabel || e.group }));

  // ---- State -----------------------------------------------------------------
  let entries = [];
  let isPrivate = false;
  let hasMore = false;
  let loaded = false;
  let view = 'all';
  let range = 'hour';
  let shownQuery = ''; // the query the current entries answer
  let seq = 0;
  let queryTimer = 0;
  let clearing = false;
  let previewData = params.get('empty') === '1' ? [] : SAMPLES.map((e) => ({ ...e }));
  const pendingDeletes = new Set(); // keys removed here and not yet confirmed
  const rows = new Map(); // key -> { root, open, mono, name, sub, time, del }

  const keyOf = (e) => e.url + '|' + e.visitTimeMs;
  const str = (v, fallback = '') => (typeof v === 'string' ? v : fallback);
  const GROUPS = ['today', 'yesterday', 'earlier'];
  const GROUP_LABEL = { today: 'Today', yesterday: 'Yesterday', earlier: 'Earlier' };

  function normalize(res) {
    const raw = res && Array.isArray(res.entries) ? res.entries : null;
    if (!raw) return null;
    return {
      isPrivate: res.isPrivate === true,
      hasMore: res.hasMore === true,
      entries: raw
        .filter((e) => e && typeof e.url === 'string' && e.url && Number.isFinite(e.visitTimeMs))
        .map((e) => ({
          url: e.url,
          title: str(e.title),
          host: str(e.host),
          visitTimeMs: e.visitTimeMs,
          group: GROUPS.includes(e.group) ? e.group : 'earlier',
          groupLabel: str(e.groupLabel),
          dateLabel: str(e.dateLabel),
          timeLabel: str(e.timeLabel),
          visitCount: Number.isInteger(e.visitCount) ? e.visitCount : 1,
          favicon2Url: str(e.favicon2Url).startsWith('chrome://favicon2/') ? e.favicon2Url : '',
        })),
    };
  }

  // ---- Status chip ----------------------------------------------------------------
  const status = $('status');
  let statusTimer = 0;
  function setStatus(state, text) {
    clearTimeout(statusTimer);
    status.hidden = false;
    status.dataset.state = state;
    status.textContent = text;
    status.title = text;
    if (state !== 'error' && state !== 'saving') statusTimer = setTimeout(() => (status.hidden = true), 1800);
  }
  const failed = (what, reason) => setStatus('error', what + ': ' + String(reason));

  // ---- Querying ---------------------------------------------------------------------
  const filter = $('filter');
  const initialQ = params.get('q');
  if (initialQ) filter.value = initialQ;

  function adopt(result, sentQuery) {
    entries = result.entries;
    isPrivate = result.isPrivate;
    hasMore = result.hasMore;
    shownQuery = sentQuery;
    loaded = true;
    render();
  }

  function previewQuery(q) {
    const needle = q.toLowerCase();
    const hits = previewData.filter(
      (e) => !needle || [e.title, e.url, e.host].some((s) => s.toLowerCase().includes(needle)),
    );
    return { entries: hits, isPrivate: params.get('private') === '1', hasMore: false };
  }

  function runQuery() {
    clearTimeout(queryTimer);
    const q = filter.value.trim();
    const at = ++seq;
    if (!live) {
      adopt(normalize(previewQuery(q)), q);
      return;
    }
    send('ass.history.query', { query: q, maxCount: MAX_COUNT }).then(
      (res) => {
        if (at !== seq) return; // a newer query is on its way
        const result = normalize(res);
        if (!result) {
          failed('Could not load', 'no answer from the browser');
          return;
        }
        adopt(result, q);
      },
      (reason) => {
        if (at === seq) failed('Could not load', reason);
      },
    );
  }

  filter.addEventListener('input', () => {
    clearTimeout(queryTimer);
    queryTimer = setTimeout(runQuery, DEBOUNCE_MS);
  });

  // ---- Opening a visit ------------------------------------------------------------------
  function open(entry, newTab) {
    if (live) chrome.send('ass.history.open', [{ url: entry.url, newTab }]);
    else setStatus('preview', 'Preview only · ' + (newTab ? 'opens in a new tab' : 'opens here'));
  }

  // ---- Rows -------------------------------------------------------------------------------
  function monogram(entry) {
    const base = (entry.host || entry.url.replace(/^[a-z]+:\/\//i, '')).replace(/^www\./i, '');
    const ch = graphemes(base).find((g) => /\p{L}|\p{N}/u.test(g));
    return (ch || '?').toLocaleUpperCase();
  }

  function createRow(key) {
    const root = el('div', 'hi-row');
    root.setAttribute('role', 'listitem');

    const openBtn = el('button', 'hi-open');
    openBtn.type = 'button';
    const mono = el('span', 'hi-mono');
    mono.setAttribute('aria-hidden', 'true');
    const text = el('span', 'hi-text');
    const name = el('span', 'hi-name');
    name.setAttribute('dir', 'auto');
    const sub = el('span', 'hi-sub');
    sub.setAttribute('dir', 'auto');
    text.append(name, sub);
    const time = el('span', 'hi-time num');
    openBtn.append(mono, text, time);

    const del = el('button', 'icon-btn hi-del');
    del.type = 'button';
    del.append(icon('M4.5 4.5l7 7M11.5 4.5l-7 7'));

    const row = { root, open: openBtn, mono, name, sub, time, del, entry: null, fav: '' };

    openBtn.addEventListener('click', (e) => open(row.entry, e.metaKey || e.ctrlKey));
    openBtn.addEventListener('mousedown', (e) => {
      if (e.button === 1) e.preventDefault(); // no autoscroll
    });
    openBtn.addEventListener('auxclick', (e) => {
      if (e.button !== 1) return;
      e.preventDefault();
      open(row.entry, true);
    });
    openBtn.addEventListener('keydown', (e) => {
      if (e.key !== 'Enter') return;
      e.preventDefault();
      open(row.entry, e.metaKey || e.ctrlKey);
    });
    del.addEventListener('click', (e) => {
      e.stopPropagation();
      remove(row.entry);
    });

    root.append(openBtn, del);
    rows.set(key, row);
    return row;
  }

  // The site's icon at 2x from chrome://favicon2, over its letter. The image
  // is only touched when its address changes, so a refresh does not reload it;
  // one that fails to load leaves the letter.
  function setIcon(row, entry) {
    const letter = monogram(entry);
    if (row.fav === entry.favicon2Url && row.mono.dataset.letter === letter) return;
    row.fav = entry.favicon2Url;
    row.mono.dataset.letter = letter;
    row.mono.replaceChildren(document.createTextNode(letter));
    if (!row.fav) return;
    const img = el('img', 'hi-fav');
    img.alt = '';
    img.decoding = 'async';
    img.width = 16;
    img.height = 16;
    img.addEventListener('load', () => row.mono.classList.add('has-fav'), { once: true });
    img.addEventListener('error', () => {
      img.remove();
      row.mono.classList.remove('has-fav');
    }, { once: true });
    row.mono.classList.remove('has-fav');
    row.mono.append(img);
    img.src = row.fav;
  }

  function updateRow(row, entry) {
    row.entry = entry;
    const title = entry.title || entry.host || entry.url;
    const place = entry.host || entry.url;
    const dLabel = dateLabelOf(entry);
    const tLabel = timeLabelOf(entry);
    setIcon(row, entry);
    row.name.textContent = title;
    row.sub.textContent = entry.group === 'earlier' && dLabel ? dLabel + ' · ' + place : place;
    row.time.textContent = tLabel;
    row.open.title = title + '\n' + entry.url;
    row.open.setAttribute('aria-label', title + ', ' + place + (tLabel ? ', ' + tLabel : ''));
    row.del.setAttribute('aria-label', 'Remove ' + title + ' from history');
    row.del.title = 'Remove from history';
  }

  // ---- Rendering ------------------------------------------------------------------------------
  const visible = () => entries.filter((e) => !pendingDeletes.has(keyOf(e)));

  const scrollBox = $('scroll');
  function updateScrollFades() {
    if (!scrollBox) return;
    scrollBox.dataset.canScrollBottom = String(scrollBox.scrollTop + scrollBox.clientHeight < scrollBox.scrollHeight - 2);
  }
  if (scrollBox) {
    scrollBox.addEventListener('scroll', updateScrollFades, { passive: true });
    if (typeof ResizeObserver === 'function') new ResizeObserver(updateScrollFades).observe(scrollBox);
  }

  function showEmpty(title, text) {
    $('empty').hidden = false;
    const emptyTitle = $('empty-title');
    emptyTitle.setAttribute('dir', 'auto');
    emptyTitle.textContent = title;
    $('empty-text').textContent = text;
    $('empty-text').hidden = !text;
  }

  function render() {
    if (!loaded) return;
    const all = isPrivate ? [] : visible();
    const q = shownQuery;

    const count = $('count');
    count.hidden = isPrivate || all.length === 0;
    count.textContent = hasMore
      ? fmtNum(all.length) + '+ ' + (pluralRules.select(all.length) === 'one' ? 'visit' : 'visits')
      : plural(all.length, 'visit', 'visits');

    $('clear-open').disabled = clearing || isPrivate || (!q && all.length === 0);
    if ($('clear-open').disabled && !clearing) closeConfirm(false);

    const counts = { all: all.length, today: 0, yesterday: 0, earlier: 0 };
    for (const e of all) counts[e.group] += 1;
    for (const n of document.querySelectorAll('[data-n]')) n.textContent = fmtNum(counts[n.dataset.n]);
    for (const b of document.querySelectorAll('[data-view]')) {
      b.setAttribute('aria-pressed', String(b.dataset.view === view));
    }
    $('toolbar').hidden = isPrivate || all.length === 0;

    const shown = all.filter((e) => view === 'all' || e.group === view);

    // Rows for visits that are gone.
    const keys = new Set(shown.map(keyOf));
    for (const [key, row] of rows) {
      if (!keys.has(key)) {
        row.root.remove();
        rows.delete(key);
      }
    }

    // Keep the keyboard where it was across a refresh.
    const focused = document.activeElement;
    const sections = [];
    for (const g of GROUPS) {
      const inGroup = shown.filter((e) => e.group === g);
      if (!inGroup.length) continue;
      const section = el('section', 'hi-group');
      const head = el('div', 'hi-group-head');
      const h = el('h2', '', inGroup[0].groupLabel || GROUP_LABEL[g]);
      h.id = 'group-' + g;
      section.setAttribute('aria-labelledby', h.id);
      head.append(h, el('span', 'hi-group-n num', fmtNum(inGroup.length)));
      const list = el('div', 'hi-rows');
      list.setAttribute('role', 'list');
      for (const e of inGroup) {
        const key = keyOf(e);
        const row = rows.get(key) || createRow(key);
        updateRow(row, e);
        list.append(row.root);
      }
      section.append(head, list);
      sections.push(section);
    }
    $('list').replaceChildren(...sections);
    if (focused && focused !== document.activeElement && document.contains(focused)) {
      focused.focus({ preventScroll: true });
    }

    $('more').hidden = !hasMore || shown.length === 0;

    $('empty').hidden = true;
    if (isPrivate) {
      showEmpty('Private window', 'Pages you visit in Private windows aren’t recorded to History.');
    } else if (all.length === 0 && q) {
      showEmpty('No history matches “' + q + '”', '');
    } else if (all.length === 0) {
      showEmpty('No browsing history yet', 'Sites you visit appear here, grouped by Today, Yesterday, and Earlier.');
    } else if (shown.length === 0) {
      showEmpty(view === 'earlier' ? 'No earlier visits' : 'No visits ' + GROUP_LABEL[view].toLowerCase(), '');
    }
    requestAnimationFrame(updateScrollFades);
  }

  for (const b of document.querySelectorAll('[data-view]')) {
    b.addEventListener('click', () => {
      view = GROUPS.includes(b.dataset.view) ? b.dataset.view : 'all';
      render();
    });
  }

  // Up and Down move between visits, as in a list.
  $('list').addEventListener('keydown', (e) => {
    if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp') return;
    const cls = e.target.classList.contains('hi-del') ? '.hi-del' : '.hi-open';
    const all = [...$('list').querySelectorAll(cls)];
    const i = all.indexOf(e.target);
    if (i < 0) return;
    e.preventDefault();
    const next = all[i + (e.key === 'ArrowDown' ? 1 : -1)];
    if (next) next.focus();
  });

  // ---- Deleting one visit ----------------------------------------------------------------------
  function focusAfter(index, cls) {
    const all = [...$('list').querySelectorAll(cls)];
    const next = all[index] || all[index - 1];
    if (next) next.focus();
    else filter.focus();
  }

  function remove(entry) {
    if (!entry) return;
    const key = keyOf(entry);
    if (pendingDeletes.has(key)) return;
    const row = rows.get(key);
    const active = document.activeElement;
    const hadFocus = row && row.root.contains(active);
    const cls = hadFocus && active === row.del ? '.hi-del' : '.hi-open';
    const index = row ? [...$('list').querySelectorAll(cls)].indexOf(cls === '.hi-del' ? row.del : row.open) : -1;

    pendingDeletes.add(key);
    render();
    if (hadFocus) focusAfter(Math.max(index, 0), cls);

    if (!live) {
      pendingDeletes.delete(key);
      previewData = previewData.filter((e) => keyOf(e) !== key);
      entries = entries.filter((e) => keyOf(e) !== key);
      render();
      setStatus('preview', 'Preview only · not removed');
      return;
    }
    send('ass.history.deleteItem', { url: entry.url, visitTimeMs: entry.visitTimeMs }).then(
      () => {
        pendingDeletes.delete(key);
        entries = entries.filter((e) => keyOf(e) !== key);
        render();
        setStatus('saved', 'Removed from history');
      },
      (reason) => {
        pendingDeletes.delete(key);
        render();
        failed('Not removed', reason);
      },
    );
  }

  // ---- Clearing a time range ------------------------------------------------------------------------
  const bar = $('clear-bar');
  const opener = $('clear-open');
  let confirmTimer = 0;

  function syncRanges() {
    for (const b of document.querySelectorAll('[data-range]')) {
      b.setAttribute('aria-pressed', String(b.dataset.range === range));
    }
  }

  function openConfirm() {
    if (opener.disabled) return;
    clearTimeout(confirmTimer);
    confirmTimer = 0;
    range = 'hour';
    syncRanges();
    const wasHidden = bar.hidden;
    bar.hidden = false;
    if (wasHidden) {
      bar.dataset.open = 'false';
      bar.getBoundingClientRect();
    }
    bar.dataset.open = 'true';
    opener.setAttribute('aria-expanded', 'true');
    $('clear-cancel').focus();
  }

  function closeConfirm(refocus) {
    if (bar.dataset.open !== 'true' && bar.hidden) return false;
    clearTimeout(confirmTimer);
    confirmTimer = 0;
    bar.dataset.open = 'false';
    opener.setAttribute('aria-expanded', 'false');
    if (refocus && !opener.disabled) opener.focus();
    const finish = () => {
      clearTimeout(confirmTimer);
      confirmTimer = 0;
      bar.removeEventListener('transitionend', onEnd);
      if (bar.dataset.open !== 'true') bar.hidden = true;
    };
    const onEnd = (ev) => {
      if (ev.target === bar && (ev.propertyName === 'grid-template-rows' || ev.propertyName === 'opacity')) finish();
    };
    if (prefersReducedMotion()) {
      bar.addEventListener('transitionend', onEnd);
      confirmTimer = setTimeout(finish, 160);
    } else {
      bar.addEventListener('transitionend', onEnd);
      confirmTimer = setTimeout(finish, 240);
    }
    return true;
  }

  opener.addEventListener('click', () => (bar.dataset.open === 'true' ? closeConfirm(true) : openConfirm()));
  $('clear-cancel').addEventListener('click', () => closeConfirm(true));
  for (const b of document.querySelectorAll('[data-range]')) {
    b.addEventListener('click', () => {
      range = b.dataset.range;
      syncRanges();
    });
  }

  function setClearing(on) {
    clearing = on;
    bar.setAttribute('aria-busy', String(on));
    $('clear-go').disabled = on;
    $('clear-cancel').disabled = on;
    $('clear-go').textContent = on ? 'Clearing…' : 'Clear history';
  }

  $('clear-go').addEventListener('click', () => {
    if (clearing) return;
    if (!live) {
      const cutoff = { hour: 1, day: 5, week: 9, all: Infinity }[range];
      previewData = previewData.slice(Math.min(cutoff, previewData.length));
      closeConfirm(true);
      runQuery();
      setStatus('preview', 'Preview only · nothing was cleared');
      return;
    }
    setClearing(true);
    setStatus('saving', 'Clearing…');
    send('ass.history.clearAll', { range }).then(
      () => {
        setClearing(false);
        closeConfirm(false);
        setStatus('saved', 'History cleared');
        runQuery();
        if (!opener.disabled) opener.focus();
        else filter.focus();
      },
      (reason) => {
        setClearing(false);
        failed('Not cleared', reason);
      },
    );
  });

  // ---- Closing ---------------------------------------------------------------------------------------
  function closeSelf() {
    if (live) chrome.send('ass.closeSelf', []);
  }
  $('close').addEventListener('click', closeSelf);

  addEventListener('keydown', (e) => {
    if (e.key !== 'Escape' || e.isComposing || e.defaultPrevented) return;
    e.preventDefault();
    if (!clearing && closeConfirm(true)) return;
    if (e.target === filter && filter.value) {
      filter.value = '';
      runQuery();
      return;
    }
    closeSelf();
  });

  // ---- Start -------------------------------------------------------------------------------------------
  assTheme.addWebUIListener('ass-theme-changed', (t) => assTheme.apply(t));
  assTheme.addWebUIListener('ass-history-changed', () => runQuery());

  if (live) send('ass.getTheme').then((t) => assTheme.apply(t), () => {});
  runQuery();
})();
