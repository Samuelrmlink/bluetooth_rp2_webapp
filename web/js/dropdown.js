// A popup for <select> elements.
//
// The browser's own dropdown is a separate window the page cannot see
// into: once it is open, no key we bind reaches it, so h/j/k/l cannot walk
// it, and any DOM mutation to its <option> list (as peer/device windows
// register or deregister) makes browser engines reset the native popup's
// scroll position back to the top.
//
// This draws the option list in the page instead — Space or Enter on any
// focused <select>, a click/tap on a pane picker (.pane-pick), or a tap on
// a <select> inside a mobile modal opens it; j/k or arrows move the
// highlight, Enter/Space/l pick, Esc/h cancel, and clicking an option picks
// it too. Live <select> updates reconcile in place and anchor the scroll
// viewport to the top visible item so scrolling never jumps back to the top.
//
// Picking sets the <select>'s value and fires `input` and `change`, so the
// code listening to that <select> cannot tell the difference.

import { makeSheet } from './sheet.js';

const MOBILE_MAX = 767;
const TAP_SLOP_PX = 8;

const coarse = () => typeof window !== 'undefined' && typeof window.matchMedia === 'function'
  && window.matchMedia('(pointer: coarse)').matches;

const isMobileSheet = () => {
  if (typeof window === 'undefined') return false;
  if (typeof window.matchMedia === 'function') {
    return window.matchMedia(`(max-width: ${MOBILE_MAX}px)`).matches;
  }
  return Number(window.innerWidth) > 0 && window.innerWidth <= MOBILE_MAX;
};

function swallowNextClick() {
  if (typeof document === 'undefined' || typeof document.removeEventListener !== 'function') return;
  const stop = (ev) => { ev.preventDefault?.(); ev.stopPropagation?.(); done(); };
  const disarm = () => done();
  const done = () => {
    clearTimeout(timer);
    document.removeEventListener('click', stop, true);
    document.removeEventListener('pointerdown', disarm, true);
  };
  document.addEventListener('click', stop, true);
  document.addEventListener('pointerdown', disarm, true);
  const timer = setTimeout(done, 400);
}

const usesCustomPopup = (sel) => !!(sel && (sel._trigger || sel.classList?.contains('pane-pick') || (coarse() && sel.closest?.('.modal'))));

// The tap/click may land on a .pane-pick-btn trigger, on the <select>, or on
// the <label> wrapped around a <select> (the settings device row is a label).
function selectOf(target) {
  const el = typeof Element !== 'undefined' && target instanceof Element ? target : target?.parentElement;
  if (!el) return null;
  const btn = el.closest?.('.pane-pick-btn');
  if (btn?._select) return btn._select.disabled ? null : btn._select;
  const direct = el.closest?.('select');
  if (direct) return direct.disabled ? null : direct;
  const label = el.closest?.('label');
  if (!label) return null;
  const via = label.htmlFor ? document.getElementById(label.htmlFor) : null;
  const sel = via?.tagName === 'SELECT' ? via : label.querySelector?.('select');
  return sel && !sel.disabled ? sel : null;
}

const FILTER_STORE_KEY = 'btgw.picker.filters.v2';

function loadHiddenFilters() {
  try {
    const raw = typeof localStorage !== 'undefined' ? localStorage.getItem(FILTER_STORE_KEY) : null;
    if (!raw) return { boards: new Set(), categories: new Set() };
    const parsed = JSON.parse(raw);
    return {
      boards: new Set(Array.isArray(parsed?.boards) ? parsed.boards.map(String) : []),
      categories: new Set(Array.isArray(parsed?.categories) ? parsed.categories.map(String) : []),
    };
  } catch {
    return { boards: new Set(), categories: new Set() };
  }
}

function saveHiddenFilters(hidden) {
  try {
    if (typeof localStorage === 'undefined') return;
    localStorage.setItem(FILTER_STORE_KEY, JSON.stringify({
      boards: [...hidden.boards],
      categories: [...hidden.categories],
    }));
  } catch {}
}

function deriveCategory(opt, groupLabel) {
  const explicit = opt.dataset?.category;
  if (explicit) return explicit;
  let cat = String(groupLabel || '');
  const peer = opt.dataset?.peer || '';
  if (peer && cat.endsWith(` [${peer}]`)) cat = cat.slice(0, -(peer.length + 3)).trim();
  if (!cat && opt.value) return 'Other';
  return cat;
}

export class Dropdown {
  constructor() {
    this._select = null;
    this._items = [];
    this._values = [];
    this._optIndices = [];
    this._index = 0;
    this._mo = null;
    this._sig = '';
    this._barSig = '';
    this._openBelow = true;
    this._hidden = loadHiddenFilters();
    this._showStopped = false;
    this._probing = false;
    this._probed = []; // non-registered PEX windows discovered by app.queryWindows()
    this._probeNote = '';
    this._probeGen = 0;
    this._sheetMode = false;
    this._swipedInside = false;
    this._openedAt = 0;
    this._awaitingPostOpenTap = false;

    this._backdrop = document.createElement('div');
    this._backdrop.className = 'sheet-backdrop dropdown-backdrop';
    this._backdrop.hidden = true;
    document.body.appendChild(this._backdrop);

    this._el = document.createElement('div');
    this._el.id = 'dropdown';
    this._el.className = 'dropdown';
    this._el.setAttribute('role', 'listbox');
    this._el.hidden = true;

    this._chrome = document.createElement('div');
    this._chrome.className = 'sheet-chrome';
    this._chrome.hidden = true;
    this._grab = document.createElement('div');
    this._grab.className = 'sheet-grab';
    this._grab.setAttribute('aria-hidden', 'true');
    this._header = document.createElement('div');
    this._header.className = 'sheet-header';
    this._titleEl = document.createElement('span');
    this._titleEl.className = 'sheet-title';
    this._closeBtn = document.createElement('button');
    this._closeBtn.type = 'button';
    this._closeBtn.className = 'modal-close sheet-close';
    this._closeBtn.setAttribute('aria-label', 'Close');
    this._closeBtn.textContent = '\u00d7';
    let closePtr = null;
    this._closeBtn.addEventListener('pointerdown', (e) => {
      closePtr = { id: e.pointerId, x: e.clientX, y: e.clientY };
      try { this._closeBtn.setPointerCapture?.(e.pointerId); } catch {}
      e?.stopPropagation?.();
    });
    const endClose = (e) => {
      if (!closePtr || (e.pointerId != null && closePtr.id != null && e.pointerId !== closePtr.id)) return;
      const p = closePtr;
      closePtr = null;
      if (e.type === 'pointerup' && Math.hypot((e.clientX ?? p.x) - p.x, (e.clientY ?? p.y) - p.y) < 36) {
        if (e?.cancelable) e.preventDefault?.();
        e?.stopPropagation?.();
        swallowNextClick();
        this.close(false);
      }
    };
    window.addEventListener('pointerup', endClose, true);
    window.addEventListener('pointercancel', endClose, true);
    this._closeBtn.addEventListener('click', (e) => {
      closePtr = null;
      e?.stopPropagation?.();
      this.close(false);
    });
    this._header.append(this._titleEl, this._closeBtn);
    this._chrome.append(this._grab, this._header);

    this._sheet = makeSheet(this._el, {
      handles: [this._grab, this._header],
      enabled: () => this._sheetMode,
      expandable: true,
      onDismiss: () => this.close(false),
    });

    this._bar = document.createElement('div');
    this._bar.className = 'dropdown-bar';
    this._bar.hidden = true;
    this._bar.addEventListener('click', (e) => {
      const btn = e.target.closest?.('.dropdown-toggle');
      if (!btn) return;
      e.preventDefault();
      e.stopPropagation();
      const kind = btn.dataset.filterKind;
      const key = btn.dataset.filterKey;
      if (kind === 'board') {
        if (key === '__all__') this.clearHidden('boards');
        else this.toggleFilter('boards', key);
      } else if (kind === 'category') {
        if (key === '__all__') this.clearHidden('categories');
        else this.toggleFilter('categories', key);
      } else if (kind === 'stopped') {
        this.setShowStopped(!this._showStopped);
      }
    });

    this._list = document.createElement('div');
    this._list.className = 'dropdown-list';
    this._el.append(this._chrome, this._bar, this._list);
    document.body.appendChild(this._el);

    // Guard against swiping/scrolling inside an open dropdown accidentally
    // triggering a click on a row or closing the menu. Never block .sheet-close.
    let innerPtr = null;
    this._el.addEventListener('pointerdown', (e) => {
      this._awaitingPostOpenTap = false;
      if (e.target?.closest?.('.sheet-close')) return;
      innerPtr = { id: e.pointerId, x: e.clientX, y: e.clientY, moved: false };
      this._swipedInside = false;
    }, true);
    window.addEventListener('pointermove', (e) => {
      if (!innerPtr || e.pointerId !== innerPtr.id) return;
      if (Math.hypot(e.clientX - innerPtr.x, e.clientY - innerPtr.y) >= TAP_SLOP_PX) {
        innerPtr.moved = true;
        this._swipedInside = true;
      }
    }, true);
    const clearInner = (e) => {
      if (!innerPtr || e.pointerId !== innerPtr.id) return;
      const moved = innerPtr.moved;
      innerPtr = null;
      if (moved) {
        this._swipedInside = true;
        setTimeout(() => { this._swipedInside = false; }, 120);
      }
    };
    window.addEventListener('pointerup', clearInner, true);
    window.addEventListener('pointercancel', clearInner, true);

    // Backdrop dismissal in mobile sheet mode: ONLY a clean tap whose pointerdown
    // actually started on the backdrop (after the sheet opened) dismisses it.
    // Never dismiss on a trailing synthetic click from the trigger button that just opened us!
    let bdPtr = null;
    this._backdrop.addEventListener('pointerdown', (e) => {
      if (e.target !== this._backdrop) return;
      if (typeof performance !== 'undefined' && performance.now() - this._openedAt < 250) return;
      bdPtr = { id: e.pointerId, x: e.clientX, y: e.clientY, moved: false };
    });
    window.addEventListener('pointermove', (e) => {
      if (!bdPtr || e.pointerId !== bdPtr.id) return;
      if (Math.hypot(e.clientX - bdPtr.x, e.clientY - bdPtr.y) >= TAP_SLOP_PX) bdPtr.moved = true;
    }, true);
    const endBd = (e) => {
      if (!bdPtr || e.pointerId !== bdPtr.id) return;
      const p = bdPtr;
      bdPtr = null;
      if (!p.moved && e.type === 'pointerup' && this.isOpen && this._sheetMode) {
        if (e.cancelable) e.preventDefault();
        swallowNextClick();
        this.close(false);
      }
    };
    window.addEventListener('pointerup', endBd, true);
    window.addEventListener('pointercancel', endBd, true);

    // Intercept clicks/taps on pane pickers (all platforms) and coarse taps
    // inside modals so our scroll-anchored in-page popup opens instead of the
    // native OS <select> menu. Clicking an already-open picker toggles it off.
    // On touch/pen pointers (or inside a modal header), wait for pointerup with
    // < 8px movement so swiping near/over the Settings device selector drags the
    // modal/sheet instead of accidentally opening the dropdown.
    let pendingTap = null;

    const togglePopup = (sel, fromTouch = false) => {
      if (this.isOpen && this._select === sel) {
        this.close(false);
        return;
      }
      const focusEl = sel._trigger || (coarse() ? null : sel);
      focusEl?.focus?.({ preventScroll: true });
      this.open(sel);
      if (fromTouch && this._sheetMode) {
        this._awaitingPostOpenTap = true;
      }
    };

    const handleOpenPointer = (e) => {
      if (e.button !== 0) return;
      const sel = selectOf(e.target);
      if (usesCustomPopup(sel)) {
        const isTouch = !!(e.pointerType && e.pointerType !== 'mouse');
        // On touch/pen pointers, wait for pointerup with < 8px movement so:
        // 1. Swiping over a picker or modal header never pops open the sheet.
        // 2. The bottom sheet appears AFTER finger-up so iOS/Android's trailing
        //    synthetic click cannot land on a .dropdown-item and immediately close it.
        if (isTouch) {
          pendingTap = { sel, id: e.pointerId, x: e.clientX, y: e.clientY, moved: false };
          return;
        }
        e.preventDefault();
        e.stopPropagation();
        togglePopup(sel, false);
        return;
      }
      if (this.isOpen && !this._sheetMode && !this._el.contains(e.target)) this.close(false);
    };

    if (typeof window !== 'undefined' && 'PointerEvent' in window) {
      document.addEventListener('pointerdown', handleOpenPointer, true);
      window.addEventListener('pointermove', (e) => {
        if (!pendingTap || e.pointerId !== pendingTap.id) return;
        if (Math.hypot(e.clientX - pendingTap.x, e.clientY - pendingTap.y) >= TAP_SLOP_PX) {
          pendingTap.moved = true;
        }
      }, true);
      window.addEventListener('pointerup', (e) => {
        if (!pendingTap || e.pointerId !== pendingTap.id) return;
        const p = pendingTap;
        pendingTap = null;
        if (p.moved) return;
        e.preventDefault();
        e.stopPropagation();
        swallowNextClick();
        togglePopup(p.sel, true);
      }, true);
      window.addEventListener('pointercancel', (e) => {
        if (pendingTap && e.pointerId === pendingTap.id) pendingTap = null;
      }, true);
      // Firefox and WebKit open the native <select> on mousedown even when
      // pointerdown was preventDefault()'d, so suppress mousedown too without
      // toggling twice.
      document.addEventListener('mousedown', (e) => {
        if (e.button !== 0) return;
        const sel = selectOf(e.target);
        if (usesCustomPopup(sel)) {
          e.preventDefault();
          e.stopPropagation();
        }
      }, true);
      document.addEventListener('click', (e) => {
        const sel = selectOf(e.target);
        if (usesCustomPopup(sel)) {
          e.preventDefault();
          e.stopPropagation();
        }
      }, true);
    } else {
      document.addEventListener('mousedown', handleOpenPointer, true);
    }

    window.addEventListener('resize', () => {
      if (!this.isOpen) return;
      this._applyMode();
      this._place(false);
    });
    window.addEventListener('scroll', (e) => {
      if (!this.isOpen || this._sheetMode) return;
      const t = e.target;
      if (t === this._el || t === this._list || (typeof Node !== 'undefined' && t instanceof Node && this._el.contains(t))) return;
      const anchor = this._select?._trigger || this._select;
      const moves = t === window || t === document || t === document.documentElement || t === document.body
        || !anchor || (typeof t?.contains === 'function' && t.contains(anchor));
      if (!moves) return;
      this.close(false);
    }, true);
    this._list.addEventListener('click', (e) => {
      if (this._awaitingPostOpenTap) {
        // Ignore any synthetic ghost click left over from the opening touch tap
        // that did not originate from a fresh pointerdown inside the sheet.
        e.preventDefault();
        e.stopPropagation();
        return;
      }
      if (this._swipedInside) {
        this._swipedInside = false;
        e.preventDefault();
        e.stopPropagation();
        return;
      }
      const probedEl = e.target.closest?.('.dropdown-item-probed');
      if (probedEl) {
        const rec = probedEl._probedRec;
        if (!rec?.canStart) return;
        e.preventDefault();
        e.stopPropagation();
        this._startProbed(rec, probedEl);
        return;
      }
      const item = e.target.closest?.('.dropdown-item');
      if (!item || item.getAttribute('aria-disabled') === 'true') return;
      this._index = Number(item.dataset.index);
      // Window selector modal dismisses immediately on picking a window so the
      // chosen window is shown right away; other narrow-phone <select> sheets stay open.
      if (this._sheetMode && !this._isPanePicker()) {
        this._commitSelection(this._select, this._optIndices[this._index]);
        this._highlight({ scroll: false });
        return;
      }
      this.close(true);
    });
  }

  get isOpen() {
    return !this._el.hidden;
  }

  _isPanePicker(sel = this._select) {
    return !!(sel && (sel._trigger || sel.classList?.contains('pane-pick')));
  }

  isVisible(kind, key) {
    const set = this._hidden[kind];
    return set ? !set.has(key) : true;
  }

  setFilter(kind, key, visible) {
    const set = this._hidden[kind];
    if (!set) return;
    const hide = !visible;
    const had = set.has(key);
    if (hide === had) return;
    if (hide) set.add(key);
    else set.delete(key);
    saveHiddenFilters(this._hidden);
    if (this.isOpen) this.refresh();
  }

  toggleFilter(kind, key) {
    this.setFilter(kind, key, !this.isVisible(kind, key));
  }

  clearHidden(kind) {
    const set = this._hidden[kind];
    if (!set || !set.size) return;
    set.clear();
    saveHiddenFilters(this._hidden);
    if (this.isOpen) this.refresh();
  }

  async setShowStopped(on) {
    const next = !!on;
    this._showStopped = next;
    this._probeGen++;
    if (!next) {
      this._probing = false;
      this._probed = [];
      this._probeNote = '';
      if (this.isOpen) this.refresh();
      return;
    }
    const app = typeof window !== 'undefined' ? window.__btgwApp : null;
    if (!app?.queryWindows) {
      if (this.isOpen) this.refresh();
      return;
    }
    const gen = this._probeGen;
    this._probing = true;
    this._probeNote = '';
    if (this.isOpen) this.refresh();
    try {
      const res = await app.queryWindows({
        includeStopped: true,
        includeBuiltin: false,
      });
      if (gen !== this._probeGen || !this.isOpen) return;
      this._probeNote = res?.transportMessage || '';
      this._probed = (res?.windows || []).filter((w) => !w.registered && w.backend !== 'unavailable');
    } catch {
      if (gen !== this._probeGen) return;
      this._probed = [];
      this._probeNote = '';
    } finally {
      if (gen === this._probeGen) {
        this._probing = false;
        if (this.isOpen) this.refresh();
      }
    }
  }

  async _startProbed(rec, el) {
    const app = typeof window !== 'undefined' ? window.__btgwApp : null;
    if (!app?.startWindowBackend || !rec?.canStart) return;
    const badge = el.querySelector?.('.dropdown-badge');
    if (badge) badge.textContent = 'Starting…';
    const sel = this._select;
    const r = await app.startWindowBackend(rec);
    if (r?.ok) {
      this._probed = this._probed.filter((w) => w.id !== rec.id);
      if (this.isOpen) this.refresh();
      if (sel?.isConnected) {
        const idx = [...sel.options].findIndex((o) => o.value === rec.id);
        if (idx >= 0) {
          sel.selectedIndex = idx;
          sel.dispatchEvent(new Event('input', { bubbles: true }));
          sel.dispatchEvent(new Event('change', { bubbles: true }));
          this.close(false);
        }
      }
    } else if (badge) {
      badge.textContent = r?.error || 'failed';
    }
  }

  _applyMode() {
    const mobile = isMobileSheet();
    this._sheetMode = mobile;
    this._el.classList.toggle('is-sheet', mobile);
    this._chrome.hidden = !mobile;
    this._backdrop.hidden = !mobile || !this.isOpen;
    if (mobile) {
      const st = this._el.style;
      st.top = st.left = st.minWidth = st.maxWidth = st.maxHeight = '';
    } else {
      this._sheet.reset();
    }
  }

  open(select) {
    if (!select || !select.options?.length) return false;
    this.close(false);
    this._select = select;
    this._sig = '';
    this._barSig = '';
    this._titleEl.textContent = this._isPanePicker(select)
      ? 'Select Window'
      : (select.getAttribute?.('aria-label') || select.title || 'Select');
    this._render(null);
    const mapped = this._optIndices.indexOf(select.selectedIndex);
    this._index = mapped >= 0 ? mapped : Math.max(0, Math.min(0, this._items.length - 1));
    this._sheet.reset();
    this._openedAt = typeof performance !== 'undefined' ? performance.now() : 0;
    this._awaitingPostOpenTap = false;
    this._el.hidden = false;
    select._trigger?.setAttribute?.('aria-expanded', 'true');
    this._applyMode();
    this._place(true);
    this._highlight({ scroll: true });
    if (typeof MutationObserver === 'function') {
      this._mo = new MutationObserver(() => this.refresh());
      this._mo.observe(select, {
        childList: true,
        subtree: true,
        characterData: true,
        attributes: true,
        attributeFilter: ['label', 'disabled', 'value', 'data-peer', 'data-category'],
      });
    }
    return true;
  }

  // Updates an open popup in place when its backing <select> gains, loses, or
  // retitles options (or when filter toggles change), preserving both the
  // highlighted option (by value) and the user's scroll viewport.
  refresh() {
    if (!this.isOpen || !this._select) return;
    if (!this._select.isConnected || !this._select.options?.length) {
      this.close(false);
      return;
    }
    const prevVal = this._values[this._index];
    const prevScroll = this._list.scrollTop || 0;
    const anchor = this._captureAnchor(prevScroll);
    const changed = this._render(prevVal);
    if (!changed) return;
    this._place(false);
    this._highlight({ scroll: false });
    this._restoreAnchor(anchor, prevScroll);
  }

  _captureAnchor(scrollTop) {
    if (scrollTop <= 0 || !this._items.length) return { atTop: true, candidates: [] };
    let first = -1;
    for (let i = 0; i < this._items.length; i++) {
      const it = this._items[i];
      const top = it.offsetTop || 0;
      const h = it.offsetHeight || 0;
      if (top + h > scrollTop || (h === 0 && top >= scrollTop)) {
        first = i;
        break;
      }
    }
    if (first < 0) first = this._items.length - 1;
    const candidates = [];
    for (const k of [first, first + 1, first - 1]) {
      if (k < 0 || k >= this._items.length) continue;
      candidates.push({
        value: this._values[k],
        delta: (this._items[k].offsetTop || 0) - scrollTop,
      });
    }
    return { atTop: false, candidates };
  }

  _restoreAnchor(anchor, prevScroll) {
    if (!anchor || anchor.atTop || !this._items.length) {
      this._list.scrollTop = 0;
      return;
    }
    for (const c of anchor.candidates) {
      const idx = this._values.indexOf(c.value);
      if (idx >= 0) {
        const nextTop = (this._items[idx].offsetTop || 0) - c.delta;
        const maxScroll = Math.max(0, (this._list.scrollHeight || 0) - (this._list.clientHeight || 0));
        this._list.scrollTop = maxScroll > 0 ? Math.max(0, Math.min(nextTop, maxScroll)) : Math.max(0, nextTop);
        return;
      }
    }
    const maxScroll = Math.max(0, (this._list.scrollHeight || 0) - (this._list.clientHeight || 0));
    this._list.scrollTop = maxScroll > 0 ? Math.max(0, Math.min(prevScroll, maxScroll)) : Math.max(0, prevScroll);
  }

  _renderBar(boards, categories) {
    const showBoards = boards.length >= 1;
    const showCats = categories.length >= 1;
    if (!showBoards && !showCats) {
      this._bar.hidden = true;
      if (this._barSig) {
        this._bar.replaceChildren();
        this._barSig = '';
      }
      return;
    }
    this._bar.hidden = false;
    const bSig = showBoards
      ? boards.map((b) => `${b.key}:${this.isVisible('boards', b.key) ? 1 : 0}`).join(',')
      : '';
    const cSig = showCats
      ? categories.map((c) => `${c}:${this.isVisible('categories', c) ? 1 : 0}`).join(',')
      : '';
    const canProbe = typeof window !== 'undefined' && typeof window.__btgwApp?.queryWindows === 'function';
    const nextBarSig = `${bSig}|${cSig}|s:${canProbe ? (this._showStopped ? (this._probing ? 2 : 1) : 0) : -1}`;
    if (nextBarSig === this._barSig) return;
    this._barSig = nextBarSig;

    const makeChip = (kind, key, label, pressed, title, extraCls = '') => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = extraCls ? `dropdown-toggle ${extraCls}` : 'dropdown-toggle';
      btn.dataset.filterKind = kind;
      btn.dataset.filterKey = key;
      btn.textContent = label;
      if (title) btn.title = title;
      if (pressed != null) btn.setAttribute('aria-pressed', pressed ? 'true' : 'false');
      return btn;
    };

    const rows = [];
    if (showBoards) {
      const row = document.createElement('div');
      row.className = 'dropdown-filter-row';
      const lbl = document.createElement('span');
      lbl.className = 'dropdown-filter-lbl';
      lbl.textContent = 'Board';
      row.appendChild(lbl);
      let anyHidden = false;
      for (const b of boards) {
        const on = this.isVisible('boards', b.key);
        if (!on) anyHidden = true;
        row.appendChild(makeChip('board', b.key, b.label, on, b.title));
      }
      if (anyHidden) row.appendChild(makeChip('board', '__all__', 'All', null, 'Show all boards', 'dropdown-toggle-reset'));
      rows.push(row);
    }
    if (showCats) {
      const row = document.createElement('div');
      row.className = 'dropdown-filter-row';
      const lbl = document.createElement('span');
      lbl.className = 'dropdown-filter-lbl';
      lbl.textContent = 'Category';
      row.appendChild(lbl);
      let anyHidden = false;
      for (const c of categories) {
        const on = this.isVisible('categories', c);
        if (!on) anyHidden = true;
        row.appendChild(makeChip('category', c, c, on, `Show or hide ${c} windows`));
      }
      if (anyHidden) row.appendChild(makeChip('category', '__all__', 'All', null, 'Show all categories', 'dropdown-toggle-reset'));
      if (canProbe) {
        row.appendChild(makeChip(
          'stopped',
          '__stopped__',
          this._probing ? 'Stopped…' : 'Stopped',
          this._showStopped,
          'Query local and LAN boards for stopped or missing-backend PEX windows',
        ));
      }
      rows.push(row);
    }
    this._bar.replaceChildren(...rows);
  }

  // Reconciles the popup's rows in place against select's children so touch
  // momentum scrolling and mouse hovering aren't interrupted by full DOM wipes.
  // Returns true if the rendered structure or labels changed.
  _render(keepValue) {
    const select = this._select;
    const filterable = this._isPanePicker(select);

    // First pass: collect available boards & categories in option order.
    const boards = [];
    const seenBoards = new Set();
    const categories = [];
    const seenCats = new Set();
    if (filterable) {
      const addMeta = (o, groupLabel) => {
        if (!o.value) return;
        const peer = o.dataset?.peer || '';
        const bKey = peer || 'local';
        if (!seenBoards.has(bKey)) {
          seenBoards.add(bKey);
          boards.push({
            key: bKey,
            label: peer || 'Local',
            title: peer ? `Show or hide windows from ${peer}` : 'Show or hide this board’s windows',
          });
        }
        const cat = deriveCategory(o, groupLabel);
        if (cat && !seenCats.has(cat)) {
          seenCats.add(cat);
          categories.push(cat);
        }
      };
      for (const child of select.children) {
        if (child.tagName === 'OPTGROUP') {
          for (const o of child.children) if (o.tagName === 'OPTION') addMeta(o, child.label);
        } else if (child.tagName === 'OPTION') {
          addMeta(child, '');
        }
      }
      // Keep Local first in the board chip row when present.
      const li = boards.findIndex((b) => b.key === 'local');
      if (li > 0) boards.unshift(...boards.splice(li, 1));
      this._renderBar(boards, categories);
    } else {
      this._bar.hidden = true;
    }

    const optionAllowed = (o, groupLabel) => {
      if (!filterable || !o.value) return true;
      const bKey = o.dataset?.peer || 'local';
      if (boards.length >= 1 && !this.isVisible('boards', bKey)) return false;
      const cat = deriveCategory(o, groupLabel);
      if (categories.length >= 1 && cat && !this.isVisible('categories', cat)) return false;
      return true;
    };

    const rows = [];
    const probedVisible = (filterable && this._showStopped)
      ? this._probed.filter((w) => {
          const bKey = w.board || 'local';
          if (!this.isVisible('boards', bKey)) return false;
          if (w.category && categories.includes(w.category) && !this.isVisible('categories', w.category)) return false;
          return true;
        })
      : [];
    const probedSig = filterable && this._showStopped
      ? `p:${this._probing ? 1 : 0}:${this._probeNote}:${probedVisible.map((w) => `${w.id}:${w.backend}`).join(',')}`
      : '';
    const sigParts = [this._barSig, probedSig];
    let optIdx = 0;
    let realCount = 0;

    const pushOption = (o, groupLabel, target) => {
      const idx = optIdx++;
      if (filterable && !o.value) return false;
      if (!optionAllowed(o, groupLabel)) return false;
      const text = o.textContent.trim() || '\u00a0';
      const disabled = !!o.disabled;
      if (o.value) realCount++;
      target.push({ kind: 'item', value: o.value, text, disabled, optIdx: idx });
      sigParts.push(`o:${idx}:${o.value}\x1f${text}\x1f${disabled ? 1 : 0}`);
      return true;
    };

    for (const child of select.children) {
      if (child.tagName === 'OPTGROUP') {
        const grpItems = [];
        for (const o of child.children) {
          if (o.tagName === 'OPTION') pushOption(o, child.label, grpItems);
        }
        if (grpItems.length) {
          rows.push({ kind: 'group', label: child.label });
          sigParts.push(`g:${child.label}`);
          rows.push(...grpItems);
        }
      } else if (child.tagName === 'OPTION') {
        pushOption(child, '', rows);
      }
    }

    if (filterable && realCount === 0 && !probedVisible.length && !this._probing) {
      rows.length = 0;
      sigParts.push('empty');
    }

    const nextSig = sigParts.join('\x1e');
    if (nextSig === this._sig && (this._items.length > 0 || !rows.length)) return false;
    this._sig = nextSig;

    // Index existing nodes for in-place reuse.
    const existingGroups = new Map();
    const existingItems = new Map();
    let existingEmpty = null;
    for (const child of [...this._list.children]) {
      if (child.classList?.contains('dropdown-group')) {
        const key = child.dataset?.group ?? child.textContent;
        if (!existingGroups.has(key)) existingGroups.set(key, child);
      } else if (child.classList?.contains('dropdown-item')) {
        const key = child.dataset?.value;
        if (key != null && !existingItems.has(key)) existingItems.set(key, child);
      } else if (child.classList?.contains('dropdown-empty')) {
        existingEmpty = child;
      }
    }

    this._items = [];
    this._values = [];
    this._optIndices = [];
    const desired = [];
    for (const r of rows) {
      if (r.kind === 'group') {
        let head = existingGroups.get(r.label);
        if (head) existingGroups.delete(r.label);
        else {
          head = document.createElement('div');
          head.className = 'dropdown-group';
        }
        head.dataset.group = r.label;
        if (head.textContent !== r.label) head.textContent = r.label;
        desired.push(head);
      } else {
        let item = existingItems.get(r.value);
        if (item) existingItems.delete(r.value);
        else {
          item = document.createElement('div');
          item.className = 'dropdown-item';
          item.setAttribute('role', 'option');
        }
        item.dataset.value = r.value;
        item.dataset.index = String(this._items.length);
        if (item.textContent !== r.text) item.textContent = r.text;
        if (r.disabled) item.setAttribute('aria-disabled', 'true');
        else item.removeAttribute('aria-disabled');
        this._items.push(item);
        this._values.push(r.value);
        this._optIndices.push(r.optIdx);
        desired.push(item);
      }
    }

    if (filterable && this._showStopped) {
      const head = document.createElement('div');
      head.className = 'dropdown-group';
      head.dataset.group = '__stopped__';
      head.textContent = this._probing ? 'Querying boards…' : 'Stopped / Available PEX';
      desired.push(head);
      if (this._probing && !probedVisible.length) {
        const msg = document.createElement('div');
        msg.className = 'dropdown-empty';
        msg.textContent = 'Checking local & LAN PEX backends…';
        desired.push(msg);
      } else if (!probedVisible.length) {
        const msg = document.createElement('div');
        msg.className = 'dropdown-empty';
        msg.textContent = this._probeNote || 'No stopped PEX windows found';
        desired.push(msg);
      } else {
        for (const w of probedVisible) {
          const row = document.createElement('div');
          row.className = 'dropdown-item dropdown-item-probed';
          row._probedRec = w;
          if (!w.canStart) row.setAttribute('aria-disabled', 'true');
          const lbl = document.createElement('span');
          lbl.textContent = w.board === 'local' ? w.title : `${w.title} [${w.board}]`;
          const badge = document.createElement('span');
          badge.className = w.canStart ? 'dropdown-badge dropdown-badge-start' : 'dropdown-badge';
          badge.textContent = w.canStart ? `Start ${w.module}` : (w.backend === 'missing' ? 'no backend' : w.backend);
          row.append(lbl, badge);
          desired.push(row);
        }
      }
    }

    if (!desired.length) {
      const empty = existingEmpty || document.createElement('div');
      empty.className = 'dropdown-empty';
      empty.textContent = 'No matching windows';
      desired.push(empty);
    }

    const keep = new Set(desired);
    for (const child of [...this._list.children]) {
      if (!keep.has(child)) child.remove();
    }
    for (let i = 0; i < desired.length; i++) {
      const node = desired[i];
      const cur = this._list.children[i];
      if (cur !== node) this._list.insertBefore(node, cur || null);
    }

    if (keepValue != null) {
      const idx = this._values.indexOf(keepValue);
      if (idx >= 0) this._index = idx;
      else this._index = Math.max(0, Math.min(this._index, this._items.length - 1));
    }
    return true;
  }

  // Positions the list under its <select>, or above it when the space
  // below is short; never wider or taller than the viewport. Keeps the chosen
  // side (below vs above) stable across live refresh() calls so the menu does
  // not jump across the header while the user is scrolling.
  _place(initial = true) {
    if (this._sheetMode) return;
    const anchorEl = this._select._trigger || this._select;
    const r = anchorEl.getBoundingClientRect();
    const st = this._el.style;
    st.minWidth = `${Math.max(120, r.width)}px`;
    st.maxWidth = `${window.innerWidth - 16}px`;
    const below = Math.max(0, window.innerHeight - r.bottom - 8);
    const above = Math.max(0, r.top - 8);
    if (initial) this._openBelow = below >= 180 || below >= above;
    const avail = Math.max(100, this._openBelow ? below : above);
    st.maxHeight = `${Math.min(Math.round(window.innerHeight * 0.65), avail)}px`;
    const h = this._el.offsetHeight;
    const top = this._openBelow ? r.bottom + 2 : r.top - h - 2;
    st.top = `${Math.max(4, top)}px`;
    st.left = `${Math.max(4, Math.min(r.left, window.innerWidth - this._el.offsetWidth - 8))}px`;
  }

  _highlight({ scroll = true } = {}) {
    this._items.forEach((it, i) => {
      if (i === this._index) it.setAttribute('aria-selected', 'true');
      else it.removeAttribute('aria-selected');
    });
    if (scroll) this._items[this._index]?.scrollIntoView?.({ block: 'nearest' });
  }

  _move(delta) {
    const n = this._items.length;
    if (!n) return;
    let i = this._index;
    for (let k = 0; k < n; k++) {
      i = (((i + delta) % n) + n) % n;
      if (this._items[i].getAttribute('aria-disabled') !== 'true') break;
    }
    this._index = i;
    this._highlight({ scroll: true });
  }

  // Keys while open. Returns true when consumed.
  handleKey(e) {
    if (!this.isOpen) return false;
    switch (e.code) {
      case 'KeyJ': case 'ArrowDown': this._move(1); return true;
      case 'KeyK': case 'ArrowUp': this._move(-1); return true;
      case 'Home': if (this._items.length) { this._index = 0; this._highlight({ scroll: true }); } return true;
      case 'End': if (this._items.length) { this._index = this._items.length - 1; this._highlight({ scroll: true }); } return true;
      case 'Enter': case 'Space': case 'KeyL': case 'ArrowRight': this.close(true); return true;
      case 'Escape': case 'KeyH': case 'ArrowLeft': this.close(false); return true;
      default: return false;
    }
  }

  _commitSelection(sel, optIdx) {
    if (!sel || optIdx == null || optIdx === sel.selectedIndex || sel.options[optIdx]?.disabled) return false;
    sel.selectedIndex = optIdx;
    sel.dispatchEvent(new Event('input', { bubbles: true }));
    sel.dispatchEvent(new Event('change', { bubbles: true }));
    return true;
  }

  close(commit) {
    if (!this.isOpen) return;
    if (this._mo) {
      this._mo.disconnect();
      this._mo = null;
    }
    const sel = this._select;
    const optIdx = this._optIndices[this._index];
    this._el.hidden = true;
    this._el.classList.remove('is-sheet');
    this._chrome.hidden = true;
    this._backdrop.hidden = true;
    this._sheet.reset();
    this._sheetMode = false;
    this._bar.hidden = true;
    this._bar.replaceChildren();
    this._list.replaceChildren();
    this._select = null;
    this._items = [];
    this._values = [];
    this._optIndices = [];
    this._sig = '';
    this._barSig = '';
    this._showStopped = false;
    this._probing = false;
    this._probed = [];
    this._probeNote = '';
    this._probeGen++;
    if (!sel) return;
    sel._trigger?.setAttribute?.('aria-expanded', 'false');
    if (commit) this._commitSelection(sel, optIdx);
    // Focus back where it was — unless picking re-rendered the control,
    // or on coarse touch where focusing a native <select> pops iOS's picker.
    const focusEl = sel._trigger || (coarse() ? null : sel);
    if (focusEl?.isConnected) focusEl.focus({ preventScroll: true });
  }
}
