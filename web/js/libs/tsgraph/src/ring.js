// Generic schema-driven typed-array ring buffer (SoA) + binary search + sorted batch merge.
// Supports arbitrary numeric columns (Int32Array with scale, Float32Array, or Float64Array)
// with zero hard dependencies on USB meter schemas, while retaining optional seq/energyNwh/chargeNah
// metadata columns for meter adapters.

export const DEFAULT_MAX_CAP = 1_728_000; // 48h @ 10 SPS

// Smallest logical index i in [0, n) with timeOf(i) >= tMin, or n if every
// element is below tMin. O(log n).
export function ringLowerBound(n, tMin, timeOf) {
  let lo = 0;
  let hi = n;
  while (lo < hi) {
    const mid = lo + ((hi - lo) >> 1);
    if (timeOf(mid) < tMin) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

function makeColArray(col, cap, defaultStorage) {
  const kind = col?.storage
    || (defaultStorage === 'int32' ? 'int32'
      : (col?.scaleNum !== undefined || (col?.scale !== undefined && col.scale !== 1) ? 'int32' : defaultStorage));
  if (kind === 'int32') return new Int32Array(cap);
  if (kind === 'float32') return new Float32Array(cap);
  return new Float64Array(cap);
}

export class SampleRing {
  constructor(columns = [{ id: 'ch0', scale: 1 }], cap = 4096, maxCap = DEFAULT_MAX_CAP, opts = {}) {
    const list = Array.isArray(columns) && columns.length
      ? columns.map((c, idx) => (typeof c === 'string'
        ? { id: c, scale: 1 }
        : { ...c, id: String(c?.id || `ch${idx}`), scale: c?.scale ?? 1 }))
      : [{ id: 'ch0', scale: 1 }];
    this.channels = list;
    this.columns = list;
    this.nCh = list.length;
    this.cap = Math.max(16, cap | 0);
    this.maxCap = Math.max(this.cap, maxCap | 0);
    this._defaultStorage = opts?.storage || 'float64';

    this.tUs = new Float64Array(this.cap);
    this.seq = new Uint32Array(this.cap);
    this.energyNwh = new Float64Array(this.cap);
    this.chargeNah = new Float64Array(this.cap);
    this.cols = list.map((c) => makeColArray(c, this.cap, this._defaultStorage));
    this._isIntCol = this.cols.map((arr) => arr instanceof Int32Array);
    this.head = 0;
    this.n = 0;

    this._byId = new Map(list.map((c, i) => [c.id.toLowerCase(), i]));
    this._vbusIdx = this._findColumn(['vbus', 'v'], 0);
    this._ibusIdx = this._findColumn(['ibus', 'i', 'curr'], 1);
  }

  _findColumn(ids, axisCode) {
    for (const id of ids) {
      if (this._byId.has(id)) return this._byId.get(id);
    }
    if (axisCode !== undefined) {
      return this.channels.findIndex((c) => c.axis === axisCode);
    }
    return -1;
  }

  columnIndex(id) {
    const idx = this._byId.get(String(id || '').toLowerCase());
    return idx === undefined ? -1 : idx;
  }

  channelIndex(id) {
    return this.columnIndex(id);
  }

  get vbusIdx() { return this._vbusIdx; }
  get ibusIdx() { return this._ibusIdx; }

  _ensureRoom(extra = 1) {
    const need = this.n + extra;
    if (need <= this.cap || this.cap >= this.maxCap) return;
    let next = this.cap;
    while (next < need && next < this.maxCap) next = Math.min(this.maxCap, next * 2);
    if (next > this.cap) this.grow(next);
  }

  pushSample(tUs, seq, values, energyNwh = 0, chargeNah = 0) {
    this._ensureRoom(1);
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = tUs;
    this.seq[idx] = seq >>> 0;
    this.energyNwh[idx] = energyNwh;
    this.chargeNah[idx] = chargeNah;
    for (let c = 0; c < this.nCh; c++) {
      const raw = (values && values[c] !== undefined) ? values[c] : 0;
      this.cols[c][idx] = this._isIntCol[c] ? (raw | 0) : Number(raw);
    }
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }

  // Generic convenience helper accepting a map or array of physical values.
  pushRow(tUs, rowValues, meta = null) {
    if (Array.isArray(rowValues) || ArrayBuffer.isView(rowValues)) {
      this.pushSample(tUs, meta?.seq ?? 0, rowValues, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
      return;
    }
    const arr = new Float64Array(this.nCh);
    if (rowValues && typeof rowValues === 'object') {
      for (let c = 0; c < this.nCh; c++) {
        const ch = this.channels[c];
        const v = rowValues[ch.id];
        if (v !== undefined) {
          arr[c] = (this._isIntCol[c] && ch.scale && ch.scale !== 1) ? Math.round(v / ch.scale) : Number(v);
        } else {
          arr[c] = NaN;
        }
      }
    }
    this.pushSample(tUs, meta?.seq ?? 0, arr, meta?.energyNwh ?? 0, meta?.chargeNah ?? 0);
  }

  mergeSortedBatch(samples) {
    if (!Array.isArray(samples) || samples.length === 0) return 0;
    if (this.n === 0 || samples[0].tUs > this.timeAt(this.n - 1)) {
      this._ensureRoom(samples.length);
      for (let i = 0; i < samples.length; i++) {
        const s = samples[i];
        this.pushSample(s.tUs, s.seq ?? 0, s.values, s.energyNwh ?? 0, s.chargeNah ?? 0);
      }
      return samples.length;
    }

    const totalEst = Math.min(this.maxCap, this.n + samples.length);
    const newCap = Math.max(this.cap, totalEst);
    const nT = new Float64Array(newCap);
    const nSeq = new Uint32Array(newCap);
    const nE = new Float64Array(newCap);
    const nQ = new Float64Array(newCap);
    const nCols = this.cols.map((arr) => new arr.constructor(newCap));

    let a = 0;
    let b = 0;
    let out = 0;
    let added = 0;
    let lastT = -Infinity;

    const writeExisting = (i) => {
      const p = this.at(i);
      const t = this.tUs[p];
      if (t === lastT && out > 0) return;
      nT[out] = t;
      nSeq[out] = this.seq[p];
      nE[out] = this.energyNwh[p];
      nQ[out] = this.chargeNah[p];
      for (let c = 0; c < this.nCh; c++) nCols[c][out] = this.cols[c][p];
      lastT = t;
      out++;
    };

    const writeIncoming = (s, countAsNew = true) => {
      const t = s.tUs;
      if (t === lastT && out > 0) {
        const idx = out - 1;
        if (s.values) {
          for (let c = 0; c < this.nCh; c++) {
            const raw = s.values[c] ?? 0;
            nCols[c][idx] = this._isIntCol[c] ? (raw | 0) : Number(raw);
          }
        }
        return;
      }
      nT[out] = t;
      nSeq[out] = (s.seq ?? 0) >>> 0;
      nE[out] = s.energyNwh ?? 0;
      nQ[out] = s.chargeNah ?? 0;
      for (let c = 0; c < this.nCh; c++) {
        const raw = (s.values && s.values[c] !== undefined) ? s.values[c] : 0;
        nCols[c][out] = this._isIntCol[c] ? (raw | 0) : Number(raw);
      }
      lastT = t;
      out++;
      if (countAsNew) added++;
    };

    while ((a < this.n || b < samples.length) && out < newCap) {
      const ta = a < this.n ? this.timeAt(a) : Infinity;
      const tb = b < samples.length ? samples[b].tUs : Infinity;
      if (tb < ta) {
        writeIncoming(samples[b++], true);
      } else if (ta < tb) {
        writeExisting(a++);
      } else {
        writeIncoming(samples[b++], false);
        a++;
      }
    }

    this.cap = newCap;
    this.tUs = nT;
    this.seq = nSeq;
    this.energyNwh = nE;
    this.chargeNah = nQ;
    this.cols = nCols;
    this.head = 0;
    this.n = out;
    return added;
  }

  clear() {
    this.head = 0;
    this.n = 0;
  }

  dropOldest(count) {
    const k = Math.max(0, Math.min(this.n, count | 0));
    if (!k) return 0;
    this.head = (this.head + k) % this.cap;
    this.n -= k;
    return k;
  }

  bytesPerSample() {
    let colBytes = 0;
    for (const col of this.cols) colBytes += col.BYTES_PER_ELEMENT;
    return 28 + colBytes;
  }

  byteSize() {
    return this.cap * this.bytesPerSample();
  }

  grow(newCap) {
    if (newCap <= this.cap) return;
    const copyArr = (src) => {
      const dst = new src.constructor(newCap);
      for (let i = 0; i < this.n; i++) dst[i] = src[this.at(i)];
      return dst;
    };
    this.tUs = copyArr(this.tUs);
    this.seq = copyArr(this.seq);
    this.energyNwh = copyArr(this.energyNwh);
    this.chargeNah = copyArr(this.chargeNah);
    this.cols = this.cols.map(copyArr);
    this.head = 0;
    this.cap = newCap;
  }

  at(i) {
    return (this.head + i) % this.cap;
  }

  timeAt(i) {
    return this.tUs[this.at(i)];
  }

  lowerBound(tMin) {
    return ringLowerBound(this.n, tMin, (i) => this.timeAt(i));
  }

  valueAt(colIdx, physIdx) {
    if (colIdx === -1) {
      if (this._vbusIdx < 0 || this._ibusIdx < 0) return NaN;
      const v = this.cols[this._vbusIdx][physIdx] * (this.channels[this._vbusIdx].scale ?? 1);
      const a = this.cols[this._ibusIdx][physIdx] * (this.channels[this._ibusIdx].scale ?? 1);
      return v * a;
    }
    const ch = this.channels[colIdx];
    if (!ch) return 0;
    const scale = ch.scale ?? 1;
    return scale === 1 ? this.cols[colIdx][physIdx] : this.cols[colIdx][physIdx] * scale;
  }

  latestPhysIdx() {
    return this.n > 0 ? this.at(this.n - 1) : -1;
  }
}
