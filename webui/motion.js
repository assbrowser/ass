// Zero-network ReactBits GPU Motion & Micro-Interaction System.
// Pure DOM + WAAPI `transform`/`opacity` (zero `innerHTML`, zero idle rAF/timers,
// Liquid Glass translucent token compliant, `prefers-reduced-motion` safe).
(() => {
  'use strict';

  const isCmdk = () =>
    location.hostname === 'ass-cmdk' || location.pathname.includes('/cmdk/');
  let reducedMql = null;
  try {
    reducedMql = typeof window !== 'undefined' && window.matchMedia
      ? window.matchMedia('(prefers-reduced-motion: reduce)')
      : null;
  } catch {}
  const prefersReduced = () => Boolean(reducedMql && reducedMql.matches);
  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

  // ---------- 1. RubberSegment ----------------------------------------------
  const attachedSegments = new WeakSet();
  function RubberSegment(seg) {
    if (!seg || attachedSegments.has(seg)) return;
    if (seg.classList.contains('engine-picker')) return;
    attachedSegments.add(seg);

    const thumb = document.createElement('span');
    thumb.className = 'ass-rubber-thumb';
    thumb.setAttribute('aria-hidden', 'true');
    seg.prepend(thumb);

    let lastBtn = null;
    let lastRect = null;
    let activeAnim = null;

    const findActive = () =>
      seg.querySelector('button[aria-pressed="true"], button[aria-selected="true"]');

    const measureLocal = (btn) => {
      if (!btn) return null;
      const segRect = seg.getBoundingClientRect();
      const bRect = btn.getBoundingClientRect();
      if (!segRect.width || !bRect.width || !bRect.height) return null;
      return {
        x: bRect.left - segRect.left,
        y: bRect.top - segRect.top,
        w: bRect.width,
        h: bRect.height,
      };
    };

    const sync = (animateMove) => {
      if (!seg.contains(thumb)) seg.prepend(thumb);
      const btn = findActive();
      const r = measureLocal(btn);
      if (!r) {
        seg.classList.remove('ass-has-rubber');
        lastRect = null;
        return;
      }

      seg.classList.add('ass-has-rubber');
      thumb.style.left = `${r.x}px`;
      thumb.style.top = `${r.y}px`;
      thumb.style.width = `${r.w}px`;
      thumb.style.height = `${r.h}px`;

      if (animateMove && lastRect && lastBtn && lastBtn !== btn && !prefersReduced() && !document.hidden) {
        const dx = lastRect.x - r.x;
        const dy = lastRect.y - r.y;
        const sx0 = clamp(lastRect.w / Math.max(1, r.w), 0.35, 2.5);
        const sy0 = clamp(lastRect.h / Math.max(1, r.h), 0.5, 2.0);
        const stretch = Math.min(1.32, Math.max(sx0, 1 + (Math.abs(dx) / Math.max(36, r.w)) * 0.22));
        if (activeAnim) activeAnim.cancel();
        activeAnim = thumb.animate(
          [
            { transform: `translate3d(${dx}px, ${dy}px, 0) scale(${sx0}, ${sy0})` },
            { transform: `translate3d(${dx * 0.18}px, ${dy * 0.18}px, 0) scale(${stretch}, 0.94)`, offset: 0.35 },
            { transform: `translate3d(${-Math.sign(dx) * 1.4}px, 0, 0) scale(0.96, 1.02)`, offset: 0.72 },
            { transform: 'translate3d(0, 0, 0) scale(1, 1)' },
          ],
          { duration: 300, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
        );
        activeAnim.onfinish = () => { activeAnim = null; };
      }

      lastBtn = btn;
      lastRect = r;
    };

    const mo = new MutationObserver(() => sync(true));
    mo.observe(seg, { attributes: true, attributeFilter: ['aria-pressed', 'aria-selected', 'hidden'], subtree: true, childList: true });

    if (typeof ResizeObserver === 'function') {
      const ro = new ResizeObserver(() => sync(false));
      ro.observe(seg);
      for (const b of seg.querySelectorAll('button')) ro.observe(b);
    }

    sync(false);
    return { sync };
  }

  // ---------- 2. SquishSwitch -----------------------------------------------
  const attachedSwitches = new WeakSet();
  function SquishSwitch(sw) {
    if (!sw || attachedSwitches.has(sw)) return;
    attachedSwitches.add(sw);
    const thumb = sw.querySelector('.switch-thumb, .ag-switch-thumb');
    if (!thumb) return;

    let prevChecked = sw.getAttribute('aria-checked') === 'true';
    let dragStart = null;
    let dragged = false;
    let blockNextClick = false;
    let activeAnim = null;

    const bounceThumb = (toChecked) => {
      if (prefersReduced() || document.hidden || !thumb.animate) return;
      const fromX = toChecked ? -14 : 14;
      const dir = toChecked ? 1 : -1;
      if (activeAnim) activeAnim.cancel();
      activeAnim = thumb.animate(
        [
          { transform: `translateX(${toChecked ? 0 : 14}px) scaleX(1.22) scaleY(0.86)` },
          { transform: `translateX(${toChecked ? 14 + dir * 1.5 : dir * 1.5}px) scaleX(0.92) scaleY(1.06)`, offset: 0.65 },
          { transform: `translateX(${toChecked ? 14 : 0}px) scaleX(1) scaleY(1)` },
        ],
        { duration: 240, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
      );
      activeAnim.onfinish = () => { activeAnim = null; };
      void fromX;
    };

    const mo = new MutationObserver(() => {
      const nowChecked = sw.getAttribute('aria-checked') === 'true';
      if (nowChecked !== prevChecked) {
        prevChecked = nowChecked;
        bounceThumb(nowChecked);
      }
    });
    mo.observe(sw, { attributes: true, attributeFilter: ['aria-checked'] });

    sw.addEventListener('pointerdown', (e) => {
      if (e.button !== 0 || sw.disabled) return;
      dragStart = { x: e.clientX, base: sw.getAttribute('aria-checked') === 'true' };
      dragged = false;
      sw.setPointerCapture?.(e.pointerId);
    });

    sw.addEventListener('pointermove', (e) => {
      if (!dragStart) return;
      const dx = e.clientX - dragStart.x;
      if (Math.abs(dx) > 4) {
        dragged = true;
        sw.classList.add('is-dragging');
      }
      if (!dragged) return;
      const travel = sw.classList.contains('ag-switch') ? 15 : 14;
      const baseX = dragStart.base ? travel : 0;
      const nx = clamp(baseX + dx, -2, travel + 2);
      thumb.style.transform = `translateX(${nx.toFixed(1)}px) scaleX(1.08) scaleY(0.93)`;
    });

    const endDrag = (e) => {
      if (!dragStart) return;
      const ds = dragStart;
      const wasDragged = dragged;
      dragStart = null;
      dragged = false;
      sw.classList.remove('is-dragging');
      thumb.style.removeProperty('transform');
      if (!wasDragged) return;
      const dx = e.clientX - ds.x;
      const wantOn = ds.base ? dx > -7 : dx > 7;
      blockNextClick = true;
      setTimeout(() => { blockNextClick = false; }, 0);
      if (wantOn !== ds.base) sw.click();
    };

    sw.addEventListener('pointerup', endDrag);
    sw.addEventListener('pointercancel', endDrag);
    sw.addEventListener('click', (e) => {
      if (blockNextClick && e.isTrusted) {
        e.preventDefault();
        e.stopImmediatePropagation();
      }
    }, true);
  }

  // ---------- 3. GlideSelect (gliding GPU menu synced with <select>) --------
  const attachedSelects = new WeakSet();
  function GlideSelect(select) {
    if (!select || attachedSelects.has(select)) return;
    const wrap = select.closest('.select-wrap') || select.parentElement;
    if (!wrap) return;
    attachedSelects.add(select);

    let menu = null;
    let pill = null;
    let optBtns = [];
    let isOpen = false;
    let activeIdx = 0;

    const closeMenu = (focusSelect) => {
      if (!isOpen || !menu) return;
      isOpen = false;
      wrap.dataset.selectOpen = 'false';
      menu.dataset.open = 'false';
      menu.setAttribute('aria-hidden', 'true');
      const m = menu;
      setTimeout(() => { if (!isOpen && m.parentNode) m.remove(); }, 180);
      menu = null;
      pill = null;
      optBtns = [];
      document.removeEventListener('pointerdown', onDocDown, true);
      document.removeEventListener('keydown', onMenuKey, true);
      if (focusSelect) select.focus();
    };

    const onDocDown = (e) => {
      if (menu && !menu.contains(e.target) && !wrap.contains(e.target)) closeMenu(false);
    };

    const movePill = (idx) => {
      activeIdx = clamp(idx, 0, Math.max(0, optBtns.length - 1));
      const b = optBtns[activeIdx];
      if (!b || !pill) return;
      pill.style.opacity = '1';
      pill.style.height = `${b.offsetHeight}px`;
      pill.style.transform = `translateY(${b.offsetTop}px)`;
    };

    const pickIdx = (idx) => {
      const opt = select.options[idx];
      if (!opt || opt.disabled) return;
      select.value = opt.value;
      select.dispatchEvent(new Event('change', { bubbles: true }));
      closeMenu(true);
    };

    const onMenuKey = (e) => {
      if (!isOpen) return;
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        closeMenu(true);
      } else if (e.key === 'ArrowDown') {
        e.preventDefault();
        movePill(activeIdx + 1);
      } else if (e.key === 'ArrowUp') {
        e.preventDefault();
        movePill(activeIdx - 1);
      } else if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        pickIdx(activeIdx);
      }
    };

    const openMenu = () => {
      if (select.disabled || !select.options.length || isOpen) return;
      isOpen = true;
      wrap.dataset.selectOpen = 'true';

      menu = document.createElement('div');
      menu.className = 'ass-gselect-menu';
      menu.setAttribute('role', 'listbox');
      pill = document.createElement('div');
      pill.className = 'ass-gselect-pill';
      menu.append(pill);

      optBtns = [];
      Array.from(select.options).forEach((opt, i) => {
        const b = document.createElement('button');
        b.type = 'button';
        b.className = 'ass-gselect-opt';
        b.setAttribute('role', 'option');
        const sel = opt.value === select.value;
        b.setAttribute('aria-selected', String(sel));
        b.disabled = opt.disabled;
        const lbl = document.createElement('span');
        lbl.textContent = opt.textContent;
        const chk = window.assIcons
          ? window.assIcons.create('check', { size: 12, stroke: 2 })
          : document.createElement('span');
        b.append(lbl, chk);
        b.addEventListener('pointerenter', () => movePill(i));
        b.addEventListener('click', (ev) => {
          ev.stopPropagation();
          pickIdx(i);
        });
        menu.append(b);
        optBtns.push(b);
      });

      const rect = select.getBoundingClientRect();
      menu.style.minWidth = `${Math.max(150, Math.round(rect.width))}px`;
      menu.dataset.open = 'false';
      document.body.append(menu);

      const mRect = menu.getBoundingClientRect();
      const belowSpace = window.innerHeight - rect.bottom - 12;
      const openTop = belowSpace < mRect.height && rect.top > belowSpace;
      menu.dataset.side = openTop ? 'top' : 'bottom';
      const top = openTop ? Math.max(8, rect.top - mRect.height - 6) : Math.min(window.innerHeight - mRect.height - 8, rect.bottom + 6);
      const left = clamp(rect.left, 8, Math.max(8, window.innerWidth - mRect.width - 8));
      menu.style.top = `${Math.round(top)}px`;
      menu.style.left = `${Math.round(left)}px`;

      const selIdx = Math.max(0, select.selectedIndex);
      movePill(selIdx);
      void menu.offsetHeight;
      menu.dataset.open = 'true';

      document.addEventListener('pointerdown', onDocDown, true);
      document.addEventListener('keydown', onMenuKey, true);
    };

    select.addEventListener('mousedown', (e) => {
      if (e.button !== 0 || select.disabled) return;
      e.preventDefault();
      if (isOpen) closeMenu(true);
      else openMenu();
    });

    select.addEventListener('keydown', (e) => {
      if (e.key === ' ' || e.key === 'Enter' || e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        if (!isOpen) {
          e.preventDefault();
          openMenu();
        }
      }
    });
  }

  // ---------- 4. WarmTooltip (zero-jitter sibling travel tooltips) ----------
  const WARM_CONTAINERS = [
    '.side-top-actions',
    '.hbar .nav-group',
    '.addr-actions',
    '.bar-tools',
    '.top-tools',
    '.lib-rail-foot',
  ];
  let warmGroupBound = false;
  function attachWarmTooltips() {
    if (isCmdk() || warmGroupBound) return;
    const targets = [];
    for (const sel of WARM_CONTAINERS) {
      for (const container of document.querySelectorAll(sel)) {
        for (const btn of container.querySelectorAll('button[title]')) {
          if (btn.classList.contains('pin-unpin') || btn.classList.contains('lib-pin-close')) continue;
          const title = btn.getAttribute('title');
          if (!title) continue;
          btn.dataset.warmTip = title;
          btn.removeAttribute('title');
          targets.push(btn);
        }
      }
    }
    if (!targets.length) return;
    warmGroupBound = true;

    const tip = document.createElement('div');
    tip.className = 'ass-warm-tip';
    tip.setAttribute('role', 'tooltip');
    tip.setAttribute('aria-hidden', 'true');
    document.body.append(tip);

    let coldTimer = 0;
    let coolTimer = 0;
    let warm = false;
    let activeTarget = null;

    const place = (el) => {
      const r = el.getBoundingClientRect();
      tip.textContent = el.dataset.warmTip || '';
      const tr = tip.getBoundingClientRect();
      const below = r.top < tr.height + 16;
      const y = below ? r.bottom + 7 : r.top - tr.height - 7;
      const x = clamp(r.left + r.width / 2 - tr.width / 2, 8, Math.max(8, window.innerWidth - tr.width - 8));
      tip.style.left = `${Math.round(x)}px`;
      tip.style.top = `${Math.round(y)}px`;
    };

    const showFor = (el) => {
      activeTarget = el;
      clearTimeout(coldTimer);
      clearTimeout(coolTimer);
      const present = () => {
        if (activeTarget !== el || !el.isConnected) return;
        place(el);
        tip.dataset.warm = String(warm);
        tip.dataset.open = 'true';
        tip.setAttribute('aria-hidden', 'false');
        warm = true;
      };
      if (warm || prefersReduced()) present();
      else coldTimer = setTimeout(present, 360);
    };

    const hideTip = (el) => {
      if (el && activeTarget !== el) return;
      clearTimeout(coldTimer);
      activeTarget = null;
      tip.dataset.open = 'false';
      tip.setAttribute('aria-hidden', 'true');
      clearTimeout(coolTimer);
      coolTimer = setTimeout(() => { warm = false; }, 320);
    };

    for (const el of targets) {
      el.addEventListener('pointerenter', (e) => {
        if (!e.pointerType || e.pointerType === 'mouse') showFor(el);
      });
      el.addEventListener('pointerleave', () => hideTip(el));
      el.addEventListener('pointerdown', () => hideTip(el));
    }
    window.addEventListener('blur', () => hideTip(null));
    document.addEventListener('keydown', (e) => { if (e.key === 'Escape') hideTip(null); });
  }

  // ---------- 5. Counter (delta tabular-nums animation, non-destructive) -----
  const attachedCounters = new WeakSet();
  function Counter(el) {
    if (!el || attachedCounters.has(el)) return;
    attachedCounters.add(el);
    let prevText = el.textContent;
    const mo = new MutationObserver(() => {
      const nextText = el.textContent;
      if (nextText === prevText) return;
      const hadValue = prevText.trim() !== '' && prevText.trim() !== '—';
      const prevNum = parseFloat(prevText.replace(/[^0-9.-]/g, ''));
      const nextNum = parseFloat(nextText.replace(/[^0-9.-]/g, ''));
      prevText = nextText;
      if (!hadValue || prefersReduced() || document.hidden || !el.animate) return;
      const dir = Number.isFinite(prevNum) && Number.isFinite(nextNum) && nextNum < prevNum ? -4 : 4;
      el.animate(
        [
          { transform: `translateY(${dir}px)`, opacity: 0.55 },
          { transform: 'translateY(0)', opacity: 1 },
        ],
        { duration: 180, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
      );
    });
    mo.observe(el, { characterData: true, childList: true, subtree: true });
  }

  // ---------- 6. GradualBlur (scroll edge mask observer) --------------------
  const attachedScrolls = new WeakSet();
  function GradualBlur(box) {
    if (!box || attachedScrolls.has(box)) return;
    attachedScrolls.add(box);
    const update = () => {
      const top = box.scrollTop > 3;
      const bottom = box.scrollTop + box.clientHeight < box.scrollHeight - 3;
      box.dataset.canScrollTop = String(top);
      box.dataset.canScrollBottom = String(bottom);
    };
    box.addEventListener('scroll', update, { passive: true });
    if (typeof ResizeObserver === 'function') new ResizeObserver(update).observe(box);
    update();
  }

  // ---------- 7. ElasticSlider (range edge rubber pull) ---------------------
  const attachedRanges = new WeakSet();
  function ElasticSlider(range) {
    if (!range || attachedRanges.has(range)) return;
    attachedRanges.add(range);
    let dragging = false;
    let startX = 0;

    range.addEventListener('pointerdown', (e) => {
      dragging = true;
      startX = e.clientX;
    });
    range.addEventListener('pointermove', (e) => {
      if (!dragging || prefersReduced()) return;
      const val = Number(range.value);
      const min = Number(range.min || 0);
      const max = Number(range.max || 100);
      const r = range.getBoundingClientRect();
      let over = 0;
      if (val <= min && e.clientX < r.left) over = e.clientX - r.left;
      else if (val >= max && e.clientX > r.right) over = e.clientX - r.right;
      else void startX;
      if (over !== 0) {
        const stretch = clamp(over * 0.14, -10, 10);
        const sx = 1 + Math.min(0.05, Math.abs(over) * 0.0008);
        range.style.transform = `translate3d(${stretch.toFixed(1)}px, 0, 0) scaleX(${sx.toFixed(3)})`;
      } else if (range.style.transform) {
        range.style.removeProperty('transform');
      }
    });
    const release = () => {
      if (!dragging) return;
      dragging = false;
      if (range.style.transform) {
        const cur = range.style.transform;
        range.style.removeProperty('transform');
        if (!prefersReduced() && range.animate) {
          range.animate([{ transform: cur }, { transform: 'translate3d(0,0,0) scaleX(1)' }], {
            duration: 240,
            easing: 'cubic-bezier(0.22, 1, 0.36, 1)',
          });
        }
      }
    };
    range.addEventListener('pointerup', release);
    range.addEventListener('pointercancel', release);
  }

  // ---------- 8. SwipeToast & FuseButton ------------------------------------
  const attachedToasts = new WeakSet();
  function SwipeToast(toast) {
    if (!toast || attachedToasts.has(toast)) return;
    attachedToasts.add(toast);
    let startY = 0;
    let dy = 0;
    let down = false;

    toast.addEventListener('pointerdown', (e) => {
      if (e.target.closest && e.target.closest('button')) return;
      down = true;
      startY = e.clientY;
      dy = 0;
      toast.setPointerCapture?.(e.pointerId);
    });
    toast.addEventListener('pointermove', (e) => {
      if (!down || prefersReduced()) return;
      dy = e.clientY - startY;
      const eased = dy < 0 ? dy * 0.25 : clamp(dy, 0, 48);
      toast.style.transform = `translateX(-50%) translateY(${eased.toFixed(1)}px)`;
    });
    const finish = () => {
      if (!down) return;
      down = false;
      const dismissBtn = dy > 22 ? toast.querySelector('[data-restore-dismiss]') : null;
      toast.style.removeProperty('transform');
      if (dismissBtn) {
        dismissBtn.click();
      } else if (dy > 22) {
        toast.classList.remove('show', 'is-visible');
        toast.setAttribute('aria-hidden', 'true');
      }
    };
    toast.addEventListener('pointerup', finish);
    toast.addEventListener('pointercancel', finish);
  }

  function FuseButton(btn, durationMs = 3000) {
    if (!btn) return () => {};
    btn.classList.add('ass-fuse-armed');
    const oldTrack = btn.querySelector('.ass-fuse-track');
    if (oldTrack) oldTrack.remove();
    const track = document.createElement('span');
    track.className = 'ass-fuse-track';
    track.setAttribute('aria-hidden', 'true');
    const fill = document.createElement('span');
    fill.className = 'ass-fuse-fill';
    track.append(fill);
    btn.append(track);

    let anim = null;
    if (!prefersReduced() && fill.animate) {
      anim = fill.animate([{ transform: 'scaleX(1)' }, { transform: 'scaleX(0)' }], {
        duration: durationMs,
        easing: 'linear',
        fill: 'forwards',
      });
      const onVis = () => {
        if (!anim) return;
        if (document.hidden) anim.pause();
        else anim.play();
      };
      document.addEventListener('visibilitychange', onVis);
      btn.addEventListener('pointerenter', () => anim && anim.pause());
      btn.addEventListener('pointerleave', () => anim && !document.hidden && anim.play());
    }
    return () => {
      if (anim) anim.cancel();
      track.remove();
      btn.classList.remove('ass-fuse-armed');
    };
  }

  // ---------- 10. Agent Telemetry Widgets (Lattice / CallChip / Thought) ----
  function LatticeLoader(target, { working = false } = {}) {
    const el = target || document.createElement('span');
    el.classList.add('ass-lattice');
    el.dataset.working = String(Boolean(working));
    el.setAttribute('aria-hidden', 'true');
    if (el.childElementCount !== 9) {
      const cells = Array.from({ length: 9 }, () => document.createElement('i'));
      el.replaceChildren(...cells);
    }
    return el;
  }

  function CallChip(opts = {}) {
    const root = document.createElement('div');
    root.className = 'ass-call-chip';
    const fill = document.createElement('span');
    fill.className = 'ass-call-chip-fill';
    const ico = window.assIcons ? window.assIcons.create(opts.icon || 'terminal', { size: 12 }) : document.createElement('span');
    const txt = document.createElement('span');
    txt.textContent = opts.label || '';
    root.append(fill, ico, txt);
    return {
      el: root,
      setStatus(s) {
        root.dataset.status = s;
        fill.style.transform = s === 'done' ? 'scaleX(1)' : s === 'running' ? 'scaleX(0.75)' : 'scaleX(0)';
      },
    };
  }

  function ThoughtLine(el, { working = false } = {}) {
    if (!el) return;
    el.classList.add('ass-thought-line');
    el.dataset.working = String(Boolean(working));
  }

  // ---------- 11. SpecularButton & SpotlightCard (0-rAF radial light) -------
  const attachedSpots = new WeakSet();
  function attachPointerLight(el, cls) {
    if (!el || attachedSpots.has(el) || prefersReduced()) return;
    attachedSpots.add(el);
    el.classList.add(cls);
    let active = false;
    el.addEventListener('pointerenter', (e) => {
      if (e.pointerType && e.pointerType !== 'mouse') return;
      active = true;
      el.dataset.spotActive = 'true';
    });
    el.addEventListener('pointermove', (e) => {
      if (!active) return;
      const r = el.getBoundingClientRect();
      el.style.setProperty('--spot-x', `${Math.round(e.clientX - r.left)}px`);
      el.style.setProperty('--spot-y', `${Math.round(e.clientY - r.top)}px`);
    });
    el.addEventListener('pointerleave', () => {
      active = false;
      delete el.dataset.spotActive;
    });
  }

  // ---------- 12. AnimatedList (non-cmdk list row micro-motion) -------------
  const attachedLists = new WeakSet();
  function AnimatedList(list) {
    if (!list || attachedLists.has(list) || isCmdk()) return;
    attachedLists.add(list);
    list.classList.add('ass-anim-list');
    const tagRows = () => {
      for (const ch of list.children) {
        if (ch.nodeType === 1) ch.classList.add('ass-list-row-hover');
      }
    };
    const mo = new MutationObserver(tagRows);
    mo.observe(list, { childList: true });
    tagRows();
  }

  // ---------- Global Attach / Refresh ---------------------------------------
  function refresh() {
    if (isCmdk()) return;

    document.querySelectorAll('.sh-seg, .seg').forEach(RubberSegment);
    document.querySelectorAll('.switch, .ag-switch').forEach(SquishSwitch);
    document.querySelectorAll('select.sh-select, select.lib-select').forEach(GlideSelect);
    attachWarmTooltips();

    document
      .querySelectorAll('.ram-readout, [data-ram-summary], #live-count, .dl-seg-n, .hi-seg-n, .ext-seg-n, #pw-count, #pw-never-count, #spaces-count, #count, #search-count')
      .forEach(Counter);

    document
      .querySelectorAll('.sh-body, .lib-scroll, .hi-scroll, .ag-body')
      .forEach(GradualBlur);

    document.querySelectorAll('input[type="range"].sh-range').forEach(ElasticSlider);
    document.querySelectorAll('.chrome-toast, .chrome-restore-toast, .ag-toast').forEach(SwipeToast);

    document.querySelectorAll('.sh-btn.solid, .ag-cta').forEach((el) => attachPointerLight(el, 'ass-specular'));
    document
      .querySelectorAll('.welcome .choice, .welcome .tile, .ag-app, .hero-banner, .layout-card, .ext-card, .lib-ext')
      .forEach((el) => attachPointerLight(el, 'ass-spotlight'));

    document
      .querySelectorAll('.hi-list, .dl-list, .lib-list, .pw-list, .ag-feed, #search-results-list')
      .forEach(AnimatedList);

    // Enhance Whisper Bar + Agent HUD subline with zero-idle ThoughtLine when working.
    const wSub = document.querySelector('[data-whisper-sub]');
    if (wSub) {
      ThoughtLine(wSub, { working: document.body.dataset.agent === 'working' });
    }
  }

  let scheduledRefresh = false;
  function scheduleRefresh() {
    if (scheduledRefresh || isCmdk()) return;
    scheduledRefresh = true;
    queueMicrotask(() => {
      scheduledRefresh = false;
      refresh();
    });
  }

  function startObserver() {
    if (isCmdk() || !document.body) return;
    const bodyMo = new MutationObserver((muts) => {
      for (const m of muts) {
        if (m.type === 'childList' && m.addedNodes.length) {
          scheduleRefresh();
          return;
        }
        if (m.type === 'attributes' && m.target === document.body && m.attributeName === 'data-agent') {
          const wSub = document.querySelector('[data-whisper-sub]');
          if (wSub) ThoughtLine(wSub, { working: document.body.dataset.agent === 'working' });
        }
      }
    });
    bodyMo.observe(document.body, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ['data-agent'],
    });
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', () => {
      refresh();
      startObserver();
    }, { once: true });
  } else {
    refresh();
    startObserver();
  }

  // Hook armed confirm buttons (Extensions Remove / Library Remove / History Clear).
  document.addEventListener('click', (e) => {
    const btn = e.target.closest && e.target.closest('.ext-remove, .lib-act[data-key^="remove:"]');
    if (!btn) return;
    requestAnimationFrame(() => {
      if (btn.dataset.confirm === 'true' || btn.classList.contains('is-armed')) {
        FuseButton(btn, 3200);
      }
    });
  }, true);

  window.assMotion = {
    refresh,
    RubberSegment,
    SquishSwitch,
    GlideSelect,
    WarmTooltip: attachWarmTooltips,
    Counter,
    GradualBlur,
    ElasticSlider,
    SwipeToast,
    FuseButton,
    LatticeLoader,
    CallChip,
    StatusMark: (ok) => window.assIcons ? window.assIcons.create(ok ? 'check' : 'x', { stroke: 2 }) : null,
    ThoughtLine,
    SpecularButton: (el) => attachPointerLight(el, 'ass-specular'),
    SpotlightCard: (el) => attachPointerLight(el, 'ass-spotlight'),
    BranchedMenu: (el) => el && el.classList.add('ass-branch-tree'),
    Folder: (el) => el && el.classList.add('ass-folder-hover'),
    AnimatedList,
  };
})();
