// Schema-driven typed-array ring buffers (SoA) + binary search + backlog stitching.
//
// Generalized from km003c_rp2_webapp/web/js/ring.js so any meter schema
// (channels[] from meter_abi.h) is stored in compact Int32Array columns with
// zero per-sample object overhead, while keeping AdcRing compatibility for
// offline CSV/SQLite captures and tests.

import { defaultChannels, METER_AXIS } from './protocol.js';

export const ADC_CAP = 1_728_000; // 48h @ 10 SPS
export const PD_CAP = 8192;
export const USB_CAP = 1024;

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

// Dynamic multi-channel SoA ring buffer driven by `channels[]` schema.
export class SampleRing {
  constructor(channels = defaultChannels(), cap = 4096, maxCap = ADC_CAP) {
    this.channels = Array.isArray(channels) && channels.length ? channels : defaultChannels();
    this.nCh = this.channels.length;
    this.cap = Math.max(16, cap | 0);
    this.maxCap = Math.max(this.cap, maxCap | 0);
    this.tUs = new Float64Array(this.cap);
    this.seq = new Uint32Array(this.cap);
    this.energyNwh = new Float64Array(this.cap);
    this.chargeNah = new Float64Array(this.cap);
    this.cols = this.channels.map(() => new Int32Array(this.cap));
    this.head = 0;
    this.n = 0;

    // Fast lookup indices for primary voltage/current/aux channels
    this._byId = new Map(this.channels.map((c, i) => [c.id.toLowerCase(), i]));
    this._vbusIdx = this._findChannel(['vbus', 'v'], METER_AXIS.VOLT);
    this._ibusIdx = this._findChannel(['ibus', 'i', 'curr'], METER_AXIS.CURR);
  }

  _findChannel(ids, axis) {
    for (const id of ids) {
      if (this._byId.has(id)) return this._byId.get(id);
    }
    return this.channels.findIndex((c) => c.axis === axis);
  }

  channelIndex(id) {
    const idx = this._byId.get(String(id || '').toLowerCase());
    return idx === undefined ? -1 : idx;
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

  pushSample(tUs, seq, rawValues, energyNwh = 0, chargeNah = 0) {
    this._ensureRoom(1);
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = tUs;
    this.seq[idx] = seq >>> 0;
    this.energyNwh[idx] = energyNwh;
    this.chargeNah[idx] = chargeNah;
    for (let c = 0; c < this.nCh; c++) {
      this.cols[c][idx] = (rawValues && rawValues[c] !== undefined) ? (rawValues[c] | 0) : 0;
    }
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }

  // Merge an arbitrary time-ordered batch (e.g., from usb_meter.log_query)
  // seamlessly with live samples already in the ring, preserving strictly
  // non-decreasing timestamps and deduplicating identical timestamps.
  mergeSortedBatch(samples) {
    if (!Array.isArray(samples) || samples.length === 0) return 0;
    // Fast path: empty ring or strictly newer than everything in ring
    if (this.n === 0 || samples[0].tUs > this.timeAt(this.n - 1)) {
      this._ensureRoom(samples.length);
      for (let i = 0; i < samples.length; i++) {
        const s = samples[i];
        this.pushSample(s.tUs, s.seq ?? 0, s.values, s.energyNwh ?? 0, s.chargeNah ?? 0);
      }
      return samples.length;
    }

    // Two-pointer merge of existing logical [0..this.n) and incoming `samples`
    const totalEst = Math.min(this.maxCap, this.n + samples.length);
    const newCap = Math.max(this.cap, totalEst);
    const nT = new Float64Array(newCap);
    const nSeq = new Uint32Array(newCap);
    const nE = new Float64Array(newCap);
    const nQ = new Float64Array(newCap);
    const nCols = this.channels.map(() => new Int32Array(newCap));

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
        // Backlog sample can refine an existing timestamp if richer
        const idx = out - 1;
        if (s.values) {
          for (let c = 0; c < this.nCh; c++) nCols[c][idx] = s.values[c] | 0;
        }
        return;
      }
      nT[out] = t;
      nSeq[out] = (s.seq ?? 0) >>> 0;
      nE[out] = s.energyNwh ?? 0;
      nQ[out] = s.chargeNah ?? 0;
      for (let c = 0; c < this.nCh; c++) {
        nCols[c][out] = (s.values && s.values[c] !== undefined) ? (s.values[c] | 0) : 0;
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
        // Equal timestamp: prefer incoming backlog sample (may be higher-res/authoritative)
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
    // tUs(8) + seq(4) + energyNwh(8) + chargeNah(8) + cols(4 * nCh)
    return 28 + 4 * this.nCh;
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

  // Physical value of channel `chIdx` at physical slot `physIdx`.
  // Special chIdx === -1 computes virtual Power (VBUS * IBUS) in Watts.
  valueAt(chIdx, physIdx) {
    if (chIdx === -1) {
      if (this._vbusIdx < 0 || this._ibusIdx < 0) return NaN;
      const v = this.cols[this._vbusIdx][physIdx] * this.channels[this._vbusIdx].scale;
      const a = this.cols[this._ibusIdx][physIdx] * this.channels[this._ibusIdx].scale;
      return v * a;
    }
    const ch = this.channels[chIdx];
    if (!ch) return 0;
    return this.cols[chIdx][physIdx] * ch.scale;
  }

  // Convenience getters for legacy KM003C/KM001 6-channel readers
  latestPhysIdx() {
    return this.n > 0 ? this.at(this.n - 1) : -1;
  }
}

// Backward-compatible fixed 6-channel ADC ring (used by CSV/SQLite capture parsers & tests).
export class AdcRing extends SampleRing {
  constructor(cap = 4096) {
    super(defaultChannels({ cc: true, dpdm: true }), cap, Math.max(cap, ADC_CAP));
    this._syncAliases();
  }

  _syncAliases() {
    this.vbusUv = this.cols[0];
    this.iUa = this.cols[1];
    this.dpUv = this.cols[2];
    this.dmUv = this.cols[3];
    this.cc1Uv = this.cols[4];
    this.cc2Uv = this.cols[5];
  }

  push(s) {
    this.pushSample(
      s.tUs,
      s.seq ?? 0,
      [s.vbusUv | 0, s.iUa | 0, s.dpUv | 0, s.dmUv | 0, s.cc1Uv | 0, s.cc2Uv | 0],
      s.energyNwh ?? 0,
      s.chargeNah ?? 0,
    );
    this._syncAliases();
  }

  grow(newCap) {
    super.grow(newCap);
    this._syncAliases();
  }
}

export class PdRing {
  constructor(cap = PD_CAP) {
    this.cap = Math.max(16, cap | 0);
    this.tUs = new Float64Array(this.cap);
    this.devMs = new Float64Array(this.cap);
    this.kind = new Array(this.cap).fill('msg');
    this.sop = new Uint8Array(this.cap);
    this.dataLen = new Uint16Array(this.cap);
    this.dataHex = new Array(this.cap).fill('');
    this.tx = new Uint8Array(this.cap);
    this.ev = new Uint8Array(this.cap);
    this.head = 0;
    this.n = 0;
  }

  push(e) {
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = e.tUs;
    this.devMs[idx] = e.devMs || 0;
    this.kind[idx] = e.kind || 'msg';
    this.sop[idx] = e.sop || 0;
    this.dataLen[idx] = e.dataLen || 0;
    this.dataHex[idx] = e.dataHex || '';
    this.tx[idx] = e.tx ? 1 : 0;
    this.ev[idx] = e.ev || 0;
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }

  // Merge backlog PD events in time order, skipping duplicates.
  mergeEvents(events) {
    if (!Array.isArray(events) || events.length === 0) return 0;
    const all = [];
    for (let i = 0; i < this.n; i++) all.push(this.get(i));
    const seen = new Set(all.map((e) => `${e.tUs}|${e.kind}|${e.sop}|${e.dataHex}`));
    let added = 0;
    for (const e of events) {
      if (!e) continue;
      const k = `${e.tUs}|${e.kind}|${e.sop}|${e.dataHex}`;
      if (seen.has(k)) continue;
      seen.add(k);
      all.push(e);
      added++;
    }
    if (!added) return 0;
    all.sort((a, b) => a.tUs - b.tUs);
    this.clear();
    const start = Math.max(0, all.length - this.cap);
    for (let i = start; i < all.length; i++) this.push(all[i]);
    return added;
  }

  clear() {
    this.head = 0;
    this.n = 0;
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

  get(i) {
    const p = this.at(i);
    return {
      tUs: this.tUs[p],
      devMs: this.devMs[p],
      kind: this.kind[p],
      sop: this.sop[p],
      dataLen: this.dataLen[p],
      dataHex: this.dataHex[p],
      tx: this.tx[p],
      ev: this.ev[p],
    };
  }
}

export class UsbRing {
  constructor(cap = USB_CAP) {
    this.cap = Math.max(16, cap | 0);
    this.tUs = new Float64Array(this.cap);
    this.connect = new Uint8Array(this.cap);
    this.bus = new Int32Array(this.cap);
    this.addr = new Int32Array(this.cap);
    this.serial = new Array(this.cap).fill('');
    this.model = new Array(this.cap).fill('');
    this.head = 0;
    this.n = 0;
  }

  push(e) {
    const idx = (this.head + this.n) % this.cap;
    this.tUs[idx] = e.tUs;
    this.connect[idx] = e.connect ? 1 : 0;
    this.bus[idx] = e.bus || 0;
    this.addr[idx] = e.addr || 0;
    this.serial[idx] = e.serial || '';
    this.model[idx] = e.model || '';
    if (this.n < this.cap) this.n++;
    else this.head = (this.head + 1) % this.cap;
  }

  clear() {
    this.head = 0;
    this.n = 0;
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

  get(i) {
    const p = this.at(i);
    return {
      tUs: this.tUs[p],
      connect: this.connect[p] === 1,
      bus: this.bus[p],
      addr: this.addr[p],
      serial: this.serial[p],
      model: this.model[p],
    };
  }
}
