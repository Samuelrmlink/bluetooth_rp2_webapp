import test from 'node:test';
import assert from 'node:assert/strict';

function installMinimalDom() {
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
  const makeEl = (tag = 'div') => {
    const listeners = new Map();
    const classes = new Set();
    const el = Object.assign(new HTMLElementStub(), {
      tagName: tag.toUpperCase(),
      children: [],
      parentNode: null,
      style: {},
      dataset: {},
      attributes: new Map(),
      hidden: false,
      disabled: false,
      checked: false,
      value: '',
      className: '',
      textContent: '',
      _innerHTML: '',
      clientWidth: 800,
      clientHeight: 420,
      offsetWidth: 800,
      offsetHeight: 420,
      scrollHeight: 420,
      scrollTop: 0,
      offsetParent: {},
      classList: {
        add(...c) { c.forEach((x) => classes.add(x)); el.className = [...classes].join(' '); },
        remove(...c) { c.forEach((x) => classes.delete(x)); el.className = [...classes].join(' '); },
        toggle(c, f) {
          const on = f === undefined ? !classes.has(c) : !!f;
          if (on) classes.add(c); else classes.delete(c);
          el.className = [...classes].join(' ');
          return on;
        },
        contains(c) { return classes.has(c); },
      },
      setAttribute(k, v) { el.attributes.set(k, String(v)); },
      getAttribute(k) { return el.attributes.get(k) ?? null; },
      appendChild(child) {
        if (!child) return child;
        child.parentNode = el;
        el.children.push(child);
        return child;
      },
      append(...nodes) { for (const n of nodes) el.appendChild(n); },
      insertBefore(child, ref) {
        child.parentNode = el;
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
      },
      replaceChildren(...nodes) {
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
        const all = el.querySelectorAll(sel);
        return all[0] || null;
      },
      querySelectorAll(sel) {
        const cls = sel.startsWith('.') ? sel.slice(1) : null;
        const out = [];
        const walk = (node) => {
          for (const c of node.children || []) {
            if (cls && (c.classList?.contains(cls) || String(c.className || '').split(/\s+/).includes(cls))) {
              out.push(c);
            }
            walk(c);
          }
        };
        walk(el);
        return out;
      },
      addEventListener(type, fn) {
        if (!listeners.has(type)) listeners.set(type, []);
        listeners.get(type).push(fn);
      },
      removeEventListener(type, fn) {
        const arr = listeners.get(type);
        if (!arr) return;
        const i = arr.indexOf(fn);
        if (i >= 0) arr.splice(i, 1);
      },
      dispatch(type, ev = {}) {
        const event = { type, target: el, preventDefault() {}, stopPropagation() {}, ...ev };
        for (const fn of [...(listeners.get(type) || [])]) fn(event);
      },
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
        // Materialize tagged classes for TimeSeriesGraphView selectors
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

  const doc = {
    body: makeEl('body'),
    head: makeEl('head'),
    documentElement: { clientWidth: 1280, clientHeight: 800 },
    createElement: (tag) => makeEl(tag),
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
  return { storage };
}

installMinimalDom();
const {
  LockStepChartGroup,
  classifyTouchGesture,
  computePinchRange,
  resolveAxisYRange,
  detectOffscreenClipping,
  persistPlotRatios,
  loadPlotRatios,
} = await import('../src/chart.js');
const { TimeSeriesGraphView } = await import('../src/shell.js');
const { LiveRingDataSource } = await import('../src/datasource.js');
const {
  defaultRamLimitBytes,
  MOBILE_RAM_LIMIT_BYTES,
  DESKTOP_RAM_LIMIT_BYTES,
} = await import('../src/log/histstore.js');

test('LockStepChartGroup: 3 stacked plots, dual left/right Y-axes, lock-step sync, live-lock toggle & divider persistence', async () => {
  const { storage } = installMinimalDom();
  const ds = new LiveRingDataSource({ columns: [{ id: 'v' }, { id: 'i' }, { id: 't' }] });
  const t0 = 1_000_000;
  for (let s = 0; s <= 30; s++) {
    ds.push(t0 + s * 1_000_000, [5.0 + s * 0.1, 1.0 + s * 0.05, 25 + s * 0.5]);
  }

  const liveLog = [];
  const plotEl = document.createElement('div');
  const inspectEl = document.createElement('div');
  const chart = new LockStepChartGroup(plotEl, {
    inspectBarEl: inspectEl,
    dataSource: ds,
    onLiveChange: (v) => liveLog.push(v),
    config: {
      plots: [
        {
          id: 'vt',
          label: 'Voltage & Temp',
          axes: [
            { id: 'v', side: 'left', unit: 'V', decimals: 3 },
            { id: 't', side: 'right', unit: '°C', decimals: 1 },
          ],
        },
        { id: 'curr', label: 'Current', unit: 'A' },
        { id: 'pwr', label: 'Power', unit: 'W' },
      ],
      series: [
        { id: 'vbus', plotId: 'vt', axisId: 'v', colIdx: 0, label: 'VBUS' },
        { id: 'temp', plotId: 'vt', axisId: 't', colIdx: 2, label: 'Temp' },
        { id: 'ibus', plotId: 'curr', colIdx: 1, label: 'IBUS' },
        { id: 'power', plotId: 'pwr', label: 'Power', derive: (s) => s.get('vbus') * s.get('ibus') },
      ],
      timeline: { defaultWindowSec: 10, liveLock: true, allowUnlockOnPan: true, persistKey: 'unit-3plot' },
    },
  });

  assert.equal(chart.subplots.length, 3);
  assert.equal(chart.subplots[0].axes.length, 2, 'plot 0 has dual left/right Y axes');
  assert.equal(chart.subplots[0].axes[0].scaleKey, 'y');
  assert.equal(chart.subplots[0].axes[1].scaleKey, 'y_t');

  // Render live-locked at [20..30s]
  chart.update({ force: true });
  await Promise.resolve();
  assert.equal(chart.xMax, 30);
  assert.equal(chart.xMin, 20);
  // Every subplot shares exact lock-step X scale
  for (const sub of chart.subplots) {
    assert.equal(sub.chart.scales.x.min, 20);
    assert.equal(sub.chart.scales.x.max, 30);
  }

  // Independent manual Y limits on left vs right axis of plot 0 + offscreen clipping
  assert.equal(chart.setAxisLimit('vt:v', { mode: 'manual', min: 5.0, max: 6.0 }), true);
  assert.equal(chart.setAxisLimit('vt:t', { mode: 'manual', min: 20, max: 50 }), true);
  chart.update({ force: true });
  assert.deepEqual(chart.subplots[0].axes[0].yRange, [5.0, 6.0]);
  assert.deepEqual(chart.subplots[0].axes[1].yRange, [20, 50]);
  assert.ok(chart.subplots[0].offscreen.some((o) => o.s.id === 'vbus' && o.over), 'VBUS clipping above 6.0V detected');

  // Wheel zoom in live-lock mode keeps right edge pinned at 30s
  chart._zoomAround(25, 0.5);
  assert.equal(chart.live, true);
  assert.equal(chart.xMax, 30);
  assert.equal(chart.xMin, 25);

  // Pan unlocks live-lock when allowUnlockOnPan is true
  chart._panBy(-5);
  assert.equal(chart.live, false);
  assert.deepEqual(liveLog, [false]);
  assert.equal(chart.xMin, 20);
  assert.equal(chart.xMax, 25);

  // Re-locking live mode snaps back to live tail
  chart.setLiveLock(true);
  assert.equal(chart.live, true);
  assert.deepEqual(liveLog, [false, true]);

  // Divider ratios persist & reload cleanly
  chart.setPlotRatios({ vt: 2.0, curr: 1.0, pwr: 0.75 });
  assert.ok(storage.has('tsgraph.ratios.unit-3plot'));
  const loaded = loadPlotRatios('unit-3plot');
  assert.equal(loaded.vt, 2);
  assert.equal(loaded.pwr, 0.75);
  assert.equal(persistPlotRatios('unit-extra', { a: 1, b: 2 }), true);

  // Mobile tap inspection header bar pins without tooltip overlap & dismisses cleanly
  await Promise.resolve();
  const pinned = chart.pinInspectAtClientX(chart.subplots[0], 300);
  assert.ok(pinned && Number.isFinite(pinned.tSec), 'tap pinned inspection timestamp');
  assert.equal(inspectEl.hidden, false, 'mobile inspect header bar visible');
  chart.clearPinnedInspect();
  assert.equal(inspectEl.hidden, true, 'mobile inspect header bar dismissed');

  // Dynamic addPlot & removePlot
  chart.addPlot({ id: 'extra', label: 'Extra', unit: 'Hz' });
  assert.equal(chart.subplots.length, 4);
  chart.removePlot('extra');
  assert.equal(chart.subplots.length, 3);

  chart.destroy();
});

test('mobile helpers: gesture disambiguation, pinch math, offscreen clipping, mobile RAM budget, TimeSeriesGraphView save/restore', () => {
  installMinimalDom();

  // Gesture disambiguation
  assert.equal(classifyTouchGesture(2, 2, 1, { canScrollY: true }), 'undecided');
  assert.equal(classifyTouchGesture(20, 4, 1, { canScrollY: true }), 'pan');
  assert.equal(classifyTouchGesture(4, 24, 1, { canScrollY: true }), 'scroll');
  assert.equal(classifyTouchGesture(4, 24, 1, { canScrollY: false }), 'pan');
  assert.equal(classifyTouchGesture(1, 1, 2, { canScrollY: true }), 'pinch');

  // Mobile vs desktop LRU RAM caps
  assert.equal(defaultRamLimitBytes(true), MOBILE_RAM_LIMIT_BYTES);
  assert.equal(MOBILE_RAM_LIMIT_BYTES, 10 * 1024 * 1024);
  assert.equal(defaultRamLimitBytes(false), DESKTOP_RAM_LIMIT_BYTES);
  assert.equal(DESKTOP_RAM_LIMIT_BYTES, 32 * 1024 * 1024);

  // Pinch & Y-range & offscreen helpers
  const p = computePinchRange({ xMin: 0, xMax: 20, live: false, prevMidFrac: 0.5, curMidFrac: 0.5, prevDist: 100, curDist: 200 });
  assert.equal(p.spanSeconds, 10);
  assert.equal(p.xMin, 5);
  assert.equal(p.xMax, 15);
  assert.deepEqual(resolveAxisYRange({ mode: 'manual', min: 1, max: 9 }, 0, 20), [1, 9]);
  const clip = detectOffscreenClipping([0, 1, 2], [2, 12, -3], 0, 10);
  assert.equal(clip.over.peak, 12);
  assert.equal(clip.under.trough, -3);

  // TimeSeriesGraphView imperative API & save/restore round-trip
  const host = document.createElement('div');
  const ds = new LiveRingDataSource({ columns: [{ id: 'a' }, { id: 'b' }] });
  ds.push(1_000_000, [3.3, 0.5]);
  ds.push(2_000_000, [3.4, 0.6]);

  const view = new TimeSeriesGraphView(host, {
    plots: [{ id: 'p1', label: 'P1', unit: 'V' }],
    series: [{ id: 'a', plotId: 'p1', colIdx: 0, label: 'A' }],
    timeline: { liveLock: true, defaultWindowSec: 10 },
  }, ds);

  view.addPlot({ id: 'p2', label: 'P2', unit: 'A' });
  view.addSeries({ id: 'b', plotId: 'p2', colIdx: 1, label: 'B' });
  view.setAxisLimit('p1', { mode: 'manual', min: 0, max: 5 });
  view.setLiveLock(false);
  view.setViewRange(0, 5);

  const snap = view.saveState();
  assert.equal(snap.liveLock, false);
  assert.equal(snap.xMin, 0);
  assert.equal(snap.xMax, 5);
  assert.deepEqual(snap.limits.p1, { mode: 'manual', min: 0, max: 5 });

  view.setLiveLock(true);
  view.resetAllAxisLimits();
  view.restoreState(snap);
  assert.equal(view.chart.live, false);
  assert.deepEqual(view.chart.getAxisLimit('p1'), { mode: 'manual', min: 0, max: 5 });

  view.dispose();
});
