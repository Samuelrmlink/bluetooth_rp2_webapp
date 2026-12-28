/**
 * Pure-JS Espressif ROM Bootloader SLIP Framing, Command Encoders,
 * Response Parsers, and RFC 1321 MD5 Digest.
 *
 * Zero DOM/WebSerial dependencies so every protocol primitive is directly unit-tested.
 */

export const SLIP_END = 0xc0;
export const SLIP_ESC = 0xdb;
export const SLIP_ESC_END = 0xdc;
export const SLIP_ESC_ESC = 0xdd;

export const ESP_DIR_REQ = 0x00;
export const ESP_DIR_RESP = 0x01;

export const ESP_CMD = {
  FLASH_BEGIN: 0x02,
  FLASH_DATA: 0x03,
  FLASH_END: 0x04,
  SYNC: 0x08,
  READ_REG: 0x0a,
  SPI_SET_PARAMS: 0x0b,
  SPI_ATTACH: 0x0d,
  CHANGE_BAUDRATE: 0x0f,
  FLASH_DEFL_BEGIN: 0x10,
  FLASH_DEFL_DATA: 0x11,
  FLASH_DEFL_END: 0x12,
  SPI_FLASH_MD5: 0x13,
  GET_SECURITY_INFO: 0x14,
};

export const ESP_CHECKSUM_SEED = 0xef;
export const CHIP_DETECT_MAGIC_REG = 0x40001000;

export const ESP_CHIP_BY_ID = {
  0: 'ESP32',
  2: 'ESP32-S2',
  5: 'ESP32-C3',
  9: 'ESP32-S3',
  12: 'ESP32-C2',
  13: 'ESP32-C6',
  16: 'ESP32-H2',
  18: 'ESP32-P4',
  23: 'ESP32-C5',
};

export const ESP_CHIP_BY_MAGIC = {
  0x00f01d83: 'ESP32',
  0x000007c6: 'ESP32-S2',
  0x6921506f: 'ESP32-C3',
  0x1b31506f: 'ESP32-C3',
  0x00000009: 'ESP32-S3',
  0x2ce0806f: 'ESP32-C6',
  0x1101406f: 'ESP32-C5',
  0x63e1406f: 'ESP32-C5',
  0xd7b73e80: 'ESP32-H2',
};

export const ESP_ROM_ERRORS = {
  0x05: 'Received message is invalid',
  0x06: 'Failed to act on received message',
  0x07: 'Invalid CRC in message',
  0x08: 'Flash write error',
  0x09: 'Flash read error',
  0x0a: 'Flash read length error',
  0x0b: 'Deflate error',
};

export function slipEncode(payload) {
  const src = payload instanceof Uint8Array ? payload : new Uint8Array(payload);
  let extra = 0;
  for (let i = 0; i < src.length; i++) {
    if (src[i] === SLIP_END || src[i] === SLIP_ESC) extra++;
  }
  const out = new Uint8Array(src.length + extra + 2);
  let p = 0;
  out[p++] = SLIP_END;
  for (let i = 0; i < src.length; i++) {
    const b = src[i];
    if (b === SLIP_END) {
      out[p++] = SLIP_ESC;
      out[p++] = SLIP_ESC_END;
    } else if (b === SLIP_ESC) {
      out[p++] = SLIP_ESC;
      out[p++] = SLIP_ESC_ESC;
    } else {
      out[p++] = b;
    }
  }
  out[p++] = SLIP_END;
  return out;
}

export class SlipDecoder {
  constructor(maxFrameBytes = 8192) {
    this.maxFrameBytes = maxFrameBytes;
    this.reset();
  }

  reset() {
    this._inFrame = false;
    this._esc = false;
    this._buf = [];
  }

  /**
   * Feed bytes and return an array of complete decoded Uint8Array frames.
   */
  feed(chunk) {
    const u8 = chunk instanceof Uint8Array ? chunk : new Uint8Array(chunk);
    const frames = [];
    for (let i = 0; i < u8.length; i++) {
      const b = u8[i];
      if (b === SLIP_END) {
        if (this._inFrame && this._buf.length > 0) {
          frames.push(new Uint8Array(this._buf));
        }
        this._buf = [];
        this._esc = false;
        this._inFrame = true;
        continue;
      }
      if (!this._inFrame) continue;
      if (this._esc) {
        this._esc = false;
        if (b === SLIP_ESC_END) this._buf.push(SLIP_END);
        else if (b === SLIP_ESC_ESC) this._buf.push(SLIP_ESC);
        else {
          this._buf = [];
          this._inFrame = false;
        }
      } else if (b === SLIP_ESC) {
        this._esc = true;
      } else {
        this._buf.push(b);
      }
      if (this._buf.length > this.maxFrameBytes) {
        this._buf = [];
        this._inFrame = false;
        this._esc = false;
      }
    }
    return frames;
  }
}

export function espChecksum(data) {
  const u8 = data instanceof Uint8Array ? data : new Uint8Array(data);
  let chk = ESP_CHECKSUM_SEED;
  for (let i = 0; i < u8.length; i++) chk ^= u8[i];
  return chk >>> 0;
}

export function buildEspCommand(op, payload = new Uint8Array(0), checksum = 0) {
  const body = payload instanceof Uint8Array ? payload : new Uint8Array(payload);
  const raw = new Uint8Array(8 + body.length);
  const dv = new DataView(raw.buffer);
  raw[0] = ESP_DIR_REQ;
  raw[1] = op & 0xff;
  dv.setUint16(2, body.length, true);
  dv.setUint32(4, checksum >>> 0, true);
  raw.set(body, 8);
  return slipEncode(raw);
}

export function cmdSync() {
  const payload = new Uint8Array(36);
  payload[0] = 0x07;
  payload[1] = 0x07;
  payload[2] = 0x12;
  payload[3] = 0x20;
  payload.fill(0x55, 4);
  return buildEspCommand(ESP_CMD.SYNC, payload, 0);
}

export function cmdReadReg(addr) {
  const payload = new Uint8Array(4);
  new DataView(payload.buffer).setUint32(0, addr >>> 0, true);
  return buildEspCommand(ESP_CMD.READ_REG, payload, 0);
}

export function cmdGetSecurityInfo() {
  return buildEspCommand(ESP_CMD.GET_SECURITY_INFO, new Uint8Array(0), 0);
}

export function cmdSpiAttach(config = 0) {
  const payload = new Uint8Array(8);
  new DataView(payload.buffer).setUint32(0, config >>> 0, true);
  return buildEspCommand(ESP_CMD.SPI_ATTACH, payload, 0);
}

export function cmdSpiSetParams({
  id = 0,
  totalSize = 4 * 1024 * 1024,
  blockSize = 64 * 1024,
  sectorSize = 4096,
  pageSize = 256,
  statusMask = 0xffff,
} = {}) {
  const payload = new Uint8Array(24);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, id >>> 0, true);
  dv.setUint32(4, totalSize >>> 0, true);
  dv.setUint32(8, blockSize >>> 0, true);
  dv.setUint32(12, sectorSize >>> 0, true);
  dv.setUint32(16, pageSize >>> 0, true);
  dv.setUint32(20, statusMask >>> 0, true);
  return buildEspCommand(ESP_CMD.SPI_SET_PARAMS, payload, 0);
}

export function cmdChangeBaud(newBaud, oldBaud = 0) {
  const payload = new Uint8Array(8);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, newBaud >>> 0, true);
  dv.setUint32(4, oldBaud >>> 0, true);
  return buildEspCommand(ESP_CMD.CHANGE_BAUDRATE, payload, 0);
}

export function cmdFlashBegin(eraseSize, numBlocks, blockSize, offset, encrypted = 0) {
  const payload = new Uint8Array(20);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, eraseSize >>> 0, true);
  dv.setUint32(4, numBlocks >>> 0, true);
  dv.setUint32(8, blockSize >>> 0, true);
  dv.setUint32(12, offset >>> 0, true);
  dv.setUint32(16, encrypted >>> 0, true);
  return buildEspCommand(ESP_CMD.FLASH_BEGIN, payload, 0);
}

export function cmdFlashData(data, seq, blockSize) {
  const src = data instanceof Uint8Array ? data : new Uint8Array(data);
  const sendLen = blockSize && blockSize > src.length ? blockSize : src.length;
  const payload = new Uint8Array(16 + sendLen);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, sendLen >>> 0, true);
  dv.setUint32(4, seq >>> 0, true);
  dv.setUint32(8, 0, true);
  dv.setUint32(12, 0, true);
  payload.fill(0xff, 16);
  payload.set(src, 16);
  const chk = espChecksum(payload.subarray(16));
  return buildEspCommand(ESP_CMD.FLASH_DATA, payload, chk);
}

export function cmdFlashEnd(stayInLoader = 1) {
  const payload = new Uint8Array(4);
  new DataView(payload.buffer).setUint32(0, stayInLoader ? 1 : 0, true);
  return buildEspCommand(ESP_CMD.FLASH_END, payload, 0);
}

export function cmdFlashDeflBegin(uncompressedSize, numBlocks, blockSize, offset, encrypted = 0) {
  const payload = new Uint8Array(20);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, uncompressedSize >>> 0, true);
  dv.setUint32(4, numBlocks >>> 0, true);
  dv.setUint32(8, blockSize >>> 0, true);
  dv.setUint32(12, offset >>> 0, true);
  dv.setUint32(16, encrypted >>> 0, true);
  return buildEspCommand(ESP_CMD.FLASH_DEFL_BEGIN, payload, 0);
}

export function cmdFlashDeflData(compressedChunk, seq) {
  const src = compressedChunk instanceof Uint8Array ? compressedChunk : new Uint8Array(compressedChunk);
  const payload = new Uint8Array(16 + src.length);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, src.length >>> 0, true);
  dv.setUint32(4, seq >>> 0, true);
  dv.setUint32(8, 0, true);
  dv.setUint32(12, 0, true);
  payload.set(src, 16);
  const chk = espChecksum(src);
  return buildEspCommand(ESP_CMD.FLASH_DEFL_DATA, payload, chk);
}

export function cmdFlashDeflEnd(stayInLoader = 1) {
  const payload = new Uint8Array(4);
  new DataView(payload.buffer).setUint32(0, stayInLoader ? 1 : 0, true);
  return buildEspCommand(ESP_CMD.FLASH_DEFL_END, payload, 0);
}

export function cmdSpiFlashMd5(offset, size) {
  const payload = new Uint8Array(16);
  const dv = new DataView(payload.buffer);
  dv.setUint32(0, offset >>> 0, true);
  dv.setUint32(4, size >>> 0, true);
  return buildEspCommand(ESP_CMD.SPI_FLASH_MD5, payload, 0);
}

export function parseEspResponse(frame) {
  const u8 = frame instanceof Uint8Array ? frame : new Uint8Array(frame);
  if (u8.length < 10 || u8[0] !== ESP_DIR_RESP) return null;
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const op = u8[1];
  const size = dv.getUint16(2, true);
  const value = dv.getUint32(4, true);
  if (size < 2 || 8 + size > u8.length) return null;
  const body = u8.subarray(8, 8 + size);

  // ROM bootloaders append a 4-byte status tail [status, err, 0, 0]; stub appends 2 bytes [status, err].
  const statusLen = (size === 2 || size === 18 || size === 34) ? 2 : (size >= 4 ? 4 : 2);
  const bodyLen = size - statusLen;
  const status = body[bodyLen];
  const err = body[bodyLen + 1];

  return {
    op,
    size,
    value,
    status,
    err,
    errText: status ? (ESP_ROM_ERRORS[err] || `ROM error 0x${err.toString(16)}`) : '',
    data: body.subarray(0, bodyLen),
  };
}

/**
 * Parse SPI_FLASH_MD5 response data into lowercase 32-char hex string.
 * ROM returns 32 ASCII hex bytes; stub returns 16 raw bytes.
 */
export function parseMd5Response(resp) {
  if (!resp || !resp.data) return null;
  if (resp.data.length === 32) {
    let hex = '';
    for (let i = 0; i < 32; i++) hex += String.fromCharCode(resp.data[i]);
    if (/^[0-9a-fA-F]{32}$/.test(hex)) return hex.toLowerCase();
  }
  if (resp.data.length === 16) {
    return Array.from(resp.data, (b) => b.toString(16).padStart(2, '0')).join('');
  }
  return null;
}

export function parseSecurityInfoChipId(resp) {
  if (!resp || !resp.data || resp.data.length < 16) return null;
  const dv = new DataView(resp.data.buffer, resp.data.byteOffset, resp.data.byteLength);
  return dv.getUint32(12, true);
}

// ---- Pure-JS RFC 1321 MD5 (for SPI_FLASH_MD5 verification) ----

const MD5_S = [
  7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
  5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
];

const MD5_K = new Uint32Array(64);
for (let i = 0; i < 64; i++) {
  MD5_K[i] = Math.floor(Math.abs(Math.sin(i + 1)) * 0x100000000) >>> 0;
}

export function md5Hex(input) {
  const src = input instanceof Uint8Array
    ? input
    : (typeof input === 'string' ? new TextEncoder().encode(input) : new Uint8Array(input));
  const bitLen = src.length * 8;
  const padLen = ((56 - ((src.length + 1) % 64)) + 64) % 64;
  const buf = new Uint8Array(src.length + 1 + padLen + 8);
  buf.set(src, 0);
  buf[src.length] = 0x80;
  const dv = new DataView(buf.buffer);
  dv.setUint32(buf.length - 8, bitLen >>> 0, true);
  dv.setUint32(buf.length - 4, Math.floor(bitLen / 0x100000000) >>> 0, true);

  let a0 = 0x67452301;
  let b0 = 0xefcdab89;
  let c0 = 0x98badcfe;
  let d0 = 0x10325476;
  const M = new Uint32Array(16);

  for (let off = 0; off < buf.length; off += 64) {
    for (let j = 0; j < 16; j++) M[j] = dv.getUint32(off + j * 4, true);
    let A = a0, B = b0, C = c0, D = d0;
    for (let i = 0; i < 64; i++) {
      let F, g;
      if (i < 16) {
        F = (B & C) | (~B & D);
        g = i;
      } else if (i < 32) {
        F = (D & B) | (~D & C);
        g = (5 * i + 1) & 15;
      } else if (i < 48) {
        F = B ^ C ^ D;
        g = (3 * i + 5) & 15;
      } else {
        F = C ^ (B | ~D);
        g = (7 * i) & 15;
      }
      const sum = (A + F + MD5_K[i] + M[g]) >>> 0;
      const rot = ((sum << MD5_S[i]) | (sum >>> (32 - MD5_S[i]))) >>> 0;
      A = D;
      D = C;
      C = B;
      B = (B + rot) >>> 0;
    }
    a0 = (a0 + A) >>> 0;
    b0 = (b0 + B) >>> 0;
    c0 = (c0 + C) >>> 0;
    d0 = (d0 + D) >>> 0;
  }

  const out = new Uint8Array(16);
  const odv = new DataView(out.buffer);
  odv.setUint32(0, a0, true);
  odv.setUint32(4, b0, true);
  odv.setUint32(8, c0, true);
  odv.setUint32(12, d0, true);
  return Array.from(out, (b) => b.toString(16).padStart(2, '0')).join('');
}
