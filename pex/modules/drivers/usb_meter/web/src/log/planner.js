// Tier selection, chunk helpers, and next-request planning for history fetching.
// Pure and DOM-free.

import { subtractIntervals } from './intervals.js';

export const TIERS = ['raw', 't100ms', 't1s', 't10s', 't1m'];
export const TIER_BUCKET_US = Object.freeze({
  raw: 0,
  t100ms: 100_000,
  t1s: 1_000_000,
  t10s: 10_000_000,
  t1m: 60_000_000,
});
export const TIER_BIT = Object.freeze({ raw: 1, t100ms: 2, t1s: 4, t10s: 8, t1m: 16 });
export const CH_ENERGY = 0x40;

export function chooseTier(spanUs, plotPx, available) {
  const px = Math.max(16, plotPx | 0);
  const ideal = spanUs / px;
  let best = null;
  for (const name of TIERS) {
    if (available && available.indexOf(name) < 0) continue;
    const b = TIER_BUCKET_US[name];
    if (b <= ideal * 2) best = name;
  }
  if (best) return best;
  for (const name of TIERS) if (!available || available.indexOf(name) >= 0) return name;
  return 'raw';
}

// Newest missing slice of [a, b), capped to maxRecs * stepUs, so the part
// closest to "now" (e.g. a recent reconnect gap) fills in first.
export function nextRequest(a, b, covered, stepUs, maxRecs) {
  const missing = subtractIntervals(a, b, covered);
  if (!missing.length) return null;
  const last = missing[missing.length - 1];
  const span = Math.max(1, stepUs) * Math.max(1, maxRecs);
  return { from: Math.max(last[0], last[1] - span), to: last[1], missing };
}

export function stepUs(tier, rateSps) {
  if (tier === 'raw') return 1e6 / (rateSps > 0 ? rateSps : 50);
  if (tier === 'pd') return 20_000;
  return TIER_BUCKET_US[tier] || 100_000;
}

export function tiersOfMask(mask) {
  const out = [];
  for (let i = 0; i < TIERS.length; i++) if (mask & (1 << i)) out.push(TIERS[i]);
  return out;
}

export function lowerBound(t, n, x) {
  let lo = 0;
  let hi = n;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (t[mid] < x) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

export function chunkBytes(chunk) {
  if (!chunk) return 0;
  let b = (chunk.t ? chunk.t.byteLength : 0) + (chunk.energy ? chunk.energy.byteLength : 0) + 64;
  for (const key of ['v', 'mean', 'min', 'max']) {
    if (!chunk[key]) continue;
    for (const col of chunk[key]) if (col) b += col.byteLength;
  }
  if (chunk.count) b += chunk.count.byteLength;
  return b;
}

// Converts a slice of a SampleRing into a raw history chunk (physical units).
export function chunkFromRing(ring, first, count, t0Us, chMask = 0xff) {
  const n = Math.max(0, Math.min(count, ring.n - first));
  const nCh = ring.nCh;
  const t = new Float64Array(n);
  const energy = (chMask & CH_ENERGY) ? new Float64Array(n) : null;
  const v = [];
  for (let c = 0; c < nCh; c++) {
    v.push((chMask & (1 << c)) ? new Float32Array(n) : null);
  }
  for (let i = 0; i < n; i++) {
    const p = ring.at(first + i);
    t[i] = ring.tUs[p];
    for (let c = 0; c < nCh; c++) {
      if (v[c]) v[c][i] = ring.valueAt(c, p);
    }
    if (energy) energy[i] = ring.energyNwh[p];
  }
  const chunk = {
    tier: 'raw',
    ch: chMask,
    nCh,
    bucketUs: 0,
    t0Us,
    n,
    t,
    v,
    energy,
    from: n ? t[0] : 0,
    to: n ? t[n - 1] + 1 : 0,
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}

// Converts a decoded sample batch from usb_meter.log_query into a HistStore chunk.
export function chunkFromBatch(batch, channels, { from, to, t0Us = 0, tier = 'raw', bucketUs = 0 } = {}) {
  const n = Array.isArray(batch) ? batch.length : 0;
  const nCh = Math.max(1, channels?.length || (n ? batch[0].values.length : 2));
  const t = new Float64Array(n);
  const energy = new Float64Array(n);
  const v = Array.from({ length: nCh }, () => new Float32Array(n));
  for (let i = 0; i < n; i++) {
    const s = batch[i];
    t[i] = s.tUs;
    energy[i] = s.energyNwh || 0;
    for (let c = 0; c < nCh; c++) {
      const scale = channels?.[c]?.scale ?? 1e-6;
      v[c][i] = (s.values?.[c] ?? 0) * scale;
    }
  }
  const chMask = ((1 << nCh) - 1) | CH_ENERGY;
  const cFrom = from !== undefined ? from : (n ? t[0] : 0);
  const cTo = to !== undefined ? to : (n ? t[n - 1] + 1 : cFrom);
  const chunk = {
    tier,
    ch: chMask,
    nCh,
    bucketUs,
    t0Us,
    n,
    t,
    v,
    energy,
    from: cFrom,
    to: cTo,
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}
