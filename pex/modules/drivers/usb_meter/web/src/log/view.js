// Graph series builder: merges live SampleRing with historical chunks in one
// pass using t0-anchored fixed-grid weighted boxcar decimation (live ring
// always wins over historical cache). Pure and DOM-free.

import { lowerBound } from './planner.js';
import { mergeIntervals, subtractIntervals } from './intervals.js';

export const CH_IDX_POWER = -1;
export const CH_IDX_ENERGY = -2;
export const ENERGY_MAX_GAP_S = 5.0;

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/**
 * Integrates instantaneous power samples (xs in seconds, ps in Watts) into
 * cumulative Energy (Wh) using the trapezoidal rule:
 *   dWh = 0.5 * (P_prev + P_cur) * dt_s / 3600
 *
 * Gap handling:
 * - Non-finite points (NaN / null gap markers) emit NaN and break integration.
 * - Intervals with dt_s <= 0 or dt_s > maxGapSec (default 5.0 s) are skipped
 *   so missing data / reconnect holes never invent fake energy jumps.
 *
 * Bidirectional current:
 * - Negative power (P < 0) integrates negatively so discharge reduces Wh.
 *
 * Anchoring:
 * - Starts at `initialWh` (default 0).
 * - When `anchorWh` is finite, shifts all finite points by a constant offset
 *   so `out[targetIdx] === anchorWh` (where `targetIdx` defaults to the last
 *   finite sample). For live meter sessions this aligns the smooth integrated
 *   curve with the Readout's cumulative Wh counter.
 */
export function integrateEnergyWh(xs, ps, {
  maxGapSec = ENERGY_MAX_GAP_S,
  initialWh = 0,
  anchorWh = null,
  anchorIdx = -1,
} = {}) {
  const n = Math.min(xs?.length || 0, ps?.length || 0);
  const out = new Float64Array(n);
  let acc = Number.isFinite(initialWh) ? initialWh : 0;
  let prevX = NaN;
  let prevP = NaN;
  let lastFinite = -1;

  for (let i = 0; i < n; i++) {
    const x = xs[i];
    const p = ps[i];
    if (x === null || x === undefined || p === null || p === undefined || !Number.isFinite(x) || !Number.isFinite(p)) {
      out[i] = NaN;
      prevX = NaN;
      prevP = NaN;
      continue;
    }
    if (Number.isFinite(prevX) && Number.isFinite(prevP)) {
      const dt = x - prevX;
      if (dt > 0 && dt <= maxGapSec) {
        acc += 0.5 * (prevP + p) * (dt / 3600);
      }
    }
    out[i] = acc;
    prevX = x;
    prevP = p;
    lastFinite = i;
  }

  const targetIdx = anchorIdx >= 0 && anchorIdx < n && Number.isFinite(out[anchorIdx])
    ? anchorIdx
    : lastFinite;
  if (anchorWh !== null && anchorWh !== undefined && Number.isFinite(anchorWh) && targetIdx >= 0) {
    const offset = anchorWh - out[targetIdx];
    if (offset !== 0) {
      for (let i = 0; i < n; i++) {
        if (Number.isFinite(out[i])) out[i] += offset;
      }
    }
  }
  return out;
}

// Integrates ring samples [0 .. endIdx] (inclusive of endIdx when in bounds)
// to provide a continuous session-start baseline when zoomed past ring[0] on
// sessions that do not carry per-sample energy_nwh metadata (e.g. SD logs).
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

/* o: {
     a, b             view range in absolute microseconds
     t0Us             session t0 anchor in microseconds
     plotPx           plot width in CSS pixels
     channels         array of channel indices to build (-1 = Power W, -2 = Energy Wh)
     nCh              total number of physical channels (defaults to ring.nCh or 6)
     vbusIdx          index of VBUS channel for computed Power/Energy (defaults to ring.vbusIdx ?? 0)
     ibusIdx          index of IBUS channel for computed Power/Energy (defaults to ring.ibusIdx ?? 1)
     chunks           primary history chunks in time order (target tier)
     fallbackChunks   optional coarser cached chunks rendered immediately in uncovered spans
     liveIsThrottled  when true and primary chunks contain raw data, raw HistStore beats throttled ring
     ring             SampleRing or AdcRing (or null)
     breaks           [{ from, to }] optional no-data / loading bands -> NaN gaps
     holes            [[from, to]] optional spans inside ring where history fills in
     anchorEnergyNwh  optional live meter cumulative energy_nwh for tail alignment
     energyMaxGapSec  optional max integration gap in seconds (default 5.0)
   }
   -> { xs, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed, points } */
export function buildSeries(o) {
  const { a, b, t0Us } = o;
  const channels = Array.isArray(o.channels) ? o.channels : [0, 1];
  const chunks = o.chunks || [];
  const fallbackChunks = o.fallbackChunks || [];
  const ring = o.ring && o.ring.n ? o.ring : null;
  const nCh = o.nCh ?? ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || 6);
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

  // Ring windows: normally entire [a, b+1], or minus rawCovered when cached raw beats throttled live ring.
  const ringSlices = [];
  let count = 0;
  if (ring) {
    const rWindows = rawBeatsRing ? subtractIntervals(a, b + 1, rawCovered) : [[a, b + 1]];
    for (const [rw0, rw1] of rWindows) {
      const s0 = ring.lowerBound(rw0);
      const s1 = ring.lowerBound(rw1);
      if (s1 > s0) {
        ringSlices.push([s0, s1]);
        count += s1 - s0;
      }
    }
  }
  const r0 = ringSlices.length ? ringSlices[0][0] : (ring ? ring.lowerBound(a) : 0);
  const r1 = ringSlices.length ? ringSlices[ringSlices.length - 1][1] : r0;

  // Primary chunk windows:
  // - Normally clipped to before ringStart and inside ringHoles (live ring wins).
  // - When rawBeatsRing, primary chunks cover all of [a, b+1].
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
        // Interior gap between higher-resolution segments: only include fallback
        // buckets whose plotted midpoint (t + bucket/2) actually lies inside [w0, w1]
        // so coarse points never leak into already-covered raw/ring regions.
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
      // Include 1 right-edge neighbor at the viewport boundary so coarse tiers
      // still draw a continuous line segment when zoomed between two buckets.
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

  // Fallback chunks (coarser cached tiers) fill ONLY spans uncovered by ring + primary chunks.
  // Ordered from closest-to-target to coarsest so better cached tiers win per sub-span.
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

  // Only emit direct points when count fits on screen cleanly (works for both raw AND rollup chunks,
  // avoiding artificial empty-grid NaN holes when rollup buckets are wider than 1 pixel).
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
  let lastNonZeroEnergyK = -1;
  let lastNonZeroEnergyNwh = 0;
  let tailLiveEnergyK = -1;
  let tailLiveEnergyNwh = 0;
  let hasAnyEnergy = Number.isFinite(o.anchorEnergyNwh) && o.anchorEnergyNwh !== 0;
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
            s[k] += mv * wt;
            const loVal = minCols?.[ch] ? minCols[ch][i] : mv;
            const hiVal = maxCols?.[ch] ? maxCols[ch][i] : mv;
            updateMinMax(ch, k, loVal, hiVal);
          }
        }
        if (eCol) {
          const en = eCol[i];
          if (Number.isFinite(en) && en !== 0) {
            hasAnyEnergy = true;
            if (k >= lastNonZeroEnergyK) {
              lastNonZeroEnergyK = k;
              lastNonZeroEnergyNwh = en;
            }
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
          sums.get(ch)[k] += val;
          updateMinMax(ch, k, val, val);
        }
        if (wantEnergy) {
          const en = ring.energyNwh[p];
          if (k >= tailLiveEnergyK) {
            tailLiveEnergyK = k;
            tailLiveEnergyNwh = Number.isFinite(en) ? en : 0;
          }
          if (Number.isFinite(en) && en !== 0) {
            hasAnyEnergy = true;
            if (k >= lastNonZeroEnergyK) {
              lastNonZeroEnergyK = k;
              lastNonZeroEnergyNwh = en;
            }
          }
        }
      }
    }
  }

  // Buckets wholly inside a no-data / loading band become gaps (skip 'refining' bands!).
  for (const br of o.breaks || []) {
    if (br.kind === 'refining') continue;
    const k0 = Math.ceil((br.from - t0Us) / bucketUs) - firstB;
    const k1 = Math.floor((br.to - t0Us) / bucketUs) - firstB - 1;
    for (let k = Math.max(0, k0); k <= Math.min(nOut - 1, k1); k++) w[k] = 0;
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
    const y = new Float64Array(nOut);
    const yMin = new Float64Array(nOut);
    const yMax = new Float64Array(nOut);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < nOut; k++) {
      if (w[k] > 0) {
        const val = s[k] / w[k];
        const loV = Number.isFinite(mn[k]) ? Math.min(val, mn[k]) : val;
        const hiV = Number.isFinite(mx[k]) ? Math.max(val, mx[k]) : val;
        y[k] = val;
        yMin[k] = loV;
        yMax[k] = hiV;
        if (loV < clo) clo = loV;
        if (hiV > chi) chi = hiV;
      } else {
        y[k] = NaN;
        yMin[k] = NaN;
        yMax[k] = NaN;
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

  if (wantEnergy && powerMean) {
    const bucketS = bucketUs * 1e-6;
    const rollupS = maxRollupBucketUs * 1e-6;
    const liveTailInView = !!(ring && r1 === ring.n && ring.n > 0);
    let anchorWh = null;
    let anchorIdx = -1;
    if (tailLiveEnergyK >= 0 && tailLiveEnergyNwh !== 0 && w[tailLiveEnergyK] > 0) {
      anchorWh = tailLiveEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyK;
    } else if (hasAnyEnergy && liveTailInView && Number.isFinite(o.anchorEnergyNwh)) {
      anchorWh = o.anchorEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyK >= 0 && w[tailLiveEnergyK] > 0 ? tailLiveEnergyK : -1;
    } else if (lastNonZeroEnergyK >= 0 && w[lastNonZeroEnergyK] > 0) {
      anchorWh = lastNonZeroEnergyNwh * 1e-9;
      anchorIdx = lastNonZeroEnergyK;
    }
    const initialWh = (anchorWh === null && ring && r0 > 0 && !segs.length)
      ? integrateRingPrefixWh(ring, r0, maxGapSec)
      : 0;
    const ey = integrateEnergyWh(xs, powerMean, {
      maxGapSec: Math.max(maxGapSec, bucketS * 1.5, rollupS * 1.5),
      initialWh,
      anchorWh,
      anchorIdx,
    });
    let elo = Infinity;
    let ehi = -Infinity;
    for (let k = 0; k < nOut; k++) {
      const val = ey[k];
      if (val < elo) elo = val;
      if (val > ehi) ehi = val;
    }
    ysMap.set(CH_IDX_ENERGY, ey);
    loMap.set(CH_IDX_ENERGY, elo);
    hiMap.set(CH_IDX_ENERGY, ehi);
  }

  return { xs, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: true, points: count };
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

  let lastNonZeroEnergyIdx = -1;
  let lastNonZeroEnergyNwh = 0;
  let tailLiveEnergyIdx = -1;
  let tailLiveEnergyNwh = 0;
  let hasAnyEnergy = Number.isFinite(o.anchorEnergyNwh) && o.anchorEnergyNwh !== 0;

  const put = (t, curBucketUs, get, getMin, getMax, getEnergy, isLive) => {
    const seamTol = (!prevIsLive && isLive) ? Math.max(histCadenceUs, liveCadenceUs) : 0;
    const effGapUs = Math.max(gapUs, prevBucketUs * 2.5, curBucketUs * 2.5, seamTol);
    if (n > 0 && (t - prevT > effGapUs || across(prevT, t))) {
      xs[n] = ((prevT + t) / 2 - t0Us) * 1e-6;
      for (let ci = 0; ci < directChs.length; ci++) {
        const ch = directChs[ci];
        outMap.get(ch)[n] = NaN;
        minOutMap.get(ch)[n] = NaN;
        maxOutMap.get(ch)[n] = NaN;
      }
      if (pArr) pArr[n] = NaN;
      n++;
    }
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
      if (isLive) {
        tailLiveEnergyIdx = n;
        tailLiveEnergyNwh = Number.isFinite(en) ? en : 0;
      }
      if (Number.isFinite(en) && en !== 0) {
        hasAnyEnergy = true;
        lastNonZeroEnergyIdx = n;
        lastNonZeroEnergyNwh = en;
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
    const liveTailInView = !!(ring && r1 === ring.n && ring.n > 0);
    let anchorWh = null;
    let anchorIdx = -1;
    if (tailLiveEnergyIdx >= 0 && tailLiveEnergyNwh !== 0) {
      anchorWh = tailLiveEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyIdx;
    } else if (hasAnyEnergy && liveTailInView && Number.isFinite(o.anchorEnergyNwh)) {
      anchorWh = o.anchorEnergyNwh * 1e-9;
      anchorIdx = tailLiveEnergyIdx;
    } else if (lastNonZeroEnergyIdx >= 0) {
      anchorWh = lastNonZeroEnergyNwh * 1e-9;
      anchorIdx = lastNonZeroEnergyIdx;
    }
    const initialWh = (anchorWh === null && ring && r0 > 0 && !segs.length)
      ? integrateRingPrefixWh(ring, r0, maxGapSec)
      : 0;
    const rollupS = maxRollupBucketUs * 1e-6;
    const ey = integrateEnergyWh(xsSub, pArr.subarray(0, n), {
      maxGapSec: Math.max(maxGapSec, rollupS * 1.5),
      initialWh,
      anchorWh,
      anchorIdx,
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

  return { xs: xsSub, ys, lo, hi, ysMap, yMinMap, yMaxMap, loMap, hiMap, bucketed: false, points: count };
}

// Nearest raw sample energy (nWh): checks live ring first, else history chunks.
export function energyAt(t, ring, chunks) {
  if (ring && ring.n && t >= ring.timeAt(0)) {
    let i = ring.lowerBound(t);
    if (i >= ring.n) i = ring.n - 1;
    else if (i > 0 && Math.abs(ring.timeAt(i - 1) - t) <= Math.abs(ring.timeAt(i) - t)) i -= 1;
    return ring.energyNwh[ring.at(i)];
  }
  for (const c of chunks || []) {
    if (!c.energy || !c.n || t < c.t[0] || t > c.t[c.n - 1] + (c.bucketUs || 0)) continue;
    let i = lowerBound(c.t, c.n, t);
    if (i >= c.n) i = c.n - 1;
    return c.energy[i];
  }
  return NaN;
}
