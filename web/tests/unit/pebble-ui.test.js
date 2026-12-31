import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

import {
  WIN_ID,
  MIN_SHELL_API,
  UI_VERSION,
  LAYOUT_PATH,
  PUI_TOPICS,
  FACEPLATES,
  DATA_SOURCE_PRESETS,
  BUILTIN_ICONS,
  gcolor8ToCss,
  decodeIcon1Bit,
  extractBoundValue,
  compileLayoutToPui,
  PuiClientCache,
  renderPuiScreen,
  register,
  unregister,
  saveState,
  restoreState,
} from '../../../pex/modules/pebble_ui/web/index.js';
import { Bus } from '../../js/bus.js';

const here = dirname(fileURLToPath(import.meta.url));
const MOD_PATH = resolve(here, '../../../pex/modules/pebble_ui/web/index.js');

/* ---- Mock Canvas 2D Context ---------------------------------------------- */

function makeMockCtx() {
  const ops = [];
  const state = {
    fillStyle: '#000000',
    strokeStyle: '#000000',
    lineWidth: 1,
    lineCap: 'butt',
    font: '10px sans-serif',
    textAlign: 'left',
    textBaseline: 'top',
    globalAlpha: 1,
    dash: [],
  };
  const stack = [];
  return {
    ops,
    get fillStyle() { return state.fillStyle; },
    set fillStyle(v) { state.fillStyle = v; },
    get strokeStyle() { return state.strokeStyle; },
    set strokeStyle(v) { state.strokeStyle = v; },
    get lineWidth() { return state.lineWidth; },
    set lineWidth(v) { state.lineWidth = v; },
    get lineCap() { return state.lineCap; },
    set lineCap(v) { state.lineCap = v; },
    get font() { return state.font; },
    set font(v) { state.font = v; },
    get textAlign() { return state.textAlign; },
    set textAlign(v) { state.textAlign = v; },
    get textBaseline() { return state.textBaseline; },
    set textBaseline(v) { state.textBaseline = v; },
    get globalAlpha() { return state.globalAlpha; },
    set globalAlpha(v) { state.globalAlpha = v; },
    save() { stack.push({ ...state }); ops.push({ op: 'save' }); },
    restore() { Object.assign(state, stack.pop() || {}); ops.push({ op: 'restore' }); },
    clearRect(x, y, w, h) { ops.push({ op: 'clearRect', x, y, w, h }); },
    fillRect(x, y, w, h) { ops.push({ op: 'fillRect', x, y, w, h, fillStyle: state.fillStyle, alpha: state.globalAlpha }); },
    strokeRect(x, y, w, h) { ops.push({ op: 'strokeRect', x, y, w, h, strokeStyle: state.strokeStyle }); },
    beginPath() { ops.push({ op: 'beginPath' }); },
    closePath() { ops.push({ op: 'closePath' }); },
    moveTo(x, y) { ops.push({ op: 'moveTo', x, y }); },
    lineTo(x, y) { ops.push({ op: 'lineTo', x, y }); },
    arc(x, y, r, s, e) { ops.push({ op: 'arc', x, y, r, s, e, strokeStyle: state.strokeStyle }); },
    arcTo(x1, y1, x2, y2, r) { ops.push({ op: 'arcTo', x1, y1, x2, y2, r }); },
    clip() { ops.push({ op: 'clip' }); },
    fill() { ops.push({ op: 'fill', fillStyle: state.fillStyle }); },
    stroke() { ops.push({ op: 'stroke', strokeStyle: state.strokeStyle, lineWidth: state.lineWidth, dash: [...state.dash] }); },
    setLineDash(d) { state.dash = Array.isArray(d) ? [...d] : []; ops.push({ op: 'setLineDash', dash: [...state.dash] }); },
    fillText(text, x, y) { ops.push({ op: 'fillText', text: String(text), x, y, fillStyle: state.fillStyle }); },
    measureText(s) { return { width: String(s ?? '').length * 6 }; },
  };
}

/* ---- Minimal Mock DOM for Window Lifecycle & MenuBar/Grid Wiring ---------- */

function installMockDom() {
  class MockClassList {
    constructor(el) { this._el = el; this._set = new Set(); }
    add(...a) { for (const x of a) if (x) this._set.add(x); this._el.className = [...this._set].join(' '); }
    remove(...a) { for (const x of a) this._set.delete(x); this._el.className = [...this._set].join(' '); }
    toggle(x, f) { (f === undefined ? !this._set.has(x) : f) ? this._set.add(x) : this._set.delete(x); this._el.className = [...this._set].join(' '); }
    contains(x) { return this._set.has(x); }
  }

  class MockEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.id = '';
      this.className = '';
      this.classList = new MockClassList(this);
      this.children = [];
      this.parentNode = null;
      this.hidden = false;
      this.style = {};
      this.dataset = {};
      this.attributes = {};
      this._listeners = new Map();
      this._text = '';
      this._html = '';
      this.width = 200;
      this.height = 228;
      this._ctx = tag.toLowerCase() === 'canvas' ? makeMockCtx() : null;
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('pui-win')) {
        const win = new MockEl('div'); win.classList.add('pui-win');
        const barHost = new MockEl('div'); barHost.classList.add('pui-bar-host');
        const body = new MockEl('div'); body.classList.add('pui-body');
        const simPane = new MockEl('div'); simPane.classList.add('pui-sim-pane');
        const wrap = new MockEl('div'); wrap.classList.add('pui-watch-wrap');
        const bezel = new MockEl('div'); bezel.classList.add('pui-bezel');
        const canvas = new MockEl('canvas'); canvas.classList.add('pui-canvas');
        const meta = new MockEl('div'); meta.classList.add('pui-sim-meta');
        bezel.appendChild(canvas);
        wrap.appendChild(bezel);
        simPane.appendChild(wrap);
        simPane.appendChild(meta);
        const gridPane = new MockEl('div'); gridPane.classList.add('pui-grid-pane');
        const table = new MockEl('table'); table.classList.add('pui-grid-tbl');
        table.appendChild(new MockEl('thead'));
        table.appendChild(new MockEl('tbody'));
        gridPane.appendChild(table);
        body.appendChild(simPane);
        body.appendChild(gridPane);
        win.appendChild(barHost);
        win.appendChild(body);
        this.appendChild(win);
      } else if (this._html.includes('pui-st-txt')) {
        const dot = new MockEl('span'); dot.classList.add('pui-dot');
        const txt = new MockEl('span'); txt.classList.add('pui-st-txt');
        this.appendChild(dot);
        this.appendChild(txt);
      } else if (this._html.includes('data-k="kv"')) {
        const kv = new MockEl('div'); kv.attributes['data-k'] = 'kv';
        const log = new MockEl('div'); log.attributes['data-k'] = 'log';
        this.appendChild(kv);
        this.appendChild(log);
      } else if (this._html.includes('data-k="b-scr"')) {
        const scr = new MockEl('select'); scr.attributes['data-k'] = 'b-scr';
        const list = new MockEl('div'); list.attributes['data-k'] = 'b-list';
        this.appendChild(scr);
        this.appendChild(list);
      }
    }
    get innerHTML() { return this._html; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    get offsetWidth() { return 200; }
    getContext() { return this._ctx; }
    getBoundingClientRect() { return { left: 0, top: 0, width: this.width, height: this.height }; }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k); }
    removeAttribute(k) { delete this.attributes[k]; }
    focus() { if (globalThis.document) globalThis.document.activeElement = this; }
    blur() { if (globalThis.document && globalThis.document.activeElement === this) globalThis.document.activeElement = null; }
    contains(el) {
      for (let cur = el; cur; cur = cur.parentNode) if (cur === this) return true;
      return false;
    }
    closest(sel) {
      const match = (n) => {
        if (sel === 'tr[data-row-key]') return n.tagName === 'TR' && n.dataset.rowKey !== undefined;
        if (sel === '[data-el-idx]') return n.dataset.elIdx !== undefined;
        return false;
      };
      for (let cur = this; cur; cur = cur.parentNode) if (match(cur)) return cur;
      return null;
    }
    appendChild(c) {
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      return c;
    }
    removeChild(c) {
      const i = this.children.indexOf(c);
      if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; }
      return c;
    }
    replaceChildren(...nodes) {
      this.children = [];
      for (const n of nodes) if (n) this.appendChild(n);
    }
    remove() { this.parentNode?.removeChild(this); }
    querySelector(sel) {
      const match = (n) => {
        if (sel.startsWith('.')) return n.classList.contains(sel.slice(1));
        if (sel.startsWith('[data-k="')) return n.attributes['data-k'] === sel.slice(9, -2);
        return n.tagName.toLowerCase() === sel.toLowerCase();
      };
      const walk = (n) => {
        for (const c of n.children) {
          if (match(c)) return c;
          const f = walk(c);
          if (f) return f;
        }
        return null;
      };
      return walk(this);
    }
    addEventListener(t, fn) {
      if (!this._listeners.has(t)) this._listeners.set(t, new Set());
      this._listeners.get(t).add(fn);
    }
    removeEventListener(t, fn) { this._listeners.get(t)?.delete(fn); }
  }

  const head = new MockEl('head');
  const body = new MockEl('body');
  const byId = new Map();
  globalThis.document = {
    head,
    body,
    createElement: (t) => new MockEl(t),
    getElementById: (id) => byId.get(id) || head.children.find((c) => c.id === id) || null,
  };
  return { MockEl };
}

function makeMockApp(rpcImpl) {
  const calls = [];
  const subs = [];
  const added = [];
  const removed = [];
  const uiCreated = { menuBarOpts: null, gridOpts: null, adaptivePanels: [], confirmCalls: [], dialogs: [], hints: new Map(), hintDisposed: 0, hintRefreshes: 0 };

  const ws = {
    async call(op, params) {
      calls.push({ op, params });
      return rpcImpl ? rpcImpl(op, params) : {};
    },
    on(topic, fn, opts = null) {
      const rec = { topic, fn, opts, active: true };
      subs.push(rec);
      return () => { rec.active = false; };
    },
  };
  const bus = new Bus(ws);

  const ui = {
    icon: (id) => `<svg><use href="#i-${id}"/></svg>`,
    createMenuBar(opts) {
      uiCreated.menuBarOpts = opts;
      return {
        el: document.createElement('div'),
        opts,
        sync() {},
        close() {},
        destroy() {},
      };
    },
    createGrid(table, opts) {
      uiCreated.gridOpts = opts;
      return {
        table,
        columns: opts.columns,
        visible: opts.columns,
        sort: (rows) => rows,
        columnsMenuItems: () => opts.columns.map((c) => ({ act: `col:${c.key}`, label: c.label, check: true, keepOpen: true })),
        columnMenuStates: () => {},
        handleColumnAction: () => false,
        appendSpacer: () => {},
      };
    },
    createAdaptivePanel(opts) {
      uiCreated.adaptivePanels.push(opts);
      let open = false;
      return {
        get isOpen() { return open; },
        widgetItem: (id) => ({ widget: id, render: () => {} }),
        open() { open = true; opts.onOpen?.(); },
        close() { open = false; opts.onClose?.(); },
        toggle() { open ? this.close() : this.open(); },
        destroy() { open = false; },
      };
    },
    createDialog(opts) {
      const d = { opts, isOpen: false, open() { this.isOpen = true; }, close() { this.isOpen = false; }, destroy() { this.isOpen = false; } };
      uiCreated.dialogs.push(d);
      return d;
    },
    async confirm(opts) {
      uiCreated.confirmCalls.push(opts);
      return true;
    },
    registerHints(id, fn) {
      uiCreated.hints.set(id, fn);
      return () => { uiCreated.hints.delete(id); uiCreated.hintDisposed++; };
    },
    refreshHints() {
      uiCreated.hintRefreshes++;
    },
  };

  const app = {
    ws,
    bus,
    ui,
    addWindow(id, meta, factory) {
      const el = document.createElement('section');
      const win = factory(el);
      added.push({ id, meta, el, win });
      return win;
    },
    removeWindow(id) {
      removed.push(id);
      const entry = added.find((a) => a.id === id);
      entry?.win?.dispose?.();
    },
    unregisterDialog() {},
  };

  function emit(topic, data) {
    for (const s of subs) {
      if (!s.active) continue;
      if (s.topic === topic) s.fn(data);
    }
  }

  return { app, calls, subs, added, removed, uiCreated, emit };
}

/* ---- 1. Zero-import & PEX UI Lifecycle Contract --------------------------- */

test('pebble_ui PEX module has zero external imports and exports required API', async () => {
  const src = await readFile(MOD_PATH, 'utf8');
  assert.equal(/^\s*import\s+.+\s+from\s+['"]/m.test(src), false, 'must have zero static imports');
  assert.equal(/\bimport\s*\(/.test(src), false, 'must have zero dynamic imports');

  assert.equal(WIN_ID, 'pebble_ui');
  assert.equal(MIN_SHELL_API, 1);
  assert.equal(LAYOUT_PATH, 'cfg/pui_layout.json');
  assert.match(UI_VERSION, /^\d+\.\d+\.\d+$/);
  assert.equal(typeof register, 'function');
  assert.equal(typeof unregister, 'function');
  assert.equal(typeof saveState, 'function');
  assert.equal(typeof restoreState, 'function');
  assert.equal(typeof gcolor8ToCss, 'function');
  assert.equal(typeof PuiClientCache, 'function');
  assert.equal(typeof renderPuiScreen, 'function');
  assert.equal(typeof compileLayoutToPui, 'function');
  assert.equal(typeof extractBoundValue, 'function');
  assert.equal(typeof BUILTIN_ICONS, 'object');
  assert.equal(Object.keys(BUILTIN_ICONS).length, 31);
  for (let i = 1; i <= 31; i++) {
    assert.equal(typeof BUILTIN_ICONS[i]?.draw, 'function', `built-in icon #${i} missing draw()`);
  }
  assert.ok(DATA_SOURCE_PRESETS.some((p) => p.topic === 'usb_meter.readout'));
  assert.ok(DATA_SOURCE_PRESETS.some((p) => p.topic === 'profile.anker.telemetry'));
  assert.ok(DATA_SOURCE_PRESETS.some((p) => p.topic === 'profile.pinecil.telemetry'));
  assert.ok(DATA_SOURCE_PRESETS.some((p) => p.topic === 'tel.sample'));
});

/* ---- 2. GColor8 64-Color & Monochrome Mapping ----------------------------- */

test('gcolor8ToCss maps 0b11RRGGBB accurately for 64-color and 1-bit monochrome faceplates', () => {
  assert.equal(gcolor8ToCss(0xc0, true), '#000000');
  assert.equal(gcolor8ToCss(0xff, true), '#ffffff');
  assert.equal(gcolor8ToCss(0xf0, true), '#ff0000');
  assert.equal(gcolor8ToCss(0xcc, true), '#00ff00');
  assert.equal(gcolor8ToCss(0xc3, true), '#0000ff');
  assert.equal(gcolor8ToCss(0xfc, true), '#ffff00');
  assert.equal(gcolor8ToCss(0xcf, true), '#00ffff');
  assert.equal(gcolor8ToCss(0xf3, true), '#ff00ff');
  assert.equal(gcolor8ToCss(0xd5, true), '#555555');
  assert.equal(gcolor8ToCss(0xea, true), '#aaaaaa');
  assert.equal(gcolor8ToCss(0xf4, true), '#ff5500');
  assert.equal(gcolor8ToCss(0xf8, true), '#ffaa00');

  // Monochrome mapping: luminance >= 128 -> #ffffff, else #000000
  assert.equal(gcolor8ToCss(0xc0, false), '#000000');
  assert.equal(gcolor8ToCss(0xff, false), '#ffffff');
  assert.equal(gcolor8ToCss(0xf0, false), '#000000');
  assert.equal(gcolor8ToCss(0xcc, false), '#ffffff');
  assert.equal(gcolor8ToCss(0xc3, false), '#000000');
  assert.equal(gcolor8ToCss(0xd5, false), '#000000');
  assert.equal(gcolor8ToCss(0xea, false), '#ffffff');
  assert.equal(gcolor8ToCss(0xf4, false), '#000000');
  assert.equal(gcolor8ToCss(0xf8, false), '#ffffff');
});

/* ---- 3. Pipe Protocol v2 Non-Passive Subscriptions & PEX UI Standards ----- */

test('register(app) subscribes non-passively to all 6 Pipe Protocol v2 topics and uses standardized app.ui controls', async () => {
  installMockDom();
  const env = makeMockApp((op) => {
    if (op === 'pui.status') return { ble_registered: true, ble_peer: 'Pebble 4A1B', ble_mtu: 247, ble_rx_msgs: 5, ble_tx_msgs: 9 };
    if (op === 'pui.widgets') return { widgets: [{ mod: 'sys', wid: 'heap', title: 'Heap', size: 'compact', icon: 17, target: '/sys' }] };
    if (op === 'pui.home') return { deck: [['sys', 'heap']], items: [{ mod: 'sys', wid: 'heap', hit: false, hash: 0x1111, target: '/sys', s: { title: 'Heap' }, v: {} }] };
    if (op === 'pui.open') return { hit: false, path: '/', hash: 0x2222, s: { kind: 'menu', title: 'Root', rows: [{ id: 'sys', title: 'System', icon: 16, path: '/sys' }] }, v: {} };
    if (op === 'sys.services') return { pex: [{ name: 'ws2812', events: ['profile.ws2812.state'] }] };
    return {};
  });

  register(env.app);
  assert.equal(env.added.length, 1);
  assert.equal(env.added[0].id, 'pebble_ui');
  assert.equal(env.added[0].meta.title, 'Pebble UI');

  // Verify Pipe Protocol v2 non-passive subscriptions for all 6 pui.* events
  for (const topic of PUI_TOPICS) {
    const sub = env.subs.find((s) => s.topic === topic);
    assert.ok(sub, `must subscribe to ${topic}`);
    assert.equal(sub.active, true, `${topic} must be active`);
    assert.notEqual(sub.opts?.passive, true, `${topic} must be non-passive for Pipe Protocol v2`);
  }

  // Verify standardized MenuBar (File, Watch, Deck, Builder, Graph, View + right status slot)
  assert.ok(env.uiCreated.menuBarOpts, 'must use app.ui.createMenuBar');
  assert.deepEqual(env.uiCreated.menuBarOpts.menus.map((m) => m.id), ['file', 'watch', 'deck', 'builder', 'graph', 'view']);
  assert.deepEqual(env.uiCreated.menuBarOpts.defaultLayout.right, ['status']);

  // Verify standardized Grid with 6 columns
  assert.ok(env.uiCreated.gridOpts, 'must use app.ui.createGrid');
  assert.deepEqual(env.uiCreated.gridOpts.columns.map((c) => c.key), ['type', 'mod', 'path', 'title', 'meta', 'status']);

  // Verify standardized AdaptivePanels (Cache & BLE Inspector + UI Builder)
  assert.ok(env.uiCreated.adaptivePanels.some((p) => p.title === 'Cache & BLE Inspector'));
  assert.ok(env.uiCreated.adaptivePanels.some((p) => p.title === 'UI Builder & Element Editor'));

  // Dynamic sys.services topics merged into available data sources
  const sources = await env.added[0].win.refreshDataSources();
  assert.ok(sources.some((s) => s.topic === 'profile.ws2812.state'));
  assert.ok(sources.some((s) => s.topic === 'usb_meter.readout'));

  // Trigger watch:clear-cache -> confirms via app.ui.confirm
  await env.uiCreated.menuBarOpts.onAction('watch:clear-cache');
  assert.equal(env.uiCreated.confirmCalls.length, 1);

  // Live events arrive cleanly
  env.emit('pui.status', { ble_peer: 'Pebble Time 2', ble_mtu: 512 });
  assert.equal(env.added[0].win.bleStatus.ble_peer, 'Pebble Time 2');

  env.emit('pui.toast', { text: 'Saved!', ms: 1000 });
  assert.equal(env.added[0].win.toast?.text, 'Saved!');

  // Save/restore state + clean unregister & unsubscribe
  const st = saveState(env.app);
  assert.equal(st.faceplate, 'emery');
  restoreState(env.app, { faceplate: 'gabbro' });
  assert.equal(env.added[0].win.faceplateId, 'gabbro');

  unregister(env.app);
  assert.deepEqual(env.removed, ['pebble_ui']);
  for (const topic of PUI_TOPICS) {
    const sub = env.subs.find((s) => s.topic === topic);
    assert.equal(sub.active, false, `${topic} must be unsubscribed on unregister/dispose`);
  }
});

/* ---- 4. Client-Side Icon Cache & Schema Cache ----------------------------- */

test('PuiClientCache: 24x24 1-bit icon cache fetches on miss and zero re-fetches on hit', async () => {
  const raw72 = new Uint8Array(72);
  raw72[0] = 0b10101010;
  raw72[71] = 0b01010101;
  const b64 = Buffer.from(raw72).toString('base64');

  const iconCalls = [];
  const ws = {
    async call(op, params) {
      if (op === 'pui.icons') {
        iconCalls.push(params.hashes);
        return {
          icons: params.hashes.map((h) => ({ h, w: 24, h_px: 24, fmt: '1bit', d: b64 })),
        };
      }
      return {};
    },
  };

  const cache = new PuiClientCache();
  const first = await cache.ensureIcons(ws, [3, 0xdeadbeef, 0xdeadbeef, 0x12345678]);
  assert.equal(iconCalls.length, 1);
  assert.deepEqual(iconCalls[0], [0xdeadbeef, 0x12345678]);
  assert.equal(first.length, 2);
  assert.equal(cache.iconMisses, 2);
  assert.equal(cache.iconHits, 0);
  assert.equal(cache.iconFetches, 1);

  const decoded = cache.getIcon(0xdeadbeef);
  assert.equal(decoded.w, 24);
  assert.equal(decoded.h_px, 24);
  assert.equal(decoded.bytes.length, 72);
  assert.equal(decoded.bytes[0], 0b10101010);
  assert.equal(decoded.bytes[71], 0b01010101);

  const second = await cache.ensureIcons(ws, [0xdeadbeef, 0x12345678]);
  assert.equal(second.length, 2);
  assert.equal(iconCalls.length, 1, 'must NOT re-fetch cached icons');
  assert.equal(cache.iconHits, 2);
  assert.equal(cache.iconFetches, 1);

  await cache.ensureIcons(ws, [0xdeadbeef, 0xabcdef01]);
  assert.equal(iconCalls.length, 2);
  assert.deepEqual(iconCalls[1], [0xabcdef01]);
  assert.equal(cache.iconHits, 3);
  assert.equal(cache.iconMisses, 3);
});

test('PuiClientCache: Schema cache sends have: hash on pui.open and handles hit: false vs hit: true', async () => {
  const b64 = Buffer.alloc(72, 0xff).toString('base64');
  const openCalls = [];
  const iconCalls = [];
  const HASH = 0x99887766;
  const CUSTOM_ICON = 0x0000cafe;

  const ws = {
    async call(op, params) {
      if (op === 'pui.open') {
        openCalls.push(params);
        if (params.have === HASH) {
          return { hit: true, path: '/anker', hash: HASH, v: { t: { out: '95W' } } };
        }
        return {
          hit: false,
          path: '/anker',
          hash: HASH,
          s: {
            kind: 'menu',
            title: 'Anker C1000',
            rows: [{ id: 'ac', title: 'AC Outlet', icon: CUSTOM_ICON }],
          },
          v: { t: { out: '40W' } },
        };
      }
      if (op === 'pui.icons') {
        iconCalls.push(params.hashes);
        return { icons: [{ h: CUSTOM_ICON, w: 24, h_px: 24, fmt: '1bit', d: b64 }] };
      }
      return {};
    },
  };

  const cache = new PuiClientCache();
  const r1 = await cache.openScreen(ws, '/anker', FACEPLATES.emery);
  assert.equal(openCalls[0].have, 0);
  assert.equal(openCalls[0].w, 200);
  assert.equal(openCalls[0].h, 228);
  assert.equal(r1.hit, false);
  assert.equal(r1.hash, HASH);
  assert.equal(r1.schema.title, 'Anker C1000');
  assert.equal(r1.vals.t.out, '40W');
  assert.equal(iconCalls.length, 1);
  assert.deepEqual(iconCalls[0], [CUSTOM_ICON]);

  const r2 = await cache.openScreen(ws, '/anker', FACEPLATES.emery);
  assert.equal(openCalls[1].have, HASH);
  assert.equal(r2.hit, true);
  assert.equal(r2.schema.title, 'Anker C1000');
  assert.equal(r2.vals.t.out, '95W');
  assert.equal(cache.schemaHits, 1);
  assert.equal(cache.schemaMisses, 1);
  assert.equal(iconCalls.length, 1);
});

/* ---- 5. Live pui.patch (t, b, r, g, y, a) --------------------------------- */

test('live pui.patch applies t, b, r, g (append & replace), y (add/move/remove with dash & color), and a (conditional alert)', () => {
  const cache = new PuiClientCache();
  cache.screens.set('/meter', {
    path: '/meter',
    hash: 0x42,
    schema: {
      kind: 'screen',
      items: [
        { type: 'header', id: 'hdr', t: 'USB Meter' },
        { type: 'card', id: 'c_w', lbl: 'Power', v: '0W' },
        { type: 'bar', id: 'soc', lbl: 'Load', pct: 20, warn_hi: 85 },
        {
          type: 'graph',
          id: 'g0',
          series: [{ st: 1, c: 0xcf, pts: [10, 20, 30] }, { st: 7, c: 0xc3, pts: [5, 10, 15] }],
          y_lines: [{ id: 'base', y: 50, st: 3, d: [2, 2], c: 0xd5, lbl: '5W' }],
        },
        { type: 'alert', id: 'ovp', vis: 0, t: 'OVP' },
      ],
    },
    vals: {},
  });
  cache.screens.set('/', {
    path: '/',
    hash: 0x43,
    schema: { kind: 'menu', rows: [{ id: 'meter', title: 'Meter', sub: 'Idle', badge: 'OFF' }] },
    vals: {},
  });

  const res1 = cache.applyPatch({
    p: '/meter',
    t: { hdr: 'KM003C Live', c_w: '65.2W' },
    b: { soc: { pct: 91, lbl: 'Load 91%' } },
    g: { g0: { s: 0, append: [40, 50] } },
    y: { g0: [{ id: 'lim', y: 180, st: 3, d: [5, 3], c: 0xf0, lbl: '100W', ax: 1 }] },
    a: { ovp: { vis: 1, t: 'OVP 21.4V' } },
  });
  assert.equal(res1.matched, true);
  const v = cache.screens.get('/meter').vals;
  assert.equal(v.t.hdr, 'KM003C Live');
  assert.equal(v.t.c_w, '65.2W');
  assert.equal(v.b.soc.pct, 91);
  assert.deepEqual(v.g.g0.series[0].pts, [10, 20, 30, 40, 50]);
  assert.equal(v.g.g0.y_lines.length, 2);
  const lim = v.g.g0.y_lines.find((l) => l.id === 'lim');
  assert.equal(lim.y, 180);
  assert.deepEqual(lim.d, [5, 3]);
  assert.equal(lim.c, 0xf0);
  assert.equal(lim.lbl, '100W');
  assert.equal(v.a.ovp.vis, 1);
  assert.equal(v.a.ovp.t, 'OVP 21.4V');

  cache.applyPatch({
    p: '/meter',
    g: { g0: { replace: [[100, 120, 140], [20, 40, 60]] } },
    y: { g0: [{ id: 'lim', y: 210, d: [2, 4], c: 0xfc, lbl: '120W' }] },
    a: { ovp: { vis: 0 } },
  });
  assert.deepEqual(v.g.g0.series[0].pts, [100, 120, 140]);
  assert.deepEqual(v.g.g0.series[1].pts, [20, 40, 60]);
  const movedLim = v.g.g0.y_lines.find((l) => l.id === 'lim');
  assert.equal(movedLim.y, 210);
  assert.deepEqual(movedLim.d, [2, 4]);
  assert.equal(movedLim.c, 0xfc);
  assert.equal(v.a.ovp.vis, 0);

  cache.applyPatch({
    p: '/meter',
    y: { g0: [{ id: 'lim', rm: 1 }] },
  });
  assert.equal(v.g.g0.y_lines.some((l) => l.id === 'lim'), false);
  assert.equal(v.g.g0.y_lines.length, 1);

  cache.applyPatch({
    p: '/',
    r: { meter: { sub: '20.0V · 3.2A', badge: '65W', badge_col: 0xcc } },
  });
  const rv = cache.screens.get('/').vals.r.meter;
  assert.equal(rv.sub, '20.0V · 3.2A');
  assert.equal(rv.badge, '65W');
  assert.equal(rv.badge_col, 0xcc);
});

/* ---- 6. Relocatable Main-Page Widget Deck Reordering (`pui.home_set`) ----- */

test('relocatable home widget deck reorders, adds, and removes widgets via pui.home_set', async () => {
  installMockDom();
  const savedDecks = [];
  const env = makeMockApp((op, params) => {
    if (op === 'pui.home') {
      return {
        deck: [['sys', 'status'], ['anker', 'soc'], ['meter', 'graph']],
        items: [
          { mod: 'sys', wid: 'status', hit: false, hash: 1, target: '/sys', s: { title: 'System', size: 'compact' }, v: {} },
          { mod: 'anker', wid: 'soc', hit: false, hash: 2, target: '/anker', s: { title: 'Anker', size: 'bar' }, v: {} },
          { mod: 'meter', wid: 'graph', hit: false, hash: 3, target: '/meter', s: { title: 'Meter', size: 'graph' }, v: {} },
        ],
      };
    }
    if (op === 'pui.home_set') {
      savedDecks.push(params.deck);
      return { ok: true };
    }
    return {};
  });

  register(env.app);
  const win = env.added[0].win;
  await win.openHome();
  assert.deepEqual(win.cache.deck, [['sys', 'status'], ['anker', 'soc'], ['meter', 'graph']]);

  await win.moveDeckItem(2, -1);
  assert.deepEqual(win.cache.deck, [['sys', 'status'], ['meter', 'graph'], ['anker', 'soc']]);
  assert.deepEqual(savedDecks.at(-1), [['sys', 'status'], ['meter', 'graph'], ['anker', 'soc']]);

  await win.moveDeckItem(0, 1);
  assert.deepEqual(win.cache.deck, [['meter', 'graph'], ['sys', 'status'], ['anker', 'soc']]);
  assert.deepEqual(savedDecks.at(-1), [['meter', 'graph'], ['sys', 'status'], ['anker', 'soc']]);

  await win.addDeckItem('pinecil', 'temp');
  assert.deepEqual(win.cache.deck.at(-1), ['pinecil', 'temp']);
  await win.removeDeckItem(1);
  assert.deepEqual(win.cache.deck, [['meter', 'graph'], ['anker', 'soc'], ['pinecil', 'temp']]);
  assert.deepEqual(savedDecks.at(-1), [['meter', 'graph'], ['anker', 'soc'], ['pinecil', 'temp']]);

  unregister(env.app);
});

/* ---- 7. JSON UI Builder: extractBoundValue, compileLayoutToPui, Save/Push - */

test('extractBoundValue resolves dot/bracket paths with scale, offset, unit, pct, and 0..254 graphY', () => {
  // USB meter readout array index
  const vbus = extractBoundValue(
    { values: [20.125, 3.245], energy_nwh: 12500000000 },
    { field: 'values[0]', unit: 'V', scale: 1, offset: 0, min: 0, max: 28, digits: 2 },
  );
  assert.equal(vbus.found, true);
  assert.equal(vbus.raw, 20.125);
  assert.equal(vbus.text, '20.13 V');
  assert.ok(Math.abs(vbus.pct - (20.125 / 28) * 100) < 0.01);
  assert.equal(vbus.graphY, Math.round((20.125 / 28) * 254));

  // Energy nWh -> Wh scale
  const energy = extractBoundValue(
    { energy_nwh: 12500000000 },
    { field: 'energy_nwh', scale: 1e-9, unit: 'Wh', digits: 2 },
  );
  assert.equal(energy.found, true);
  assert.equal(energy.text, '12.50 Wh');

  // Nested path + offset (e.g. RSSI -100..-20 -> 50% at -60 dBm)
  const rssi = extractBoundValue(
    { net: { links: [{ rssi: -60 }] } },
    { field: 'net.links[0].rssi', unit: 'dBm', min: -100, max: -20, digits: 0 },
  );
  assert.equal(rssi.found, true);
  assert.equal(rssi.pct, 50);
  assert.equal(rssi.graphY, 127);
  assert.equal(rssi.text, '-60 dBm');

  // Missing path returns found: false cleanly
  const miss = extractBoundValue({ values: [5] }, { field: 'values[4].x' });
  assert.equal(miss.found, false);
  assert.equal(miss.text, '');
});

test('compileLayoutToPui compiles JSON screens, menus, widgets, graphs, and data bindings cleanly', () => {
  const layout = {
    version: 1,
    deck: [['lab', 'pd']],
    screens: [
      {
        path: '/lab',
        kind: 'screen',
        title: 'Bench Power',
        elements: [
          { id: 'hdr', type: 'header', title: 'Bench PD', bg: 0xc3, c: 0xff },
          { id: 'vbus', type: 'card', label: 'VBUS', cols: 2, bind: { topic: 'usb_meter.readout', field: 'values[0]', unit: 'V', digits: 2 } },
          { id: 'soc', type: 'bar', label: 'Anker', radial: true, warn_lo: 20, bind: { topic: 'profile.anker.telemetry', field: 'battery_pct', min: 0, max: 100, unit: '%' } },
          {
            id: 'g0',
            type: 'graph',
            title: 'Watts',
            box: { h_pct: 50 },
            series: [
              { st: 2, fill: 1, c: 0xcf, d: [5, 2], pts: [10, 20], bind: { topic: 'profile.anker.telemetry', field: 'total_output_w', min: 0, max: 200 } },
            ],
            y_lines: [{ id: 'cap', y: 190, st: 3, d: [4, 3], c: 0xf0, lbl: '150W', ax: 1 }],
          },
        ],
      },
      {
        path: '/menu',
        kind: 'menu',
        title: 'Tools',
        rows: [
          { id: 'iron', title: 'Pinecil', icon: 8, target: '/pinecil', bind: { topic: 'profile.pinecil.telemetry', field: 'temp_c', unit: '°C' } },
        ],
      },
    ],
    widgets: [
      {
        mod: 'lab',
        wid: 'pd',
        title: 'PD Meter',
        size: 'bar',
        icon: 5,
        target: '/lab',
        elements: [{ id: 'soc', type: 'bar', label: 'SOC', bind: { topic: 'profile.anker.telemetry', field: 'battery_pct', min: 0, max: 100, unit: '%' } }],
      },
    ],
  };

  const c1 = compileLayoutToPui(layout);
  const c2 = compileLayoutToPui(layout);
  assert.equal(c1.screens.length, 2);
  assert.equal(c1.widgets.length, 1);
  assert.deepEqual(c1.deck, [['lab', 'pd']]);
  assert.equal(c1.screens[0].hash, c2.screens[0].hash, 'FNV-1a schema hash must be deterministic');
  assert.ok(c1.screens[0].hash > 0);
  assert.deepEqual(c1.screens[0].schema.items[3].series[0].d, [5, 2]);
  assert.deepEqual(c1.screens[0].schema.items[3].y_lines[0].d, [4, 3]);
  assert.equal(c1.screens[1].schema.kind, 'menu');
  assert.equal(c1.screens[1].schema.rows[0].icon, 8);
  assert.deepEqual(c1.topics, ['profile.anker.telemetry', 'profile.pinecil.telemetry', 'usb_meter.readout']);
  assert.equal(c1.screens[0].bindings.length, 3);
});

test('saveLayoutToBoard / loadLayoutFromBoard (cfg/pui_layout.json) and pushLayoutLive hot-replace & stream bindings', async () => {
  installMockDom();
  const fsFiles = new Map();
  const pushedOps = [];

  const env = makeMockApp((op, params) => {
    if (op === 'fs.write') {
      const prev = params.truncate ? Buffer.alloc(0) : (fsFiles.get(params.path) || Buffer.alloc(0));
      const chunk = Buffer.from(params.data, 'base64');
      const next = Buffer.alloc(Math.max(prev.length, params.offset + chunk.length));
      prev.copy(next);
      chunk.copy(next, params.offset);
      fsFiles.set(params.path, next);
      return { ok: true };
    }
    if (op === 'fs.read') {
      const buf = fsFiles.get(params.path) || Buffer.alloc(0);
      const slice = buf.subarray(params.offset, params.offset + (params.len || 512));
      return { data: slice.toString('base64'), eof: params.offset + slice.length >= buf.length, size: buf.length };
    }
    if (op === 'pui.screen' || op === 'pui.widget' || op === 'pui.home_set' || op === 'pui.replace') {
      pushedOps.push({ op, params });
      return { ok: true };
    }
    return {};
  });

  register(env.app);
  const win = env.added[0].win;

  // Save layout to board LittleFS (cfg/pui_layout.json) and reload it back
  const saveRes = await win.saveLayoutToBoard();
  assert.equal(saveRes.ok, true);
  assert.equal(saveRes.path, 'cfg/pui_layout.json');
  assert.ok(fsFiles.has('cfg/pui_layout.json'));

  win.layout = { version: 1, screens: [], widgets: [], deck: [] };
  const loadRes = await win.loadLayoutFromBoard();
  assert.equal(loadRes.ok, true);
  assert.equal(loadRes.layout.screens[0].path, '/demo');

  // Push live to watch via pui.screen / pui.widget / pui.home_set / pui.replace
  await win.pushLayoutLive();
  assert.ok(pushedOps.some((x) => x.op === 'pui.screen' && x.params.path === '/demo'));
  assert.ok(pushedOps.some((x) => x.op === 'pui.widget' && x.params.wid === 'power_bar'));
  assert.ok(pushedOps.some((x) => x.op === 'pui.home_set'));
  assert.ok(pushedOps.some((x) => x.op === 'pui.replace' && x.params.path === '/demo'));

  // Emit live telemetry on bound topics -> updates simulator screen values & graph live!
  env.emit('usb_meter.readout', { values: [19.85, 2.4] });
  env.emit('profile.anker.telemetry', { battery_pct: 64, total_output_w: 150 });
  const demoVals = win.cache.screens.get('/demo').vals;
  assert.equal(demoVals.t.c_in, '19.85 V');
  assert.equal(demoVals.t.c_out, '150.0 W');
  assert.equal(demoVals.b.soc.pct, 64);
  assert.equal(demoVals.g.g_main.series[1].pts.at(-1), 127);

  unregister(env.app);
});

/* ---- 8. Rendering Smoke Tests Across Emery, Gabbro, and Flint ------------- */

test('renderPuiScreen smoke tests across emery (200x228), gabbro (260x260 round), and flint (144x168 B&W)', () => {
  const iconBytes = new Uint8Array(72);
  iconBytes.fill(0xaa);
  const iconCache = new Map([[0x0000cafe, { h: 0x0000cafe, w: 24, h_px: 24, fmt: '1bit', bytes: iconBytes }]]);

  const telemetryScreen = {
    path: '/telemetry',
    schema: {
      kind: 'screen',
      bg: 0xc0,
      items: [
        { type: 'header', id: 'hdr', t: 'Solar & Rain', bg: 0xc3, c: 0xff },
        { type: 'bar', id: 'soc', lbl: 'SOC', pct: 76, warn_lo: 20, c: 0xcc, radial: 1 },
        { type: 'card', id: 'c1', lbl: 'Out', v: '52W', c: 0xcf, cols: 2 },
        { type: 'card', id: 'c2', lbl: 'In', v: '18W', c: 0xf8, cols: 2 },
        { type: 'alert', id: 'al_vis', vis: 1, t: 'STORM WARN', bg: 0xf0, c: 0xff },
        { type: 'alert', id: 'al_hid', vis: 0, t: 'HIDDEN ALERT', bg: 0xf0, c: 0xff },
        {
          type: 'graph',
          id: 'g_wx',
          title: 'Forecast',
          box: { h_pct: 45 },
          min: 0,
          max: 254,
          bands: [[15, 40, 2, 0xc3], [60, 85, 3, 0xd5]],
          series: [
            { st: 7, fill: 5, c: 0xc3, pts: [20, 45, 70, 95, 60, 40] },
            { st: 2, fill: 1, c: 0xcf, pts: [110, 125, 140, 155, 145, 160] },
            { st: 3, d: [5, 2], c: 0xf8, pts: [70, 75, 80, 85, 82, 90] },
            { st: 6, c: 0xcc, pts: [50, 60, 55, 65, 70, 68] },
          ],
          y_lines: [
            { id: 'max', y: 200, st: 3, d: [6, 3], c: 0xf0, lbl: '100W', ax: 1 },
          ],
        },
        { type: 'kv', id: 'kv1', k: 'Uptime', v: '14h' },
        { type: 'divider' },
        { type: 'footer', id: 'ft', t: 'SELECT to act' },
      ],
    },
    vals: {},
  };

  for (const fpId of ['emery', 'gabbro', 'flint']) {
    const fp = FACEPLATES[fpId];
    const ctx = makeMockCtx();
    const res = renderPuiScreen(ctx, {
      mode: 'screen',
      screen: telemetryScreen,
      toast: { text: 'Synced' },
      iconCache,
    }, fp);

    assert.equal(res.width, fp.w);
    assert.equal(res.height, fp.h);
    assert.equal(res.round, fp.round);
    assert.equal(res.color, fp.color);

    const clips = ctx.ops.filter((o) => o.op === 'clip');
    if (fp.round) {
      assert.ok(clips.length >= 1, `${fpId} must clip round screen`);
      assert.ok(ctx.ops.some((o) => o.op === 'arc' && o.r === fp.w / 2), `${fpId} must draw circular clip arc`);
    }

    assert.ok(ctx.ops.some((o) => o.op === 'setLineDash' && o.dash[0] === 6 && o.dash[1] === 3), `${fpId} must apply Y-line custom dash`);
    assert.ok(ctx.ops.some((o) => o.op === 'setLineDash' && o.dash[0] === 5 && o.dash[1] === 2), `${fpId} must apply series custom dash`);

    const texts = ctx.ops.filter((o) => o.op === 'fillText').map((o) => o.text);
    assert.ok(texts.some((t) => t.includes('STORM WARN')), `${fpId} must render visible alert`);
    assert.equal(texts.some((t) => t.includes('HIDDEN ALERT')), false, `${fpId} must hide alert with vis:0`);
    assert.ok(texts.some((t) => t.includes('100W')), `${fpId} must render Y-line label`);
    assert.ok(texts.some((t) => t.includes('Synced')), `${fpId} must render toast overlay`);

    if (!fp.color) {
      for (const o of ctx.ops) {
        if (o.fillStyle) assert.ok(o.fillStyle === '#000000' || o.fillStyle === '#ffffff', `flint fillStyle must be B&W, got ${o.fillStyle}`);
        if (o.strokeStyle) assert.ok(o.strokeStyle === '#000000' || o.strokeStyle === '#ffffff', `flint strokeStyle must be B&W, got ${o.strokeStyle}`);
      }
    }
  }

  // Menu screen with built-in + custom 1-bit icon + badge + hitboxes
  const menuCtx = makeMockCtx();
  const menuRes = renderPuiScreen(menuCtx, {
    mode: 'screen',
    selectedIdx: 1,
    screen: {
      path: '/',
      schema: {
        kind: 'menu',
        title: 'BTGW Root',
        rows: [
          { id: 'sys', title: 'System', sub: 'RP2350', icon: 16, badge: 'OK', badge_col: 0xcc, path: '/sys' },
          { id: 'ank', title: 'Anker C1000', sub: '82% · 50W', icon: 0x0000cafe, badge: '82%', badge_col: 0xcf, path: '/anker' },
        ],
      },
      vals: {},
    },
    iconCache,
  }, FACEPLATES.gabbro);
  assert.equal(menuRes.hitboxes.length, 2);
  assert.equal(menuRes.hitboxes[1].target, '/anker');
  assert.ok(menuCtx.ops.filter((o) => o.op === 'fillRect' && o.w === 1 && o.h === 1).length > 50, 'custom 24x24 1-bit bitmap icon pixels rendered');

  // Home deck + Adjuster modal smoke test
  const homeCtx = makeMockCtx();
  const homeRes = renderPuiScreen(homeCtx, {
    mode: 'home',
    selectedIdx: 0,
    homeItems: [
      { mod: 'anker', wid: 'soc', target: '/anker', schema: { title: 'Anker', size: 'bar', icon: 2, items: [{ type: 'bar', id: 'soc', lbl: 'Anker', pct: 64 }] }, vals: {} },
      { mod: 'sys', wid: 'info', target: '/sys', schema: { title: 'Gateway', size: 'compact', icon: 17 }, vals: { t: { val: 'Wi-Fi OK' } } },
    ],
    modal: { kind: 'adjust', id: 'limit', title: 'AC Charge Limit', val: 800, min: 100, max: 1300, unit: 'W' },
    iconCache,
  }, FACEPLATES.emery);
  assert.ok(homeRes.hitboxes.some((h) => h.kind === 'widget' && h.target === '/anker'));
  assert.ok(homeRes.hitboxes.some((h) => h.kind === 'modal_btn' && h.id === 'up'));
  assert.ok(homeCtx.ops.some((o) => o.op === 'fillText' && o.text === '800 W'));
});

/* ---- 9. Keyboard Navigation, Graph Controls & Dynamic Hints --------------- */

test('pebble_ui keyboard navigation: watch preview, graph +/-/[/]/f/y, focusable rows & dynamic registerHints cleanup', async () => {
  installMockDom();
  const navLists = new Map();
  let navUnregistered = 0;

  const env = makeMockApp((op) => {
    if (op === 'pui.home') {
      return {
        deck: [['sys', 'status'], ['custom', 'power_bar']],
        items: [
          { mod: 'sys', wid: 'status', hit: false, hash: 1, target: '/sys', s: { title: 'System', size: 'compact' }, v: {} },
          { mod: 'custom', wid: 'power_bar', hit: false, hash: 2, target: '/demo', s: { title: 'Power', size: 'bar' }, v: {} },
        ],
      };
    }
    if (op === 'pui.open') {
      return {
        hit: false,
        path: '/demo',
        hash: 0x3333,
        s: {
          kind: 'screen',
          title: 'Graph Demo',
          items: [
            {
              type: 'graph',
              id: 'g_main',
              title: 'Power',
              min: 0,
              max: 254,
              series: [
                { st: 1, c: 0xc3, pts: [10, 20, 30, 40, 50, 60, 70, 80] },
                { st: 2, c: 0xcf, pts: [80, 70, 60, 50, 40, 30, 20, 10] },
                { st: 3, c: 0xf8, pts: [25, 35, 45, 55, 65, 75, 85, 95] },
              ],
              y_lines: [{ id: 'lim', y: 180, st: 3, c: 0xf0, lbl: '100W' }],
            },
          ],
        },
        v: {},
      };
    }
    return {};
  });
  env.app.keys = {
    nav: {
      registerList(el, ctl) { navLists.set(el, ctl); },
      unregisterList(el) { if (navLists.delete(el)) navUnregistered++; },
    },
  };

  register(env.app);
  const win = env.added[0].win;

  // Dynamic registerHints registered under WIN_ID
  assert.equal(env.uiCreated.hints.has(WIN_ID), true);
  const hintsFn = env.uiCreated.hints.get(WIN_ID);
  assert.equal(typeof hintsFn, 'function');
  const homeHints = hintsFn();
  assert.ok(homeHints.some((h) => h.keys.includes('H/J/K/L')));

  // Style includes body[data-kbd] green :focus-visible outline rules
  const styleEl = document.getElementById('btgw-pebble-ui-style');
  assert.ok(styleEl?.textContent.includes('body[data-kbd]'));
  assert.ok(styleEl?.textContent.includes(':focus-visible'));

  // Canvas is registered with nav.registerList
  assert.equal(navLists.has(win._canvas), true);

  // Load home deck & verify focusable grid rows + focus preservation across re-render
  await win.openHome();
  const rows = win._tbody.children;
  assert.ok(rows.length >= 2);
  assert.equal(rows[0].tabIndex, 0);
  assert.equal(rows[0].getAttribute('aria-selected'), 'false');
  rows[1].focus();
  const prevRowKey = rows[1].dataset.rowKey;
  win._renderGrid();
  assert.equal(document.activeElement?.dataset?.rowKey, prevRowKey, 'grid re-render must preserve focused row');

  // Watch preview keyboard nav: ArrowDown/ArrowUp move selection, Enter opens target, Backspace returns
  assert.equal(win.selectedIdx, 0);
  assert.equal(win._handleWatchKey({ key: 'ArrowDown', code: 'ArrowDown' }), true);
  assert.equal(win.selectedIdx, 1);
  assert.equal(win._handleWatchKey({ key: 'ArrowUp', code: 'ArrowUp' }), true);
  assert.equal(win.selectedIdx, 0);
  win._handleWatchKey({ key: 'ArrowDown', code: 'ArrowDown' });
  await win.handleHardwareButton('select');
  assert.equal(win.mode, 'screen');
  assert.equal(win.currentPath, '/demo');

  // On graph screen: hints reflect graph keys when watch preview is focused
  document.activeElement = win._canvas;
  const graphHints = hintsFn();
  assert.ok(graphHints.some((h) => h.keys.includes('+ / -')));
  assert.ok(graphHints.some((h) => h.keys.includes('[ / ]')));
  assert.ok(graphHints.some((h) => h.keys === 'f'));
  assert.ok(graphHints.some((h) => h.keys === 'y'));
  assert.ok(graphHints.some((h) => h.keys === 'Esc'));

  // Graph keyboard navigation: +, -, [, ], f, y
  assert.equal(win.graphView.zoom, 1);
  assert.equal(win._handleWatchKey({ key: '+', code: 'Equal' }), true);
  assert.equal(win.graphView.zoom, 2);
  assert.equal(win._handleWatchKey({ key: '[', code: 'BracketLeft' }), true);
  assert.equal(win.graphView.live, false);
  assert.ok(win.graphView.pan > 0);
  assert.equal(win._handleWatchKey({ key: ']', code: 'BracketRight' }), true);
  assert.equal(win.graphView.pan, 0);
  assert.equal(win.graphView.live, true);
  assert.equal(win._handleWatchKey({ key: 'f', code: 'KeyF' }), true);
  assert.equal(win.graphView.live, false);
  assert.equal(win._handleWatchKey({ key: 'f', code: 'KeyF' }), true);
  assert.equal(win.graphView.live, true);
  assert.equal(win._handleWatchKey({ key: '-', code: 'Minus' }), true);
  assert.equal(win.graphView.zoom, 1);

  // Y-axis channel toggling cycles All (-1) -> 0 -> 1 -> 2 -> All (-1)
  assert.equal(win.graphView.soloSeries, -1);
  assert.equal(win._handleWatchKey({ key: 'y', code: 'KeyY' }), true);
  assert.equal(win.graphView.soloSeries, 0);
  assert.equal(win._handleWatchKey({ key: 'y', code: 'KeyY' }), true);
  assert.equal(win.graphView.soloSeries, 1);
  assert.equal(win._handleWatchKey({ key: 'y', code: 'KeyY' }), true);
  assert.equal(win.graphView.soloSeries, 2);
  assert.equal(win._handleWatchKey({ key: 'y', code: 'KeyY' }), true);
  assert.equal(win.graphView.soloSeries, -1);

  // Verify renderPuiScreen honors soloSeries (only 1 series drawn instead of 3)
  const scr = win.cache.screens.get('/demo');
  const allCtx = makeMockCtx();
  renderPuiScreen(allCtx, { mode: 'screen', screen: scr }, FACEPLATES.emery, { graphView: { zoom: 1, pan: 0, live: true, soloSeries: -1, showYLines: true } });
  const soloCtx = makeMockCtx();
  renderPuiScreen(soloCtx, { mode: 'screen', screen: scr }, FACEPLATES.emery, { graphView: { zoom: 1, pan: 0, live: true, soloSeries: 1, showYLines: true } });
  assert.ok(soloCtx.ops.filter((o) => o.op === 'lineTo').length < allCtx.ops.filter((o) => o.op === 'lineTo').length);

  // Esc leaves watch preview cleanly
  win._canvas.setAttribute('data-nav-active', '');
  assert.equal(win._handleWatchKey({ key: 'Escape', code: 'Escape' }), true);
  assert.equal(win._canvas.getAttribute('data-nav-active'), null);
  assert.equal(document.activeElement, null);

  // Builder rows carry tabindex="0" and role="option"
  win._renderBuilderPanel();
  const bListHtml = win._builderEl.querySelector('[data-k="b-list"]').innerHTML;
  assert.match(bListHtml, /tabindex="0"/);
  assert.match(bListHtml, /role="option"/);

  // Cleanup unregisters hints and nav list
  unregister(env.app);
  assert.equal(env.uiCreated.hints.has(WIN_ID), false);
  assert.equal(env.uiCreated.hintDisposed, 1);
  assert.equal(navUnregistered, 1);
});
