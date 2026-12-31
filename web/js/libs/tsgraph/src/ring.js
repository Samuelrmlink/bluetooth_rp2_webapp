// Full SampleRing with seq/energy/charge metadata & sorted backlog merge (for LOD / usb_meter).
import { SampleRing as BaseSampleRing, ringLowerBound, DEFAULT_MAX_CAP } from './ring-core.js';

export { ringLowerBound, DEFAULT_MAX_CAP };

export class SampleRing extends BaseSampleRing {
  constructor(columns = [{ id: 'ch0', scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    super(columns, cap, maxCap, opts);
    this.seq = new Uint32Array(this.cap);
    this.energyNwh = new Float64Array(this.cap);
    this.chargeNah = new Float64Array(this.cap);
    this._vbusIdx = this._byId.get('vbus') ?? this._byId.get('v') ?? this.channels.findIndex((c) => c.axis === 0);
    this._ibusIdx = this._byId.get('ibus') ?? this._byId.get('i') ?? this._byId.get('curr') ?? this.channels.findIndex((c) => c.axis === 1);
  }
  get vbusIdx() { return this._vbusIdx; }
  get ibusIdx() { return this._ibusIdx; }
  _ensureRoom(extra = 1) {
    const need = this.n + extra;
    if (need <= this.cap || this.cap >= this.maxCap) return;
    let next = this.cap; while (next < need && next < this.maxCap) next = Math.min(this.maxCap, next * 2);
    if (next > this.cap) this.grow(next);
  }
  pushSample(tUs, seq, values, energyNwh = 0, chargeNah = 0) {
    this._ensureRoom(1);
    const idx = (this.head + this.n) % this.cap;
    this.seq[idx] = seq >>> 0; this.energyNwh[idx] = energyNwh; this.chargeNah[idx] = chargeNah;
    super.pushSample(tUs, seq, values);
  }
  pushRow(tUs, row, meta = null) {
    if (Array.isArray(row) || ArrayBuffer.isView(row)) return this.pushSample(tUs, meta?.seq ?? 0, row, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
    const arr = new Float64Array(this.nCh);
    if (row && typeof row === 'object') for (let c = 0; c < this.nCh; c++) { const ch = this.channels[c], v = row[ch.id]; arr[c] = v === undefined ? NaN : (this._int[c] && ch.scale && ch.scale !== 1 ? Math.round(v / ch.scale) : +v); }
    this.pushSample(tUs, meta?.seq ?? 0, arr, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
  }
  dropOldest(count) { const k = Math.max(0, Math.min(this.n, count | 0)); if (k) { this.head = (this.head + k) % this.cap; this.n -= k; } return k; }
  bytesPerSample() { return 28 + this.cols.reduce((s, c) => s + c.BYTES_PER_ELEMENT, 0); }
  byteSize() { return this.cap * this.bytesPerSample(); }
  grow(newCap) {
    if (newCap <= this.cap) return;
    const cp = (src) => { const d = new src.constructor(newCap); for (let i = 0; i < this.n; i++) d[i] = src[this.at(i)]; return d; };
    this.seq = cp(this.seq); this.energyNwh = cp(this.energyNwh); this.chargeNah = cp(this.chargeNah);
    super.grow(newCap);
  }
  valueAt(c, p) {
    if (c === -1) return this._vbusIdx < 0 || this._ibusIdx < 0 ? NaN : super.valueAt(this._vbusIdx, p) * super.valueAt(this._ibusIdx, p);
    return super.valueAt(c, p);
  }
  mergeSortedBatch(samples) {
    if (!samples?.length) return 0;
    if (this.n === 0 || samples[0].tUs > this.timeAt(this.n - 1)) {
      this._ensureRoom(samples.length);
      for (const s of samples) this.pushSample(s.tUs, s.seq ?? 0, s.values, s.energyNwh ?? 0, s.chargeNah ?? 0);
      return samples.length;
    }
    const newCap = Math.max(this.cap, Math.min(this.maxCap, this.n + samples.length));
    const nT = new Float64Array(newCap), nSeq = new Uint32Array(newCap), nE = new Float64Array(newCap), nQ = new Float64Array(newCap);
    const nCols = this.cols.map((a) => new a.constructor(newCap));
    let a = 0, b = 0, out = 0, added = 0, lastT = -Infinity;
    const put = (t, seq, e, q, getV, ow, isNew) => {
      if (t === lastT && out > 0) { if (ow) for (let c = 0; c < this.nCh; c++) nCols[c][out - 1] = getV(c); return; }
      nT[out] = t; nSeq[out] = seq >>> 0; nE[out] = e; nQ[out] = q;
      for (let c = 0; c < this.nCh; c++) nCols[c][out] = getV(c);
      lastT = t; out++; if (isNew) added++;
    };
    while ((a < this.n || b < samples.length) && out < newCap) {
      const ta = a < this.n ? this.timeAt(a) : Infinity, tb = b < samples.length ? samples[b].tUs : Infinity;
      if (ta < tb) { const p = this.at(a++); put(this.tUs[p], this.seq[p], this.energyNwh[p], this.chargeNah[p], (c) => this.cols[c][p], false, false); }
      else { const s = samples[b++], isNew = tb < ta; if (!isNew) a++; put(s.tUs, s.seq ?? 0, s.energyNwh ?? 0, s.chargeNah ?? 0, (c) => { const r = s.values?.[c] ?? 0; return this._int[c] ? (r | 0) : +r; }, !!s.values, isNew); }
    }
    this.cap = newCap; this.tUs = nT; this.seq = nSeq; this.energyNwh = nE; this.chargeNah = nQ; this.cols = nCols;
    this.head = 0; this.n = out;
    return added;
  }
}
