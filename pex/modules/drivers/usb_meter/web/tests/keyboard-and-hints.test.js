import test from 'node:test';
import assert from 'node:assert/strict';

function installTestDom() {
  const storage = new Map();
  globalThis.localStorage = {
    getItem: (k) => (storage.has(k) ? storage.get(k) : null),
    setItem: (k, v) => storage.set(k, String(v)),
    removeItem: (k) => storage.delete(k),
    clear: () => storage.clear(),
  };

  const makeCtx = () => ({
    save() {}, restore() {}, beginPath() {}, closePath() {},
    moveTo() {}, lineTo() {}, rect() {}, roundRect() {}, clip() {},
    stroke() {}, fill() {}, fillRect() {}, clearRect() {},
    setLineDash() {}, translate() {}, scale() {}, rotate() {},
    setTransform() {}, fillText() {}, strokeText() {},
    measureText: (s) => ({ width: String(s || '').length * 7 }),
    createPattern: () => ({}),
  });

  const HTMLElementStub = class HTMLElement {};
  globalThis.HTMLElement = HTMLElementStub;
  let activeElement = null;

  const makeEl = (tag = 'div') => {
    const listeners = new Map();
    const classes = new Set();
    const el = Object.assign(new HTMLElementStub(), {
      tagName: tag.toUpperCase(),
      type: '',
      children: [],
      parentNode: null,
      style: {},
      dataset: {},
      attributes: new Map(),
      hidden: false,
      disabled: false,
      checked: false,
      value: '',
      textContent: '',
      isConnected: true,
      _innerHTML: '',
      options: [],
      clientWidth: 800,
      clientHeight: 420,
      offsetWidth: 800,
      offsetHeight: 420,
      scrollHeight: 420,
      scrollTop: 0,
      offsetParent: {},
      get className() { return [...classes].join(' '); },
      set className(v) {
        classes.clear();
        for (const tok of String(v || '').trim().split(/\s+/)) if (tok) classes.add(tok);
      },
      classList: {
        add(...c) { c.forEach((x) => { if (x) classes.add(x); }); },
        remove(...c) { c.forEach((x) => classes.delete(x)); },
        toggle(c, f) {
          const on = f === undefined ? !classes.has(c) : !!f;
          if (on) classes.add(c); else classes.delete(c);
          return on;
        },
        contains(c) { return classes.has(c); },
      },
      setAttribute(k, v) { el.attributes.set(k, String(v)); },
      getAttribute(k) { return el.attributes.has(k) ? el.attributes.get(k) : null; },
      hasAttribute(k) { return el.attributes.has(k); },
      removeAttribute(k) { el.attributes.delete(k); },
      focus() {
        const prev = activeElement;
        activeElement = el;
        if (prev && prev !== el) {
          prev.dispatch('focusout', { relatedTarget: el });
          prev.dispatch('blur', { relatedTarget: el });
        }
        el.dispatch('focusin', { relatedTarget: prev });
      },
      appendChild(child) {
        if (!child) return child;
        if (child.parentNode && child.parentNode !== el) {
          const idx = child.parentNode.children.indexOf(child);
          if (idx >= 0) child.parentNode.children.splice(idx, 1);
        }
        child.parentNode = el;
        child.isConnected = true;
        el.children.push(child);
        if (el.tagName === 'SELECT' && child.tagName === 'OPTION') el.options.push(child);
        return child;
      },
      append(...nodes) { for (const n of nodes) el.appendChild(n); },
      prepend(child) {
        child.parentNode = el;
        child.isConnected = true;
        el.children.unshift(child);
      },
      insertBefore(child, ref) {
        child.parentNode = el;
        child.isConnected = true;
        const idx = el.children.indexOf(ref);
        if (idx >= 0) el.children.splice(idx, 0, child);
        else el.children.push(child);
        return child;
      },
      remove() {
        if (el.parentNode) {
          const idx = el.parentNode.children.indexOf(el);
          if (idx >= 0) el.parentNode.children.splice(idx, 1);
          el.parentNode = null;
        }
        el.isConnected = false;
      },
      replaceChildren(...nodes) {
        for (const c of el.children) { c.parentNode = null; c.isConnected = false; }
        el.children.length = 0;
        if (el.tagName === 'SELECT') el.options.length = 0;
        for (const n of nodes) el.appendChild(n);
      },
      contains(target) {
        if (target === el) return true;
        return el.children.some((c) => c.contains?.(target));
      },
      closest(sel) {
        let cur = el;
        while (cur) {
          if (sel.startsWith('.')) {
            const cls = sel.slice(1);
            if (cur.classList?.contains(cls) || String(cur.className || '').split(/\s+/).includes(cls)) return cur;
          } else if (sel.startsWith('[')) {
            const m = sel.match(/^\[([^=\]]+)\]/);
            if (m) {
              const dk = m[1].startsWith('data-') ? m[1].slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()) : null;
              if (cur.attributes?.has(m[1]) || (dk && cur.dataset?.[dk] !== undefined)) return cur;
            }
          } else if (String(cur.tagName || '').toLowerCase() === sel.toLowerCase()) {
            return cur;
          }
          cur = cur.parentNode;
        }
        return null;
      },
      querySelector(sel) { return el.querySelectorAll(sel)[0] || null; },
      querySelectorAll(sel) {
        const out = [];
        const matchOne = (node, s) => {
          const clsAttrM = s.match(/^\.([\w-]+)\[([^=\]]+)(?:="([^"]*)")?\]$/i);
          if (clsAttrM) {
            const [, cls, k, v] = clsAttrM;
            const hasCls = node.classList?.contains(cls) || String(node.className || '').split(/\s+/).includes(cls);
            if (!hasCls) return false;
            const dk = k.startsWith('data-') ? k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()) : null;
            const val = node.attributes?.get(k) ?? (dk ? node.dataset?.[dk] : undefined);
            return v === undefined ? val !== undefined : String(val) === v;
          }
          if (s.startsWith('.')) {
            const cls = s.slice(1);
            return node.classList?.contains(cls) || String(node.className || '').split(/\s+/).includes(cls);
          }
          if (s === 'input[type="checkbox"]') return node.tagName === 'INPUT' && node.type === 'checkbox';
          const attrM = s.match(/^([a-z]+)?\[([^=\]]+)(?:="([^"]*)")?\]$/i);
          if (attrM) {
            const [, tag, k, v] = attrM;
            if (tag && node.tagName !== tag.toUpperCase()) return false;
            const dk = k.startsWith('data-') ? k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()) : null;
            const val = node.attributes?.get(k) ?? (dk ? node.dataset?.[dk] : undefined);
            return v === undefined ? val !== undefined : String(val) === v;
          }
          return String(node.tagName || '').toLowerCase() === s.toLowerCase();
        };
        const walk = (node) => {
          for (const c of node.children || []) {
            if (matchOne(c, sel)) out.push(c);
            walk(c);
          }
        };
        walk(el);
        return out;
      },
      addEventListener(type, fn, opts) {
        if (!listeners.has(type)) listeners.set(type, []);
        listeners.get(type).push(fn);
        if (opts && typeof opts === 'object' && opts.signal) {
          opts.signal.addEventListener('abort', () => el.removeEventListener(type, fn), { once: true });
        }
      },
      removeEventListener(type, fn) {
        const arr = listeners.get(type);
        if (!arr) return;
        const i = arr.indexOf(fn);
        if (i >= 0) arr.splice(i, 1);
      },
      dispatch(type, ev = {}) {
        let stopped = false;
        const event = {
          type,
          target: el,
          defaultPrevented: false,
          preventDefault() { this.defaultPrevented = true; },
          stopPropagation() { stopped = true; },
          ...ev,
        };
        let cur = el;
        while (cur && !stopped) {
          for (const fn of [...(cur._listeners?.get(type) || [])]) fn(event);
          cur = cur.parentNode;
        }
        return event;
      },
      _listeners: listeners,
      getBoundingClientRect() {
        return { left: 0, top: 0, width: el.clientWidth || 600, height: el.clientHeight || 200, right: el.clientWidth || 600, bottom: el.clientHeight || 200 };
      },
      getContext() { return makeCtx(); },
      setPointerCapture() {},
      releasePointerCapture() {},
    });

    Object.defineProperty(el, 'innerHTML', {
      get: () => el._innerHTML,
      set(html) {
        el._innerHTML = String(html || '');
        el.children.length = 0;
        const tagRe = /<(div|span|button|select|input|label|table|thead|tbody|pre|dl|dt|dd|h4|tr|td|th|b|canvas|nav|header|main|section)\b([^>]*)>/gi;
        let m;
        while ((m = tagRe.exec(el._innerHTML)) !== null) {
          const [, tName, attrs] = m;
          const child = makeEl(tName);
          const cm = attrs.match(/class=(?:"([^"]+)"|([^\s>]+))/i);
          if (cm) for (const c of (cm[1] || cm[2] || '').split(/\s+/)) if (c) child.classList.add(c);
          const tm = attrs.match(/type=(?:"([^"]+)"|([^\s>]+))/i);
          if (tm) child.type = tm[1] || tm[2];
          const dataRe = /\b(data-[\w-]+|role|tabindex)=(?:"([^"]*)"|([^\s>]+))/gi;
          let dm;
          while ((dm = dataRe.exec(attrs)) !== null) {
            const k = dm[1].toLowerCase();
            const v = dm[2] ?? dm[3] ?? '';
            child.setAttribute(k, v);
            if (k.startsWith('data-')) {
              const dk = k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase());
              child.dataset[dk] = v;
            }
          }
          if (/\bchecked\b/i.test(attrs)) child.checked = true;
          if (/\bhidden\b/i.test(attrs)) child.hidden = true;
          if (/\btabindex=/i.test(attrs)) child.setAttribute('tabindex', '0');
          if (/\brole=application\b/i.test(attrs)) child.setAttribute('role', 'application');
          el.appendChild(child);
        }
      },
    });
    return el;
  };

  const body = makeEl('body');
  const head = makeEl('head');
  activeElement = body;

  const doc = {
    body,
    head,
    get activeElement() { return activeElement; },
    documentElement: { clientWidth: 1280, clientHeight: 800 },
    createElement: (tag) => makeEl(tag),
    createElementNS: (_ns, tag) => makeEl(tag),
    createTextNode: (t) => ({ nodeType: 3, textContent: String(t || '') }),
    createDocumentFragment: () => makeEl('fragment'),
    getElementById: () => null,
    addEventListener() {},
    removeEventListener() {},
  };
  globalThis.document = doc;
  globalThis.window = {
    devicePixelRatio: 1,
    scrollX: 0,
    scrollY: 0,
    innerWidth: 1280,
    addEventListener() {},
    removeEventListener() {},
    dispatchEvent() {},
    matchMedia: () => ({ matches: false, addEventListener() {}, removeEventListener() {} }),
  };
  globalThis.Path2D = class Path2D { moveTo() {} lineTo() {} rect() {} closePath() {} };
  globalThis.getComputedStyle = () => ({ getPropertyValue: () => '' });
  globalThis.CustomEvent = class CustomEvent { constructor(name) { this.type = name; } };
  globalThis.matchMedia = globalThis.window.matchMedia;
  globalThis.devicePixelRatio = 1;
  return { doc, makeEl };
}

function makeMockApp() {
  const hints = new Map();
  let refreshCount = 0;
  const dialogs = [];
  const listRegs = new Map();
  let popoverState = { isOpen: false, paneId: '', onKey: null, onClose: null };

  const app = {
    windows: new Map(),
    ws: {
      connected: true,
      transport: 'ws',
      async call() { return { ok: true, meters: [], sessions: [] }; },
      on() { return () => {}; },
    },
    bus: { on() { return () => {}; } },
    popover: {
      get isOpen() { return popoverState.isOpen; },
      get paneId() { return popoverState.paneId; },
      open(anchor, content, paneId, opts = {}) {
        popoverState = { isOpen: true, paneId, anchor, content, onKey: opts.onKey || null, onClose: opts.onClose || null };
      },
      close() {
        if (!popoverState.isOpen) return;
        const cb = popoverState.onClose;
        popoverState = { isOpen: false, paneId: '', onKey: null, onClose: null };
        cb?.();
      },
      handleKey(e) { return popoverState.onKey?.(e) || false; },
    },
    keys: {
      nav: {
        registerList(el, ctl) { listRegs.set(el, ctl); },
        unregisterList(el) { listRegs.delete(el); },
      },
    },
    ui: {
      registerHints(id, h) {
        hints.set(id, h);
        return () => hints.delete(id);
      },
      unregisterHints(id) { hints.delete(id); },
      refreshHints() { refreshCount++; },
    },
    registerDialog(d) { dialogs.push(d); return d; },
    unregisterDialog(d) { const i = dialogs.indexOf(d); if (i >= 0) dialogs.splice(i, 1); },
    addWindow(id, meta, factory) { app.windows.set(id, { meta, factory }); },
    removeWindow(id) { app.windows.delete(id); },
    show() {},
  };

  return { app, hints, listRegs, getRefreshCount: () => refreshCount, getPopover: () => popoverState };
}

installTestDom();
const { UsbMeterStore, WIN_IDS } = await import('../src/state.js');
const { UsbMeterGraphWindow } = await import('../src/windows/graph-win.js');
const { UsbMeterHubWindow } = await import('../src/windows/hub-win.js');
const { UsbMeterReadoutWindow } = await import('../src/windows/readout-win.js');
const { UsbMeterPdWindow } = await import('../src/windows/pd-win.js');
const { UsbMeterTriggerWindow } = await import('../src/windows/trigger-win.js');
const { UsbMeterFlasherWindow } = await import('../src/windows/flasher-win.js');
const { LazyGraphWindow } = await import('../src/index.js');
const km001 = await import('../../web_lite/km001/index.js');
const km003c = await import('../../web_lite/km003c/index.js');
const adv = await import('../../web_lite/adv/index.js');

function seedKm003cMeter(store) {
  store.host = { ...store.host, vbus_ctrl: true, vbus_on: true };
  store.sdInfo = { ...store.sdInfo, state: 'mounted', sessions: 0 };
  store._upsertMeter({
    dev_id: 1,
    serial: 'KM3C-KBD',
    model: 'POWER-Z KM003C',
    driver: 'km003c',
    streaming: true,
    sps: 10,
    rates: [2, 10, 50, 1000],
    caps: { pd: true, pdtest: true, qctest: true, dfu: true, regs: true },
    channels: [
      { id: 'vbus', label: 'VBUS', unit: 'V', axis: 0, decimals: 4, defaultOn: true, color: '#4fd07f', scale_num: 1, scale_den: 1e6 },
      { id: 'ibus', label: 'IBUS', unit: 'A', axis: 1, decimals: 4, defaultOn: true, color: '#e0625e', scale_num: 1, scale_den: 1e6 },
      { id: 'dp', label: 'D+', unit: 'V', axis: 0, decimals: 3, defaultOn: false, color: '#3f95e0', scale_num: 1, scale_den: 1e6 },
      { id: 'dm', label: 'D-', unit: 'V', axis: 0, decimals: 3, defaultOn: false, color: '#f59e0b', scale_num: 1, scale_den: 1e6 },
      { id: 'cc1', label: 'CC1', unit: 'V', axis: 0, decimals: 3, defaultOn: false, color: '#c084fc', scale_num: 1, scale_den: 1e6 },
      { id: 'cc2', label: 'CC2', unit: 'V', axis: 0, decimals: 3, defaultOn: false, color: '#40cce8', scale_num: 1, scale_den: 1e6 },
    ],
  }, { fromList: true });
  const m = store.meters.get(1);
  m.captureT0Us = 1_000_000;
  for (let s = 0; s <= 30; s++) {
    m.ring.pushSample(
      1_000_000 + s * 1_000_000,
      s,
      [Math.round((5 + s * 0.05) * 1e6), Math.round((1 + s * 0.02) * 1e6), 600_000, 600_000, 1_500_000, 0],
    );
  }
  return m;
}

test('UsbMeterGraphWindow wires tsgraph keyboard nav, Y-axis channel picker (y & 1..9), dynamic hints, and LazyGraphWindow attachKeys', async () => {
  installTestDom();
  const { app, hints, listRegs, getPopover } = makeMockApp();
  const store = new UsbMeterStore(app, { loadGraphBundle: async () => ({ UsbMeterGraphWindow }) });
  seedKm003cMeter(store);

  const el = document.createElement('div');
  document.body.appendChild(el);
  const win = new UsbMeterGraphWindow(el, store);
  win.onShow();
  win.render();

  // Registered dynamic hints for WIN_IDS.GRAPH and registered plot with nav.registerList
  assert.equal(hints.has(WIN_IDS.GRAPH), true);
  assert.equal(typeof hints.get(WIN_IDS.GRAPH), 'function');
  assert.equal(listRegs.has(win._plotArea), true);

  const normalHints = hints.get(WIN_IDS.GRAPH)();
  assert.ok(normalHints.some((h) => h.keys.includes('y')), 'normal hints mention Y channels');
  assert.ok(normalHints.some((h) => h.keys.includes('+')), 'normal hints mention zoom');

  // Channels list includes VBUS, IBUS, D+, D-, CC1, CC2, Power (W), Energy (Wh)
  const chs = win.chart.listChannels();
  assert.ok(chs.some((c) => c.id === 'vbus' && c.visible));
  assert.ok(chs.some((c) => c.id === 'ibus' && c.visible));
  assert.ok(chs.some((c) => c.id === 'dp' && !c.visible));
  assert.ok(chs.some((c) => c.id === 'power_calc'));
  assert.ok(chs.some((c) => c.id === 'energy_wh'));

  // Quick-toggle channel 3 (D+) and Power/Energy via 1..9
  const dpIdx = chs.findIndex((c) => c.id === 'dp') + 1;
  el.dispatch('keydown', { key: String(dpIdx), code: `Digit${dpIdx}` });
  assert.equal(win.chart.isChannelVisible('dp'), true, 'digit key toggles D+ on');

  const pwrIdx = chs.findIndex((c) => c.id === 'power_calc') + 1;
  el.dispatch('keydown', { key: String(pwrIdx), code: `Digit${pwrIdx}` });
  assert.equal(win.chart.includeComputedPower, true, 'digit key enables Computed Power (W)');

  // 'y' opens Y-Axis Channels picker in app.popover
  el.dispatch('keydown', { key: 'y', code: 'KeyY' });
  assert.equal(getPopover().isOpen, true);
  assert.equal(getPopover().paneId, `${WIN_IDS.GRAPH}-chpicker`);
  assert.equal(app.popover.handleKey({ key: 'Escape', code: 'Escape' }), true);
  assert.equal(getPopover().isOpen, false);

  // '+' / '-' zoom, '[' / ']' pan with unlock & edge re-lock, 'f' follow live, '0' reset Y
  const span0 = win.chart.windowSeconds;
  el.dispatch('keydown', { key: '+', code: 'Equal', shiftKey: true });
  assert.ok(win.chart.windowSeconds < span0);
  el.dispatch('keydown', { key: '[', code: 'BracketLeft' });
  assert.equal(win.chart.live, false);
  el.dispatch('keydown', { key: 'f', code: 'KeyF' });
  assert.equal(win.chart.live, true);

  win.chart.setAxisLimit('volt', { mode: 'manual', min: 0, max: 3 });
  assert.equal(win.chart.hasCustomLimits(), true);
  el.dispatch('keydown', { key: '0', code: 'Digit0' });
  assert.equal(win.chart.hasCustomLimits(), false);

  // Active plot mode switches hints dynamically
  const ctl = listRegs.get(win._plotArea);
  ctl.enter();
  const activeHints = hints.get(WIN_IDS.GRAPH)();
  assert.ok(activeHints.some((h) => h.keys.includes('Esc')), 'active hints mention Esc exit');
  ctl.key({ key: 'Escape', code: 'Escape' });

  win.dispose();
  assert.equal(hints.has(WIN_IDS.GRAPH), false, 'Graph hints unregistered on dispose');
  assert.equal(listRegs.has(win._plotArea), false, 'Graph plot unregistered from nav on dispose');

  // LazyGraphWindow forwards attachKeys once loaded
  const lazyEl = document.createElement('div');
  const lazy = new LazyGraphWindow(lazyEl, store);
  lazy.attachKeys(app.keys);
  await lazy._ensureLoaded();
  assert.ok(lazy._real && listRegs.has(lazy._real._plotArea));
  lazy.dispose();
  store.dispose();
});

test('all USB Meter suite windows (Hub, Readout, PD, Trigger, Flasher) register contextual hints, keep rows keyboard-reachable, and clean up on dispose', () => {
  installTestDom();
  const { app, hints, listRegs } = makeMockApp();
  const store = new UsbMeterStore(app);
  seedKm003cMeter(store);

  const hubEl = document.createElement('div');
  const roEl = document.createElement('div');
  const pdEl = document.createElement('div');
  const trigEl = document.createElement('div');
  const flashEl = document.createElement('div');
  for (const e of [hubEl, roEl, pdEl, trigEl, flashEl]) document.body.appendChild(e);

  const hub = new UsbMeterHubWindow(hubEl, store);
  const ro = new UsbMeterReadoutWindow(roEl, store);
  const pd = new UsbMeterPdWindow(pdEl, store);
  const trig = new UsbMeterTriggerWindow(trigEl, store);
  const flash = new UsbMeterFlasherWindow(flashEl, store);

  pd.attachKeys(app.keys);
  hub.onShow();
  hub.render();
  ro.onShow();
  pd.onShow();
  trig.onShow();
  trig.render();
  flash.onShow();
  flash.render();

  // Every window registered its hints
  for (const id of [WIN_IDS.HUB, WIN_IDS.READOUT, WIN_IDS.PD, WIN_IDS.TRIGGER, WIN_IDS.FLASHER]) {
    assert.equal(hints.has(id), true, `hints registered for ${id}`);
  }

  // Hub meter rows are keyboard-focusable and preserve focus across re-render
  const meterRow = hubEl.querySelector('[data-meter-id]');
  assert.ok(meterRow, 'hub renders meter row');
  assert.equal(meterRow.tabIndex, 0);
  meterRow.focus();
  assert.equal(document.activeElement, meterRow);
  hub._dirty = true;
  hub.render();
  assert.equal(document.activeElement?.dataset?.meterId, meterRow.dataset.meterId, 'hub preserves meter row focus across re-render');

  // PD window dynamic hints switch on table active mode and register/unregister nav list
  assert.equal(listRegs.has(pd._wrap), true);
  assert.ok(hints.get(WIN_IDS.PD)().some((h) => h.keys === '/'));
  pd._wrap.setAttribute('data-nav-active', '');
  assert.ok(hints.get(WIN_IDS.PD)().some((h) => h.keys === 'Esc'));

  // Flasher toggles update aria-expanded
  flash._setLogOpen(true);
  assert.equal(flash._logToggle.getAttribute('aria-expanded'), 'true');
  flash._setLogOpen(false);
  assert.equal(flash._logToggle.getAttribute('aria-expanded'), 'false');

  // Dispose cleans up every hint and nav registration
  hub.dispose();
  ro.dispose();
  pd.dispose();
  trig.dispose();
  flash.dispose();

  for (const id of [WIN_IDS.HUB, WIN_IDS.READOUT, WIN_IDS.PD, WIN_IDS.TRIGGER, WIN_IDS.FLASHER]) {
    assert.equal(hints.has(id), false, `hints unregistered on dispose for ${id}`);
  }
  assert.equal(listRegs.has(pd._wrap), false);
  store.dispose();
});

test('web_lite modules (adv, km001, km003c) register hints with cleanup and support graph keyboard nav + Y channels', () => {
  installTestDom();
  const { app, hints, listRegs } = makeMockApp();

  adv.register(app);
  const advEl = document.createElement('div');
  const advWin = app.windows.get(adv.WIN_ID).factory(advEl);
  assert.equal(hints.has(adv.WIN_ID), true, 'adv registers hints');
  advWin.dispose();
  assert.equal(hints.has(adv.WIN_ID), false, 'adv cleans up hints on dispose');
  adv.unregister(app);

  for (const mod of [km001, km003c]) {
    mod.register(app);
    const el = document.createElement('div');
    document.body.appendChild(el);
    const win = app.windows.get(mod.WIN_ID).factory(el);
    win.attachKeys?.(app.keys);

    assert.equal(hints.has(mod.WIN_ID), true, `${mod.WIN_ID} registers hints`);
    const cw = el.querySelector('[data-k="cw"]');
    assert.ok(cw, `${mod.WIN_ID} has focusable plot container`);
    assert.equal(listRegs.has(cw), true, `${mod.WIN_ID} registers plot with nav`);

    // Zoom with '+' / '-', pan with '[' and follow with 'f', toggle channel with '1', active mode with Space/Esc
    el.dispatch('keydown', { key: '+' });
    assert.equal(win.saveState().winSec, 30, `${mod.WIN_ID} '+' zooms from 60s to 30s`);
    el.dispatch('keydown', { key: '-' });
    assert.equal(win.saveState().winSec, 60, `${mod.WIN_ID} '-' zooms back to 60s`);
    el.dispatch('keydown', { key: '[' });
    assert.equal(win.saveState().paused, true, `${mod.WIN_ID} '[' unlocks live`);
    el.dispatch('keydown', { key: 'f' });
    assert.equal(win.saveState().paused, false, `${mod.WIN_ID} 'f' enables follow live`);

    cw.focus();
    cw.dispatch('keydown', { key: ' ' });
    assert.equal(cw.hasAttribute('data-graph-active'), true, `${mod.WIN_ID} Space enters graph-active`);
    cw.dispatch('keydown', { key: 'Escape' });
    assert.equal(cw.hasAttribute('data-graph-active'), false, `${mod.WIN_ID} Esc exits graph-active`);

    const cbs = el.querySelectorAll('[data-ch]');
    assert.equal(cbs.length, 3);
    assert.equal(cbs[0].checked, true);
    el.dispatch('keydown', { key: '1' });
    assert.equal(cbs[0].checked, false, `${mod.WIN_ID} '1' toggles VBUS channel`);

    mod.unregister(app);
    assert.equal(hints.has(mod.WIN_ID), false, `${mod.WIN_ID} unregisters hints on dispose`);
    assert.equal(listRegs.has(cw), false, `${mod.WIN_ID} unregisters plot on dispose`);
  }
});
