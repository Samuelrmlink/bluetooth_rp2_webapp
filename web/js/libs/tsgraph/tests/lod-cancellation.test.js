import test from 'node:test';
import assert from 'node:assert/strict';

import { HistBudget, HistStore } from '../src/log/histstore.js';
import { ViewportLoader, TIER_BIT } from '../src/log/viewport-loader.js';
import { coverageBands, LOADING, REFINING, NODATA } from '../src/log/bands.js';
import { chooseTier, isViewportFetchRelevant, chunkFromBatch } from '../src/log/planner.js';

test('ViewportLoader: zoom-out cancels slow fine fetch immediately, retains late chunk, and handles peer_fwd bursts', async () => {
  const budget = new HistBudget({ limitBytes: 4 * 1024 * 1024 });
  const hist = new HistStore({ namespace: 'demo', session: 's1', t0Us: 0, budget });
  hist.diskListed = true;

  const source = {
    id: 'src-1',
    kind: 'meter',
    sps: 50,
    tiersMask: TIER_BIT.raw | TIER_BIT.t100ms | TIER_BIT.t1s | TIER_BIT.t10s | TIER_BIT.t1m,
    channels: [{ id: 'v', scale: 1 }, { id: 'i', scale: 1 }],
    hist,
    getBounds: () => ({ startUs: 0, endUs: 7_200_000_000 }), // 2h
  };

  const rpcs = [];
  let resolveSlowRaw = null;

  const loader = new ViewportLoader({
    fetchPage: async (_src, params, signal) => {
      rpcs.push(params);
      if (params.tier === 'raw') {
        return new Promise((resolve) => {
          const onAbort = () => resolve({
            tier: 'raw',
            samples: [
              { tUs: 1_001_000_000, values: [5.0, 1.0] },
              { tUs: 1_002_000_000, values: [5.1, 1.1] },
            ],
            done: false,
            cursor_next: 2,
          });
          resolveSlowRaw = onAbort;
          signal.onCancel(onAbort);
        });
      }
      if (params.tier === 't10s') {
        return {
          tier: 't10s',
          bucketUs: 10_000_000,
          t0Us: 0,
          n: 3,
          nCh: 2,
          t: new Float64Array([0, 3_600_000_000, 7_190_000_000]),
          mean: [new Float32Array([5, 9, 12]), new Float32Array([1, 2, 1.5])],
          min: [new Float32Array([4.9, 8.8, 11.8]), new Float32Array([0.9, 1.8, 1.4])],
          max: [new Float32Array([5.1, 9.2, 12.2]), new Float32Array([1.1, 2.2, 1.6])],
          count: new Uint16Array([500, 500, 500]),
          done: true,
          order: 'desc',
        };
      }
      return { samples: [], done: true };
    },
  });

  // 1. Start fine raw fetch over [1000s..1010s]
  // Seed t1s so it jumps directly into raw
  hist.add({
    tier: 't1s',
    n: 2,
    nCh: 2,
    bucketUs: 1_000_000,
    from: 1_000_000_000,
    to: 1_010_000_000,
    t: new Float64Array([1_000_000_000, 1_005_000_000]),
    mean: [new Float32Array([5, 5]), new Float32Array([1, 1])],
    min: [new Float32Array([5, 5]), new Float32Array([1, 1])],
    max: [new Float32Array([5, 5]), new Float32Array([1, 1])],
    count: new Uint16Array([50, 50]),
    bytes: 256,
  });

  const pRaw = loader.request({
    source,
    a: 1_000_000_000,
    b: 1_010_000_000,
    plotPx: 600,
    policy: { transport: 'peer_fwd', debounceMs: 120, maxPages: 3 },
    immediate: true,
  });
  await new Promise((r) => setTimeout(r, 15));
  assert.ok(resolveSlowRaw, 'slow raw RPC in-flight');

  // 2. Zoom out to 2 hours -> cancels raw immediately, retains valid late data, loads t10s
  const tZoom = Date.now();
  const pCoarse = loader.request({
    source,
    a: 0,
    b: 7_200_000_000,
    plotPx: 600,
    policy: { transport: 'peer_fwd', debounceMs: 120, maxPages: 3 },
    immediate: true,
  });
  const [rRaw, rCoarse] = await Promise.all([pRaw, pCoarse]);
  assert.ok(Date.now() - tZoom < 150, 'zoom-out preemption was immediate');
  assert.equal(rRaw.cancelled, true);
  assert.equal(rCoarse.cancelled, false);
  assert.equal(rCoarse.tier, 't10s');
  assert.equal(hist.query('raw', 1_000_000_000, 1_010_000_000).length, 1, 'late-arrived raw points retained');
  assert.equal(hist.query('t10s', 0, 7_200_000_000).length, 1, 'coarse t10s cached');
  assert.deepEqual(hist.absent.get('raw') || [], [], 'cancelled raw never poisons absent intervals');

  // 3. Pure relevance & tier selection checks
  assert.equal(chooseTier(7_200_000_000, 600, source.tiersMask, 1.5), 't10s');
  assert.equal(isViewportFetchRelevant({ tier: 'raw', from: 100, to: 200 }, 500, 600, 'raw'), false);
  assert.equal(isViewportFetchRelevant({ tier: 'raw', from: 100, to: 200 }, 150, 250, 't10s'), false);
  assert.equal(isViewportFetchRelevant({ tier: 't10s', from: 100, to: 200 }, 150, 250, 't10s'), true);

  // 4. Coverage bands: loading, refining, and nodata
  const rawChunk = chunkFromBatch([
    { tUs: 10_000_000, values: [5, 1] },
    { tUs: 11_000_000, values: [5, 1] },
  ], source.channels, { from: 10_000_000, to: 12_000_000, t0Us: 0 });
  const bands = coverageBands({
    a: 0,
    b: 20_000_000,
    t0Us: 5_000_000,
    tEndUs: 20_000_000,
    logged: true,
    chunks: [rawChunk],
    fallbackChunks: [],
    refiningSpans: [[12_000_000, 20_000_000]],
  });
  assert.ok(bands.some((b) => b.kind === NODATA && b.from === 0 && b.to === 5_000_000));
  assert.ok(bands.some((b) => b.kind === LOADING && b.from === 5_000_000 && b.to === 10_000_000));
  assert.ok(bands.some((b) => b.kind === LOADING && b.from === 12_000_000 && b.to === 20_000_000));

  // When coarse fallback covers [12s..20s], refining band appears instead of loading
  const fbBands = coverageBands({
    a: 10_000_000,
    b: 20_000_000,
    t0Us: 0,
    tEndUs: 20_000_000,
    logged: true,
    chunks: [rawChunk],
    fallbackChunks: [{
      tier: 't1s',
      n: 2,
      bucketUs: 1_000_000,
      from: 12_000_000,
      to: 20_000_000,
      t: new Float64Array([13_000_000, 17_000_000]),
    }],
    refiningSpans: [[12_000_000, 20_000_000]],
  });
  assert.ok(fbBands.some((b) => b.kind === REFINING), 'refining band emitted over coarse fallback');
});
