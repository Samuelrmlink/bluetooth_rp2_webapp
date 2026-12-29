import { test } from 'node:test';
import assert from 'node:assert/strict';

function installMockDom() {
  class MockClassList {
    constructor(el) { this._el = el; this._set = new Set(); }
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
      this.classList = new MockClassList(this);
      this.hidden = false;
      this.disabled = false;
      this._listeners = new Map();
      this._text = '';
      this._html = '';
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      // Parse minimal structure needed by UsbMeterReadoutWindow & MenuBar
      if (this._html.includes('um-ro-bar-host')) {
        this._barHost = new MockEl('div'); this._barHost.className = 'um-ro-bar-host';
        this._diagEl = new MockEl('div'); this._diagEl.className = 'um-ro-diag'; this._diagEl.hidden = true;
        this._diagRefresh = new MockEl('button'); this._diagRefresh.className = 'um-ro-diag-refresh';
        this._diagPre = new MockEl('pre'); this._diagPre.className = 'um-ro-diag-pre';
        this._diagEl.append(this._diagRefresh, this._diagPre);
        this._bodyEl = new MockEl('div'); this._bodyEl.className = 'um-readout-body';
        this.append(this._barHost, this._diagEl, this._bodyEl);
      } else if (this._html.includes('um-rec-timer')) {
        const t = new MockEl('span'); t.className = 'um-rec-timer'; t.hidden = true;
        const p = new MockEl('span'); p.className = 'um-live-pill';
        this.append(t, p);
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
    appendChild(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.push(c); } return c; }
    append(...nodes) { nodes.forEach((n) => this.appendChild(n)); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } }
    remove() { this.parentNode?.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; this.append(...nodes); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    dispatch(ev, payload = {}) {
      for (const fn of this._listeners.get(ev) || []) fn({ target: this, preventDefault() {}, stopPropagation() {}, ...payload });
    }
    _walk(pred, out = []) {
      for (const c of this.children) {
        if (pred(c)) out.push(c);
        c._walk?.(pred, out);
      }
      return out;
    }
    querySelector(sel) {
      if (sel.startsWith('.')) {
        const cls = sel.slice(1).split('[')[0];
        const mZone = sel.match(/\[data-zone="([^"]+)"\]/);
        return this._walk((c) => c.className.split(/\s+/).includes(cls) && (!mZone || c.dataset.zone === mZone[1]))[0] || null;
      }
      return null;
    }
    querySelectorAll(sel) {
      if (sel.startsWith('.')) {
        const cls = sel.slice(1);
        return this._walk((c) => c.className.split(/\s+/).includes(cls));
      }
      return [];
    }
  }
  const store = new Map();
  globalThis.localStorage = {
    getItem: (k) => (store.has(k) ? store.get(k) : null),
    setItem: (k, v) => store.set(k, String(v)),
    removeItem: (k) => store.delete(k),
  };
  globalThis.document = {
    createElement: (tag) => new MockEl(tag),
    createElementNS: (_ns, tag) => new MockEl(tag),
    createTextNode: (t) => ({ textContent: String(t) }),
    getElementById: () => null,
    head: new MockEl('head'),
    body: new MockEl('body'),
  };
  globalThis.window = globalThis;
}

installMockDom();

const { UsbMeterStore } = await import('../src/state.js');
const { defaultChannels } = await import('../src/protocol.js');
const { UsbMeterReadoutWindow } = await import('../src/windows/readout-win.js');

test('UsbMeterReadoutWindow: multi-meter selection & rate switching stays strictly isolated even when client/server are out of sync', async () => {
  const rpcCalls = [];
  const handlers = new Map();

  // Simulated server state initially out of sync on purpose during transitions
  const serverMeters = [
    {
      dev_id: 1,
      serial: 'KM-A',
      model: 'KM003C',
      sps: 10,
      rates: [2, 10, 50, 1000],
      streaming: true,
      rec_state: 'stopped',
      channels: defaultChannels({}),
    },
    {
      dev_id: 2,
      serial: 'KM-B',
      model: 'KM001',
      sps: 1000,
      rates: [2, 10, 50, 1000],
      streaming: true,
      rec_state: 'stopped',
      channels: defaultChannels({}),
    },
  ];

  const ws = {
    connected: true,
    call: async (op, params = {}) => {
      rpcCalls.push({ op, params });
      if (op === 'usb_meter.status' || op === 'usb_meter.list') {
        // Return a snapshot (note: server intentionally keeps old rates until explicitly mutated)
        return { meters: serverMeters.map((m) => ({ ...m })) };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.control') {
        // Deliberately DO NOT immediately mutate serverMeters here so refreshAll() returns stale server state!
        return { ok: true };
      }
      return { ok: true };
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
  };
  const emit = (t, d) => { for (const fn of handlers.get(t) || []) fn(d); };

  let graphBundleLoads = 0;
  let logDialogOpens = [];
  const store = new UsbMeterStore(
    { ws, addWindow() {}, removeWindow() {} },
    {
      loadGraphBundle: async () => { graphBundleLoads++; return {}; },
      loadLogDialog: async () => ({
        LogDialog: class FakeLogDialog {
          open(src) { logDialogOpens.push(src?.id || null); }
        },
      }),
    },
  );
  await store.refreshAll();

  const el = document.createElement('div');
  const win = new UsbMeterReadoutWindow(el, store);
  win.onShow();
  win.render();

  // 1. Verify uncluttered standardized MenuBar (Data, View, Logging, Help) with zero legacy inline controls
  assert.deepEqual(win.menuBar.menus.map((m) => m.id), ['data', 'view', 'logging', 'help']);
  assert.equal(el.querySelector('.um-ro-rate'), null, 'no inline rate select clutter');
  assert.equal(el.querySelector('.um-ro-toggle'), null, 'no inline start/stop clutter');
  assert.equal(el.querySelector('.um-ro-reset'), null, 'Reset Wh moved under Data menu');

  // 2. Initially Meter 1 (KM-A) is selected at 10 SPS
  assert.equal(store.getSource().devId, 1);
  assert.equal(win._actionStates().get('rate:1:10')?.checked, true);
  assert.equal(win._actionStates().get('rate:1:1000')?.checked, false);

  // 3. Switch to Meter 2 (KM-B) via Data -> Meter submenu
  await win._onMenuAction('src:meter:2');
  assert.equal(store.getSource().devId, 2, 'UI switched to Meter 2');
  assert.equal(win._actionStates().get('rate:2:1000')?.checked, true, 'Sample Rate menu updated to Meter 2 rate (1000 SPS)');
  assert.equal(win._actionStates().get('rate:2:10')?.checked, false);

  // 4. Out-of-sync server chaos: stale readout for Meter 1 (10 SPS) AND stale readout for Meter 2 arrive!
  emit('usb_meter.state', { dev_id: 1, serial: 'KM-A', sps: 10, streaming: true });
  emit('usb_meter.state', { dev_id: 2, serial: 'KM-B', sps: 1000, streaming: true });
  assert.equal(store.getSource().devId, 2, 'stale Meter 1 event never hijacks selection away from Meter 2');

  // 5. Select 50 SPS in Data -> Sample Rate while Meter 2 is selected (even though server still reports 1000 SPS!)
  rpcCalls.length = 0;
  await win._onMenuAction('rate:2:50');

  const rateCalls = rpcCalls.filter((c) => c.op === 'usb_meter.control' && c.params.cmd === 'rate');
  assert.equal(rateCalls.length, 1, 'exactly one set_rate RPC issued');
  assert.equal(rateCalls[0].params.dev_id, 2, 'set_rate sent strictly to selected Meter 2');
  assert.equal(rateCalls[0].params.serial, 'KM-B', 'set_rate carries Meter 2 serial');
  assert.equal(rateCalls[0].params.sps, 50);

  // Meter 2 updated to 50 SPS and resists stale server 1000 SPS status during pending window; Meter 1 UNTOUCHED!
  emit('usb_meter.state', { dev_id: 2, serial: 'KM-B', sps: 1000, streaming: true });
  assert.equal(store.meters.get(2).desc.sps, 50, 'Meter 2 holds newly chosen 50 SPS against stale server status');
  assert.equal(store.meters.get(1).desc.sps, 10, 'Meter 1 rate was NOT touched when changing Meter 2 rate');
  assert.equal(win._actionStates().get('rate:2:50')?.checked, true);

  // 6. Even a stale rate action from Meter 1 fired while Meter 2 is active NEVER mutates Meter 1!
  rpcCalls.length = 0;
  await win._onMenuAction('rate:1:2');
  const staleCalls = rpcCalls.filter((c) => c.op === 'usb_meter.control' && c.params.cmd === 'rate');
  assert.equal(staleCalls.length, 1);
  assert.equal(staleCalls[0].params.dev_id, 2, 'stale rate action still targets currently selected Meter 2, never Meter 1');
  assert.equal(store.meters.get(1).desc.sps, 10, 'Meter 1 remains untouched at 10 SPS');

  // 7. Switching back to Meter 1 immediately reflects Meter 1's own rate (10 SPS), not Meter 2's!
  await win._onMenuAction('src:meter:1');
  assert.equal(store.getSource().devId, 1);
  assert.equal(win._actionStates().get('rate:1:10')?.checked, true);
  assert.equal(win._actionStates().get('rate:1:50')?.checked, false);

  // 8. Data -> Reset Wh confirms and targets ONLY currently selected Meter 1
  rpcCalls.length = 0;
  win._confirm = async () => true;
  await win._onMenuAction('reset-wh');
  const resetCalls = rpcCalls.filter((c) => c.op === 'usb_meter.control' && c.params.cmd === 'energy_reset');
  assert.equal(resetCalls.length, 1);
  assert.equal(resetCalls[0].params.dev_id, 1);

  // 9. Logging menu works directly from Readout WITHOUT loading Meter Graph / tsgraph!
  await win._onMenuAction('open-log');
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(graphBundleLoads, 0, 'opening Logging manager from Readout NEVER downloads Meter Graph / tsgraph');
  assert.deepEqual(logDialogOpens, ['meter:1'], 'LogDialog opened directly for selected meter');

  // Logging -> Restart Recording requires confirm dialog
  let recConfirmCount = 0;
  rpcCalls.length = 0;
  win._confirm = async () => { recConfirmCount++; return false; };
  await win._onMenuAction('rec-restart');
  assert.equal(recConfirmCount, 1);
  assert.equal(rpcCalls.filter((c) => c.op === 'usb_meter.log_control').length, 0);

  win.dispose();
  store.dispose();
});
