// Generic graph series builder: merges live SampleRing with historical chunks in
// one pass using t0-anchored fixed-grid weighted boxcar decimation (live ring wins
// unless liveIsThrottled + raw chunks override). Supports both declarative seriesSpecs
// (with arbitrary derive() and integrateFrom pipelines) and numeric channel indices.
// Pure and DOM-free.

import { lowerBound } from './planner.js';
import { mergeIntervals, subtractIntervals } from './intervals.js';

export const CH_IDX_POWER = -1;
export const CH_IDX_ENERGY = -2;
export const ENERGY_MAX_GAP_S = 5.0;

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/**
 * Generic trapezoidal integrator over time-series (xs in seconds, ys in rate units).
 *   dAcc = 0.5 * (y_prev + y_cur) * dt_s * scale
 * Default scale = 1 / 3600 (converts W*s -> Wh, A*s -> Ah, etc.).
 */
export function integrateSeries(xs, ys, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialValue = 0,
  scale = 1 / 3600,
  anchorValue = null,
  anchorIdx = -1,
} = {}) {
  const n = Math.min(xs?.length || 0, ys?.length || 0);
  const out = new Float64Array(n);
  let acc = Number.isFinite(initialValue) ? initialValue : 0;
  let prevX = NaN;
  let prevY = NaN;
  let lastFinite = -1;

  for (let i = 0; i < n; i++) {
    const x = xs[i];
    const y = ys[i];
    if (x === null || x === undefined || y === null || y === undefined || !Number.isFinite(x) || !Number.isFinite(y)) {
      out[i] = NaN;
      prevX = NaN;
      prevY = NaN;
      continue;
    }
    if (Number.isFinite(prevX) && Number.isFinite(prevY)) {
      const dt = x - prevX;
      if (dt > 0 && dt <= maxGapSec) {
        acc += 0.5 * (prevY + y) * dt * scale;
      }
    }
    out[i] = acc;
    prevX = x;
    prevY = y;
    lastFinite = i;
  }

  const targetIdx = anchorIdx >= 0 && anchorIdx < n && Number.isFinite(out[anchorIdx])
    ? anchorIdx
    : lastFinite;
  if (anchorValue !== null && anchorValue !== undefined && Number.isFinite(anchorValue) && targetIdx >= 0) {
    const offset = anchorValue - out[targetIdx];
    if (offset !== 0) {
      for (let i = 0; i < n; i++) {
        if (Number.isFinite(out[i])) out[i] += offset;
      }
    }
  }
  return out;
}

export function integrateEnergyWh(xs, ps, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialWh = 0,
  anchorWh = null,
  anchorIdx = -1,
} = {}) {
  return integrateSeries(xs, ps, {
    maxGapSec,
    initialValue: initialWh,
    scale: 1 / 3600,
    anchorValue: anchorWh,
    anchorIdx,
  });
}

// Segment-local, time-invariant energy integrator.
// Splits on NaN or dt > maxGapSec and anchors each contiguous segment strictly to its
// own immutable recorded hardware checkpoints (recNwh) so historical Wh at any fixed
// horizontal timestamp NEVER drifts as new live samples or readout totals arrive.
function integrateEnergySegmented(xs, power, recNwh, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialWh = 0,
} = {}) {
  const n = Math.min(xs?.length || 0, power?.length || 0);
  const out = new Float64Array(n);
  const raw = new Float64Array(n);
  let runAcc = Number.isFinite(initialWh) ? initialWh : 0;
  let i = 0;

  while (i < n) {
    if (!Number.isFinite(xs[i]) || !Number.isFinite(power[i])) {
      out[i] = NaN;
      i++;
      continue;
    }
    const segStart = i;
    let segEnd = i;
    raw[segStart] = 0;
    while (segEnd + 1 < n) {
      const nx = xs[segEnd + 1];
      const np = power[segEnd + 1];
      if (!Number.isFinite(nx) || !Number.isFinite(np)) break;
      const dt = nx - xs[segEnd];
      if (!(dt >= 0) || dt > maxGapSec) break;
      raw[segEnd + 1] = raw[segEnd] + 0.5 * (power[segEnd] + np) * (dt / 3600);
      segEnd++;
    }

    const cps = [];
    if (recNwh) {
      for (let k = segStart; k <= segEnd; k++) {
        const en = recNwh[k];
        if (!Number.isFinite(en) || en === 0) continue;
        const wh = en * 1e-9;
        if (cps.length && cps[cps.length - 1].wh === wh) {
          cps[cps.length - 1].idx = k;
        } else {
          cps.push({ idx: k, wh });
        }
      }
    }

    if (cps.length >= 3) {
      const c0 = cps[0];
      for (let k = segStart; k <= c0.idx; k++) {
        out[k] = c0.wh - (raw[c0.idx] - raw[k]);
      }
      for (let ci = 0; ci + 1 < cps.length; ci++) {
        const a = cps[ci];
        const b = cps[ci + 1];
        const dRaw = raw[b.idx] - raw[a.idx];
        const residual = (b.wh - a.wh) - dRaw;
        const spanT = Math.max(1e-9, xs[b.idx] - xs[a.idx]);
        for (let k = a.idx + 1; k <= b.idx; k++) {
          const tFrac = (xs[k] - xs[a.idx]) / spanT;
          out[k] = a.wh + (raw[k] - raw[a.idx]) + tFrac * residual;
        }
      }
      const cl = cps[cps.length - 1];
      for (let k = cl.idx + 1; k <= segEnd; k++) {
        out[k] = cl.wh + (raw[k] - raw[cl.idx]);
      }
      runAcc = out[segEnd];
    } else if (cps.length >= 1) {
      const cl = cps[cps.length - 1];
      const off = cl.wh - raw[cl.idx];
      for (let k = segStart; k <= segEnd; k++) {
        out[k] = raw[k] + off;
      }
      runAcc = out[segEnd];
    } else {
      for (let k = segStart; k <= segEnd; k++) {
        out[k] = runAcc + raw[k];
      }
      runAcc = out[segEnd];
    }

    i = segEnd + 1;
  }
  return out;
}

// Evaluates a declarative derived series spec over the built series arrays.
export function deriveSeries(xs, ysById, yMinById, yMaxById, spec, ctx = {}) {
  const n = xs?.length || 0;
  const y = new Float64Array(n);
  const yMin = new Float64Array(n);
  const yMax = new Float64Array(n);
  let lo = Infinity;
  let hi = -Infinity;

  const colsByIdx = ctx.ysMap || new Map();
  const minByIdx = ctx.yMinMap || new Map();
  const maxByIdx = ctx.yMaxMap || new Map();

  const sampleProxy = {
    tSec: 0,
    get(key) {
      const arr = typeof key === 'number' ? colsByIdx.get(key) : ysById.get(key);
      return arr ? arr[sampleProxy._i] : NaN;
    },
    getMin(key) {
      const arr = typeof key === 'number' ? minByIdx.get(key) : yMinById.get(key);
      if (arr) return arr[sampleProxy._i];
      return sampleProxy.get(key);
    },
    getMax(key) {
      const arr = typeof key === 'number' ? maxByIdx.get(key) : yMaxById.get(key);
      if (arr) return arr[sampleProxy._i];
      return sampleProxy.get(key);
    },
    _i: 0,
  };

  for (let i = 0; i < n; i++) {
    sampleProxy._i = i;
    sampleProxy.tSec = xs[i];
    const val = Number(spec.derive(sampleProxy, i, ctx));
    if (!Number.isFinite(val)) {
      y[i] = NaN;
      yMin[i] = NaN;
      yMax[i] = NaN;
      continue;
    }
    y[i] = val;
    let loV = val;
    let hiV = val;
    if (typeof spec.deriveBounds === 'function') {
      const b = spec.deriveBounds(sampleProxy, i, val, ctx);
      if (Array.isArray(b) && b.length === 2) {
        if (Number.isFinite(b[0])) loV = Math.min(val, b[0]);
        if (Number.isFinite(b[1])) hiV = Math.max(val, b[1]);
      }
    }
    yMin[i] = loV;
    yMax[i] = hiV;
    if (loV < lo) lo = loV;
    if (hiV > hi) hi = hiV;
  }
  return { y, yMin, yMax, lo, hi };
}

function integrateRingPrefixWh(ring, endIdx, maxGapSec = ENERGY_MAX_GAP_S) {
  if (!ring || ring.n < 2 || endIdx <= 0 || endIdx > 50000) return 0;
  const last = Math.min(endIdx, ring.n - 1);
  let acc = 0;
  let prevT = ring.timeAt(0);
  let prevP = ring.valueAt(CH_IDX_POWER, ring.at(0));
  for (let i = 1; i <= last; i++) {
    const p = ring.at(i);
    const t = ring.tUs[p];
    const pw = ring.valueAt(CH_IDX_POWER, p);
    if (Number.isFinite(prevP) && Number.isFinite(pw)) {
      const dt = (t - prevT) * 1e-6;
      if (dt > 0 && dt <= maxGapSec) {
        acc += 0.5 * (prevP + pw) * (dt / 3600);
      }
    }
    prevT = t;
    prevP = pw;
  }
  return acc;
}

function resolveRequestedChannels(o, nCh) {
  if (Array.isArray(o.channels)) return o.channels;
  const specs = Array.isArray(o.seriesSpecs) ? o.seriesSpecs : [];
  if (!specs.length) return [0, 1];
  const chSet = new Set();
  let hasDerive = false;
  for (const s of specs) {
    if (Number.isInteger(s.colIdx) && s.colIdx >= 0) chSet.add(s.colIdx);
    else if (Number.isInteger(s.chIdx)) chSet.add(s.chIdx);
    if (typeof s.derive === 'function') hasDerive = true;
  }
  // If any derived series exists, include all physical columns so derive(sample) can read them.
  if (hasDerive) {
    for (let c = 0; c < nCh; c++) chSet.add(c);
  }
  return [...chSet];
}

function finalizeDeclarativeSeries(result, o, maxRollupBucketUs, bucketS) {
  const specs = Array.isArray(o.seriesSpecs) ? o.seriesSpecs : null;
  const ysById = new Map();
  const yMinById = new Map();
  const yMaxById = new Map();
  const loById = new Map();
  const hiById = new Map();
  result.ysById = ysById;
  result.yMinById = yMinById;
  result.yMaxById = yMaxById;
  result.loById = loById;
  result.hiById = hiById;
  if (!specs || !specs.length) return result;

  // 1. Bind direct / legacy-indexed series first
  for (const s of specs) {
    if (s.derive || s.integrateFrom) continue;
    const key = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx;
    if (key !== null && key !== undefined && result.ysMap.has(key)) {
      ysById.set(s.id, result.ysMap.get(key));
      if (result.yMinMap.has(key)) yMinById.set(s.id, result.yMinMap.get(key));
      if (result.yMaxMap.has(key)) yMaxById.set(s.id, result.yMaxMap.get(key));
      loById.set(s.id, result.loMap.get(key));
      hiById.set(s.id, result.hiMap.get(key));
    }
  }

  // 2. Evaluate derived series
  const ctx = {
    ysMap: result.ysMap,
    yMinMap: result.yMinMap,
    yMaxMap: result.yMaxMap,
    t0Us: o.t0Us,
  };
  for (const s of specs) {
    if (typeof s.derive !== 'function') continue;
    // Fast path: if legacy chIdx === CH_IDX_POWER was already computed, reuse unless custom derive
    const d = deriveSeries(result.xs, ysById, yMinById, yMaxById, s, ctx);
    ysById.set(s.id, d.y);
    yMinById.set(s.id, d.yMin);
    yMaxById.set(s.id, d.yMax);
    loById.set(s.id, d.lo);
    hiById.set(s.id, d.hi);
    if (Number.isInteger(s.chIdx)) {
      result.ysMap.set(s.chIdx, d.y);
      result.yMinMap.set(s.chIdx, d.yMin);
      result.yMaxMap.set(s.chIdx, d.yMax);
      result.loMap.set(s.chIdx, d.lo);
      result.hiMap.set(s.chIdx, d.hi);
    }
  }

  // 3. Evaluate integrated series
  for (const s of specs) {
    if (!s.integrateFrom) continue;
    // If legacy CH_IDX_ENERGY was already built in result.ysMap, reuse it when chIdx === CH_IDX_ENERGY
    if (s.chIdx === CH_IDX_ENERGY && result.ysMap.has(CH_IDX_ENERGY)) {
      ysById.set(s.id, result.ysMap.get(CH_IDX_ENERGY));
      loById.set(s.id, result.loMap.get(CH_IDX_ENERGY));
      hiById.set(s.id, result.hiMap.get(CH_IDX_ENERGY));
      continue;
    }
    const srcArr = ysById.get(s.integrateFrom);
    if (!srcArr) continue;
    const rollupS = maxRollupBucketUs * 1e-6;
    const anchorVal = (s.anchorKey && o.anchors && Number.isFinite(o.anchors[s.anchorKey]))
      ? o.anchors[s.anchorKey]
      : null;
    const ey = integrateSeries(result.xs, srcArr, {
      maxGapSec: Math.max(s.maxGapSec || ENERGY_MAX_GAP_S, bucketS * 1.5, rollupS * 1.5),
      scale: s.integrateScale ?? (1 / 3600),
      anchorValue: anchorVal,
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < ey.length; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysById.set(s.id, ey);
    loById.set(s.id, elo);
    hiById.set(s.id, ehi);
    if (Number.isInteger(s.chIdx)) {
      result.ysMap.set(s.chIdx, ey);
      result.loMap.set(s.chIdx, elo);
      result.hiMap.set(s.chIdx, ehi);
    }
  }

  return result;
}

export function buildSeries(o) {
  const { a, b, t0Us } = o;
  const chunks = o.chunks || [];
  const fallbackChunks = o.fallbackChunks || [];
  const ring = o.ring && o.ring.n ? o.ring : null;
  const nCh = o.nCh ?? ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || 6);
  const channels = resolveRequestedChannels(o, nCh);
  const vbusIdx = o.vbusIdx ?? ring?.vbusIdx ?? 0;
  const ibusIdx = o.ibusIdx ?? ring?.ibusIdx ?? 1;
  const ringStart = ring ? ring.timeAt(0) : Infinity;
  const ringEnd = ring ? ring.timeAt(ring.n - 1) + 1 : -Infinity;

  const primaryRawIntervals = [];
  for (const c of chunks) {
    if (c && c.n > 0 && c.tier === 'raw') primaryRawIntervals.push([c.from, c.to]);
  }
  const rawBeatsRing = !!(o.liveIsThrottled && primaryRawIntervals.length > 0);
  const rawCovered = rawBeatsRing ? mergeIntervals(primaryRawIntervals) : [];

  const ringSlices = [];
  let count = 0;
  if (ring) {
    const holes = o.holes || [];
    const crossesHole = (t1, t2) => {
      for (const h of holes) if (h[0] < t2 && h[1] > t1) return true;
      return false;
    };
    const rWindows = rawBeatsRing ? subtractIntervals(a, b + 1, rawCovered) : [[a, b + 1]];
    for (const [rw0, rw1] of rWindows) {
      let s0 = ring.lowerBound(rw0);
      let s1 = ring.lowerBound(rw1);
      // Include one bracketing sample on each viewport edge when not crossing a hole,
      // so zooming in narrower than the sample period (e.g. 2 SPS at 100 ms) keeps the line.
      if (rw0 <= a && s0 > 0 && (s0 >= ring.n || ring.timeAt(s0) > rw0) && !crossesHole(ring.timeAt(s0 - 1), rw0)) s0 -= 1;
      if (rw1 >= b && s1 > s0 && s1 < ring.n && ring.timeAt(s1 - 1) < b && !crossesHole(ring.timeAt(s1 - 1), ring.timeAt(s1))) s1 += 1;
      if (s1 > s0) {
        ringSlices.push([s0, s1]);
        count += s1 - s0;
      }
    }
  }
  const r0 = ringSlices.length ? ringSlices[0][0] : (ring ? ring.lowerBound(a) : 0);
  const r1 = ringSlices.length ? ringSlices[ringSlices.length - 1][1] : r0;

  let windows;
  if (rawBeatsRing) {
    windows = [[a, b + 1]];
  } else {
    windows = [[a, Math.min(b + 1, ringStart)]];
    for (const h of o.holes || []) {
      const w0 = Math.max(a, h[0] + 1);
      const w1 = Math.min(b + 1, h[1]);
      if (w1 > w0) windows.push([w0, w1]);
    }
  }

  const segs = [];
  const primaryCovered = [];
  const sliceChunkInto = (c, winList, targetSegs, isFallback = false) => {
    if (!c || !c.n) return;
    const cBucket = c.bucketUs || 0;
    const halfB = c.tier !== 'raw' ? cBucket * 0.5 : 0;
    for (const [w0, w1] of winList) {
      if (w1 <= w0) continue;
      if (isFallback && halfB > 0 && !(w0 <= a && w1 >= b)) {
        let i0 = lowerBound(c.t, c.n, w0 - halfB);
        let i1 = lowerBound(c.t, c.n, w1 - halfB);
        while (i0 < i1 && c.t[i0] + halfB < w0) i0++;
        while (i1 > i0 && c.t[i1 - 1] + halfB >= w1) i1--;
        if (i1 > i0) {
          targetSegs.push({ c, i0, i1 });
          count += i1 - i0;
        }
        continue;
      }
      let i0 = lowerBound(c.t, c.n, w0);
      if (i0 > 0 && (w0 <= a || (cBucket > 0 && c.t[i0 - 1] + cBucket > w0))) i0 -= 1;
      let i1 = lowerBound(c.t, c.n, w1);
      if (i1 < c.n && w1 >= b && (i1 - i0 < 2 || cBucket > 0)) i1 += 1;
      if (i1 > i0) {
        targetSegs.push({ c, i0, i1 });
        count += i1 - i0;
      }
    }
  };

  for (const c of chunks) {
    if (!c || !c.n) continue;
    sliceChunkInto(c, windows, segs, false);
    for (const [w0, w1] of windows) {
      const cf = Math.max(w0, c.from ?? c.t[0]);
      const ct = Math.min(w1, c.to ?? (c.t[c.n - 1] + Math.max(1, c.bucketUs || 0)));
      if (ct > cf) primaryCovered.push([cf, ct]);
    }
  }

  if (fallbackChunks.length) {
    const higherCovered = [...primaryCovered];
    if (ring) {
      const ringValid = subtractIntervals(
        Math.max(a, ringStart),
        Math.min(b + 1, ringEnd),
        mergeIntervals(o.holes || []),
      );
      for (const iv of ringValid) higherCovered.push(iv);
    }
    let coveredSoFar = mergeIntervals(higherCovered);
    for (const fc of fallbackChunks) {
      if (!fc || !fc.n) continue;
      const fbFrom = Math.max(a, fc.from ?? fc.t[0]);
      const fbTo = Math.min(b + 1, fc.to ?? (fc.t[fc.n - 1] + Math.max(1, fc.bucketUs || 0)));
      if (fbTo <= fbFrom) continue;
      const fbWins = subtractIntervals(fbFrom, fbTo, coveredSoFar);
      if (!fbWins.length) continue;
      const beforeSegs = segs.length;
      sliceChunkInto(fc, fbWins, segs, true);
      if (segs.length > beforeSegs) {
        coveredSoFar = mergeIntervals([...coveredSoFar, ...fbWins]);
      }
    }
  }

  const nBuckets = clamp(Math.floor(o.plotPx || 600), 64, 4000);
  const wantSet = new Set(channels);
  const wantEnergy = wantSet.has(CH_IDX_ENERGY);
  const maxGapSec = Number.isFinite(o.energyMaxGapSec) && o.energyMaxGapSec > 0 ? o.energyMaxGapSec : ENERGY_MAX_GAP_S;

  if (count <= nBuckets * 1.5) {
    return direct(o, segs, ring, ringSlices, r0, r1, count, channels, nCh, vbusIdx, ibusIdx, wantEnergy, maxGapSec);
  }

  const bucketUs = Math.max(1, Math.floor((b - a) / nBuckets));
  const firstB = Math.floor((a - t0Us) / bucketUs);
  const lastB = Math.floor((b - t0Us) / bucketUs);
  const nOut = Math.max(1, lastB - firstB + 1);
  const xs = new Float64Array(nOut);
  for (let k = 0; k < nOut; k++) xs[k] = ((firstB + k) * bucketUs + bucketUs / 2) * 1e-6;

  const w = new Float64Array(nOut);
  const sumChs = [];
  for (const ch of wantSet) {
    if (ch !== CH_IDX_ENERGY) sumChs.push(ch);
  }
  const needPowerSum = wantEnergy && !wantSet.has(CH_IDX_POWER);
  if (needPowerSum) sumChs.push(CH_IDX_POWER);

  const sums = new Map();
  const mins = new Map();
  const maxs = new Map();
  for (const ch of sumChs) {
    sums.set(ch, new Float64Array(nOut));
    mins.set(ch, new Float64Array(nOut).fill(Infinity));
    maxs.set(ch, new Float64Array(nOut).fill(-Infinity));
  }

  const bucketOf = (t) => Math.floor((t - t0Us) / bucketUs) - firstB;
  const eSum = wantEnergy ? new Float64Array(nOut) : null;
  const eW = wantEnergy ? new Float64Array(nOut) : null;
  let hasRecEnergy = false;
  let maxRollupBucketUs = 0;

  const updateMinMax = (ch, k, loVal, hiVal) => {
    const mn = mins.get(ch);
    const mx = maxs.get(ch);
    if (loVal < mn[k]) mn[k] = loVal;
    if (hiVal > mx[k]) mx[k] = hiVal;
  };

  for (const { c, i0, i1 } of segs) {
    const agg = c.tier !== 'raw';
    const cols = agg ? c.mean : c.v;
    const minCols = agg ? c.min : null;
    const maxCols = agg ? c.max : null;
    const eCol = wantEnergy ? c.energy : null;
    const cBucket = agg ? (c.bucketUs || 0) : 0;
    if (cBucket > maxRollupBucketUs) maxRollupBucketUs = cBucket;

    for (let i = i0; i < i1; i++) {
      const ti = c.t[i];
      let k0;
      let k1;
      if (cBucket > bucketUs) {
        k0 = Math.max(0, bucketOf(ti));
        k1 = Math.min(nOut - 1, bucketOf(ti + cBucket - 1));
      } else {
        const k = bucketOf(ti + cBucket * 0.5);
        k0 = k;
        k1 = k;
      }
      if (k1 < 0 || k0 >= nOut || k1 < k0) continue;
      if (k0 < 0) k0 = 0;
      if (k1 >= nOut) k1 = nOut - 1;

      const spanCells = k1 - k0 + 1;
      const wt = (agg ? (c.count?.[i] || 1) : 1) / spanCells;
      for (let k = k0; k <= k1; k++) {
        w[k] += wt;
        for (let ci = 0; ci < sumChs.length; ci++) {
          const ch = sumChs[ci];
          const s = sums.get(ch);
          if (ch === CH_IDX_POWER) {
            if (cols?.[vbusIdx] && cols?.[ibusIdx]) {
              const mv = cols[vbusIdx][i];
              const mi = cols[ibusIdx][i];
              const mp = mv * mi;
              s[k] += mp * wt;
              if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
                const vLo = minCols[vbusIdx][i];
                const vHi = maxCols[vbusIdx][i];
                const iLo = minCols[ibusIdx][i];
                const iHi = maxCols[ibusIdx][i];
                const p1 = vLo * iLo;
                const p2 = vLo * iHi;
                const p3 = vHi * iLo;
                const p4 = vHi * iHi;
                updateMinMax(ch, k, Math.min(mp, p1, p2, p3, p4), Math.max(mp, p1, p2, p3, p4));
              } else {
                updateMinMax(ch, k, mp, mp);
              }
            }
          } else if (cols?.[ch]) {
            const mv = cols[ch][i];
            if (Number.isFinite(mv)) {
              s[k] += mv * wt;
              const loVal = minCols?.[ch] && Number.isFinite(minCols[ch][i]) ? minCols[ch][i] : mv;
              const hiVal = maxCols?.[ch] && Number.isFinite(maxCols[ch][i]) ? maxCols[ch][i] : mv;
              updateMinMax(ch, k, loVal, hiVal);
            }
          }
        }
        if (eCol) {
          const en = eCol[i];
          if (Number.isFinite(en) && en !== 0) {
            eSum[k] += en * wt;
            eW[k] += wt;
            hasRecEnergy = true;
          }
        }
      }
    }
  }

  if (ring) {
    for (const [s0, s1] of ringSlices) {
      for (let i = s0; i < s1; i++) {
        const p = ring.at(i);
        const k = bucketOf(ring.tUs[p]);
        if (k < 0 || k >= nOut) continue;
        w[k] += 1;
        for (let ci = 0; ci < sumChs.length; ci++) {
          const ch = sumChs[ci];
          const val = ring.valueAt(ch, p);
          if (Number.isFinite(val)) {
            sums.get(ch)[k] += val;
            updateMinMax(ch, k, val, val);
          }
        }
        if (wantEnergy) {
          const en = ring.energyNwh[p];
          if (Number.isFinite(en) && en !== 0) {
            eSum[k] += en;
            eW[k] += 1;
            hasRecEnergy = true;
          }
        }
      }
    }
  }

  const broken = new Uint8Array(nOut);
  for (const br of o.breaks || []) {
    if (br.kind === 'refining') continue;
    const k0 = Math.ceil((br.from - t0Us) / bucketUs) - firstB;
    const k1 = Math.floor((br.to - t0Us) / bucketUs) - firstB - 1;
    for (let k = Math.max(0, k0); k <= Math.min(nOut - 1, k1); k++) {
      w[k] = 0;
      broken[k] = 1;
    }
  }

  // Compact out empty buckets that are NOT inside an explicit break (e.g. a
  // lower-rate 2/10 SPS segment sharing a window with a 1000 SPS segment, or
  // transiently dropped samples). Leaving empty non-broken buckets as NaN
  // turns sparse segments into isolated NaN-separated points with no line!
  const keptIdx = [];
  const oldToNew = new Int32Array(nOut).fill(-1);
  let sawValid = false;
  let pendingBreakK = -1;
  for (let k = 0; k < nOut; k++) {
    if (w[k] > 0) {
      if (sawValid && pendingBreakK >= 0) {
        keptIdx.push(-1 - pendingBreakK); // single NaN break sentinel
        pendingBreakK = -1;
      }
      oldToNew[k] = keptIdx.length;
      keptIdx.push(k);
      sawValid = true;
    } else if (broken[k] && sawValid && pendingBreakK < 0) {
      pendingBreakK = k;
    }
  }
  const nComp = keptIdx.length;
  const xsOut = new Float64Array(nComp);
  for (let j = 0; j < nComp; j++) {
    const srcK = keptIdx[j] >= 0 ? keptIdx[j] : (-1 - keptIdx[j]);
    xsOut[j] = xs[srcK];
  }

  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = new Map();
  const yMinMap = new Map();
  const yMaxMap = new Map();
  const loMap = new Map();
  const hiMap = new Map();

  let powerMean = null;
  for (const ch of sumChs) {
    const s = sums.get(ch);
    const mn = mins.get(ch);
    const mx = maxs.get(ch);
    const y = new Float64Array(nComp);
    const yMin = new Float64Array(nComp);
    const yMax = new Float64Array(nComp);
    let clo = Infinity;
    let chi = -Infinity;
    for (let j = 0; j < nComp; j++) {
      const k = keptIdx[j];
      if (k >= 0 && w[k] > 0) {
        const val = s[k] / w[k];
        const loV = Number.isFinite(mn[k]) ? Math.min(val, mn[k]) : val;
        const hiV = Number.isFinite(mx[k]) ? Math.max(val, mx[k]) : val;
        y[j] = val;
        yMin[j] = loV;
        yMax[j] = hiV;
        if (loV < clo) clo = loV;
        if (hiV > chi) chi = hiV;
      } else {
        y[j] = NaN;
        yMin[j] = NaN;
        yMax[j] = NaN;
      }
    }
    if (ch === CH_IDX_POWER) powerMean = y;
    if (wantSet.has(ch)) {
      ysMap.set(ch, y);
      yMinMap.set(ch, yMin);
      yMaxMap.set(ch, yMax);
      loMap.set(ch, clo);
      hiMap.set(ch, chi);
      if (ch >= 0 && ch < nCh) {
        ys[ch] = y;
        lo[ch] = clo;
        hi[ch] = chi;
      }
    }
  }

  const bucketS = bucketUs * 1e-6;
  if (wantEnergy && powerMean) {
    const rollupS = maxRollupBucketUs * 1e-6;
    const recNwh = new Float64Array(nComp);
    for (let j = 0; j < nComp; j++) {
      const k = keptIdx[j];
      recNwh[j] = (k >= 0 && eW[k] > 0) ? (eSum[k] / eW[k]) : NaN;
    }
    const initialWh = (!hasRecEnergy && ring && r0 > 0 && !segs.length)
      ? integrateRingPrefixWh(ring, r0, maxGapSec)
      : 0;
    const ey = integrateEnergySegmented(xsOut, powerMean, recNwh, {
      maxGapSec: Math.max(maxGapSec, bucketS * 1.5, rollupS * 1.5),
      initialWh,
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let j = 0; j < nComp; j++) {
      const val = ey[j];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }

  return finalizeDeclarativeSeries(
    { xs: xsOut, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: true, points: count },
    o,
    maxRollupBucketUs,
    bucketS,
  );
}

function direct(o, segs, ring, ringSlices, r0, r1, count, channels, nCh, vbusIdx, ibusIdx, wantEnergy, maxGapSec) {
  const { t0Us } = o;
  const wantSet = new Set(channels);
  const directChs = [];
  for (const ch of wantSet) {
    if (ch !== CH_IDX_ENERGY) directChs.push(ch);
  }
  const breaks = (o.breaks || []).filter((br) => br.kind !== 'refining');
  const room = count + segs.length + ringSlices.length + 2 + breaks.length;
  const xs = new Float64Array(room);
  const outMap = new Map();
  const minOutMap = new Map();
  const maxOutMap = new Map();
  for (const ch of directChs) {
    outMap.set(ch, new Float64Array(room));
    minOutMap.set(ch, new Float64Array(room));
    maxOutMap.set(ch, new Float64Array(room));
  }
  const pArr = wantEnergy ? new Float64Array(room) : null;
  const recNwh = wantEnergy ? new Float64Array(room) : null;

  let n = 0;
  let prevT = -Infinity;
  let prevBucketUs = 0;
  let prevIsLive = false;
  let gapUs = Infinity;
  let liveCadenceUs = 0;
  let histCadenceUs = 0;
  let maxRollupBucketUs = 0;
  if (count > 1) {
    let firstT = Infinity;
    let lastT = -Infinity;
    let hCount = 0;
    let hFirst = Infinity;
    let hLast = -Infinity;
    for (const s of segs) {
      const bOff = s.c.tier !== 'raw' ? (s.c.bucketUs || 0) * 0.5 : 0;
      if (s.c.tier !== 'raw' && (s.c.bucketUs || 0) > maxRollupBucketUs) {
        maxRollupBucketUs = s.c.bucketUs || 0;
      }
      const s0T = s.c.t[s.i0] + bOff;
      const s1T = s.c.t[s.i1 - 1] + bOff;
      firstT = Math.min(firstT, s0T);
      lastT = Math.max(lastT, s1T);
      hFirst = Math.min(hFirst, s0T);
      hLast = Math.max(hLast, s1T);
      hCount += (s.i1 - s.i0);
    }
    if (hCount > 1 && hLast > hFirst) {
      histCadenceUs = ((hLast - hFirst) / (hCount - 1)) * 5;
    }
    let lCount = 0;
    let lFirst = Infinity;
    let lLast = -Infinity;
    for (const [s0, s1] of ringSlices) {
      const r0T = ring.timeAt(s0);
      const r1T = ring.timeAt(s1 - 1);
      firstT = Math.min(firstT, r0T);
      lastT = Math.max(lastT, r1T);
      lFirst = Math.min(lFirst, r0T);
      lLast = Math.max(lLast, r1T);
      lCount += (s1 - s0);
    }
    if (lCount > 1 && lLast > lFirst) {
      liveCadenceUs = ((lLast - lFirst) / (lCount - 1)) * 5;
    }
    gapUs = Math.max(1, ((lastT - firstT) / (count - 1)) * 5);
  } else {
    for (const s of segs) {
      if (s.c.tier !== 'raw' && (s.c.bucketUs || 0) > maxRollupBucketUs) {
        maxRollupBucketUs = s.c.bucketUs || 0;
      }
    }
  }

  const across = (p, q) => {
    for (const br of breaks) if (br.from < q && br.to > p) return true;
    return false;
  };

  let hasRecEnergy = false;

  let prevDt = 0;
  const put = (t, curBucketUs, get, getMin, getMax, getEnergy, isLive) => {
    const seamTol = (!prevIsLive && isLive) ? Math.max(histCadenceUs, liveCadenceUs) : 0;
    // Floor at 2s (and 6x local step) so mixed-rate transitions (e.g. 50/1000 SPS -> 2 SPS)
    // or a handful of dropped samples never inject spurious NaN breaks that erase the line.
    const effGapUs = Math.max(2_000_000, gapUs, prevDt * 6, prevBucketUs * 2.5, curBucketUs * 2.5, seamTol);
    const dt = prevT > -Infinity ? (t - prevT) : 0;
    if (n > 0 && (dt > effGapUs || across(prevT, t))) {
      xs[n] = ((prevT + t) / 2 - t0Us) * 1e-6;
      for (let ci = 0; ci < directChs.length; ci++) {
        const ch = directChs[ci];
        outMap.get(ch)[n] = NaN;
        minOutMap.get(ch)[n] = NaN;
        maxOutMap.get(ch)[n] = NaN;
      }
      if (pArr) pArr[n] = NaN;
      if (recNwh) recNwh[n] = NaN;
      n++;
    }
    if (dt > 0 && dt <= effGapUs) prevDt = dt;
    xs[n] = (t - t0Us) * 1e-6;
    for (let ci = 0; ci < directChs.length; ci++) {
      const ch = directChs[ci];
      const val = get(ch);
      outMap.get(ch)[n] = val;
      minOutMap.get(ch)[n] = getMin ? getMin(ch, val) : val;
      maxOutMap.get(ch)[n] = getMax ? getMax(ch, val) : val;
    }
    if (pArr) {
      pArr[n] = get(CH_IDX_POWER);
      const en = getEnergy ? getEnergy() : 0;
      if (Number.isFinite(en) && en !== 0) {
        recNwh[n] = en;
        hasRecEnergy = true;
      } else {
        recNwh[n] = NaN;
      }
    }
    n++;
    prevT = t;
    prevBucketUs = curBucketUs;
    prevIsLive = !!isLive;
  };

  const pieces = segs.map(({ c, i0, i1 }) => {
    const agg = c.tier !== 'raw';
    const cols = agg ? c.mean : c.v;
    const minCols = agg ? c.min : null;
    const maxCols = agg ? c.max : null;
    const cBucket = agg ? (c.bucketUs || 0) : 0;
    const tOff = cBucket * 0.5;
    return {
      t: (i) => c.t[i] + tOff,
      bucketUs: cBucket,
      i: i0,
      end: i1,
      isLive: false,
      get: (i, ch) => {
        if (ch === CH_IDX_POWER) return (cols?.[vbusIdx] && cols?.[ibusIdx]) ? cols[vbusIdx][i] * cols[ibusIdx][i] : NaN;
        return cols?.[ch] ? cols[ch][i] : NaN;
      },
      getMin: (i, ch, fallbackVal) => {
        if (ch === CH_IDX_POWER) {
          if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
            const vLo = minCols[vbusIdx][i];
            const vHi = maxCols[vbusIdx][i];
            const iLo = minCols[ibusIdx][i];
            const iHi = maxCols[ibusIdx][i];
            return Math.min(fallbackVal, vLo * iLo, vLo * iHi, vHi * iLo, vHi * iHi);
          }
          return fallbackVal;
        }
        return minCols?.[ch] ? Math.min(fallbackVal, minCols[ch][i]) : fallbackVal;
      },
      getMax: (i, ch, fallbackVal) => {
        if (ch === CH_IDX_POWER) {
          if (minCols?.[vbusIdx] && maxCols?.[vbusIdx] && minCols?.[ibusIdx] && maxCols?.[ibusIdx]) {
            const vLo = minCols[vbusIdx][i];
            const vHi = maxCols[vbusIdx][i];
            const iLo = minCols[ibusIdx][i];
            const iHi = maxCols[ibusIdx][i];
            return Math.max(fallbackVal, vLo * iLo, vLo * iHi, vHi * iLo, vHi * iHi);
          }
          return fallbackVal;
        }
        return maxCols?.[ch] ? Math.max(fallbackVal, maxCols[ch][i]) : fallbackVal;
      },
      getEnergy: (i) => (c.energy ? c.energy[i] : 0),
    };
  });
  for (const [s0, s1] of ringSlices) {
    pieces.push({
      t: (i) => ring.timeAt(i),
      bucketUs: 0,
      i: s0,
      end: s1,
      isLive: true,
      get: (i, ch) => ring.valueAt(ch, ring.at(i)),
      getMin: null,
      getMax: null,
      getEnergy: (i) => ring.energyNwh[ring.at(i)],
    });
  }

  for (;;) {
    let best = null;
    for (const pc of pieces) {
      if (pc.i < pc.end && (!best || pc.t(pc.i) < best.t(best.i))) best = pc;
    }
    if (!best) break;
    const i = best.i++;
    put(
      best.t(i),
      best.bucketUs,
      (ch) => best.get(i, ch),
      best.getMin ? (ch, v) => best.getMin(i, ch, v) : null,
      best.getMax ? (ch, v) => best.getMax(i, ch, v) : null,
      () => best.getEnergy(i),
      best.isLive,
    );
  }

  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = new Map();
  const yMinMap = new Map();
  const yMaxMap = new Map();
  const loMap = new Map();
  const hiMap = new Map();

  for (const ch of directChs) {
    const y = outMap.get(ch).subarray(0, n);
    const yMin = minOutMap.get(ch).subarray(0, n);
    const yMax = maxOutMap.get(ch).subarray(0, n);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < n; k++) {
      const val = y[k];
      const loV = yMin[k];
      const hiV = yMax[k];
      if (val < clo) clo = val;
      if (loV < clo) clo = loV;
      if (val > chi) chi = val;
      if (hiV > chi) chi = hiV;
    }
    ysMap.set(ch, y);
    yMinMap.set(ch, yMin);
    yMaxMap.set(ch, yMax);
    loMap.set(ch, clo);
    hiMap.set(ch, chi);
    if (ch >= 0 && ch < nCh) {
      ys[ch] = y;
      lo[ch] = clo;
      hi[ch] = chi;
    }
  }

  const xsSub = xs.subarray(0, n);
  if (wantEnergy && pArr) {
    const initialWh = (!hasRecEnergy && ring && r0 > 0 && !segs.length)
      ? integrateRingPrefixWh(ring, r0, maxGapSec)
      : 0;
    const rollupS = maxRollupBucketUs * 1e-6;
    const ey = integrateEnergySegmented(xsSub, pArr.subarray(0, n), recNwh.subarray(0, n), {
      maxGapSec: Math.max(maxGapSec, rollupS * 1.5),
      initialWh,
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < n; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }

  return finalizeDeclarativeSeries(
    { xs: xsSub, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: false, points: count },
    o,
    maxRollupBucketUs,
    0,
  );
}

export function energyAt(t, ring, chunks) {
  let bestDist = Infinity;
  let bestVal = NaN;
  if (ring && ring.n && t >= ring.timeAt(0) && t <= ring.timeAt(ring.n - 1) + 2_000_000) {
    let i = ring.lowerBound(t);
    if (i >= ring.n) i = ring.n - 1;
    else if (i > 0 && Math.abs(ring.timeAt(i - 1) - t) <= Math.abs(ring.timeAt(i) - t)) i -= 1;
    const d = Math.abs(ring.timeAt(i) - t);
    if (d <= 2_000_000) {
      bestDist = d;
      bestVal = ring.energyNwh[ring.at(i)];
    }
  }
  for (const c of chunks || []) {
    if (!c.energy || !c.n || t < c.t[0] || t > c.t[c.n - 1] + (c.bucketUs || 0)) continue;
    let i = lowerBound(c.t, c.n, t);
    if (i >= c.n) i = c.n - 1;
    else if (i > 0 && Math.abs(c.t[i - 1] - t) <= Math.abs(c.t[i] - t)) i -= 1;
    const d = Math.abs(c.t[i] - t);
    if (d < bestDist && Number.isFinite(c.energy[i]) && c.energy[i] !== 0) {
      bestDist = d;
      bestVal = c.energy[i];
    }
  }
  return bestVal;
}
