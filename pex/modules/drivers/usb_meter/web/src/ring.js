// USB meter typed-array ring buffers backed by tsgraph's generic SampleRing.

import { defaultChannels } from './protocol.js';
import { SampleRing as BaseSampleRing, ringLowerBound, DEFAULT_MAX_CAP } from '../../../../../../web/js/libs/tsgraph/src/ring.js';

export const ADC_CAP = DEFAULT_MAX_CAP;
export const PD_CAP = 8192;
export const USB_CAP = 1024;
export { ringLowerBound };

export class SampleRing extends BaseSampleRing {
  constructor(channels = defaultChannels(), cap = 4096, maxCap = ADC_CAP) {
    const list = Array.isArray(channels) && channels.length ? channels : defaultChannels();
    super(list, cap, maxCap, { storage: 'int32' });
  }
}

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
