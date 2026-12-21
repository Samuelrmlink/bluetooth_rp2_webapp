/**
 * Transport-agnostic MCUmgr SMP v2 client and WebSocket/JSON-RPC (`smp.call`) adapter.
 *
 * Works over any byte-frame exchange adapter:
 *   - WsSmpAdapter     (`smp.call` JSON-RPC over WebSocket, NUS BLE-WS, or peer-forwarded nodes)
 *   - BleSmpAdapter    (native GATT MCUmgr SMP characteristic in ble_link.js)
 *   - SerialSmpAdapter (Zephyr MCUmgr 0x06 0x09 / 0x04 0x14 framing in serial_link.js)
 */
import { cborEncode, cborDecode } from './cbor.js';

export const SMP_OP_READ      = 0;
export const SMP_OP_READ_RSP  = 1;
export const SMP_OP_WRITE     = 2;
export const SMP_OP_WRITE_RSP = 3;

export const SMP_GROUP_OS    = 0;
export const SMP_GROUP_IMAGE = 1;
export const SMP_GROUP_FS    = 8;

const textDec = new TextDecoder();

const FS_ERR_NAMES = {
  2: 'invalid name',
  3: 'not found',
  4: 'is directory',
  5: 'open failed',
  6: 'seek failed',
  7: 'read failed',
  8: 'truncate failed',
  9: 'delete failed',
  10: 'write failed (filesystem full?)',
  11: 'offset not valid',
  12: 'offset past EOF',
  13: 'hash type not supported',
  14: 'mount point not found',
  15: 'read-only filesystem',
  16: 'file empty',
};

const MGMT_ERR_NAMES = {
  1: 'unknown',
  2: 'no memory',
  3: 'invalid argument',
  4: 'timeout',
  5: 'not found',
  6: 'bad state',
  7: 'message too large',
  8: 'not supported',
  9: 'corrupt / hash mismatch',
  10: 'busy',
  11: 'access denied',
};

export function formatSmpErr(err) {
  if (!err) return '';
  if (err.group === SMP_GROUP_FS && FS_ERR_NAMES[err.rc]) {
    return `${FS_ERR_NAMES[err.rc]} (group=8, rc=${err.rc})`;
  }
  if (err.group === null && MGMT_ERR_NAMES[err.rc]) {
    return `${MGMT_ERR_NAMES[err.rc]} (rc=${err.rc})`;
  }
  return err.group !== null ? `group=${err.group}, rc=${err.rc}` : `rc=${err.rc}`;
}

export function smpErr(rsp) {
  if (!rsp || typeof rsp !== 'object') return null;
  if (rsp.err && typeof rsp.err === 'object') {
    return { group: rsp.err.group, rc: rsp.err.rc };
  }
  if (typeof rsp.rc === 'number' && rsp.rc !== 0) {
    return { group: null, rc: rsp.rc };
  }
  return null;
}

function decodeRp2Version(ma, mi) {
  return ma >= 256 ? `${ma >> 8}.${ma & 0xff}.${mi}` : `${ma}.${mi}.0`;
}

function extractRp2350Version(u8, dv) {
  const nwords = Math.floor(Math.min(u8.length, 4096) / 4);
  if (nwords < 6) return null;
  for (let i = 0; i < nwords - 4; i++) {
    if (dv.getUint32(i * 4, true) !== 0xffffded3) continue;
    let j = i + 1;
    while (j < nwords - 2) {
      const h = dv.getUint32(j * 4, true);
      if ((h & 0xff) === 0xff) break;
      const itype = h & 0x7f;
      const sz = (h & 0x40) ? ((h >>> 8) & 0xff) : ((h >>> 8) & 0xffff);
      if (sz === 0) break;
      if (itype === 0x48 && sz >= 2 && j + 1 < nwords) {
        const v = dv.getUint32((j + 1) * 4, true);
        return decodeRp2Version((v >>> 16) & 0xffff, v & 0xffff);
      }
      j += sz;
    }
    return null;
  }
  return null;
}

function extractRp2040Version(u8, dv) {
  for (let off = 0; off + 12 <= u8.length; off += 4) {
    if (dv.getUint32(off, true) === 0x42525632 && dv.getUint32(off + 4, true) === 0xbdada9cd) {
      return decodeRp2Version(dv.getUint16(off + 8, true), dv.getUint16(off + 10, true));
    }
  }
  return null;
}

export function inspectFirmwareBytes(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  if (u8.length >= 32 && dv.getUint32(0, true) === 0x96f3b83d) {
    const hdrSize = dv.getUint16(8, true);
    const imgSize = dv.getUint32(12, true);
    const maj = u8[20];
    const mn = u8[21];
    const rev = dv.getUint16(22, true);
    const isDelta = u8.length >= hdrSize + 4 &&
      u8[hdrSize] === 0x42 && u8[hdrSize + 1] === 0x54 &&
      u8[hdrSize + 2] === 0x47 && u8[hdrSize + 3] === 0x44;
    return {
      format: isDelta ? 'MCUboot + BTGD Delta' : 'MCUboot Full Image',
      version: `${maj}.${mn}.${rev}`,
      size: u8.length,
      innerSize: imgSize,
    };
  }
  if (u8.length >= 80 && u8[0] === 0x42 && u8[1] === 0x54 && u8[2] === 0x47 && u8[3] === 0x44) {
    return {
      format: 'Raw BTGD Delta',
      version: '—',
      size: u8.length,
      innerSize: dv.getUint32(44, true),
    };
  }
  if (u8.length > 64 && u8[0] === 0xe9) {
    let ver = '—';
    if (u8.length >= 96 && dv.getUint32(32, true) === 0xabcd5432) {
      const raw = u8.subarray(48, 80);
      const nul = raw.indexOf(0);
      ver = textDec.decode(nul >= 0 ? raw.subarray(0, nul) : raw).trim() || '—';
    }
    return { format: 'Legacy ESP32 Signed (.smp.bin)', version: ver, size: u8.length };
  }
  const rp2350Ver = extractRp2350Version(u8, dv);
  if (rp2350Ver) {
    return { format: 'RP2350 Firmware Image', version: rp2350Ver, size: u8.length };
  }
  const rp2040Ver = extractRp2040Version(u8, dv);
  if (rp2040Ver) {
    return { format: 'RP2040 Firmware Image', version: rp2040Ver, size: u8.length };
  }
  return { format: 'Raw / Legacy Signed Image', version: '—', size: u8.length };
}

export function bytesToBase64(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = '';
  const step = 0x8000;
  for (let i = 0; i < u8.length; i += step) {
    bin += String.fromCharCode(...u8.subarray(i, Math.min(u8.length, i + step)));
  }
  return btoa(bin);
}

export function base64ToBytes(b64) {
  const s = String(b64 || '').trim();
  if (!s) return new Uint8Array(0);
  const bin = atob(s);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

/**
 * SMP frame adapter tunneling raw SMP v2 frames over BTGW JSON-RPC `smp.call`.
 * Works over WebSocket, BLE NUS (via WsApi), and peer-forwarded NodeViews.
 */
export class WsSmpAdapter {
  constructor(wsApi, { maxFrameSize = 1600, node = '' } = {}) {
    this.wsApi = wsApi;
    this.maxFrameSize = Number(maxFrameSize) > 0 ? Number(maxFrameSize) : 1600;
    this.node = node || '';
  }

  get connected() {
    return !!(this.wsApi && this.wsApi.connected);
  }

  async exchange(frameBytes, timeoutMs = 20000) {
    if (!this.connected) throw new Error('JSON-RPC transport not connected');
    const b64 = bytesToBase64(frameBytes);
    const res = await this.wsApi.call('smp.call', { frame: b64 }, this.node || undefined, timeoutMs);
    if (!res || typeof res.frame !== 'string') {
      throw new Error('smp.call reply missing frame');
    }
    return base64ToBytes(res.frame);
  }
}

/**
 * Transport-agnostic MCUmgr SMP v2 client.
 */
export class SmpClient {
  constructor(adapter, { bufSize = null } = {}) {
    this.adapter = adapter || null;
    const adapterMax = Number(adapter?.maxFrameSize) || 0;
    if (bufSize != null && Number(bufSize) > 0) {
      this.smpBufSize = adapterMax > 0 ? Math.min(Number(bufSize), adapterMax) : Number(bufSize);
    } else {
      this.smpBufSize = adapterMax > 0 ? adapterMax : 1024;
    }
    this._smpSeq = 0;
    this._smpLock = Promise.resolve();
  }

  get connected() {
    return !!(this.adapter && this.adapter.connected);
  }

  _effectiveBufSize() {
    const adapterMax = Number(this.adapter?.maxFrameSize) || 0;
    return adapterMax > 0 ? Math.min(this.smpBufSize, adapterMax) : this.smpBufSize;
  }

  async smpCall(op, group, id, payloadObj = {}, timeoutMs = 20000) {
    const run = async () => {
      if (!this.adapter || !this.adapter.connected) {
        throw new Error('MCUmgr SMP not connected');
      }
      const seq = (++this._smpSeq) & 0xff;
      const body = cborEncode(payloadObj);
      const frame = new Uint8Array(8 + body.length);
      frame[0] = (1 << 3) | (op & 0x07);
      frame[1] = 0;
      frame[2] = (body.length >>> 8) & 0xff;
      frame[3] = body.length & 0xff;
      frame[4] = (group >>> 8) & 0xff;
      frame[5] = group & 0xff;
      frame[6] = seq;
      frame[7] = id & 0xff;
      frame.set(body, 8);

      const raw = await this.adapter.exchange(frame, timeoutMs);
      if (!(raw instanceof Uint8Array) || raw.length < 8) {
        throw new Error(`Short SMP response (${raw ? raw.length : 0} B)`);
      }
      const rseq = raw[6];
      if (rseq !== seq) {
        throw new Error(`SMP seq mismatch: sent ${seq}, got ${rseq}`);
      }
      const plen = (raw[2] << 8) | raw[3];
      return cborDecode(raw.subarray(8, 8 + plen));
    };

    const next = this._smpLock.then(run, run);
    this._smpLock = next.catch(() => {});
    return next;
  }

  async probeMtu(maxCap = null) {
    const adapterMax = Number(this.adapter?.maxFrameSize) || 0;
    const cap = maxCap != null
      ? (adapterMax > 0 ? Math.min(Number(maxCap), adapterMax) : Number(maxCap))
      : (adapterMax > 0 ? adapterMax : 1024);
    try {
      const params = await this.smpCall(SMP_OP_READ, SMP_GROUP_OS, 6, {}, 4000);
      if (!smpErr(params) && params.buf_size) {
        this.smpBufSize = Math.min(cap, Number(params.buf_size));
        return this.smpBufSize;
      }
    } catch {
      /* keep fallback cap */
    }
    this.smpBufSize = Math.min(this.smpBufSize, cap);
    return this.smpBufSize;
  }

  // ---- High-level File & OTA Helpers ----

  normPath(p) {
    const clean = String(p || '').replace(/^\/+/, '').replace(/\/+$/, '');
    if (!clean || clean === 'lfs') return '/lfs';
    return clean.startsWith('lfs/') ? '/' + clean : '/lfs/' + clean;
  }

  async fsList(dir = '') {
    const rdir = this.normPath(dir);
    let off = 0;
    const files = [];
    const lim = this._effectiveBufSize() < 1200 ? Math.max(128, this._effectiveBufSize() - 64) : 0;
    while (true) {
      const req = lim ? { name: rdir, off, max: lim } : { name: rdir, off };
      const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 5, req);
      const err = smpErr(rsp);
      if (err) {
        const e = new Error(`fs ls failed: ${formatSmpErr(err)}`);
        e.smpErr = err;
        throw e;
      }
      if (Array.isArray(rsp.files)) files.push(...rsp.files);
      if (!rsp.more) break;
      off = rsp.next ?? files.length;
    }
    return files.sort((a, b) => (b.dir ? 1 : 0) - (a.dir ? 1 : 0) || a.name.localeCompare(b.name));
  }

  async fsHash(remote, type = 'sha256') {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 2, { name: this.normPath(remote), type });
    const err = smpErr(rsp);
    if (err) throw new Error(`fs hash failed: ${formatSmpErr(err)}`);
    return rsp;
  }

  async fsDelete(remote) {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 6, { name: this.normPath(remote) });
    const err = smpErr(rsp);
    if (err) {
      const e = new Error(`fs rm failed: ${formatSmpErr(err)}`);
      e.smpErr = err;
      throw e;
    }
  }

  async fsMkdir(remote) {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 7, { name: this.normPath(remote) });
    const err = smpErr(rsp);
    if (err) {
      const e = new Error(`fs mkdir failed: ${formatSmpErr(err)}`);
      e.smpErr = err;
      throw e;
    }
  }

  async fsRename(from, to) {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 8, {
      from: this.normPath(from),
      to: this.normPath(to),
    });
    const err = smpErr(rsp);
    if (err) {
      const e = new Error(`fs rename failed: ${formatSmpErr(err)}`);
      e.smpErr = err;
      throw e;
    }
  }

  async fsDownloadWithMeta(remote, onProgress = null, signal = null) {
    const rname = this.normPath(remote);
    const chunks = [];
    let total = null;
    let encoding = null;
    let off = 0;
    const t0 = performance.now();
    const lim = this._effectiveBufSize() < 1200 ? Math.max(64, this._effectiveBufSize() - 64) : 0;
    while (true) {
      if (signal?.aborted) {
        const e = new Error('aborted');
        e.name = 'AbortError';
        throw e;
      }
      const req = lim ? { name: rname, off, max: lim } : { name: rname, off };
      const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 0, req);
      const err = smpErr(rsp);
      if (err) {
        const e = new Error(`fs download failed: ${formatSmpErr(err)}`);
        e.smpErr = err;
        throw e;
      }
      if (off === 0 && typeof rsp.enc === 'string' && rsp.enc) encoding = rsp.enc;
      if (total === null && typeof rsp.len === 'number') total = rsp.len;
      const data = rsp.data instanceof Uint8Array ? rsp.data : new Uint8Array(0);
      chunks.push(data);
      off += data.length;
      if (onProgress) onProgress(off, total ?? off, (performance.now() - t0) / 1000);
      if (data.length === 0 || (total !== null && off >= total)) break;
    }
    const out = new Uint8Array(off);
    let p = 0;
    for (const c of chunks) { out.set(c, p); p += c.length; }
    return { bytes: out, encoding };
  }

  async fsDownload(remote, onProgress = null, signal = null) {
    const { bytes } = await this.fsDownloadWithMeta(remote, onProgress, signal);
    return bytes;
  }

  async fsUpload(remote, bytes, onProgress = null, signal = null) {
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const rname = this.normPath(remote);
    const total = u8.length;
    let off = 0;
    const t0 = performance.now();
    while (true) {
      if (signal?.aborted) {
        const e = new Error('aborted');
        e.name = 'AbortError';
        throw e;
      }
      const overhead = Math.max(100, 64 + rname.length);
      const chunkMax = Math.max(64, this._effectiveBufSize() - overhead);
      const data = u8.subarray(off, Math.min(total, off + chunkMax));
      const req = { name: rname, off, data };
      if (off === 0) req.len = total;
      const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 0, req);
      const err = smpErr(rsp);
      if (err) {
        const e = new Error(`fs upload failed: ${formatSmpErr(err)}`);
        e.smpErr = err;
        throw e;
      }
      off = rsp.off;
      if (onProgress) onProgress(off, total, (performance.now() - t0) / 1000);
      if (off >= total) break;
    }
  }

  async otaStateRead() {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {});
    const err = smpErr(rsp);
    if (err) throw new Error(`image state-read failed: ${formatSmpErr(err)}`);
    return rsp;
  }

  async otaDeltaInfo() {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_IMAGE, 7, {});
    return smpErr(rsp) ? null : rsp;
  }

  async otaUpload(bytes, onProgress = null, signal = null) {
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const total = u8.length;
    const digestBuf = await crypto.subtle.digest('SHA-256', u8);
    const sha = new Uint8Array(digestBuf);
    let off = 0;
    const t0 = performance.now();
    while (off < total) {
      if (signal?.aborted) {
        const e = new Error('aborted');
        e.name = 'AbortError';
        throw e;
      }
      const overhead = off === 0 ? 120 : 100;
      const chunkMax = Math.max(64, this._effectiveBufSize() - overhead);
      const data = u8.subarray(off, Math.min(total, off + chunkMax));
      const req = { off, data };
      if (off === 0) {
        req.len = total;
        req.sha = sha;
        req.image = 0;
      }
      const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_IMAGE, 1, req, 25000);
      const err = smpErr(rsp);
      if (err) throw new Error(`OTA upload failed: ${formatSmpErr(err)}`);
      off = rsp.off;
      if (onProgress) onProgress(off, total, (performance.now() - t0) / 1000);
    }
  }

  async otaArm(hashBytes) {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_IMAGE, 0, { hash: hashBytes, confirm: false });
    const err = smpErr(rsp);
    if (err) throw new Error(`OTA arm failed: ${formatSmpErr(err)}`);
    return rsp;
  }

  async otaConfirm(hashBytes = null) {
    const req = { confirm: true };
    if (hashBytes) req.hash = hashBytes;
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_IMAGE, 0, req);
    const err = smpErr(rsp);
    if (err) throw new Error(`OTA confirm failed: ${formatSmpErr(err)}`);
    return rsp;
  }

  async osReset() {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_OS, 5, {}, 5000);
    const err = smpErr(rsp);
    if (err) throw new Error(`os reset failed: ${formatSmpErr(err)}`);
    return rsp;
  }
}
