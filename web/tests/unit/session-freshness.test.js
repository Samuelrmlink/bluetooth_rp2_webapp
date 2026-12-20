import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  SessionFreshness,
  QUIET_MASK_WS,
  QUIET_MASK_SLOW,
} from '../../js/freshness.js';
import { TOPIC_BITS } from '../../js/wsapi.js';

function makeEventTarget(initial = {}) {
  const listeners = new Map();
  return {
    ...initial,
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type).add(fn);
    },
    removeEventListener(type, fn) {
      listeners.get(type)?.delete(fn);
    },
    dispatch(type, ev = {}) {
      for (const fn of [...(listeners.get(type) || [])]) fn(ev);
    },
  };
}

function makeFakeApp({ transport = 'ws', onCall = null } = {}) {
  const wsListeners = new Map();
  const calls = [];
  const subCaps = [];
  const syncSubs = [];
  const snapshots = [];
  const peerSnapshots = [];
  const pauseCalls = [];
  const dormantEvents = [];
  let reconnects = 0;
  let clearedDevices = 0;
  let reconciled = null;

  const ws = {
    connected: true,
    transport,
    call(op, params = {}, _node, timeoutMs) {
      calls.push({ op, params, timeoutMs });
      if (onCall) return onCall(op, params, timeoutMs);
      if (op === 'sys.ping') return Promise.resolve({ uptime_ms: 50000, dropped: 0 });
      if (op === 'sys.info') return Promise.resolve({ uptime_ms: 50000, dropped: 0 });
      if (op === 'ui.list') return Promise.resolve({ ui: [] });
      if (op === 'dev.list') return Promise.resolve({ devices: [{ addr: 'AA:BB', connected: true }] });
      return Promise.resolve({ ok: true });
    },
    on(topic, fn) {
      if (!wsListeners.has(topic)) wsListeners.set(topic, new Set());
      wsListeners.get(topic).add(fn);
      return () => wsListeners.get(topic)?.delete(fn);
    },
    emit(topic, data = {}) {
      for (const fn of [...(wsListeners.get(topic) || [])]) fn(data);
    },
    setSubCap(mask, opts) { subCaps.push({ mask, opts }); },
    syncSub(opts) { syncSubs.push(opts); return Promise.resolve(); },
    reconnectNow() { reconnects++; return true; },
  };

  const peerWs = {
    connected: true,
    call: async (op) => {
      calls.push({ op, peer: 'BoardB' });
      return op === 'dev.list' ? { devices: [] } : { ok: true };
    },
    syncSub: async (opts) => { syncSubs.push({ ...opts, peer: 'BoardB' }); },
    setSubCap: (mask, opts) => { subCaps.push({ mask, opts, peer: 'BoardB' }); },
  };

  const scannerWin = {
    syncCalls: 0,
    driverCalls: 0,
    pauseEviction(ms) { pauseCalls.push({ target: 'scanner', ms }); },
    async _syncScanList() { this.syncCalls++; },
    async _refreshDriverState() { this.driverCalls++; },
  };

  const app = {
    ws,
    calls,
    subCaps,
    syncSubs,
    snapshots,
    peerSnapshots,
    pauseCalls,
    dormantEvents,
    get reconnects() { return reconnects; },
    get clearedDevices() { return clearedDevices; },
    get reconciled() { return reconciled; },
    _visible: new Set(['scanner']),
    windows: new Map([['scanner', { win: scannerWin }]]),
    scannerWin,
    devices: {
      reconcileConnected(list) { reconciled = list; },
    },
    deviceHost: {
      pauseEviction(ms) { pauseCalls.push({ target: 'localHost', ms }); },
      clearAll() { clearedDevices++; },
      async requestSnapshot() { snapshots.push('local'); },
    },
    pexUi: {
      synced: 0,
      async sync() { this.synced++; },
    },
    peerHost: {
      enabled: true,
      refreshed: 0,
      peers: new Map([['BoardB', {
        session: {
          ws: peerWs,
          toolIds: [],
          deviceHost: {
            async requestSnapshot() { peerSnapshots.push('BoardB'); },
          },
        },
      }]]),
      pauseEviction(ms) { pauseCalls.push({ target: 'peerHost', ms }); },
      setSubCap(mask, opts) { peerWs.setSubCap(mask, opts); },
      async _refresh() { this.refreshed++; },
    },
    setDormant(on) { dormantEvents.push(on); },
  };

  return app;
}

test('SessionFreshness detects OS sleep via timer drift, pauses eviction, and runs tiered catch-up', async () => {
  let clock = 10000;
  const doc = makeEventTarget({ hidden: false });
  const win = makeEventTarget();
  const app = makeFakeApp();
  const sf = new SessionFreshness(app, {
    now: () => clock,
    doc,
    win,
    setInterval: () => 1,
    clearInterval: () => {},
  });

  // Normal 5 s tick -> no sleep detected
  clock += 5000;
  assert.equal(sf.checkWatchdog(), false);
  assert.equal(app.calls.length, 0);

  // 25 s wall-clock jump (> 15 s) -> OS sleep detected
  clock += 25000;
  assert.equal(sf.checkWatchdog(), true);
  await sf._inflight;

  // 15 s eviction grace window paused on local DeviceHost, PeerHost, and Scanner
  assert.ok(app.pauseCalls.some((c) => c.target === 'localHost' && c.ms === 15000));
  assert.ok(app.pauseCalls.some((c) => c.target === 'peerHost' && c.ms === 15000));
  assert.ok(app.pauseCalls.some((c) => c.target === 'scanner' && c.ms === 15000));

  // Tiered catch-up ran P0 (sys.ping, sys.sub, ui.list), P1 (dev.list, scanner, snapshot), P2 (peers)
  assert.ok(app.calls.some((c) => c.op === 'sys.ping'));
  assert.ok(app.syncSubs.length >= 2);
  assert.equal(app.pexUi.synced, 1);
  assert.deepEqual(app.reconciled, [{ addr: 'AA:BB', connected: true }]);
  assert.equal(app.scannerWin.syncCalls, 1);
  assert.deepEqual(app.snapshots, ['local']);
  assert.equal(app.peerHost.refreshed, 1);
  assert.deepEqual(app.peerSnapshots, ['BoardB']);

  sf.dispose();
});

test('SessionFreshness liveness probe falls back from sys.ping to sys.info, detects reboot, and reconnects on timeout', async () => {
  const doc = makeEventTarget({ hidden: false });
  const win = makeEventTarget();

  // 1. sys.ping unknown_op -> fallback to sys.info + detect uptime regression (reboot)
  let uptime = 60000;
  const app1 = makeFakeApp({
    onCall: (op) => {
      if (op === 'sys.ping') return Promise.reject(Object.assign(new Error('unknown_op'), { code: 'unknown_op' }));
      if (op === 'sys.info') return Promise.resolve({ uptime_ms: uptime, dropped: 0 });
      return Promise.resolve({ ok: true, devices: [], ui: [] });
    },
  });
  const sf1 = new SessionFreshness(app1, { doc, win, setInterval: () => 1, clearInterval: () => {} });
  sf1.observeInfo({ uptime_ms: 90000, dropped: 1 });
  const res = await sf1.catchUp('manual');
  assert.equal(res.probe.ok, true);
  assert.equal(res.probe.op, 'sys.info');
  assert.equal(res.probe.rebooted, true);
  assert.equal(app1.clearedDevices, 1, 'reboot clears stale DeviceHost entries');
  sf1.dispose();

  // 2. Probe timeout triggers ws.reconnectNow()
  const app2 = makeFakeApp({
    onCall: (op) => {
      if (op === 'sys.ping') return Promise.reject(Object.assign(new Error('timed out'), { code: 'timeout' }));
      return Promise.resolve({ ok: true });
    },
  });
  const sf2 = new SessionFreshness(app2, { doc, win, setInterval: () => 1, clearInterval: () => {} });
  const res2 = await sf2.catchUp('visible');
  assert.equal(res2.reconnecting, true);
  assert.equal(app2.reconnects, 1);
  sf2.dispose();
});

test('SessionFreshness coalesces overlapping wake triggers into single-flight + 1 follow-up', async () => {
  const doc = makeEventTarget({ hidden: false });
  const win = makeEventTarget();
  let releasePing;
  let pingCount = 0;
  const app = makeFakeApp({
    onCall: (op) => {
      if (op === 'sys.ping') {
        pingCount++;
        if (pingCount === 1) return new Promise((r) => { releasePing = () => r({ uptime_ms: 1000 }); });
        return Promise.resolve({ uptime_ms: 2000 });
      }
      return Promise.resolve({ ok: true, devices: [], ui: [] });
    },
  });
  const sf = new SessionFreshness(app, { doc, win, setInterval: () => 1, clearInterval: () => {} });

  const p1 = sf.catchUp('visible');
  const p2 = sf.catchUp('online');
  const p3 = sf.catchUp('resume');
  assert.equal(p1, p2);
  assert.equal(p2, p3);
  assert.equal(pingCount, 1);

  releasePing();
  await p1;
  // Wait for single coalesced follow-up to complete
  await new Promise((r) => setTimeout(r, 15));
  if (sf._inflight) await sf._inflight;
  assert.equal(pingCount, 2, 'three overlapping triggers coalesced into 1 active + 1 follow-up');
  sf.dispose();
});

test('SessionFreshness hidden-tab dormancy downgrades sys.sub mask on WS and BLE, and restores on wake', async () => {
  let clock = 1000;
  let dormantCb = null;
  const doc = makeEventTarget({ hidden: false });
  const win = makeEventTarget();

  // WS transport: mutes scan, gatt, tel, log (keeps profile)
  const appWs = makeFakeApp({ transport: 'ws' });
  const sfWs = new SessionFreshness(appWs, {
    now: () => clock,
    doc,
    win,
    setInterval: () => 1,
    clearInterval: () => {},
    setTimeout: (fn) => { dormantCb = fn; return 99; },
    clearTimeout: () => { dormantCb = null; },
  });

  doc.hidden = true;
  doc.dispatch('visibilitychange');
  assert.equal(sfWs.dormant, false, 'not dormant before 5 s delay');
  assert.ok(typeof dormantCb === 'function');

  // Fire 5 s quiet timer while still hidden
  clock += 5000;
  dormantCb();
  assert.equal(sfWs.dormant, true);
  assert.deepEqual(appWs.dormantEvents, [true]);
  const wsCap = appWs.subCaps.find((c) => !c.peer);
  assert.equal(wsCap.mask, QUIET_MASK_WS);
  assert.equal(wsCap.mask & TOPIC_BITS.scan, 0);
  assert.equal(wsCap.mask & TOPIC_BITS.gatt, 0);
  assert.equal(wsCap.mask & TOPIC_BITS.tel, 0);
  assert.equal(wsCap.mask & TOPIC_BITS.log, 0);
  assert.ok(wsCap.mask & TOPIC_BITS.profile);

  // Wake tab -> restores sys.sub cap (null), resumes timers, triggers catch-up
  clock += 1000;
  doc.hidden = false;
  doc.dispatch('visibilitychange');
  await sfWs._inflight;
  assert.equal(sfWs.dormant, false);
  assert.deepEqual(appWs.dormantEvents, [true, false]);
  assert.equal(appWs.subCaps.at(-1).mask, null);
  assert.ok(appWs.calls.some((c) => c.op === 'sys.ping'));
  sfWs.dispose();

  // BLE transport: quiet mask also mutes profile
  const appBle = makeFakeApp({ transport: 'ble' });
  const sfBle = new SessionFreshness(appBle, {
    now: () => clock,
    doc: makeEventTarget({ hidden: true }),
    win: makeEventTarget(),
    setInterval: () => 1,
    clearInterval: () => {},
  });
  sfBle.enterDormancy();
  const bleCap = appBle.subCaps.find((c) => !c.peer);
  assert.equal(bleCap.mask, QUIET_MASK_SLOW);
  assert.equal(bleCap.mask & TOPIC_BITS.profile, 0, 'BLE dormancy also mutes profile');
  sfBle.dispose();
});
