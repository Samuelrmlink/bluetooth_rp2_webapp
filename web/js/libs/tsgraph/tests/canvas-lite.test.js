import test from 'node:test';
import assert from 'node:assert/strict';

import {
  CanvasPlot,
  generateLinearTicks,
  generateTimeTicks,
  formatLinearTick,
  formatElapsedTick,
  formatWallClockTick,
  nearestIndex,
  lowerBoundX,
} from '../src/canvas-plot.js';
import { LockStepChartGroup } from '../src/chart-lite.js';
import { LiveRingDataSource, MemoryDataSource } from '../src/datasource-lite.js';
import { TSGRAPH_CSS } from '../src/styles.js';
import { buildSeries } from '../src/log/view.js';
import {
  buildUsbMeterGraphConfig,
  AdaptiveChartGroup,
} from '../../../../../pex/modules/drivers/usb_meter/web/src/chart.js';
import { defaultChannels } from '../../../../../pex/modules/drivers/usb_meter/web/src/protocol.js';
import { AdcRing } from '../../../../../pex/modules/drivers/usb_meter/web/src/ring.js';
import { UsbMeterStore } from '../../../../../pex/modules/drivers/usb_meter/web/src/state.js';

function createMockCanvasEnv() {
  const ctxOps = [];
  const makeCtx = () => {
    const state = { strokeStyle: '', fillStyle: '', lineWidth: 1, globalAlpha: 1, font: '', textAlign: '', textBaseline: '' };
    return new Proxy(state, {
      get(target, prop) {
        if (prop in target) return target[prop];
        if (prop === 'measureText') return (s) => ({ width: String(s).length * 7 });
        return (...args) => {
          ctxOps.push({ op: String(prop), args, strokeStyle: target.strokeStyle, fillStyle: target.fillStyle, alpha: target.globalAlpha });
        };
      },
      set(target, prop, value) {
        target[prop] = value;
        return true;
      },
    });
  };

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
      this.clientWidth = 720;
      this.clientHeight = 260;
      this.scrollHeight = 260;
      this.scrollTop = 0;
      this.offsetParent = {};
      this._listeners = new Map();
      this._ctx = tag === 'canvas' ? makeCtx() : null;
    }
    appendChild(c) { if (c && typeof c === 'object') { c.parentNode = this; this.children.push(c); } return c; }
    append(...nodes) { nodes.forEach((n) => this.appendChild(n)); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } }
    remove() { this.parentNode?.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; nodes.forEach((n) => this.appendChild(n)); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    addEventListener(ev, fn) { if (!this._listeners.has(ev)) this._listeners.set(ev, new Set()); this._listeners.get(ev).add(fn); }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    dispatch(ev, payload = {}) {
      const e = { type: ev, target: this, preventDefault() {}, ...payload };
      for (const fn of [...(this._listeners.get(ev) || [])]) fn(e);
    }
    querySelectorAll(sel) {
      const out = [];
      const cls = sel.startsWith('.') ? sel.slice(1) : null;
      const walk = (n) => {
        for (const c of n.children || []) {
          if (cls && String(c.className || '').split(/\s+/).includes(cls)) out.push(c);
          walk(c);
        }
      };
      walk(this);
      return out;
    }
    closest(sel) {
      const cls = sel.startsWith('.') ? sel.slice(1) : null;
      let cur = this;
      while (cur) {
        if (cls && String(cur.className || '').split(/\s+/).includes(cls)) return cur;
        cur = cur.parentNode;
      }
      return null;
    }
    getBoundingClientRect() { return { left: 0, top: 0, width: this.clientWidth, height: this.clientHeight, right: this.clientWidth, bottom: this.clientHeight }; }
    getContext() { return this._ctx; }
  }

  const winListeners = new Map();
  const body = new MockEl('body');
  const head = new MockEl('head');
  const docEl = new MockEl('html');
  docEl.clientWidth = 1280;
  docEl.clientHeight = 800;

  globalThis.document = {
    head,
    body,
    documentElement: docEl,
    createElement: (tag) => new MockEl(tag),
    createTextNode: (t) => ({ nodeType: 3, textContent: String(t) }),
    getElementById: () => null,
  };
  globalThis.window = {
    devicePixelRatio: 2,
    scrollX: 0,
    scrollY: 0,
    matchMedia: () => ({ matches: false }),
    addEventListener(ev, fn) { if (!winListeners.has(ev)) winListeners.set(ev, new Set()); winListeners.get(ev).add(fn); },
    removeEventListener(ev, fn) { winListeners.get(ev)?.delete(fn); },
    dispatch(ev, payload = {}) {
      const e = { type: ev, preventDefault() {}, ...payload };
      for (const fn of [...(winListeners.get(ev) || [])]) fn(e);
    },
  };
  return { MockEl, ctxOps, win: globalThis.window };
}

test('CanvasPlot: tick generation, coordinate round-trips, multi-left & right Y-axes, gaps, decimation, and crosshair sync', () => {
  const { MockEl, ctxOps } = createMockCanvasEnv();

  // 1. Tick generators & formatters
  const lin = generateLinearTicks(0, 20, 5);
  assert.ok(lin.ticks.length >= 4 && lin.ticks[0] === 0 && lin.ticks.at(-1) === 20);
  assert.equal(formatLinearTick(5.2500, 3), '5.25');
  assert.equal(formatLinearTick(-1e-15, 2), '0');

  const relT = generateTimeTicks(0, 120, 600, { xMode: 'relative' });
  assert.ok(relT.ticks.length >= 3);
  assert.equal(formatElapsedTick(45, 5), '45s');
  assert.equal(formatElapsedTick(125, 1), '02:05');
  assert.ok(formatWallClockTick(1_700_000_000_000_000, 1).includes(':'));

  const xsSearch = [0, 1, 2, 4, 8];
  assert.equal(lowerBoundX(xsSearch, 3), 3);
  assert.equal(nearestIndex(xsSearch, 2.4), 2);
  assert.equal(nearestIndex(xsSearch, 3.6), 3);

  // 2. Multi-left Y-axes ([W] [A] [V] | plot area) + right Y-axis gutter allocation
  const mount = new MockEl('div');
  const plot = new CanvasPlot({
    width: 720,
    height: 240,
    title: 'Multi-Axis',
    scales: { x: { min: 0, max: 10 }, y: { min: 0, max: 20 }, y_curr: { min: 0, max: 0.1 }, y_pwr: { min: 0, max: 50 }, y_tmp: { min: 20, max: 80 } },
    axes: [
      { scale: 'x' },
      { scale: 'y', side: 3, label: 'V', stroke: '#4fd07f' },
      { scale: 'y_curr', side: 3, label: 'A', stroke: '#e0625e' },
      { scale: 'y_pwr', side: 3, label: 'W', stroke: '#3f95e0' },
      { scale: 'y_tmp', side: 1, label: '°C', stroke: '#f59e0b' },
    ],
    series: [
      {},
      { label: 'VBUS', scale: 'y', stroke: '#4fd07f' },
      { label: 'IBUS', scale: 'y_curr', stroke: '#e0625e' },
      { label: 'PWR', scale: 'y_pwr', stroke: '#3f95e0' },
      { label: 'TEMP', scale: 'y_tmp', stroke: '#f59e0b' },
    ],
    cursor: { sync: { key: 'sync-test' } },
  }, [
    [0, 2, 4, 6, 8, 10],
    [20, 20, NaN, 19.5, null, 20.1], // includes NaN gap, null gap, and isolated point (index 3)
    [0.05, 0.06, 0.05, 0.07, 0.05, 0.04],
    [1.0, 1.2, 1.0, 1.36, 1.0, 0.8],
    [35, 36, 37, 38, 39, 40],
  ], mount);

  const gutters = plot.computeRequiredGutters();
  assert.equal(gutters.leftWidths.length, 3, 'three left Y-axes allocated side-by-side');
  assert.equal(gutters.rightWidths.length, 1, 'one right Y-axis allocated');
  assert.ok(gutters.left >= 138, `left gutter accommodates 3 stacked axes (${gutters.left}px)`);
  assert.ok(gutters.right >= 46, `right gutter accommodates 1 axis (${gutters.right}px)`);
  assert.equal(plot.dpr, 2, 'HiDPI devicePixelRatio respected');
  assert.equal(plot.canvas.width, 720 * 2);

  // Coordinate round-trip accuracy
  const xPos = plot.valToPos(4.5, 'x', false);
  assert.ok(Math.abs(plot.posToVal(xPos, 'x') - 4.5) < 1e-6);
  const yPosV = plot.valToPos(15, 'y', false);
  const yPosI = plot.valToPos(0.05, 'y_curr', false);
  assert.ok(Math.abs(plot.posToVal(yPosV, 'y') - 15) < 1e-6);
  assert.ok(Math.abs(plot.posToVal(yPosI, 'y_curr') - 0.05) < 1e-6);
  assert.ok(yPosV < yPosI, '15V (75% of 0..20) plots higher than 0.05A (50% of 0..0.1)');

  // Verify colored axis headers ('V', 'A', 'W', '°C') and isolated-point dot were painted
  const texts = ctxOps.filter((o) => o.op === 'fillText').map((o) => o.args[0]);
  assert.ok(texts.includes('V') && texts.includes('A') && texts.includes('W') && texts.includes('°C'));
  assert.ok(ctxOps.some((o) => o.op === 'arc'), 'isolated single-point marker drawn across null/NaN gaps');

  // Pixel-column decimation path (> 2 * width points)
  const bigN = 6000;
  const bigX = Float64Array.from({ length: bigN }, (_, i) => (i / (bigN - 1)) * 10);
  const bigY = Float64Array.from({ length: bigN }, (_, i) => 10 + 5 * Math.sin(i * 0.1));
  ctxOps.length = 0;
  plot.setData([bigX, bigY, bigY, bigY, bigY], false);
  const lineTos = ctxOps.filter((o) => o.op === 'lineTo').length;
  assert.ok(lineTos > 0 && lineTos < bigN * 4, `decimation reduced draw ops (${lineTos})`);

  // Crosshair sync across two plots sharing sync key
  const plot2 = new CanvasPlot({
    width: 720, height: 180,
    scales: { x: { min: 0, max: 10 }, y: { min: 0, max: 10 } },
    axes: [{ scale: 'x' }, { scale: 'y', side: 3, label: 'Y2' }],
    series: [{}, { label: 'S2', scale: 'y', stroke: '#e0625e' }],
    cursor: { sync: { key: 'sync-test' } },
  }, [bigX, bigY], new MockEl('div'));
  plot.setCursor({ left: 200, top: 80 });
  assert.ok(plot2.cursor.left >= 0 && plot2.cursor.idx === plot.cursor.idx, 'crosshair synchronized across plots');

  plot.destroy();
  plot2.destroy();
});

test('LockStepChartGroup: dynamic add/remove plot & series, drawHook, visible splitter drag & dblclick reset, Split <-> Combined state preservation', () => {
  const { MockEl, win } = createMockCanvasEnv();
  const area = new MockEl('div');
  const ds = new MemoryDataSource({
    tUs: [0, 1e6, 2e6, 3e6, 4e6, 5e6],
    columns: [
      [20, 20.1, 19.9, 20.0, 20.2, 20.0],
      [0.05, 0.06, 0.05, 0.04, 0.05, 0.06],
      [35, 36, 37, 38, 39, 40],
    ],
    markers: { ev: [{ tUs: 2e6, label: 'Event' }] },
  });

  const ratiosEvents = [];
  let hookCalls = 0;
  const chart = new LockStepChartGroup(area, {
    dataSource: ds,
    onRatiosChange: (r) => ratiosEvents.push(r),
    config: {
      plots: [
        { id: 'volt', label: 'Voltage', axes: [{ id: 'volt', side: 'left', label: 'V', unit: 'V' }] },
        { id: 'curr', label: 'Current', axes: [{ id: 'curr', side: 'left', label: 'A', unit: 'A' }] },
      ],
      series: [
        { id: 'vbus', plotId: 'volt', axisId: 'volt', colIdx: 0, label: 'VBUS', color: '#4fd07f' },
        { id: 'ibus', plotId: 'curr', axisId: 'curr', colIdx: 1, label: 'IBUS', color: '#e0625e' },
      ],
      markers: [{ id: 'ev', label: 'EV', plotIds: 'all', labelFor: (e) => e.label }],
      timeline: { defaultWindowSec: 5, liveLock: false },
    },
  });

  const offHook = chart.addDrawHook('draw', () => { hookCalls++; });
  chart.setViewRange(0, 5);
  chart.update({ force: true });
  assert.ok(hookCalls >= 2, 'custom drawHook invoked on subplots');
  offHook();

  // Visible splitter CSS contains full-width border gradient + centered grip pill
  assert.ok(TSGRAPH_CSS.includes('.tsg-splitter') && TSGRAPH_CSS.includes('linear-gradient') && TSGRAPH_CSS.includes('.tsg-splitter::after'));

  // Drag the visible splitter vertically & double-click to reset
  const splitters = area.querySelectorAll('.tsg-splitter');
  assert.equal(splitters.length, 1);
  splitters[0].dispatch('pointerdown', { isPrimary: true, pointerType: 'mouse', button: 0, pointerId: 1, clientX: 200, clientY: 260 });
  win.dispatch('pointermove', { pointerId: 1, clientX: 200, clientY: 320 });
  win.dispatch('pointerup', { pointerId: 1, pointerType: 'mouse', clientX: 200, clientY: 320 });
  const afterDrag = chart.getPlotRatios();
  assert.ok(afterDrag.volt > afterDrag.curr, `dragging down grows top plot (${JSON.stringify(afterDrag)})`);

  splitters[0].dispatch('dblclick', {});
  const afterReset = chart.getPlotRatios();
  assert.equal(afterReset.volt, 1);
  assert.equal(afterReset.curr, 1);

  // Dynamic addPlot / addSeries / removeSeries / removePlot
  chart.addPlot({ id: 'temp', label: 'Temp', unit: '°C' });
  chart.addSeries({ id: 't_board', plotId: 'temp', axisId: 'temp', colIdx: 2, label: 'Temp', color: '#f59e0b' });
  assert.equal(chart.subplots.length, 3);
  assert.equal(area.querySelectorAll('.tsg-splitter').length, 2);

  chart.removeSeries('t_board');
  chart.removePlot('temp');
  assert.equal(chart.subplots.length, 2);

  // Preserve X-range, live lock, and manual Y-limits across Split -> Combined (multi-left-axis) transition
  chart.setAxisLimit('volt', { mode: 'manual', min: 18, max: 22 });
  chart.setAxisLimit('curr', { mode: 'manual', min: 0, max: 0.2 });
  chart.setViewRange(1, 4);
  chart.setConfig({
    plots: [{
      id: 'vi',
      label: 'Voltage & Current',
      sharedAxis: false,
      axes: [
        { id: 'volt', side: 'left', label: 'V', unit: 'V', color: '#4fd07f' },
        { id: 'curr', side: 'left', label: 'A', unit: 'A', color: '#e0625e' },
      ],
    }],
    series: [
      { id: 'vbus', plotId: 'vi', axisId: 'volt', colIdx: 0, label: 'VBUS', color: '#4fd07f' },
      { id: 'ibus', plotId: 'vi', axisId: 'curr', colIdx: 1, label: 'IBUS', color: '#e0625e' },
    ],
    timeline: { defaultWindowSec: 5, liveLock: false },
  }, { force: true });

  assert.equal(chart.subplots.length, 1);
  assert.equal(chart.xMin, 1);
  assert.equal(chart.xMax, 4);
  assert.equal(chart.liveLock, false);
  assert.deepEqual(chart.getAxisLimit('volt'), { mode: 'manual', min: 18, max: 22 });
  assert.deepEqual(chart.getAxisLimit('curr'), { mode: 'manual', min: 0, max: 0.2 });
  assert.deepEqual(chart.subplots[0].axes[0].yRange, [18, 22]);
  assert.deepEqual(chart.subplots[0].axes[1].yRange, [0, 0.2]);

  chart.destroy();
});

test('USB Meter Graph: default Combined shared-axis, Independent left Y-axes (V+A & V+A+W), Power own-plot, and Split mode', () => {
  const { MockEl } = createMockCanvasEnv();
  const chs = defaultChannels({ cc: true, dpdm: true });
  const area = new MockEl('div');
  const ring = new AdcRing(256);
  const t0 = 1_000_000;
  for (let i = 0; i <= 20; i++) {
    // 20 V and 0.05 A (400x scale difference!) -> Power = 1.0 W
    ring.push({ tUs: t0 + i * 500_000, seq: i, vbusUv: 20_000_000 + i * 10_000, iUa: 50_000 + i * 500, energyNwh: 0 });
  }

  // 1. Default: Combined single plot sharing ONE vertical axis
  const chart = new AdaptiveChartGroup(area);
  chart.setSchema(chs);
  chart.update(ring, t0, null, null);
  assert.equal(chart.subplots.length, 1, 'default is 1 combined plot');
  assert.equal(chart.subplots[0].plot.id, 'vi');
  assert.equal(chart.subplots[0].plot.sharedAxis, true);
  assert.equal(chart.subplots[0].axes.length, 1, 'shared single Y-axis by default');
  assert.equal(area.querySelectorAll('.tsg-splitter').length, 0);

  // 2. Toggle Independent left Y-axes ON -> 2 color-coded LEFT axes (V & A) with independent scaling!
  chart.setSeparateYAxes(true);
  assert.equal(chart.subplots.length, 1);
  assert.equal(chart.subplots[0].plot.sharedAxis, false);
  assert.equal(chart.subplots[0].axes.length, 2);
  assert.deepEqual(chart.subplots[0].axes.map((a) => [a.spec.id, a.spec.side, a.spec.label]), [
    ['volt', 'left', 'V'],
    ['curr', 'left', 'A'],
  ]);
  const [vMin, vMax] = chart.subplots[0].axes[0].yRange;
  const [iMin, iMax] = chart.subplots[0].axes[1].yRange;
  assert.ok(vMax >= 20 && vMax <= 22.5, `Voltage independently scaled up to ~20V: [${vMin}, ${vMax}]`);
  assert.ok(iMin >= 0 && iMax <= 0.1, `Current independently scaled around 0.05A (400x smaller than V): [${iMin}, ${iMax}]`);
  assert.ok(vMax > iMax * 100, 'Voltage & Current axes scale independently without Current being crushed to zero');

  // 3. Enable Power (sharing combined plot) -> 3rd color-coded LEFT axis [W] [A] [V]
  chart.setSchema(chs, { includeComputedPower: true, powerOwnPlot: false, force: true });
  assert.equal(chart.subplots.length, 1);
  assert.equal(chart.subplots[0].axes.length, 3);
  assert.deepEqual(chart.subplots[0].axes.map((a) => [a.spec.id, a.spec.side, a.spec.label]), [
    ['volt', 'left', 'V'],
    ['curr', 'left', 'A'],
    ['power', 'left', 'W'],
  ]);

  // 3b. Power sharing combined plot with shared single axis (separateYAxes OFF) -> 1 axis 'V / A / W'
  chart.setSeparateYAxes(false);
  assert.equal(chart.subplots.length, 1);
  assert.equal(chart.subplots[0].axes.length, 1);
  assert.equal(chart.subplots[0].axes[0].spec.label, 'V / A / W');

  // 4. Toggle Power on own graph -> 2 stacked plots ['vi', 'power'] with visible splitter!
  chart.setPowerOwnPlot(true);
  assert.deepEqual(chart.subplots.map((s) => s.plot.id), ['vi', 'power']);
  assert.equal(area.querySelectorAll('.tsg-splitter').length, 1);

  // 5. Toggle Split V/I -> 3 stacked plots ['volt', 'curr', 'power'] with 2 visible splitters!
  chart.setCombineVI(false);
  assert.deepEqual(chart.subplots.map((s) => s.plot.id), ['volt', 'curr', 'power']);
  assert.equal(area.querySelectorAll('.tsg-splitter').length, 2);

  // Without Power in Split mode -> 2 stacked plots ['volt', 'curr'] with 1 visible splitter
  chart.setSchema(chs, { includeComputedPower: false, force: true });
  assert.deepEqual(chart.subplots.map((s) => s.plot.id), ['volt', 'curr']);
  assert.equal(area.querySelectorAll('.tsg-splitter').length, 1);

  // Build config directly smoke check
  const cfg = buildUsbMeterGraphConfig(chs, { combineVI: true, separateYAxes: true, includeComputedPower: true, powerOwnPlot: false }).config;
  assert.equal(cfg.plots.length, 1);
  assert.equal(cfg.plots[0].axes.length, 3);
  assert.ok(cfg.plots[0].axes.every((a) => a.side === 'left' && !!a.color));

  chart.destroy();
});

test('Sample-rate switching (1000<->2 SPS, 50<->2 SPS), dropped samples, and extreme zoom-in/out never erase graph lines', () => {
  const { MockEl, ctxOps } = createMockCanvasEnv();

  // 1. Mixed-rate BUCKETED window: 3s @ 1000 SPS (3000 pts) followed by 5s @ 2 SPS (10 pts)
  const ringHiLo = new AdcRing(4096);
  const t0 = 10_000_000;
  let seq = 0;
  for (let i = 0; i < 3000; i++) {
    ringHiLo.push({ tUs: t0 + i * 1000, seq: seq++, vbusUv: 20_000_000, iUa: 100_000, energyNwh: 0 });
  }
  for (let i = 1; i <= 10; i++) {
    ringHiLo.push({ tUs: t0 + 3_000_000 + i * 500_000, seq: seq++, vbusUv: 20_100_000, iUa: 120_000, energyNwh: 0 });
  }
  const serBucket = buildSeries({
    a: t0,
    b: t0 + 8_000_000,
    t0Us: t0,
    plotPx: 600,
    ring: ringHiLo,
    channels: [0, 1],
  });
  assert.equal(serBucket.bucketed, true);
  const vBucket = serBucket.ys[0];
  let nanCount = 0;
  let tailFinite = 0;
  for (let i = 0; i < serBucket.xs.length; i++) {
    if (Number.isNaN(vBucket[i])) nanCount++;
    else if (serBucket.xs[i] >= 3.0) tailFinite++;
  }
  assert.equal(nanCount, 0, 'bucketed mixed 1000->2 SPS window must have ZERO spurious NaN gaps');
  assert.ok(tailFinite >= 9, `2 SPS tail must remain fully present (${tailFinite} pts)`);

  // Explicit break in bucketed mode STILL emits a clean NaN separator
  const serBreak = buildSeries({
    a: t0,
    b: t0 + 8_000_000,
    t0Us: t0,
    plotPx: 600,
    ring: ringHiLo,
    channels: [0],
    breaks: [{ from: t0 + 1_000_000, to: t0 + 2_000_000, kind: 'nodata' }],
  });
  assert.ok([...serBreak.ys[0]].some((v) => Number.isNaN(v)), 'explicit nodata break still produces NaN gap');

  // 2. Mixed-rate DIRECT window: 8s @ 50 SPS (400 pts) followed by 2s @ 2 SPS (4 pts) + dropped samples
  const ringMidLo = new AdcRing(1024);
  for (let i = 0; i < 400; i++) {
    if (i === 100 || i === 101 || i === 102) continue; // dropped 3 samples
    ringMidLo.push({ tUs: t0 + i * 20_000, seq: i, vbusUv: 12_000_000, iUa: 500_000, energyNwh: 0 });
  }
  for (let i = 1; i <= 4; i++) {
    ringMidLo.push({ tUs: t0 + 8_000_000 + i * 500_000, seq: 400 + i, vbusUv: 12_200_000, iUa: 550_000, energyNwh: 0 });
  }
  const serDirect = buildSeries({
    a: t0,
    b: t0 + 10_000_000,
    t0Us: t0,
    plotPx: 600,
    ring: ringMidLo,
    channels: [0, 1],
  });
  assert.equal(serDirect.bucketed, false);
  assert.equal([...serDirect.ys[0]].filter((v) => Number.isNaN(v)).length, 0, 'direct 50->2 SPS + dropped samples must have ZERO NaN breaks');

  // 3. Extreme zoom-in narrower than sample period: 2 SPS (500 ms step) zoomed to a 100 ms window [5.15s .. 5.25s]
  const serZoomIn = buildSeries({
    a: t0 + 5_150_000,
    b: t0 + 5_250_000,
    t0Us: t0,
    plotPx: 600,
    ring: ringHiLo,
    channels: [0],
  });
  assert.ok(serZoomIn.xs.length >= 2, `zooming into 100ms between 500ms samples must include bracketing points (got ${serZoomIn.xs.length})`);
  assert.ok(serZoomIn.xs[0] <= 5.15 && serZoomIn.xs[serZoomIn.xs.length - 1] >= 5.25, 'bracketing samples span full zoomed viewport');

  // 4. CanvasPlot decimated mode (dec = true) still draws isolated points around breaks
  const mount = new MockEl('div');
  const plot = new CanvasPlot({
    width: 200,
    height: 150,
    series: [{}, { label: 'V', scale: 'y', stroke: '#4fd07f', width: 2 }],
    scales: { x: { min: 0, max: 10 }, y: { min: 0, max: 25 } },
    axes: [{ scale: 'x' }, { scale: 'y', side: 3 }],
  }, null, mount);
  ctxOps.length = 0;
  const xs = [];
  const ys = [];
  for (let i = 0; i < 600; i++) {
    xs.push(i * (10 / 600));
    ys.push(i === 300 ? 12 : (i >= 295 && i <= 305 ? null : 20));
  }
  plot.setData([xs, ys], false);
  assert.ok(ctxOps.some((o) => o.op === 'arc'), 'decimated mode renders isolated point as visible dot');
  assert.ok(ctxOps.filter((o) => o.op === 'lineTo').length > 50, 'decimated mode draws continuous line segments');
  plot.destroy();

  // 5. UsbMeterStore rate switching 1000->2 SPS and 2->1000 SPS creates ZERO bogus ringHoles
  const store = new UsbMeterStore({
    ws: { connected: true, on: () => () => {}, call: async () => ({ ok: true }) },
    bus: { on: () => () => {} },
    addWindow() {},
    removeWindow() {},
    log() {},
  }, {});
  store._upsertMeter({
    dev_id: 1,
    serial: 'SN1',
    model: 'KM003C',
    sps: 1000,
    streaming: true,
    channels: defaultChannels({}),
  });
  const m = store.meters.get(1);
  store._recordBatchGaps(m, [
    { tUs: 1_000_000, seq: 10 },
    { tUs: 1_001_000, seq: 11 },
  ]);
  m.ring.pushSample(1_000_000, 10, [5_000_000, 100_000], 0, 0);
  m.ring.pushSample(1_001_000, 11, [5_000_000, 100_000], 0, 0);
  store.control(1, 'set_rate', { sps: 2 });
  store._recordBatchGaps(m, [
    { tUs: 1_501_000, seq: 100 },
    { tUs: 2_001_000, seq: 101 },
  ]);
  m.ring.pushSample(1_501_000, 100, [5_000_000, 100_000], 0, 0);
  m.ring.pushSample(2_001_000, 101, [5_000_000, 100_000], 0, 0);
  assert.equal(m.ringHoles.length, 0, 'switching 1000 -> 2 SPS creates zero bogus ringHoles');
  store.control(1, 'set_rate', { sps: 1000 });
  store._recordBatchGaps(m, [
    { tUs: 2_501_000, seq: 500 },
    { tUs: 2_502_000, seq: 501 },
  ]);
  m.ring.pushSample(2_501_000, 500, [5_000_000, 100_000], 0, 0);
  m.ring.pushSample(2_502_000, 501, [5_000_000, 100_000], 0, 0);
  assert.equal(m.ringHoles.length, 0, 'switching 2 -> 1000 SPS creates zero bogus ringHoles');
  store.dispose();
});
