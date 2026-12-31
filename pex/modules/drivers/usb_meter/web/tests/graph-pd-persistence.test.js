import { test } from 'node:test';
import assert from 'node:assert/strict';

function installMockStorage() {
  const map = new Map();
  globalThis.localStorage = {
    getItem: (k) => (map.has(k) ? map.get(k) : null),
    setItem: (k, v) => map.set(k, String(v)),
    removeItem: (k) => map.delete(k),
    clear: () => map.clear(),
  };
  return map;
}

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
      this.value = '';
      this.checked = false;
      this._listeners = new Map();
      this._text = '';
      this._html = '';
    }
    set innerHTML(v) {
      this._html = String(v);
      this.children = [];
      if (this._html.includes('um-g-bar-host')) {
        const barHost = new MockEl('div'); barHost.classList.add('um-g-bar-host');
        const lim = new MockEl('div'); lim.classList.add('um-g-limits'); lim.hidden = true;
        const insp = new MockEl('div'); insp.classList.add('tsg-inspect-bar'); insp.hidden = true;
        const liveBtn = new MockEl('button'); liveBtn.classList.add('um-live-corner');
        const plotArea = new MockEl('div'); plotArea.classList.add('um-plot-area');
        this.append(barHost, lim, insp, liveBtn, plotArea);
      } else if (this._html.includes('um-pd-bar-host')) {
        const barHost = new MockEl('div'); barHost.classList.add('um-pd-bar-host');
        const imp = new MockEl('input'); imp.classList.add('um-pd-imp-in');
        const wrap = new MockEl('div'); wrap.classList.add('um-pd-wrap');
        const tbl = new MockEl('table'); tbl.classList.add('um-pd-table');
        const thead = new MockEl('thead');
        const tbody = new MockEl('tbody');
        tbl.append(thead, tbody);
        wrap.append(tbl);
        const menu = new MockEl('div'); menu.classList.add('um-pd-menu');
        const regs = new MockEl('div'); regs.classList.add('um-pd-regs-pop');
        this.append(barHost, imp, wrap, menu, regs);
      } else if (this._html.includes('um-f-clear')) {
        for (const k of ['msg', 'event', 'usb', 'only']) {
          const cb = new MockEl('input'); cb.type = 'checkbox'; cb.dataset.k = k; cb.checked = k !== 'only';
          this.append(cb);
        }
        for (const t of ['sop', 'message', 'q']) {
          const inp = new MockEl('input'); inp.type = 'search'; inp.dataset.t = t; inp.value = '';
          this.append(inp);
        }
        const clr = new MockEl('button'); clr.classList.add('um-f-clear');
        this.append(clr);
      } else if (this._html.includes('um-e-go')) {
        const go = new MockEl('button'); go.classList.add('um-e-go');
        this.append(go);
      } else if (this._html.includes('um-regs-read')) {
        const rd = new MockEl('button'); rd.classList.add('um-regs-read');
        const chip = new MockEl('span'); chip.classList.add('um-regs-chip');
        const err = new MockEl('div'); err.classList.add('um-regs-err');
        const list = new MockEl('div'); list.classList.add('um-regs-list');
        this.append(rd, chip, err, list);
      } else if (this._html.includes('ed-bar-park')) {
        for (const z of ['left', 'center', 'right']) {
          const ze = new MockEl('div'); ze.classList.add('ed-zone'); ze.dataset.zone = z;
          this.append(ze);
        }
        const park = new MockEl('div'); park.classList.add('ed-bar-park'); park.hidden = true;
        this.append(park);
      }
    }
    get innerHTML() { return this._html; }
    set textContent(v) { this._text = String(v); }
    get textContent() { return this._text; }
    appendChild(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.push(c); } return c; }
    append(...nodes) { nodes.forEach((n) => this.appendChild(n)); }
    prepend(...nodes) { for (const n of nodes.reverse()) { if (n && typeof n === 'object') { n.parentNode = this; this.children.unshift(n); } } }
    remove() { const i = this.parentNode?.children?.indexOf(this) ?? -1; if (i >= 0) this.parentNode.children.splice(i, 1); this.parentNode = null; }
    replaceChildren(...nodes) { this.children = []; this.append(...nodes); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    getAttribute(k) { return this.attributes[k] ?? null; }
    addEventListener(t, fn) { if (!this._listeners.has(t)) this._listeners.set(t, new Set()); this._listeners.get(t).add(fn); }
    removeEventListener(t, fn) { this._listeners.get(t)?.delete(fn); }
    getContext() { return null; }
    querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
    querySelectorAll(sel) {
      const out = [];
      const walk = (n) => {
        for (const c of n.children || []) {
          if (sel.startsWith('.') && c.classList?.contains(sel.slice(1))) out.push(c);
          else if (sel === 'thead' && c.tagName === 'THEAD') out.push(c);
          else if (sel === 'tbody' && c.tagName === 'TBODY') out.push(c);
          else if (sel === 'input' && c.tagName === 'INPUT') out.push(c);
          else if (sel === 'input[data-k]' && c.tagName === 'INPUT' && c.dataset?.k) out.push(c);
          else if (sel === 'input[data-t]' && c.tagName === 'INPUT' && c.dataset?.t) out.push(c);
          else if (sel.startsWith('.ed-zone[data-zone="')) {
            const z = sel.slice(20, -2);
            if (c.classList?.contains('ed-zone') && c.dataset?.zone === z) out.push(c);
          }
          walk(c);
        }
      };
      walk(this);
      return out;
    }
  }
  globalThis.document = {
    createElement: (t) => new MockEl(t),
    body: new MockEl('body'),
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.window = {
    innerWidth: 1024,
    innerHeight: 768,
    devicePixelRatio: 1,
    addEventListener() {},
    removeEventListener() {},
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
  };
  globalThis.ResizeObserver = class { observe() {} disconnect() {} };
  return MockEl;
}

test('Meter Graph & USB-PD preserve filter, channel, PD marker, time window, and Y-axis limit prefs across reload', async () => {
  installMockStorage();
  const MockEl = installMockDom();

  const { UsbMeterGraphWindow } = await import('../src/windows/graph-win.js');
  const { UsbMeterPdWindow } = await import('../src/windows/pd-win.js');

  const channels = [
    { id: 'vbus', label: 'VBUS', unit: 'V', axis: 0, idx: 0, defaultOn: true },
    { id: 'ibus', label: 'IBUS', unit: 'A', axis: 1, idx: 1, defaultOn: true },
    { id: 'dp', label: 'D+', unit: 'V', axis: 2, idx: 2, defaultOn: false },
  ];
  const meterSrc = {
    id: 'meter:0',
    kind: 'meter',
    devId: 0,
    desc: { model: 'KM003C', sps: 10, channels, isBootloader: false, logTStartUs: 0, logTEndUs: 0 },
    ring: { n: 0, timeAt: () => 0 },
    pdRing: { n: 0 },
    usbRing: { n: 0 },
    ringHoles: null,
  };
  const makeStore = () => ({
    app: { prefs: {}, setPref() {} },
    highResEnabled: true,
    graphPdVisible: false,
    selectedPd: -1,
    selectedUsb: -1,
    viewWindow: { fromUs: 0, toUs: 0 },
    setViewWindow() {},
    requestViewport: () => Promise.resolve({ loaded: 0 }),
    viewportLoader: { cancel() {}, request: () => ({ fromUs: 0, toUs: 0, promise: Promise.resolve({ loaded: 0 }) }) },
    subscribe: () => () => {},
    getSource: () => meterSrc,
    allSources: () => [meterSrc],
    listSources: () => [meterSrc],
    logState: { active: false, paused: false },
    isTierEnabled: () => true,
    isSessionLogged: () => false,
    histChunksForSession: () => [],
    bandsForSession: () => [],
    acquireLease() {},
    releaseLease() {},
    trackDialog: (d) => d,
  });

  // 1. Meter Graph: change filters/channels/PD markers/window/limits/layout
  const g1 = new UsbMeterGraphWindow(new MockEl('div'), makeStore());
  await g1._onMenuAction('ch:dp');           // enable D+
  await g1._onMenuAction('ch:vbus');         // hide VBUS
  await g1._onMenuAction('ch:power_calc');   // enable Computed Power
  await g1._onMenuAction('ch:energy_wh');    // enable Energy Wh
  await g1._onMenuAction('show-pd');         // enable PD markers
  await g1._onMenuAction('win:5');           // 60s window
  await g1._onMenuAction('ind-split-vi');    // split V/I
  g1.chart.setAxisLimit('volt', { mode: 'manual', min: 0, max: 25 });
  g1._persistAxisLimit('volt', { mode: 'manual', min: 0, max: 25 });
  g1.dispose();

  // Simulated reload: brand new UsbMeterGraphWindow reads localStorage
  const store2 = makeStore();
  const g2 = new UsbMeterGraphWindow(new MockEl('div'), store2);
  assert.equal(g2.chart.isChannelVisible('dp'), true, 'D+ channel visibility survives reload');
  assert.equal(g2.chart.isChannelVisible('vbus'), false, 'hidden VBUS channel survives reload');
  assert.equal(g2._powerEnabled, true, 'Computed Power toggle survives reload');
  assert.equal(g2._energyEnabled, true, 'Energy Wh toggle survives reload');
  assert.equal(g2.chart.pdVisible, true, 'PD Markers toggle survives reload');
  assert.equal(store2.graphPdVisible, true, 'store.graphPdVisible restored on reload');
  assert.equal(g2._windowIdx, 5, 'Time window index survives reload');
  assert.equal(g2._layoutPref.combineVI, false, 'Split V/I layout survives reload');
  const lim = g2.chart.getAxisLimit('volt');
  assert.equal(lim.mode, 'manual');
  assert.equal(lim.min, 0);
  assert.equal(lim.max, 25);
  g2.dispose();

  // 2. USB-PD: change filter checkboxes, text filter, follow live -> survives reload
  const pd1 = new UsbMeterPdWindow(new MockEl('div'), makeStore());
  await pd1._onMenuAction('follow');       // disable Follow Live
  await pd1._onMenuAction('filter-usb');   // hide USB events (auto-enables only=true)
  pd1._filter.sop = 'SOP';
  pd1._filter.message = 'Request';
  pd1._savePrefs();
  pd1.dispose();

  const pd2 = new UsbMeterPdWindow(new MockEl('div'), makeStore());
  assert.equal(pd2._follow, false, 'USB-PD Follow Live survives reload');
  assert.equal(pd2._filter.usb, false, 'USB-PD USB Events filter survives reload');
  assert.equal(pd2._filter.only, true, 'USB-PD Only Matching filter survives reload');
  assert.equal(pd2._filter.sop, 'SOP', 'USB-PD SOP text filter survives reload');
  assert.equal(pd2._filter.message, 'Request', 'USB-PD Message text filter survives reload');
  pd2.dispose();
});
