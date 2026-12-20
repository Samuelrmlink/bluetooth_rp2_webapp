// Bucket-averaged / strided decimation for schema-driven SampleRing & AdcRing.
// Ported from km003c_rp2_webapp/web/js/decimate.js and generalized to arbitrary
// meter channel schemas (including virtual computed Power when ch === -1).

export function channelValue(ring, physIdx, ch) {
  if (typeof ring.valueAt === 'function') {
    return ring.valueAt(ch, physIdx);
  }
  switch (ch) {
    case 0: return ring.vbusUv[physIdx] * 1e-6;
    case 1: return ring.iUa[physIdx] * 1e-6;
    case 2: return ring.dpUv[physIdx] * 1e-6;
    case 3: return ring.dmUv[physIdx] * 1e-6;
    case 4: return ring.cc1Uv[physIdx] * 1e-6;
    case 5: return ring.cc2Uv[physIdx] * 1e-6;
    default: return 0;
  }
}

// Computes the x-axis (seconds since captureT0Us) decimation plan for the
// visible sample range [first, lastExcl).
// `live` selects bucketed averaging anchored to captureT0Us (zero frame-to-frame
// jitter); paused/panned/zoomed uses strided sampling so individual points
// remain crisp when zooming into narrow history slices.
export function computeXs(ring, first, live, windowSeconds, captureT0Us, tNow, plotWidthPx, lastExcl = ring.n) {
  const end = Math.max(first, Math.min(ring.n, lastExcl));
  if (ring.n === 0 || end <= first) {
    return {
      xs: new Float64Array(0),
      bucketed: false,
      stride: 1,
      nOut: 0,
      bucketUs: 0,
      firstBucketIdx: 0,
      captureT0Us,
      lastExcl: end,
    };
  }
  const nVis = end - first;
  let nBuckets = Math.floor(plotWidthPx);
  if (nBuckets < 64) nBuckets = 64;
  if (nBuckets > 4000) nBuckets = 4000;

  if (live && nVis > nBuckets) {
    const winUs = windowSeconds * 1e6;
    let bucketUs = Math.floor(winUs / nBuckets);
    if (bucketUs < 1) bucketUs = 1;
    const tMin = tNow - winUs;
    const firstBucketIdx = tMin > captureT0Us ? Math.floor((tMin - captureT0Us) / bucketUs) : 0;
    const lastBucketIdx = tNow > captureT0Us ? Math.floor((tNow - captureT0Us) / bucketUs) : 0;
    const nOut = Math.max(1, lastBucketIdx - firstBucketIdx + 1);
    const xs = new Float64Array(nOut);
    for (let b = 0; b < nOut; b++) {
      const centerUs = (firstBucketIdx + b) * bucketUs + bucketUs / 2;
      xs[b] = centerUs * 1e-6;
    }
    return { xs, bucketed: true, stride: 1, nOut, bucketUs, firstBucketIdx, captureT0Us, lastExcl: end };
  }

  let maxPts = Math.floor(plotWidthPx) * 3;
  if (maxPts < 256) maxPts = 256;
  let stride = 1;
  if (nVis > maxPts) {
    stride = Math.floor(nVis / maxPts);
    if (stride < 1) stride = 1;
  }
  const nOut = Math.floor((nVis + stride - 1) / stride);
  const xs = new Float64Array(nOut);
  let o = 0;
  for (let i = first; i < end && o < nOut; i += stride, o++) {
    const s = ring.tUs[ring.at(i)];
    xs[o] = (s - captureT0Us) * 1e-6;
  }
  return { xs, bucketed: false, stride, nOut: o, bucketUs: 0, firstBucketIdx: 0, captureT0Us, lastExcl: end };
}

// Fills one channel's decimated y-series per the plan from computeXs().
// Returns { ys, lo, hi }.
export function fillChannel(ring, first, ch, plan) {
  const { nOut, bucketed, bucketUs, firstBucketIdx, stride } = plan;
  const end = plan.lastExcl ?? ring.n;
  let lo = Infinity;
  let hi = -Infinity;
  if (nOut === 0) {
    return { ys: new Float64Array(0), lo, hi };
  }
  if (bucketed) {
    const ys = new Float64Array(nOut).fill(NaN);
    const counts = new Int32Array(nOut);
    for (let i = first; i < end; i++) {
      const p = ring.at(i);
      const tUs = ring.tUs[p];
      const bidx = tUs > plan.captureT0Us ? Math.floor((tUs - plan.captureT0Us) / bucketUs) : 0;
      if (bidx < firstBucketIdx) continue;
      const b = bidx - firstBucketIdx;
      if (b >= nOut) break;
      const y = channelValue(ring, p, ch);
      if (!Number.isFinite(y)) continue;
      if (counts[b] === 0) ys[b] = y;
      else ys[b] += y;
      counts[b]++;
    }
    for (let b = 0; b < nOut; b++) {
      if (counts[b] > 0) {
        ys[b] /= counts[b];
        if (ys[b] < lo) lo = ys[b];
        if (ys[b] > hi) hi = ys[b];
      }
    }
    return { ys, lo, hi };
  }
  const ys = new Float64Array(nOut);
  let o = 0;
  for (let i = first; i < end && o < nOut; i += stride, o++) {
    const y = channelValue(ring, ring.at(i), ch);
    ys[o] = y;
    if (Number.isFinite(y)) {
      if (y < lo) lo = y;
      if (y > hi) hi = y;
    }
  }
  return { ys, lo, hi };
}
