import test from 'node:test';
import assert from 'node:assert/strict';

import {
  METER_CAP,
  TRANSPORT_LIMITS,
  transportSubscribePolicy,
  decodePdEvent,
  encodeSampleBatch,
  defaultChannels,
} from '../src/protocol.js';
import { UsbMeterStore } from '../src/state.js';

function installMinimalDom() {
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
      this.clientWidth = 600;
      this.clientHeight = 240;
      this.offsetParent = {};
      this._listeners = new Map();
    }
    appendChild(c) { if (c) { c.parentNode = this; this.children.push(c); } return c; }
    append(...nodes) { for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    prepend(c) { this.children.unshift(c); c.parentNode = this; }
    insertBefore(c) { return this.appendChild(c); }
    removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); }
    remove() { if (this.parentNode) this.parentNode.removeChild(this); }
    replaceChildren(...nodes) { this.children = []; for (const n of nodes) if (n && typeof n === 'object') this.appendChild(n); }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    hasAttribute(k) { return k in this.attributes; }
    addEventListener(ev, fn) {
      if (!this._listeners.has(ev)) this._listeners.set(ev, new Set());
      this._listeners.get(ev).add(fn);
    }
    removeEventListener(ev, fn) { this._listeners.get(ev)?.delete(fn); }
    querySelector() { return new FakeEl('div'); }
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
}

installMinimalDom();
const {
  WINDOW_OPTIONS,
  MIN_SPAN_SECONDS,
  MAX_SPAN_SECONDS,
  computePinchRange,
  resolveAxisYRange,
  detectOffscreenClipping,
  AdaptiveChartGroup,
} = await import('../src/chart.js');
const { formatSpanLabel, nearestWindowIndex } = await import('../src/windows/graph-win.js');

test('pinch-to-zoom math: affine zoom + pan, span clamping, and Live-mode right-anchored zoom', () => {
  // Rejects finger distance < 8px
  assert.equal(computePinchRange({ xMin: 0, xMax: 10, prevDist: 5, curDist: 20 }), null);
  assert.equal(computePinchRange({ xMin: 0, xMax: 10, prevDist: 20, curDist: 7 }), null);

  // Paused mode: 2x zoom-in centered at midpoint 0.5 + pan midpoint to 0.75
  // Anchor before = 10 + 0.5 * 20 = 20. New span = 10. Anchor must land at frac 0.75 -> xMin = 20 - 7.5 = 12.5, xMax = 22.5
  const paused = computePinchRange({
    xMin: 10,
    xMax: 30,
    live: false,
    prevMidFrac: 0.5,
    curMidFrac: 0.75,
    prevDist: 100,
    curDist: 200,
  });
  assert.equal(paused.live, false);
  assert.equal(paused.spanSeconds, 10);
  assert.equal(paused.xMin, 12.5);
  assert.equal(paused.xMax, 22.5);

  // Live mode: stays right-anchored at xMax = 100, updates span without pausing
  const liveZoom = computePinchRange({
    xMin: 90,
    xMax: 100,
    live: true,
    prevMidFrac: 0.3,
    curMidFrac: 0.7,
    prevDist: 100,
    curDist: 250,
  });
  assert.equal(liveZoom.live, true);
  assert.equal(liveZoom.xMax, 100);
  assert.equal(liveZoom.spanSeconds, 4);
  assert.equal(liveZoom.xMin, 96);

  // Clamping to [MIN_SPAN_SECONDS (0.05), MAX_SPAN_SECONDS (86400)]
  const clampedMin = computePinchRange({ xMin: 0, xMax: 1, live: true, prevDist: 10, curDist: 10000 });
  assert.equal(clampedMin.spanSeconds, MIN_SPAN_SECONDS);
  assert.equal(MIN_SPAN_SECONDS, 0.05);

  const clampedMax = computePinchRange({ xMin: 0, xMax: 3600, live: true, prevDist: 10000, curDist: 10 });
  assert.equal(clampedMax.spanSeconds, MAX_SPAN_SECONDS);
  assert.equal(MAX_SPAN_SECONDS, 86400);
});

test('AdaptiveChartGroup: Live wheel/pinch zoom stays Live while pan exits Live; window formatter & slider index', () => {
  installMinimalDom();
  const liveEvents = [];
  const winEvents = [];
  const plotEl = document.createElement('div');
  const chart = new AdaptiveChartGroup(plotEl, {
    onLiveChange: (live) => liveEvents.push(live),
    onWindowChange: (s) => winEvents.push(s),
  });
  chart.setSchema(defaultChannels({ cc: true, dpdm: true }));
  chart._xMin = 90;
  chart._xMax = 100;
  chart.windowSeconds = 10;
  chart.live = true;

  // Wheel zoom in Live mode stays Live and right-anchored
  chart._zoomAround(95, 0.5);
  assert.equal(chart.live, true);
  assert.equal(chart.xMax, 100);
  assert.equal(chart.xMin, 95);
  assert.equal(chart.windowSeconds, 5);
  assert.deepEqual(liveEvents, []);
  assert.deepEqual(winEvents, [5]);

  // Pinch zoom in Live mode stays Live and right-anchored
  chart._applyPinch(0.4, 0.6, 100, 200);
  assert.equal(chart.live, true);
  assert.equal(chart.xMax, 100);
  assert.equal(chart.windowSeconds, 2.5);
  assert.deepEqual(winEvents, [5, 2.5]);

  // 1-finger horizontal pan exits Live mode
  chart._panBy(-1);
  assert.equal(chart.live, false);
  assert.deepEqual(liveEvents, [false]);

  chart.destroy();

  // Slider label formatting & log-distance index
  assert.equal(formatSpanLabel(0.05), '50ms');
  assert.equal(formatSpanLabel(0.25), '250ms');
  assert.equal(formatSpanLabel(2.4), '2.4s');
  assert.equal(formatSpanLabel(45), '45s');
  assert.equal(formatSpanLabel(192), '3.2m');
  assert.equal(formatSpanLabel(5400), '1.5h');
  assert.equal(formatSpanLabel(86400), '24h');

  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(0.25)], 1);
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(2.4)], 2);
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(45)], 60);
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(4000)], 3600);
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(5400)], 7200);
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(86400)], 86400);
});

test('manual Y-axis limits (auto, partial min/max, both, validation, reset) & off-screen detection', () => {
  installMinimalDom();
  const chart = new AdaptiveChartGroup(document.createElement('div'));
  chart.setSchema(defaultChannels({ cc: true, dpdm: true }));

  assert.equal(chart.hasCustomLimits(), false);
  assert.deepEqual(chart.getAxisLimit('volt'), { mode: 'auto', min: null, max: null });

  // Auto mode pads data range
  const autoR = resolveAxisYRange(chart.getAxisLimit('volt'), 5, 15, [0, 1]);
  assert.ok(autoR[0] < 5 && autoR[1] > 15);

  // Partial min only
  assert.equal(chart.setAxisLimit('volt', { mode: 'manual', min: 0, max: null }), true);
  assert.equal(chart.hasCustomLimits(), true);
  const partialMin = resolveAxisYRange(chart.getAxisLimit('volt'), 5, 15, [0, 1]);
  assert.equal(partialMin[0], 0);
  assert.ok(partialMin[1] > 15);

  // Partial max only
  assert.equal(chart.setAxisLimit('curr', { mode: 'manual', min: null, max: 3.5 }), true);
  const partialMax = resolveAxisYRange(chart.getAxisLimit('curr'), -1, 5, [-0.1, 0.1]);
  assert.ok(partialMax[0] < -1);
  assert.equal(partialMax[1], 3.5);

  // Both bounds valid
  assert.equal(chart.setAxisLimit('volt', { mode: 'manual', min: 4.5, max: 5.5 }), true);
  assert.deepEqual(resolveAxisYRange(chart.getAxisLimit('volt'), 0, 20, [0, 1]), [4.5, 5.5]);

  // Invalid inverted range rejected without mutating existing limit
  assert.equal(chart.setAxisLimit('volt', { mode: 'manual', min: 10, max: 5 }), false);
  assert.deepEqual(chart.getAxisLimit('volt'), { mode: 'manual', min: 4.5, max: 5.5 });

  // Convenience lock wrapper
  assert.equal(chart.isAxisLocked('volt'), true);
  chart.setAxisLock('volt', false);
  assert.equal(chart.isAxisLocked('volt'), false);

  // Reset all clears remaining axes
  chart.resetAllAxisLimits();
  assert.equal(chart.hasCustomLimits(), false);
  assert.deepEqual(chart.getAxisLimit('curr'), { mode: 'auto', min: null, max: null });

  chart.destroy();

  // Off-screen over/under detection across gaps and multiple spans
  const xs = [0, 1, 2, 3, 4, 5, 6, 7, 8];
  const ys = [5.0, 20.14, 18.0, 5.0, null, -0.42, -0.1, 5.0, 12.5];
  const clip = detectOffscreenClipping(xs, ys, 0, 10);
  assert.ok(clip.over);
  assert.equal(clip.over.peak, 20.14);
  assert.equal(clip.over.peakX, 1);
  assert.deepEqual(clip.over.spans, [[1, 2], [8, 8]]);

  assert.ok(clip.under);
  assert.equal(clip.under.trough, -0.42);
  assert.equal(clip.under.troughX, 5);
  assert.deepEqual(clip.under.spans, [[5, 6]]);

  // In-range data produces no clipping indicators
  const clean = detectOffscreenClipping([0, 1, 2], [4.9, 5.0, 5.1], 0, 10);
  assert.deepEqual(clean, { over: null, under: null });
});

test('decodePdEvent canonical (cc_pin/data_len/data_hex) & legacy (cc/hex) fallback + always-on PD lease', async () => {
  const canon = decodePdEvent({
    ts_us: 1000,
    meter_ms: 1,
    kind: 0,
    sop: 0,
    cc_pin: 2,
    data_len: 2,
    data_hex: '6101',
  });
  assert.equal(canon.ccPin, 2);
  assert.equal(canon.dataLen, 2);
  assert.equal(canon.dataHex, '6101');

  const legacy = decodePdEvent({
    ts_us: 2000,
    kind: 'msg',
    sop: 0,
    cc: 1,
    hex: 'A1020304',
  });
  assert.equal(legacy.ccPin, 1);
  assert.equal(legacy.dataLen, 4);
  assert.equal(legacy.dataHex, 'a1020304');

  // Canonical takes precedence over legacy fallback when both are present
  const both = decodePdEvent({
    ts_us: 3000,
    cc_pin: 2,
    cc: 1,
    data_hex: 'beef',
    hex: 'dead',
  });
  assert.equal(both.ccPin, 2);
  assert.equal(both.dataHex, 'beef');

  // Always-on PD subscription whenever active lease targets a meter with caps.pd
  const calls = [];
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') {
        return {
          log: { state: 'ok', auto_log: true, default_sps: 50 },
          meters: [{ dev_id: 1, model: 'KM003C', serial: 'PD1', sps: 50, caps: METER_CAP.PD }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      return { ok: true };
    },
    on: () => () => {},
  };
  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  assert.equal(store.sdInfo.default_sps, 50, 'default_sps hydrated from status.log.default_sps');

  // Even with wantPd: false (e.g. Hub or Graph window without PD window open), pd: true is requested!
  store.acquireLease('hub', 1, { wantPd: false });
  const sub = calls.find((c) => c.op === 'usb_meter.subscribe' && c.params.ttl_ms > 0);
  assert.ok(sub);
  assert.equal(sub.params.pd, true, 'always requests pd:true when meter has caps.pd');

  store.dispose();
});

test('serialized query queue: transport limits, no concurrent log/pd queries, busy never marks absent, stale viewport superseded', async () => {
  // 1. Verify transport-aware viewport & pacing limits (Phase 3/4 LOD policies)
  assert.deepEqual(
    {
      maxFrame: TRANSPORT_LIMITS.ws.maxFrame,
      targetPts: TRANSPORT_LIMITS.ws.targetPts,
      maxPages: TRANSPORT_LIMITS.ws.maxPages,
      debounceMs: TRANSPORT_LIMITS.ws.debounceMs,
      queryDelayMs: TRANSPORT_LIMITS.ws.queryDelayMs,
      tierBias: TRANSPORT_LIMITS.ws.tierBias,
    },
    { maxFrame: 3000, targetPts: 260, maxPages: 4, debounceMs: 150, queryDelayMs: 0, tierBias: 1.5 },
  );
  assert.equal(transportSubscribePolicy('peer_fwd', 1000).queryDelayMs, 25);
  assert.equal(transportSubscribePolicy('peer_fwd', 1000).maxFrame, 2048);
  assert.equal(transportSubscribePolicy('serial', 1000).targetPts, 140);
  assert.equal(transportSubscribePolicy('ble', 1000).queryDelayMs, 120);
  assert.equal(transportSubscribePolicy('ble', 1000).maxPages, 2);
  assert.equal(transportSubscribePolicy('ble', 1000).tierBias, 3.5);

  // 2. Serialization + busy retry/no markAbsent + stale viewport supersede
  let inFlight = 0;
  let maxInFlight = 0;
  let busyMode = false;
  const queryLog = [];

  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          log: { state: 'ok', auto_log: true },
          meters: [{ dev_id: 1, model: 'KM003C', serial: 'Q1', sps: 50, caps: METER_CAP.PD, log_session_id: 's1' }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query' || op === 'usb_meter.pd_query') {
        inFlight++;
        maxInFlight = Math.max(maxInFlight, inFlight);
        queryLog.push({ op, params });
        await new Promise((r) => setTimeout(r, 8));
        inFlight--;
        if (busyMode) {
          return { error: 'busy' };
        }
        if (op === 'usb_meter.log_query') {
          if (params.t_start_us === 999_000_000) {
            return { n_ch: 6, b64: '', done: true };
          }
          const b64 = encodeSampleBatch([
            { tUs: params.t_start_us + 1000, seq: 1, values: [5_000_000, 1_000_000, 0, 0, 0, 0] },
          ], 6);
          return { n_ch: 6, stride: 36, b64, done: true };
        }
        return {
          events: [{ ts_us: params.t_start_us + 500, kind: 0, sop: 0, cc_pin: 1, data_hex: '6101' }],
          done: true,
        };
      }
      return { ok: true };
    },
    on: () => () => {},
  };

  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  store._retryBackoffsMs = [5, 5]; // keep unit test fast while exercising full retry loop
  await store.refreshAll();
  const sess = store.meters.get(1);

  // Fire log_query + pd_query simultaneously -> MUST serialize (maxInFlight === 1)
  const [nLog, nPd] = await Promise.all([
    store.queryBacklog(1, 1_000_000, 2_000_000),
    store.queryPdBacklog(1, 1_000_000, 2_000_000),
  ]);
  assert.equal(maxInFlight, 1, 'log_query and pd_query never run concurrently');
  assert.equal(nLog, 1);
  assert.equal(nPd, 1);

  // "busy" response retries and NEVER poisons hist.absent via markAbsent!
  busyMode = true;
  const busyAttemptsBefore = queryLog.length;
  const nBusy = await store.queryBacklog(1, 5_000_000, 6_000_000);
  assert.equal(nBusy, 0);
  assert.equal(queryLog.length - busyAttemptsBefore, 3, 'initial attempt + 2 backoff retries on busy');
  assert.deepEqual(sess.hist.absent.get('raw') || [], [], '"busy" error must NOT call markAbsent');

  // Clean empty reply DOES mark absent
  busyMode = false;
  const nEmpty = await store.queryBacklog(1, 999_000_000, 999_500_000);
  assert.equal(nEmpty, 0);
  assert.equal((sess.hist.absent.get('raw') || []).length, 1, 'clean empty response marks absent');

  // Rapid pan/zoom supersedes stale queued viewports so only the final viewport runs
  queryLog.length = 0;
  // Block queue briefly with a PD query so the 3 viewport fetches pile up in the queue
  const pBlocker = store.queryPdBacklog(1, 10_000, 20_000);
  const pV1 = store.queryBacklog(1, 10_000_000, 11_000_000, { supersedeKey: 'viewport:1' });
  const pV2 = store.queryBacklog(1, 20_000_000, 21_000_000, { supersedeKey: 'viewport:1' });
  const pV3 = store.queryBacklog(1, 30_000_000, 31_000_000, { supersedeKey: 'viewport:1' });
  const [r1, r2, r3] = await Promise.all([pV1, pV2, pV3, pBlocker]);
  assert.equal(r1, 0, 'stale viewport 1 superseded');
  assert.equal(r2, 0, 'stale viewport 2 superseded');
  assert.equal(r3, 1, 'final viewport 3 executed');
  const logStarts = queryLog.filter((q) => q.op === 'usb_meter.log_query').map((q) => q.params.t_start_us);
  assert.deepEqual(logStarts, [30_000_000], 'only final superseded viewport hit usb_meter.log_query');
  assert.equal(maxInFlight, 1, 'queue remained strictly serialized throughout');

  // Coarse preview first respects 18-54 pts preview cap
  queryLog.length = 0;
  await store.queryBacklogPreview(1, 40_000_000, 50_000_000, { trickleOlder: false });
  const previewCall = queryLog.find((q) => q.op === 'usb_meter.log_query');
  assert.ok(previewCall);
  assert.ok(previewCall.params.max_points >= 18 && previewCall.params.max_points <= 54, 'preview requests 18-54 pts');

  store.dispose();
});

test('syncSelectOptions preserves open/focused select DOM and updates labels in place without replaceChildren churn', async () => {
  const { syncSelectOptions } = await import('../src/host-deps.js');
  let replaceCount = 0;
  const sel = {
    options: [],
    value: '',
    replaceChildren(...nodes) {
      replaceCount++;
      this.options = nodes;
    },
  };
  const prevDoc = globalThis.document;
  globalThis.document = {
    activeElement: null,
    createElement: (tag) => ({ tagName: tag.toUpperCase(), value: '', textContent: '' }),
  };
  try {
    syncSelectOptions(sel, [
      { value: 'meter:1', label: 'KM003C · SN1 10 SPS' },
      { value: 'meter:2', label: 'KM001 · SN2 idle' },
    ], 'meter:1');
    assert.equal(replaceCount, 1);
    assert.equal(sel.value, 'meter:1');

    // Same options -> zero DOM rebuilds
    syncSelectOptions(sel, [
      { value: 'meter:1', label: 'KM003C · SN1 10 SPS' },
      { value: 'meter:2', label: 'KM001 · SN2 idle' },
    ], 'meter:1');
    assert.equal(replaceCount, 1, 'identical options must not call replaceChildren');

    // Label update only -> updates textContent in place without destroying <option> elements
    const firstOpt = sel.options[0];
    syncSelectOptions(sel, [
      { value: 'meter:1', label: 'KM003C · SN1 50 SPS' },
      { value: 'meter:2', label: 'KM001 · SN2 idle' },
    ], 'meter:1');
    assert.equal(replaceCount, 1, 'label change updates in place without replaceChildren');
    assert.equal(firstOpt.textContent, 'KM003C · SN1 50 SPS');

    // While focused (dropdown open) -> skips even list changes so native popup never snaps shut
    globalThis.document.activeElement = sel;
    syncSelectOptions(sel, [{ value: 'meter:1', label: 'KM003C · SN1 50 SPS' }], 'meter:1');
    assert.equal(replaceCount, 1, 'focused select must not be mutated while user is interacting');
    assert.equal(sel.options.length, 2);

    // Once blurred -> applies structural change
    globalThis.document.activeElement = null;
    syncSelectOptions(sel, [{ value: 'meter:1', label: 'KM003C · SN1 50 SPS' }], 'meter:1');
    assert.equal(replaceCount, 2);
    assert.equal(sel.options.length, 1);
  } finally {
    globalThis.document = prevDoc;
  }
});

test('LazyGraphWindow forwards render(t), openSettings, openLimits, and acquireLease options', async () => {
  installMinimalDom();
  const { LazyGraphWindow } = await import('../src/index.js');
  const calls = [];
  class FakeRealGraph {
    constructor(el, store) {
      this.el = el;
      this.store = store;
      this.chart = { dirty: true };
    }
    onShow() { calls.push(['onShow']); }
    onHide() { calls.push(['onHide']); }
    onResize() { calls.push(['onResize']); }
    render(t) { calls.push(['render', t]); }
    openSettings() { calls.push(['openSettings']); }
    openLimits() { calls.push(['openLimits']); }
    dispose() { calls.push(['dispose']); }
  }
  const leases = [];
  const store = {
    app: {},
    graphPdVisible: true,
    getSource: () => ({ kind: 'meter', devId: 7 }),
    acquireLease: (...a) => leases.push(a),
    releaseLease: (...a) => calls.push(['releaseLease', ...a]),
    ensureGraphBundle: async () => ({ UsbMeterGraphWindow: FakeRealGraph }),
  };
  const el = document.createElement('div');
  const win = new LazyGraphWindow(el, store);
  win.onShow();
  assert.deepEqual(leases, [['graph', 7, { wantPd: true }]]);
  await Promise.resolve();
  await Promise.resolve();

  win.render(1234);
  win.onResize();
  win.openSettings();
  win.openLimits();
  assert.ok(calls.some((c) => c[0] === 'onShow'), 'onShow forwarded after lazy load');
  assert.ok(calls.some((c) => c[0] === 'render' && c[1] === 1234), 'render(t) forwarded to real graph window');
  assert.ok(calls.some((c) => c[0] === 'onResize'));
  assert.ok(calls.some((c) => c[0] === 'openSettings'));
  assert.ok(calls.some((c) => c[0] === 'openLimits'));
  win.dispose();
  assert.ok(calls.some((c) => c[0] === 'dispose'));
});

test('UsbMeterPdWindow builds resizable column handles and commits width changes + dblclick reset', async () => {
  installMinimalDom();
  const { pdColumns, widthOf } = await import('../src/events-columns.js');
  const { UsbMeterPdWindow } = await import('../src/windows/pd-win.js');
  pdColumns.reset();
  const vis0 = pdColumns.visible();
  const firstCol = vis0[0];
  const origW = widthOf(pdColumns.state, firstCol.key);

  const el = document.createElement('div');
  const table = document.createElement('table');
  const thead = document.createElement('thead');
  const tbody = document.createElement('tbody');
  const wrap = document.createElement('div');
  table.append(thead, tbody);
  const subEls = new Map([
    ['.um-pd-table', table],
    ['thead', thead],
    ['tbody', tbody],
    ['.um-pd-wrap', wrap],
  ]);
  el.querySelector = (sel) => subEls.get(sel) || document.createElement('div');
  table.querySelector = (sel) => (sel === 'colgroup' ? table.children.find((c) => c.tagName === 'COLGROUP') || null : null);

  const store = {
    app: { popover: null },
    subscribe: () => () => {},
    trackDialog: (d) => d,
    allSources: () => [],
    getSource: () => null,
    acquireLease() {},
    releaseLease() {},
  };
  const win = new UsbMeterPdWindow(el, store);
  const hdrRow = thead.children[0];
  assert.equal(hdrRow.children.length, vis0.length + 1, 'header includes trailing spacer column');
  const firstTh = hdrRow.children[0];
  const handle = firstTh.children.find((c) => c.className === 'um-col-resize');
  assert.ok(handle, 'first column has .um-col-resize handle');

  // Drag resize +40px
  const fire = (target, evName, payload) => {
    for (const fn of target._listeners.get(evName) || []) fn({ currentTarget: target, preventDefault() {}, stopPropagation() {}, ...payload });
  };
  fire(handle, 'pointerdown', { button: 0, pointerId: 1, clientX: 100 });
  fire(handle, 'pointermove', { pointerId: 1, clientX: 140 });
  assert.equal(win._colEls[0].style.width, `${origW + 40}px`, 'live col width updates during drag');
  fire(handle, 'pointerup', { pointerId: 1, clientX: 140 });
  assert.equal(widthOf(pdColumns.state, firstCol.key), origW + 40, 'width committed to pdColumns on release');

  // Double-click resets back to default width
  const handle2 = thead.children[0].children[0].children.find((c) => c.className === 'um-col-resize');
  fire(handle2, 'dblclick', {});
  assert.equal(widthOf(pdColumns.state, firstCol.key), firstCol.width, 'double-click resets column width');

  win.dispose();
  pdColumns.reset();
});
