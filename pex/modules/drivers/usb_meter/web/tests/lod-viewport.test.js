import test from 'node:test';
import assert from 'node:assert/strict';

import {
  METER_AXIS,
  METER_CAP,
  TIER_BITS,
  TRANSPORT_LIMITS,
  defaultChannels,
  normalizeMeter,
  transportSubscribePolicy,
  decodeRollupBatch,
  encodeRollupBatch,
  encodeSampleBatch,
  encodeSampleBatchV2,
} from '../src/protocol.js';
import {
  TIER_BIT,
  applyHighResCap,
  chooseTier,
  chunkFromBatch,
  chunkFromRollup,
} from '../src/log/planner.js';
import { HistBudget, HistStore } from '../src/log/histstore.js';
import { coverageBands, LOADING, REFINING, NODATA } from '../src/log/bands.js';
import { buildSeries, CH_IDX_ENERGY, CH_IDX_POWER } from '../src/log/view.js';
import { ViewportLoader } from '../src/log/viewport-loader.js';
import { AdcRing } from '../src/ring.js';
import { UsbMeterStore } from '../src/state.js';

function installMinimalDom() {
  const storage = new Map();
  globalThis.localStorage = {
    getItem: (k) => (storage.has(k) ? storage.get(k) : null),
    setItem: (k, v) => storage.set(k, String(v)),
    removeItem: (k) => storage.delete(k),
    clear: () => storage.clear(),
  };
  class FakeClassList {
    constructor() { this._set = new Set(); }
    add(...a) { for (const x of a) if (x) this._set.add(x); }
    remove(...a) { for (const x of a) this._set.delete(x); }
    toggle(x, f) { if (f === undefined) { if (this._set.has(x)) this._set.delete(x); else this._set.add(x); } else if (f) this._set.add(x); else this._set.delete(x); }
    contains(x) { return this._set.has(x); }
  }
  const drawCalls = [];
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
    appendChild(c) { if (c) { c.parentNode = this; this.children.push(c); if (c.tagName === 'OPTION') this.options.push(c); } return c; }
    append(...nodes) { for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    prepend(c) { this.children.unshift(c); c.parentNode = this; }
    insertBefore(c) { return this.appendChild(c); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); }
    remove() { if (this.parentNode) this.parentNode.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; this.options = []; for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    hasAttribute(k) { return k in this.attributes; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    dispatch(ev) {
      for (const fn of this._listeners.get(ev) || []) fn({ target: this });
    }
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
        globalAlpha: 1,
        fillStyle: '',
        strokeStyle: '',
        lineWidth: 1,
        save() {},
        restore() {},
        clearRect() {},
        fillRect(...args) { drawCalls.push({ op: 'fillRect', fillStyle: this.fillStyle, alpha: this.globalAlpha, args }); },
        strokeRect() {},
        beginPath() { drawCalls.push({ op: 'beginPath' }); },
        closePath() {},
        rect() {},
        moveTo(x, y) { drawCalls.push({ op: 'moveTo', x, y }); },
        lineTo(x, y) { drawCalls.push({ op: 'lineTo', x, y }); },
        stroke() {},
        fill() { drawCalls.push({ op: 'fill', fillStyle: this.fillStyle, alpha: this.globalAlpha }); },
        fillText(txt) { drawCalls.push({ op: 'fillText', txt }); },
        translate() {},
        rotate() {},
        clip() {},
        setLineDash() {},
        createPattern: (_c, rep) => ({ pattern: rep }),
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
  return { drawCalls, storage };
}

installMinimalDom();
const { AdaptiveChartGroup, formatChannelTooltipValue } = await import('../src/chart.js');
const { UsbMeterGraphWindow } = await import('../src/windows/graph-win.js');

// ---------------------------------------------------------------------------
// 1. fmt: 4 Rollup Binary Wire Format Round-Trip
// ---------------------------------------------------------------------------

test('fmt: 4 decodeRollupBatch & chunkFromRollup: multi-channel ch_mask, d_idx gaps, negative currents, min/max preservation', () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  // ch_mask = 0x13 -> bits 0 (VBUS), 1 (IBUS), 4 (CC1) -> n_sel = 3, minmax_ch = 2
  // Record size = 3 + 2*3 + 4*2 = 17 bytes
  const t0Us = 10_000_000;
  const bucketUs = 1_000_000; // t1s
  const payload = encodeRollupBatch({
    tier: 't1s',
    bucketUs,
    t0Us,
    chMask: 0x13,
    records: [
      { idx: 5,  count: 1000, mean: [5_012_000, -1_500_000, 400_000], min: [4_850_000, -2_100_000], max: [5_210_000, -900_000] },
      { idx: 6,  count: 1000, mean: [5_000_000,    250_000, 410_000], min: [4_980_000, -100_000],   max: [5_020_000,  600_000] },
      // d_idx gap of 4 buckets (idx 6 -> idx 10)
      { idx: 10, count: 500,  mean: [20_000_000,  3_000_000, 1_650_000], min: [19_800_000, 2_500_000], max: [20_250_000, 3_400_000] },
    ],
  });

  assert.equal(payload.fmt, 4);
  assert.equal(payload.n_ch, 3);
  assert.equal(payload.minmax_ch, 2);
  assert.equal(payload.stride, 17);
  assert.equal(payload.first_idx, 5);

  const dec = decodeRollupBatch(payload, chs);
  assert.ok(dec);
  assert.equal(dec.tier, 't1s');
  assert.equal(dec.bucketUs, 1_000_000);
  assert.equal(dec.t0Us, t0Us);
  assert.equal(dec.n, 3);
  assert.deepEqual(Array.from(dec.t), [
    t0Us + 5 * bucketUs,
    t0Us + 6 * bucketUs,
    t0Us + 10 * bucketUs,
  ]);
  assert.deepEqual(Array.from(dec.count), [1000, 1000, 500]);

  // Selected channels 0, 1, 4 populated; unselected channels 2, 3, 5 are null
  assert.ok(dec.mean[0] && dec.mean[1] && dec.mean[4]);
  assert.equal(dec.mean[2], null);
  assert.equal(dec.mean[3], null);
  assert.equal(dec.mean[5], null);
  assert.ok(dec.min[0] && dec.max[0] && dec.min[1] && dec.max[1]);
  assert.equal(dec.min[4], null);

  // Quantized values round-trip accurately (within 1 LSB of 16-bit quantization)
  assert.ok(Math.abs(dec.mean[0][0] - 5.012) < 0.001);
  assert.ok(Math.abs(dec.min[0][0] - 4.850) < 0.001);
  assert.ok(Math.abs(dec.max[0][0] - 5.210) < 0.001);
  // Negative current preserved accurately
  assert.ok(Math.abs(dec.mean[1][0] - (-1.500)) < 0.001);
  assert.ok(Math.abs(dec.min[1][0] - (-2.100)) < 0.001);
  assert.ok(Math.abs(dec.max[1][0] - (-0.900)) < 0.001);
  assert.ok(Math.abs(dec.mean[4][2] - 1.650) < 0.001);

  // Constant signal (q_step === 0) decodes cleanly
  const constPayload = encodeRollupBatch({
    tier: 't10s',
    t0Us: 0,
    chMask: 0x03,
    records: [
      { idx: 0, count: 100, mean: [5_000_000, -500_000], min: [5_000_000, -500_000], max: [5_000_000, -500_000] },
    ],
  });
  assert.deepEqual(constPayload.q_step, [0, 0]);
  const constDec = decodeRollupBatch(constPayload, chs);
  assert.ok(Math.abs(constDec.mean[0][0] - 5.0) < 1e-6);
  assert.ok(Math.abs(constDec.mean[1][0] - (-0.5)) < 1e-6);

  // Cancelled response returns null cleanly
  assert.equal(decodeRollupBatch({ fmt: 4, cancelled: true }, chs), null);

  // chunkFromRollup produces complete HistStore chunk
  const chunk = chunkFromRollup(dec, chs);
  assert.equal(chunk.tier, 't1s');
  assert.equal(chunk.bucketUs, 1_000_000);
  assert.equal(chunk.tStartUs, chunk.from);
  assert.equal(chunk.tEndUs, chunk.to);
  assert.equal(chunk.n, 3);
  assert.ok(chunk.bytes > 0);

  // normalizeMeter reads tiers_mask and defaults to 0x01 for legacy firmware
  assert.equal(normalizeMeter({ dev_id: 1, model: 'KM003C', tiers_mask: 0x1f }).tiersMask, 0x1f);
  assert.equal(normalizeMeter({ dev_id: 2, model: 'KM003C' }).tiersMask, TIER_BITS.raw);
});

// ---------------------------------------------------------------------------
// 2. Transport Policies, tierBias & High-Res Cap
// ---------------------------------------------------------------------------

test('transport policies (LAN ws, WG peer_fwd, serial, BLE) & chooseTier / applyHighResCap', () => {
  assert.deepEqual(
    { maxFrame: TRANSPORT_LIMITS.ws.maxFrame, targetPts: TRANSPORT_LIMITS.ws.targetPts, maxPages: TRANSPORT_LIMITS.ws.maxPages, debounceMs: TRANSPORT_LIMITS.ws.debounceMs, queryDelayMs: TRANSPORT_LIMITS.ws.queryDelayMs, tierBias: TRANSPORT_LIMITS.ws.tierBias },
    { maxFrame: 3000, targetPts: 260, maxPages: 4, debounceMs: 150, queryDelayMs: 0, tierBias: 1.5 },
  );
  assert.deepEqual(
    { maxFrame: TRANSPORT_LIMITS.peer_fwd.maxFrame, targetPts: TRANSPORT_LIMITS.peer_fwd.targetPts, maxPages: TRANSPORT_LIMITS.peer_fwd.maxPages, debounceMs: TRANSPORT_LIMITS.peer_fwd.debounceMs, queryDelayMs: TRANSPORT_LIMITS.peer_fwd.queryDelayMs, tierBias: TRANSPORT_LIMITS.peer_fwd.tierBias },
    { maxFrame: 2048, targetPts: 200, maxPages: 3, debounceMs: 200, queryDelayMs: 25, tierBias: 2.0 },
  );
  assert.deepEqual(
    { maxFrame: TRANSPORT_LIMITS.serial.maxFrame, targetPts: TRANSPORT_LIMITS.serial.targetPts, maxPages: TRANSPORT_LIMITS.serial.maxPages, debounceMs: TRANSPORT_LIMITS.serial.debounceMs, queryDelayMs: TRANSPORT_LIMITS.serial.queryDelayMs, tierBias: TRANSPORT_LIMITS.serial.tierBias },
    { maxFrame: 1200, targetPts: 140, maxPages: 3, debounceMs: 220, queryDelayMs: 40, tierBias: 2.5 },
  );
  assert.deepEqual(
    { maxFrame: TRANSPORT_LIMITS.ble.maxFrame, targetPts: TRANSPORT_LIMITS.ble.targetPts, maxPages: TRANSPORT_LIMITS.ble.maxPages, debounceMs: TRANSPORT_LIMITS.ble.debounceMs, queryDelayMs: TRANSPORT_LIMITS.ble.queryDelayMs, tierBias: TRANSPORT_LIMITS.ble.tierBias },
    { maxFrame: 1200, targetPts: 100, maxPages: 2, debounceMs: 250, queryDelayMs: 120, tierBias: 3.5 },
  );

  // BLE tierBias (3.5) picks coarser tier earlier than LAN ws (1.5) for the same 25s @ 600px viewport
  const spanUs = 25_000_000;
  assert.equal(chooseTier(spanUs, 600, 0x1f, TRANSPORT_LIMITS.ws.tierBias), 'raw');
  assert.equal(chooseTier(spanUs, 600, 0x1f, TRANSPORT_LIMITS.ble.tierBias), 't100ms');

  // Legacy raw-only session always returns 'raw'
  assert.equal(chooseTier(3_600_000_000, 600, 0x01, 3.5), 'raw');

  // High-res disabled caps 0x1f -> 0x1c (t1s | t10s | t1m), never requesting raw or t100ms
  const capped = applyHighResCap(0x1f, false);
  assert.equal(capped, TIER_BIT.t1s | TIER_BIT.t10s | TIER_BIT.t1m);
  assert.equal(chooseTier(5_000_000, 600, capped, 1.5), 't1s');
  assert.equal(chooseTier(1_000_000, 600, capped, 1.5), 't1s');
});

// ---------------------------------------------------------------------------
// 3. ViewportLoader: Debounce, Supersede, Bounds Clamping, maxPages, Errors
// ---------------------------------------------------------------------------

test('ViewportLoader: debounce + immediate cancel/supersede, zero off-screen padding, maxPages cap, cancelled/busy never markAbsent', async () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  const hist = new HistStore({ serial: 'S1', session: 'sess1', t0Us: 10_000_000, budget: new HistBudget() });
  hist.diskListed = true;

  const source = {
    id: 'meter:1',
    kind: 'meter',
    devId: 1,
    logSessionId: 'sess1',
    tiersMask: 0x1f,
    captureT0Us: 10_000_000,
    lastLiveUs: 1_000_000_000,
    ring: new AdcRing(64),
    ringHoles: [],
    hist,
    desc: normalizeMeter({
      dev_id: 1,
      model: 'KM003C',
      serial: 'S1',
      sps: 50,
      tiers_mask: 0x1f,
      log_t_start_us: 10_000_000,
      log_t_end_us: 1_000_000_000,
    }),
  };

  const calls = [];
  let mode = 'ok';
  const loader = new ViewportLoader({
    clientId: 'tab42',
    fetchPage: async (_src, params) => {
      calls.push(params);
      await new Promise((r) => setTimeout(r, 5));
      if (mode === 'cancelled') return { cancelled: true };
      if (mode === 'busy') return { error: 'busy' };
      if (mode === 'empty') return { fmt: 4, tier: params.tier, n: 0, b64: '', done: true };
      if (mode === 'multipage') {
        const startIdx = Math.floor((params.t_start_us - 10_000_000) / 1_000_000) + params.cursor;
        return encodeRollupBatch({
          tier: params.tier,
          bucketUs: 1_000_000,
          t0Us: 10_000_000,
          chMask: params.ch_mask || 0x03,
          records: [
            { idx: startIdx, count: 50, mean: [5_000_000, 1_000_000], min: [4_900_000, 900_000], max: [5_100_000, 1_100_000] },
          ],
          cursorNext: params.cursor + 1,
          done: false, // server keeps offering more pages -> loader MUST enforce maxPages cap!
        });
      }
      const idx = Math.max(0, Math.floor((params.t_start_us - 10_000_000) / 1_000_000));
      return encodeRollupBatch({
        tier: params.tier,
        bucketUs: 1_000_000,
        t0Us: 10_000_000,
        chMask: params.ch_mask || 0x03,
        records: [
          { idx, count: 50, mean: [5_000_000, 1_000_000], min: [4_800_000, 800_000], max: [5_200_000, 1_200_000] },
        ],
        done: true,
      });
    },
  });

  const fastPolicy = { ...transportSubscribePolicy('ws', 50), debounceMs: 25, queryDelayMs: 0 };

  // Rapid pan/zoom fires 3 requests within debounce window -> first 2 cancelled immediately, only 3rd hits wire!
  const p1 = loader.request({ source, a: 100_000_000, b: 600_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy });
  const p2 = loader.request({ source, a: 200_000_000, b: 700_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy });
  // Viewport intentionally extends beyond [sessionStart=10M, sessionEnd=1000M] -> MUST clamp strictly, ZERO ±25% padding!
  const p3 = loader.request({ source, a: 0, b: 1_500_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy });

  const [r1, r2, r3] = await Promise.all([p1, p2, p3]);
  assert.equal(r1.cancelled, true);
  assert.equal(r2.cancelled, true);
  assert.equal(r3.cancelled, false);
  assert.equal(calls.length, 1, 'only final debounced viewport hit backend');
  assert.equal(calls[0].t_start_us, 10_000_000, 'clamped strictly to sessionStart (zero negative/25% padding)');
  assert.equal(calls[0].t_end_us, 1_000_000_000, 'clamped strictly to sessionEnd (zero over-padding)');
  assert.equal(calls[0].supersede, true);
  assert.equal(calls[0].client_id, 'tab42');
  assert.equal(calls[0].target_points, 260);
  assert.equal(calls[0].max_points, 260);
  assert.equal(calls[0].max_frame, 3000);

  // Strict maxPages cap under BLE policy (maxPages = 2)
  calls.length = 0;
  mode = 'multipage';
  const blePol = { ...transportSubscribePolicy('ble', 50), debounceMs: 0, queryDelayMs: 0 };
  await loader.request({ source, a: 100_000_000, b: 500_000_000, plotPx: 600, chMask: 0x03, policy: blePol, immediate: true });
  assert.equal(calls.length, 2, 'BLE hard-capped to exactly 2 pages');
  assert.equal(calls[0].max_frame, 1200);
  assert.equal(calls[0].target_points, 100);

  // res.cancelled === true NEVER calls markAbsent
  calls.length = 0;
  mode = 'cancelled';
  const rCan = await loader.request({ source, a: 600_000_000, b: 800_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy, immediate: true });
  assert.deepEqual(hist.absent.get(rCan.tier) || [], [], 'cancelled response must NOT markAbsent');

  // res.error === 'busy' NEVER calls markAbsent
  mode = 'busy';
  const rBusy = await loader.request({ source, a: 600_000_000, b: 800_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy, immediate: true });
  assert.deepEqual(hist.absent.get(rBusy.tier) || [], [], 'busy error must NOT markAbsent');

  // Clean empty historical reply (far from live tail) DOES markAbsent
  mode = 'empty';
  const rEmpty = await loader.request({ source, a: 600_000_000, b: 700_000_000, plotPx: 600, chMask: 0x03, policy: fastPolicy, immediate: true });
  assert.equal((hist.absent.get(rEmpty.tier) || []).length, 1, 'clean empty historical reply marks absent');

  hist.dispose();
});

// ---------------------------------------------------------------------------
// 4. Two-Tier Visual Loading Zones ('loading' vs 'refining') & High-Res Toggle
// ---------------------------------------------------------------------------

test('two-tier loading/refining bands & high-res toggle cap in UsbMeterStore and GraphWindow', async () => {
  installMinimalDom();
  const calls = [];
  let holdResolve = null;
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'LOD1',
            sps: 50,
            tiers_mask: 0x1f,
            log_session_id: 's_lod',
            log_t_start_us: 10_000_000,
            log_t_end_us: 1_000_000_000,
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        // Hold in-flight so we can inspect live 'refining' vs 'loading' bands mid-fetch!
        await new Promise((r) => { holdResolve = r; });
        return encodeRollupBatch({
          tier: params.tier,
          bucketUs: params.tier === 't1s' ? 1_000_000 : 100_000,
          t0Us: 10_000_000,
          chMask: 0x03,
          records: [
            { idx: 100, count: 50, mean: [5_000_000, 1_000_000], min: [4_900_000, 900_000], max: [5_100_000, 1_100_000] },
          ],
          done: true,
        });
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;

  // Seed coarse t10s fallback covering ONLY [100s .. 200s], leaving [200s .. 250s] completely empty
  const chs = sess.desc.channels;
  const coarseDec = decodeRollupBatch(encodeRollupBatch({
    tier: 't10s',
    bucketUs: 10_000_000,
    t0Us: 10_000_000,
    chMask: 0x03,
    records: Array.from({ length: 10 }, (_, i) => ({
      idx: 9 + i, // 100s..190s
      count: 500,
      mean: [5_000_000, 1_000_000],
      min: [4_800_000, 800_000],
      max: [5_200_000, 1_200_000],
    })),
  }), chs);
  sess.hist.add(chunkFromRollup(coarseDec, chs, { from: 100_000_000, to: 200_000_000 }));

  // Zoom into [100s .. 250s] (150s @ 600px -> ws tierBias 1.5 -> ideal = 250ms -> targetTier = 't100ms')
  const viewA = 100_000_000;
  const viewB = 250_000_000;
  const fetchPromise = store.requestViewport(sess, viewA, viewB, 600, { immediate: true });
  await new Promise((r) => setTimeout(r, 15));

  // Coarse fallback is returned immediately while t100ms is fetching
  const hv = store.histChunksForSession(sess, viewA, viewB, 600);
  assert.equal(hv.targetTier, 't100ms');
  assert.equal(hv.chunks.length, 0);
  assert.equal(hv.fallbackChunks.length, 1, 'instant coarse t10s fallback shown immediately');
  assert.match(sess.backlogNote, /Refining t100ms/);

  // Two-tier visual loading zones:
  //   [100s..200s] has coarse t10s -> 'refining' (NO opaque 'loading'!)
  //   [200s..250s] has NO data at all -> 'loading' (NOT 'refining'!)
  const bandsMid = store.bandsForSession(sess, viewA, viewB, 600);
  const refiningBands = bandsMid.filter((b) => b.kind === REFINING);
  const loadingBands = bandsMid.filter((b) => b.kind === LOADING);
  assert.equal(refiningBands.length, 1, 'refining overlay drawn where coarse fallback exists');
  assert.equal(refiningBands[0].from, 100_000_000);
  assert.equal(refiningBands[0].to, 200_000_000);
  assert.equal(loadingBands.length, 1, 'loading hatch drawn ONLY where no data at all exists');
  assert.equal(loadingBands[0].from, 200_000_000);
  assert.equal(loadingBands[0].to, 250_000_000);

  // Release in-flight fetch -> refining clears once done
  holdResolve?.();
  await fetchPromise;
  assert.equal(sess.backlogNote, '');
  const bandsAfter = store.bandsForSession(sess, viewA, viewB, 600);
  assert.equal(bandsAfter.filter((b) => b.kind === REFINING).length, 0, 'refining overlay cleared when done');

  // Now untick "Stream high-res on zoom" via View -> History Detail menu action (persisted in localStorage)
  const graphEl = document.createElement('div');
  const gWin = new UsbMeterGraphWindow(graphEl, store);
  assert.equal(gWin._actionStates().get('hist-hires')?.checked, true);
  await gWin._onMenuAction('hist-hires');
  assert.equal(store.highResEnabled, false);
  assert.equal(localStorage.getItem('btgw.usb_meter.highResDetail'), 'false');

  // Seed t1s over [100s..110s] and zoom tightly into 5s ([100s..105s]):
  // With high-res disabled, targetTier MUST stay capped at 't1s', ZERO wire requests, ZERO 'refining' bands!
  const t1sDec = decodeRollupBatch(encodeRollupBatch({
    tier: 't1s',
    bucketUs: 1_000_000,
    t0Us: 10_000_000,
    chMask: 0x03,
    records: Array.from({ length: 10 }, (_, i) => ({
      idx: 90 + i,
      count: 50,
      mean: [5_000_000, 1_000_000],
      min: [4_900_000, 900_000],
      max: [5_100_000, 1_100_000],
    })),
  }), chs);
  sess.hist.add(chunkFromRollup(t1sDec, chs, { from: 100_000_000, to: 110_000_000 }));

  const callsBefore = calls.filter((c) => c.op === 'usb_meter.log_query').length;
  const cappedRes = await store.requestViewport(sess, 100_000_000, 105_000_000, 600, { immediate: true });
  assert.equal(cappedRes.tier, 't1s', 'capped to t1s (never requests raw or t100ms)');
  assert.equal(calls.filter((c) => c.op === 'usb_meter.log_query').length, callsBefore, 'zero network queries when coarse t1s already covers');
  const cappedBands = store.bandsForSession(sess, 100_000_000, 105_000_000, 600);
  assert.equal(cappedBands.filter((b) => b.kind === REFINING).length, 0, 'zero refining bands for disabled high-res tiers');

  gWin.dispose();
  store.dispose();
});

// ---------------------------------------------------------------------------
// 5. Lazy openSdSession: 1 Overview Query vs 24+32 Sequential Pages
// ---------------------------------------------------------------------------

test('openSdSession: constructs HistStore-backed session lazily and issues only 1 overview query (no eager PD dump)', async () => {
  const calls = [];
  const ws = {
    connected: true,
    transport: 'ble',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.log_query') {
        return encodeRollupBatch({
          tier: params.tier || 't1m',
          bucketUs: 60_000_000,
          t0Us: 1_000_000,
          chMask: 0x03,
          records: [
            { idx: 0, count: 3000, mean: [5_000_000, 1_000_000], min: [4_800_000, 500_000], max: [5_200_000, 1_500_000] },
            { idx: 1, count: 3000, mean: [9_000_000, 2_000_000], min: [8_900_000, 1_800_000], max: [9_100_000, 2_200_000] },
          ],
          cursorNext: 2,
          done: false, // even if more pages exist, lazy open overview is capped to 1 page!
        });
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  const sess = await store.openSdSession({
    serial: 'KM3-99',
    session_id: 's_24h',
    model: 'KM003C',
    source: 'sd',
    has_pd: true,
    t_start_us: 1_000_000,
    t_end_us: 86_401_000_000, // 24h session
    tiers_mask: 0x1f,
    samples: 4_320_000,
  });

  await new Promise((r) => setTimeout(r, 20));
  assert.ok(sess);
  assert.equal(sess.kind, 'sd');
  assert.equal(sess.tiersMask, 0x1f);
  assert.equal(sess.ring.n, 0, 'SD session never dumps into ring');
  assert.ok(sess.hist, 'SD session is HistStore-backed');

  const logCalls = calls.filter((c) => c.op === 'usb_meter.log_query');
  const pdCalls = calls.filter((c) => c.op === 'usb_meter.pd_query');
  assert.equal(logCalls.length, 1, 'lazy openSdSession issues exactly 1 overview log_query (not 24)');
  assert.equal(logCalls[0].params.tier, 't1m', '24h overview selects t1m tier');
  assert.equal(pdCalls.length, 0, 'no eager 32-page PD dump on openSdSession');
  assert.equal(sess.hist.query('t1m', 1_000_000, 86_401_000_000).length, 1, 'overview rollup stored in HistStore');

  store.dispose();
});

// ---------------------------------------------------------------------------
// 6. History <-> Live-Stream Seam on Page Load Mid-Stream (Zero Gap!)
// ---------------------------------------------------------------------------

test('page-load mid-stream seam: status.log_t_end_us 2s behind ringStart fetches & stitches seam with zero NaN gap', async () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  const calls = [];
  const handlers = new Map();
  let seamReturnEmptyFirst = true;

  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'SEAM1',
            sps: 50,
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x01,
            log_session_id: 's_seam',
            log_t_start_us: 10_000_000,
            log_t_end_us: 98_000_000, // 2.0 s behind live ringStart (100.0 s)!
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        if (seamReturnEmptyFirst) {
          seamReturnEmptyFirst = false;
          // Simulate SD not yet flushed for near-live span -> must NOT poison markAbsent!
          return { n_ch: 6, b64: '', done: true };
        }
        // Return 50 SPS samples sealing [90.0s .. 99.98s] right up to ringStart = 100.0s
        const samples = [];
        for (let t = Math.max(90_000_000, params.t_start_us); t < Math.min(100_000_000, params.t_end_us); t += 20_000) {
          samples.push({ tUs: t, seq: Math.round(t / 20_000), values: [5_000_000, 1_000_000, 0, 0, 0, 0] });
        }
        return { ...encodeSampleBatchV2(samples, 6), done: true };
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

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;

  // Live stream starts at t = 100.0s (2 seconds ahead of stale status.log_t_end_us = 98.0s!)
  const liveSamples = [];
  for (let i = 0; i < 20; i++) {
    liveSamples.push({ tUs: 100_000_000 + i * 20_000, seq: 5000 + i, values: [5_000_000, 1_000_000, 0, 0, 0, 0] });
  }
  emit('usb_meter.adc', { dev_id: 1, serial: 'SEAM1', ...encodeSampleBatchV2(liveSamples, 6) });
  await new Promise((r) => setTimeout(r, 20));

  // 1st automatic seam request requested all the way past log_t_end_us (98s) to ringStart (100s) + overlap!
  const q1 = calls.find((c) => c.op === 'usb_meter.log_query');
  assert.ok(q1, 'first live sample automatically triggered seam request');
  assert.ok(q1.params.t_end_us >= 100_000_000, `seam request must reach ringStart (100s), got ${q1.params.t_end_us}`);
  assert.deepEqual(sess.hist.absent.get('raw') || [], [], 'near-live empty reply MUST NOT call markAbsent');

  // 2nd request (e.g. after SD flushes / viewport refresh) seals [90s .. 100s] cleanly
  await store.requestViewport(sess, 90_000_000, 100_400_000, 600, { immediate: true });
  const histChunks = sess.hist.query('raw', 90_000_000, 100_400_000);
  assert.equal(histChunks.length, 1);

  // buildSeries stitches history [90.0s .. 99.98s] + live ring [100.0s .. 100.38s] with ZERO NaN gap!
  const series = buildSeries({
    a: 90_000_000,
    b: 100_380_000,
    t0Us: 10_000_000,
    plotPx: 600,
    channels: [0, 1],
    ring: sess.ring,
    chunks: histChunks,
    breaks: store.bandsForSession(sess, 90_000_000, 100_380_000, 600),
  });
  const nanCount = Array.from(series.ys[0]).filter(Number.isNaN).length;
  assert.equal(nanCount, 0, 'history <-> live-stream seam has ZERO NaN gap');
  assert.equal(series.points, 520);

  store.dispose();
});

// ---------------------------------------------------------------------------
// 7. buildSeries + chart.js: Envelopes, Auto-Y Spike Inclusion, Throttled Live, Wh, Tooltip
// ---------------------------------------------------------------------------

test('buildSeries & chart.js: yMin/yMax envelopes, auto-Y spike inclusion, liveIsThrottled raw override, Wh on rollup, tooltip spread', () => {
  const { drawCalls } = installMinimalDom();
  const chs = defaultChannels({ cc: true, dpdm: true });
  const t0 = 1_000_000;

  // 1. Rollup t10s chunk with 10 V * 2 A = 20 W over 360 s (36 buckets) AND a transient 14.5 V spike in bucket 10
  const records = Array.from({ length: 36 }, (_, i) => ({
    idx: i,
    count: 1000,
    mean: [10_000_000, 2_000_000],
    min: [i === 10 ? 7_500_000 : 9_900_000, 1_900_000],
    max: [i === 10 ? 14_500_000 : 10_100_000, 2_100_000],
  }));
  const rollupChunk = chunkFromRollup(
    decodeRollupBatch(encodeRollupBatch({ tier: 't10s', bucketUs: 10_000_000, t0Us: t0, chMask: 0x03, records }), chs),
    chs,
  );

  const sRollup = buildSeries({
    a: t0,
    b: t0 + 360_000_000,
    t0Us: t0,
    plotPx: 600,
    channels: [0, 1, CH_IDX_POWER, CH_IDX_ENERGY],
    nCh: 6,
    chunks: [rollupChunk],
    ring: null,
  });

  // Auto-Y loMap / hiMap MUST include transient spike (7.5 V .. 14.5 V), not just mean (10 V)!
  assert.ok(sRollup.loMap.get(0) <= 7.51, `auto-Y lo must include 7.5V trough, got ${sRollup.loMap.get(0)}`);
  assert.ok(sRollup.hiMap.get(0) >= 14.49, `auto-Y hi must include 14.5V spike, got ${sRollup.hiMap.get(0)}`);
  assert.ok(sRollup.yMinMap.get(0) && sRollup.yMaxMap.get(0));
  assert.ok(Math.abs(sRollup.yMaxMap.get(0)[10] - 14.5) < 0.01);

  // Wh integration across t10s rollup chunks (bucket width 10s > default 5s maxGapSec!) works seamlessly:
  // 20 W * 350 s (from center of bucket 0 to center of bucket 35) / 3600 = 1.9444 Wh
  const whArr = sRollup.ysMap.get(CH_IDX_ENERGY);
  assert.ok(whArr && whArr.length === 36);
  const expectedWh = (20 * 350) / 3600;
  assert.ok(Math.abs(whArr[35] - expectedWh) < 0.01, `rollup Wh expected ${expectedWh.toFixed(4)}, got ${whArr[35]}`);

  // 2. Dense raw boxcar-bucketing preserves raw transient spikes in yMinMap / yMaxMap & loMap / hiMap
  const denseRing = new AdcRing(2048);
  for (let i = 0; i < 1500; i++) {
    const v = i === 750 ? 18_000_000 : 5_000_000;
    denseRing.push({ tUs: t0 + i * 1000, seq: i, vbusUv: v, iUa: 1_000_000 });
  }
  const sDense = buildSeries({
    a: t0,
    b: t0 + 1_500_000,
    t0Us: t0,
    plotPx: 200,
    channels: [0, 1],
    ring: denseRing,
    chunks: [],
  });
  assert.equal(sDense.bucketed, true);
  assert.ok(sDense.hiMap.get(0) >= 17.99, `dense raw auto-Y must preserve 18V spike, got ${sDense.hiMap.get(0)}`);
  assert.ok(Array.from(sDense.yMaxMap.get(0)).some((v) => v >= 17.99));

  // 3. liveIsThrottled: cached raw HistStore chunk BEATS throttled 5 SPS live ring!
  const throttledRing = new AdcRing(64);
  for (let i = 0; i < 5; i++) {
    throttledRing.push({ tUs: t0 + i * 200_000, seq: i, vbusUv: 5_000_000, iUa: 500_000 });
  }
  const fullRateRaw = chunkFromBatch([
    { tUs: t0 + 200_000, seq: 10, values: [12_000_000, 2_000_000, 0, 0, 0, 0] },
    { tUs: t0 + 250_000, seq: 11, values: [12_000_000, 2_000_000, 0, 0, 0, 0] },
    { tUs: t0 + 300_000, seq: 12, values: [12_000_000, 2_000_000, 0, 0, 0, 0] },
  ], chs, { from: t0 + 200_000, to: t0 + 400_000, t0Us: t0, tier: 'raw' });

  const sThrottled = buildSeries({
    a: t0,
    b: t0 + 800_000,
    t0Us: t0,
    plotPx: 400,
    channels: [0],
    ring: throttledRing,
    chunks: [fullRateRaw],
    liveIsThrottled: true,
  });
  const valsThrottled = Array.from(sThrottled.ys[0]).filter(Number.isFinite);
  assert.ok(valsThrottled.includes(12), 'cached raw beats throttled live ring');
  assert.ok(valsThrottled.includes(5), 'throttled live ring still fills uncovered spans');

  // 4. Tooltip formatting with (min–max) spread vs zero spread
  const vbusSpec = { label: 'VBUS', unit: 'V', decimals: 4 };
  assert.equal(
    formatChannelTooltipValue(vbusSpec, METER_AXIS.VOLT, 5.012, 4.85, 5.21),
    '5.0120 V (4.850–5.210)',
  );
  assert.equal(
    formatChannelTooltipValue(vbusSpec, METER_AXIS.VOLT, 5.012, 5.012, 5.012),
    '5.0120 V',
  );

  // 5. AdaptiveChartGroup renders translucent (alpha = 0.18) envelope polygon & fires onViewChange on Live zoom-out
  const viewChanges = [];
  const chart = new AdaptiveChartGroup(document.createElement('div'), {
    onViewChange: (v) => viewChanges.push(v),
  });
  chart.setSchema(chs);
  chart.histProvider = () => ({ chunks: [rollupChunk], fallbackChunks: [], liveIsThrottled: false });
  chart.bandsProvider = () => [{ from: t0, to: t0 + 100_000_000, kind: REFINING }];
  chart.showWholeRange(360);
  assert.equal(viewChanges.length, 1, 'showWholeRange notifies onViewChange');

  drawCalls.length = 0;
  chart.update(null, t0, null, null);
  const voltSub = chart.subplots.find((s) => s.group.key === 'volt' || s.group.key === 'vi');
  assert.ok(voltSub.envelopes.some((e) => e.s.id === 'vbus'), 'envelope populated for VBUS spread');
  assert.ok(voltSub.yRange[1] >= 14.5, 'chart subplot Y-range accommodates spike');

  // Exercise _drawEnvelopes directly with mock uPlot context -> verifies alpha = 0.18 fill
  const mockCtx = document.createElement('canvas').getContext('2d');
  drawCalls.length = 0;
  chart._drawEnvelopes({
    ctx: mockCtx,
    bbox: { left: 0, top: 0, width: 600, height: 200 },
    valToPos: (v) => v * 10,
  }, voltSub);
  const envFills = drawCalls.filter((d) => d.op === 'fill' && Math.abs(d.alpha - 0.18) < 1e-6);
  assert.ok(envFills.length >= 1, 'envelope filled with alpha = 0.18');

  // Live-mode zoom-out via setWindowSeconds MUST emit onViewChange even while live === true!
  viewChanges.length = 0;
  chart.live = true;
  chart._xMax = 100;
  chart._xMin = 90;
  chart.setWindowSeconds(3600);
  assert.equal(chart.live, true);
  assert.equal(viewChanges.length, 1, 'Live-mode zoom-out triggers onViewChange for ViewportLoader');
  assert.equal(viewChanges[0].live, true);
  assert.equal(viewChanges[0].spanSeconds, 3600);

  chart.destroy();
});

// ---------------------------------------------------------------------------
// 8. Folded Rollups, Edge Neighbors, Coarse-First + Newest-First, & Rate Controls
// ---------------------------------------------------------------------------

test('folded fmt:4 rollups (fold_stride=3) & zoomed coarse fallback never produce invisible line or false nodata', () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  const t0 = 10_000_000;

  // 1. Folded t1s payload: bucket_us=1s, fold_stride=3 -> records spaced 3s apart
  const foldedPayload = encodeRollupBatch({
    tier: 't1s',
    bucketUs: 1_000_000,
    t0Us: t0,
    chMask: 0x03,
    records: Array.from({ length: 10 }, (_, i) => ({
      idx: i * 3,
      count: 30,
      mean: [5_000_000, 1_000_000],
      min: [4_900_000, 900_000],
      max: [5_100_000, 1_100_000],
    })),
  });
  foldedPayload.fold_stride = 3;
  const dec = decodeRollupBatch(foldedPayload, chs);
  assert.equal(dec.foldStride, 3);
  assert.equal(dec.effectiveBucketUs, 3_000_000);
  const foldedChunk = chunkFromRollup(dec, chs);
  assert.equal(foldedChunk.bucketUs, 3_000_000);

  // Even mixed with a 10 SPS live ring at the right seam, folded t1s MUST have ZERO NaN gaps!
  const ring = new AdcRing(64);
  for (let i = 0; i < 20; i++) {
    ring.push({ tUs: t0 + 30_000_000 + i * 100_000, seq: i, vbusUv: 5_000_000, iUa: 1_000_000 });
  }
  const breaks = coverageBands({
    a: t0,
    b: t0 + 32_000_000,
    t0Us: t0,
    ringStart: ring.timeAt(0),
    logged: true,
    chunks: [foldedChunk],
    gapUs: 3_000_000,
  });
  assert.equal(breaks.filter((b) => b.kind === NODATA).length, 0, 'folded t1s has zero false nodata bands');
  const sFold = buildSeries({
    a: t0,
    b: t0 + 32_000_000,
    t0Us: t0,
    plotPx: 600,
    channels: [0, 1],
    ring,
    chunks: [foldedChunk],
    breaks,
  });
  assert.equal(Array.from(sFold.ys[0]).filter(Number.isNaN).length, 0, 'folded t1s has zero NaN gaps');

  // 2. Zooming tightly between two coarse t10s buckets ([201s..204s]) MUST include left & right
  //    neighbor points so uPlot draws a visible connecting line (never blank with no loading zone!)
  const t10sChunk = chunkFromRollup(decodeRollupBatch(encodeRollupBatch({
    tier: 't10s',
    bucketUs: 10_000_000,
    t0Us: 0,
    chMask: 0x03,
    records: [
      { idx: 19, count: 100, mean: [5_000_000, 1_000_000], min: [4_900_000, 900_000], max: [5_100_000, 1_100_000] },
      { idx: 20, count: 100, mean: [5_000_000, 1_000_000], min: [4_900_000, 900_000], max: [5_100_000, 1_100_000] },
      { idx: 21, count: 100, mean: [5_000_000, 1_000_000], min: [4_900_000, 900_000], max: [5_100_000, 1_100_000] },
    ],
  }), chs), chs);
  const sZoom = buildSeries({
    a: 201_000_000,
    b: 204_000_000,
    t0Us: 0,
    plotPx: 600,
    channels: [0],
    chunks: [],
    fallbackChunks: [t10sChunk],
    ring: null,
  });
  assert.ok(sZoom.xs.length >= 2, `zooming between coarse buckets must include >= 2 neighbor points, got ${sZoom.xs.length}`);
  assert.equal(Array.from(sZoom.ys[0]).filter(Number.isNaN).length, 0);
});

test('ViewportLoader: coarse-first overview + newest-first order:desc + GraphWindow rate dropdown & tier tick boxes', async () => {
  installMinimalDom();
  const chs = defaultChannels({ cc: true, dpdm: true });
  const calls = [];
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'NF1',
            sps: 10,
            rates: [2, 10, 50, 1000],
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1d, // raw | t1s | t10s | t1m
            log_session_id: 's_nf',
            log_t_start_us: 0,
            log_t_end_us: 120_000_000,
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        if (params.tier === 't1s') {
          return {
            ...encodeRollupBatch({
              tier: 't1s',
              bucketUs: 1_000_000,
              t0Us: 0,
              chMask: 0x03,
              records: Array.from({ length: 20 }, (_, i) => ({
                idx: 40 + i,
                count: 10,
                mean: [5_000_000, 1_000_000],
                min: [4_900_000, 900_000],
                max: [5_100_000, 1_100_000],
              })),
              done: true,
            }),
            order: 'desc',
          };
        }
        // Raw desc: page 0 returns newest [50s..60s], page 1 returns older [40s..50s]
        if (params.cursor === 0) {
          return {
            b64: encodeSampleBatch([
              { tUs: 50_000_000, seq: 500, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
              { tUs: 59_900_000, seq: 599, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            ], 6),
            n_ch: 6,
            order: 'desc',
            cursor_next: 100,
            done: false,
          };
        }
        return {
          b64: encodeSampleBatch([
            { tUs: 40_000_000, seq: 400, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            { tUs: 49_900_000, seq: 499, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          ], 6),
          n_ch: 6,
          order: 'desc',
          cursor_next: 0,
          done: true,
        };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;

  // Request blank 20s raw viewport [40s..60s] -> MUST load coarse t1s overview FIRST, then raw newest-first!
  await store.requestViewport(sess, 40_000_000, 60_000_000, 600, { immediate: true });
  const qCalls = calls.filter((c) => c.op === 'usb_meter.log_query');
  assert.equal(qCalls.length, 3, '1 coarse t1s overview + 2 raw desc pages');
  assert.equal(qCalls[0].params.tier, 't1s', 'starts with coarse overview tier first');
  assert.equal(qCalls[0].params.order, 'desc');
  assert.equal(qCalls[1].params.tier, 'raw');
  assert.equal(qCalls[1].params.order, 'desc');
  assert.equal(qCalls[1].params.cursor, 0);
  assert.equal(qCalls[2].params.cursor, 100);
  assert.deepEqual(sess.hist.covered('raw'), [[40_000_000, 60_000_000]], 'raw desc pages stitched into contiguous [40s..60s]');

  // GraphWindow exposes standardized MenuBar (File, Data, View, Logging, Help) with live Sample Rate submenu & tier toggles
  const gWin = new UsbMeterGraphWindow(document.createElement('div'), store);
  assert.ok(gWin.menuBar, 'GraphWindow mounts MenuBar');
  const states = gWin._actionStates();
  assert.equal(states.get('rate:10')?.checked, true, 'Data -> Sample Rate reflects current 10 SPS');
  assert.equal(states.get('rate:1000')?.checked, false);
  assert.equal(states.get('ind-energy-own')?.disabled, true, 'Total Computed Energy (Wh) own-graph toggle is greyed out when unticked in Channels');
  assert.equal(states.get('ind-power-own')?.disabled, true, 'Computed Power (W) own-graph toggle is greyed out when unticked in Channels');
  assert.equal(states.get('live')?.checked, true, 'View -> Follow Live synced with corner Live button');
  assert.equal(gWin._liveBtn.attributes['aria-pressed'], 'true');

  // Ticking Energy (Wh) in Channels enables Total Computed Energy (Wh) on Own Graph
  await gWin._onMenuAction('ch:energy_wh');
  assert.equal(gWin._actionStates().get('ind-energy-own')?.disabled, false, 'Enabling Energy (Wh) in Channels enables own-graph toggle');

  // Corner Live button toggles Follow Live in lock-step with View -> Follow Live
  gWin._liveBtn.dispatch('click');
  assert.equal(gWin.chart.live, false);
  assert.equal(gWin._actionStates().get('live')?.checked, false);
  await gWin._onMenuAction('live');
  assert.equal(gWin.chart.live, true);
  assert.equal(gWin._liveBtn.attributes['aria-pressed'], 'true');

  // Logging -> Restart Recording requires confirm dialog
  let confirmed = 0;
  let logActions = [];
  const origLogCtrl = store.logControl.bind(store);
  store.logControl = async (_id, act) => { logActions.push(act); };
  gWin._confirm = async () => { confirmed++; return false; };
  await gWin._onMenuAction('rec-restart');
  assert.equal(confirmed, 1);
  assert.deepEqual(logActions, [], 'cancelling Restart Recording confirm dialog sends no logControl');
  gWin._confirm = async () => { confirmed++; return true; };
  await gWin._onMenuAction('rec-restart');
  assert.equal(confirmed, 2);
  assert.ok(logActions.includes('restart'), 'confirming Restart Recording sends atomic restart');
  store.logControl = origLogCtrl;

  // Unticking 'raw' and 't1s' restricts effectiveTiersMask to t10s | t1m
  store.setTierEnabled('raw', false);
  store.setTierEnabled('t1s', false);
  assert.equal(store.effectiveTiersMask(sess), TIER_BIT.t10s | TIER_BIT.t1m);
  assert.equal(store.isTierEnabled('raw'), false);
  assert.equal(store.isTierEnabled('t10s'), true);

  gWin.dispose();
  store.dispose();
});

test('narrow interior gap with coarse t10s fallback shows loading band (no blank hole), never leaks coarse spikes, and auto-heals', async () => {
  installMinimalDom();
  const chs = defaultChannels({ cc: true, dpdm: true });
  const t0 = 0;

  // Reproduce exact Screenshot #2 geometry:
  //   raw HistStore covers [7964s .. 7987.2s]
  //   live ring covers     [7992.6s .. 8009.5s]
  //   t10s fallback covers [7960s .. 8010s] (bucket midpoints 7965, 7975, 7985, 7995, 8005 -> ZERO inside 7987.2..7992.6!)
  const rawPts = [];
  for (let ms = 7964000; ms <= 7987200; ms += 100) {
    rawPts.push({ tUs: ms * 1000, seq: ms, values: [20_000_000, 1_200_000, 0, 0, 0, 0] });
  }
  const rawChunk = chunkFromBatch(rawPts, chs, { from: 7964_000_000, to: 7987_200_001, t0Us: t0, tier: 'raw' });

  const t10sDec = decodeRollupBatch(encodeRollupBatch({
    tier: 't10s',
    bucketUs: 10_000_000,
    t0Us: 0,
    chMask: 0x03,
    records: [796, 797, 798, 799, 800].map((idx) => ({
      idx,
      count: 100,
      mean: [15_000_000, 500_000], // distinct value (15V) to detect coarse leakage into 20V raw/ring!
      min: [14_900_000, 450_000],
      max: [15_100_000, 550_000],
    })),
  }), chs);
  const t10sChunk = chunkFromRollup(t10sDec, chs, { from: 7960_000_000, to: 8010_000_000, t0Us: t0 });

  const ring = new AdcRing(512);
  for (let ms = 7992600; ms <= 8009500; ms += 100) {
    ring.push({ tUs: ms * 1000, seq: ms, vbusUv: 20_000_000, iUa: 1_200_000 });
  }

  // 1. coverageBands MUST emit a 'loading' band for [7987.2s .. 7992.6s] — t10s has 0 midpoints in that gap!
  const bands = coverageBands({
    a: 7964_000_000,
    b: 8009_500_000,
    t0Us: t0,
    ringStart: 7992_600_000,
    logged: true,
    chunks: [rawChunk],
    fallbackChunks: [t10sChunk],
    gapUs: 2_000_000,
  });
  const loading = bands.filter((b) => b.kind === LOADING);
  assert.equal(loading.length, 1, 'narrow gap with zero t10s midpoints MUST show loading band');
  assert.ok(loading[0].from <= 7987_300_000 && loading[0].to >= 7992_500_000, `expected loading over [7987.2..7992.6], got ${JSON.stringify(loading)}`);

  // 2. buildSeries MUST NOT leak t10s points (15V at 7985s / 7995s) into raw/ring regions (20V)!
  const ser = buildSeries({
    a: 7964_000_000,
    b: 8009_500_000,
    t0Us: t0,
    plotPx: 800,
    channels: [0],
    ring,
    chunks: [rawChunk],
    fallbackChunks: [t10sChunk],
    breaks: bands,
  });
  for (let i = 0; i < ser.ys[0].length; i++) {
    const v = ser.ys[0][i];
    if (Number.isFinite(v)) {
      assert.ok(Math.abs(v - 20.0) < 0.01, `coarse fallback 15V leaked into high-res series at x=${ser.xs[i]}: v=${v}`);
    }
  }

  // 3. Full store + GraphWindow auto-heal fetches [7987.2s .. 7992.6s] on render() and eliminates the gap
  const gapQueries = [];
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'HEAL1',
            sps: 10,
            rates: [2, 10, 50, 1000],
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1d,
            log_session_id: 's_heal',
            log_t_start_us: 1_000_000,
            log_t_end_us: 8010_000_000,
          }],
        };
      }
      if (op === 'usb_meter.log_query') {
        gapQueries.push(params);
        if (params.tier === 't1s') {
          return {
            ...encodeRollupBatch({
              tier: 't1s',
              bucketUs: 1_000_000,
              t0Us: 0,
              chMask: 0x03,
              records: [7987, 7988, 7989, 7990, 7991, 7992].map((idx) => ({
                idx,
                count: 10,
                mean: [20_000_000, 1_200_000],
                min: [19_900_000, 1_100_000],
                max: [20_100_000, 1_300_000],
              })),
              done: true,
            }),
            order: 'desc',
          };
        }
        const fill = [];
        for (let ms = 7987200; ms <= 7992600; ms += 100) {
          fill.push({ tUs: ms * 1000, seq: ms, values: [20_000_000, 1_200_000, 0, 0, 0, 0] });
        }
        return { b64: encodeSampleBatch(fill, 6), n_ch: 6, order: 'desc', cursor_next: 0, done: true };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;
  sess.initialBackfillDone = true;
  sess.liveSeamSealed = true;
  sess.hist.add(rawChunk);
  sess.hist.add(t10sChunk);
  for (let ms = 7992600; ms <= 8009500; ms += 100) {
    sess.ring.pushSample(ms * 1000, ms, [20_000_000, 1_200_000, 0, 0, 0, 0], 0, 0);
  }
  sess.lastLiveUs = 8009_500_000;

  const gWin = new UsbMeterGraphWindow(document.createElement('div'), store);
  gWin._visible = true;
  gWin.chart.live = false;
  gWin.chart._xMin = 7963;
  gWin.chart._xMax = 8008.5;
  gWin.chart.dirty = true;
  gWin.render();

  await new Promise((r) => setTimeout(r, 40));
  assert.ok(gapQueries.some((q) => q.tier === 'raw'), 'auto-heal MUST fetch missing raw gap');
  const postBands = store.bandsForSession(sess, 7964_000_000, 8009_500_000, 800);
  assert.equal(postBands.length, 0, `expected zero bands after auto-heal, got ${JSON.stringify(postBands)}`);

  gWin.dispose();
  store.dispose();
});

test('internal batch gap tracked in ringHoles, partial _execLogSlice never over-stamps chunk.to, and pumpBackfill auto-retries', async () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  let bfCalls = 0;
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'BF1',
            sps: 10,
            rates: [2, 10, 50, 1000],
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1d,
            log_session_id: 's_bf',
            log_t_start_us: 1_000_000,
            log_t_end_us: 30_000_000,
          }],
        };
      }
      if (op === 'usb_meter.log_query') {
        bfCalls++;
        if (bfCalls === 1) {
          // Simulate partial/truncated response (!done, only first half of hole returned)
          return {
            b64: encodeSampleBatch([
              { tUs: 10_100_000, seq: 101, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
              { tUs: 12_500_000, seq: 125, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            ], 6),
            n_ch: 6,
            cursor_next: 25,
            done: false,
          };
        }
        // Second retry fills the remainder [12.5s .. 15.4s]
        return {
          b64: encodeSampleBatch([
            { tUs: 12_600_000, seq: 126, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            { tUs: 15_300_000, seq: 153, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          ], 6),
          n_ch: 6,
          cursor_next: 0,
          done: true,
        };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.liveSeamSealed = true;
  sess.initialBackfillDone = true;

  // Push a single batch that contains an internal 5.4 s gap [10.0s .. 15.4s]
  const batchB64 = encodeSampleBatch([
    { tUs: 9_900_000, seq: 99, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
    { tUs: 10_000_000, seq: 100, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
    { tUs: 15_400_000, seq: 154, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
  ], 6);

  // Cap maxPages=1 on first slice via policy override? Wait: _execLogSlice stops when cursor_next<=cursor or maxPages;
  // here ws returns done:false with cursor_next=25, so page 0..3 would see bfCalls>=2 automatically!
  // Let's verify both internal gap detection AND complete hole coverage with zero un-covered tail!
  store._onSamples({ dev_id: 1, b64: batchB64, n_ch: 6 });
  assert.equal(sess.ringHoles.length, 1, 'internal batch gap MUST be recorded in ringHoles');
  assert.deepEqual(sess.ringHoles[0], [10_000_000, 15_400_000]);

  await new Promise((r) => setTimeout(r, 220));
  assert.ok(bfCalls >= 2, `pumpBackfill should fetch all pages until hole is covered (calls=${bfCalls})`);
  const cov = sess.hist.covered('raw');
  assert.equal(cov.length, 1, `expected contiguous raw coverage across hole, got ${JSON.stringify(cov)}`);
  assert.ok(cov[0][0] <= 10_000_001 && cov[0][1] >= 15_400_000, `hole [10s..15.4s] must be fully covered, got ${JSON.stringify(cov)}`);

  // Also directly test _execLogSlice with maxPages=1 + done:false -> chunk.to MUST stop at dataEnd, NOT hi!
  const store2 = new UsbMeterStore({
    ws: {
      connected: true,
      transport: 'ws',
      call: async (op) => {
        if (op === 'usb_meter.status') {
          return {
            sd: { state: 'ok', auto_log: true },
            meters: [{
              dev_id: 2, model: 'KM003C', serial: 'BF2', sps: 10, streaming: true,
              rec_state: 'recording', log_session_id: 's_bf2', log_t_start_us: 1_000_000, log_t_end_us: 50_000_000,
            }],
          };
        }
        return {
          b64: encodeSampleBatch([
            { tUs: 20_000_000, seq: 200, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            { tUs: 22_000_000, seq: 220, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          ], 6),
          n_ch: 6,
          cursor_next: 21,
          done: false,
        };
      },
      on: () => () => {},
    },
    addWindow() {},
    removeWindow() {},
  }, {});
  await store2.refreshAll();
  const s2 = store2.meters.get(2);
  await store2._execLogSlice(s2, 20_000_000, 30_000_000, { maxPages: 1, maxPoints: 20 });
  const c2 = s2.hist.query('raw', 20_000_000, 30_000_000);
  assert.equal(c2.length, 1);
  assert.equal(c2[0].to, 22_000_001, 'truncated _execLogSlice (!reachedEnd) MUST NOT stamp chunk.to=hi');

  store2.dispose();
  store.dispose();
});

test('1000 SPS seq-jump detects 60 ms dropped WS frame, triggers SD backfill, and steps down adaptiveMaxSps on sustained drops', async () => {
  const subCalls = [];
  const backfillCalls = [];
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'WG1K',
            sps: 1000,
            rates: [2, 10, 50, 1000],
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1f,
            log_session_id: 's_wg1k',
            log_t_start_us: 1_000_000,
            log_t_end_us: 2_000_000,
          }],
        };
      }
      if (op === 'usb_meter.subscribe') {
        subCalls.push(params);
        return { subscribed: true };
      }
      if (op === 'usb_meter.log_query') {
        backfillCalls.push(params);
        const pts = [];
        for (let t = params.t_start_us; t <= params.t_end_us; t += 10_000) {
          pts.push({ tUs: t, seq: Math.floor(t / 1000), values: [5_000_000, 1_000_000, 0, 0, 0, 0] });
        }
        return { b64: encodeSampleBatch(pts, 6), n_ch: 6, cursor_next: 0, done: true };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.liveSeamSealed = true;
  sess.initialBackfillDone = true;
  store.acquireLease('graph', 1);

  // Batch 1: consecutive seq 100..101 (t = 1_100_000 .. 1_101_000)
  store._onSamples({
    dev_id: 1,
    b64: encodeSampleBatch([
      { tUs: 1_100_000, seq: 100, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
      { tUs: 1_101_000, seq: 101, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
    ], 6),
    n_ch: 6,
  });
  assert.equal(sess.ringHoles.length, 0);

  // Drop 60 ms WS frame (seq 102..161 missing!); next batch starts at seq 162 (t = 1_162_000)
  store._onSamples({
    dev_id: 1,
    b64: encodeSampleBatch([
      { tUs: 1_162_000, seq: 162, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
      { tUs: 1_163_000, seq: 163, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
    ], 6),
    n_ch: 6,
  });
  assert.equal(sess.ringHoles.length, 1, '60 ms seq drop MUST be recorded in ringHoles');
  assert.deepEqual(sess.ringHoles[0], [1_101_000, 1_162_000]);

  // Two more rapid seq drops within 5 s -> adaptiveMaxSps steps down to 200 SPS
  store._onSamples({
    dev_id: 1,
    b64: encodeSampleBatch([{ tUs: 1_260_000, seq: 260, values: [5_000_000, 1_000_000, 0, 0, 0, 0] }], 6),
    n_ch: 6,
  });
  store._onSamples({
    dev_id: 1,
    b64: encodeSampleBatch([{ tUs: 1_340_000, seq: 340, values: [5_000_000, 1_000_000, 0, 0, 0, 0] }], 6),
    n_ch: 6,
  });
  await new Promise((r) => setTimeout(r, 80));

  assert.equal(sess.adaptiveMaxSps, 200, 'sustained 1000 SPS WS drops MUST step down adaptiveMaxSps to 200');
  assert.ok(subCalls.some((c) => c.max_sps === 200), 'usb_meter.subscribe re-issued with capped max_sps=200');
  assert.ok(backfillCalls.length >= 1, 'dropped 60 ms frame triggered SD backfill');

  store.dispose();
});

// ---------------------------------------------------------------------------
// 9. Zoom-Aware Active Cancellation, Data Retention, Backfill Gating & LAN WS Proxy
// ---------------------------------------------------------------------------

test('zooming out mid-load cancels in-flight fine async SD query, retains already-received points, and immediately loads coarse tier', async () => {
  installMinimalDom();
  const handlers = new Map();
  const queries = [];
  let nextQid = 1;
  let stalledRawQid = 0;
  let coarseQid = 0;

  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'ZOOM1',
            sps: 50,
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1f,
            log_session_id: 's_zoom1',
            log_t_start_us: 0,
            log_t_end_us: 7_200_000_000, // 2h session
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        queries.push(params);
        const qid = nextQid++;
        if (params.tier === 'raw' && params.cursor === 0) {
          // Page 0 of raw returns quickly with real samples + more pages pending
          return {
            b64: encodeSampleBatch([
              { tUs: 1_005_000_000, seq: 100, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
              { tUs: 1_009_000_000, seq: 300, values: [5_100_000, 1_100_000, 0, 0, 0, 0] },
            ], 6),
            n_ch: 6,
            order: 'desc',
            cursor_next: 50,
            done: false,
          };
        }
        if (params.tier === 'raw' && params.cursor === 50) {
          // Page 1 of raw is a slow async SD scan (never finishes quickly on its own!)
          stalledRawQid = qid;
          return { pending: true, query_id: qid };
        }
        if (params.tier === 't10s') {
          coarseQid = qid;
          return { pending: true, query_id: qid };
        }
        return { fmt: 4, tier: params.tier, n: 0, b64: '', done: true };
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

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;
  // Seed coarse t1s so raw skips overview and goes straight to raw page 0 -> page 1
  const t1sDec = decodeRollupBatch(encodeRollupBatch({
    tier: 't1s',
    bucketUs: 1_000_000,
    t0Us: 0,
    chMask: 0x03,
    records: Array.from({ length: 10 }, (_, i) => ({
      idx: 1000 + i,
      count: 50,
      mean: [5_000_000, 1_000_000],
      min: [4_900_000, 900_000],
      max: [5_100_000, 1_100_000],
    })),
  }), sess.desc.channels);
  sess.hist.add(chunkFromRollup(t1sDec, sess.desc.channels, { from: 1_000_000_000, to: 1_010_000_000 }));

  // 1. Start loading raw over [1000s .. 1010s] -> page 0 arrives, page 1 stalls in _waitAsyncQuery
  const rawPromise = store.requestViewport(sess, 1_000_000_000, 1_010_000_000, 600, { immediate: true });
  await new Promise((r) => setTimeout(r, 20));
  assert.ok(stalledRawQid > 0, 'raw page 1 is in-flight waiting on async SD scan');
  assert.equal(sess.hist.query('raw', 1_000_000_000, 1_010_000_000).length, 1, 'page 0 raw chunk cached');
  assert.match(sess.backlogNote, /raw/);

  // 2. User ZOOMS OUT to 2 hours [0 .. 7200s] (targetTier = 't10s') WHILE raw page 1 is still stalled!
  const zoomOutT0 = Date.now();
  const coarsePromise = store.requestViewport(sess, 0, 7_200_000_000, 600, { immediate: true });
  const rawRes = await rawPromise;
  const cancelElapsedMs = Date.now() - zoomOutT0;

  assert.equal(rawRes.cancelled, true, 'in-flight raw fetch cancelled immediately on zoom-out');
  assert.ok(cancelElapsedMs < 200, `raw fetch must cancel immediately without waiting for stalled SD query (${cancelElapsedMs}ms)`);

  // Coarse t10s query MUST be dispatched immediately with supersede:true (NOT blocked behind stalled raw!)
  await new Promise((r) => setTimeout(r, 20));
  assert.ok(coarseQid > 0, 'coarse t10s query dispatched immediately while old raw query was stalled');
  const coarseCall = queries.find((q) => q.tier === 't10s');
  assert.ok(coarseCall && coarseCall.supersede === true, 'coarse query sends supersede:true to abort board SD scan');
  assert.match(sess.backlogNote, /t10s/, 'UI loading indicator reflects new coarse tier, not stale raw');

  // 3. Even if a late valid raw chunk arrives for the cancelled raw page 1 right before board processed supersede,
  //    accept & retain those points in HistStore cleanly without corrupting status or requesting raw page 2!
  emit('usb_meter.log_chunk', {
    query_id: stalledRawQid,
    b64: encodeSampleBatch([
      { tUs: 1_001_000_000, seq: 10, values: [5_050_000, 1_050_000, 0, 0, 0, 0] },
      { tUs: 1_004_000_000, seq: 90, values: [5_060_000, 1_060_000, 0, 0, 0, 0] },
    ], 6),
    n_ch: 6,
    order: 'desc',
    cursor_next: 100,
    done: false,
  });
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(queries.filter((q) => q.tier === 'raw').length, 2, 'ZERO follow-up raw pages issued after cancel');
  assert.equal(sess.hist.query('raw', 1_000_000_000, 1_010_000_000).length, 2, 'both page 0 and late-arrived raw points retained in cache');
  assert.deepEqual(sess.hist.absent.get('raw') || [], [], 'cancelled raw never poisons markAbsent');

  // 4. Complete coarse t10s chunk -> renders cleanly and clears loading status
  emit('usb_meter.log_chunk', {
    query_id: coarseQid,
    ...encodeRollupBatch({
      tier: 't10s',
      bucketUs: 10_000_000,
      t0Us: 0,
      chMask: 0x03,
      records: [0, 100, 300, 719].map((idx) => ({
        idx,
        count: 500,
        mean: [5_000_000, 1_000_000],
        min: [4_900_000, 900_000],
        max: [5_100_000, 1_100_000],
      })),
      done: true,
    }),
    order: 'desc',
  });
  const coarseRes = await coarsePromise;
  assert.equal(coarseRes.cancelled, false);
  assert.equal(coarseRes.tier, 't10s');
  assert.equal(sess.backlogNote, '', 'status indicator cleared cleanly');
  assert.equal(sess.hist.query('t10s', 0, 7_200_000_000).length, 1, 'coarse t10s stored');

  store.dispose();
});

test('zooming in mid-load cancels stale coarse query, panning off-viewport cancels stale fetch, and pumpBackfill skips raw when zoomed out', async () => {
  installMinimalDom();
  const handlers = new Map();
  const queries = [];
  let nextQid = 1;
  let coarseQid = 0;

  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'ZOOM2',
            sps: 50,
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1f,
            log_session_id: 's_zoom2',
            log_t_start_us: 0,
            log_t_end_us: 36_000_000_000, // 10h
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        queries.push(params);
        const qid = nextQid++;
        if (params.tier === 't1m' || (params.tier === 't10s' && params.t_start_us >= 10_000_000_000)) {
          coarseQid = qid;
          return { pending: true, query_id: qid };
        }
        if (params.tier === 't10s') {
          return encodeRollupBatch({
            tier: 't10s',
            bucketUs: 10_000_000,
            t0Us: 0,
            chMask: 0x03,
            records: [{ idx: 50, count: 500, mean: [5_000_000, 1_000_000], min: [5_000_000, 1_000_000], max: [5_000_000, 1_000_000] }],
            done: true,
          });
        }
        if (params.tier === 't100ms') {
          return encodeRollupBatch({
            tier: 't100ms',
            bucketUs: 100_000,
            t0Us: 0,
            chMask: 0x03,
            records: [{ idx: 5000, count: 5, mean: [5_000_000, 1_000_000], min: [5_000_000, 1_000_000], max: [5_000_000, 1_000_000] }],
            done: true,
          });
        }
        return {
          b64: encodeSampleBatch([
            { tUs: params.t_start_us + 10_000, seq: 1, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          ], 6),
          n_ch: 6,
          done: true,
        };
      }
      return { ok: true };
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;

  // 1. Start slow 10h coarse t1m load -> zoom tightly into 100s [500s..600s] (t100ms) mid-load!
  const pCoarse = store.requestViewport(sess, 0, 36_000_000_000, 600, { immediate: true });
  await new Promise((r) => setTimeout(r, 15));
  assert.ok(coarseQid > 0, 'coarse t1m query in-flight');

  const pFine = store.requestViewport(sess, 500_000_000, 600_000_000, 600, { immediate: true });
  const [rCoarse, rFine] = await Promise.all([pCoarse, pFine]);
  assert.equal(rCoarse.cancelled, true, 'stale coarse query cancelled on zoom-in');
  assert.equal(rFine.cancelled, false);
  assert.equal(rFine.tier, 't100ms', 'switched immediately to finer t100ms band');

  // 2. Off-viewport cancellation via cancelIfIrrelevant when panning away
  queries.length = 0;
  const pLeft = store.requestViewport(sess, 10_000_000_000, 15_000_000_000, 600, { immediate: true });
  await new Promise((r) => setTimeout(r, 15));
  assert.ok(store.viewportLoader.getActiveFetch(sess.id), 'left-viewport fetch active');
  const didCancel = store.viewportLoader.cancelIfIrrelevant(sess.id, 25_000_000_000, 30_000_000_000, 't10s');
  assert.equal(didCancel, true, 'panning to disjoint range cancels off-viewport fetch immediately');
  const rLeft = await pLeft;
  assert.equal(rLeft.cancelled, true);
  assert.equal(sess.backlogNote, '', 'status cleared after off-viewport cancel');

  // 3. pumpBackfill MUST NOT fetch 'raw' when zoomed out to 1h (t10s) or when hole is off-viewport!
  queries.length = 0;
  sess.ring.pushSample(500_000, 1, [5_000_000, 1_000_000, 0, 0, 0, 0], 0, 0);
  sess.ring.pushSample(6_000_000, 200, [5_000_000, 1_000_000, 0, 0, 0, 0], 0, 0);
  sess.ringHoles.push([1_000_000, 5_000_000]);
  store.setViewWindow(0, 7_200_000_000, 600); // zoomed out to 2h (t10s)
  const bfZoomedOut = await store.pumpBackfill(1);
  assert.equal(bfZoomedOut, 0, 'pumpBackfill skips raw fetch when zoomed out to t10s');
  assert.equal(queries.filter((q) => q.tier === 'raw').length, 0, 'zero raw backfill queries while zoomed out');

  // Zoomed in to raw, but hole [1s..5s] is OFF-VIEWPORT ([100s..110s]) -> still skipped!
  store.setViewWindow(100_000_000, 110_000_000, 600);
  const bfOffView = await store.pumpBackfill(1);
  assert.equal(bfOffView, 0, 'pumpBackfill skips off-viewport ringHole');
  assert.equal(queries.filter((q) => q.tier === 'raw').length, 0);

  // Zoomed in to raw AND hole [1s..5s] IS visible ([0..10s]) -> backfill runs!
  store.setViewWindow(0, 10_000_000, 600);
  const bfVisible = await store.pumpBackfill(1);
  assert.equal(bfVisible, 1, 'pumpBackfill fills visible raw ringHole');

  store.dispose();
});

test('LAN WebSocket proxy (peer_fwd, 100-180ms RTT): zoom-out preempts slow fine RPC, keeps late points, coalesces bursts, and lowers zoom-to-samples latency', async () => {
  installMinimalDom();
  const handlers = new Map();
  const rpcLog = [];
  let peerBusyOnce = true;

  // Simulated scoped LAN WebSocket proxy (`ws.scope('bench-pico')`) with realistic RTT!
  const ws = {
    connected: true,
    transport: 'ws',
    _node: 'bench-pico',
    call: async (op, params) => {
      const sentAt = Date.now();
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'PROXY1',
            sps: 1000, // high-rate 1000 SPS meter accessed over LAN WS proxy!
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1f,
            log_session_id: 's_proxy1',
            log_t_start_us: 1_000_000,
            log_t_end_us: 28_801_000_000, // 8h
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        rpcLog.push({ op, params, sentAt });
        // Obsolete fine-zoom RPC has high 180ms proxy+SD latency
        if (params.tier === 'raw') {
          await new Promise((r) => setTimeout(r, 180));
          return {
            b64: encodeSampleBatch([
              { tUs: params.t_start_us + 50_000, seq: 50, values: [9_000_000, 2_000_000, 0, 0, 0, 0] },
              { tUs: params.t_start_us + 100_000, seq: 100, values: [9_050_000, 2_050_000, 0, 0, 0, 0] },
            ], 6),
            n_ch: 6,
            order: 'desc',
            cursor_next: 200,
            done: false,
          };
        }
        // Simulate one transient peer_fwd_busy on the first coarse retry to verify fast proxy recovery
        if (params.tier === 't10s' && peerBusyOnce) {
          peerBusyOnce = false;
          await new Promise((r) => setTimeout(r, 20));
          const err = new Error('proxy busy');
          err.code = 'peer_fwd_busy';
          throw err;
        }
        // Normal LAN WS proxy RTT (~90ms) for coarse rollup
        await new Promise((r) => setTimeout(r, 90));
        const bUs = params.tier === 't1m' ? 60_000_000 : (params.tier === 't10s' ? 10_000_000 : (params.tier === 't1s' ? 1_000_000 : 100_000));
        return {
          ...encodeRollupBatch({
            tier: params.tier,
            bucketUs: bUs,
            t0Us: 0,
            chMask: 0x03,
            records: [0, 1, 2, 3].map((i) => ({
              idx: Math.floor(params.t_start_us / bUs) + i,
              count: 1000,
              mean: [9_000_000, 2_000_000],
              min: [8_900_000, 1_900_000],
              max: [9_100_000, 2_100_000],
            })),
            done: true,
          }),
          order: 'desc',
        };
      }
      return { ok: true };
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
  };

  const store = new UsbMeterStore({ peerName: 'bench-pico', ws, addWindow() {}, removeWindow() {} }, {});
  assert.equal(store.transport, 'peer_fwd', 'scoped peer WS detected as peer_fwd');
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;

  // 1. Wide desktop screen (1440px) at 1000 SPS zoomed to 10s MUST choose t100ms (not 10,000 raw pts!),
  //    and 1s chooses raw (1,000 raw pts, actually displayable!).
  const hvWide10s = store.histChunksForSession(sess, 1_000_000_000, 1_010_000_000, 1440);
  assert.equal(hvWide10s.targetTier, 't100ms', '1000 SPS @ 10s on 1440px desktop selects t100ms instead of flooding raw');
  const hvWide1s = store.histChunksForSession(sess, 1_000_000_000, 1_001_000_000, 1440);
  assert.equal(hvWide1s.targetTier, 'raw', '1000 SPS @ 1s selects raw for visible detail');

  // 2. Start a slow 1s raw RPC over LAN WS proxy (180ms RTT); 15ms later user zooms out to 1h (t10s)!
  const pRaw = store.requestViewport(sess, 1_000_000_000, 1_001_000_000, 1440, { immediate: true });
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(rpcLog.filter((r) => r.params.tier === 'raw').length, 1, 'fine raw RPC is in flight across LAN proxy');

  const zoomOutAt = Date.now();
  const pCoarse = store.requestViewport(sess, 0, 3_600_000_000, 1440, { immediate: false });
  const rawResult = await pRaw;
  assert.equal(rawResult.cancelled, true, 'in-flight raw RPC detached & cancelled immediately on zoom-out');

  const coarseResult = await pCoarse;
  const firstCoarseSent = rpcLog.find((r) => r.params.tier === 't10s');
  assert.ok(firstCoarseSent, 'coarse t10s RPC dispatched');
  const dispatchLatencyMs = firstCoarseSent.sentAt - zoomOutAt;
  assert.ok(
    dispatchLatencyMs < 130,
    `coarse zoom-out dispatch latency (${dispatchLatencyMs}ms) MUST NOT block on 180ms obsolete raw RPC or 200ms legacy debounce`,
  );
  assert.equal(coarseResult.cancelled, false);
  assert.equal(coarseResult.tier, 't10s');
  assert.equal(sess.hist.query('t10s', 0, 3_600_000_000).length, 1, 'coarse t10s loaded & ready to render');

  // Wait for the obsolete in-flight 180ms raw RPC response to finish arriving across the proxy ->
  // its already-received valid points MUST be retained in cache without triggering raw page 2!
  await new Promise((r) => setTimeout(r, 120));
  assert.equal(rpcLog.filter((r) => r.params.tier === 'raw').length, 1, 'no follow-up raw pages triggered after late reply');
  assert.equal(sess.hist.query('raw', 1_000_000_000, 1_001_000_000).length, 1, 'late-arrived raw points retained cleanly in cache');
  assert.equal(sess.backlogNote, '', 'status remains clean after late raw arrival');

  // 3. Rapid wheel zoom burst over LAN WS proxy (5 ticks spaced 15ms apart: 10s -> 1m -> 5m -> 30m -> 8h)
  //    MUST coalesce into ONLY ONE final 't1m' RPC with low post-burst dispatch latency!
  rpcLog.length = 0;
  const burstSpans = [10_000_000, 60_000_000, 300_000_000, 1_800_000_000, 28_800_000_000];
  const burstPromises = [];
  let lastTickAt = 0;
  for (const sp of burstSpans) {
    lastTickAt = Date.now();
    burstPromises.push(store.requestViewport(sess, 1_000_000, 1_000_000 + sp, 1440));
    await new Promise((r) => setTimeout(r, 15));
  }
  const burstResults = await Promise.all(burstPromises);
  for (let i = 0; i < burstSpans.length - 1; i++) {
    assert.equal(burstResults[i].cancelled, true, `intermediate burst tick ${i} cancelled`);
  }
  assert.equal(burstResults[burstSpans.length - 1].cancelled, false);
  assert.equal(rpcLog.length, 1, 'rapid zoom burst sent ONLY 1 RPC for the final zoom level');
  assert.equal(rpcLog[0].params.tier, 't1m', 'final 8h zoom level selected t1m');
  const burstDispatchMs = rpcLog[0].sentAt - lastTickAt;
  assert.ok(burstDispatchMs < 150, `post-burst dispatch latency (${burstDispatchMs}ms) is snappy (< 150ms vs old 200ms+)`);

  store.dispose();
});

test('UsbMeterGraphWindow: zoom-out cancels continuation timer & updates lastView immediately; slider release loads immediately', async () => {
  installMinimalDom();
  const calls = [];
  const ws = {
    connected: true,
    transport: 'ws',
    _node: 'lan-proxy-peer',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          sd: { state: 'ok', auto_log: true },
          meters: [{
            dev_id: 1,
            model: 'KM003C',
            serial: 'GWIN1',
            sps: 50,
            streaming: true,
            rec_state: 'recording',
            tiers_mask: 0x1f,
            log_session_id: 's_gwin1',
            log_t_start_us: 0,
            log_t_end_us: 7_200_000_000,
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        calls.push(params);
        if (params.tier === 'raw') {
          const tSample = Math.max(params.t_start_us + 100_000, params.t_end_us - (params.cursor + 1) * 50_000);
          return {
            b64: encodeSampleBatch([
              { tUs: tSample, seq: 100 + params.cursor, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
            ], 6),
            n_ch: 6,
            order: 'desc',
            cursor_next: params.cursor + 10,
            done: false,
          };
        }
        const bUs = params.tier === 't1m' ? 60_000_000 : (params.tier === 't10s' ? 10_000_000 : 1_000_000);
        return {
          ...encodeRollupBatch({
            tier: params.tier,
            bucketUs: bUs,
            t0Us: 0,
            chMask: 0x03,
            records: [
              { idx: 0, count: 100, mean: [5_000_000, 1_000_000], min: [5_000_000, 1_000_000], max: [5_000_000, 1_000_000] },
            ],
            done: true,
          }),
          order: 'desc',
        };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ peerName: 'lan-proxy-peer', ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  sess.hist.diskListed = true;
  sess.initialBackfillDone = true;
  sess.liveSeamSealed = true;

  const gWin = new UsbMeterGraphWindow(document.createElement('div'), store);
  gWin._visible = true;
  gWin.chart._captureT0Us = 0;
  gWin.chart.live = false;
  gWin.chart._xMin = 3000;
  gWin.chart._xMax = 3010;
  gWin.chart.lastView = { a: 3_000_000_000, b: 3_010_000_000, plotPx: 600 };

  // Start a multi-wave raw load (done:false -> schedules _continueTimer after maxPages)
  const pRaw = gWin._requestViewportWithContinue(sess, 3_000_000_000, 3_010_000_000, 600, {
    chMask: 0x03,
    immediate: true,
  });
  await pRaw;
  assert.ok(gWin._continueTimer, 'raw multi-wave continuation timer scheduled');

  // Now zoom out via chart._zoomAround BEFORE render() runs -> lastView MUST update immediately,
  // _continueTimer MUST cancel, and NO more raw queries may fire!
  const rawCallsBeforeZoomOut = calls.filter((c) => c.tier === 'raw').length;
  gWin.chart._zoomAround(3005, 360); // 10s * 360 = 3600s (1h -> t10s on peer_fwd)
  assert.equal(gWin._continueTimer, null, 'zoom-out immediately cancels pending raw continuation timer');
  assert.ok(gWin.chart.lastView.b - gWin.chart.lastView.a >= 3_500_000_000, 'chart.lastView updated immediately on zoom before render()');

  // Slider release ('change') triggers immediate load (0ms debounce) for the new coarse tier
  const t0 = Date.now();
  gWin._slider.dispatch('change');
  await new Promise((r) => setTimeout(r, 40));
  assert.equal(calls.filter((c) => c.tier === 'raw').length, rawCallsBeforeZoomOut, 'zero obsolete raw continuation calls after zoom-out');
  assert.ok(calls.some((c) => c.tier === 't10s'), 'coarse t10s loaded immediately on zoom-out');
  assert.ok(Date.now() - t0 < 120);

  gWin.dispose();
  store.dispose();
});
