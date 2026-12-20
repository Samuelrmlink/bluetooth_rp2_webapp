// Graph series builder: merges live SampleRing with historical chunks in one
// pass using t0-anchored fixed-grid weighted boxcar decimation (live ring
// always wins over historical cache). Pure and DOM-free.

import { lowerBound } from './planner.js';

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/* o: {
     a, b        view range in absolute microseconds
     t0Us        session t0 anchor in microseconds
     plotPx      plot width in CSS pixels
     channels    array of channel indices to build (supports -1 for computed Power!)
     nCh         total number of physical channels (defaults to ring.nCh or 6)
     vbusIdx     index of VBUS channel for computed Power (defaults to ring.vbusIdx ?? 0)
     ibusIdx     index of IBUS channel for computed Power (defaults to ring.ibusIdx ?? 1)
     chunks      history chunks in time order (one tier)
     ring        SampleRing or AdcRing (or null)
     breaks      [{ from, to }] optional no-data / loading bands -> NaN gaps
     holes       [[from, to]] optional spans inside ring where history fills in
   }
   -> { xs, ys (Map<chIdx, Float64Array> & array indices for 0..nCh-1), lo, hi, bucketed, points } */
export function buildSeries(o) {
  const { a, b, t0Us } = o;
  const channels = Array.isArray(o.channels) ? o.channels : [0, 1];
  const chunks = o.chunks || [];
  const ring = o.ring && o.ring.n ? o.ring : null;
  const nCh = o.nCh ?? ring?.nCh ?? (chunks[0]?.nCh || 6);
  const vbusIdx = o.vbusIdx ?? ring?.vbusIdx ?? 0;
  const ibusIdx = o.ibusIdx ?? ring?.ibusIdx ?? 1;
  const ringStart = ring ? ring.timeAt(0) : Infinity;

  // Ring slice + history chunk slices clipped to before ringStart and inside ringHoles.
  // Live ring ALWAYS wins where it has samples.
  const r0 = ring ? ring.lowerBound(a) : 0;
  const r1 = ring ? ring.lowerBound(b + 1) : 0;

  const windows = [[a, Math.min(b + 1, ringStart)]];
  for (const h of o.holes || []) {
    const w0 = Math.max(a, h[0] + 1);
    const w1 = Math.min(b + 1, h[1]);
    if (w1 > w0) windows.push([w0, w1]);
  }

  const segs = [];
  let count = r1 - r0;
  let allRaw = true;
  for (const c of chunks) {
    if (!c || !c.n) continue;
    for (const [w0, w1] of windows) {
      const i0 = lowerBound(c.t, c.n, w0);
      const i1 = lowerBound(c.t, c.n, w1);
      if (i1 > i0) {
        segs.push({ c, i0, i1 });
        count += i1 - i0;
        if (c.tier !== 'raw') allRaw = false;
      }
    }
  }

  const nBuckets = clamp(Math.floor(o.plotPx || 600), 64, 4000);
  const wantSet = new Set(channels);

  if (count <= nBuckets * 1.5 && allRaw) {
    return direct(o, segs, ring, r0, r1, count, channels, nCh, vbusIdx, ibusIdx);
  }

  const bucketUs = Math.max(1, Math.floor((b - a) / nBuckets));
  const firstB = Math.floor((a - t0Us) / bucketUs);
  const lastB = Math.floor((b - t0Us) / bucketUs);
  const nOut = Math.max(1, lastB - firstB + 1);
  const xs = new Float64Array(nOut);
  for (let k = 0; k < nOut; k++) xs[k] = ((firstB + k) * bucketUs + bucketUs / 2) * 1e-6;

  const w = new Float64Array(nOut);
  const sums = new Map();
  for (const ch of wantSet) sums.set(ch, new Float64Array(nOut));

  const bucketOf = (t) => Math.floor((t - t0Us) / bucketUs) - firstB;

  for (const { c, i0, i1 } of segs) {
    const agg = c.tier !== 'raw';
    const cols = agg ? c.mean : c.v;
    for (let i = i0; i < i1; i++) {
      const k = bucketOf(c.t[i]);
      if (k < 0 || k >= nOut) continue;
      const wt = agg ? (c.count?.[i] || 1) : 1;
      w[k] += wt;
      for (const ch of wantSet) {
        const s = sums.get(ch);
        if (ch === -1) {
          if (cols[vbusIdx] && cols[ibusIdx]) s[k] += cols[vbusIdx][i] * cols[ibusIdx][i] * wt;
        } else if (cols[ch]) {
          s[k] += cols[ch][i] * wt;
        }
      }
    }
  }

  if (ring) {
    for (let i = r0; i < r1; i++) {
      const p = ring.at(i);
      const k = bucketOf(ring.tUs[p]);
      if (k < 0 || k >= nOut) continue;
      w[k] += 1;
      for (const ch of wantSet) {
        sums.get(ch)[k] += ring.valueAt(ch, p);
      }
    }
  }

  // Buckets wholly inside a no-data / loading band become gaps.
  for (const br of o.breaks || []) {
    const k0 = Math.ceil((br.from - t0Us) / bucketUs) - firstB;
    const k1 = Math.floor((br.to - t0Us) / bucketUs) - firstB - 1;
    for (let k = Math.max(0, k0); k <= Math.min(nOut - 1, k1); k++) w[k] = 0;
  }

  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = new Map();
  const loMap = new Map();
  const hiMap = new Map();

  for (const ch of wantSet) {
    const s = sums.get(ch);
    const y = new Float64Array(nOut);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < nOut; k++) {
      if (w[k] > 0) {
        const val = s[k] / w[k];
        y[k] = val;
        if (val < clo) clo = val;
        if (val > chi) chi = val;
      } else {
        y[k] = NaN;
      }
    }
    ysMap.set(ch, y);
    loMap.set(ch, clo);
    hiMap.set(ch, chi);
    if (ch >= 0 && ch < nCh) {
      ys[ch] = y;
      lo[ch] = clo;
      hi[ch] = chi;
    }
  }

  return { xs, ys, lo, hi, ysMap, loMap, hiMap, bucketed: true, points: count };
}

function direct(o, segs, ring, r0, r1, count, channels, nCh, vbusIdx, ibusIdx) {
  const { t0Us } = o;
  const wantSet = new Set(channels);
  const breaks = o.breaks || [];
  const room = count + segs.length + 2 + breaks.length;
  const xs = new Float64Array(room);
  const outMap = new Map();
  for (const ch of wantSet) outMap.set(ch, new Float64Array(room));

  let n = 0;
  let prevT = -Infinity;
  let gapUs = Infinity;
  if (count > 1) {
    let firstT = Infinity;
    let lastT = -Infinity;
    for (const s of segs) {
      firstT = Math.min(firstT, s.c.t[s.i0]);
      lastT = Math.max(lastT, s.c.t[s.i1 - 1]);
    }
    if (ring && r1 > r0) {
      firstT = Math.min(firstT, ring.timeAt(r0));
      lastT = Math.max(lastT, ring.timeAt(r1 - 1));
    }
    gapUs = Math.max(1, ((lastT - firstT) / (count - 1)) * 5);
  }

  const across = (p, q) => {
    for (const br of breaks) if (br.from < q && br.to > p) return true;
    return false;
  };

  const put = (t, get) => {
    if (n > 0 && (t - prevT > gapUs || across(prevT, t))) {
      xs[n] = ((prevT + t) / 2 - t0Us) * 1e-6;
      for (const ch of wantSet) outMap.get(ch)[n] = NaN;
      n++;
    }
    xs[n] = (t - t0Us) * 1e-6;
    for (const ch of wantSet) outMap.get(ch)[n] = get(ch);
    n++;
    prevT = t;
  };

  const pieces = segs.map(({ c, i0, i1 }) => ({
    t: (i) => c.t[i],
    i: i0,
    end: i1,
    get: (i, ch) => {
      if (ch === -1) return (c.v[vbusIdx] && c.v[ibusIdx]) ? c.v[vbusIdx][i] * c.v[ibusIdx][i] : NaN;
      return c.v[ch] ? c.v[ch][i] : NaN;
    },
  }));
  if (ring && r1 > r0) {
    pieces.push({
      t: (i) => ring.timeAt(i),
      i: r0,
      end: r1,
      get: (i, ch) => ring.valueAt(ch, ring.at(i)),
    });
  }

  for (;;) {
    let best = null;
    for (const pc of pieces) {
      if (pc.i < pc.end && (!best || pc.t(pc.i) < best.t(best.i))) best = pc;
    }
    if (!best) break;
    const i = best.i++;
    put(best.t(i), (ch) => best.get(i, ch));
  }

  const ys = new Array(nCh).fill(null);
  const lo = new Array(nCh).fill(Infinity);
  const hi = new Array(nCh).fill(-Infinity);
  const ysMap = new Map();
  const loMap = new Map();
  const hiMap = new Map();

  for (const ch of wantSet) {
    const y = outMap.get(ch).subarray(0, n);
    let clo = Infinity;
    let chi = -Infinity;
    for (let k = 0; k < n; k++) {
      const val = y[k];
      if (val < clo) clo = val;
      if (val > chi) chi = val;
    }
    ysMap.set(ch, y);
    loMap.set(ch, clo);
    hiMap.set(ch, chi);
    if (ch >= 0 && ch < nCh) {
      ys[ch] = y;
      lo[ch] = clo;
      hi[ch] = chi;
    }
  }

  return { xs: xs.subarray(0, n), ys, lo, hi, ysMap, loMap, hiMap, bucketed: false, points: count };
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
