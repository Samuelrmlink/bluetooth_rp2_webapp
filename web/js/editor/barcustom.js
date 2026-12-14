// "Customize toolbar…" (View menu, or right-click the Editor's bar): place
// the menus, the selection label and any menu action on the bar, left,
// center or right, in any order. Drag rows between the zones, or use each
// row's arrows (keyboard and touch). Every change applies to the bar at once
// and is saved as the `edBar` pref; Reset puts the default back.

import { Dialog } from '../modals/dialog.js';
import {
  ZONES, ZONE_NAMES, BAR_DEFAULT, BAR_FIXED, MENUS,
  barCatalog, barLayout, findItem, placeItem, nudgeItem, removeItem,
} from './menus.js';

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

export class BarCustomizer {
  // get(): the current layout; set(layout): apply and save it.
  constructor(app, { get, set, icon }) {
    this.get = get;
    this.set = set;
    this.icon = icon;
    this.catalog = new Map(barCatalog().map((c) => [c.id, c]));
    const body = document.createElement('div');
    body.className = 'bc-body';
    body.innerHTML = `
      <p class="bc-help dim">Drag items between the zones, or use the arrows. Changes apply at once.</p>
      <div class="bc-zones">${ZONES.map((z) => `
        <section class="bc-zone" data-zone="${z}">
          <h3>${ZONE_NAMES[z]}</h3>
          <ol class="bc-list" data-zone="${z}" aria-label="${ZONE_NAMES[z]} of the bar"></ol>
        </section>`).join('')}
      </div>
      <div class="bc-add">
        <label>Add <select class="bc-pick" aria-label="Item to add"></select></label>
        ${ZONES.map((z) => `<button type="button" class="pane-btn bc-to" data-zone="${z}">to ${ZONE_NAMES[z]}</button>`).join('')}
      </div>
      <div class="bc-foot"><button type="button" class="pane-btn bc-reset">Reset to default</button></div>`;
    this.body = body;
    this.dlg = app.registerDialog(new Dialog({ id: 'editor-bar-dlg', title: 'Customize toolbar', body }));
    this.q = (s) => body.querySelector(s);

    body.addEventListener('click', (e) => {
      const b = e.target.closest('button');
      if (!b || b.disabled) return;
      if (b.classList.contains('bc-reset')) return this._apply(barLayout(BAR_DEFAULT));
      if (b.classList.contains('bc-to')) {
        const id = this.q('.bc-pick').value;
        if (id) this._apply(placeItem(this.get(), id, b.dataset.zone));
        return null;
      }
      const row = b.closest('[data-id]');
      if (!row) return null;
      const id = row.dataset.id;
      if (b.dataset.do === 'remove') return this._apply(removeItem(this.get(), id), id);
      return this._apply(nudgeItem(this.get(), id, b.dataset.do), id, b.dataset.do);
    });
    this._dnd();
  }

  get isOpen() { return this.dlg.isOpen; }
  open() { this._render(); this.dlg.open(); }
  close() { this.dlg.close(); }
  toggle() { if (this.isOpen) this.close(); else this.open(); }

  _apply(layout, focusId, focusDo) {
    this.set(layout);
    this._render();
    // Keep the keyboard where it was: on the same button of the moved row.
    if (focusId) {
      const row = this.body.querySelector(`[data-id="${CSS.escape(focusId)}"]`);
      const b = row?.querySelector(`[data-do="${focusDo || 'up'}"]`);
      (b && !b.disabled ? b : row?.querySelector('button:not(:disabled)') || this.q('.bc-pick'))?.focus();
    }
  }

  _face(c) {
    if (c.kind === 'menu') return `<span class="bc-face bc-face-text">${esc(MENUS.find((m) => m.id === c.menu).label)}</span>`;
    if (c.kind === 'sel') return '<span class="bc-face bc-face-text">n selected ▾</span>';
    const it = c.item;
    return it.icon
      ? `<span class="bc-face">${this.icon(it.icon)}</span>`
      : `<span class="bc-face bc-face-text">${esc(it.short || it.label.replace(/…$/, ''))}</span>`;
  }

  _render() {
    const layout = this.get();
    for (const z of ZONES) {
      const ol = this.q(`.bc-list[data-zone="${z}"]`);
      const zi = ZONES.indexOf(z);
      ol.innerHTML = layout[z].map((id, i) => {
        const c = this.catalog.get(id);
        const btn = (d, sym, label, off) => `<button type="button" class="pane-btn bc-mv" data-do="${d}" aria-label="${label}" title="${label}"${off ? ' disabled' : ''}>${sym}</button>`;
        const fixed = BAR_FIXED.has(id);
        return `<li class="bc-row" data-id="${esc(id)}" draggable="true">
          ${this._face(c)}<span class="bc-name">${esc(c.label)}</span>
          <span class="bc-btns">
            ${btn('up', '↑', 'Earlier', i === 0)}${btn('down', '↓', 'Later', i === layout[z].length - 1)}
            ${btn('left', '←', 'To the zone on the left', zi === 0)}${btn('right', '→', 'To the zone on the right', zi === ZONES.length - 1)}
            ${btn('remove', '✕', fixed ? 'The View menu stays: Customize toolbar is in it' : 'Take off the bar', fixed)}
          </span></li>`;
      }).join('') || '<li class="bc-empty dim">Empty</li>';
    }
    // What can still be added, by menu.
    const pick = this.q('.bc-pick');
    const was = pick.value;
    const off = [...this.catalog.values()].filter((c) => !findItem(layout, c.id));
    const groups = new Map();
    for (const c of off) {
      const g = c.menu ? MENUS.find((m) => m.id === c.menu).label : 'Other';
      if (!groups.has(g)) groups.set(g, []);
      groups.get(g).push(c);
    }
    pick.innerHTML = [...groups].map(([g, list]) => `<optgroup label="${esc(g)}">${
      list.map((c) => `<option value="${esc(c.id)}">${esc(c.kind === 'act' ? c.item.label : c.label)}</option>`).join('')}</optgroup>`).join('');
    if (off.some((c) => c.id === was)) pick.value = was;
    pick.disabled = !off.length;
    for (const b of this.body.querySelectorAll('.bc-to')) b.disabled = !off.length;
  }

  // Drag a row onto any zone; it lands before the row under the pointer.
  _dnd() {
    let dragging = null;
    const clearMarks = () => { for (const n of this.body.querySelectorAll('.bc-over, .bc-drop-end')) n.classList.remove('bc-over', 'bc-drop-end'); };
    const target = (ol, y) => {
      const rows = [...ol.querySelectorAll('.bc-row')].filter((r) => r.dataset.id !== dragging);
      const before = rows.find((r) => { const b = r.getBoundingClientRect(); return y < b.top + b.height / 2; });
      return { before, index: before ? this.get()[ol.dataset.zone].indexOf(before.dataset.id) : Infinity };
    };
    this.body.addEventListener('dragstart', (e) => {
      const row = e.target.closest?.('.bc-row');
      if (!row) return;
      dragging = row.dataset.id;
      row.classList.add('bc-dragging');
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', dragging);
    });
    this.body.addEventListener('dragend', () => {
      dragging = null;
      clearMarks();
      for (const n of this.body.querySelectorAll('.bc-dragging')) n.classList.remove('bc-dragging');
    });
    this.body.addEventListener('dragover', (e) => {
      const ol = e.target.closest?.('.bc-zone')?.querySelector('.bc-list');
      if (!dragging || !ol) return;
      e.preventDefault();
      e.dataTransfer.dropEffect = 'move';
      clearMarks();
      const { before } = target(ol, e.clientY);
      if (before) before.classList.add('bc-over');
      else ol.classList.add('bc-drop-end');
    });
    this.body.addEventListener('drop', (e) => {
      const ol = e.target.closest?.('.bc-zone')?.querySelector('.bc-list');
      if (!dragging || !ol) return;
      e.preventDefault();
      const id = dragging;
      const { index } = target(ol, e.clientY);
      clearMarks();
      this._apply(placeItem(this.get(), id, ol.dataset.zone, index));
    });
  }
}
