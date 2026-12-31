import test from 'node:test';
import assert from 'node:assert/strict';

function installKeyboardDom() {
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
    fillText() {}, strokeText() {},
    measureText: (s) => ({ width: String(s || '').length * 7 }),
    createPattern: () => ({}),
  });

  const HTMLElementStub = class HTMLElement {};
  globalThis.HTMLElement = HTMLElementStub;

  const docListeners = new Map();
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
      blur() {
        if (activeElement === el) {
          activeElement = doc.body;
          el.dispatch('focusout', { relatedTarget: doc.body });
          el.dispatch('blur', { relatedTarget: doc.body });
        }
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
        return child;
      },
      append(...nodes) { for (const n of nodes) el.appendChild(n); },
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
        for (const n of nodes) el.appendChild(n);
      },
      contains(target) {
        if (target === el) return true;
        return el.children.some((c) => c.contains?.(target));
      },
      closest(sel) {
        const cls = sel.startsWith('.') ? sel.slice(1) : null;
        let cur = el;
        while (cur) {
          if (cls && (cur.classList?.contains(cls) || String(cur.className || '').split(/\s+/).includes(cls))) return cur;
          cur = cur.parentNode;
        }
        return null;
      },
      querySelector(sel) {
        return el.querySelectorAll(sel)[0] || null;
      },
      querySelectorAll(sel) {
        const out = [];
        const matchNode = (node) => {
          if (sel.startsWith('.')) {
            const cls = sel.slice(1);
            return node.classList?.contains(cls) || String(node.className || '').split(/\s+/).includes(cls);
          }
          if (sel === 'input[type="checkbox"]') {
            return node.tagName === 'INPUT' && node.type === 'checkbox';
          }
          const attrM = sel.match(/^\[([^=\]]+)(?:="([^"]*)")?\]$/);
          if (attrM) {
            const [, k, v] = attrM;
            const dk = k.startsWith('data-') ? k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()) : null;
            const val = node.attributes?.get(k) ?? (dk ? node.dataset?.[dk] : undefined);
            return v === undefined ? val !== undefined : String(val) === v;
          }
          return String(node.tagName || '').toLowerCase() === sel.toLowerCase();
        };
        const walk = (node) => {
          for (const c of node.children || []) {
            if (matchNode(c)) out.push(c);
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
        const re = /class="([^"]+)"/g;
        let m;
        while ((m = re.exec(el._innerHTML)) !== null) {
          const child = makeEl('div');
          for (const c of m[1].split(/\s+/)) if (c) child.classList.add(c);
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
    createTextNode: (t) => ({ nodeType: 3, textContent: String(t || '') }),
    createDocumentFragment: () => makeEl('fragment'),
    getElementById: () => null,
    addEventListener(type, fn, opts) {
      if (!docListeners.has(type)) docListeners.set(type, []);
      docListeners.get(type).push(fn);
      if (opts && typeof opts === 'object' && opts.signal) {
        opts.signal.addEventListener('abort', () => doc.removeEventListener(type, fn), { once: true });
      }
    },
    removeEventListener(type, fn) {
      const arr = docListeners.get(type);
      if (!arr) return;
      const i = arr.indexOf(fn);
      if (i >= 0) arr.splice(i, 1);
    },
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

installKeyboardDom();
const {
  LockStepChartGroup,
  TimeSeriesGraphView,
  LiveRingDataSource,
  GraphKeyboard,
  attachGraphKeyboard,
  openChannelPicker,
  standardGraphHints,
} = await import('../src/index.js');

function makeKeyEv(key, { code = '', shiftKey = false, altKey = false, ctrlKey = false, metaKey = false } = {}) {
  return { key, code: code || key, shiftKey, altKey, ctrlKey, metaKey };
}

function makeTestChart() {
  const ds = new LiveRingDataSource({ columns: [{ id: 'vbus' }, { id: 'ibus' }, { id: 'dp' }, { id: 'dm' }] });
  const t0 = 1_000_000;
  for (let s = 0; s <= 40; s++) {
    ds.push(t0 + s * 1_000_000, [5 + s * 0.05, 1 + s * 0.02, 0.6, 0.6]);
  }
  const scope = document.createElement('div');
  const plot = document.createElement('div');
  scope.appendChild(plot);
  document.body.appendChild(scope);

  const liveLog = [];
  const chart = new LockStepChartGroup(plot, {
    dataSource: ds,
    onLiveChange: (v) => liveLog.push(v),
    config: {
      plots: [
        { id: 'volt', label: 'Voltage', unit: 'V' },
        { id: 'curr', label: 'Current', unit: 'A' },
      ],
      series: [
        { id: 'vbus', plotId: 'volt', colIdx: 0, label: 'VBUS', color: '#4fd07f', defaultOn: true },
        { id: 'ibus', plotId: 'curr', colIdx: 1, label: 'IBUS', color: '#e0625e', defaultOn: true },
        { id: 'dp', plotId: 'volt', colIdx: 2, label: 'D+', color: '#3f95e0', defaultOn: false },
        { id: 'dm', plotId: 'volt', colIdx: 3, label: 'D-', color: '#f59e0b', defaultOn: false },
      ],
      timeline: { defaultWindowSec: 10, liveLock: true, allowUnlockOnPan: true },
    },
  });
  chart.update({ force: true });
  return { scope, plot, chart, ds, liveLog };
}

test('tsgraph keyboard navigation: zoom +/-, pan [/] with auto-unlock & edge re-lock, active plot hjkl/arrows + Shift, f follow live, 0/r reset Y, Esc exit', () => {
  installKeyboardDom();
  const { scope, plot, chart, liveLog } = makeTestChart();
  const activeChanges = [];
  let resets = 0;

  const kbd = attachGraphKeyboard(chart, {
    scopeEl: scope,
    plotEl: plot,
    onActiveChange: (v) => activeChanges.push(v),
    onLimitsReset: () => { resets++; },
  });

  // Plot container is keyboard-focusable with role="application" and aria-label
  assert.equal(plot.getAttribute('tabindex'), '0');
  assert.equal(plot.getAttribute('role'), 'application');
  assert.ok(plot.getAttribute('aria-label'));

  // Initial live window is [30..40] (span 10s)
  assert.equal(chart.live, true);
  assert.equal(chart.xMin, 30);
  assert.equal(chart.xMax, 40);

  // '+' / '=' / NumpadAdd zooms in (narrows time window, stays live)
  const w0 = chart.windowSeconds;
  scope.dispatch('keydown', makeKeyEv('+', { code: 'Equal', shiftKey: true }));
  assert.ok(chart.windowSeconds < w0, '+ zooms in');
  assert.equal(chart.live, true);

  const w1 = chart.windowSeconds;
  scope.dispatch('keydown', makeKeyEv('=', { code: 'NumpadAdd' }));
  assert.ok(chart.windowSeconds < w1, 'NumpadAdd zooms in');

  // '-' / NumpadSubtract zooms out (widens time window)
  const w2 = chart.windowSeconds;
  scope.dispatch('keydown', makeKeyEv('-', { code: 'Minus' }));
  assert.ok(chart.windowSeconds > w2, '- zooms out');

  const w3 = chart.windowSeconds;
  scope.dispatch('keydown', makeKeyEv('-', { code: 'NumpadSubtract' }));
  assert.ok(chart.windowSeconds > w3, 'NumpadSubtract zooms out');
  assert.ok(Math.abs(chart.windowSeconds - 10) < 0.01, 'symmetric zoom in/out returns near 10s');

  // '[' pans left and unlocks Follow Live
  scope.dispatch('keydown', makeKeyEv('[', { code: 'BracketLeft' }));
  assert.equal(chart.live, false, 'pan left unlocks Follow Live');
  assert.ok(chart.xMax < 40, 'xMax shifted left');
  const pannedMax1 = chart.xMax;

  // Pan left again -> stays unlocked
  scope.dispatch('keydown', makeKeyEv('[', { code: 'BracketLeft' }));
  assert.ok(chart.xMax < pannedMax1);
  assert.equal(chart.live, false);

  // ']' pans right once -> still before live edge, stays unlocked
  scope.dispatch('keydown', makeKeyEv(']', { code: 'BracketRight' }));
  assert.equal(chart.live, false);

  // ']' pans right again -> reaches live edge (40s) and automatically re-locks Follow Live!
  scope.dispatch('keydown', makeKeyEv(']', { code: 'BracketRight' }));
  assert.equal(chart.live, true, 'pan right to live edge re-locks Follow Live');
  assert.ok(Math.abs(chart.xMax - 40) < 1e-4);

  // Interactive plot viewport mode: Space/Enter toggles [data-graph-active]
  plot.focus();
  assert.equal(kbd.isActive, false);
  plot.dispatch('keydown', makeKeyEv(' ', { code: 'Space' }));
  assert.equal(kbd.isActive, true);
  assert.equal(plot.hasAttribute('data-graph-active'), true);
  assert.deepEqual(activeChanges, [true]);

  // Inside [data-graph-active]: h / ArrowLeft pans left (20%), Shift+h pans fast (50%)
  const spanNow = chart.xMax - chart.xMin;
  plot.dispatch('keydown', makeKeyEv('h', { code: 'KeyH' }));
  assert.equal(chart.live, false);
  const afterSmallPan = chart.xMax;
  assert.ok(Math.abs((40 - afterSmallPan) - spanNow * 0.2) < 0.05, 'h pans 20% left');

  plot.dispatch('keydown', makeKeyEv('ArrowLeft', { code: 'ArrowLeft', shiftKey: true }));
  assert.ok(Math.abs((afterSmallPan - chart.xMax) - spanNow * 0.5) < 0.05, 'Shift+ArrowLeft pans 50% left');

  // l / ArrowRight pans right (Shift+l fast 50%)
  const beforeRight = chart.xMax;
  plot.dispatch('keydown', makeKeyEv('l', { code: 'KeyL', shiftKey: true }));
  assert.ok(Math.abs((chart.xMax - beforeRight) - spanNow * 0.5) < 0.05, 'Shift+l pans 50% right');

  // k / ArrowUp zooms in, j / ArrowDown zooms out inside [data-graph-active]
  const sBeforeK = chart.windowSeconds;
  plot.dispatch('keydown', makeKeyEv('k', { code: 'KeyK' }));
  assert.ok(chart.windowSeconds < sBeforeK, 'k zooms in while active');
  const sBeforeJ = chart.windowSeconds;
  plot.dispatch('keydown', makeKeyEv('ArrowDown', { code: 'ArrowDown' }));
  assert.ok(chart.windowSeconds > sBeforeJ, 'ArrowDown zooms out while active');

  // 'f' and 'End' jump to live edge and enable Follow Live
  assert.equal(chart.live, false);
  plot.dispatch('keydown', makeKeyEv('f', { code: 'KeyF' }));
  assert.equal(chart.live, true, 'f enables Follow Live');
  assert.ok(Math.abs(chart.xMax - 40) < 1e-4);

  plot.dispatch('keydown', makeKeyEv('ArrowLeft', { code: 'ArrowLeft' }));
  assert.equal(chart.live, false);
  plot.dispatch('keydown', makeKeyEv('End', { code: 'End' }));
  assert.equal(chart.live, true, 'End enables Follow Live');

  // '0' and 'r' reset Y-axis auto-fit / clear manual Y locks
  chart.setAxisLimit('volt', { mode: 'manual', min: 1, max: 3 });
  assert.equal(chart.hasCustomLimits(), true);
  plot.dispatch('keydown', makeKeyEv('0', { code: 'Digit0' }));
  assert.equal(chart.hasCustomLimits(), false, '0 clears manual Y limits');
  assert.equal(resets, 1);

  chart.setAxisLimit('curr', { mode: 'lock', min: 0, max: 2 });
  assert.equal(chart.hasCustomLimits(), true);
  plot.dispatch('keydown', makeKeyEv('r', { code: 'KeyR' }));
  assert.equal(chart.hasCustomLimits(), false, 'r clears Y axis locks');
  assert.equal(resets, 2);

  // Escape exits [data-graph-active] back to normal control nav
  plot.dispatch('keydown', makeKeyEv('Escape', { code: 'Escape' }));
  assert.equal(kbd.isActive, false);
  assert.equal(plot.hasAttribute('data-graph-active'), false);
  assert.deepEqual(activeChanges, [true, false]);

  // Typing in text input or pressing Alt/Ctrl modifiers is NOT intercepted
  const input = document.createElement('input');
  input.type = 'number';
  scope.appendChild(input);
  input.focus();
  const evTyping = input.dispatch('keydown', makeKeyEv('0', { code: 'Digit0' }));
  assert.equal(evTyping.defaultPrevented, false, 'text/number inputs ignore graph keys');
  plot.focus();
  const evAlt = plot.dispatch('keydown', makeKeyEv('1', { code: 'Digit1', altKey: true }));
  assert.equal(evAlt.defaultPrevented, false, 'Alt+1 is never intercepted');

  assert.ok(liveLog.length >= 2);
  kbd.dispose();
  chart.destroy();
});

test('tsgraph standardized Y-axis channel add/remove: y picker, j/k/Space/Enter/Esc, 1..9 quick toggles, programmatic API & hints', () => {
  installKeyboardDom();
  const { scope, plot, chart } = makeTestChart();
  const changes = [];

  const kbd = attachGraphKeyboard(chart, {
    scopeEl: scope,
    plotEl: plot,
    onChannelsChange: (ch) => changes.push(ch),
  });

  // Programmatic channel API
  const list0 = kbd.listChannels();
  assert.deepEqual(list0.map((c) => [c.id, c.visible, c.shortcut]), [
    ['vbus', true, '1'],
    ['ibus', true, '2'],
    ['dp', false, '3'],
    ['dm', false, '4'],
  ]);
  assert.equal(chart.setChannelVisible('dp', true), true);
  assert.equal(chart.isSeriesVisible('dp'), true);
  assert.equal(chart.toggleChannel('dp'), false);
  assert.equal(chart.isSeriesVisible('dp'), false);
  assert.equal(chart.toggleChannel('nonexistent'), null);

  // Quick-toggle channels 1..9 directly with digit keys
  plot.focus();
  scope.dispatch('keydown', makeKeyEv('3', { code: 'Digit3' }));
  assert.equal(chart.isSeriesVisible('dp'), true, 'key 3 turns D+ on');
  scope.dispatch('keydown', makeKeyEv('3', { code: 'Digit3' }));
  assert.equal(chart.isSeriesVisible('dp'), false, 'key 3 turns D+ off');

  // 'y' opens standardized keyboard-navigable Y-Axis Channels picker
  scope.dispatch('keydown', makeKeyEv('y', { code: 'KeyY' }));
  assert.equal(kbd.isPickerOpen, true);
  const pickerEl = scope.querySelector('.tsg-ch-picker');
  assert.ok(pickerEl, 'picker mounted');
  const cbs = pickerEl.querySelectorAll('input[type="checkbox"]');
  assert.equal(cbs.length, 4);
  assert.equal(document.activeElement, cbs[0], 'first channel checkbox focused on open');

  // j / ArrowDown moves to next channel; k / ArrowUp moves to previous (wraps)
  pickerEl.dispatch('keydown', makeKeyEv('j', { code: 'KeyJ' }));
  assert.equal(document.activeElement, cbs[1], 'j moves focus to channel 2 (IBUS)');
  pickerEl.dispatch('keydown', makeKeyEv('ArrowDown', { code: 'ArrowDown' }));
  assert.equal(document.activeElement, cbs[2], 'ArrowDown moves focus to channel 3 (D+)');

  // Space toggles channel live WITHOUT closing the picker
  pickerEl.dispatch('keydown', makeKeyEv(' ', { code: 'Space' }));
  assert.equal(kbd.isPickerOpen, true, 'picker stays open after Space toggle');
  assert.equal(chart.isSeriesVisible('dp'), true, 'D+ toggled on live');
  assert.equal(cbs[2].checked, true);

  // Enter toggles channel live WITHOUT closing the picker
  pickerEl.dispatch('keydown', makeKeyEv('Enter', { code: 'Enter' }));
  assert.equal(kbd.isPickerOpen, true, 'picker stays open after Enter toggle');
  assert.equal(chart.isSeriesVisible('dp'), false, 'D+ toggled off live');
  assert.equal(cbs[2].checked, false);

  // k moves back up to IBUS, 4 quick-toggles D- inside picker
  pickerEl.dispatch('keydown', makeKeyEv('k', { code: 'KeyK' }));
  assert.equal(document.activeElement, cbs[1]);
  pickerEl.dispatch('keydown', makeKeyEv('4', { code: 'Digit4' }));
  assert.equal(chart.isSeriesVisible('dm'), true, '4 toggles D- inside picker');

  // Escape closes picker and returns focus to plot
  pickerEl.dispatch('keydown', makeKeyEv('Escape', { code: 'Escape' }));
  assert.equal(kbd.isPickerOpen, false, 'Escape closes channel picker');
  assert.equal(document.activeElement, plot, 'focus returned to plot on Escape');

  // standardGraphHints() returns concise contextual entries for both modes
  const normalHints = standardGraphHints({ active: false });
  const activeHints = standardGraphHints({ active: true });
  assert.ok(normalHints.some((h) => h.keys.includes('y')));
  assert.ok(normalHints.some((h) => h.keys.includes('+')));
  assert.ok(activeHints.some((h) => h.keys.includes('Esc')));
  assert.ok(activeHints.some((h) => h.keys.includes('H/L')));

  // BTGW popoverHost integration + attachKeys integration
  let hostOpened = null;
  let hostKeyFn = null;
  const mockPopoverHost = {
    isOpen: false,
    paneId: '',
    open(anchor, content, paneId, opts) {
      this.isOpen = true;
      this.paneId = paneId;
      hostOpened = { anchor, content, paneId, title: opts.title };
      hostKeyFn = opts.onKey;
      this._onClose = opts.onClose;
    },
    close() {
      this.isOpen = false;
      this.paneId = '';
      this._onClose?.();
    },
  };
  const picker2 = openChannelPicker(chart, {
    anchor: plot,
    plotEl: plot,
    popoverHost: mockPopoverHost,
    paneId: 'test-y-pop',
  });
  assert.equal(mockPopoverHost.isOpen, true);
  assert.equal(hostOpened.paneId, 'test-y-pop');
  assert.equal(typeof hostKeyFn, 'function');
  hostKeyFn(makeKeyEv('Escape', { code: 'Escape' }));
  assert.equal(mockPopoverHost.isOpen, false);
  assert.equal(picker2.isOpen, false);

  // attachKeys registers plot with BTGW nav.registerList & unregisters on dispose
  let regCtl = null;
  let unregEl = null;
  const mockKeys = {
    nav: {
      registerList(el, ctl) { regCtl = { el, ctl }; },
      unregisterList(el) { unregEl = el; },
    },
  };
  kbd.attachKeys(mockKeys);
  assert.equal(regCtl.el, plot);
  assert.equal(regCtl.ctl.count(), 1);
  regCtl.ctl.enter();
  assert.equal(kbd.isActive, true);
  assert.equal(regCtl.ctl.key(makeKeyEv('Escape', { code: 'Escape' })), true);
  assert.equal(kbd.isActive, false);

  kbd.dispose();
  assert.equal(unregEl, plot);
  assert.ok(changes.length >= 4);
  chart.destroy();
});

test('TimeSeriesGraphView exposes listChannels/setChannelVisible/toggleChannel/openChannelPicker and integrates GraphKeyboard', () => {
  installKeyboardDom();
  const host = document.createElement('div');
  document.body.appendChild(host);
  const ds = new LiveRingDataSource({ columns: [{ id: 'v' }, { id: 'i' }] });
  ds.push(1_000_000, [5.0, 1.0]);
  ds.push(2_000_000, [5.1, 1.1]);

  const view = new TimeSeriesGraphView(host, {
    plots: [{ id: 'p1', label: 'P1', unit: 'V' }],
    series: [
      { id: 'v', plotId: 'p1', colIdx: 0, label: 'VBUS', defaultOn: true },
      { id: 'i', plotId: 'p1', colIdx: 1, label: 'IBUS', defaultOn: false },
    ],
    timeline: { liveLock: true, defaultWindowSec: 10 },
  }, ds);

  assert.ok(view.keyboard instanceof GraphKeyboard);
  assert.equal(view.listChannels().length, 2);
  assert.equal(view.toggleChannel('i'), true);
  assert.equal(view.chart.isSeriesVisible('i'), true);
  assert.equal(view.setChannelVisible('i', false), false);

  const picker = view.openChannelPicker();
  assert.ok(picker && picker.isOpen);
  picker.close();
  assert.equal(picker.isOpen, false);

  view.dispose();
});

test('panFraction right (l / ]) pans incrementally in history instead of jumping to the live end', () => {
  installKeyboardDom();
  const scope = document.createElement('div');
  const plot = document.createElement('div');
  scope.appendChild(plot);
  document.body.appendChild(scope);

  // Build 100 s of data (t = 1..101 s => relative x = 0..100 s) with a 10 s window (initially 90..100 s).
  const ds = new LiveRingDataSource({ columns: [{ id: 'v' }] });
  for (let s = 0; s <= 100; s++) ds.push((1 + s) * 1_000_000, [5.0 + 0.01 * s]);

  const chart = new LockStepChartGroup(plot, {
    dataSource: ds,
    config: {
      plots: [{ id: 'p1', label: 'P1', unit: 'V' }],
      series: [{ id: 'v', plotId: 'p1', colIdx: 0, label: 'VBUS' }],
      timeline: { liveLock: true, defaultWindowSec: 10 },
    },
  });
  chart.update({ force: true });
  assert.equal(chart.live, true);
  assert.ok(Math.abs(chart.xMax - 100) < 1e-6);

  const kbd = attachGraphKeyboard(chart, { scopeEl: scope, plotEl: plot });
  plot.focus();
  plot.dispatch('keydown', makeKeyEv(' ', { code: 'Space' }));
  assert.equal(kbd.isActive, true);

  // Pan left 10 times (10 * 2.0 s = 20 s -> viewing 70..80 s, well behind 100 s live edge).
  // Calling update() after each pan mimics real rendering where _lastSeries.xs only spans [70..80].
  for (let i = 0; i < 10; i++) {
    plot.dispatch('keydown', makeKeyEv('h', { code: 'KeyH' }));
    chart.update({ force: true });
  }
  assert.equal(chart.live, false);
  assert.ok(Math.abs(chart.xMin - 70) < 1e-6 && Math.abs(chart.xMax - 80) < 1e-6, `expected [70,80], got [${chart.xMin},${chart.xMax}]`);
  assert.ok(chart._lastSeries.xs[chart._lastSeries.xs.length - 1] <= 81 + 1e-6, 'rendered xs is clipped near viewport (well below 100s live edge)');
  assert.ok(Math.abs(chart.getLiveEdgeX() - 100) < 1e-6, 'getLiveEdgeX() must still return true live edge 100s');

  // Press 'l' once -> MUST pan right by +2.0 s to [72, 82], NOT jump to [90, 100]!
  plot.dispatch('keydown', makeKeyEv('l', { code: 'KeyL' }));
  chart.update({ force: true });
  assert.equal(chart.live, false, 'single right pan in history must stay unlocked');
  assert.ok(Math.abs(chart.xMin - 72) < 1e-6 && Math.abs(chart.xMax - 82) < 1e-6, `expected [72,82], got [${chart.xMin},${chart.xMax}]`);

  // Press ']' once -> MUST pan right by another +2.0 s to [74, 84]
  scope.dispatch('keydown', makeKeyEv(']', { code: 'BracketRight' }));
  chart.update({ force: true });
  assert.equal(chart.live, false, 'second right pan (]) must stay unlocked');
  assert.ok(Math.abs(chart.xMin - 74) < 1e-6 && Math.abs(chart.xMax - 84) < 1e-6, `expected [74,84], got [${chart.xMin},${chart.xMax}]`);

  // Pressing 'f' explicitly jumps straight to live edge [90, 100]
  scope.dispatch('keydown', makeKeyEv('f', { code: 'KeyF' }));
  assert.equal(chart.live, true);
  assert.ok(Math.abs(chart.xMin - 90) < 1e-6 && Math.abs(chart.xMax - 100) < 1e-6);

  // Pan left once to [88, 98], then pan right once -> reaches 100 s live edge and re-locks cleanly
  scope.dispatch('keydown', makeKeyEv('[', { code: 'BracketLeft' }));
  chart.update({ force: true });
  assert.equal(chart.live, false);
  scope.dispatch('keydown', makeKeyEv(']', { code: 'BracketRight' }));
  assert.equal(chart.live, true, 'panning right onto live edge re-locks live');
  assert.ok(Math.abs(chart.xMax - 100) < 1e-6);

  // Historical / non-live mode (canFollowLive: false): panning right past end never enables live lock
  chart.setLiveLock(false);
  chart.panFraction(0.25, { canFollowLive: false });
  assert.equal(chart.live, false, 'non-live historical capture never re-locks live on right pan');

  kbd.dispose();
  chart.destroy();
});
