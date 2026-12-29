import { test } from 'node:test';
import assert from 'node:assert/strict';

function installMockDom() {
  class MockClassList {
    constructor() { this._set = new Set(); }
    add(...a) { a.forEach((x) => x && this._set.add(x)); }
    remove(...a) { a.forEach((x) => this._set.delete(x)); }
    toggle(x, f) { (f === undefined ? !this._set.has(x) : f) ? this._set.add(x) : this._set.delete(x); }
    contains(x) { return this._set.has(x); }
  }
  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.className = '';
      this.children = [];
      this.parentNode = null;
      this.style = {};
      this.dataset = {};
      this.attributes = {};
      this.classList = new MockClassList();
      this.hidden = false;
      this.disabled = false;
      this.scrollTop = 0;
      this.scrollHeight = 400;
      this.clientHeight = 260;
      this._listeners = new Map();
      this._text = '';
      this._html = '';
      this._rect = { left: 0, right: 100, width: 100, top: 0, height: 22 };
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('um-pd-bar-host')) {
        const host = new MockEl('div'); host.className = 'um-pd-bar-host';
        const imp = new MockEl('input'); imp.className = 'um-pd-imp-in'; imp.hidden = true;
        const wrap = new MockEl('div'); wrap.className = 'um-pd-wrap';
        const tbl = new MockEl('table'); tbl.className = 'um-pd-table';
        const th = new MockEl('thead');
        const tb = new MockEl('tbody');
        tbl.append(th, tb);
        wrap.append(tbl);
        const menu = new MockEl('div'); menu.className = 'um-pd-menu'; menu.hidden = true;
        const regs = new MockEl('div'); regs.className = 'um-pd-regs-pop'; regs.hidden = true;
        this.append(host, imp, wrap, menu, regs);
      } else if (this._html.includes('um-regs')) {
        const read = new MockEl('button'); read.className = 'um-regs-read';
        const chip = new MockEl('span'); chip.className = 'um-regs-chip';
        const err = new MockEl('div'); err.className = 'um-regs-err';
        const list = new MockEl('div'); list.className = 'um-regs-list';
        this.append(read, chip, err, list);
      } else if (this._html.includes('um-f-clear')) {
        const clr = new MockEl('button'); clr.className = 'um-f-clear';
        this.append(clr);
      } else if (this._html.includes('um-e-go')) {
        const go = new MockEl('button'); go.className = 'um-e-go';
        this.append(go);
      } else if (this._html.includes('ed-bar-park')) {
        for (const z of ['left', 'center', 'right']) {
          const ze = new MockEl('div'); ze.className = 'ed-zone'; ze.dataset.zone = z;
          this.append(ze);
        }
        const park = new MockEl('div'); park.className = 'ed-bar-park'; park.hidden = true;
        this.append(park);
      }
    }
    get innerHTML() { return this._html; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    getBoundingClientRect() { return this._rect; }
    appendChild(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.push(c); } return c; }
    prepend(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.unshift(c); } return c; }
    append(...nodes) { nodes.forEach((n) => this.appendChild(n)); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } }
    remove() { this.parentNode?.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; this.append(...nodes); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    hasAttribute(k) { return k in this.attributes; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    _walk(pred, out = []) {
      for (const c of this.children) {
        if (pred(c)) out.push(c);
        c._walk?.(pred, out);
      }
      return out;
    }
    querySelector(sel) {
      if (sel === 'thead' || sel === 'tbody' || sel === 'colgroup') {
        return this._walk((c) => c.tagName === sel.toUpperCase())[0] || null;
      }
      if (sel.startsWith('.')) {
        const cls = sel.slice(1).split('[')[0];
        const mZone = sel.match(/\[data-zone="([^"]+)"\]/);
        return this._walk((c) => c.className.split(/\s+/).includes(cls) && (!mZone || c.dataset.zone === mZone[1]))[0] || null;
      }
      return null;
    }
    querySelectorAll(sel) {
      if (sel === 'th[data-key]') return this._walk((c) => c.tagName === 'TH' && !!c.dataset.key);
      if (sel.startsWith('.')) {
        const cls = sel.slice(1);
        return this._walk((c) => c.className.split(/\s+/).includes(cls));
      }
      return [];
    }
  }
  const ls = new Map();
  globalThis.localStorage = {
    getItem: (k) => (ls.has(k) ? ls.get(k) : null),
    setItem: (k, v) => ls.set(k, String(v)),
    removeItem: (k) => ls.delete(k),
  };
  globalThis.document = {
    createElement: (tag) => new MockEl(tag),
    createDocumentFragment: () => new MockEl('frag'),
    createTextNode: (t) => ({ textContent: String(t) }),
    getElementById: () => null,
    head: new MockEl('head'),
    body: new MockEl('body'),
  };
  globalThis.window = globalThis;
}

installMockDom();

const { pdColumns, sortPdRows } = await import('../src/events-columns.js');
const { PdRing, UsbRing } = await import('../src/ring.js');
const { UsbMeterPdWindow } = await import('../src/windows/pd-win.js');

test('UsbMeterPdWindow: standardized MenuBar, View->Filter/Columns, drag-to-reorder, and tap titlebar sort (asc/desc/default)', async () => {
  pdColumns.reset();

  const pdRing = new PdRing(32);
  // Push 3 PD messages with distinct timestamps, lengths, and message types
  pdRing.push({ tUs: 3_000_000, kind: 'msg', sop: 0, dataLen: 6, dataHex: 'a1012c910108' }); // Request (len 6)
  pdRing.push({ tUs: 1_000_000, kind: 'msg', sop: 0, dataLen: 2, dataHex: '6100' });         // GoodCRC (len 2)
  pdRing.push({ tUs: 2_000_000, kind: 'msg', sop: 0, dataLen: 10, dataHex: 'a1112c9101082cd10200' }); // Source_Capabilities (len 10)

  const src = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    captureT0Us: 0,
    desc: { model: 'KM003C', serial: '022862', caps: { pd: true, regs: true } },
    pdRing,
    usbRing: new UsbRing(8),
  };
  const store = {
    app: { popover: null },
    selectedPd: -1,
    selectedUsb: -1,
    viewWindow: { fromUs: 0, toUs: 0 },
    subscribe: () => () => {},
    trackDialog: (d) => d,
    allSources: () => [src],
    getSource: () => src,
    selectSource() {},
    setEventSelection() {},
    acquireLease() {},
    releaseLease() {},
    isSessionLogged: () => false,
    openLogDialog() {},
  };

  const el = document.createElement('div');
  const win = new UsbMeterPdWindow(el, store);
  win.onShow();
  win.render();

  // 1. Standardized MenuBar categories (File, Data, View, Logging, Device) with zero legacy buttons
  assert.deepEqual(win.menuBar.menus.map((m) => m.id), ['file', 'data', 'view', 'logging', 'device']);
  assert.equal(el.querySelector('.um-pd-filter-btn'), null, 'no flat Filter button clutter');
  assert.equal(el.querySelector('.um-pd-cols-btn'), null, 'no flat Columns button clutter');
  assert.equal(el.querySelector('.um-pd-exp-btn'), null, 'no flat Export button clutter');

  // 2. View -> Columns hides & shows columns and refuses hiding the last remaining visible column
  const visBefore = pdColumns.visible().map((c) => c.key);
  assert.ok(visBefore.includes('len'));
  await win._onMenuAction('col:len');
  assert.ok(!pdColumns.visible().map((c) => c.key).includes('len'), 'View->Columns hides column');
  await win._onMenuAction('col:len');
  assert.ok(pdColumns.visible().map((c) => c.key).includes('len'), 'View->Columns re-shows column');

  // Hide all but one column -> last column checkbox must be disabled
  for (const c of pdColumns.visible().slice(1)) await win._onMenuAction(`col:${c.key}`);
  const soleKey = pdColumns.visible()[0].key;
  assert.equal(win._actionStates().get(`col:${soleKey}`)?.disabled, true, 'cannot hide last remaining column');
  await win._onMenuAction('col-reset');
  assert.deepEqual(pdColumns.visible().map((c) => c.key), visBefore, 'Reset Columns restores defaults');

  // 3. Tap/click column titlebar sorts ascending -> descending -> default (numeric-aware on Len!)
  const fire = (target, evName, payload = {}) => {
    for (const fn of target._listeners.get(evName) || []) {
      fn({ currentTarget: target, type: evName, button: 0, pointerId: 1, preventDefault() {}, stopPropagation() {}, ...payload });
    }
  };
  const findColBtn = (key) => {
    const th = win._thead.children[0].children.find((h) => h.dataset.key === key);
    return th.children.find((c) => c.className === 'um-col-btn');
  };

  // Click 'len' header (< 6px movement = tap to sort)
  const lenBtn1 = findColBtn('len');
  fire(lenBtn1, 'pointerdown', { clientX: 50 });
  fire(lenBtn1, 'pointerup', { clientX: 51 });
  win.render();
  assert.deepEqual(pdColumns.state.sort, { key: 'len', dir: 'asc' });
  assert.deepEqual(win._visRows.map((r) => Number(r.cells.len)), [2, 6, 10], 'numeric ascending sort on Len (2 < 6 < 10)');
  assert.equal(win._thead.children[0].children.find((h) => h.dataset.key === 'len').getAttribute('aria-sort'), 'ascending');

  // Click 'len' again -> descending (10 > 6 > 2)
  const lenBtn2 = findColBtn('len');
  fire(lenBtn2, 'pointerdown', { clientX: 50 });
  fire(lenBtn2, 'pointerup', { clientX: 50 });
  win.render();
  assert.deepEqual(pdColumns.state.sort, { key: 'len', dir: 'desc' });
  assert.deepEqual(win._visRows.map((r) => Number(r.cells.len)), [10, 6, 2], 'numeric descending sort on Len');

  // Click 'len' third time -> back to default arrival order
  const lenBtn3 = findColBtn('len');
  fire(lenBtn3, 'pointerdown', { clientX: 50 });
  fire(lenBtn3, 'pointerup', { clientX: 50 });
  win.render();
  assert.equal(pdColumns.state.sort, null, 'third click clears sort back to default');
  assert.deepEqual(win._visRows.map((r) => Number(r.cells.len)), [6, 2, 10], 'default arrival order restored');

  // 4. Drag column header horizontally (> 6px) reorders columns
  const hdrs = win._thead.children[0].children.filter((h) => !!h.dataset.key);
  hdrs.forEach((h, i) => { h._rect = { left: i * 100, right: (i + 1) * 100, width: 100, top: 0, height: 22 }; });
  const key0 = hdrs[0].dataset.key;
  const key2 = hdrs[2].dataset.key;
  const btn0 = hdrs[0].children.find((c) => c.className === 'um-col-btn');
  fire(btn0, 'pointerdown', { clientX: 30 });
  fire(btn0, 'pointermove', { clientX: 280 }); // right half of col[2] -> drop after col[2]
  fire(btn0, 'pointerup', { clientX: 280 });
  const newOrder = pdColumns.visible().map((c) => c.key);
  assert.ok(newOrder.indexOf(key0) > newOrder.indexOf(key2), `drag moved ${key0} after ${key2}: ${newOrder}`);

  // 5. View -> Filter toggles work cleanly
  await win._onMenuAction('filter-msg');
  assert.equal(win._filter.msg, false);
  assert.equal(win._filter.only, true);
  win.render();
  assert.equal(win._visRows.length, 0, 'unticking PD Messages hides msg rows');
  await win._onMenuAction('filter-clear');
  win.render();
  assert.equal(win._visRows.length, 3, 'Clear Filter restores all rows');

  // Direct sortPdRows sanity check
  assert.equal(sortPdRows([], { key: 'len', dir: 'asc' }).length, 0);

  win.dispose();
  pdColumns.reset();
});
