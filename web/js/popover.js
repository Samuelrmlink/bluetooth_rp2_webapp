// The panel a pane's own settings or MenuBar dropdown lives in.
//
// One host element on document.body: content belongs to its pane/MenuBar and is
// lent to this host while open so controls keep their state and listeners.
//
// On desktop: anchored under/above the trigger button, clamped to viewport.
// On mobile (max-width: 767px or coarse pointer): opens as a bottom modal sheet
// matching the Settings modal (dimmed backdrop, grabber pill + header + × close,
// swipe-down to dismiss via makeSheet, internal scrolling).
//
// Tapping non-action areas or swiping/scrolling inside an open menu never closes
// it, and mobile URL-bar resizes reposition instead of dismissing.

import { makeSheet } from './sheet.js';

const GAP = 6;
const MARGIN = 6;
const MOBILE_MAX = 767;
const TAP_SLOP_PX = 8;

const isMobileSheet = () => {
  if (typeof window === 'undefined') return false;
  if (typeof window.matchMedia === 'function') {
    return window.matchMedia(`(max-width: ${MOBILE_MAX}px)`).matches;
  }
  return Number(window.innerWidth) > 0 && window.innerWidth <= MOBILE_MAX;
};

// Swallows the trailing synthetic `click` after a pointerup-triggered sheet
// dismiss so it cannot click through onto controls behind the closed sheet.
// Disarms immediately if the user begins a new tap (pointerdown).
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

export class Popover {
  constructor() {
    this._backdrop = document.createElement('div');
    this._backdrop.className = 'sheet-backdrop popover-backdrop';
    this._backdrop.hidden = true;
    document.body.appendChild(this._backdrop);

    this._el = document.createElement('div');
    this._el.id = 'pane-popover';
    this._el.className = 'pane-popover';
    this._el.tabIndex = -1;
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
        this.close();
      }
    };
    window.addEventListener('pointerup', endClose, true);
    window.addEventListener('pointercancel', endClose, true);
    this._closeBtn.addEventListener('click', (e) => {
      closePtr = null;
      e?.stopPropagation?.();
      this.close();
    });
    this._header.append(this._titleEl, this._closeBtn);
    this._chrome.append(this._grab, this._header);

    this._body = document.createElement('div');
    this._body.className = 'popover-body';
    this._el.append(this._chrome, this._body);
    document.body.appendChild(this._el);

    this._anchor = null;
    this._content = null;
    this._home = null;
    this._openedAt = 0;
    this._scrollers = [];
    this._sheetMode = false;
    this._swipedInside = false;

    this._sheet = makeSheet(this._el, {
      handles: [this._grab, this._header],
      enabled: () => this._sheetMode,
      expandable: true,
      onDismiss: () => this.close(),
    });

    // Guard against swipes/scrolls inside an open menu accidentally firing a
    // trailing click on a menu button and closing it. Never block .sheet-close.
    let innerPtr = null;
    this._el.addEventListener('pointerdown', (e) => {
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
    this._el.addEventListener('click', (e) => {
      if (e.target?.closest?.('.sheet-close')) return;
      if (this._swipedInside) {
        this._swipedInside = false;
        e.preventDefault();
        e.stopPropagation();
      }
    }, true);

    // Backdrop dismissal in mobile sheet mode: ONLY a clean tap whose pointerdown
    // actually started on the backdrop (after the sheet opened) dismisses it.
    // Never dismiss on a trailing synthetic click from the menu button that just opened us!
    let bdPtr = null;
    this._backdrop.addEventListener('pointerdown', (e) => {
      if (e.target !== this._backdrop) return;
      if (performance.now() - this._openedAt < 250) return;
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
        this.close();
      }
    };
    window.addEventListener('pointerup', endBd, true);
    window.addEventListener('pointercancel', endBd, true);

    // Desktop outside dismissal: capture phase so charts/tiles cannot swallow it.
    // Mobile sheet mode uses the dimmed backdrop above instead.
    document.addEventListener(
      'pointerdown',
      (e) => {
        if (!this.isOpen || this._sheetMode) return;
        if (this._el.contains(e.target)) return;
        if (this._anchor && this._anchor.contains(e.target)) return; // trigger toggles itself
        this.close();
      },
      true,
    );

    const isKeyboardInput = (el) => {
      if (!el) return false;
      if (el.tagName === 'TEXTAREA') return true;
      if (el.tagName === 'INPUT') return !/^(range|checkbox|radio|button|submit|reset|color|file)$/i.test(el.type || 'text');
      return false;
    };

    // Resize repositions (never abruptly closes — mobile URL bar & iOS keyboard fire resize).
    const onResize = () => {
      if (!this.isOpen) return;
      this._applyMode();
      this.reposition();
      const ae = document.activeElement;
      if (this._sheetMode && isKeyboardInput(ae) && this._body.contains(ae)) {
        ae.scrollIntoView?.({ block: 'center' });
      }
    };
    window.addEventListener('resize', onResize);
    window.visualViewport?.addEventListener?.('resize', onResize);
    this._body.addEventListener('focusin', (e) => {
      if (!this._sheetMode) return;
      const t = e.target;
      if (isKeyboardInput(t)) {
        // Expand sheet to full viewport height anchored at top so iOS keyboard
        // can never cover the field being typed into.
        this._el.style.transform = '';
        this._el.classList.add('is-expanded');
        setTimeout(() => t.scrollIntoView?.({ block: 'center' }), 150);
      }
    });

    // Desktop: only close if an outer ancestor of the anchor scrolls (not internal menu scroll).
    // Mobile sheet: never close on scroll.
    window.addEventListener('scroll', (e) => {
      if (!this.isOpen || this._sheetMode || performance.now() - this._openedAt <= 200) return;
      const t = e.target;
      if (t === this._el || t === this._body || (t?.nodeType && this._el.contains(t))) return;
      const moves = t === document || t === document.documentElement || t === document.body
        || !this._anchor || this._scrollers.includes(t) || (t?.contains && t.contains(this._anchor));
      if (moves) this.close();
    }, true);
  }

  get isOpen() {
    return !this._el.hidden;
  }

  get isSheet() {
    return this._sheetMode;
  }

  get el() {
    return this._el;
  }

  get paneId() {
    return this._el.dataset.pane || '';
  }

  handleKey(e) {
    return this.isOpen && typeof this._onKey === 'function' ? !!this._onKey(e) : false;
  }

  _applyMode() {
    const mobile = isMobileSheet();
    this._sheetMode = mobile;
    this._el.classList.toggle('is-sheet', mobile);
    this._chrome.hidden = !mobile;
    this._backdrop.hidden = !mobile || !this.isOpen;
    if (mobile) {
      this._el.style.left = '';
      this._el.style.top = '';
    } else {
      this._sheet.reset();
    }
  }

  open(anchor, content, paneId = '', opts = {}) {
    if (this.isOpen) this.close();
    this._onClose = opts.onClose || null;
    this._onKey = opts.onKey || null;
    this._anchor = anchor;
    this._scrollers = [];
    for (let a = anchor?.parentElement; a; a = a.parentElement) this._scrollers.push(a);
    this._content = content;
    this._home = content.parentElement;
    content.hidden = false;
    this._body.replaceChildren(content);
    this._el.dataset.pane = paneId;
    const title = opts.title || content.getAttribute?.('aria-label') || anchor?.textContent?.trim() || 'Menu';
    this._titleEl.textContent = title;
    this._sheet.reset();
    this._el.hidden = false;
    this._openedAt = performance.now();
    this._applyMode();
    this.reposition();
    if (!this._sheetMode) {
      const first = [...this._body.querySelectorAll('input:not([type="hidden"]), select, button, [tabindex]:not([tabindex="-1"])')]
        .find((el) => !el.disabled && !el.hidden && !el.closest('[hidden]'));
      (first || this._el).focus({ preventScroll: true });
    }
    return true;
  }

  close() {
    if (!this.isOpen) return false;
    const anchor = this._anchor;
    this._onKey = null;
    if (this._content && this._home) {
      this._content.hidden = true;
      this._home.appendChild(this._content);
    }
    this._body.replaceChildren();
    this._el.hidden = true;
    this._el.classList.remove('is-sheet');
    this._chrome.hidden = true;
    this._backdrop.hidden = true;
    this._sheet.reset();
    this._sheetMode = false;
    this._el.dataset.pane = '';
    this._anchor = null;
    this._content = null;
    this._home = null;
    if (anchor && anchor.offsetParent !== null) anchor.focus({ preventScroll: true });
    const done = this._onClose;
    this._onClose = null;
    done?.();
    return false;
  }

  toggle(anchor, content, paneId = '', opts = {}) {
    if (this.isOpen && this.paneId === paneId) return this.close();
    return this.open(anchor, content, paneId, opts);
  }

  reposition() {
    if (!this.isOpen || this._sheetMode || !this._anchor) return;
    const a = this._anchor.getBoundingClientRect();
    const w = this._el.offsetWidth;
    const h = this._el.offsetHeight;
    const vw = document.documentElement?.clientWidth || window.innerWidth || 1024;
    const vh = document.documentElement?.clientHeight || window.innerHeight || 768;

    let x = a.left;
    if (x + w > vw - MARGIN) x = a.right - w;
    x = Math.max(MARGIN, Math.min(x, vw - MARGIN - w));

    let y = a.bottom + GAP;
    if (y + h > vh - MARGIN) y = a.top - GAP - h;
    y = Math.max(MARGIN, Math.min(y, vh - MARGIN - h));

    this._el.style.left = `${x}px`;
    this._el.style.top = `${y}px`;
  }
}
