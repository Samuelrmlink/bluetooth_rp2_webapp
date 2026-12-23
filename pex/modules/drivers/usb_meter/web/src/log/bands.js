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
  const absent = mergeIntervals(o.absent || []);
  const knownTarget = mergeIntervals([...heldTarget, ...absent]);
  const gapUs = o.gapUs || 2e6;

  const fallbackHasVisibleSample = (fc, cf, ct, isWholeViewport) => {
    if (!fc || !fc.n || ct <= cf) return false;
    if (isWholeViewport) return true;
    const halfB = (fc.bucketUs || 0) * 0.5;
    for (let i = 0; i < fc.n; i++) {
      const mid = fc.t[i] + halfB;
      if (mid >= cf && mid <= ct) return true;
      if (mid > ct) break;
    }
    return false;
  };

  for (const [hs, he] of spans) {
    if (he <= hs) continue;
    if (!o.logged) {
      add(hs, he, NODATA);
      continue;
    }
    for (const iv of absent) add(Math.max(iv[0], hs), Math.min(iv[1], he), NODATA);
    // Only suppress 'loading' where either target tier OR a fallback chunk that actually
    // renders points inside the uncovered gap covers the span (prevents coarse t10s/t1m
    // chunks with 0 midpoints in a narrow gap from hiding 'loading…' and leaving a blank hole).
    const effFbAll = [];
    for (const [u0, u1] of subtractIntervals(hs, he, knownTarget)) {
      const isWholeViewport = u0 <= a && u1 >= b;
      const effFb = [];
      for (const fc of fallbackChunks) {
        if (!fc || !fc.n) continue;
        const cf = Math.max(u0, fc.from);
        const ct = Math.min(u1, fc.to);
        if (ct > cf && fallbackHasVisibleSample(fc, cf, ct, isWholeViewport)) {
          effFb.push([cf, ct]);
          effFbAll.push([cf, ct]);
        }
      }
      for (const iv of subtractIntervals(u0, u1, mergeIntervals(effFb))) {
        add(iv[0], iv[1], LOADING);
      }
    }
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
    // Check internal gaps in fallback chunks only where fallback actually claimed coverage
    if (effFbAll.length) {
      const fbGapUs = Math.max(
        gapUs,
        ...fallbackChunks.map((c) => (c?.bucketUs ? Math.max(2e6, 3 * c.bucketUs) : 0)),
      );
      for (const sub of mergeIntervals(effFbAll)) {
        recordGaps(fallbackChunks, sub[0], sub[1], fbGapUs, (x, y) => add(x, y, NODATA));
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
