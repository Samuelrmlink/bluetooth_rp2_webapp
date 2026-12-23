// Coverage bands for graph rendering: marks spans that are not real data
// instead of drawing a straight line across them:
//   'loading'  — backend SD log may have this span, NO data (not even coarse) loaded yet
//   'refining' — coarse/throttled data is already visible, higher-res data is available,
//                enabled, and currently being fetched for this span
//   'nodata'   — nothing exists there (before session start, after session end, holes in log,
//                unlogged spans, or older than ring when unlogged)
// Pure and DOM-free; chart.js paints the diagonal canvas patterns.

import { mergeIntervals, subtractIntervals } from './intervals.js';

export const LOADING = 'loading';
export const REFINING = 'refining';
export const NODATA = 'nodata';

export function coverageBands(o) {
  const { a, b } = o;
  const out = [];
  const minUs = o.minUs || 0;
  const add = (from, to, kind) => {
    const f = Math.max(from, a);
    const t = Math.min(to, b);
    if (t - f > minUs) out.push({ from: f, to: t, kind });
  };

  const ringStart = o.ringStart === undefined ? Infinity : o.ringStart;
  const t0 = o.t0Us || 0;
  const tEnd = (o.tEndUs && o.tEndUs > t0) ? o.tEndUs : Infinity;

  if (t0 > a) add(a, Math.min(t0, ringStart), NODATA);
  if (Number.isFinite(tEnd) && tEnd < b) add(Math.max(a, tEnd), b, NODATA);

  const hiBound = Math.min(b, tEnd);
  const spans = [[Math.max(a, t0), Math.min(hiBound, ringStart)]];
  for (const h of o.ringHoles || []) {
    spans.push([Math.max(a, t0, h[0]), Math.min(hiBound, h[1])]);
  }

  const chunks = o.chunks || [];
  const fallbackChunks = o.fallbackChunks || [];
  const heldTarget = mergeIntervals(chunks.map((c) => [c.from, c.to]));
  const heldFallback = mergeIntervals(fallbackChunks.map((c) => [c.from, c.to]));
  const heldAny = mergeIntervals([...heldTarget, ...heldFallback]);
  const absent = mergeIntervals(o.absent || []);
  const knownAny = mergeIntervals([...heldAny, ...absent]);
  const gapUs = o.gapUs || 2e6;

  for (const [hs, he] of spans) {
    if (he <= hs) continue;
    if (!o.logged) {
      add(hs, he, NODATA);
      continue;
    }
    for (const iv of absent) add(Math.max(iv[0], hs), Math.min(iv[1], he), NODATA);
    // Only mark 'loading' where NO cached tier (neither target nor coarse fallback) covers the span!
    for (const iv of subtractIntervals(hs, he, knownAny)) add(iv[0], iv[1], LOADING);
    for (const iv of heldTarget) {
      const f = Math.max(iv[0], hs);
      const t = Math.min(iv[1], he);
      if (t > f) {
        const effTargetGap = Math.max(
          gapUs,
          ...chunks.map((c) => (c?.bucketUs ? Math.max(2e6, 3 * c.bucketUs) : 0)),
        );
        recordGaps(chunks, f, t, effTargetGap, (x, y) => add(x, y, NODATA));
      }
    }
    // Check internal gaps in fallback chunks only where target tier isn't already covering
    if (fallbackChunks.length) {
      const fbGapUs = Math.max(
        gapUs,
        ...fallbackChunks.map((c) => (c?.bucketUs ? Math.max(2e6, 3 * c.bucketUs) : 0)),
      );
      for (const iv of heldFallback) {
        const f = Math.max(iv[0], hs);
        const t = Math.min(iv[1], he);
        if (t <= f) continue;
        for (const sub of subtractIntervals(f, t, heldTarget)) {
          recordGaps(fallbackChunks, sub[0], sub[1], fbGapUs, (x, y) => add(x, y, NODATA));
        }
      }
    }
  }

  // Two-tier refining overlay: only emitted over spans that are NOT already 'loading' or 'nodata'
  // (i.e. coarse fallback or throttled live data is visible underneath) while higher-res data
  // is actually available, enabled, and currently being fetched.
  if (o.logged && Array.isArray(o.refiningSpans) && o.refiningSpans.length) {
    const blocked = mergeIntervals(out.map((band) => [band.from, band.to]));
    const targetDone = mergeIntervals(heldTarget);
    const exclude = mergeIntervals([...blocked, ...targetDone]);
    for (const [rf, rt] of mergeIntervals(o.refiningSpans)) {
      const f = Math.max(a, t0, rf);
      const t = Math.min(hiBound, rt);
      if (t <= f) continue;
      for (const iv of subtractIntervals(f, t, exclude)) {
        add(iv[0], iv[1], REFINING);
      }
    }
  }

  out.sort((p, q) => p.from - q.from);
  const joined = [];
  for (const band of out) {
    const last = joined[joined.length - 1];
    if (last && last.kind === band.kind && band.from <= last.to) {
      if (band.to > last.to) last.to = band.to;
    } else {
      joined.push({ ...band });
    }
  }
  return joined;
}

function recordGaps(chunks, f, t, gapUs, emit) {
  let prev = f;
  for (const c of chunks) {
    if (c.to <= f || c.from >= t || !c.n) continue;
    const bucket = c.bucketUs || 0;
    for (let i = 0; i < c.n; i++) {
      const x = c.t[i];
      if (x < f) continue;
      if (x >= t) break;
      if (x - prev > gapUs) emit(prev, x);
      const end = x + bucket;
      if (end > prev) prev = end;
    }
  }
  if (t - prev > gapUs) emit(prev, t);
}

export function holeUs(tier, bucketUs, rateSps) {
  if (tier === 'raw' || !bucketUs) {
    return Math.max(2e6, 20 * (1e6 / (rateSps > 0 ? rateSps : 50)));
  }
  return Math.max(2e6, 3 * bucketUs);
}
