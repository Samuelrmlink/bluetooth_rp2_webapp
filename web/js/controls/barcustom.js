// Lazy-loaded 3-zone toolbar customizer dialog + layout mutation helpers
// for any MenuBar instance (0 bytes at initial page boot).

import { Dialog } from '../modals/dialog.js';
import { ZONES, ZONE_NAMES, normalizeLayout } from './menubar.js';

const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

export function buildCatalog(menus, slotMeta = []) {
  const out = [];
  for (const m of menus || []) {
    out.push({ id: `m:${m.id}`, kind: 'menu', label: `${m.label} menu`, menu: m.id, menuLabel: m.label });
    const addItems = (items) => {
      for (const it of items || []) {
        if (!it || it === '-' || it.group || it.widget) continue;
        if (it.sub) { if (it.pinnable) addItems(it.items); continue; }
        if (!it.act || it.act === 'custombar' || it.noPin) continue;
        out.push({ id: it.act, kind: 'act', label: `${m.label}: ${it.label}`, menu: m.id, menuLabel: m.label, item: it });
      }
    };
    addItems(m.items);
  }
  for (const s of slotMeta || []) {
    out.push({ id: s.id, kind: 'slot', label: s.label || s.id, face: s.face || s.label || s.id });
  }
  return out;
}

export function sameLayout(a, b) {
  return ZONES.every((z) => a[z].length === b[z].length && a[z].every((id, i) => id === b[z][i]));
}

export function findItem(layout, id) {
  for (const z of ZONES) {
    const i = layout[z].indexOf(id);
    if (i >= 0) return { zone: z, index: i };
  }
  return null;
}

export function placeItem(layout, id, zone, index = Infinity, ctx = null) {
  const out = ctx ? normalizeLayout(layout, ctx.defaultLayout, ctx.known, ctx.fixed) : {
    left: [...layout.left], center: [...layout.center], right: [...layout.right],
  };
  const at = findItem(out, id);
  if (at) {
    out[at.zone].splice(at.index, 1);
    if (at.zone === zone && at.index < index) index--;
  }
  const list = out[zone];
  list.splice(Math.max(0, Math.min(index, list.length)), 0, id);
  return out;
}

export function nudgeItem(layout, id, dir, ctx = null) {
  const at = findItem(layout, id);
  if (!at) return placeItem(layout, id, 'left', Infinity, ctx);
  const zi = ZONES.indexOf(at.zone);
  if (dir === 'up') return placeItem(layout, id, at.zone, Math.max(0, at.index - 1), ctx);
  if (dir === 'down') return placeItem(layout, id, at.zone, at.index + 2, ctx);
  if (dir === 'left' && zi > 0) return placeItem(layout, id, ZONES[zi - 1], Infinity, ctx);
  if (dir === 'right' && zi < ZONES.length - 1) return placeItem(layout, id, ZONES[zi + 1], 0, ctx);
  return ctx ? normalizeLayout(layout, ctx.defaultLayout, ctx.known, ctx.fixed) : layout;
}

export function removeItem(layout, id, fixed = []) {
  const fix = fixed instanceof Set ? fixed : new Set(fixed);
  const out = { left: [...layout.left], center: [...layout.center], right: [...layout.right] };
  if (fix.has(id)) return out;
  for (const z of ZONES) out[z] = out[z].filter((x) => x !== id);
  return out;
}

export class BarCustomizer {
  constructor(app, { id = 'bar-custom-dlg', catalog = [], defaultLayout, fixed = [], icon = null, get, set }) {
    this.get = get;
    this.set = set;
    this.icon = icon;
    this.defaultLayout = defaultLayout;
    this.fixed = fixed instanceof Set ? fixed : new Set(fixed);
    this.catalog = new Map(catalog.map((c) => [c.id, c]));
    this._ctx = { defaultLayout, known: new Set(this.catalog.keys()), fixed: this.fixed };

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
    this.dlg = app.registerDialog(new Dialog({ id, title: 'Customize toolbar', body }));
    this.q = (s) => body.querySelector(s);

    body.addEventListener('click', (e) => {
      const b = e.target.closest('button');
      if (!b || b.disabled) return;
      if (b.classList.contains('bc-reset')) return this._apply(normalizeLayout(this.defaultLayout, this.defaultLayout, this._ctx.known, this.fixed));
      if (b.classList.contains('bc-to')) {
        const pickId = this.q('.bc-pick').value;
        if (pickId) this._apply(placeItem(this.get(), pickId, b.dataset.zone, Infinity, this._ctx));
        return null;
      }
      const row = b.closest('[data-id]');
      if (!row) return null;
      const itemId = row.dataset.id;
      if (b.dataset.do === 'remove') return this._apply(removeItem(this.get(), itemId, this.fixed), itemId);
      return this._apply(nudgeItem(this.get(), itemId, b.dataset.do, this._ctx), itemId, b.dataset.do);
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
    if (focusId) {
      const row = this.body.querySelector(`[data-id="${CSS.escape ? CSS.escape(focusId) : focusId}"]`);
      const b = row?.querySelector(`[data-do="${focusDo || 'up'}"]`);
      (b && !b.disabled ? b : row?.querySelector('button:not(:disabled)') || this.q('.bc-pick'))?.focus();
    }
  }

  _face(c) {
    if (!c) return '';
    if (c.kind === 'menu') return `<span class="bc-face bc-face-text">${esc(c.menuLabel || c.label)}</span>`;
    if (c.kind === 'slot') return `<span class="bc-face bc-face-text">${esc(c.face || c.label)}</span>`;
    const it = c.item;
    return it?.icon && this.icon
      ? `<span class="bc-face">${this.icon(it.icon)}</span>`
      : `<span class="bc-face bc-face-text">${esc(it?.short || (it?.label || c.label).replace(/…$/, ''))}</span>`;
  }

  _render() {
    const layout = this.get();
    for (const z of ZONES) {
      const ol = this.q(`.bc-list[data-zone="${z}"]`);
      const zi = ZONES.indexOf(z);
      ol.innerHTML = layout[z].map((id, i) => {
        const c = this.catalog.get(id);
        if (!c) return '';
        const btn = (d, sym, label, off) => `<button type="button" class="pane-btn bc-mv" data-do="${d}" aria-label="${label}" title="${label}"${off ? ' disabled' : ''}>${sym}</button>`;
        const fixed = this.fixed.has(id);
        return `<li class="bc-row" data-id="${esc(id)}" draggable="true">
          ${this._face(c)}<span class="bc-name">${esc(c.label)}</span>
          <span class="bc-btns">
            ${btn('up', '↑', 'Earlier', i === 0)}${btn('down', '↓', 'Later', i === layout[z].length - 1)}
            ${btn('left', '←', 'To the zone on the left', zi === 0)}${btn('right', '→', 'To the zone on the right', zi === ZONES.length - 1)}
            ${btn('remove', '✕', fixed ? 'Stays on bar so Customize toolbar remains reachable' : 'Take off the bar', fixed)}
          </span></li>`;
      }).join('') || '<li class="bc-empty dim">Empty</li>';
    }
    const pick = this.q('.bc-pick');
    const was = pick.value;
    const off = [...this.catalog.values()].filter((c) => !findItem(layout, c.id));
    const groups = new Map();
    for (const c of off) {
      const g = c.menuLabel || 'Other';
      if (!groups.has(g)) groups.set(g, []);
      groups.get(g).push(c);
    }
    pick.innerHTML = [...groups].map(([g, list]) => `<optgroup label="${esc(g)}">${
      list.map((c) => `<option value="${esc(c.id)}">${esc(c.kind === 'act' ? c.item.label : c.label)}</option>`).join('')}</optgroup>`).join('');
    if (off.some((c) => c.id === was)) pick.value = was;
    pick.disabled = !off.length;
    for (const b of this.body.querySelectorAll('.bc-to')) b.disabled = !off.length;
  }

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
      this._apply(placeItem(this.get(), id, ol.dataset.zone, index, this._ctx));
    });
  }
}
