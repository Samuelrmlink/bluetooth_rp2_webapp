import test from 'node:test';
import assert from 'node:assert/strict';

import {
  defaultChannels,
  normalizeMeter,
  encodeSampleBatch,
  encodeSampleBatchV2,
  decodeSampleBatch,
  METER_CAP,
} from '../src/protocol.js';
import { AdcRing } from '../src/ring.js';
import { withGaps, fmtClock } from '../src/chart.js';
import { coverageBands, holeUs, LOADING, NODATA } from '../src/log/bands.js';
import { chooseTier, nextRequest, tiersOfMask, chunkFromBatch } from '../src/log/planner.js';
import { HistBudget, HistStore } from '../src/log/histstore.js';
import { buildSeries, energyAt } from '../src/log/view.js';
import { UsbMeterStore, WIN_IDS } from '../src/state.js';
import { sha1, hmacSha1, signedOssUrl, BUNDLED, Cloud } from '../src/flash/cloud.js';
import { parseBuildName, fwLabel, vLabel } from '../src/flash/fw-name.js';

function hex(bytes) {
  return [...bytes].map((b) => b.toString(16).padStart(2, '0')).join('');
}

test('decodeSampleBatch: v2 compact delta format + v1 backward compatibility + IBUS label', () => {
  const chs = defaultChannels({ cc: true, dpdm: true });
  assert.equal(chs[1].id, 'ibus');
  assert.equal(chs[1].label, 'IBUS');

  // v2 delta batch: 4 samples at 1000 SPS (1000 us delta) + one 2500 us step
  const rawSamples = [
    { tUs: 10_000_000, seq: 100, values: [5_000_000, -1_250_000, 600_000, 600_000, 400_000, 0] },
    { tUs: 10_001_000, seq: 101, values: [5_010_000, -1_200_000, 600_000, 600_000, 400_000, 0] },
    { tUs: 10_002_000, seq: 102, values: [5_020_000,  2_500_000, 600_000, 600_000, 400_000, 0] },
    { tUs: 10_004_500, seq: 103, values: [5_030_000,  2_600_000, 600_000, 600_000, 400_000, 0] },
  ];
  const msgV2 = encodeSampleBatchV2(rawSamples, 6);
  assert.equal(msgV2.fmt, 2);
  assert.equal(msgV2.stride, 26); // 2 + 4*6
  const decV2 = decodeSampleBatch({ ...msgV2, energy_nwh: 42_000 }, chs);
  assert.equal(decV2.length, 4);
  assert.deepEqual(decV2.map((s) => s.tUs), [10_000_000, 10_001_000, 10_002_000, 10_004_500]);
  assert.deepEqual(decV2.map((s) => s.seq), [100, 101, 102, 103]);
  assert.equal(decV2[0].values[0], 5_000_000);
  assert.equal(decV2[0].values[1], -1_250_000);
  assert.equal(decV2[2].values[1], 2_500_000);
  assert.equal(decV2[3].energyNwh, 42_000);

  // v1 legacy format (fmt omitted and fmt: 1)
  const b64V1 = encodeSampleBatch(rawSamples.slice(0, 2), 6);
  const decV1Implicit = decodeSampleBatch({ n_ch: 6, b64: b64V1 }, chs);
  const decV1Explicit = decodeSampleBatch({ fmt: 1, n_ch: 6, stride: 36, b64: b64V1 }, chs);
  assert.equal(decV1Implicit.length, 2);
  assert.equal(decV1Explicit.length, 2);
  assert.equal(decV1Implicit[1].tUs, 10_001_000);
  assert.equal(decV1Explicit[1].seq, 101);
  assert.equal(decV1Explicit[0].values[1], -1_250_000);

  // normalizeMeter captures live_drops
  const m = normalizeMeter({ dev_id: 2, model: 'KM003C', live_drops: 17 });
  assert.equal(m.liveDrops, 17);
});

test('withGaps & fmtClock match original km003c_rp2_webapp behavior', () => {
  const clean = new Float64Array([1, 2, 3]);
  assert.equal(withGaps(clean), clean, 'no-copy fast path when no NaN');
  const gapped = new Float64Array([1, NaN, 3]);
  assert.deepEqual(withGaps(gapped), [1, null, 3]);

  assert.equal(fmtClock(0), '0:00:00.000');
  assert.equal(fmtClock(83.456), '0:01:23.456');
  assert.equal(fmtClock(3661.005), '1:01:01.005');
  assert.equal(fmtClock(-2.5), '−0:00:02.500');
});

test('ringHoles gap detection, reconnect preservation, and explicit START ring clear', async () => {
  const handlers = new Map();
  const calls = [];
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      calls.push({ op, params });
      if (op === 'usb_meter.status') {
        return {
          log: { state: 'ok', auto_log: true, max_mb: 256, min_free_pct: 10 },
          meters: [{ dev_id: 1, model: 'KM003C', serial: 'S1', sps: 50, streaming: true, caps: METER_CAP.PD }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_query') {
        // Return a sample inside the 5s hole [10s..15s]
        const b64 = encodeSampleBatch([
          { tUs: 12_000_000, seq: 50, values: [5_100_000, 1_000_000, 0, 0, 0, 0] },
        ], 6);
        return { n_ch: 6, stride: 36, b64, done: true };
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
  const addedWins = new Set();
  const app = {
    ws,
    addWindow: (id) => addedWins.add(id),
    removeWindow: (id) => addedWins.delete(id),
  };

  const store = new UsbMeterStore(app, {
    createReadout: () => ({}),
    createGraph: () => ({}),
    createPd: () => ({}),
  });
  await store.refreshAll();
  assert.equal(addedWins.has(WIN_IDS.READOUT), true);
  assert.equal(store.sdInfo.min_free_pct, 10);

  // Push live sample at t = 10s
  const b1 = encodeSampleBatchV2([{ tUs: 10_000_000, seq: 1, values: [5_000_000, 500_000, 0, 0, 0, 0] }], 6);
  emit('usb_meter.adc', { dev_id: 1, serial: 'S1', ...b1 });
  emit('usb_meter.pd', { dev_id: 1, serial: 'S1', ts_us: 10_000_000, kind: 1, sop: 0, cc_pin: 1, data_len: 0 });
  const sess = store.meters.get(1);
  assert.equal(sess.ring.n, 1);
  assert.equal(sess.pdRing.n, 1);

  // Simulate WS disconnect + reconnect: rings MUST NOT be wiped!
  emit('_close');
  assert.equal(sess.ring.n, 1, 'ring preserved across disconnect');
  assert.equal(sess.pdRing.n, 1, 'pdRing preserved across disconnect');

  // Next sample arrives after 5s gap (t = 15s) -> tracked in ringHoles + auto-backfilled!
  const b2 = encodeSampleBatchV2([{ tUs: 15_000_000, seq: 250, values: [5_050_000, 600_000, 0, 0, 0, 0] }], 6);
  emit('usb_meter.adc', { dev_id: 1, serial: 'S1', ...b2 });
  assert.equal(sess.ringHoles.length, 1);
  assert.deepEqual(sess.ringHoles[0], [10_000_000, 15_000_000]);

  // Wait for async backfill microtasks
  await new Promise((r) => setTimeout(r, 20));
  const queryCalls = calls.filter((c) => c.op === 'usb_meter.log_query');
  assert.ok(queryCalls.length >= 1, 'auto-backfill queried usb_meter.log_query');
  assert.equal(sess.hist.query('raw', 10_000_000, 15_000_000).length, 1, 'hole chunk stored in HistStore');

  // Explicit fresh START when idle clears rings
  sess.desc.streaming = false;
  await store.control(1, 'start', { sps: 50 });
  assert.equal(sess.ring.n, 0);
  assert.equal(sess.pdRing.n, 0);
  assert.equal(sess.ringHoles.length, 0);

  store.dispose();
});

test('buildSeries: live ring always beats historical cache & breaks produce NaN gaps', () => {
  const ring = new AdcRing(64);
  const t0 = 10_000_000;
  // Live ring holds t = 12s..15s with VBUS = 9.0 V (and a hole at 13s..14s)
  ring.push({ tUs: 12_000_000, seq: 1, vbusUv: 9_000_000, iUa: 1_000_000, energyNwh: 200_000_000 });
  ring.push({ tUs: 12_500_000, seq: 2, vbusUv: 9_000_000, iUa: 1_000_000, energyNwh: 210_000_000 });
  ring.push({ tUs: 14_500_000, seq: 6, vbusUv: 9_000_000, iUa: 1_000_000, energyNwh: 250_000_000 });
  ring.push({ tUs: 15_000_000, seq: 7, vbusUv: 9_000_000, iUa: 1_000_000, energyNwh: 260_000_000 });

  // Historical chunk covers 10s..15s with VBUS = 5.0 V (overlapping the live ring!)
  const histChunk = chunkFromBatch([
    { tUs: 10_000_000, seq: 0, values: [5_000_000, 500_000, 0, 0, 0, 0], energyNwh: 100_000_000 },
    { tUs: 11_000_000, seq: 1, values: [5_000_000, 500_000, 0, 0, 0, 0], energyNwh: 120_000_000 },
    { tUs: 12_000_000, seq: 2, values: [5_000_000, 500_000, 0, 0, 0, 0], energyNwh: 150_000_000 }, // overlaps live ring!
    { tUs: 13_500_000, seq: 4, values: [7_000_000, 800_000, 0, 0, 0, 0], energyNwh: 225_000_000 }, // inside hole!
    { tUs: 15_000_000, seq: 7, values: [5_000_000, 500_000, 0, 0, 0, 0], energyNwh: 190_000_000 }, // overlaps live ring!
  ], ring.channels, { from: 10_000_000, to: 15_000_001, t0Us: t0 });

  const s = buildSeries({
    a: 10_000_000,
    b: 15_000_000,
    t0Us: t0,
    plotPx: 400,
    channels: [0, 1, -1], // VBUS, IBUS, computed Power
    ring,
    chunks: [histChunk],
    holes: [[12_500_000, 14_500_000]],
  });

  assert.equal(s.bucketed, false);
  const vbusVals = Array.from(s.ys[0]).filter((v) => !Number.isNaN(v));
  // 10s (5V), 11s (5V), 12s (9V live wins!), 12.5s (9V), 13.5s (7V hole filled!), 14.5s (9V), 15s (9V live wins!)
  assert.deepEqual(vbusVals, [5, 5, 9, 9, 7, 9, 9]);
  // Computed Power at 12s: 9V * 1A = 9W
  const pwrVals = Array.from(s.ysMap.get(-1)).filter((v) => !Number.isNaN(v));
  assert.equal(pwrVals[2], 9);

  // energyAt prefers live ring for t >= ringStart, history for t < ringStart
  assert.equal(energyAt(12_000_000, ring, [histChunk]), 200_000_000);
  assert.equal(energyAt(10_000_000, ring, [histChunk]), 100_000_000);
});

test('coverageBands, planner (chooseTier & newest-first nextRequest), and HistBudget LRU', () => {
  // Coverage bands: pre-t0 nodata, missing logged span -> loading, absent -> nodata
  const bands = coverageBands({
    a: 0,
    b: 20_000_000,
    t0Us: 2_000_000,
    ringStart: 15_000_000,
    ringHoles: [],
    logged: true,
    chunks: [],
    absent: [[2_000_000, 5_000_000]],
    gapUs: holeUs('raw', 0, 50),
    minUs: 0,
  });
  assert.deepEqual(bands, [
    { from: 0, to: 5_000_000, kind: NODATA },
    { from: 5_000_000, to: 15_000_000, kind: LOADING },
  ]);

  // Planner tier selection and newest-first request slicing
  assert.deepEqual(tiersOfMask(0b10101), ['raw', 't1s', 't1m']);
  assert.equal(chooseTier(10_000_000, 500, ['raw', 't100ms', 't1s']), 'raw');
  assert.equal(chooseTier(3_600_000_000, 600, ['raw', 't100ms', 't1s', 't10s']), 't10s');

  const req = nextRequest(0, 10_000_000, [[3_000_000, 6_000_000]], 100_000, 20);
  // Missing intervals: [0..3M] and [6M..10M]; newest-first picks tail of [6M..10M] of width 2M -> [8M..10M]
  assert.equal(req.from, 8_000_000);
  assert.equal(req.to, 10_000_000);

  // HistBudget LRU eviction evicts oldest-used chunk first
  const budget = new HistBudget();
  budget.limitBytes = 500;
  const store = new HistStore({ serial: 'S1', session: '1', t0Us: 0, budget });
  const c1 = { tier: 'raw', from: 0, to: 100, n: 1, bytes: 300 };
  const c2 = { tier: 'raw', from: 100, to: 200, n: 1, bytes: 300 };
  store.add(c1);
  store.add(c2);
  assert.equal(store.chunks.get('raw').length, 1);
  assert.equal(store.chunks.get('raw')[0].from, 100, 'c1 evicted as LRU');
  store.dispose();
});

test('flash/cloud.js: pure-JS SHA-1, RFC 2202 HMAC-SHA1, signed OSS URL, bundled fallback, fw-name', async () => {
  // FIPS 180-4 SHA-1("abc")
  assert.equal(hex(sha1(new TextEncoder().encode('abc'))), 'a9993e364706816aba3e25717850c26c9cd0d89d');
  // RFC 2202 Test Case 2: HMAC-SHA1("Jefe", "what do ya want for nothing?")
  assert.equal(
    hex(hmacSha1('Jefe', 'what do ya want for nothing?')),
    'effcdf6ae5eb2fa2d27416d5f184df9c259a7c79',
  );

  const url = signedOssUrl(
    'KM003C_V2.0.7.mencrypt',
    'response-content-disposition',
    'attachment;filename=KM003C_V2.0.7.mencrypt',
    600,
    { ak: 'TEST_AK_ID', secret: 'TEST_SECRET_KEY' },
  );
  assert.match(url, /^https:\/\/product-km003c\.oss-cn-hangzhou\.aliyuncs\.com\/KM003C_V2\.0\.7\.mencrypt\?OSSAccessKeyId=TEST_AK_ID/);
  assert.match(url, /&Expires=\d+&Signature=/);
  assert.ok(BUNDLED.length >= 10);
  assert.equal(BUNDLED[0].key, 'KM003C_V2.0.7.mencrypt');

  // Cloud.list falls back cleanly to BUNDLED when manifest proxy is unreachable
  const cloud = new Cloud('http://127.0.0.1:1');
  const list = await cloud.list();
  assert.equal(cloud.bundled, true);
  assert.equal(list.length, BUNDLED.length);

  // fw-name helpers
  assert.equal(vLabel('2.0.7'), 'v2.0.7');
  assert.equal(vLabel('v2.0.7'), 'v2.0.7');
  const parsed = parseBuildName('km003c_2.0.7_w19b_b20261009.1432.mencrypt');
  assert.deepEqual(parsed, { version: '2.0.7', tag: 'w19b', stamp: '2026-10-09 14:32' });
  assert.equal(
    fwLabel('km003c_2.0.7_w19b_b20261009.1432.mencrypt', '2.0.7'),
    'km003c_2.0.7_w19b_b20261009.1432.mencrypt — v2.0.7 · build 2026-10-09 14:32',
  );
});

test('rate switching: 50 -> 1000 resists stale status/readout and emits meters on readout rate change', async () => {
  const handlers = new Map();
  let boardSps = 50;
  let rejectNextRate = false;
  const ws = {
    connected: true,
    transport: 'ws',
    call: async (op, params) => {
      if (op === 'usb_meter.status') {
        return {
          meters: [{ dev_id: 1, model: 'KM003C', serial: '022862', sps: boardSps, streaming: true, rates: [2, 10, 50, 1000] }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.control' && params.cmd === 'rate') {
        if (rejectNextRate) {
          rejectNextRate = false;
          throw new Error('rate rejected');
        }
        return { ok: true };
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
  const reasons = [];
  store.subscribe((r) => reasons.push(r));

  await store.refreshAll();
  const sess = store.meters.get(1);
  assert.equal(sess.desc.sps, 50);

  // Switch 50 -> 1000 while board status is still temporarily stale at 50
  reasons.length = 0;
  await store.control(1, 'set_rate', { sps: 1000 });
  assert.equal(sess.desc.sps, 1000, 'optimistically reflects 1000 SPS');
  assert.ok(reasons.includes('meters'), 'control emits meters for chrome repaint');

  // Immediate refreshAll() returning stale 50 SPS MUST NOT revert to 50 or 10
  await store.refreshAll();
  assert.equal(sess.desc.sps, 1000, 'stale status ignored during pending rate switch');

  // Stale readout with 50 SPS MUST NOT revert either
  emit('usb_meter.readout', { dev_id: 1, serial: '022862', streaming: true, sps: 50, ts_us: 1000, values: [5e6, 0, 0, 0, 0, 0] });
  assert.equal(sess.desc.sps, 1000, 'stale readout ignored during pending rate switch');

  // Board confirms 1000 SPS in readout -> clears pending guard
  emit('usb_meter.readout', { dev_id: 1, serial: '022862', streaming: true, sps: 1000, ts_us: 2000, values: [5e6, 0, 0, 0, 0, 0] });
  assert.equal(sess.desc.sps, 1000);
  assert.equal(sess.pendingSps, 0);

  // Later legitimate board-side change (e.g. from another client) updates sps AND emits 'meters'
  reasons.length = 0;
  emit('usb_meter.readout', { dev_id: 1, serial: '022862', streaming: true, sps: 50, ts_us: 3000, values: [5e6, 0, 0, 0, 0, 0] });
  assert.equal(sess.desc.sps, 50);
  assert.ok(reasons.includes('meters'), 'readout sps change emits meters so readout/hub dropdowns sync');

  // Rejected rate RPC clears pending guard so refreshAll restores board rate
  boardSps = 50;
  rejectNextRate = true;
  await assert.rejects(() => store.control(1, 'set_rate', { sps: 1000 }));
  assert.equal(sess.pendingSps, 0);
  await store.refreshAll();
  assert.equal(sess.desc.sps, 50);

  store.dispose();
});

test('SD recording control (pause/resume/stop/start) & headless log_t_start_us recovery', async () => {
  const calls = [];
  let recState = 'recording';
  let sessionId = 's100_1';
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
            serial: '022862',
            sps: 50,
            streaming: true,
            rec_state: recState,
            log_session_id: sessionId,
            log_samples: 5000,
            log_bytes: 180000,
            log_t_start_us: 10_000_000,
            log_t_end_us: 110_000_000,
            latest: { ts_us: 110_000_000, seq: 5000, values: [5e6, 200_000, 0, 0, 0, 0] },
          }],
        };
      }
      if (op === 'usb_meter.log_sessions') return { sessions: [] };
      if (op === 'usb_meter.log_control') {
        if (params.action === 'pause') recState = 'paused';
        else if (params.action === 'resume') recState = 'recording';
        else if (params.action === 'stop') recState = 'stopped';
        else if (params.action === 'start') { recState = 'recording'; sessionId = 's200_2'; }
        return { ok: true, rec_state: recState, session_id: sessionId };
      }
      return { ok: true };
    },
    on: () => () => {},
  };
  const store = new UsbMeterStore({ ws, addWindow() {}, removeWindow() {} }, {});
  await store.refreshAll();
  const sess = store.meters.get(1);
  assert.equal(sess.desc.recState, 'recording');
  assert.equal(sess.captureT0Us, 10_000_000, 'reopening webapp preserves real headless SD recording start time');

  await store.logControl(1, 'pause');
  assert.equal(sess.desc.recState, 'paused');
  await store.logControl(1, 'resume');
  assert.equal(sess.desc.recState, 'recording');
  await store.logControl(1, 'stop');
  assert.equal(sess.desc.recState, 'stopped');
  await store.logControl(1, 'start');
  assert.equal(sess.desc.recState, 'recording');
  assert.equal(sess.logSessionId, 's200_2');

  store.dispose();
});
