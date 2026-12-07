// ass://extensions — Extensions.
//
// Registered messages on this page: ass.getTheme, ass.extensions.list,
// ass.extensions.setEnabled {id, enabled}, ass.extensions.setPinned
// {id, pinned}, ass.extensions.uninstall {id}; each of the last three answers
// with a fresh {extensions, storeUrl} snapshot. ass.extensions.openStore and
// ass.closeSelf take no reply. Listener: 'ass-theme-changed'.
//
// Opened outside ass (no chrome.send) it shows three sample extensions, or the
// empty state with ?empty=1; ?tone=light|dark picks the tone.

(() => {
  'use strict';

  const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
  const params = new URLSearchParams(location.search);
  const $ = (id) => document.getElementById(id);
  const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
  const SVG_NS = 'http://www.w3.org/2000/svg';
  const CONFIRM_MS = 4000;
  const numFmt = new Intl.NumberFormat();
  const graphemeSeg = typeof Intl !== 'undefined' && Intl.Segmenter
    ? new Intl.Segmenter(undefined, { granularity: 'grapheme' })
    : null;
  const fmtNum = (n) => numFmt.format(Number.isFinite(n) ? n : 0);
  const graphemes = (text) => (graphemeSeg ? Array.from(graphemeSeg.segment(text), (s) => s.segment) : Array.from(text));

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

  const pinIcon = () => window.assIcons.create('pin', { trigger: 'parent' });

  // ---- Sample data for the standalone preview --------------------------------
  const SAMPLES = [
    {
      id: 'aeblfdkhhhdcdjpifhhbdiojplfjncoa',
      name: '1Password – Password Manager',
      shortName: '1Password',
      version: '8.11.16.27',
      description: 'The best way to experience 1Password in your browser. Easily sign in to sites, generate passwords, and store secure information.',
      enabled: true,
      pinned: true,
      homepageUrl: 'https://1password.com/',
      mayDisable: true,
    },
    {
      id: 'ddkjiahejlhfcafbddmgiahcphecmpfh',
      name: 'uBlock Origin Lite',
      shortName: 'uBlock Origin Lite',
      version: '2025.1124.1530',
      description: 'A permission-less content blocker. Blocks ads, trackers, miners, and more immediately upon installation.',
      enabled: true,
      pinned: false,
      homepageUrl: 'https://github.com/uBlockOrigin/uBOL-home',
      mayDisable: true,
    },
    {
      id: 'fmkadmapgofadopljbjfkapdkoienihi',
      name: 'React Developer Tools',
      shortName: 'React DevTools',
      version: '6.1.5',
      description: 'Adds React debugging tools to the Chrome Developer Tools.',
      enabled: false,
      pinned: false,
      homepageUrl: '',
      mayDisable: true,
    },
  ];

  // ---- State -----------------------------------------------------------------
  let list = [];
  let allowMv2 = false;
  let view = 'all';
  let loaded = false;
  let seq = 0;
  let applied = 0;
  const cards = new Map(); // id -> { root, mono, name, ver, desc, pin, pinLabel, remove, sw }
  const confirmTimers = new Map(); // id -> timeout

  const str = (v, fallback = '') => (typeof v === 'string' ? v : fallback);
  function resolveIconUrl(e) {
    const raw = str(e.iconUrl).trim();
    if (/^(data:image\/|chrome:\/\/extension-icon\/|chrome-extension:\/\/)/i.test(raw)) return raw;
    if (live && e.id) return `chrome://extension-icon/${encodeURIComponent(e.id)}/48/1`;
    return '';
  }
  function normalize(snapshot) {
    const raw = snapshot && Array.isArray(snapshot.extensions) ? snapshot.extensions : null;
    if (!raw) return null;
    return raw
      .filter((e) => e && typeof e.id === 'string' && e.id)
      .map((e) => ({
        id: e.id,
        name: str(e.name, e.id),
        shortName: str(e.shortName) || str(e.name, e.id),
        version: str(e.version),
        description: str(e.description),
        enabled: e.enabled === true,
        pinned: e.pinned === true,
        homepageUrl: str(e.homepageUrl),
        mayDisable: e.mayDisable !== false,
        iconUrl: resolveIconUrl(e),
      }))
      .sort((a, b) => a.name.localeCompare(b.name, undefined, { sensitivity: 'base' }));
  }

  // ---- Status chip (shown while working, or after a failure) ------------------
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

  // ---- Closing -----------------------------------------------------------------
  function closeSelf() {
    if (live) chrome.send('ass.closeSelf', []);
  }
  $('close').addEventListener('click', closeSelf);

  function disarmAll() {
    let any = false;
    for (const id of [...confirmTimers.keys()]) {
      disarm(id);
      any = true;
    }
    return any;
  }

  addEventListener('keydown', (e) => {
    if (e.key !== 'Escape' || e.isComposing || e.defaultPrevented) return;
    e.preventDefault();
    if (disarmAll()) return;
    const filter = $('filter');
    if (e.target === filter && filter.value) {
      filter.value = '';
      render();
      return;
    }
    closeSelf();
  });

  // ---- Store -------------------------------------------------------------------
  function openStore() {
    if (live) chrome.send('ass.extensions.openStore', []);
    else setStatus('preview', 'Preview only · opens the Chrome Web Store');
  }
  for (const b of document.querySelectorAll('[data-store]')) b.addEventListener('click', openStore);

  // ---- Cards ---------------------------------------------------------------------
  function monogram(shortName) {
    const chars = graphemes(shortName).filter((g) => /\p{L}|\p{N}/u.test(g));
    return (chars.slice(0, 2).join('') || '?').toLocaleUpperCase();
  }

  function createCard(id) {
    const root = el('article', 'ext-card');
    root.setAttribute('role', 'listitem');

    const head = el('div', 'ext-head');
    const mono = el('span', 'ext-mono');
    mono.setAttribute('aria-hidden', 'true');
    const text = el('div', 'ext-text');
    const title = el('div', 'ext-title');
    const name = el('h3', 'ext-name');
    name.setAttribute('dir', 'auto');
    const ver = el('span', 'ext-ver num');
    ver.setAttribute('dir', 'ltr');
    title.append(name, ver);
    const desc = el('p', 'sh-dim ext-desc');
    desc.setAttribute('dir', 'auto');
    text.append(title, desc);
    head.append(mono, text);

    const actions = el('div', 'ext-actions');
    const pin = el('button', 'ext-act ext-pin');
    pin.type = 'button';
    const pinLabel = el('span');
    pin.append(pinIcon(), pinLabel);
    pin.addEventListener('click', () => togglePinned(id));

    const end = el('div', 'ext-actions-end');
    const remove = el('button', 'ext-act ext-remove', 'Remove');
    remove.type = 'button';
    remove.addEventListener('click', () => onRemove(id));
    remove.addEventListener('blur', () => disarm(id));

    const sw = el('button', 'switch');
    sw.type = 'button';
    sw.setAttribute('role', 'switch');
    sw.append(el('span', 'switch-thumb'));
    sw.addEventListener('click', () => toggleEnabled(id));
    end.append(remove, sw);
    actions.append(pin, end);

    root.append(head, actions);
    const card = { root, mono, name, ver, desc, pin, pinLabel, remove, sw };
    cards.set(id, card);
    return card;
  }

  function updateCard(card, ext) {
    card.root.dataset.enabled = String(ext.enabled);
    const fallback = monogram(ext.shortName);
    if (ext.iconUrl && card.failedIconUrl !== ext.iconUrl) {
      const cur = card.mono.firstElementChild;
      if (!cur || !cur.classList.contains('ext-icon-img') || cur.dataset.iconSrc !== ext.iconUrl) {
        const img = el('img', 'ext-icon-img');
        img.alt = '';
        img.draggable = false;
        img.decoding = 'async';
        img.dataset.iconSrc = ext.iconUrl;
        img.addEventListener('error', () => {
          card.failedIconUrl = ext.iconUrl;
          if (img.parentNode === card.mono) card.mono.textContent = monogram(ext.shortName);
        }, { once: true });
        img.src = ext.iconUrl;
        card.mono.replaceChildren(img);
      }
    } else {
      if (!ext.iconUrl) card.failedIconUrl = '';
      card.mono.textContent = fallback;
    }
    card.name.textContent = ext.name;
    card.name.title = ext.name + '\n' + ext.id;
    card.ver.textContent = ext.version;
    card.ver.title = ext.version;
    card.ver.hidden = !ext.version;
    const descText = ext.description || 'No description.';
    card.desc.textContent = descText;
    card.desc.title = ext.description || '';

    card.pin.setAttribute('aria-pressed', String(ext.pinned));
    const pinIco = card.pin.querySelector('kubai-icon');
    if (pinIco) pinIco.setAttribute('variant', ext.pinned ? 'fill' : 'outline');
    card.pinLabel.textContent = ext.pinned ? 'Pinned' : 'Pin';
    card.pin.setAttribute('aria-label', (ext.pinned ? 'Unpin ' : 'Pin ') + ext.name + ' to the sidebar');
    card.pin.title = ext.pinned
      ? 'Shown in your sidebar. Click to remove it from the sidebar.'
      : 'Pin to show this extension in your sidebar.';

    card.sw.setAttribute('aria-checked', String(ext.enabled));
    card.sw.setAttribute('aria-label', (ext.enabled ? 'Turn off ' : 'Turn on ') + ext.name);
    card.sw.disabled = !ext.mayDisable;
    card.sw.title = ext.mayDisable
      ? ext.enabled ? 'On. Click to turn it off.' : 'Off. Click to turn it on.'
      : 'Installed by your organization. It cannot be turned off here.';

    card.remove.disabled = !ext.mayDisable;
    card.remove.setAttribute('aria-label', confirmTimers.has(ext.id) ? 'Confirm removing ' + ext.name : 'Remove ' + ext.name);
    if (!ext.mayDisable) card.remove.title = 'Installed by your organization. It cannot be removed here.';
    else card.remove.removeAttribute('title');
  }

  // ---- Rendering ------------------------------------------------------------------
  const VIEWS = {
    all: () => true,
    pinned: (e) => e.pinned,
    enabled: (e) => e.enabled,
    disabled: (e) => !e.enabled,
  };
  const NONE_TEXT = {
    all: 'No extension matches the filter.',
    pinned: 'No pinned extensions. Pin one to show it in your sidebar.',
    enabled: 'No extension is turned on.',
    disabled: 'No extension is turned off.',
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
    const mv2Toggle = $('mv2-toggle');
    if (mv2Toggle) mv2Toggle.setAttribute('aria-checked', String(allowMv2));
    const total = list.length;
    const pinned = list.filter((e) => e.pinned).length;

    const has = total > 0;
    $('toolbar').hidden = !has;
    $('empty').hidden = has;

    const counts = {
      all: total,
      pinned,
      enabled: list.filter((e) => e.enabled).length,
      disabled: list.filter((e) => !e.enabled).length,
    };
    for (const n of document.querySelectorAll('[data-n]')) n.textContent = fmtNum(counts[n.dataset.n]);
    for (const b of document.querySelectorAll('[data-view]')) {
      b.setAttribute('aria-pressed', String(b.dataset.view === view));
    }

    const q = $('filter').value.trim().toLowerCase();
    const shown = list.filter(
      (e) =>
        VIEWS[view](e) &&
        (!q || [e.name, e.shortName, e.description, e.id].some((s) => s.toLowerCase().includes(q))),
    );

    // Drop cards of extensions that are gone.
    const ids = new Set(list.map((e) => e.id));
    for (const [id, card] of cards) {
      if (!ids.has(id)) {
        card.root.remove();
        cards.delete(id);
        disarm(id);
      }
    }

    // Keyed, in-place reorder so focus survives an update.
    const grid = $('grid');
    const nodes = shown.map((e) => {
      const card = cards.get(e.id) || createCard(e.id);
      updateCard(card, e);
      return card.root;
    });
    nodes.forEach((node, i) => {
      if (grid.children[i] !== node) grid.insertBefore(node, grid.children[i] || null);
    });
    while (grid.children.length > nodes.length) grid.lastElementChild.remove();

    const none = $('none');
    none.hidden = !has || shown.length > 0;
    none.setAttribute('dir', 'auto');
    none.textContent = q ? 'No extension matches “' + $('filter').value.trim() + '”.' : NONE_TEXT[view];
    requestAnimationFrame(updateScrollFades);
  }

  for (const b of document.querySelectorAll('[data-view]')) {
    b.addEventListener('click', () => {
      view = b.dataset.view in VIEWS ? b.dataset.view : 'all';
      render();
    });
  }
  $('filter').addEventListener('input', render);

  // ---- Changes ----------------------------------------------------------------------
  const find = (id) => list.find((e) => e.id === id);

  function adopt(snapshot, at) {
    const next = normalize(snapshot);
    if (!next) return false;
    if (at < applied) return true;
    applied = at;
    if (snapshot && typeof snapshot.allowMv2 === 'boolean') allowMv2 = snapshot.allowMv2;
    list = next;
    loaded = true;
    render();
    return true;
  }

  const mv2Btn = $('mv2-toggle');
  if (mv2Btn) {
    mv2Btn.addEventListener('click', () => {
      const nextVal = !allowMv2;
      allowMv2 = nextVal;
      render();
      if (!live) {
        setStatus('preview', 'Preview only · Manifest V2 ' + (nextVal ? 'enabled' : 'disabled'));
        return;
      }
      const at = ++seq;
      send('ass.extensions.setAllowMv2', { allowMv2: nextVal }).then(
        (snapshot) => {
          if (!adopt(snapshot, at)) failed('Could not update MV2 setting', 'no answer');
          else setStatus('saved', nextVal ? 'Legacy MV2 extensions enabled' : 'Legacy MV2 extensions disabled');
        },
        (reason) => {
          allowMv2 = !nextVal;
          render();
          failed('Could not update MV2 setting', reason);
        },
      );
    });
  }

  // Optimistic change: draw `patch` at once, then take the browser's snapshot.
  function change(id, patch, method, args, verb) {
    const ext = find(id);
    if (!ext) return;
    const before = { ...ext };
    Object.assign(ext, patch);
    const card = cards.get(id);
    render();
    if (!live) {
      setStatus('preview', 'Preview only · not saved');
      return;
    }
    if (card) card.root.setAttribute('aria-busy', 'true');
    const at = ++seq;
    send(method, args).then(
      (snapshot) => {
        if (card) card.root.removeAttribute('aria-busy');
        if (!adopt(snapshot, at)) failed(verb, 'no answer from the browser');
      },
      (reason) => {
        if (card) card.root.removeAttribute('aria-busy');
        const now = find(id);
        if (now) Object.assign(now, before);
        render();
        failed(verb, reason);
      },
    );
  }

  function togglePinned(id) {
    const ext = find(id);
    if (!ext) return;
    const pinned = !ext.pinned;
    change(id, { pinned }, 'ass.extensions.setPinned', { id, pinned }, pinned ? 'Not pinned' : 'Not unpinned');
  }

  function toggleEnabled(id) {
    const ext = find(id);
    if (!ext || !ext.mayDisable) return;
    const enabled = !ext.enabled;
    change(id, { enabled }, 'ass.extensions.setEnabled', { id, enabled }, enabled ? 'Not turned on' : 'Not turned off');
  }

  // ---- Remove: two clicks, the second within four seconds ------------------------------
  function disarm(id) {
    clearTimeout(confirmTimers.get(id));
    if (!confirmTimers.delete(id)) return;
    const card = cards.get(id);
    if (!card) return;
    card.remove.textContent = 'Remove';
    delete card.remove.dataset.confirm;
    const ext = find(id);
    if (ext) card.remove.setAttribute('aria-label', 'Remove ' + ext.name);
  }

  function arm(id) {
    for (const other of [...confirmTimers.keys()]) if (other !== id) disarm(other);
    const card = cards.get(id);
    const ext = find(id);
    if (!card || !ext) return;
    card.remove.textContent = 'Confirm remove?';
    card.remove.dataset.confirm = 'true';
    card.remove.setAttribute('aria-label', 'Confirm removing ' + ext.name);
    confirmTimers.set(id, setTimeout(() => disarm(id), CONFIRM_MS));
  }

  // Focus moves to the next card after a removal, so the keyboard keeps its place.
  function focusAfterRemoval(index) {
    const grid = $('grid');
    const next = grid.children[index] || grid.children[index - 1];
    const card = next && [...cards.values()].find((c) => c.root === next);
    if (card) card.pin.focus();
    else if (list.length) $('filter').focus();
    else document.querySelector('.ext-empty-cta').focus();
  }

  function onRemove(id) {
    const ext = find(id);
    if (!ext || !ext.mayDisable) return;
    if (!confirmTimers.has(id)) {
      arm(id);
      return;
    }
    disarm(id);
    const card = cards.get(id);
    const index = card ? [...$('grid').children].indexOf(card.root) : -1;
    const hadFocus = card && card.root.contains(document.activeElement);
    const done = () => {
      if (hadFocus) focusAfterRemoval(Math.max(index, 0));
    };
    if (!live) {
      list = list.filter((e) => e.id !== id);
      render();
      done();
      setStatus('preview', 'Preview only · not removed');
      return;
    }
    if (card) card.root.setAttribute('aria-busy', 'true');
    setStatus('saving', 'Removing…');
    const at = ++seq;
    send('ass.extensions.uninstall', { id }).then(
      (snapshot) => {
        if (card) card.root.removeAttribute('aria-busy');
        if (!adopt(snapshot, at)) {
          failed('Not removed', 'no answer from the browser');
          return;
        }
        if (find(id)) failed('Not removed', 'the browser kept it');
        else {
          setStatus('saved', 'Removed ' + ext.name);
          done();
        }
      },
      (reason) => {
        if (card) card.root.removeAttribute('aria-busy');
        failed('Not removed', reason);
      },
    );
  }

  // ---- Start --------------------------------------------------------------------------
  function load() {
    const at = ++seq;
    send('ass.extensions.list').then(
      (snapshot) => {
        if (!adopt(snapshot, at)) failed('Could not load', 'no answer from the browser');
      },
      (reason) => failed('Could not load', reason),
    );
  }

  assTheme.addWebUIListener('ass-theme-changed', (t) => assTheme.apply(t));
  assTheme.addWebUIListener('ass-extensions-changed', (snap) => adopt(snap, ++seq));

  if (live) {
    send('ass.getTheme').then((t) => assTheme.apply(t), () => {});
    load();
    // An extension installed or removed in another tab shows up on return.
    document.addEventListener('visibilitychange', () => {
      if (!document.hidden) load();
    });
  } else {
    list = params.get('empty') === '1' ? [] : normalize({ extensions: SAMPLES });
    loaded = true;
    render();
  }
})();
