import { test } from 'node:test';
import assert from 'node:assert/strict';
import { ViewportLoader, TIER_BIT } from '../src/log/viewport-loader.js';
import { HistStore, HistBudget } from '../src/log/histstore.js';
import { coverageBands, LOADING, NODATA } from '../src/log/bands.js';
import { SampleRing } from '../src/ring.js';
import { UsbMeterStore } from '../src/state.js';

const CH = [
  { id: 'vbus', label: 'VBUS', unit: 'V', axis: 0, scale: 1e-6, decimals: 3, defaultOn: true },
  { id: 'ibus', label: 'IBUS', unit: 'A', axis: 1, scale: 1e-6, decimals: 3, defaultOn: true },
];

test('phone-resume: unflushed near-live tail never starves older paused-gap history span', async () => {
  const budget = new HistBudget(4 * 1024 * 1024);
  const store = new HistStore(budget, 'dev1');
  const ring = new SampleRing(CH, 1024);

  // Pre-pause live samples: 100s..110s; phone paused 110s..200s; resumed live at 200s..202s
  const pre = [];
  for (let s = 100; s <= 110; s++) pre.push({ tUs: s * 1e6, v: [5.0, 1.0] });
  for (let s = 200; s <= 202; s++) pre.push({ tUs: s * 1e6, v: [5.0, 1.0] });
  ring.mergeSortedBatch(pre);

  const source = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    desc: { serial: 'S1', sps: 10, channels: CH, logTStartUs: 100e6, logTEndUs: 202e6, recState: 'recording', tiersMask: TIER_BIT.raw | TIER_BIT.t1s },
    ring,
    ringHoles: [
      [110e6, 170e6], // older paused span (already on SD!)
      [198e6, 200e6], // near-live unflushed sliver (within 8s of 202s!)
    ],
    hist: store,
    lastLiveUs: 202e6,
    captureT0Us: 100e6,
  };

  const queriedSpans = [];
  const vl = new ViewportLoader({
    fetchPage: async (_src, params) => {
      queriedSpans.push([params.t_start_us, params.t_end_us]);
      // Near-live sliver returns empty (not flushed to SD yet!)
      if (params.t_start_us >= 195e6) {
        return { ok: true, tier: params.tier, done: true, samples: [] };
      }
      // Older paused span returns real data!
      const samples = [];
      for (let s = 110; s <= 170; s++) samples.push({ tUs: s * 1e6, v: [5.1, 1.2] });
      return { ok: true, tier: 'raw', done: true, samples };
    },
  });

  // 1st request hits newest sliver (198..200s), gets empty near-live reply -> cools down sliver
  const r1 = await vl.request({
    source, a: 100e6, b: 202e6, plotPx: 1200,
    policy: { transport: 'ws', debounceMs: 0, maxPages: 1, targetPts: 1000 },
    allowedTiersMask: TIER_BIT.raw,
    immediate: true,
  });
  assert.equal(r1.fetched, 0);
  assert.ok(r1.remaining >= 1);

  // 2nd request MUST skip cooled-down near-live sliver and immediately load older paused span (110..170s)!
  const r2 = await vl.request({
    source, a: 100e6, b: 202e6, plotPx: 1200,
    policy: { transport: 'ws', debounceMs: 0, maxPages: 1, targetPts: 1000 },
    allowedTiersMask: TIER_BIT.raw,
    immediate: true,
  });
  assert.ok(r2.fetched > 50, `expected older paused span to load instead of being starved, got ${r2.fetched}`);
  assert.ok(queriedSpans.some(([f, t]) => f <= 111e6 && t >= 169e6), `queried older span: ${JSON.stringify(queriedSpans)}`);
});

test('phone-resume: old (>8s) genuinely empty gap settles to nodata even while recording, never stuck as loading', async () => {
  const listeners = new Map();
  const ws = {
    connected: true,
    transport: 'ws',
    on: (ev, fn) => {
      if (!listeners.has(ev)) listeners.set(ev, new Set());
      listeners.get(ev).add(fn);
      return () => listeners.get(ev).delete(fn);
    },
    call: async (op) => {
      if (op === 'usb_meter.log_query') return { ok: true, tier: 'raw', done: true, samples: [] };
      return { ok: true };
    },
  };
  const app = { ws, bus: ws, prefs: {}, addWindow() {}, removeWindow() {} };
  const meterStore = new UsbMeterStore(app);
  const { default: _unused, ...graphDeps } = await import('../src/graph-bundle.js').catch(() => ({}));
  // Wire minimal graph deps directly from tsgraph
  const vlMod = await import('../src/log/viewport-loader.js');
  const hsMod = await import('../src/log/histstore.js');
  const plMod = await import('../src/log/planner.js');
  const bdMod = await import('../src/log/bands.js');
  meterStore.attachGraphDeps({
    ViewportLoader: vlMod.ViewportLoader,
    HistStore: hsMod.HistStore,
    HistBudget: hsMod.HistBudget,
    chooseViewportTier: vlMod.chooseViewportTier,
    nextRequest: plMod.nextRequest,
    chunkFromBatch: plMod.chunkFromBatch,
    coverageBands: bdMod.coverageBands,
    holeUs: bdMod.holeUs,
    sourceTiersMask: vlMod.sourceTiersMask,
    TIER_BIT: vlMod.TIER_BIT,
  });

  meterStore._upsertMeter({
    dev_id: 1, serial: 'KM1', model: 'KM003C', sps: 10,
    channels: CH, rec_state: 'recording', log_session_id: 'sess1',
    log_t_start_us: 100e6, log_t_end_us: 300e6,
    tiers_mask: vlMod.TIER_BIT.raw,
  });
  const sess = meterStore.meters.get(1);
  // Pre-pause 100..110s, old gap 110..150s (>150s behind live tail at 300s!), live 150..300s
  const pts = [];
  for (let s = 100; s <= 110; s++) pts.push({ tUs: s * 1e6, v: [5.0, 1.0] });
  for (let s = 150; s <= 300; s++) pts.push({ tUs: s * 1e6, v: [5.0, 1.0] });
  sess.ring.mergeSortedBatch(pts);
  sess.ringHoles.push([110e6, 150e6]);
  sess.lastLiveUs = 300e6;
  meterStore.setViewWindow(100e6, 160e6, 800);

  await meterStore.pumpBackfill(1);
  // Second slice (automatically scheduled after 120ms without burning retry budget)
  await new Promise((r) => setTimeout(r, 220));
  assert.equal(meterStore._backfillRetries.get(1) || 0, 0, 'absent-marking counts as progress, burning 0 retries');

  const bands = coverageBands({
    a: 100e6, b: 160e6, t0Us: 100e6, tEndUs: 300e6,
    ringStart: sess.ring.timeAt(0),
    ringHoles: sess.ringHoles,
    chunks: sess.hist.query('raw', 100e6, 160e6),
    absent: sess.hist.absent.get('raw') || [],
    logged: true,
  });
  assert.equal(bands.some((b) => b.kind === LOADING), false, `old empty gap must NOT remain stuck as loading: ${JSON.stringify(bands)}`);
  assert.equal(bands.some((b) => b.kind === NODATA), true, 'old empty gap settles cleanly to nodata');
  meterStore.dispose();
});

test('phone-resume: lagged t100ms near-live tail falls back to raw RAM ring immediately (no stuck loading band)', async () => {
  const budget = new HistBudget(4 * 1024 * 1024);
  const store = new HistStore(budget, 'dev1');
  const ring = new SampleRing(CH, 1024);

  const pts = [];
  for (let s = 100; s <= 110; s++) pts.push({ tUs: s * 1e6, v: [19.9, 2.9] });
  for (let s = 200; s <= 202; s++) pts.push({ tUs: s * 1e6, v: [19.9, 2.9] });
  ring.mergeSortedBatch(pts);

  const source = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    desc: { serial: 'S1', sps: 10, channels: CH, logTStartUs: 100e6, logTEndUs: 202e6, recState: 'recording', tiersMask: TIER_BIT.raw | TIER_BIT.t100ms },
    ring,
    ringHoles: [[192e6, 200e6]], // 8s gap right inside t100ms SD flush lag window!
    hist: store,
    lastLiveUs: 202e6,
    captureT0Us: 100e6,
  };

  const tiersQueried = [];
  const vl = new ViewportLoader({
    fetchPage: async (_src, params) => {
      tiersQueried.push(params.tier);
      if (params.tier === 't100ms') {
        // SD t100ms hasn't flushed 192..200s yet
        return { ok: true, tier: 't100ms', done: true, samples: [] };
      }
      // Board RAM raw ring has 192..200s immediately!
      const samples = [];
      for (let s = 192; s <= 200; s++) samples.push({ tUs: s * 1e6, v: [19.9, 2.9] });
      return { ok: true, tier: 'raw', source: 'ram', done: true, samples };
    },
  });

  const res = await vl.request({
    source, a: 100e6, b: 202e6, plotPx: 400,
    policy: { transport: 'ws', debounceMs: 0, maxPages: 1, targetPts: 200 },
    allowedTiersMask: TIER_BIT.raw | TIER_BIT.t100ms,
    immediate: true,
  });
  assert.ok(tiersQueried.includes('t100ms'), 'queried t100ms first');
  assert.ok(tiersQueried.includes('raw'), 'fell back to raw RAM ring for unflushed near-live gap');
  assert.ok(res.fetched >= 8, `loaded raw RAM fallback points: ${res.fetched}`);

  const bands = coverageBands({
    a: 100e6, b: 202e6, t0Us: 100e6, tEndUs: 202e6,
    ringStart: ring.timeAt(0),
    ringHoles: source.ringHoles,
    chunks: store.query('t100ms', 100e6, 202e6),
    fallbackChunks: store.query('raw', 100e6, 202e6),
    absent: store.absent.get('t100ms') || [],
    logged: true,
  });
  assert.equal(bands.some((b) => b.kind === LOADING), false, `RAM fallback clears loading band immediately: ${JSON.stringify(bands)}`);
});
