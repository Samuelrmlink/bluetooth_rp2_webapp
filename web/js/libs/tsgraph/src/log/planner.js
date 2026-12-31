// Generic LOD tier selection, chunk builders, client-side rollup generator,
// and next-request planning for history fetching. Pure and DOM-free.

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
export const TIER_MASK_HIGH_RES = TIER_BIT.raw | TIER_BIT.t100ms;
export const TIER_MASK_COARSE = TIER_BIT.t1s | TIER_BIT.t10s | TIER_BIT.t1m;
export const CH_ENERGY = 0x40;

export function tierIndex(tier) {
  const idx = TIERS.indexOf(tier);
  return idx >= 0 ? idx : 0;
}

export function applyHighResCap(availMask, highResEnabled = true) {
  const mask = (typeof availMask === 'number' && Number.isFinite(availMask) && availMask > 0)
    ? (availMask & 0x1f)
    : TIER_BIT.raw;
  if (highResEnabled) return mask;
  const coarse = mask & TIER_MASK_COARSE;
  return coarse > 0 ? coarse : mask;
}

export function chooseTier(spanUs, plotPx, availMask = null, tierBias = 2.0, opts = null) {
  let px = Math.max(16, plotPx | 0);
  if (opts && typeof opts === 'object') {
    const tPts = Number(opts.targetPts);
    const pxCap = (Number.isFinite(tPts) && tPts > 0)
      ? Math.max(600, Math.round(tPts * 3.1))
      : 800;
    if (px > pxCap) px = pxCap;
  }
  const bias = Number.isFinite(Number(tierBias)) && Number(tierBias) > 0 ? Number(tierBias) : 2.0;
  const span = Math.max(0, Number(spanUs) || 0);
  const ideal = span / px;

  let available = null;
  if (typeof availMask === 'number') {
    const mask = (Number.isFinite(availMask) && availMask > 0) ? (availMask & 0x1f) : TIER_BIT.raw;
    if (mask === TIER_BIT.raw) return 'raw';
    available = tiersOfMask(mask);
  } else if (Array.isArray(availMask)) {
    available = availMask;
  }

  let best = null;
  for (const name of TIERS) {
    if (available && available.indexOf(name) < 0) continue;
    const b = TIER_BUCKET_US[name];
    if (b <= ideal * bias) best = name;
  }
  if (!best) {
    for (const name of TIERS) {
      if (!available || available.indexOf(name) >= 0) {
        best = name;
        break;
      }
    }
  }
  best = best || 'raw';

  if (best === 'raw' && opts && typeof opts === 'object') {
    const sps = Number(opts.sps) || 0;
    if (sps > 0 && span > 0) {
      const tPts = Number(opts.targetPts) || 260;
      const maxRawSamples = Math.max(600, Math.round(tPts * 6));
      const estRaw = (span * 1e-6) * sps;
      if (estRaw > maxRawSamples) {
        for (let i = 1; i < TIERS.length; i++) {
          const name = TIERS[i];
          if (available && available.indexOf(name) < 0) continue;
          const b = TIER_BUCKET_US[name];
          if (b > 0 && span / b >= 4) {
            return name;
          }
        }
      }
    }
  }

  return best;
}

export function isViewportFetchRelevant(active, a, b, targetTier) {
  if (!active) return false;
  if (active.from === 0 && active.to === 0) return true;
  if (targetTier && active.tier !== targetTier) return false;
  if (!(b > a)) return false;
  return active.from < b && active.to > a;
}

export function chooseOverviewTier(spanUs, availMask, targetTier, maxBuckets = 90) {
  const mask = (typeof availMask === 'number' && Number.isFinite(availMask) && availMask > 0)
    ? (availMask & 0x1f)
    : TIER_BIT.raw;
  const tIdx = tierIndex(targetTier);
  const span = Math.max(1, Number(spanUs) || 0);
  let fallback = null;
  for (let i = tIdx + 1; i < TIERS.length; i++) {
    const name = TIERS[i];
    if (!(mask & (1 << i))) continue;
    const b = TIER_BUCKET_US[name];
    if (!b) continue;
    fallback = name;
    const estBuckets = span / b;
    if (estBuckets >= 4 && estBuckets <= maxBuckets) return name;
    if (estBuckets < 4) return fallback;
  }
  return fallback;
}

export function nextRequest(a, b, covered, stepUsVal, maxRecs) {
  const missing = subtractIntervals(a, b, covered);
  if (!missing.length) return null;
  const last = missing[missing.length - 1];
  const span = Math.max(1, stepUsVal) * Math.max(1, maxRecs);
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
      const scale = channels?.[c]?.scale ?? 1;
      v[c][i] = (s.values?.[c] ?? 0) * scale;
    }
  }
  const chMask = ((1 << Math.min(30, nCh)) - 1) | CH_ENERGY;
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

export function chunkFromRollup(decoded, channels, { from, to, t0Us } = {}) {
  if (!decoded || typeof decoded !== 'object') return null;
  const tier = String(decoded.tier || 't1s');
  const rawBucketUs = Number(decoded.bucketUs ?? TIER_BUCKET_US[tier] ?? 1_000_000) || 1_000_000;
  const foldStride = Math.max(1, Number(decoded.foldStride ?? 1) || 1);
  const bucketUs = Number(decoded.effectiveBucketUs ?? (rawBucketUs * foldStride)) || rawBucketUs;
  const n = decoded.n ?? (decoded.t ? decoded.t.length : 0);
  const nCh = Math.max(1, decoded.nCh || channels?.length || decoded.mean?.length || 2);
  const t = decoded.t instanceof Float64Array ? decoded.t : Float64Array.from(decoded.t || []);
  const count = decoded.count instanceof Uint16Array ? decoded.count : Uint16Array.from(decoded.count || []);

  const alreadyScaled = decoded.scaled !== false;
  const scaleCols = (src) => {
    const out = new Array(nCh).fill(null);
    if (!Array.isArray(src)) return out;
    for (let c = 0; c < nCh; c++) {
      const col = src[c];
      if (!col) continue;
      if (alreadyScaled) {
        out[c] = col instanceof Float32Array ? col : Float32Array.from(col);
      } else {
        const scale = channels?.[c]?.scale ?? 1e-6;
        const arr = new Float32Array(n);
        for (let i = 0; i < n; i++) arr[i] = (col[i] ?? 0) * scale;
        out[c] = arr;
      }
    }
    return out;
  };

  const mean = scaleCols(decoded.mean);
  const min = scaleCols(decoded.min);
  const max = scaleCols(decoded.max);

  const cFrom = from !== undefined
    ? from
    : (decoded.tStartUs > 0 ? decoded.tStartUs : (n ? t[0] : 0));
  const cTo = to !== undefined
    ? to
    : (decoded.tEndUs > cFrom ? decoded.tEndUs : (n ? t[n - 1] + Math.max(1, bucketUs) : cFrom));
  const effT0Us = t0Us !== undefined ? t0Us : (decoded.t0Us || cFrom);

  const chunk = {
    tier,
    ch: decoded.chMask ?? ((1 << Math.min(30, nCh)) - 1),
    nCh,
    bucketUs,
    rawBucketUs,
    foldStride,
    t0Us: effT0Us,
    tStartUs: cFrom,
    tEndUs: cTo,
    from: cFrom,
    to: cTo,
    n,
    t,
    mean,
    min,
    max,
    count,
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}

// Builds a client-side multi-channel rollup chunk (mean / min / max / count)
// from raw timestamp + column arrays so large offline captures zoom smoothly at 60 fps.
export function buildRollupChunkFromRaw(tUs, cols, tier, t0Us = 0) {
  const n = tUs?.length || 0;
  const bucketUs = TIER_BUCKET_US[tier];
  if (!n || !bucketUs) return null;
  const nCh = Array.isArray(cols) ? cols.length : 0;
  if (!nCh) return null;

  const baseT0 = t0Us || tUs[0];
  // Pass 1: count distinct non-empty buckets
  let buckets = 0;
  let prevB = NaN;
  for (let i = 0; i < n; i++) {
    const b = Math.floor((tUs[i] - baseT0) / bucketUs);
    if (b !== prevB) {
      buckets++;
      prevB = b;
    }
  }
  if (!buckets) return null;

  const tOut = new Float64Array(buckets);
  const cntOut = new Uint16Array(buckets);
  const meanOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const minOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const maxOut = Array.from({ length: nCh }, () => new Float32Array(buckets));
  const sumTmp = new Float64Array(nCh);
  const cntTmp = new Int32Array(nCh);
  const minTmp = new Float64Array(nCh);
  const maxTmp = new Float64Array(nCh);

  let outIdx = -1;
  let curB = NaN;
  let curSamples = 0;

  const flush = () => {
    if (outIdx < 0) return;
    cntOut[outIdx] = Math.min(65535, curSamples);
    for (let c = 0; c < nCh; c++) {
      if (cntTmp[c] > 0) {
        meanOut[c][outIdx] = sumTmp[c] / cntTmp[c];
        minOut[c][outIdx] = minTmp[c];
        maxOut[c][outIdx] = maxTmp[c];
      } else {
        meanOut[c][outIdx] = NaN;
        minOut[c][outIdx] = NaN;
        maxOut[c][outIdx] = NaN;
      }
    }
  };

  for (let i = 0; i < n; i++) {
    const b = Math.floor((tUs[i] - baseT0) / bucketUs);
    if (b !== curB) {
      flush();
      outIdx++;
      curB = b;
      curSamples = 0;
      tOut[outIdx] = baseT0 + b * bucketUs;
      for (let c = 0; c < nCh; c++) {
        sumTmp[c] = 0;
        cntTmp[c] = 0;
        minTmp[c] = Infinity;
        maxTmp[c] = -Infinity;
      }
    }
    curSamples++;
    for (let c = 0; c < nCh; c++) {
      const val = cols[c][i];
      if (!Number.isFinite(val)) continue;
      sumTmp[c] += val;
      cntTmp[c]++;
      if (val < minTmp[c]) minTmp[c] = val;
      if (val > maxTmp[c]) maxTmp[c] = val;
    }
  }
  flush();

  const from = tUs[0];
  const to = Math.max(tUs[n - 1] + 1, tOut[buckets - 1] + bucketUs);
  const chunk = {
    tier,
    ch: (1 << Math.min(30, nCh)) - 1,
    nCh,
    bucketUs,
    rawBucketUs: bucketUs,
    foldStride: 1,
    t0Us: baseT0,
    tStartUs: from,
    tEndUs: to,
    from,
    to,
    n: buckets,
    t: tOut,
    mean: meanOut,
    min: minOut,
    max: maxOut,
    count: cntOut,
  };
  chunk.bytes = chunkBytes(chunk);
  return chunk;
}
