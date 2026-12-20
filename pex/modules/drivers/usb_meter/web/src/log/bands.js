// Coverage bands for graph rendering: marks spans that are not real data
// instead of drawing a straight line across them:
//   'loading' — backend SD log may have this span, not fetched yet
//   'nodata'  — nothing exists there (before session start, holes in log,
//               unlogged spans, or older than ring when unlogged)
// Pure and DOM-free; chart.js paints the diagonal canvas patterns.

import { mergeIntervals, subtractIntervals } from './intervals.js';

export const LOADING = 'loading';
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

  if (t0 > a) add(a, Math.min(t0, ringStart), NODATA);

  const spans = [[Math.max(a, t0), Math.min(b, ringStart)]];
  for (const h of o.ringHoles || []) {
    spans.push([Math.max(a, t0, h[0]), Math.min(b, h[1])]);
  }

  const chunks = o.chunks || [];
  const held = mergeIntervals(chunks.map((c) => [c.from, c.to]));
  const absent = mergeIntervals(o.absent || []);
  const known = mergeIntervals([...held, ...absent]);
  const gapUs = o.gapUs || 2e6;

  for (const [hs, he] of spans) {
    if (he <= hs) continue;
    if (!o.logged) {
      add(hs, he, NODATA);
      continue;
    }
    for (const iv of absent) add(Math.max(iv[0], hs), Math.min(iv[1], he), NODATA);
    for (const iv of subtractIntervals(hs, he, known)) add(iv[0], iv[1], LOADING);
    for (const iv of held) {
      const f = Math.max(iv[0], hs);
      const t = Math.min(iv[1], he);
      if (t > f) recordGaps(chunks, f, t, gapUs, (x, y) => add(x, y, NODATA));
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
