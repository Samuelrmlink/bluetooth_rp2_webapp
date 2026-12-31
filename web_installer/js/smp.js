/**
 * Transport-agnostic MCUmgr SMP v2 client, MCUboot v1 envelope codec,
 * and JSON-RPC (`smp.call`) adapter for BTGW Web Installer.
 *
 * Mirrors web/js/smp.js and tools/ota_delta.py MCUboot envelope framing so
 * `.ota.tar` and `.ota.mcuboot.bin` packages can be uploaded over WebSerial,
 * WebBluetooth NUS, or WebSocket Pipe using standard MCUmgr `img.upload` +
 * `os.reset`.
 */
import { cborEncode, cborDecode, hexOf } from './cbor.js';

export const SMP_OP_READ      = 0;
export const SMP_OP_READ_RSP  = 1;
export const SMP_OP_WRITE     = 2;
export const SMP_OP_WRITE_RSP = 3;

export const SMP_GROUP_OS    = 0;
export const SMP_GROUP_IMAGE = 1;
export const SMP_GROUP_FS    = 8;

export const MCUBOOT_MAGIC          = 0x96f3b83d;
export const MCUBOOT_HDR_SIZE       = 32;
export const MCUBOOT_TLV_INFO_MAGIC = 0x6907;
export const MCUBOOT_TLV_SHA256     = 0x0010;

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

// ---- MCUboot v1 Outer Envelope (matches tools/ota_delta.py & src/ota/img_mgmt.c) ----

export function isMcubootEnvelope(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (u8.length < MCUBOOT_HDR_SIZE) return false;
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  return dv.getUint32(0, true) === MCUBOOT_MAGIC;
}

export function parseVersionTuple(version = '0.0.0') {
  let s = String(version ?? '').trim();
  if (s.startsWith('v') || s.startsWith('V')) s = s.slice(1).trim();
  if (!s || !/^\d+(?:\.\d+){0,3}$/.test(s)) {
    throw new Error(`Invalid MCUboot version string: "${version}"`);
  }
  const nums = s.split('.').map((x) => Number(x));
  const maj = nums[0] ?? 0;
  const min = nums[1] ?? 0;
  const rev = nums[2] ?? 0;
  const build = nums[3] ?? 0;
  if (maj < 0 || maj > 0xff) throw new Error(`Version major ${maj} out of u8 range`);
  if (min < 0 || min > 0xff) throw new Error(`Version minor ${min} out of u8 range`);
  if (rev < 0 || rev > 0xffff) throw new Error(`Version rev ${rev} out of u16 range`);
  if (build < 0 || build > 0xffffffff) throw new Error(`Version build ${build} out of u32 range`);
  return [maj, min, rev, build];
}

/**
 * Wrap `payload` (e.g. a raw `.ota.tar`) in a standard MCUboot v1 envelope:
 *   32-byte header (magic 0x96f3b83d, hdr_size=32, img_size=payload.length)
 *   || payload
 *   || IMAGE_TLV_INFO_MAGIC (0x6907, total=40)
 *   || IMAGE_TLV_SHA256 (0x0010, len=32, SHA-256(header || payload))
 */
export async function wrapMcubootEnvelope(payload, version = '0.0.0') {
  const data = payload instanceof Uint8Array ? payload : new Uint8Array(payload);
  const [maj, min, rev, build] = parseVersionTuple(version);

  const body = new Uint8Array(MCUBOOT_HDR_SIZE + data.length);
  const dv = new DataView(body.buffer);
  dv.setUint32(0, MCUBOOT_MAGIC, true);
  dv.setUint32(4, 0, true);                 // ih_load_addr
  dv.setUint16(8, MCUBOOT_HDR_SIZE, true);  // ih_hdr_size
  dv.setUint16(10, 0, true);                // ih_protect_tlv_size
  dv.setUint32(12, data.length >>> 0, true); // ih_img_size
  dv.setUint32(16, 0, true);                // ih_flags
  body[20] = maj & 0xff;
  body[21] = min & 0xff;
  dv.setUint16(22, rev & 0xffff, true);
  dv.setUint32(24, build >>> 0, true);
  dv.setUint32(28, 0, true);                // _pad1
  body.set(data, MCUBOOT_HDR_SIZE);

  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', body));

  const out = new Uint8Array(body.length + 40);
  out.set(body, 0);
  const tdv = new DataView(out.buffer, body.length, 40);
  tdv.setUint16(0, MCUBOOT_TLV_INFO_MAGIC, true);
  tdv.setUint16(2, 40, true);
  tdv.setUint16(4, MCUBOOT_TLV_SHA256, true);
  tdv.setUint16(6, 32, true);
  out.set(digest, body.length + 8);
  return out;
}

/**
 * Unwrap and cryptographically verify an MCUboot v1 envelope (`IMAGE_TLV_SHA256`).
 */
export async function unwrapMcubootEnvelope(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (u8.length < MCUBOOT_HDR_SIZE) {
    throw new Error('Buffer too short for MCUboot header');
  }
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const magic = dv.getUint32(0, true);
  const hdrSize = dv.getUint16(8, true);
  const protTlvSize = dv.getUint16(10, true);
  const imgSize = dv.getUint32(12, true);
  const flags = dv.getUint32(16, true);
  const maj = u8[20];
  const min = u8[21];
  const rev = dv.getUint16(22, true);
  const build = dv.getUint32(24, true);

  if (magic !== MCUBOOT_MAGIC || hdrSize < MCUBOOT_HDR_SIZE) {
    throw new Error('Not a valid MCUboot v1 envelope');
  }
  const tlvOff = hdrSize + imgSize + protTlvSize;
  if (tlvOff + 4 > u8.length) {
    throw new Error('Truncated MCUboot envelope (missing TLV trailer)');
  }
  const tlvMagic = dv.getUint16(tlvOff, true);
  const tlvTotal = dv.getUint16(tlvOff + 2, true);
  if (tlvMagic !== MCUBOOT_TLV_INFO_MAGIC || tlvTotal < 4 || tlvOff + tlvTotal > u8.length) {
    throw new Error('Invalid MCUboot TLV info header');
  }

  let pos = tlvOff + 4;
  const end = tlvOff + tlvTotal;
  let tlvSha = null;
  while (pos + 4 <= end) {
    const tt = dv.getUint16(pos, true);
    const tl = dv.getUint16(pos + 2, true);
    pos += 4;
    if (pos + tl > end) break;
    if (tt === MCUBOOT_TLV_SHA256 && tl === 32) {
      tlvSha = u8.slice(pos, pos + 32);
      break;
    }
    pos += tl;
  }
  if (!tlvSha) {
    throw new Error('MCUboot envelope missing IMAGE_TLV_SHA256');
  }

  const calc = new Uint8Array(await crypto.subtle.digest('SHA-256', u8.subarray(0, tlvOff)));
  for (let i = 0; i < 32; i++) {
    if (calc[i] !== tlvSha[i]) {
      throw new Error('MCUboot envelope IMAGE_TLV_SHA256 mismatch');
    }
  }

  const version = build ? `${maj}.${min}.${rev}.${build}` : `${maj}.${min}.${rev}`;
  return {
    payload: u8.slice(hdrSize, hdrSize + imgSize),
    version,
    versionTuple: [maj, min, rev, build],
    sha256: tlvSha,
    sha256Hex: hexOf(tlvSha),
    hdrSize,
    imgSize,
    flags,
    envelopeSize: u8.length,
  };
}

// ---- Firmware Header Inspector ----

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
  if (u8.length >= 32 && dv.getUint32(0, true) === MCUBOOT_MAGIC) {
    const hdrSize = dv.getUint16(8, true);
    const imgSize = dv.getUint32(12, true);
    const maj = u8[20];
    const mn = u8[21];
    const rev = dv.getUint16(22, true);
    const isDelta = u8.length >= hdrSize + 4 &&
      u8[hdrSize] === 0x42 && u8[hdrSize + 1] === 0x54 &&
      u8[hdrSize + 2] === 0x47 && u8[hdrSize + 3] === 0x44;
    const isOtaTar = u8.length >= hdrSize + 263 &&
      u8[hdrSize + 257] === 0x75 && u8[hdrSize + 258] === 0x73 &&
      u8[hdrSize + 259] === 0x74 && u8[hdrSize + 260] === 0x61 &&
      u8[hdrSize + 261] === 0x72;
    return {
      format: isOtaTar
        ? 'MCUboot + BTGW-OTA v1 (.ota.tar)'
        : isDelta
          ? 'MCUboot + BTGD Delta'
          : 'MCUboot Full Image',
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
  if (rp2350Ver) return { format: 'RP2350 Firmware Image', version: rp2350Ver, size: u8.length };
  const rp2040Ver = extractRp2040Version(u8, dv);
  if (rp2040Ver) return { format: 'RP2040 Firmware Image', version: rp2040Ver, size: u8.length };
  return { format: 'Raw / Legacy Signed Image', version: '—', size: u8.length };
}

// ---- Adapters ----

/**
 * SMP frame adapter tunneling raw SMP v2 frames over BTGW JSON-RPC `smp.call`
 * on a `LineRpcClient`, `SerialRpcTransport`, `BleNusRpcTransport`, or `HttpWsTransport`.
 *
 * Firmware (`src/ota/ota_ops.c`, `esp32c5/main/http_api.c`) uses `{ frame: b64 } -> { frame: b64 }`;
 * replies carrying either `{ frame }` or `{ data }` are accepted seamlessly.
 */
export class RpcSmpAdapter {
  constructor(rpcOrTransport, { maxFrameSize = null, field = 'frame' } = {}) {
    this.client = rpcOrTransport;
    this.field = field;
    if (Number(maxFrameSize) > 0) {
      this.maxFrameSize = Number(maxFrameSize);
    } else if (rpcOrTransport?.kind === 'ble') {
      this.maxFrameSize = 360;
    } else if (rpcOrTransport?.kind === 'serial') {
      this.maxFrameSize = 640;
    } else {
      this.maxFrameSize = 1400;
    }
  }

  get connected() {
    if (!this.client) return false;
    if (typeof this.client.connected === 'boolean') return this.client.connected;
    return true;
  }

  async exchange(frameBytes, timeoutMs = 20000) {
    if (!this.connected) throw new Error('RPC transport not connected');
    const b64 = bytesToBase64(frameBytes);
    const params = { [this.field]: b64 };
    let res;
    if (typeof this.client.callRetryBusy === 'function') {
      res = await this.client.callRetryBusy('smp.call', params, { timeoutMs });
    } else if (typeof this.client.call === 'function') {
      res = await this.client.call('smp.call', params, { timeoutMs });
    } else if (typeof this.client.wsCall === 'function') {
      res = await this.client.wsCall('smp.call', params, timeoutMs);
    } else {
      throw new Error('RpcSmpAdapter target has no call() method');
    }
    const replyB64 = typeof res?.frame === 'string'
      ? res.frame
      : (typeof res?.data === 'string' ? res.data : null);
    if (replyB64 == null) {
      throw new Error('smp.call reply missing frame/data');
    }
    return base64ToBytes(replyB64);
  }
}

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
    const replyB64 = typeof res?.frame === 'string'
      ? res.frame
      : (typeof res?.data === 'string' ? res.data : null);
    if (replyB64 == null) {
      throw new Error('smp.call reply missing frame');
    }
    return base64ToBytes(replyB64);
  }
}

// ---- MCUmgr SMP v2 Client ----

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
      if (typeof rsp.off !== 'number' || rsp.off <= off) {
        throw new Error(`OTA upload stalled at offset ${off}`);
      }
      off = rsp.off;
      if (onProgress) onProgress(off, total, (performance.now() - t0) / 1000);
    }
    return { total, sha };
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
