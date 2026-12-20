/**
 * Unified Web Serial (USB CDC-ACM / UART) transport for BTGW devices.
 *
 * Multiplexes three line-delimited protocols on a single serial byte stream:
 *   1. 0x06 0x09 <base64>\n (start) & 0x04 0x14 <base64>\n (continuation)
 *      -> Zephyr MCUmgr serial framing with CRC-16/XMODEM over SMP frame bytes
 *   2. {...}\n (after optional leading whitespace)
 *      -> BTGW JSON-RPC requests, replies, and async events (including {"evt":"log",...})
 *   3. Anything else
 *      -> Raw console logs / interactive CLI output (forwarded to onRawLog)
 *
 * Opens the port with DTR=true, RTS=false so ESP32 USB-Serial/JTAG and RP2
 * TinyUSB CDC detect host connection without triggering ESP32 auto-reset.
 */
import { SmpClient, bytesToBase64, base64ToBytes } from './smp.js';

export const SMP_SERIAL_START_0 = 0x06;
export const SMP_SERIAL_START_1 = 0x09;
export const SMP_SERIAL_CONT_0  = 0x04;
export const SMP_SERIAL_CONT_1  = 0x14;
export const SMP_SERIAL_LINE_RAW_MAX = 90; // 90 raw -> 120 b64 + 2 hdr + 1 '\n' = 123 <= 127 B/line

const KNOWN_USB_FILTERS = [
  { usbVendorId: 0x303a }, // Espressif USB-Serial/JTAG & TinyUSB
  { usbVendorId: 0x2e8a }, // Raspberry Pi Pico / RP2040 / RP2350
  { usbVendorId: 0x10c4 }, // Silicon Labs CP210x
  { usbVendorId: 0x1a86 }, // WCH CH340 / CH343
  { usbVendorId: 0x0403 }, // FTDI
];

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

export function isWebSerialSupported() {
  return !!(typeof globalThis.navigator !== 'undefined' &&
    globalThis.navigator.serial &&
    typeof globalThis.navigator.serial.requestPort === 'function');
}

/**
 * CRC-16/XMODEM (ITU-T, poly 0x1021, init 0x0000, no reflection, no final XOR).
 * Standard check vector: "123456789" -> 0x31C3.
 */
export function crc16Xmodem(data) {
  const u8 = data instanceof Uint8Array
    ? data
    : (typeof data === 'string' ? textEnc.encode(data) : new Uint8Array(data));
  let crc = 0x0000;
  for (let i = 0; i < u8.length; i++) {
    crc ^= (u8[i] << 8);
    for (let b = 0; b < 8; b++) {
      if (crc & 0x8000) crc = ((crc << 1) ^ 0x1021) & 0xffff;
      else crc = (crc << 1) & 0xffff;
    }
  }
  return crc;
}

/**
 * Encode one raw MCUmgr SMP frame into 1+ standard MCUmgr serial lines.
 * Wire payload: [be16(frame.length + 2)][frame][be16(crc16_xmodem(frame))].
 * Each returned Uint8Array ends with '\n' and is <= 123 bytes (<= 127 B limit).
 */
export function encodeSmpSerialLines(frame) {
  const u8 = frame instanceof Uint8Array ? frame : new Uint8Array(frame);
  if (u8.length < 8) throw new Error(`SMP frame too short (${u8.length} B)`);
  const total = u8.length + 2;
  const crc = crc16Xmodem(u8);
  const wire = new Uint8Array(2 + u8.length + 2);
  wire[0] = (total >>> 8) & 0xff;
  wire[1] = total & 0xff;
  wire.set(u8, 2);
  wire[2 + u8.length] = (crc >>> 8) & 0xff;
  wire[2 + u8.length + 1] = crc & 0xff;

  const lines = [];
  for (let off = 0, first = true; off < wire.length; off += SMP_SERIAL_LINE_RAW_MAX, first = false) {
    const slice = wire.subarray(off, Math.min(wire.length, off + SMP_SERIAL_LINE_RAW_MAX));
    const b64 = bytesToBase64(slice);
    const line = new Uint8Array(2 + b64.length + 1);
    line[0] = first ? SMP_SERIAL_START_0 : SMP_SERIAL_CONT_0;
    line[1] = first ? SMP_SERIAL_START_1 : SMP_SERIAL_CONT_1;
    for (let i = 0; i < b64.length; i++) line[2 + i] = b64.charCodeAt(i);
    line[2 + b64.length] = 0x0a;
    lines.push(line);
  }
  return lines;
}

function toLineBytes(line) {
  if (line instanceof Uint8Array) return line;
  if (typeof line === 'string') {
    const out = new Uint8Array(line.length);
    for (let i = 0; i < line.length; i++) out[i] = line.charCodeAt(i) & 0xff;
    return out;
  }
  return new Uint8Array(line);
}

/**
 * MCUmgr serial framing adapter implementing SmpClient's exchange(frame, timeoutMs).
 */
export class SerialSmpAdapter {
  constructor(transport, { maxFrameSize = 1600 } = {}) {
    this._transport = transport;
    this.maxFrameSize = Number(maxFrameSize) > 0 ? Number(maxFrameSize) : 1600;
    this._rxChunks = [];
    this._rxLen = 0;
    this._rxExpected = 0;
    this._rxActive = false;
    this._pending = null;
    this.onRxError = null;
  }

  get connected() {
    if (typeof this._transport === 'function') return true;
    return !!(this._transport && this._transport.connected);
  }

  resetRx() {
    this._rxChunks = [];
    this._rxLen = 0;
    this._rxExpected = 0;
    this._rxActive = false;
  }

  abortPending(err) {
    this.resetRx();
    if (this._pending) {
      const pend = this._pending;
      this._pending = null;
      clearTimeout(pend.timer);
      pend.reject(err instanceof Error ? err : new Error(String(err)));
    }
  }

  /**
   * Feed one '\n'-stripped line (with 2-byte 0x06 0x09 or 0x04 0x14 prefix).
   * Returns:
   *   { status: 'ignore' }               - not an SMP serial line
   *   { status: 'more' }                 - valid chunk accepted, awaiting more
   *   { status: 'err', reason }          - malformed framing, overflow, or CRC mismatch
   *   { status: 'done', frame }          - complete CRC-verified SMP frame
   */
  feedLine(line) {
    let rawLine = toLineBytes(line);
    let end = rawLine.length;
    while (end > 2 && (rawLine[end - 1] === 0x0d || rawLine[end - 1] === 0x0a)) end--;
    if (end !== rawLine.length) rawLine = rawLine.subarray(0, end);
    if (rawLine.length < 2) return { status: 'ignore' };

    const isStart = rawLine[0] === SMP_SERIAL_START_0 && rawLine[1] === SMP_SERIAL_START_1;
    const isCont  = rawLine[0] === SMP_SERIAL_CONT_0 && rawLine[1] === SMP_SERIAL_CONT_1;
    if (!isStart && !isCont) return { status: 'ignore' };

    if (isStart) {
      this.resetRx();
      this._rxActive = true;
    } else if (!this._rxActive) {
      return { status: 'err', reason: 'stray continuation' };
    }

    const b64Bytes = rawLine.subarray(2);
    if (b64Bytes.length === 0) {
      this.resetRx();
      return { status: 'err', reason: 'empty base64' };
    }
    let b64 = '';
    for (let i = 0; i < b64Bytes.length; i++) b64 += String.fromCharCode(b64Bytes[i]);
    if (!/^[A-Za-z0-9+/]+={0,2}$/.test(b64) || (b64.length % 4) === 1) {
      this.resetRx();
      return { status: 'err', reason: 'invalid base64' };
    }

    let dec;
    try {
      dec = base64ToBytes(b64);
    } catch {
      this.resetRx();
      return { status: 'err', reason: 'base64 decode failed' };
    }
    if (dec.length === 0) {
      this.resetRx();
      return { status: 'err', reason: 'empty decode' };
    }

    this._rxChunks.push(dec);
    this._rxLen += dec.length;

    if (this._rxExpected === 0 && this._rxLen >= 2) {
      const first2 = this._rxChunks[0].length >= 2
        ? this._rxChunks[0]
        : new Uint8Array([this._rxChunks[0][0], this._rxChunks[1][0]]);
      const total = (first2[0] << 8) | first2[1];
      if (total < 10 || total > 4098) {
        this.resetRx();
        return { status: 'err', reason: `invalid packet length ${total}` };
      }
      this._rxExpected = 2 + total;
    }

    if (this._rxExpected === 0 || this._rxLen < this._rxExpected) {
      return { status: 'more' };
    }

    if (this._rxLen > this._rxExpected) {
      this.resetRx();
      return { status: 'err', reason: `length overflow (${this._rxLen} > ${this._rxExpected})` };
    }

    const full = new Uint8Array(this._rxExpected);
    let p = 0;
    for (const c of this._rxChunks) { full.set(c, p); p += c.length; }
    const flen = this._rxExpected - 4;
    const frame = full.slice(2, 2 + flen);
    const gotCrc = (full[this._rxExpected - 2] << 8) | full[this._rxExpected - 1];
    const wantCrc = crc16Xmodem(frame);
    this.resetRx();

    if (gotCrc !== wantCrc) {
      if (this.onRxError) this.onRxError(`CRC mismatch: got 0x${gotCrc.toString(16)}, want 0x${wantCrc.toString(16)}`);
      return { status: 'err', reason: 'crc mismatch' };
    }

    if (this._pending) {
      const pend = this._pending;
      this._pending = null;
      clearTimeout(pend.timer);
      pend.resolve(frame);
    }
    return { status: 'done', frame };
  }

  async _writeRaw(bytes) {
    if (typeof this._transport === 'function') {
      await this._transport(bytes);
    } else if (this._transport && typeof this._transport.writeRaw === 'function') {
      await this._transport.writeRaw(bytes);
    } else {
      throw new Error('Serial transport has no writeRaw');
    }
  }

  async exchange(frame, timeoutMs = 20000) {
    if (!this.connected) throw new Error('Serial SMP not connected');
    const lines = encodeSmpSerialLines(frame);
    const totalLen = lines.reduce((n, l) => n + l.length, 0);
    const blob = new Uint8Array(totalLen);
    let off = 0;
    for (const l of lines) { blob.set(l, off); off += l.length; }

    this.resetRx();
    let timer = null;
    const rspPromise = new Promise((resolve, reject) => {
      timer = setTimeout(() => {
        this._pending = null;
        const group = (frame[4] << 8) | frame[5];
        const id = frame[7];
        reject(new Error(`Serial SMP timeout (group=${group}, id=${id})`));
      }, timeoutMs);
      this._pending = { resolve, reject, timer };
    });

    try {
      await this._writeRaw(blob);
    } catch (e) {
      clearTimeout(timer);
      this._pending = null;
      throw e;
    }
    return rspPromise;
  }
}

export class BTGWSerial {
  constructor() {
    this.port = null;
    this.baudRate = 115200;
    this._connected = false;
    this._closing = false;
    this._reader = null;
    this._readLoopPromise = null;
    this._writeQueue = Promise.resolve();
    this._rxBuf = new Uint8Array(0);
    this._onPortDisconnectBound = () => this._handleDisconnect();

    this.smpAdapter = new SerialSmpAdapter(this, { maxFrameSize: 1600 });
    this.smp = new SmpClient(this.smpAdapter, { bufSize: 1600 });

    this.onLine = null;
    this.onRawLog = null;
    this.onDisconnect = null;
    this.onStatus = null;
    this.onLog = null;
  }

  get connected() {
    return !!(this.port && this._connected);
  }

  get name() {
    if (!this.port) return '';
    try {
      const info = typeof this.port.getInfo === 'function' ? this.port.getInfo() : null;
      if (info && info.usbVendorId != null) {
        const vid = info.usbVendorId.toString(16).padStart(4, '0').toUpperCase();
        const pid = (info.usbProductId ?? 0).toString(16).padStart(4, '0').toUpperCase();
        return `USB Serial (${vid}:${pid})`;
      }
    } catch {}
    return `Serial (${this.baudRate})`;
  }

  _log(dir, text) {
    if (this.onLog) this.onLog(dir, text);
  }

  _setStatus(stage, label) {
    if (this.onStatus) {
      try { this.onStatus(stage, label); } catch {}
    }
  }

  async connect({ baudRate = 115200, filterKnown = true, port = null } = {}) {
    if (this.connected) await this.disconnect();
    if (!port) {
      if (!isWebSerialSupported()) {
        throw new Error('Web Serial is not available in this browser. Use Chrome, Edge, or Brave on localhost or HTTPS.');
      }
      const opts = filterKnown ? { filters: KNOWN_USB_FILTERS } : {};
      port = await globalThis.navigator.serial.requestPort(opts);
    }

    this._setStatus('connecting', 'Opening Serial…');
    this.baudRate = Number(baudRate) || 115200;
    await port.open({ baudRate: this.baudRate });

    // Signal host connection to ESP32 USB-Serial/JTAG and RP2 TinyUSB CDC
    // without asserting RTS (which triggers ESP32 DevKit auto-reset).
    if (typeof port.setSignals === 'function') {
      try {
        await port.setSignals({ dataTerminalReady: true, requestToSend: false });
      } catch {}
    }

    this.port = port;
    this._connected = true;
    this._closing = false;
    this._rxBuf = new Uint8Array(0);
    this.smpAdapter.resetRx();

    if (typeof port.addEventListener === 'function') {
      port.addEventListener('disconnect', this._onPortDisconnectBound);
    }

    this._readLoopPromise = this._readLoop();
    this._setStatus('connected', 'Connected (Serial)');
    this._log('sys', `Connected to ${this.name} @ ${this.baudRate} baud`);
  }

  async _readLoop() {
    const port = this.port;
    if (!port || !port.readable) return;
    try {
      this._reader = port.readable.getReader();
      while (this._connected && !this._closing) {
        const { value, done } = await this._reader.read();
        if (done) break;
        if (value && value.length) this._feedBytes(value);
      }
    } catch (e) {
      if (!this._closing) {
        this._log('sys', `Serial read ended: ${e?.message || e}`);
      }
    } finally {
      try { this._reader?.releaseLock(); } catch {}
      this._reader = null;
      if (!this._closing) this._handleDisconnect();
    }
  }

  _feedBytes(chunk) {
    const u8 = chunk instanceof Uint8Array ? chunk : new Uint8Array(chunk);
    const merged = new Uint8Array(this._rxBuf.length + u8.length);
    merged.set(this._rxBuf, 0);
    merged.set(u8, this._rxBuf.length);

    let start = 0;
    for (let i = 0; i < merged.length; i++) {
      if (merged[i] === 0x0a) {
        let end = i;
        if (end > start && merged[end - 1] === 0x0d) end--;
        const line = merged.subarray(start, end);
        if (line.length > 0) this._dispatchLine(line);
        start = i + 1;
      }
    }
    this._rxBuf = start < merged.length ? merged.slice(start) : new Uint8Array(0);
    // Cap unbounded partial line garbage (e.g., baud mismatch) to 16 KB.
    if (this._rxBuf.length > 16384) this._rxBuf = new Uint8Array(0);
  }

  _dispatchLine(lineBytes) {
    if (!lineBytes || lineBytes.length === 0) return;

    // 1. MCUmgr serial framing: 0x06 0x09 (start) or 0x04 0x14 (continuation)
    if (lineBytes.length >= 2 &&
        ((lineBytes[0] === SMP_SERIAL_START_0 && lineBytes[1] === SMP_SERIAL_START_1) ||
         (lineBytes[0] === SMP_SERIAL_CONT_0 && lineBytes[1] === SMP_SERIAL_CONT_1))) {
      this.smpAdapter.feedLine(lineBytes);
      return;
    }

    // 2. BTGW JSON-RPC request/reply/event: starts with '{' after optional whitespace
    const text = textDec.decode(lineBytes);
    const trimmed = text.replace(/^[ \t]+/, '');
    if (trimmed.startsWith('{')) {
      if (this.onLine) this.onLine(trimmed);
      return;
    }

    // 3. Raw console log / CLI output
    if (this.onRawLog) this.onRawLog(text);
  }

  writeRaw(bytes) {
    if (!this.connected || !this.port?.writable) {
      return Promise.reject(new Error('Serial port not connected'));
    }
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const port = this.port;
    const writePromise = this._writeQueue.then(async () => {
      if (!this.connected || this.port !== port || !port.writable) {
        throw new Error('Serial port not connected');
      }
      const writer = port.writable.getWriter();
      try {
        await writer.write(u8);
      } finally {
        writer.releaseLock();
      }
    });
    this._writeQueue = writePromise.catch(() => {});
    return writePromise;
  }

  sendLine(line) {
    if (!this.connected) {
      return Promise.reject(new Error('Serial port not connected'));
    }
    const payload = line.endsWith('\n') ? line : line + '\n';
    return this.writeRaw(textEnc.encode(payload));
  }

  async disconnect() {
    if (!this.port && !this._connected) return;
    this._closing = true;
    const port = this.port;
    this._connected = false;
    this.smpAdapter.abortPending(new Error('Serial disconnected'));
    try { await this._reader?.cancel(); } catch {}
    try { await this._readLoopPromise; } catch {}
    this._readLoopPromise = null;
    try { await this._writeQueue; } catch {}
    if (port) {
      if (typeof port.removeEventListener === 'function') {
        try { port.removeEventListener('disconnect', this._onPortDisconnectBound); } catch {}
      }
      if (typeof port.setSignals === 'function') {
        try { await port.setSignals({ dataTerminalReady: false, requestToSend: false }); } catch {}
      }
      try { await port.close(); } catch {}
    }
    this._handleDisconnect();
  }

  _handleDisconnect() {
    const wasActive = this._connected || this.port !== null;
    const port = this.port;
    if (port && typeof port.removeEventListener === 'function') {
      try { port.removeEventListener('disconnect', this._onPortDisconnectBound); } catch {}
    }
    this.port = null;
    this._connected = false;
    this._closing = false;
    this._rxBuf = new Uint8Array(0);
    this.smpAdapter.abortPending(new Error('Serial disconnected'));
    this._setStatus('disconnected', 'Disconnected');
    if (wasActive && this.onDisconnect) this.onDisconnect();
  }
}
