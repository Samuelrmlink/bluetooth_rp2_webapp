import test from 'node:test';
import assert from 'node:assert/strict';

import {
  METER_AXIS,
  METER_CAP,
  normalizeMeter,
  normalizeChannel,
  detectTransport,
  transportSubscribePolicy,
  encodeSampleBatch,
  decodeSampleBatch,
  decodePdEvent,
} from '../src/protocol.js';
import { STYLE_ID } from '../src/styles.js';

// --- Minimal DOM mock for lifecycle / register / unregister tests -----------
function installMockDom() {
  const elementsById = new Map();
  const docListeners = new Map();

  class FakeClassList {
    constructor() { this._set = new Set(); }
    add(...a) { for (const x of a) if (x) this._set.add(x); }
    remove(...a) { for (const x of a) this._set.delete(x); }
    toggle(x, f) { if (f === undefined) { if (this._set.has(x)) this._set.delete(x); else this._set.add(x); } else if (f) this._set.add(x); else this._set.delete(x); }
    contains(x) { return this._set.has(x); }
  }

  class FakeEl {
    constructor(tag = 'div') {
      this.tagName = tag.toUpperCase();
      this.children = [];
      this.parentNode = null;
      this.style = {};
      this.dataset = {};
      this.attributes = {};
      this.classList = new FakeClassList();
      this.hidden = false;
      this.disabled = false;
      this.checked = false;
      this.value = '';
      this.textContent = '';
      this._id = '';
      this._listeners = new Map();
      this.clientWidth = 600;
      this.clientHeight = 240;
      this.scrollTop = 0;
      this.scrollHeight = 0;
      this.options = [];
      this.offsetParent = {};
    }
    get id() { return this._id; }
    set id(v) {
      if (this._id) elementsById.delete(this._id);
      this._id = String(v || '');
      if (this._id) elementsById.set(this._id, this);
    }
    set innerHTML(html) {
      // Create minimal stub child elements for queried classes so window constructors succeed
      this._rawHtml = String(html || '');
      this.children = [];
    }
    get innerHTML() { return this._rawHtml || ''; }
    get firstChild() { return this.children[0] || null; }
    appendChild(c) {
      if (!c) return c;
      if (c.parentNode) c.parentNode.removeChild(c);
      c.parentNode = this;
      this.children.push(c);
      if (c.tagName === 'OPTION') this.options.push(c);
      return c;
    }
    append(...nodes) { for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    prepend(c) { this.children.unshift(c); c.parentNode = this; }
    insertBefore(c) { return this.appendChild(c); }
    removeChild(c) {
      const i = this.children.indexOf(c);
      if (i >= 0) this.children.splice(i, 1);
      c.parentNode = null;
    }
    remove() {
      if (this._id) elementsById.delete(this._id);
      if (this.parentNode) this.parentNode.removeChild(this);
    }
    replaceChildren(...nodes) {
      this.children = [];
      this.options = [];
      for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n);
    }
    setAttribute(k, v) { this.attributes[k] = String(v); if (k === 'id') this.id = v; }
    hasAttribute(k) { return k in this.attributes; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    querySelector(sel) {
      this._qsCache ||= new Map();
      if (!this._qsCache.has(sel)) {
        const stub = new FakeEl(sel.includes('select') ? 'select' : sel.includes('input') ? 'input' : 'div');
        this._qsCache.set(sel, stub);
      }
      return this._qsCache.get(sel);
    }
    querySelectorAll() { return []; }
    closest() { return null; }
    getBoundingClientRect() { return { left: 0, top: 0, width: 600, height: 240, right: 600, bottom: 240 }; }
    getContext() {
      return {
        save() {}, restore() {}, clearRect() {}, beginPath() {}, moveTo() {}, lineTo() {},
        stroke() {}, fill() {}, fillText() {}, translate() {}, rotate() {}, clip() {},
        setLineDash() {},
      };
    }
  }

  const head = new FakeEl('head');
  const body = new FakeEl('body');
  const documentElement = new FakeEl('html');
  documentElement.clientWidth = 1280;
  documentElement.clientHeight = 800;

  globalThis.HTMLElement = FakeEl;
  globalThis.Path2D = class FakePath2D { moveTo() {} lineTo() {} rect() {} closePath() {} arc() {} bezierCurveTo() {} arcTo() {} };
  globalThis.document = {
    head,
    body,
    documentElement,
    visibilityState: 'visible',
    activeElement: body,
    createElement: (tag) => new FakeEl(tag),
    createElementNS: (_ns, tag) => new FakeEl(tag),
    createDocumentFragment: () => new FakeEl('fragment'),
    createTextNode: (t) => ({ nodeType: 3, textContent: String(t) }),
    getElementById: (id) => elementsById.get(id) || null,
    addEventListener: (ev, fn) => {
      if (!docListeners.has(ev)) docListeners.set(ev, new Set());
      docListeners.get(ev).add(fn);
    },
    removeEventListener: (ev, fn) => docListeners.get(ev)?.delete(fn),
    _docListeners: docListeners,
  };
  globalThis.window = {
    devicePixelRatio: 1,
    scrollX: 0,
    scrollY: 0,
    innerWidth: 1280,
    innerHeight: 800,
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
    addEventListener() {},
    removeEventListener() {},
    dispatchEvent() {},
  };
  globalThis.CustomEvent = class CustomEvent { constructor(name) { this.type = name; } };
  globalThis.matchMedia = globalThis.window.matchMedia;
  globalThis.devicePixelRatio = 1;
}

function makeFakeApp({ transport = 'ws', peerName = '', withKeys = true } = {}) {
  const calls = [];
  const handlers = new Map();
  const windows = new Map();
  let busDisposed = 0;

  const emitWs = (topic, data) => {
    for (const fn of [...(handlers.get(topic) || [])]) fn(data);
  };

  const ws = {
    connected: true,
    transport,
    _node: peerName,
    call: async (op, params = {}) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') return { host: { vbus_ctrl: true, vbus_on: true }, sd: { state: 'mounted', auto_log: true, quota_mb: 100 }, drivers: [{ name: 'km003c', state: 'running' }], meters: [] };
      if (op === 'usb_meter.log_sessions') return { sessions: [], meter_recordings: [], scanning: false };
      if (op === 'usb_meter.log_query') {
        const b64 = encodeSampleBatch([
          { tUs: 500_000, seq: 1, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          { tUs: 600_000, seq: 2, values: [5_050_000, 1_100_000, 0, 0, 0, 0] },
        ], 6);
        return { n_ch: 6, stride: 36, b64, done: true };
      }
      return { ok: true };
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
  };

  const bus = {
    owner() {
      const offs = [];
      return {
        on(topic, fn) { offs.push(ws.on(topic, fn)); },
        dispose() { busDisposed++; for (const off of offs) off(); offs.length = 0; },
      };
    },
  };

  const app = {
    ws,
    bus,
    peerName,
    dialogs: [],
    popover: { open() {}, close() {}, reposition() {} },
    registerDialog(d) { this.dialogs.push(d); return d; },
    addWindow(id, meta, create) {
      const el = document.createElement('section');
      const win = create(el);
      windows.set(id, { id, meta, el, win });
      return win;
    },
    removeWindow(id) {
      const w = windows.get(id);
      if (!w) return;
      w.win?.dispose?.();
      windows.delete(id);
    },
    window(id) { return windows.get(id)?.win || null; },
    show() {},
    _calls: calls,
    _windows: windows,
    _emitWs: emitWs,
    _handlers: handlers,
    _busDisposed: () => busDisposed,
  };
  if (withKeys) app.keys = { nav: { registerList() {} } };
  return app;
}

test('schema-driven buildAxisGroups adapts to KM003C, KM001, and future 4-axis meters', async () => {
  installMockDom();
  const { buildAxisGroups } = await import('../src/chart.js');
  // KM003C default (VBUS, I, D+, D-, CC1, CC2) -> 2 subplots (Voltage, Current)
  const km3 = normalizeMeter({ dev_id: 1, model: 'KM003C', caps: METER_CAP.PD | METER_CAP.CC | METER_CAP.DPDM });
  const g3 = buildAxisGroups(km3.channels);
  assert.deepEqual(g3.map((g) => g.key), ['volt', 'curr']);
  assert.equal(g3[0].channels.length, 5); // VBUS, D+, D-, CC1, CC2
  assert.equal(g3[1].channels.length, 1); // I

  // With computed Power toggled on -> 3 subplots (Voltage, Current, Power)
  const g3p = buildAxisGroups(km3.channels, { includeComputedPower: true });
  assert.deepEqual(g3p.map((g) => g.key), ['volt', 'curr', 'power']);
  assert.equal(g3p[2].channels[0].chIdx, -1);

  // Future meter advertising Power + Temp channels in schema -> 4 subplots automatically!
  const futureChs = [
    normalizeChannel({ id: 'vbus', label: 'VBUS', unit: 'V', axis: METER_AXIS.VOLT }),
    normalizeChannel({ id: 'ibus', label: 'IBUS', unit: 'A', axis: METER_AXIS.CURR }),
    normalizeChannel({ id: 'pwr',  label: 'Power', unit: 'W', axis: METER_AXIS.POWER }),
    normalizeChannel({ id: 'ntc',  label: 'NTC', unit: '°C', axis: METER_AXIS.TEMP }),
  ];
  const gFuture = buildAxisGroups(futureChs);
  assert.deepEqual(gFuture.map((g) => g.key), ['volt', 'curr', 'power', 'temp']);
});

test('transport-aware subscription policies cap rates per transport (WS vs Peer vs Serial vs BLE)', () => {
  const wsPol = transportSubscribePolicy('ws', 1000);
  assert.equal(wsPol.maxSps, 1000);
  assert.equal(wsPol.pushHz, 50);
  assert.equal(wsPol.fetchOnZoom, false);

  const peerPol = transportSubscribePolicy('peer_fwd', 1000);
  assert.equal(peerPol.maxSps, 100);
  assert.equal(peerPol.pushHz, 10);
  assert.equal(peerPol.fetchOnZoom, true);

  const serPol = transportSubscribePolicy('serial', 1000);
  assert.equal(serPol.maxSps, 50);
  assert.equal(serPol.fetchOnZoom, true);

  const blePol = transportSubscribePolicy('ble', 1000);
  assert.equal(blePol.maxSps, 5);
  assert.equal(blePol.pushHz, 2);
  assert.equal(blePol.fetchOnZoom, true);
  assert.equal(blePol.throttled, true);

  assert.equal(detectTransport({ ws: { transport: 'ble' } }), 'ble');
  assert.equal(detectTransport({ ws: { transport: 'serial' } }), 'serial');
  assert.equal(detectTransport({ peerName: 'bench-pico', ws: { transport: 'ws', _node: 'bench-pico' } }), 'peer_fwd');
  assert.equal(detectTransport({ ws: { transport: 'ws' } }), 'ws');
});

test('binary base64 sample batch encode/decode round-trip & PD event decoding', () => {
  const b64 = encodeSampleBatch([
    { tUs: 1_700_000_000_123, seq: 42, values: [20_050_000, -3_250_000, 600_000, 600_000] },
    { tUs: 1_700_000_001_123, seq: 43, values: [20_060_000, 4_500_000, 0, 0] },
  ], 4);
  const decoded = decodeSampleBatch({ n_ch: 4, b64, energy_nwh: 123456 }, []);
  assert.equal(decoded.length, 2);
  assert.equal(decoded[0].tUs, 1_700_000_000_123);
  assert.equal(decoded[0].seq, 42);
  assert.equal(decoded[0].values[0], 20_050_000);
  assert.equal(decoded[0].values[1], -3_250_000);
  assert.equal(decoded[1].values[1], 4_500_000);

  const pdEv = decodePdEvent({ ts_us: 9999, meter_ms: 10, kind: 0, sop: 0, data_hex: '6101' });
  assert.equal(pdEv.kind, 'msg');
  assert.equal(pdEv.tUs, 9999);
  assert.equal(pdEv.dataHex, '6101');
});

test('register(app) / unregister(app): dynamic windows, BLE leases, PeerApp without keys, clean teardown', async () => {
  installMockDom();
  const { register, unregister, saveState } = await import('../src/index.js');

  const localApp = makeFakeApp({ transport: 'ble', withKeys: true });
  const peerApp = makeFakeApp({ transport: 'ws', peerName: 'lab-rp2350', withKeys: false });

  const store = register(localApp, { themeId: 'km001' });
  const peerStore = register(peerApp);

  assert.ok(document.getElementById(STYLE_ID), 'scoped style injected');
  assert.equal(localApp._windows.has('usb_meter'), true);
  assert.equal(localApp._windows.has('usb_meter.graph'), false);
  assert.equal(peerApp._windows.has('usb_meter'), true);
  assert.equal(saveState(localApp).themeId, 'km001');

  // Attach full-featured KM003C on local BLE app -> all 4 dynamic companion windows appear!
  localApp._emitWs('usb_meter.attached', {
    dev_id: 7,
    model: 'KM003C',
    serial: 'KM3-001',
    sps: 1000,
    caps: METER_CAP.PD | METER_CAP.CC | METER_CAP.DPDM | METER_CAP.PDTEST | METER_CAP.QCTEST | METER_CAP.DFU | METER_CAP.REBOOT,
  });

  assert.equal(localApp._windows.has('usb_meter.readout'), true);
  assert.equal(localApp._windows.has('usb_meter.graph'), true);
  assert.equal(localApp._windows.has('usb_meter.pd'), true);
  assert.equal(localApp._windows.has('usb_meter.trigger'), true);
  assert.equal(localApp._windows.has('usb_meter.flasher'), true);

  // Graph window onShow -> acquires transport-capped BLE subscription lease (max_sps: 5, batch_hz: 2, ttl_ms: 30000)
  const graphWin = localApp.window('usb_meter.graph');
  graphWin.onShow();
  const subCall = localApp._calls.find((c) => c.op === 'usb_meter.subscribe' && c.params.ttl_ms > 0);
  assert.ok(subCall, 'subscribe called on show');
  assert.equal(subCall.params.serial, 'KM3-001');
  assert.equal(subCall.params.max_sps, 5);
  assert.equal(subCall.params.batch_hz, 2);

  // Live usb_meter.adc base64 batch ingestion + backlog stitching + PD batch event
  const liveB64 = encodeSampleBatch([{ tUs: 1_000_000, seq: 10, values: [5_000_000, 500_000, 0, 0, 0, 0] }], 6);
  localApp._emitWs('usb_meter.adc', { dev_id: 7, serial: 'KM3-001', n_ch: 6, stride: 36, b64: liveB64 });
  assert.equal(store.meters.get(7).ring.n, 1);

  localApp._emitWs('usb_meter.pd', {
    dev_id: 7,
    serial: 'KM3-001',
    events: [
      { ts_us: 900_000, meter_ms: 900, kind: 1, sop: 0, cc_pin: 1, tx: false, data_len: 0 },
      { ts_us: 950_000, meter_ms: 950, kind: 0, sop: 0, cc_pin: 1, tx: false, data_len: 2, data_hex: '6101' },
    ],
  });
  assert.equal(store.meters.get(7).pdRing.n, 2);

  const added = await store.queryBacklog(7, 400_000, 900_000);
  assert.equal(added, 2);
  // Historical backlog is stored strictly in HistStore (never merged into live ring)
  assert.equal(store.meters.get(7).ring.n, 1);
  assert.equal(store.meters.get(7).ring.timeAt(0), 1_000_000);
  const histChunks = store.meters.get(7).hist.query('raw', 400_000, 900_000);
  assert.equal(histChunks.length, 1);
  assert.equal(histChunks[0].n, 2);
  assert.equal(histChunks[0].t[0], 500_000);
  assert.equal(histChunks[0].t[1], 600_000);

  // Graph window onHide -> releases subscription lease (ttl_ms: 0)
  graphWin.onHide();
  const unsubCall = localApp._calls.find((c) => c.op === 'usb_meter.subscribe' && c.params.ttl_ms === 0);
  assert.ok(unsubCall, 'unsubscribe called on hide');

  // Detach last meter -> all 5 companion windows cleanly removed; Hub stays
  localApp._emitWs('usb_meter.detached', { dev_id: 7, reason: 0 });
  assert.equal(localApp._windows.has('usb_meter.readout'), false);
  assert.equal(localApp._windows.has('usb_meter.graph'), false);
  assert.equal(localApp._windows.has('usb_meter.pd'), false);
  assert.equal(localApp._windows.has('usb_meter.trigger'), false);
  assert.equal(localApp._windows.has('usb_meter.flasher'), false);
  assert.equal(localApp._windows.has('usb_meter'), true);

  // Unregister localApp -> peerApp still running so style tag stays
  unregister(localApp);
  assert.equal(localApp._windows.size, 0);
  assert.equal(localApp.dialogs.length, 0);
  assert.equal(localApp._busDisposed(), 1);
  assert.ok(document.getElementById(STYLE_ID), 'style stays while peerApp active');

  // PeerApp attach + unregister -> everything torn down cleanly including style tag!
  peerApp._emitWs('usb_meter.attached', {
    dev_id: 1,
    model: 'KM001C',
    serial: 'KM1-99',
    caps: METER_CAP.REGS | METER_CAP.RECORD,
  });
  assert.equal(peerApp._windows.has('usb_meter.graph'), true);
  assert.equal(peerApp._windows.has('usb_meter.pd'), true);
  assert.equal(peerApp._windows.has('usb_meter.trigger'), false);
  assert.equal(peerApp._windows.has('usb_meter.flasher'), false);

  unregister(peerApp);
  assert.equal(peerApp._windows.size, 0);
  assert.equal(peerApp.dialogs.length, 0);
  assert.equal(peerApp._busDisposed(), 1);
  assert.equal(document.getElementById(STYLE_ID), null, 'style removed after last unregister');
  assert.equal(document._docListeners.get('visibilitychange')?.size || 0, 0, 'visibilitychange cleaned up');
  void peerStore;
});
