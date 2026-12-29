// The GATT window: a connected device's services and characteristics, each
// characteristic with a panel -- collapsed until opened -- holding what can be
// done to it and nothing it does not permit: Read, Notify, Indicate, Write,
// in the format chosen for it (hex, decimal bytes, or a string), with its
// last value and its permissions.
//
// The values themselves are in the app-wide log (js/gattlog.js), which the
// GATT Events window shows; in tabbed mode, where one window at a time would
// hide it, the events can be split into this window instead.
//
// The tree lives in the shared DeviceStore. Discovery (gatt.discovered) only
// SUMMARISES each service -- a characteristic count, not the characteristics
// -- because a whole tree can exceed the 4 KB websocket frame. So the detail
// is fetched here one service at a time with gatt.tree, which also covers a
// page opened after the device connected, whose tree it never saw at all.
//
// Keys: the tree is a list -- j/k move, Enter/Space open or close, l into an
// open panel's controls, Esc back to its row, h closes / goes to the service.

import { uuidDisplay, FORMATS, WRITE_FORMATS, resolveWriteFormat, DEC_TYPES, DEC_ENDIANS,
  parseFormat, buildFormat, formatPlaceholder, copyVariants, formatValue, parseInput,
  byteLength, defaultFormat, formatKey, rememberFormat, permissions, actionsFor } from '../gattfmt.js';
import { GattEventsView } from './gattevents.js';
import { makeSplitter, clamp } from '../splitter.js';
import { copyText } from '../clipboard.js';
import { isTextField } from '../nav.js';
import { MenuBar } from '../controls/menubar.js';

const OP_DATA_MAX = 244;            // the firmware's per-op limit (src/bt/le/central.c)
const BADGES = [['read', 'R'], ['write', 'W'], ['write_no_response', 'w'], ['notify', 'N'], ['indicate', 'I']];

const ago = (t) => {
  const s = Math.round((Date.now() - t) / 1000);
  return s < 60 ? `${s} s ago` : s < 3600 ? `${Math.round(s / 60)} min ago` : `${Math.round(s / 3600)} h ago`;
};

export class GattWindow {
  constructor(el, ctx) {
    this.app = ctx.app;
    this.ws = ctx.ws;
    this.ctx = ctx;
    this.store = ctx.app.devices;
    this.log = ctx.app.gattLog;
    this.el = el;
    this.addr = '';                 // device shown
    this.sel = '';                  // selected row: 'svc:<id>' | 'chr:<id>'
    this.open = new Set();          // expanded characteristics, by row key
    this.shut = new Set();          // collapsed services, by row key
    this.subs = new Map();          // `${addr}|${id}` -> 'notify' | 'indicate'
    this._panels = new Map();       // `${addr}|${id}` -> panel parts
    this._fetching = new Set();     // addr:service in flight
    this._struct = true;            // rows need rebuilding
    this._dirty = true;

    el.innerHTML = `
      <div class="gatt-bar-host"></div>
      <div class="gatt-body">
        <div class="gatt-tree" role="tree" aria-label="Services and characteristics"></div>
        <div class="splitter g-split" hidden></div>
        <div class="gatt-events-host" hidden></div>
      </div>
      <div class="pane-settings g-uuid-menu" hidden>
        <div class="g-uuid-full"></div>
        <button type="button" class="pane-btn g-uuid-copy">Copy</button>
      </div>
      <div class="pane-settings g-copy-menu" hidden>
        <div class="g-copy-title dim">Copy value as</div>
        <div class="g-copy-list"></div>
      </div>
      <div class="pane-settings g-mtu-menu" hidden>
        <div class="g-mtu-head">Request ATT MTU</div>
        <div class="dim g-mtu-cur"></div>
        <form class="g-mtu-form">
          <input type="number" class="g-mtu-in" min="23" max="255" step="1" inputmode="numeric" aria-label="Requested MTU">
          <button type="submit" class="pane-btn g-mtu-go">Request</button>
        </form>
        <div class="g-mtu-status dim" role="status" aria-live="polite"></div>
      </div>`;
    const q = (s) => el.querySelector(s);
    this._barHost = q('.gatt-bar-host');
    this._note = document.createElement('span');
    this._note.className = 'dim g-note';
    this._note.style.cssText = 'font-size:11px;padding:0 6px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;';
    this._tree = q('.gatt-tree');
    this._body = q('.gatt-body');
    this._split = q('.g-split');
    this._host = q('.gatt-events-host');
    this._uuidMenu = q('.g-uuid-menu');
    this._copyMenu = q('.g-copy-menu');
    this._mtuMenu = q('.g-mtu-menu');
    this._mtuCeiling = 255;
    this._mtuStatus = '';
    this._mtuStatusKind = '';
    this._mtuBusy = false;
    this._mtuTargetAddr = '';
    this._devSig = '';

    this._initMenuBar();
    this._mtuMenu.querySelector('.g-mtu-form').addEventListener('submit', (e) => {
      e.preventDefault();
      this._requestMtu();
    });
    q('.g-uuid-copy').addEventListener('click', async () => {
      const ok = await copyText(q('.g-uuid-full').textContent);
      this._note.textContent = ok ? 'UUID copied' : 'Could not copy';
      this.app.popover.close();
    });

    this._tree.addEventListener('click', (e) => this._onClick(e));
    if (typeof ResizeObserver !== 'undefined') {
      this._ro = new ResizeObserver(() => {
        const fits = this._fitsUuid128();
        if (fits !== this._fitsShown) { this._struct = true; this._dirty = true; }
      });
      this._ro.observe(this._tree);
    }

    // Every advertisement changes the store; only a change to the SHOWN
    // device's tree means new rows (render compares _treeSig). Rebuilding on
    // every one would re-attach the open panels, and moving a focused element
    // drops its focus -- typing in a write box would be impossible while
    // scanning.
    this.store.subscribe(() => { this._dirty = true; });
    this.log.subscribe(() => { this._dirty = true; });
    this._interestKey = ctx.owner || 'gatt';
    ctx.bus.on('gatt.discovered', (d) => this._fill(d.addr), { passive: true });
    ctx.bus.on('gatt.mtu', (ev) => this._onMtuEvent(ev), { passive: true });
    ctx.bus.on('dev.disconnected', (d) => {
      for (const k of [...this.subs.keys()]) if (k.startsWith(`${d.addr}|`)) this.subs.delete(k);
    }, { passive: true });
  }

  // --- keys --------------------------------------------------------------------

  attachKeys(keys) {
    this.keys = keys;
    keys.nav.registerList(this._tree, {
      enter: () => { if (!this.sel) this._step(1); return true; },
      move: (d) => this._step(d),
      first: () => this._stepTo(0),
      last: () => this._stepTo(this._rows().length - 1),
      count: () => this._rows().length,
      activate: () => this._toggle(this.sel),
      right: () => this._right(),
      left: () => this._left(),
    });
  }

  // While an open panel has the keyboard, the banner says how to get back;
  // inside the embedded events view (tabbed view), its keys are the view's.
  context() {
    if (this._eventsHasFocus()) return this._events.context();
    return document.activeElement?.closest?.('.t-panel') ? 'gatt-panel' : 'gatt';
  }

  action(id) {
    if (id.startsWith('events-') && this._events && !this._host.hidden) return this._events.action(id);
    return undefined;
  }

  _eventsHasFocus() {
    return !!this._events && !this._host.hidden && this._host.contains(document.activeElement);
  }

  // --- device and tree ---------------------------------------------------------

  // From the scanner (double-click, "Show in GATT") or the app.
  showDevice(addr) {
    const next = addr || '';
    if (next !== this.addr && (!this._mtuBusy || next !== this._mtuTargetAddr)) {
      this._mtuBusy = false;
      this._mtuTargetAddr = '';
      const goBtn = this._mtuMenu.querySelector('.g-mtu-go');
      if (goBtn) goBtn.disabled = false;
      this._setMtuStatus('', '');
    }
    this.addr = next;
    this.sel = '';
    this._struct = true;
    this._dirty = true;
    this._fill(this.addr);
  }

  // The socket may still be opening when the window is shown (a remote
  // board dials when one of its windows comes on screen). Fetch then.
  onConnect() {
    if (this.addr) this._fill(this.addr);
  }

  // Fetch whatever part of a device's tree the store does not have yet.
  async _fill(addr) {
    const d = addr && this.store.get(addr);
    if (!d || !d.connected || !this.ws.connected) return;
    try {
      if (!d.gatt) {
        const sum = await this.ws.call('gatt.tree', { device: addr });
        this.store.setTree(addr, sum);
      }
      const g = this.store.get(addr).gatt;
      for (const s of g.services || []) {
        if (Array.isArray(s.characteristics)) continue;   // already detailed
        const key = `${addr}:${s.id}`;
        if (this._fetching.has(key)) continue;
        this._fetching.add(key);
        try {
          const det = await this.ws.call('gatt.tree', { device: addr, service: s.id });
          Object.assign(s, det);
          this._struct = true;
          this._dirty = true;
        } finally {
          this._fetching.delete(key);
        }
      }
    } catch (e) {
      if (e.code !== 'discovering') this.app.log('!', `gatt.tree ${addr}: ${e.message}`);
    }
  }

  _gatt() { return this.store.get(this.addr)?.gatt || null; }

  _services() { return this._gatt()?.services || []; }

  // The rows as shown, in order: services, and the characteristics of open ones.
  _rows() {
    const out = [];
    for (const s of this._services()) {
      out.push({ key: `svc:${s.id}`, svc: s });
      if (this.shut.has(`svc:${s.id}`) || !Array.isArray(s.characteristics)) continue;
      for (const c of s.characteristics) out.push({ key: `chr:${c.id}`, svc: s, chr: c });
    }
    return out;
  }

  _row(key) { return this._rows().find((r) => r.key === key) || null; }

  _select(key, scroll = true) {
    if (!key) return false;
    this.sel = key;
    this._dirty = true;
    if (scroll) this._scrollSel = true;
    return true;
  }

  _step(d) {
    const rows = this._rows();
    if (!rows.length) return false;
    const i = rows.findIndex((r) => r.key === this.sel);
    return this._select(rows[clamp((i < 0 ? -1 : i) + d, 0, rows.length - 1)].key);
  }

  _stepTo(i) {
    const rows = this._rows();
    return rows.length ? this._select(rows[clamp(i, 0, rows.length - 1)].key) : false;
  }

  _toggle(key) {
    if (!key) return;
    const set = key.startsWith('svc:') ? this.shut : this.open;
    if (set.has(key)) set.delete(key); else set.add(key);
    this._struct = true;
    this._dirty = true;
  }

  // l: open a closed row; on an open characteristic, into its controls.
  _right() {
    const r = this._row(this.sel);
    if (!r) return;
    if (r.chr) {
      if (!this.open.has(r.key)) { this._toggle(r.key); return; }
      const p = this._panels.get(`${this.addr}|${r.chr.id}`);
      const first = p?.el.querySelector('select, input, button:not([disabled])');
      if (first) { this._tree.removeAttribute('data-nav-active'); first.focus({ preventScroll: true }); }
    } else if (this.shut.has(r.key)) {
      this._toggle(r.key);
    }
  }

  // h: close an open row, or step out to its service.
  _left() {
    const r = this._row(this.sel);
    if (!r) return;
    if (r.chr && this.open.has(r.key)) this._toggle(r.key);
    else if (r.chr) this._select(`svc:${r.svc.id}`);
    else if (!this.shut.has(r.key)) this._toggle(r.key);
  }

  // Back from a panel's controls to its row, list mode on.
  _backToRow() {
    this._tree.focus({ preventScroll: true });
    this._tree.setAttribute('data-nav-active', '');
    this._scrollSel = true;
    this._dirty = true;
  }

  _onClick(e) {
    if (e.target.closest('.t-panel')) return;          // the panel's own controls
    const rowEl = e.target.closest('[data-key]');
    if (!rowEl) return;
    const key = rowEl.dataset.key;
    const uuidEl = e.target.closest('.t-uuid[data-full]');
    this._select(key, false);
    if (uuidEl) { this._uuidMenuFor(uuidEl); return; }  // a 128-bit UUID: show it whole
    this._toggle(key);
  }

  _uuidMenuFor(anchor) {
    this._uuidMenu.querySelector('.g-uuid-full').textContent = anchor.dataset.full;
    this.app.popover.toggle(anchor, this._uuidMenu, 'gatt-uuid');
  }

  _copyMenuFor(anchor, svc, chr, parts) {
    const last = this.log.last(this.addr, chr.id);
    if (!last) return;
    const fmt = this._fmt(svc, chr);
    const list = this._copyMenu.querySelector('.g-copy-list');
    list.replaceChildren();
    for (const v of copyVariants(last.hex, fmt)) {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'g-copy-opt';
      b.dataset.copyId = v.id;
      const lbl = document.createElement('span');
      lbl.className = 'g-copy-lbl';
      lbl.textContent = v.label;
      const prev = document.createElement('span');
      prev.className = 'g-copy-prev dim';
      prev.textContent = v.text.length > 32 ? `${v.text.slice(0, 32)}…` : (v.text || '(empty)');
      b.append(lbl, prev);
      b.addEventListener('click', async () => {
        const ok = await copyText(v.text);
        parts.meta.textContent = ok ? `copied (${v.label})` : 'could not copy';
        this.app.popover.close();
      });
      list.appendChild(b);
    }
    this.app.popover.toggle(anchor, this._copyMenu, 'gatt-copy');
  }

  _setMtuStatus(text, kind = '') {
    this._mtuStatus = text || '';
    this._mtuStatusKind = kind || '';
    const st = this._mtuMenu.querySelector('.g-mtu-status');
    st.textContent = this._mtuStatus;
    st.className = `g-mtu-status${kind ? ` is-${kind}` : ' dim'}`;
    this._dirty = true;
  }

  async _openMtuMenu() {
    if (!this.addr) return;
    const cur = this._gatt()?.mtu || 23;
    const inp = this._mtuMenu.querySelector('.g-mtu-in');
    const infoEl = this._mtuMenu.querySelector('.g-mtu-cur');
    inp.value = String(cur);
    inp.max = String(this._mtuCeiling);
    infoEl.textContent = `Current: ${cur} (range 23–${this._mtuCeiling})`;
    this._setMtuStatus(this._mtuStatus, this._mtuStatusKind);
    const anchor = this.menuBar?.el?.querySelector('[data-menu="device"]') || this._note;
    this.app.popover.toggle(anchor, this._mtuMenu, 'gatt-mtu');
    const info = await this.ws.call('bt.mtu').catch(() => null);
    if (info && Number.isFinite(info.ceiling)) {
      this._mtuCeiling = info.ceiling;
      inp.max = String(info.ceiling);
      infoEl.textContent = `Current: ${this._gatt()?.mtu || cur} (range 23–${info.ceiling})`;
    }
  }

  async _requestMtu() {
    if (!this.addr || this._mtuBusy) return;
    const addr = this.addr;
    const inp = this._mtuMenu.querySelector('.g-mtu-in');
    const want = Number(inp.value);
    if (!Number.isInteger(want) || want < 23 || want > this._mtuCeiling) {
      this._setMtuStatus(`Enter an integer between 23 and ${this._mtuCeiling}.`, 'err');
      return;
    }
    this._mtuBusy = true;
    this._mtuTargetAddr = addr;
    const goBtn = this._mtuMenu.querySelector('.g-mtu-go');
    goBtn.disabled = true;
    this._setMtuStatus(`Requesting MTU ${want}…`, 'warn');
    try {
      const r = await this.ws.call('gatt.mtu', { device: addr, mtu: want });
      if (r.reboot_needed) {
        this._mtuBusy = false;
        goBtn.disabled = false;
        this._setMtuStatus(r.message || `Raising back to ${want} requires a gateway reboot.`, 'warn');
        return;
      }
      if (!r.requesting) {
        this._mtuBusy = false;
        goBtn.disabled = false;
        const kind = r.changed ? 'ok' : (r.status === 'failed' ? 'err' : 'warn');
        this._setMtuStatus(r.message || (r.changed ? `MTU changed to ${r.mtu}` : `MTU unchanged at ${r.mtu}`), kind);
        return;
      }
      this._setMtuStatus(`Negotiating MTU ${want} (reconnecting)…`, 'warn');
    } catch (e) {
      this._mtuBusy = false;
      goBtn.disabled = false;
      this._setMtuStatus(`MTU request failed: ${e.message}`, 'err');
    }
  }

  _onMtuEvent(ev) {
    if (!ev) return;
    const forTarget = this._mtuTargetAddr && ev.addr === this._mtuTargetAddr;
    if (!forTarget && this.addr && ev.addr && ev.addr !== this.addr) return;
    this._mtuBusy = false;
    this._mtuTargetAddr = '';
    const goBtn = this._mtuMenu.querySelector('.g-mtu-go');
    if (goBtn) goBtn.disabled = false;
    const kind = ev.status === 'ok' || ev.status === 'capped' ? 'ok'
      : ev.status === 'failed' ? 'err' : 'warn';
    const msg = ev.message || (ev.changed ? `MTU changed: ${ev.previous} → ${ev.mtu}` : `MTU stayed at ${ev.mtu}`);
    this._setMtuStatus(msg, kind);
    const infoEl = this._mtuMenu.querySelector('.g-mtu-cur');
    if (infoEl && ev.mtu) infoEl.textContent = `Current: ${ev.mtu} (range 23–${this._mtuCeiling})`;
    if (ev.mtu && this.store.get(ev.addr)?.gatt) {
      this.store.get(ev.addr).gatt.mtu = ev.mtu;
    }
    if (forTarget && ev.addr && this.store.get(ev.addr)?.connected) {
      this.addr = ev.addr;
      this._struct = true;
    }
    this._dirty = true;
  }

  // --- formats -------------------------------------------------------------------

  _fmt(svc, chr) {
    return (this.app.prefs.gattFormats || {})[formatKey(svc.uuid, chr.uuid)] || defaultFormat(chr.uuid);
  }

  _setFmt(svc, chr, fmt) {
    this.app.setPref('gattFormats', rememberFormat(this.app.prefs.gattFormats, formatKey(svc.uuid, chr.uuid), fmt));
  }

  _writeFmtPref(svc, chr) {
    return (this.app.prefs.gattWriteFormats || {})[formatKey(svc.uuid, chr.uuid)] || 'same';
  }

  _writeFmt(svc, chr) {
    return resolveWriteFormat(this._writeFmtPref(svc, chr), this._fmt(svc, chr));
  }

  _setWriteFmt(svc, chr, wfmt) {
    const key = formatKey(svc.uuid, chr.uuid);
    const cur = { ...(this.app.prefs.gattWriteFormats || {}) };
    if (!wfmt || wfmt === 'same') {
      delete cur[key];
      this.app.setPref('gattWriteFormats', cur);
    } else {
      this.app.setPref('gattWriteFormats', rememberFormat(cur, key, wfmt));
    }
  }

  onPrefs(prefs) {
    // Only UUID-128 changes the rows themselves (every label). A format
    // change is a repaint: rebuilding would re-attach the open panels, which
    // drops focus and can swallow a click in flight.
    const full = !!prefs?.gattUuid128;
    if (full !== this._fullShown) { this._fullShown = full; this._struct = true; }
    this._dirty = true;
    this._events?.onPrefs();
  }

  // --- a characteristic's panel ----------------------------------------------------

  _panel(svc, chr) {
    const key = `${this.addr}|${chr.id}`;
    const have = this._panels.get(key);
    if (have && have.uuid === chr.uuid) return have;
    const addr = this.addr;
    const acts = actionsFor(chr.flags);
    const el = document.createElement('div');
    el.className = 't-panel';
    el.innerHTML = `
      <div class="tp-line"><span class="tp-k">Permissions</span><span class="tp-perms"></span></div>
      <div class="tp-line"><label class="tp-k" for="">Format</label>
        <select class="tp-fmt" aria-label="Format"></select>
        <select class="tp-dec-type" aria-label="Decimal type" hidden></select>
        <select class="tp-dec-end" aria-label="Byte order" hidden></select></div>
      <div class="tp-line"><span class="tp-k">Last value</span>
        <button type="button" class="tp-val" title="Copy"></button><span class="tp-meta dim"></span></div>
      <div class="tp-actions"></div>
      <form class="tp-write" hidden>
        <select class="tp-wfmt" aria-label="Write format"></select>
        <input class="tp-in" type="text" spellcheck="false" autocomplete="off" aria-label="Value to write">
        <label class="tp-resp dim" hidden><input type="checkbox" class="tp-resp-cb" checked> with response</label>
        <button type="submit" class="pane-btn">Write</button>
        <span class="tp-preview dim"></span>
        <span class="tp-err"></span>
      </form>`;
    const q = (s) => el.querySelector(s);
    q('.tp-perms').textContent = permissions(chr.flags).join(' · ') || '—';
    const sel = q('.tp-fmt');
    for (const [v, t] of FORMATS) { const o = document.createElement('option'); o.value = v; o.textContent = t; sel.appendChild(o); }
    const decType = q('.tp-dec-type');
    for (const [v, t] of DEC_TYPES) { const o = document.createElement('option'); o.value = v; o.textContent = t; decType.appendChild(o); }
    const decEnd = q('.tp-dec-end');
    for (const [v, t] of DEC_ENDIANS) { const o = document.createElement('option'); o.value = v; o.textContent = t; decEnd.appendChild(o); }
    const wfmt = q('.tp-wfmt');
    for (const [v, t] of WRITE_FORMATS) { const o = document.createElement('option'); o.value = v; o.textContent = t; wfmt.appendChild(o); }
    const onFmtChange = () => this._setFmt(svc, chr, buildFormat(sel.value, decType.value, decEnd.value));
    sel.addEventListener('change', onFmtChange);
    decType.addEventListener('change', onFmtChange);
    decEnd.addEventListener('change', onFmtChange);
    wfmt.addEventListener('change', () => {
      this._setWriteFmt(svc, chr, wfmt.value);
      this._paintWritePreview(svc, chr, parts);
    });

    const actions = q('.tp-actions');
    const button = (label, fn) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'pane-btn';
      b.textContent = label;
      b.addEventListener('click', fn);
      actions.appendChild(b);
      return b;
    };
    const parts = { el, uuid: chr.uuid, sel, decType, decEnd, wfmt, val: q('.tp-val'), meta: q('.tp-meta'), input: q('.tp-in'), preview: q('.tp-preview'), err: q('.tp-err') };
    parts.input.addEventListener('input', () => this._paintWritePreview(svc, chr, parts));
    if (acts.read) parts.read = button('Read', () => this._read(addr, chr));
    if (acts.notify) parts.notify = button('Notify', () => this._subscribe(addr, chr, 'notify'));
    if (acts.indicate) parts.indicate = button('Indicate', () => this._subscribe(addr, chr, 'indicate'));
    if (acts.write) {
      const form = q('.tp-write');
      form.hidden = false;
      if (acts.chooseResponse) q('.tp-resp').hidden = false;
      form.addEventListener('submit', (e) => {
        e.preventDefault();
        const resp = acts.chooseResponse ? q('.tp-resp-cb').checked : acts.response;
        this._write(addr, svc, chr, parts, resp);
      });
    }
    parts.val.addEventListener('click', () => this._copyMenuFor(parts.val, svc, chr, parts));
    // Esc from a control goes back to the row (after a text field's own Esc
    // has left the field, which the key layer does first).
    el.addEventListener('keydown', (e) => {
      if (e.key === 'Escape' && !e.defaultPrevented && !isTextField(e.target)) { e.preventDefault(); this._backToRow(); }
    });
    this.keys?.ownEscape(parts.input, () => { this._backToRow(); return true; });
    this._panels.set(key, parts);
    return parts;
  }

  _paintPanel(svc, chr, p) {
    const fmt = this._fmt(svc, chr);
    const f = parseFormat(fmt);
    if (p.sel.value !== f.base) p.sel.value = f.base;
    p.decType.hidden = f.base !== 'dec';
    p.decEnd.hidden = f.base !== 'dec' || !f.hasEndian;
    if (f.base === 'dec') {
      if (p.decType.value !== f.decType) p.decType.value = f.decType;
      if (f.hasEndian && p.decEnd.value !== f.endian) p.decEnd.value = f.endian;
    }
    const wpref = this._writeFmtPref(svc, chr);
    if (p.wfmt.value !== wpref) p.wfmt.value = wpref;
    p.input.placeholder = formatPlaceholder(this._writeFmt(svc, chr));
    this._paintWritePreview(svc, chr, p);
    const last = this.log.last(this.addr, chr.id);
    p.val.textContent = last ? (formatValue(last.hex, fmt) || '(empty)') : '—';
    p.val.disabled = !last;
    if (last && !/copied|copy/.test(p.meta.textContent)) p.meta.textContent = `${last.src} · ${last.len} B · ${ago(last.t)}`;
    else if (!last) p.meta.textContent = chr.flags?.includes('read') ? 'not read yet' : '';
    const sub = this.subs.get(`${this.addr}|${chr.id}`);
    for (const m of ['notify', 'indicate']) {
      if (!p[m]) continue;
      const on = sub === m;
      p[m].classList.toggle('on', on);
      p[m].setAttribute('aria-pressed', String(on));
      p[m].textContent = `${m === 'notify' ? 'Notify' : 'Indicate'}: ${on ? 'on' : 'off'}`;
    }
  }

  // --- operations (each result goes to the log) -------------------------------------

  async _read(addr, chr) {
    try {
      await this.ws.call('gatt.read', { device: addr, id: chr.id });
    } catch (e) {
      this.log.add({ addr, id: chr.id, uuid: chr.uuid, src: 'error', note: `read: ${e.message}` });
    }
  }

  async _subscribe(addr, chr, mode) {
    const k = `${addr}|${chr.id}`;
    const want = this.subs.get(k) === mode ? 'off' : mode;
    try {
      await this.ws.call('gatt.subscribe', { device: addr, id: chr.id, mode: want });
      if (want === 'off') this.subs.delete(k); else this.subs.set(k, want);
    } catch (e) {
      this.log.add({ addr, id: chr.id, uuid: chr.uuid, src: 'error', note: `${mode}: ${e.message}` });
    }
    this._dirty = true;
  }

  _paintWritePreview(svc, chr, p) {
    const raw = p.input.value;
    if (!raw) { p.preview.textContent = ''; return; }
    const r = parseInput(raw, this._writeFmt(svc, chr));
    if (!r.ok) { p.preview.textContent = ''; return; }
    const n = byteLength(r.hex);
    const spaced = formatValue(r.hex, 'hex');
    const clipped = spaced.length > 47 ? `${spaced.slice(0, 47)}…` : spaced;
    p.preview.textContent = n ? `→ ${n} B: ${clipped}` : '→ 0 B';
  }

  async _write(addr, svc, chr, p, response) {
    const fmt = this._writeFmt(svc, chr);
    const r = parseInput(p.input.value, fmt);
    p.err.textContent = '';
    if (!r.ok) { p.err.textContent = r.error; return; }
    const n = byteLength(r.hex);
    const mtu = this._gatt()?.mtu || 23;
    const max = Math.min(mtu - 3, OP_DATA_MAX);
    if (n > max) { p.err.textContent = `${n} bytes: more than the ${max} this link takes in one write`; return; }
    try {
      await this.ws.call('gatt.write', { device: addr, id: chr.id, value: r.hex, response });
      this.log.add({ addr, id: chr.id, uuid: chr.uuid, src: 'write', hex: r.hex, note: response ? 'with response' : 'without response' });
    } catch (e) {
      p.err.textContent = e.message;
      this.log.add({ addr, id: chr.id, uuid: chr.uuid, src: 'error', note: `write: ${e.message}` });
    }
  }

  // --- the events split (tabbed view only) ---------------------------------------------

  _splitPref() {
    const p = this.app.prefs.gattSplit || {};
    return { on: !!p.on, axis: p.axis === 'y' ? 'y' : 'x', ratio: Number.isFinite(p.ratio) ? clamp(p.ratio, 0.15, 0.85) : 0.55 };
  }

  _setSplit(patch) {
    this.app.setPref('gattSplit', { ...this._splitPref(), ...patch });
    this._layoutSplit();
  }

  _buildMenus(conn = []) {
    const devItems = conn.length
      ? conn.map((d) => ({
          act: `dev:${d.addr}`,
          label: d.name ? `${d.name} · ${d.addr}` : d.addr,
          radio: true,
          noPin: true,
        }))
      : [{ act: 'dev:none', label: 'No device connected', noPin: true }];

    return [
      {
        id: 'device',
        label: 'Device',
        items: [
          { sub: 'devs', label: 'Select Device', items: devItems },
          { act: 'mtu', label: 'Request ATT MTU…' },
          '-',
          { act: 'disconnect', label: 'Disconnect', danger: true },
        ],
      },
      {
        id: 'view',
        label: 'View',
        items: [
          { act: 'u128', label: 'Full 128-bit UUIDs', check: true, keepOpen: true },
          '-',
          { act: 'expand-all', label: 'Expand All Services' },
          { act: 'collapse-all', label: 'Collapse All Services' },
          '-',
          { act: 'split-ev', label: 'Split Events Panel', check: true, keepOpen: true },
          {
            sub: 'split-axis',
            label: 'Split Orientation',
            items: [
              { act: 'axis:x', label: 'Side by side', radio: true, noPin: true },
              { act: 'axis:y', label: 'Stacked', radio: true, noPin: true },
            ],
          },
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
    ];
  }

  _initMenuBar() {
    const scope = this.ctx?.scope || '';
    const id = scope ? `gatt${scope}` : 'gatt';
    const opts = {
      id,
      prefKey: scope ? null : 'gattBar',
      menus: this._buildMenus([]),
      slots: { status: this._note },
      slotMeta: [{ id: 'slot:status', label: 'Device status', face: 'Status' }],
      defaultLayout: { left: ['m:device', 'm:view'], center: [], right: ['slot:status'] },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._menuStates(),
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.replaceChildren(this.menuBar.el);
    this.menuBar.sync();
  }

  _menuStates() {
    const m = new Map();
    const conn = this.store.connected();
    const g = this._gatt();
    const tabs = !!this.app.tabsMode;
    const p = this._splitPref();
    const splitOn = tabs && p.on;

    m.set('dev:none', { disabled: true });
    for (const d of conn) m.set(`dev:${d.addr}`, { checked: d.addr === this.addr });
    m.set('mtu', {
      label: g?.mtu ? `Request ATT MTU (${g.mtu})…` : 'Request ATT MTU…',
      disabled: !this.addr || !conn.length,
    });
    m.set('disconnect', { disabled: !this.addr || !conn.length });
    m.set('u128', { checked: !!this.app.prefs.gattUuid128 });
    const hasSvcs = this._services().length > 0;
    m.set('expand-all', { disabled: !hasSvcs });
    m.set('collapse-all', { disabled: !hasSvcs });
    m.set('split-ev', { checked: splitOn, hidden: !tabs });
    m.set('axis:x', { checked: p.axis === 'x', hidden: !splitOn });
    m.set('axis:y', { checked: p.axis === 'y', hidden: !splitOn });
    return m;
  }

  _onMenuAction(act) {
    if (act.startsWith('dev:')) {
      const addr = act.slice(4);
      if (addr && addr !== 'none') this.showDevice(addr);
      return;
    }
    if (act === 'mtu') { this._openMtuMenu(); return; }
    if (act === 'disconnect') {
      if (this.addr) this.ws.call('dev.disconnect', { device: this.addr }).catch((e) => this.app.log('!', e.message));
      return;
    }
    if (act === 'u128') {
      this.app.setPref('gattUuid128', !this.app.prefs.gattUuid128);
      this.menuBar?.sync();
      return;
    }
    if (act === 'expand-all') {
      this.shut.clear();
      this._struct = true;
      this._dirty = true;
      return;
    }
    if (act === 'collapse-all') {
      this.shut.clear();
      for (const s of this._services()) this.shut.add(`svc:${s.id}`);
      this._struct = true;
      this._dirty = true;
      return;
    }
    if (act === 'split-ev') { this._setSplit({ on: !this._splitPref().on }); return; }
    if (act === 'axis:x' || act === 'axis:y') { this._setSplit({ axis: act.slice(5) }); }
  }

  // Shown only in tabbed view, where the GATT Events window cannot sit beside
  // this one; in tiled view, use that window.
  _layoutSplit() {
    const tabs = !!this.app.tabsMode;
    const p = this._splitPref();
    const on = tabs && p.on;
    this._split.hidden = !on;
    this._host.hidden = !on;
    this._body.dataset.axis = p.axis;
    this._body.classList.toggle('is-split', on);
    this._tree.style.flexBasis = on ? `${(p.ratio * 100).toFixed(1)}%` : '';
    this.menuBar?.sync();
    if (on && !this._events) {
      this._events = new GattEventsView(this._host, this.ctx, { embedded: true });
      if (this.keys) this._events.attachKeys(this.keys);
    }
    if (on && this._splitAxis !== p.axis) {
      this._splitter?.destroy();
      this._splitAxis = p.axis;
      this._split.dataset.axis = p.axis;
      let start = 0, total = 1;
      this._splitter = makeSplitter(this._split, {
        axis: p.axis,
        onStart: () => {
          const r = this._body.getBoundingClientRect();
          const t = this._tree.getBoundingClientRect();
          total = p.axis === 'x' ? r.width : r.height;
          start = p.axis === 'x' ? t.width : t.height;
        },
        onDrag: (d) => { this._tree.style.flexBasis = `${(clamp((start + d) / total, 0.15, 0.85) * 100).toFixed(1)}%`; },
        onEnd: () => {
          const t = this._tree.getBoundingClientRect();
          this._setSplit({ ratio: clamp((p.axis === 'x' ? t.width : t.height) / total, 0.15, 0.85) });
        },
      });
    }
  }

  // --- rendering ------------------------------------------------------------------------

  onShow() {
    this.ws.setInterest?.(this._interestKey, ['gatt']);
    this._struct = true;
    this._dirty = true;
    this._fill(this.addr);
  }

  onHide() {
    this.menuBar?.close();
    this.ws.clearInterest?.(this._interestKey);
  }

  dispose() {
    this.onHide();
    this.menuBar?.destroy();
    this._ro?.disconnect?.();
    this._splitter?.destroy?.();
    this._events?.destroy?.();
  }

  onResize() {
    if (this._fitsUuid128() !== this._fitsShown) this._struct = true;
    this._dirty = true;
  }

  _fitsUuid128() {
    // 36 monospace chars (~260 px) plus caret, padding, and R/W/N badges fits cleanly at >= 360 px.
    return (this._tree?.clientWidth || 0) >= 360;
  }

  render() {
    const tabs = !!this.app.tabsMode;
    if (tabs !== this._tabs) { this._tabs = tabs; this._layoutSplit(); }
    if (this._events && !this._host.hidden) { this._events.follow(this.addr); this._events.render(); }
    if (!this._dirty) return;
    this._dirty = false;

    const conn = this.store.connected();
    if (!this.addr || !conn.some((d) => d.addr === this.addr)) {
      const next = conn[0]?.addr || '';
      if (next !== this.addr) { this.addr = next; this._struct = true; this._fill(next); }
    }
    if (this.addr !== this._filled) { this._filled = this.addr; this._fill(this.addr); }
    const sig = this._treeSig();
    if (sig !== this._sig) { this._sig = sig; this._struct = true; }
    if (this._fitsUuid128() !== this._fitsShown) this._struct = true;
    this._renderBar(conn);
    if (this._struct) this._rebuild();
    this._paint();
  }

  _treeSig() {
    return `${this.addr}#${this._services().map((s) => `${s.id}:${s.uuid}:${Array.isArray(s.characteristics)
      ? s.characteristics.map((c) => `${c.id}=${c.uuid}`).join(',') : '?'}`).join(';')}`;
  }

  _renderBar(conn) {
    const devSig = conn.map((d) => `${d.addr}=${d.name || ''}`).join('|');
    if (devSig !== this._devSig && this.menuBar) {
      this._devSig = devSig;
      this.menuBar.menus = this._buildMenus(conn);
    }
    const cur = conn.find((d) => d.addr === this.addr);
    const g = this._gatt();
    if (this._mtuStatus) {
      this._note.textContent = this._mtuStatus;
    } else if (!conn.length) {
      this._note.textContent = 'no device connected';
    } else {
      const who = cur?.name || this.addr;
      const tail = !g ? 'discovering…' : g.truncated ? 'TRUNCATED' : (g.mtu ? `MTU ${g.mtu}` : '');
      this._note.textContent = tail ? `${who} · ${tail}` : who;
    }
    this.menuBar?.sync();
  }

  _label(uuid) {
    const s = document.createElement('span');
    s.className = 't-uuid';
    const u = uuidDisplay(uuid, !!this.app.prefs.gattUuid128, this._fitsUuid128());
    s.textContent = u.text;
    s.title = u.title;
    if (u.is128) {
      s.dataset.full = u.title;                    // click for Copy popover
      if (u.text !== u.title) s.dataset.trunc = '1';
    }
    return s;
  }

  _rebuild() {
    this._struct = false;
    this._fullShown = !!this.app.prefs.gattUuid128;
    this._fitsShown = this._fitsUuid128();
    const frag = document.createDocumentFragment();
    const live = new Set();
    for (const s of this._services()) {
      const sk = `svc:${s.id}`;
      const sr = document.createElement('div');
      sr.className = 't-row t-svc';
      sr.dataset.key = sk;
      sr.setAttribute('aria-expanded', String(!this.shut.has(sk)));
      const caret = document.createElement('span');
      caret.className = 't-caret';
      caret.textContent = this.shut.has(sk) ? '▸' : '▾';
      const n = document.createElement('span');
      n.className = 't-count dim';
      n.textContent = Array.isArray(s.characteristics) ? `${s.characteristics.length}` : 'loading…';
      sr.append(caret, this._label(s.uuid), n);
      frag.appendChild(sr);
      if (this.shut.has(sk) || !Array.isArray(s.characteristics)) continue;
      for (const c of s.characteristics) {
        const ck = `chr:${c.id}`;
        const cr = document.createElement('div');
        cr.className = 't-row t-chr';
        cr.dataset.key = ck;
        cr.dataset.id = c.id;
        const isOpen = this.open.has(ck);
        cr.setAttribute('aria-expanded', String(isOpen));
        const cc = document.createElement('span');
        cc.className = 't-caret';
        cc.textContent = isOpen ? '▾' : '▸';
        const badges = document.createElement('span');
        badges.className = 't-flags';
        const f = new Set(c.flags || []);
        badges.textContent = BADGES.filter(([k]) => f.has(k)).map(([, b]) => b).join(' ');
        badges.title = permissions(c.flags).join(', ');
        const v = document.createElement('span');
        v.className = 't-val';
        cr.append(cc, this._label(c.uuid), badges, v);
        frag.appendChild(cr);
        if (isOpen) {
          const p = this._panel(s, c);
          live.add(`${this.addr}|${c.id}`);
          frag.appendChild(p.el);
        }
      }
    }
    // A panel whose characteristic is gone (another device, a new tree) goes too.
    for (const k of [...this._panels.keys()]) if (!k.startsWith(`${this.addr}|`)) this._panels.delete(k);
    // Preserve scroll position and focus across DOM rebuilds so expanding or
    // collapsing a service/characteristic never jumps the viewport.
    const scrollTop = this._tree.scrollTop;
    const scrollLeft = this._tree.scrollLeft;
    const ae = document.activeElement;
    const inTree = ae && this._tree.contains(ae);
    this._tree.replaceChildren(frag);
    this._tree.scrollTop = scrollTop;
    this._tree.scrollLeft = scrollLeft;
    if (inTree && ae.isConnected && document.activeElement !== ae) ae.focus({ preventScroll: true });
  }

  _paint() {
    for (const rowEl of this._tree.querySelectorAll('.t-row')) {
      const on = rowEl.dataset.key === this.sel;
      if (on) rowEl.setAttribute('aria-selected', 'true'); else rowEl.removeAttribute('aria-selected');
    }
    for (const r of this._rows()) {
      if (!r.chr) continue;
      const rowEl = this._tree.querySelector(`.t-chr[data-id="${CSS.escape(r.chr.id)}"]`);
      const last = this.log.last(this.addr, r.chr.id);
      const v = rowEl?.querySelector('.t-val');
      if (v) v.textContent = last ? formatValue(last.hex, this._fmt(r.svc, r.chr)).slice(0, 40) : '';
      if (this.open.has(r.key)) {
        const p = this._panels.get(`${this.addr}|${r.chr.id}`);
        if (p) this._paintPanel(r.svc, r.chr, p);
      }
    }
    if (this._scrollSel) {
      this._scrollSel = false;
      this._tree.querySelector('.t-row[aria-selected]')?.scrollIntoView({ block: 'nearest' });
    }
    // Ages tick over without any event, so keep repainting while panels are open.
    if (this.open.size) this._dirty = true;
  }
}
