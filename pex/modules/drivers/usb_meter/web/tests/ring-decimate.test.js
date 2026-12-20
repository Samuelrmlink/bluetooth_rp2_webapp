import test from 'node:test';
import assert from 'node:assert/strict';

import { SampleRing, AdcRing, PdRing } from '../src/ring.js';
import { computeXs, fillChannel } from '../src/decimate.js';
import { normalizeChannel, METER_AXIS } from '../src/protocol.js';

test('SampleRing: dynamic schema, auto-grow, wrap-around, and virtual Power', () => {
  const chs = [
    normalizeChannel({ id: 'vbus', label: 'VBUS', unit: 'V', axis: METER_AXIS.VOLT, scale_num: 1, scale_den: 1000 }),
    normalizeChannel({ id: 'ibus', label: 'IBUS', unit: 'A', axis: METER_AXIS.CURR, scale_num: 1, scale_den: 1000 }),
    normalizeChannel({ id: 'temp', label: 'Temp', unit: '°C', axis: METER_AXIS.TEMP, scale_num: 1, scale_den: 10 }),
  ];
  const ring = new SampleRing(chs, 16, 32);
  for (let i = 0; i < 40; i++) {
    ring.pushSample(i * 100_000, i, [5000 + i * 10, 2000, 325 + i], i * 1e6, i * 1e5);
  }
  // Capped at maxCap = 32, oldest kept is i = 8
  assert.equal(ring.n, 32);
  assert.equal(ring.timeAt(0), 800_000);
  assert.equal(ring.timeAt(31), 3_900_000);
  const pLast = ring.at(31);
  assert.ok(Math.abs(ring.valueAt(0, pLast) - 5.39) < 1e-6);
  assert.ok(Math.abs(ring.valueAt(1, pLast) - 2.0) < 1e-6);
  assert.ok(Math.abs(ring.valueAt(2, pLast) - 36.4) < 1e-6);
  // Virtual Power chIdx === -1 => 5.39 * 2.0 = 10.78 W
  assert.ok(Math.abs(ring.valueAt(-1, pLast) - 10.78) < 1e-6);
  assert.equal(ring.lowerBound(1_500_000), 7); // 1_500_000 is i=15 -> logical 15-8=7
});

test('SampleRing.mergeSortedBatch: seamless live + backlog stitching & deduplication', () => {
  const ring = new AdcRing(32);
  // Simulate sparse BLE live samples every 1s: t = 10s, 11s, 12s
  ring.pushSample(10_000_000, 100, [5_000_000, 1_000_000, 0, 0, 0, 0]);
  ring.pushSample(11_000_000, 110, [5_000_000, 1_000_000, 0, 0, 0, 0]);
  ring.pushSample(12_000_000, 120, [5_000_000, 1_000_000, 0, 0, 0, 0]);

  // Prepend older backlog (t = 8s, 9s) + interleave high-res (10.5s, 11.5s) + duplicate 11s
  const added = ring.mergeSortedBatch([
    { tUs: 8_000_000,  seq: 80,  values: new Int32Array([4_900_000, 500_000, 0, 0, 0, 0]) },
    { tUs: 9_000_000,  seq: 90,  values: new Int32Array([4_950_000, 800_000, 0, 0, 0, 0]) },
    { tUs: 10_500_000, seq: 105, values: new Int32Array([5_100_000, 1_200_000, 0, 0, 0, 0]) },
    { tUs: 11_000_000, seq: 110, values: new Int32Array([5_200_000, 1_500_000, 0, 0, 0, 0]) },
    { tUs: 11_500_000, seq: 115, values: new Int32Array([5_150_000, 1_300_000, 0, 0, 0, 0]) },
  ]);

  assert.equal(added, 4); // 11s was deduplicated/updated, 4 new points inserted
  assert.equal(ring.n, 7);
  const times = [];
  for (let i = 0; i < ring.n; i++) times.push(ring.timeAt(i));
  assert.deepEqual(times, [8e6, 9e6, 10e6, 10.5e6, 11e6, 11.5e6, 12e6]);
  // Verify 11s got authoritative backlog value (5.2V)
  assert.ok(Math.abs(ring.valueAt(0, ring.at(4)) - 5.2) < 1e-6);
});

test('PdRing.mergeEvents: deduplicates & keeps time order', () => {
  const pd = new PdRing(32);
  pd.push({ tUs: 5000, kind: 'msg', sop: 0, dataHex: '6100', dataLen: 2 });
  const added = pd.mergeEvents([
    { tUs: 1000, kind: 'connect', sop: 0, dataHex: '', dataLen: 0 },
    { tUs: 5000, kind: 'msg', sop: 0, dataHex: '6100', dataLen: 2 },
    { tUs: 3000, kind: 'msg', sop: 0, dataHex: '6300', dataLen: 2 },
  ]);
  assert.equal(added, 2);
  assert.equal(pd.n, 3);
  assert.equal(pd.timeAt(0), 1000);
  assert.equal(pd.timeAt(1), 3000);
  assert.equal(pd.timeAt(2), 5000);
});

test('decimate: live bucket averaging with empty-bucket NaN & paused strided slicing', () => {
  const ring = new AdcRing(2000);
  const t0 = 1_000_000;
  // 1000 samples over 10s (100 SPS), skipping 4s..6s gap
  for (let i = 0; i < 1000; i++) {
    if (i >= 400 && i < 600) continue;
    const tUs = t0 + i * 10_000;
    ring.push({ tUs, seq: i, vbusUv: 5_000_000 + i * 1000, iUa: 1_000_000, dpUv: 0, dmUv: 0, cc1Uv: 0, cc2Uv: 0, energyNwh: 0 });
  }
  const tNow = ring.timeAt(ring.n - 1);

  // Live bucketed mode: plotWidthPx=100 -> nBuckets=100 < 800 samples
  const planLive = computeXs(ring, 0, true, 10, t0, tNow, 100);
  assert.equal(planLive.bucketed, true);
  assert.ok(planLive.nOut >= 99 && planLive.nOut <= 102);
  const chV = fillChannel(ring, 0, 0, planLive);
  assert.ok(chV.lo >= 5.0 && chV.hi <= 6.0);
  // Gap buckets in the middle must be NaN (never interpolated flat line)
  assert.ok(Number.isNaN(chV.ys[Math.floor(planLive.nOut / 2)]));

  // Paused/zoomed strided mode on sub-slice [100, 200)
  const planZoom = computeXs(ring, 100, false, 1, t0, tNow, 400, 200);
  assert.equal(planZoom.bucketed, false);
  assert.equal(planZoom.stride, 1);
  assert.equal(planZoom.nOut, 100);
  const chZoom = fillChannel(ring, 100, 0, planZoom);
  assert.equal(chZoom.ys.length, 100);
  assert.ok(Math.abs(chZoom.ys[0] - 5.1) < 1e-4);
});
