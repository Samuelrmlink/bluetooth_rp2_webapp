// Core schema-driven typed-array ring buffer (SoA) + binary search for tsgraph-lite.
export const DEFAULT_MAX_CAP = 1_728_000;

export function ringLowerBound(n, tMin, timeOf) {
  let lo = 0, hi = n;
  while (lo < hi) { const mid = lo + ((hi - lo) >> 1); timeOf(mid) < tMin ? (lo = mid + 1) : (hi = mid); }
  return lo;
}

export class SampleRing {
  constructor(columns = [{ id: 'ch0', scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    const list = columns?.length ? columns.map((c, i) => (typeof c === 'string' ? { id: c, scale: 1 } : { ...c, id: String(c?.id || `ch${i}`), scale: c?.scale ?? 1 })) : [{ id: 'ch0', scale: 1 }];
    this.channels = this.columns = list; this.nCh = list.length;
    this.cap = Math.max(16, cap | 0); this.maxCap = Math.max(this.cap, maxCap | 0);
    const def = opts?.storage || 'float64';
    this.tUs = new Float64Array(this.cap);
    this.cols = list.map((c) => {
      const k = c?.storage || (def === 'int32' || c?.scaleNum !== undefined || (c?.scale !== undefined && c.scale !== 1) ? 'int32' : def);
      return k === 'int32' ? new Int32Array(this.cap) : k === 'float32' ? new Float32Array(this.cap) : new Float64Array(this.cap);
    });
    this._int = this.cols.map((a) => a instanceof Int32Array);
    this.head = this.n = 0;
    this._byId = new Map(list.map((c, i) => [c.id.toLowerCase(), i]));
  }
  columnIndex(id) { return this._byId.get(String(id || '').toLowerCase()) ?? -1; }
  channelIndex(id) { return this.columnIndex(id); }
  pushSample(tUs, _seq, values) {
    if (this.n + 1 > this.cap && this.cap < this.maxCap) this.grow(Math.min(this.maxCap, this.cap * 2));
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = tUs;
    for (let c = 0; c < this.nCh; c++) { const r = values?.[c] ?? 0; this.cols[c][idx] = this._int[c] ? (r | 0) : +r; }
    if (this.n < this.cap) this.n++; else this.head = (this.head + 1) % this.cap;
  }
  pushRow(tUs, row, meta = null) {
    if (Array.isArray(row) || ArrayBuffer.isView(row)) return this.pushSample(tUs, meta?.seq ?? 0, row);
    const arr = new Float64Array(this.nCh);
    if (row && typeof row === 'object') for (let c = 0; c < this.nCh; c++) { const ch = this.channels[c], v = row[ch.id]; arr[c] = v === undefined ? NaN : (this._int[c] && ch.scale && ch.scale !== 1 ? Math.round(v / ch.scale) : +v); }
    this.pushSample(tUs, meta?.seq ?? 0, arr);
  }
  clear() { this.head = this.n = 0; }
  grow(newCap) {
    if (newCap <= this.cap) return;
    const cp = (src) => { const d = new src.constructor(newCap); for (let i = 0; i < this.n; i++) d[i] = src[this.at(i)]; return d; };
    this.tUs = cp(this.tUs); this.cols = this.cols.map(cp); this.head = 0; this.cap = newCap;
  }
  at(i) { return (this.head + i) % this.cap; }
  timeAt(i) { return this.tUs[this.at(i)]; }
  lowerBound(tMin) { return ringLowerBound(this.n, tMin, (i) => this.timeAt(i)); }
  valueAt(c, p) { const ch = this.channels[c]; return !ch ? 0 : (ch.scale ?? 1) === 1 ? this.cols[c][p] : this.cols[c][p] * ch.scale; }
  latestPhysIdx() { return this.n > 0 ? this.at(this.n - 1) : -1; }
}
