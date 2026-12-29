// Lightweight boot-loaded BTGW Menu Bar core (<= 4.5 KiB gz, zero deps).
// One declarative table drives dropdown menus, inline collapsible submenus,
// checkboxes/radios, optional pinned toolbar buttons, and 3-zone layouts.

export const ZONES = ['left', 'center', 'right'];
export const ZONE_NAMES = { left: 'Left', center: 'Center', right: 'Right' };

const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);
const cssEsc = (s) => (typeof CSS !== 'undefined' && CSS.escape ? CSS.escape(s) : String(s));

function walkActs(items, out, menuId) {
  for (const it of items || []) {
    if (!it || it === '-' || it.group || it.widget) continue;
    if (it.sub) walkActs(it.items, out, menuId);
    else if (it.act) out.set(it.act, { ...it, menu: menuId });
  }
}

export function indexActions(menus) {
  const out = new Map();
  for (const m of menus || []) walkActs(m.items, out, m.id);
  return out;
}

export function renderMenuItemsHtml(items, icon) {
  return (items || []).map((it) => {
    if (!it) return '';
    if (it === '-') return '<hr>';
    if (it.group) return `<div class="mi-group" role="presentation">${esc(it.group)}</div>`;
    if (it.widget) return `<div class="mi-widget" data-widget="${esc(it.widget)}"></div>`;
    if (it.sub) {
      const o = !!it.open;
      return `<div class="ed-sub${o ? ' open' : ''}" data-sub="${esc(it.sub)}"><button type="button" class="pane-btn ed-mi ed-sub-btn" role="menuitem" aria-haspopup="menu" aria-expanded="${o}" data-sub-toggle="${esc(it.sub)}"><span class="mi-icon">${it.icon && icon ? icon(it.icon) : ''}</span><span class="mi-label">${esc(it.label)}</span><span class="mi-chev dim" aria-hidden="true">${o ? '▾' : '▸'}</span></button><div class="ed-sub-items"${o ? '' : ' hidden'}>${renderMenuItemsHtml(it.items, icon)}</div></div>`;
    }
    const lead = it.check ? '<span class="mi-tick" aria-hidden="true"></span>'
      : it.radio ? '<span class="mi-radio" aria-hidden="true"></span>'
      : `<span class="mi-icon">${it.icon && icon ? icon(it.icon) : ''}</span>`;
    const role = it.radio ? 'menuitemradio' : it.check ? 'menuitemcheckbox' : 'menuitem';
    const chk = it.check || it.radio ? ` aria-checked="${!!it.checked}"` : '';
    const cls = `pane-btn ed-mi${(it.check || it.radio) && it.checked ? ' is-on' : ''}${it.danger ? ' mi-danger' : ''}`;
    return `<button type="button" class="${cls}" role="${role}"${chk} data-act="${esc(it.act)}"${it.keepOpen ? ' data-keep-open="1"' : ''}${it.disabled ? ' disabled' : ''}${it.title ? ` title="${esc(it.title)}"` : ''}>${lead}<span class="mi-label">${esc(it.label)}</span><span class="mi-keys dim">${esc(it.keys || '')}</span></button>`;
  }).join('');
}

function applyState(el, { disabled = false, hidden = false, checked, label, title } = {}, isBar = false) {
  if (!el) return;
  const d = !!disabled, h = !!hidden;
  if (el.disabled !== d) el.disabled = d;
  if (el.hidden !== h) el.hidden = h;
  if (checked !== undefined) {
    const attr = isBar ? 'aria-pressed' : 'aria-checked', val = String(!!checked), cls = isBar ? 'on' : 'is-on';
    if (el.getAttribute?.(attr) !== val) el.setAttribute?.(attr, val);
    if (el.classList?.contains?.(cls) !== !!checked) el.classList?.toggle?.(cls, !!checked);
  }
  if (label != null) {
    if (!isBar) { const lbl = el.querySelector?.('.mi-label'); if (lbl && lbl.textContent !== label) lbl.textContent = label; }
    if (el.getAttribute?.('aria-label') !== label) el.setAttribute?.('aria-label', label);
  }
  if (title != null || (isBar && label != null)) {
    const t = title ?? label;
    if (el.title !== t) el.title = t;
  }
}

export function setItem(menu, act, st) { applyState(menu?.querySelector(`[data-act="${cssEsc(act)}"]`), st, false); }
export function setBarButton(btn, st) { applyState(btn, st, true); }

export function tidySeparators(container) {
  if (!container) return;
  let prev = false, lastHr = null;
  for (const n of container.children || []) {
    if (n.classList?.contains('ed-sub')) tidySeparators(n.querySelector(':scope > .ed-sub-items'));
    if (n.tagName === 'HR') { n.hidden = !prev; if (!n.hidden) { lastHr = n; prev = false; } continue; }
    if (!n.hidden) { prev = true; lastHr = null; }
  }
  if (lastHr) lastHr.hidden = true;
}

export function normalizeLayout(pref, defLayout, known, fixed = []) {
  const def = { left: [...(defLayout?.left || [])], center: [...(defLayout?.center || [])], right: [...(defLayout?.right || [])] };
  if (!pref || typeof pref !== 'object' || !ZONES.some((z) => Array.isArray(pref[z]))) return def;
  const ks = known instanceof Set ? known : new Set(known), seen = new Set(), out = {};
  for (const z of ZONES) {
    out[z] = (Array.isArray(pref[z]) ? pref[z] : []).filter((id) => typeof id === 'string' && ks.has(id) && !seen.has(id) && (seen.add(id), true));
  }
  for (const id of fixed || []) if (ks.has(id) && !seen.has(id)) out.left.push(id);
  return out;
}

export class MenuBar {
  constructor(app, o = {}) {
    const menus = o.menus || [], slots = o.slots || {};
    Object.assign(this, {
      app, id: o.id || 'bar', menus, slots,
      slotMeta: o.slotMeta?.length ? o.slotMeta : Object.keys(slots).map((k) => ({ id: k, label: k })),
      fixed: new Set(o.fixed || ['m:view']),
      customizable: o.customizable !== false,
      prefKey: o.prefKey || null,
      icon: o.icon || app?.ui?.icon || null,
      getStates: o.getStates || null, onAction: o.onAction || null, onOpenMenu: o.onOpenMenu || null,
      defaultLayout: o.defaultLayout || { left: menus.map((m) => `m:${m.id}`), center: [], right: Object.keys(slots) },
    });
    this._actions = indexActions(menus);
    this._known = new Set([...menus.map((m) => `m:${m.id}`), ...this._actions.keys(), ...Object.keys(slots)]);
    this._known.delete('custombar');
    this._menus = new Map();
    this._barEls = new Map(Object.entries(slots).filter(([, n]) => n));
    this._dynMenus = new Map();
    this._extItems = new Map();
    this._openId = null;
    this._customizer = null;

    this.el = document.createElement('div');
    this.el.className = 'btgw-bar ed-titlebar';
    this.el.setAttribute('role', 'menubar');
    this.el.innerHTML = '<div class="ed-zone" data-zone="left"></div><div class="ed-zone" data-zone="center"></div><span class="spacer"></span><div class="ed-zone" data-zone="right"></div><div class="ed-bar-park" hidden></div>';
    this._park = this.el.querySelector('.ed-bar-park');

    for (const m of menus) {
      this._barEls.set(`m:${m.id}`, this._mkBtn(m));
      const menuEl = this._mkMenu(m.id, m.label, m.items, (act, b) => this._act(act, b));
      this._park.appendChild(menuEl);
      this._menus.set(m.id, menuEl);
    }
    this.el.addEventListener('click', (e) => { const b = e.target.closest?.('[data-bar-act]'); if (b && !b.disabled) this._act(b.dataset.barAct, b); });
    if (this.customizable) {
      this.el.addEventListener('contextmenu', (e) => { if (!e.target.closest?.('select, input')) { e.preventDefault(); this.openCustomizer(); } });
    }
    this.applyLayout();
  }

  _paneKey(w) { return `menubar-${this.id}-${w}`; }

  _mkBtn(m, dyn = false) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = `tool-btn ed-m${dyn ? ' ed-m-dyn' : ''}`;
    b.dataset.menu = m.id;
    b.setAttribute('aria-haspopup', 'menu');
    b.title = m.title || m.label;
    b.textContent = m.label;
    b.addEventListener('click', () => {
      if (this._hoverId === m.id && performance.now() - (this._hoverAt || 0) < 350 && this.isOpen()) { this._hoverId = null; return; }
      this.openMenu(m.id);
    });
    b.addEventListener('pointerenter', (e) => {
      if (e.pointerType === 'mouse' && this._openId && this._openId !== m.id && this.isOpen()) {
        this._hoverId = m.id; this._hoverAt = performance.now(); this.openMenu(m.id);
      }
    });
    return b;
  }

  _mkMenu(id, label, items, onAct) {
    const el = document.createElement('div');
    el.className = 'btgw-menu ed-menu pane-settings';
    el.dataset.for = id;
    el.setAttribute('role', 'menu');
    el.setAttribute('aria-label', label);
    el.hidden = true;
    el.innerHTML = renderMenuItemsHtml(items, this.icon);
    this._wire(el, id, onAct);
    this._widgets(el, items);
    return el;
  }

  isOpen() {
    if (!this._openId) return false;
    if (this.app?.popover) return this.app.popover.isOpen && this.app.popover.paneId === this._paneKey(this._openId);
    const m = this._menus.get(this._openId) || this._dynMenus.get(this._openId)?.menu;
    return !!m && !m.hidden;
  }

  _widgets(root, items) {
    for (const it of items || []) {
      if (it?.sub) this._widgets(root, it.items);
      else if (it?.widget && typeof it.render === 'function') { const h = root.querySelector(`[data-widget="${cssEsc(it.widget)}"]`); if (h) it.render(h); }
    }
  }

  _wire(menuEl, menuId, onAct) {
    menuEl.addEventListener('click', (e) => {
      const sb = e.target.closest?.('[data-sub-toggle]');
      if (sb) {
        const sub = sb.closest('.ed-sub'), list = sub?.querySelector(':scope > .ed-sub-items');
        if (list) {
          const open = list.hidden;
          list.hidden = !open; sub.classList.toggle('open', open); sb.setAttribute('aria-expanded', String(open));
          const ch = sb.querySelector('.mi-chev'); if (ch) ch.textContent = open ? '▾' : '▸';
          this.app?.popover?.reposition?.();
        }
        return;
      }
      const b = e.target.closest?.('[data-act]');
      if (!b || b.disabled) return;
      const keep = b.dataset.keepOpen === '1' || !!this.app?.popover?.isSheet;
      if (!keep) this.close();
      onAct(b.dataset.act, b);
      if (keep) this.sync();
    });
    menuEl.addEventListener('keydown', (e) => {
      if (e.target.closest?.('input, select, textarea')) return;
      const btns = [...menuEl.querySelectorAll('button.ed-mi')].filter((b) => !b.hidden && !b.disabled && !b.closest('[hidden]'));
      const i = btns.indexOf(document.activeElement);
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') { e.preventDefault(); btns[(i + (e.key === 'ArrowDown' ? 1 : -1) + btns.length) % btns.length]?.focus(); }
      else if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
        const sb = document.activeElement?.closest?.('[data-sub-toggle]');
        if (sb && ((e.key === 'ArrowRight') !== (sb.getAttribute('aria-expanded') === 'true'))) { e.preventDefault(); sb.click(); return; }
        const ids = [...this.el.querySelectorAll('.ed-m')].filter((b) => !b.hidden).map((b) => b.dataset.menu);
        const mi = ids.indexOf(menuId);
        if (mi >= 0 && ids.length > 1) { e.preventDefault(); this.openMenu(ids[(mi + (e.key === 'ArrowRight' ? 1 : -1) + ids.length) % ids.length]); }
      } else if (e.key === 'Escape') { e.preventDefault(); this.close(); this._barEls.get(`m:${menuId}`)?.focus?.(); }
    });
  }

  _act(act, btn) {
    if (act === 'custombar' && this.customizable) return this.openCustomizer();
    const res = this.onAction?.(act, btn);
    this.sync();
    return res;
  }

  openMenu(which) {
    const dyn = this._dynMenus.get(which), btn = dyn ? dyn.btn : this._barEls.get(`m:${which}`), menuEl = dyn ? dyn.menu : this._menus.get(which);
    if (!menuEl || !btn || btn.hidden) return;
    if (dyn) { dyn.spec.onOpen?.(menuEl); tidySeparators(menuEl); }
    else { this.onOpenMenu?.(which, menuEl); this._syncMenu(menuEl); }
    this._openId = which;
    if (this.app?.popover) this.app.popover.toggle(btn, menuEl, this._paneKey(which), { onClose: () => { if (this._openId === which) this._openId = null; } });
    else { for (const [k, m] of this._menus) if (k !== which) m.hidden = true; menuEl.hidden = !menuEl.hidden; }
  }

  close() {
    if (this.app?.popover && this._openId && this.app.popover.paneId === this._paneKey(this._openId)) this.app.popover.close();
    else if (this._openId) { const m = this._menus.get(this._openId) || this._dynMenus.get(this._openId)?.menu; if (m) m.hidden = true; }
    this._openId = null;
  }

  _itemsSig(items) {
    return (items || []).map((it) => {
      if (!it || it === '-') return String(it);
      if (it.group) return `g:${it.group}`;
      if (it.widget) return `w:${it.widget}`;
      if (it.sub) return `s:${it.sub}:${it.label}:[${this._itemsSig(it.items)}]`;
      return `a:${it.act}:${it.label}:${it.check ? 1 : 0}:${it.radio || ''}:${it.danger ? 1 : 0}:${it.keepOpen ? 1 : 0}:${it.icon || ''}:${it.keys || ''}`;
    }).join('|');
  }

  _replace(menuId, target, items) {
    if (!target) return false;
    const sig = this._itemsSig(items);
    if (target._itemSig !== sig) {
      target._itemSig = sig;
      target.innerHTML = renderMenuItemsHtml(items, this.icon);
      this._widgets(target, items);
      walkActs(items, this._actions, menuId);
      this._syncMenu(this._menus.get(menuId));
      this.app?.popover?.reposition?.();
    } else {
      for (const it of items || []) {
        if (it?.act) setItem(target, it.act, { disabled: !!it.disabled, checked: it.check || it.radio ? !!it.checked : undefined, label: it.label, title: it.title });
      }
      this._syncMenu(this._menus.get(menuId));
    }
    return true;
  }

  setSubmenuItems(menuId, subId, items) { return this._replace(menuId, this._menus.get(menuId)?.querySelector(`[data-sub="${cssEsc(subId)}"] > .ed-sub-items`), items); }
  setMenuItems(menuId, items) { const s = this.menus.find((m) => m.id === menuId); if (s) s.items = items; return this._replace(menuId, this._menus.get(menuId), items); }

  registerMenu(spec) {
    if (!spec?.id) return false;
    this.unregisterMenu(spec.id);
    const btn = this._mkBtn(spec, true), menu = this._mkMenu(spec.id, spec.label, spec.items, (a, b) => spec.onAction?.(a, b));
    this._park.appendChild(menu);
    this._dynMenus.set(spec.id, { spec, btn, menu });
    this.el.querySelector('.ed-zone[data-zone="left"]')?.appendChild(btn);
    return true;
  }

  unregisterMenu(id) {
    const p = this._dynMenus.get(id);
    if (!p) return false;
    if (this._openId === id) this.close();
    p.btn.remove(); p.menu.remove();
    return this._dynMenus.delete(id);
  }

  registerMenuItems(menuId, ownerId, items, onAction) {
    const menuEl = this._menus.get(menuId);
    if (!menuEl || !ownerId || !items?.length) return false;
    this.unregisterMenuItems(menuId, ownerId);
    const box = document.createElement('div');
    box.className = 'ed-pex-ext';
    box.dataset.extOwner = ownerId;
    box.innerHTML = `<hr>${renderMenuItemsHtml(items, this.icon)}`;
    this._wire(box, menuId, (a, b) => onAction?.(a, b));
    menuEl.appendChild(box);
    this._extItems.set(`${menuId}:${ownerId}`, box);
    return true;
  }

  unregisterMenuItems(menuId, ownerId) {
    const k = `${menuId}:${ownerId}`, box = this._extItems.get(k);
    if (!box) return false;
    box.remove();
    return this._extItems.delete(k);
  }

  _syncMenu(menuEl) {
    const states = this.getStates?.();
    if (states) for (const b of menuEl.querySelectorAll('[data-act]')) { const st = states.get(b.dataset.act); if (st) setItem(menuEl, b.dataset.act, st); }
    tidySeparators(menuEl);
  }

  sync() {
    const states = this.getStates?.();
    if (states) for (const [id, node] of this._barEls) {
      if (!node.dataset?.barAct) continue;
      const st = states.get(id), it = this._actions.get(id);
      if (st && it) setBarButton(node, { ...st, title: it.keys && !st.title ? `${st.title || st.label || it.label} (${it.keys})` : (st.title || st.label || it.label) });
    }
    if (this._openId && this._menus.has(this._openId)) this._syncMenu(this._menus.get(this._openId));
  }

  getLayout() { return normalizeLayout(this.prefKey ? this.app?.prefs?.[this.prefKey] : this.app?.prefs?.bars?.[this.id], this.defaultLayout, this._known, this.fixed); }

  saveLayout(layout) {
    const norm = normalizeLayout(layout, this.defaultLayout, this._known, this.fixed);
    if (this.app?.setPref) this.prefKey ? this.app.setPref(this.prefKey, norm) : this.app.setPref('bars', { ...(this.app.prefs?.bars || {}), [this.id]: norm });
    this.applyLayout(norm);
  }

  applyLayout(layout = this.getLayout()) {
    const placed = new Set();
    for (const z of ZONES) {
      const zone = this.el.querySelector(`.ed-zone[data-zone="${z}"]`);
      for (const id of layout[z]) {
        let node = this._barEls.get(id);
        if (!node) {
          const it = this._actions.get(id);
          if (!it) continue;
          const tmp = document.createElement('span');
          const face = it.icon && this.icon ? this.icon(it.icon) : `<span class="ed-a-text">${esc(it.short || it.label.replace(/…$/, ''))}</span>`;
          tmp.innerHTML = `<button type="button" class="tool-btn ed-a${it.icon && this.icon ? ' ed-a-icon' : ''}" data-bar-act="${esc(it.act)}"${it.check ? ' aria-pressed="false"' : ''} title="${esc(it.keys ? `${it.label} (${it.keys})` : it.label)}" aria-label="${esc(it.label)}">${face}</button>`;
          node = tmp.firstElementChild;
          if (!node) continue;
          this._barEls.set(id, node);
        }
        zone.appendChild(node);
        placed.add(id);
      }
    }
    for (const [id, node] of this._barEls) if (!placed.has(id)) this._park.appendChild(node);
    const left = this.el.querySelector('.ed-zone[data-zone="left"]');
    for (const { btn } of this._dynMenus.values()) left?.appendChild(btn);
    this.el.classList.toggle('ed-bar-centered', layout.center.length > 0);
    this.sync();
  }

  async openCustomizer() {
    if (!this.customizable || !this.app?.registerDialog) return;
    if (!this._customizer) {
      const { BarCustomizer, buildCatalog } = await import('./barcustom.js');
      this._customizer = new BarCustomizer(this.app, {
        id: `bar-custom-${this.id}`, catalog: buildCatalog(this.menus, this.slotMeta),
        defaultLayout: this.defaultLayout, fixed: this.fixed, icon: this.icon,
        get: () => this.getLayout(), set: (l) => this.saveLayout(l),
      });
    }
    this._customizer.toggle();
  }

  destroy() {
    this.close();
    this._customizer?.close?.();
    for (const id of [...this._dynMenus.keys()]) this.unregisterMenu(id);
  }
}
