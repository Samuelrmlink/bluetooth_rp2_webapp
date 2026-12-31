import test from 'node:test';
import assert from 'node:assert/strict';

import { METER_AXIS, defaultChannels, encodeSampleBatchV2 } from '../src/protocol.js';
import { AdcRing } from '../src/ring.js';
import { chunkFromBatch } from '../src/log/planner.js';
import {
  CH_IDX_ENERGY,
  CH_IDX_POWER,
  ENERGY_MAX_GAP_S,
  integrateEnergyWh,
  buildSeries,
} from '../src/log/view.js';
import { UsbMeterStore } from '../src/state.js';

function installMinimalDom() {
  class FakeClassList {
    constructor() { this._set = new Set(); }
    add(...a) { for (const x of a) if (x) this._set.add(x); }
    remove(...a) { for (const x of a) this._set.delete(x); }
    toggle(x, f) {
      if (f === undefined) {
        if (this._set.has(x)) this._set.delete(x); else this._set.add(x);
      } else if (f) this._set.add(x);
      else this._set.delete(x);
    }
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
      this.title = '';
      this.options = [];
      this.clientWidth = 600;
      this.clientHeight = 240;
      this.offsetParent = {};
      this._listeners = new Map();
      this._qsCache = new Map();
    }
    set innerHTML(html) { this._rawHtml = String(html || ''); this.children = []; }
    get innerHTML() { return this._rawHtml || ''; }
    appendChild(c) {
      if (!c) return c;
      c.parentNode = this;
      this.children.push(c);
      if (c.tagName === 'OPTION') this.options.push(c);
      return c;
    }
    append(...nodes) { for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    prepend(c) { this.children.unshift(c); c.parentNode = this; }
    insertBefore(c) { return this.appendChild(c); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); }
    remove() { if (this.parentNode) this.parentNode.removeChild(this); }
    replaceChildren(...nodes) {
      this.children = [];
      this.options = [];
      for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n);
    }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    hasAttribute(k) { return k in this.attributes; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    querySelector(sel) {
      if (!this._qsCache.has(sel)) {
        const tag = sel.includes('select') ? 'select' : sel.includes('input') ? 'input' : 'div';
        this._qsCache.set(sel, new FakeEl(tag));
      }
      return this._qsCache.get(sel);
    }
    querySelectorAll() { return []; }
    closest() { return null; }
    getBoundingClientRect() { return { left: 0, top: 0, width: 600, height: 240, right: 600, bottom: 240 }; }
    getContext() {
      return {
        save() {}, restore() {}, clearRect() {}, fillRect() {}, strokeRect() {},
        beginPath() {}, rect() {}, moveTo() {}, lineTo() {}, stroke() {}, fill() {},
        fillText() {}, translate() {}, rotate() {}, clip() {}, setLineDash() {},
        measureText: (s) => ({ width: String(s).length * 7 }),
      };
    }
  }
  const head = new FakeEl('head');
  const body = new FakeEl('body');
  const documentElement = new FakeEl('html');
  documentElement.clientWidth = 1280;
  documentElement.clientHeight = 800;
  globalThis.HTMLElement = FakeEl;
  globalThis.Path2D = class FakePath2D {
    moveTo() {} lineTo() {} rect() {} closePath() {} arc() {} bezierCurveTo() {} arcTo() {}
  };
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
    getElementById: () => null,
    addEventListener() {},
    removeEventListener() {},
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

installMinimalDom();
const {
  ENERGY_CHANNEL_ID,
  buildAxisGroups,
  AdaptiveChartGroup,
} = await import('../src/chart.js');
const {
  formatElapsedHMS,
  computeSessionElapsed,
  UsbMeterReadoutWindow,
} = await import('../src/windows/readout-win.js');

// ---------------------------------------------------------------------------
// 1. Optional Wh (Watt-hours) Derived Graph Series Tests
// ---------------------------------------------------------------------------

test('integrateEnergyWh: 10 V * 1 A over 3600 s = 10.0 Wh, trapezoidal ramp, gap clamping, bidirectional current', () => {
  // Constant 10 W over 3600 s (1 s step) -> exact 10.0 Wh
  const n = 3601;
  const xs = new Float64Array(n);
  const ps = new Float64Array(n);
  for (let i = 0; i < n; i++) {
    xs[i] = i;
    ps[i] = 10.0;
  }
  const wh = integrateEnergyWh(xs, ps);
  assert.equal(wh[0], 0);
  assert.ok(Math.abs(wh[n - 1] - 10.0) < 1e-9, `expected 10.0 Wh, got ${wh[n - 1]}`);

  // Linear ramp 0 W -> 20 W over 3600 s -> average 10 W -> exact 10.0 Wh
  const psRamp = new Float64Array(n);
  for (let i = 0; i < n; i++) psRamp[i] = (20.0 * i) / 3600;
  const whRamp = integrateEnergyWh(xs, psRamp);
  assert.ok(Math.abs(whRamp[n - 1] - 10.0) < 1e-9, `trapezoidal ramp expected 10.0 Wh, got ${whRamp[n - 1]}`);

  // Abnormal gap > 5.0 s MUST NOT invent fake energy!
  // 10 W for 10 s (t=0..10), then 600 s missing gap, then 10 W for 10 s (t=610..620)
  const gapXs = [];
  const gapPs = [];
  for (let t = 0; t <= 10; t++) { gapXs.push(t); gapPs.push(10); }
  for (let t = 610; t <= 620; t++) { gapXs.push(t); gapPs.push(10); }
  const whGap = integrateEnergyWh(gapXs, gapPs);
  const expectedGapWh = (10 * 20) / 3600; // only 20 s of real data, NOT 620 s!
  assert.ok(Math.abs(whGap[whGap.length - 1] - expectedGapWh) < 1e-9,
    `gap clamping expected ${expectedGapWh} Wh, got ${whGap[whGap.length - 1]}`);
  assert.equal(ENERGY_MAX_GAP_S, 5.0);

  // Explicit NaN gap marker breaks output cleanly and preserves acc across gap
  const whNan = integrateEnergyWh([0, 1, 2, 3, 4], [3600, 3600, NaN, 3600, 3600]);
  assert.equal(whNan[0], 0);
  assert.equal(whNan[1], 1);
  assert.ok(Number.isNaN(whNan[2]), 'NaN gap marker preserved');
  assert.equal(whNan[3], 1, 'resumes at same cumulative Wh after NaN gap');
  assert.equal(whNan[4], 2);

  // Bidirectional (negative) current: +10 W for 1800 s then -10 W for 1800 s -> peaks at +5.0 Wh, ends at 0.0 Wh
  const biPs = new Float64Array(n);
  for (let i = 0; i < n; i++) biPs[i] = i < 1800 ? 10.0 : (i === 1800 ? 0.0 : -10.0);
  const whBi = integrateEnergyWh(xs, biPs);
  assert.ok(Math.abs(whBi[1799] - (10 * 1799) / 3600) < 1e-9);
  assert.ok(Math.abs(whBi[1800] - (10 * 1799.5) / 3600) < 1e-9);
  assert.ok(Math.abs(whBi[3600]) < 1e-9, `symmetric charge/discharge returns to 0 Wh, got ${whBi[3600]}`);

  // Pure negative current: 10 V * -1 A = -10 W over 3600 s -> -10.0 Wh
  const negPs = new Float64Array(n).fill(-10.0);
  const whNeg = integrateEnergyWh(xs, negPs);
  assert.ok(Math.abs(whNeg[n - 1] - (-10.0)) < 1e-9, `expected -10.0 Wh, got ${whNeg[n - 1]}`);

  // Clean tail anchoring to live meter readout Wh
  const anchored = integrateEnergyWh([1790, 1795, 1800], [10, 10, 10], { anchorWh: 2.5 });
  assert.ok(Math.abs(anchored[2] - 2.5) < 1e-9);
  assert.ok(Math.abs(anchored[0] - (2.5 - (10 * 10) / 3600)) < 1e-9);
});

test('buildSeries: Wh series across live ring (direct & bucketed), historical SD chunks, and Readout anchoring', () => {
  // 1. 10 V * 1 A over 3600 s at 1 Hz (3601 samples):
  //    - Direct mode (plotPx = 4000) -> exact 10.0 Wh
  //    - Bucketed mode (plotPx = 600) -> exact 10.0 Wh
  const ring = new AdcRing(4096);
  const t0 = 1_000_000;
  for (let s = 0; s <= 3600; s++) {
    ring.push({ tUs: t0 + s * 1_000_000, seq: s, vbusUv: 10_000_000, iUa: 1_000_000, energyNwh: 0 });
  }

  const directRes = buildSeries({
    a: t0,
    b: t0 + 3600 * 1_000_000,
    t0Us: t0,
    plotPx: 4000,
    channels: [0, 1, CH_IDX_ENERGY],
    ring,
    chunks: [],
  });
  assert.equal(directRes.bucketed, false);
  const eyDirect = directRes.ysMap.get(CH_IDX_ENERGY);
  assert.ok(eyDirect && eyDirect.length === 3601);
  assert.equal(eyDirect[0], 0);
  assert.ok(Math.abs(eyDirect[eyDirect.length - 1] - 10.0) < 1e-6,
    `direct buildSeries 10V*1A*3600s expected 10.0 Wh, got ${eyDirect[eyDirect.length - 1]}`);

  const bucketRes = buildSeries({
    a: t0,
    b: t0 + 3600 * 1_000_000,
    t0Us: t0,
    plotPx: 600,
    channels: [0, 1, CH_IDX_ENERGY],
    ring,
    chunks: [],
  });
  assert.equal(bucketRes.bucketed, true);
  const eyBucket = bucketRes.ysMap.get(CH_IDX_ENERGY);
  assert.ok(eyBucket && eyBucket.length > 0);
  const finiteBucket = Array.from(eyBucket).filter(Number.isFinite);
  assert.equal(finiteBucket[0], 0);
  assert.ok(Math.abs(finiteBucket[finiteBucket.length - 1] - 10.0) < 0.02,
    `bucketed buildSeries 10V*1A*3600s expected ~10.0 Wh, got ${finiteBucket[finiteBucket.length - 1]}`);

  // Zoomed slice [1800s..3600s] without energyNwh keeps continuous baseline from session start!
  const zoomedRes = buildSeries({
    a: t0 + 1800 * 1_000_000,
    b: t0 + 3600 * 1_000_000,
    t0Us: t0,
    plotPx: 4000,
    channels: [CH_IDX_ENERGY],
    ring,
    chunks: [],
  });
  const eyZoom = zoomedRes.ysMap.get(CH_IDX_ENERGY);
  assert.ok(Math.abs(eyZoom[0] - 5.0) < 1e-6, `zoomed start expected 5.0 Wh, got ${eyZoom[0]}`);
  assert.ok(Math.abs(eyZoom[eyZoom.length - 1] - 10.0) < 1e-6, `zoomed end expected 10.0 Wh, got ${eyZoom[eyZoom.length - 1]}`);

  // 2. Historical SD chunk + live ring with meter energy_nwh anchor matching Readout
  const liveRing = new AdcRing(64);
  // Live samples at t = 15s..20s (5 V * 2 A = 10 W), meter reports cumulative 1.5000 Wh at t = 20s
  for (let s = 15; s <= 20; s++) {
    liveRing.push({
      tUs: t0 + s * 1_000_000,
      seq: s,
      vbusUv: 5_000_000,
      iUa: 2_000_000,
      energyNwh: s === 20 ? 1_500_000_000 : 1_490_000_000,
    });
  }
  const histChunk = chunkFromBatch([
    { tUs: t0 + 10_000_000, seq: 10, values: [5_000_000, 2_000_000, 0, 0, 0, 0], energyNwh: 0 },
    { tUs: t0 + 12_000_000, seq: 12, values: [5_000_000, 2_000_000, 0, 0, 0, 0], energyNwh: 0 },
    { tUs: t0 + 14_000_000, seq: 14, values: [5_000_000, 2_000_000, 0, 0, 0, 0], energyNwh: 0 },
  ], liveRing.channels, { from: t0 + 10_000_000, to: t0 + 15_000_000, t0Us: t0 });

  const stitched = buildSeries({
    a: t0 + 10_000_000,
    b: t0 + 20_000_000,
    t0Us: t0,
    plotPx: 400,
    channels: [0, 1, CH_IDX_POWER, CH_IDX_ENERGY],
    ring: liveRing,
    chunks: [histChunk],
    anchorEnergyNwh: 1_500_000_000,
  });
  const eyStitch = Array.from(stitched.ysMap.get(CH_IDX_ENERGY)).filter(Number.isFinite);
  assert.ok(Math.abs(eyStitch[eyStitch.length - 1] - 1.5) < 1e-9, 'tail matches Readout 1.5000 Wh');
  // Smooth monotonic increase over 10 s at 10 W = 100 / 3600 Wh
  assert.ok(Math.abs(eyStitch[0] - (1.5 - 100 / 3600)) < 1e-6, 'start smoothly offset by integrated delta');
  for (let i = 1; i < eyStitch.length; i++) {
    assert.ok(eyStitch[i] > eyStitch[i - 1], 'strictly smooth & monotonic without batch stair-steps');
  }

  // 3. Time-invariance regression: Wh at any fixed historical timestamp MUST NOT drift/increase
  //    as new live samples arrive, as readout anchorEnergyNwh increases, or across gaps!
  const invRing = new AdcRing(512);
  // Pre-gap segment: t = 0..20s at 20V * 3A = 60W (+1/60 Wh per sec, starting at 6.000 Wh)
  for (let s = 0; s <= 20; s++) {
    invRing.push({
      tUs: t0 + s * 1_000_000,
      seq: s,
      vbusUv: 20_000_000,
      iUa: 3_000_000,
      energyNwh: Math.round((6.0 + (s * 60) / 3600) * 1e9),
    });
  }
  const snapAt = (res, targetSec) => {
    const idx = res.xs.findIndex((x) => Math.abs(x - targetSec) < 0.05);
    assert.ok(idx >= 0, `timestamp ${targetSec}s present`);
    return res.ysMap.get(CH_IDX_ENERGY)[idx];
  };
  const beforeRes = buildSeries({
    a: t0, b: t0 + 120 * 1_000_000, t0Us: t0, plotPx: 4000,
    channels: [0, 1, CH_IDX_ENERGY], ring: invRing, chunks: [],
    anchorEnergyNwh: Math.round(6.35 * 1e9),
  });
  const whAt10Before = snapAt(beforeRes, 10);

  // Now simulate a 50s gap (t=20..70s) + live samples resuming at t=70..100s + higher live readout anchor
  for (let s = 70; s <= 100; s++) {
    invRing.push({
      tUs: t0 + s * 1_000_000,
      seq: s,
      vbusUv: 20_000_000,
      iUa: 3_000_000,
      energyNwh: Math.round((6.0 + (s * 60) / 3600) * 1e9),
    });
  }
  const afterRes = buildSeries({
    a: t0, b: t0 + 120 * 1_000_000, t0Us: t0, plotPx: 4000,
    channels: [0, 1, CH_IDX_ENERGY], ring: invRing, chunks: [],
    anchorEnergyNwh: Math.round(9.99 * 1e9), // wildly higher live readout anchor!
  });
  const whAt10After = snapAt(afterRes, 10);
  const whAt80After = snapAt(afterRes, 80);
  assert.ok(Math.abs(whAt10After - whAt10Before) < 1e-9,
    `Wh at fixed t=10s must NEVER drift: before=${whAt10Before}, after=${whAt10After}`);
  assert.ok(Math.abs(whAt80After - (6.0 + (80 * 60) / 3600)) < 1e-6,
    `post-gap Wh at t=80s reflects real meter Wh across gap: got ${whAt80After}`);

  // Also verify bucketed mode (high-density ring > 1.5 * plotPx) has zero historical Wh drift
  const denseRing = new AdcRing(2048);
  for (let i = 0; i <= 400; i++) {
    const s = i * 0.1;
    denseRing.push({
      tUs: t0 + Math.round(s * 1_000_000),
      seq: i,
      vbusUv: 20_000_000,
      iUa: 3_000_000,
      energyNwh: Math.round((6.0 + (s * 60) / 3600) * 1e9),
    });
  }
  const bBefore = buildSeries({
    a: t0, b: t0 + 120 * 1_000_000, t0Us: t0, plotPx: 120,
    channels: [0, 1, CH_IDX_ENERGY], ring: denseRing, chunks: [],
    anchorEnergyNwh: Math.round(6.7 * 1e9),
  });
  assert.equal(bBefore.bucketed, true);
  const bSnap = (res, sec) => {
    let best = -1;
    let bestD = Infinity;
    for (let k = 0; k < res.xs.length; k++) {
      const d = Math.abs(res.xs[k] - sec);
      if (d < bestD) { bestD = d; best = k; }
    }
    return res.ysMap.get(CH_IDX_ENERGY)[best];
  };
  const bWh10Before = bSnap(bBefore, 10);
  // Add a 30s gap + 300 more live samples + wildly larger readout anchor
  for (let i = 700; i <= 1000; i++) {
    const s = i * 0.1;
    denseRing.push({
      tUs: t0 + Math.round(s * 1_000_000),
      seq: i,
      vbusUv: 20_000_000,
      iUa: 3_000_000,
      energyNwh: Math.round((6.0 + (s * 60) / 3600) * 1e9),
    });
  }
  const bAfter = buildSeries({
    a: t0, b: t0 + 120 * 1_000_000, t0Us: t0, plotPx: 120,
    channels: [0, 1, CH_IDX_ENERGY], ring: denseRing, chunks: [],
    anchorEnergyNwh: Math.round(12.34 * 1e9),
  });
  assert.equal(bAfter.bucketed, true);
  const bWh10After = bSnap(bAfter, 10);
  assert.ok(Math.abs(bWh10After - bWh10Before) < 1e-9,
    `bucketed Wh at fixed t=10s must NEVER drift: before=${bWh10Before}, after=${bWh10After}`);
});

test('AdaptiveChartGroup: Wh opt-in toggle, dedicated energy axis, Limits integration, and off-screen indicators', () => {
  installMinimalDom();
  const chs = defaultChannels({ cc: true, dpdm: true });

  // Default buildAxisGroups leaves Wh opt-in OFF (zero extra subplot)
  assert.deepEqual(buildAxisGroups(chs).map((g) => g.key), ['volt', 'curr']);
  const withEnergy = buildAxisGroups(chs, { includeComputedEnergy: true });
  assert.deepEqual(withEnergy.map((g) => g.key), ['volt', 'curr', 'energy']);
  assert.equal(withEnergy[2].axis, METER_AXIS.ENERGY);
  assert.equal(withEnergy[2].unit, 'Wh');
  assert.equal(withEnergy[2].channels[0].id, ENERGY_CHANNEL_ID);
  assert.equal(withEnergy[2].channels[0].defaultOn, false);

  const chart = new AdaptiveChartGroup(document.createElement('div'));
  chart.setSchema(chs);

  // Off by default -> single combined V+I plot, zero extra energy subplot created
  assert.equal(chart.isChannelVisible(ENERGY_CHANNEL_ID), false);
  assert.deepEqual(chart.subplots.map((s) => s.group.key), ['vi']);

  // Toggle Wh ON -> adds dedicated 'energy' subplot with 'Wh' unit
  chart.setChannelVisible(ENERGY_CHANNEL_ID, true);
  assert.equal(chart.isChannelVisible(ENERGY_CHANNEL_ID), true);
  assert.deepEqual(chart.subplots.map((s) => s.group.key), ['vi', 'energy']);

  // Set manual Limits on 'energy' axis [0.0, 0.5] and feed data reaching 1.0 Wh -> triggers ▲ off-screen indicator!
  assert.equal(chart.setAxisLimit('energy', { mode: 'manual', min: 0, max: 0.5 }), true);
  assert.equal(chart.hasCustomLimits(), true);

  const ring = new AdcRing(256);
  const t0 = 1_000_000;
  // 360 V * 1 A = 360 W for 10 s = 1.0 Wh (exceeds max limit 0.5 Wh!)
  for (let s = 0; s <= 10; s++) {
    ring.push({ tUs: t0 + s * 1_000_000, seq: s, vbusUv: 360_000_000, iUa: 1_000_000, energyNwh: 0 });
  }
  chart.setLive(true);
  chart.setWindowSeconds(10);
  chart.update(ring, t0, null, null);

  const energySub = chart.subplots.find((s) => s.group.key === 'energy');
  assert.ok(energySub);
  assert.deepEqual(energySub.yRange, [0, 0.5]);
  assert.equal(energySub.offscreen.length, 1, 'off-screen indicator populated for clipped Wh curve');
  assert.ok(energySub.offscreen[0].over, 'over-range ▲ indicator detected');
  assert.ok(Math.abs(energySub.offscreen[0].over.peak - 1.0) < 1e-6);

  // Toggle Wh OFF -> subplot removed completely (zero extra rendering work)
  chart.setChannelVisible(ENERGY_CHANNEL_ID, false);
  assert.equal(chart.isChannelVisible(ENERGY_CHANNEL_ID), false);
  assert.deepEqual(chart.subplots.map((s) => s.group.key), ['vi']);

  // Split mode separates V & I into stacked subplots
  chart.setCombineVI(false);
  assert.deepEqual(chart.subplots.map((s) => s.group.key), ['volt', 'curr']);

  chart.destroy();
});

// ---------------------------------------------------------------------------
// 2. Logging Session Elapsed Counter (HH:MM:SS) Tests
// ---------------------------------------------------------------------------

test('formatElapsedHMS formats 0, minutes, hours, and >99h accurately', () => {
  assert.equal(formatElapsedHMS(0), '00:00:00');
  assert.equal(formatElapsedHMS(-10), '00:00:00');
  assert.equal(formatElapsedHMS(NaN), '00:00:00');
  assert.equal(formatElapsedHMS(5.9), '00:00:05');
  assert.equal(formatElapsedHMS(5 * 60 + 9), '00:05:09');
  assert.equal(formatElapsedHMS(1 * 3600 + 23 * 60 + 45), '01:23:45');
  assert.equal(formatElapsedHMS(102 * 3600 + 4 * 60 + 5), '102:04:05');
});

test('computeSessionElapsed: headless reconnect duration, smooth local ticking, paused freeze, stopped hidden', () => {
  // 1. Headless recording started 2h 05m 10s ago (log_t_start_us = 10s, latest/end = 7520s)
  const src = {
    kind: 'meter',
    desc: {
      isBootloader: false,
      recState: 'recording',
      logTStartUs: 10_000_000,
      logTEndUs: 7_520_000_000,
    },
    lastLiveUs: 7_520_000_000,
    lastLivePerfMs: 1000,
    statusPerfMs: 1000,
  };

  // At tPerf = 1000 ms (instant of connect): exact device duration 02:05:10
  const r0 = computeSessionElapsed(src, 1000);
  assert.equal(r0.active, true);
  assert.equal(r0.state, 'recording');
  assert.equal(formatElapsedHMS(r0.elapsedSec), '02:05:10');

  // 4.5 seconds later without a new status poll: smoothly ticks up to 02:05:14
  const r1 = computeSessionElapsed(src, 5500);
  assert.equal(formatElapsedHMS(r1.elapsedSec), '02:05:14');

  // 2. Paused state: freezes strictly at log_t_end_us - log_t_start_us even if live samples & wall clock keep advancing!
  const pausedSrc = {
    ...src,
    desc: {
      ...src.desc,
      recState: 'paused',
      logTEndUs: 7_525_000_000, // paused at 02:05:15
    },
    lastLiveUs: 7_600_000_000, // live preview kept running 75s past pause
  };
  const rp1 = computeSessionElapsed(pausedSrc, 5000);
  const rp2 = computeSessionElapsed(pausedSrc, 95000);
  assert.equal(rp1.active, true);
  assert.equal(rp1.state, 'paused');
  assert.equal(formatElapsedHMS(rp1.elapsedSec), '02:05:15');
  assert.equal(formatElapsedHMS(rp2.elapsedSec), '02:05:15', 'frozen while paused');

  // 3. Stopped state -> inactive (hidden)
  const stoppedSrc = { ...src, desc: { ...src.desc, recState: 'stopped' } };
  const rs = computeSessionElapsed(stoppedSrc, 5000);
  assert.equal(rs.active, false);
  assert.equal(rs.state, 'stopped');

  // 4. No active session / non-meter -> inactive
  assert.equal(computeSessionElapsed(null, 5000).active, false);
  assert.equal(computeSessionElapsed({ kind: 'sd', desc: {} }, 5000).active, false);
});

test('UsbMeterReadoutWindow: elapsed timer renders next to Live pill, freezes on pause, and cleans up interval on onHide/destroy', async () => {
  installMinimalDom();
  const handlers = new Map();
  let recState = 'recording';
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'TIMER1',
            sps: 10,
            streaming: true,
            rec_state: recState,
            log_session_id: 's_timer',
            log_t_start_us: 10_000_000,
            log_t_end_us: 892_000_000, // 882 s = 00:14:42
            latest: { ts_us: 892_000_000, seq: 100, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      return { ok: true };
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
  };
  const emit = (t, d) => { for (const fn of handlers.get(t) || []) fn(d); };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();

  const el = document.createElement('div');
  const win = new UsbMeterReadoutWindow(el, store);
  assert.match(win._statusSlot.innerHTML, /um-rec-timer[\s\S]*um-live-pill/, 'elapsed timer placed right next to Live pill');

  win.onShow();
  win.render();
  assert.equal(win._recTimerEl.hidden, false);
  assert.equal(win._recTimerEl.dataset.rec, 'recording');
  assert.equal(win._recTimerEl.textContent, '00:14:42');
  assert.ok(win._recTimer !== null, 'tick interval active while visible & recording');

  // Incoming live sample while recording advances logTEndUs + timer
  const b = encodeSampleBatchV2([{ tUs: 900_000_000, seq: 101, values: [5_000_000, 1_000_000, 0, 0, 0, 0] }], 6);
  emit('usb_meter.adc', { dev_id: 1, serial: 'TIMER1', ...b });
  win.render();
  assert.equal(win._recTimerEl.textContent, '00:14:50');

  // Pause -> freezes timer & stops interval
  const sess = store.meters.get(1);
  sess.desc.recState = 'paused';
  sess.stateSeq++;
  win.render();
  assert.equal(win._recTimerEl.hidden, false);
  assert.equal(win._recTimerEl.dataset.rec, 'paused');
  assert.equal(win._recTimerEl.textContent, '00:14:50');
  assert.equal(win._recTimer, null, 'interval cleared when paused');

  // Resume recording -> interval starts again; onHide clears interval cleanly
  sess.desc.recState = 'recording';
  sess.stateSeq++;
  win.render();
  assert.ok(win._recTimer !== null, 'interval restarted on resume');

  win.onHide();
  assert.equal(win._recTimer, null, 'interval cleared on onHide');

  // Re-show and destroy() -> interval cleared with zero leaks
  win.onShow();
  assert.ok(win._recTimer !== null);
  win.destroy();
  assert.equal(win._recTimer, null, 'interval cleared on destroy()');

  store.dispose();
});
