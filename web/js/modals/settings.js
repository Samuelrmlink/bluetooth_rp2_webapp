// The one Settings modal. Replaces what used to be three separate entry
// points — a Debug button, a Logging button and a Perf checkbox — plus the
// row of graph controls that lived in its own toolbar under the main one.
//
// Everything is a collapsible <details> section, Graph first, and new sections
// just append. The modules that drive the individual sections (DebugModal,
// LoggingModal, PerfPanel) still own their own contents and their own
// render(); this owns only the shell, and tells them whether they are visible.
//
// Visibility is two conditions, not one: the modal has to be open AND the
// section expanded. That matters because every render() is called from the
// app's rAF loop and early-returns on `isOpen` — a collapsed Debug section
// should cost nothing even while the modal is up.
//
// Two presentations of the same panel:
//   * wide screen — a floating, draggable, undimmed window, so the graph stays
//     visible and live behind it (see the #settings-modal rules in style.css)
//   * phone — a dimmed bottom sheet you drag between full height, half height
//     and gone, or dismiss by tapping the backdrop (see sheet.js)
// The mobile CSS uses !important so it beats the inline left/top makeDraggable
// pins on, which means a window crossing the breakpoint mid-session lands in
// the right geometry rather than keeping whatever the drag left behind.

import { Dialog } from './dialog.js';
import { sectionShown } from '../settings/caps.js';

const SWIPE_PX = 8;
const SUPPRESS_MS = 450;

// Prevent swipes on or near a native <select> (especially inside a touch-action:none
// modal header) from accidentally opening the dropdown on touchend/click, while
// letting genuine taps (< SWIPE_PX movement) and keyboard activation work normally.
export function guardTapOnlySelect(selectEl, { nearEl = null, swipePx = SWIPE_PX, suppressMs = SUPPRESS_MS } = {}) {
  if (!selectEl) return () => {};
  let touchId = null;
  let touchX = 0;
  let touchY = 0;
  let touchSwiped = false;
  let ptrId = null;
  let ptrX = 0;
  let ptrY = 0;
  let ptrSwiped = false;
  let suppressUntil = 0;

  const markSwiped = () => {
    suppressUntil = Date.now() + suppressMs;
  };
  const isSuppressed = () => touchSwiped || ptrSwiped || Date.now() < suppressUntil;
  const block = (e) => {
    if (!isSuppressed()) return;
    e.preventDefault();
    e.stopImmediatePropagation?.();
    selectEl.blur?.();
  };

  const trackRoot = nearEl || selectEl;
  const onTouchStart = (e) => {
    if (e.touches && e.touches.length > 1) {
      touchSwiped = true;
      markSwiped();
      return;
    }
    const t = e.changedTouches?.[0] || e.touches?.[0];
    if (!t) return;
    touchId = t.identifier;
    touchX = t.clientX;
    touchY = t.clientY;
    touchSwiped = false;
    suppressUntil = 0;
  };
  const onTouchMove = (e) => {
    if (touchId === null) return;
    const list = e.touches || e.changedTouches || [];
    for (let i = 0; i < list.length; i++) {
      const t = list[i];
      if (t.identifier !== touchId) continue;
      if (Math.hypot(t.clientX - touchX, t.clientY - touchY) >= swipePx) {
        touchSwiped = true;
        markSwiped();
      }
      break;
    }
  };
  const onTouchEnd = (e) => {
    if (touchId === null) return;
    const list = e.changedTouches || [];
    let matched = list.length === 0;
    for (let i = 0; i < list.length; i++) {
      if (list[i].identifier === touchId) { matched = true; break; }
    }
    if (!matched) return;
    const wasSwiped = touchSwiped || Date.now() < suppressUntil;
    touchId = null;
    touchSwiped = false;
    if (wasSwiped) {
      markSwiped();
      if (e.cancelable) e.preventDefault();
      selectEl.blur?.();
    }
  };

  const onPointerDown = (e) => {
    if (e.isPrimary === false || e.pointerType === 'mouse') return;
    ptrId = e.pointerId;
    ptrX = e.clientX;
    ptrY = e.clientY;
    ptrSwiped = false;
    suppressUntil = 0;
  };
  const onPointerMove = (e) => {
    if (ptrId === null || e.pointerId !== ptrId) return;
    if (Math.hypot(e.clientX - ptrX, e.clientY - ptrY) >= swipePx) {
      ptrSwiped = true;
      markSwiped();
    }
  };
  const onPointerEnd = (e) => {
    if (ptrId === null || e.pointerId !== ptrId) return;
    if (ptrSwiped) markSwiped();
    ptrId = null;
    ptrSwiped = false;
  };

  trackRoot.addEventListener('touchstart', onTouchStart, { passive: true });
  window.addEventListener('touchmove', onTouchMove, { passive: true });
  selectEl.addEventListener('touchend', onTouchEnd, { passive: false });
  window.addEventListener('touchend', onTouchEnd, { passive: true });
  window.addEventListener('touchcancel', onTouchEnd, { passive: true });

  trackRoot.addEventListener('pointerdown', onPointerDown);
  window.addEventListener('pointermove', onPointerMove);
  window.addEventListener('pointerup', onPointerEnd);
  window.addEventListener('pointercancel', onPointerEnd);

  selectEl.addEventListener('mousedown', block, true);
  selectEl.addEventListener('click', block, true);

  return () => {
    trackRoot.removeEventListener('touchstart', onTouchStart);
    window.removeEventListener('touchmove', onTouchMove);
    selectEl.removeEventListener('touchend', onTouchEnd);
    window.removeEventListener('touchend', onTouchEnd);
    window.removeEventListener('touchcancel', onTouchEnd);
    trackRoot.removeEventListener('pointerdown', onPointerDown);
    window.removeEventListener('pointermove', onPointerMove);
    window.removeEventListener('pointerup', onPointerEnd);
    window.removeEventListener('pointercancel', onPointerEnd);
    selectEl.removeEventListener('mousedown', block, true);
    selectEl.removeEventListener('click', block, true);
  };
}

// The window/sheet behaviour is js/modals/dialog.js's (shared with the
// Scanner's dialogs); this adds the sections and the toolbar button.
export class SettingsModal extends Dialog {
  constructor(app) {
    super({
      overlay: document.getElementById('settings-modal'),
      closeBtn: document.getElementById('settings-close-btn'),
    });
    this.app = app;
    document.getElementById('settings-btn').addEventListener('click', () => this.toggle());
    this._device = document.getElementById('settings-device');
    this._pick = document.getElementById('settings-device-pick');
    const header = this._overlay?.querySelector?.('.modal-header') || this._device;
    this._unsubPickGuard = guardTapOnlySelect(this._pick, { nearEl: header });
    this._note = document.createElement('p');
    this._note.className = 'dim settings-device-note';
    this._note.hidden = true;
    document.getElementById('settings-body').prepend(this._note);
    this._pick.addEventListener('change', () => {
      this._note.hidden = true;
      this.app.selectSettingsDevice(this._pick.value);
    });
  }

  // Remote boards that have a window. No boards: the control stays hidden
  // and every title omits [Local].
  setDevices(names) {
    const selected = this._pick.value;
    const keep = names.includes(selected) ? selected : '';
    this._pick.replaceChildren();
    const local = document.createElement('option');
    local.value = '';
    local.textContent = 'Local';
    this._pick.appendChild(local);
    for (const name of names) {
      const o = document.createElement('option');
      o.value = name;
      o.textContent = name;
      this._pick.appendChild(o);
    }
    this._pick.value = keep;
    this._device.hidden = names.length === 0;
  }

  setDeviceNote(text, bad) {
    this._note.textContent = text || '';
    this._note.hidden = !text;
    this._note.classList.toggle('err', !!bad && !!text);
  }

  // Hide sections this board's sys.info does not list.
  applyCapabilities(info) {
    for (const s of this.app.sections || []) {
      const el = document.getElementById(s.id);
      if (!el) continue;
      const show = sectionShown(s.id, info);
      el.hidden = !show;
      s.onDevice?.(info);
      if (show) s.soon?.();
    }
  }

  // `sectionId` expands that section on the way in -- how the per-section
  // modules' own open() methods land the user on their own content.
  open(sectionId) {
    super.open();
    if (sectionId) this.expand(sectionId);
    // The socket was dropped when this closed, so a remote choice connects again.
    if (this.app.settingsPeer()) this.app.selectSettingsDevice(this._pick.value);
  }

  close() {
    super.close();
    for (const s of this.app.sections || []) s.onModalClose?.();
    this.app.dropSettingsPeer();
  }

  // A section whose feature has not arrived yet opens when it does
  // (arrived()), so a link straight to it is not lost to the lazy loader.
  expand(sectionId) {
    const section = document.getElementById(sectionId);
    if (section) section.open = true;
    this._pendingExpand = section ? null : sectionId;
  }

  arrived(sectionId) {
    if (this._pendingExpand !== sectionId) return;
    this._pendingExpand = null;
    if (this.isOpen) this.expand(sectionId);
  }

  // True only when this section's contents are actually on screen -- see the
  // two-condition note above.
  sectionVisible(sectionId) {
    if (!this.isOpen) return false;
    const section = document.getElementById(sectionId);
    return !!section && !section.hidden && section.open;
  }
}
