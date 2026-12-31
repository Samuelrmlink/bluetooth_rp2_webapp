// Lightweight zero-LOD in-memory data sources & series builder for tsgraph-lite.
import { SampleRing, ringLowerBound } from './ring-core.js';

const fin = Number.isFinite;

export function buildLiteSeries({ a, b, t0Us, ring, chunks, seriesSpecs: specs = [], nCh, anchors }) {
  const r = ring?.n ? ring : null, c0 = !r && chunks?.[0]?.t?.length ? chunks[0] : null;
  const cols = new Set(), nCols = nCh ?? r?.nCh ?? (c0?.nCh || specs.length || 1);
  for (const s of specs) {
    const k = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx;
    if (k >= 0) cols.add(k);
    if (s.derive) for (let c = 0; c < nCols; c++) cols.add(c);
  }
  const ysMap = new Map(), ysById = new Map(), loById = new Map(), hiById = new Map(), empty = new Map();
  let xs = new Float64Array(0);
  const srcN = r ? r.n : (c0 ? (c0.n || c0.t.length) : 0);
  if (srcN) {
    const getT = r ? (i) => r.timeAt(i) : (i) => c0.t[i], dc = c0 && (c0.v || c0.mean);
    const getV = r ? (i, c) => r.valueAt(c, r.at(i)) : (i, c) => dc?.[c]?.[i] ?? NaN;
    const lb = (t) => (r ? r.lowerBound(t) : ringLowerBound(srcN, t, getT));
    const s0 = Math.max(0, lb(a) - 1), s1 = Math.min(srcN, lb(b + 1) + 1), n = Math.max(0, s1 - s0);
    xs = new Float64Array(n);
    for (const c of cols) ysMap.set(c, new Float64Array(n));
    for (let i = 0; i < n; i++) { xs[i] = (getT(s0 + i) - t0Us) * 1e-6; for (const c of cols) ysMap.get(c)[i] = getV(s0 + i, c); }
  }
  const reg = (id, y) => { let lo = Infinity, hi = -Infinity; for (const v of y) if (fin(v)) { if (v < lo) lo = v; if (v > hi) hi = v; } ysById.set(id, y); loById.set(id, lo); hiById.set(id, hi); };
  const p = { tSec: 0, _i: 0, get: (k) => (typeof k === 'number' ? ysMap.get(k) : ysById.get(k))?.[p._i] ?? NaN }; p.getMin = p.getMax = p.get;
  for (const s of specs) { const k = Number.isInteger(s.colIdx) ? s.colIdx : s.chIdx; if (!s.derive && !s.integrateFrom && ysMap.has(k)) reg(s.id, ysMap.get(k)); }
  for (const s of specs) {
    if (s.derive) {
      const y = new Float64Array(xs.length);
      for (let i = 0; i < xs.length; i++) { p._i = i; p.tSec = xs[i]; const v = +s.derive(p, i, { ysMap, t0Us }); y[i] = fin(v) ? v : NaN; }
      reg(s.id, y);
    } else if (s.integrateFrom && ysById.has(s.integrateFrom)) {
      const src = ysById.get(s.integrateFrom), y = new Float64Array(xs.length), mg = s.maxGapSec || 5, sc = s.integrateScale ?? 1 / 3600;
      let acc = 0, px = NaN, py = NaN, lf = -1;
      for (let i = 0; i < xs.length; i++) {
        const xv = xs[i], yv = src[i];
        if (!fin(xv) || !fin(yv)) { y[i] = px = py = NaN; continue; }
        if (fin(px) && xv > px && xv - px <= mg) acc += 0.5 * (py + yv) * (xv - px) * sc;
        y[i] = acc; px = xv; py = yv; lf = i;
      }
      const av = s.anchorKey ? anchors?.[s.anchorKey] : null, off = fin(av) && lf >= 0 ? av - y[lf] : 0;
      if (off) for (let i = 0; i < xs.length; i++) if (fin(y[i])) y[i] += off;
      reg(s.id, y);
    }
  }
  return { xs, ysMap, ysById, yMinById: empty, yMaxById: empty, loById, hiById };
}

class LiteSource {
  constructor(id, kind, markers) { this.id = id; this.kind = kind; this._ls = new Set(); this._m = new Map(Object.entries(markers || {})); }
  _emit(i) { for (const cb of [...this._ls]) try { cb(i); } catch {} }
  onUpdate(cb) { if (typeof cb !== 'function') return () => {}; this._ls.add(cb); return () => this._ls.delete(cb); }
  getMarkers(id) { return this._m.get(id) || []; }
}

export class LiveRingDataSource extends LiteSource {
  constructor({ id = 'live', columns = [{ id: 'ch0', scale: 1 }], cap = 8192, maxCap = 1_728_000, ring = null, t0Us = 0, markers = null } = {}) {
    super(id, 'live', markers); this.ring = ring || new SampleRing(columns, cap, maxCap); this.t0Us = t0Us;
  }
  push(tUs, vals, meta = null) { this.pushBatch([{ tUs, values: vals, ...meta }]); }
  pushBatch(list) { if (!list?.length) return; if (!this.t0Us && fin(list[0].tUs)) this.t0Us = list[0].tUs; for (const s of list) this.ring.pushRow(s.tUs, s.values, s); this._emit({ reason: 'samples' }); }
  addMarker(id, ev) { (this._m.get(id) || this._m.set(id, []).get(id)).push(ev); this._emit({ reason: 'markers', markerId: id }); }
  clear() { this.ring.clear(); this.t0Us = 0; this._emit({ reason: 'clear' }); }
  getLiveRing() { return this.ring; }
  getT0Us() { return this.t0Us || (this.ring.n ? this.ring.timeAt(0) : 0); }
  getBounds() { return this.ring.n ? { startUs: this.ring.timeAt(0), endUs: this.ring.timeAt(this.ring.n - 1) } : { startUs: this.t0Us, endUs: this.t0Us }; }
  getCoverageBands(a, b) { const st = this.ring.n ? this.ring.timeAt(0) : 0, t0 = this.getT0Us(); return this.ring.n && a < st && st > t0 && Math.min(b, st) > Math.max(a, t0) ? [{ from: Math.max(a, t0), to: Math.min(b, st), kind: 'nodata' }] : []; }
}

export class MemoryDataSource extends LiteSource {
  constructor({ id = 'memory', tUs, columns, schema = null, t0Us = null, markers = null } = {}) {
    super(id, 'offline', markers);
    const ts = Float64Array.from(tUs || []), cols = (columns || []).map((c) => (ArrayBuffer.isView(c) ? c : Float32Array.from(c)));
    this.n = ts.length; this.nCh = cols.length; this.schema = schema || cols.map((_, i) => ({ id: `ch${i}`, label: `Ch ${i + 1}`, unit: '', colIdx: i }));
    this.t0Us = t0Us ?? (ts[0] || 0); this.startUs = ts[0] ?? this.t0Us; this.endUs = ts[this.n - 1] ?? this.t0Us;
    this._c = this.n && cols.length ? { tier: 'raw', nCh: cols.length, bucketUs: 0, t0Us: this.t0Us, n: this.n, t: ts, v: cols, from: ts[0], to: ts[this.n - 1] + 1 } : null;
  }
  getT0Us() { return this.t0Us; }
  getBounds() { return { startUs: this.startUs, endUs: this.endUs }; }
  getChunks() { return { chunks: this._c ? [this._c] : [], fallbackChunks: [], liveIsThrottled: false, tier: 'raw' }; }
}
MemoryDataSource.fromArrays = (o) => new MemoryDataSource(o);
