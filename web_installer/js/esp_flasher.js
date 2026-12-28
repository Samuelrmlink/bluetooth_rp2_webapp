/**
 * Pure-JS ESP32-C5 & ESP32-C6 ROM Bootloader Flasher over WebSerial.
 *
 * Implements:
 *   - USB-Serial/JTAG (0x303A:0x1001) & classic UART DTR/RTS bootloader reset
 *   - SLIP SYNC + chip detection (GET_SECURITY_INFO & READ_REG 0x40001000)
 *   - SPI_ATTACH + SPI_SET_PARAMS + optional CHANGE_BAUDRATE
 *   - Compressed flashing via CompressionStream('deflate') (zlib) with
 *     automatic fallback to uncompressed FLASH_BEGIN / FLASH_DATA / FLASH_END
 *   - SPI_FLASH_MD5 verification against computed RFC 1321 MD5
 *   - Clean hardware reset out of ROM bootloader
 */

import {
  ESP_CMD,
  CHIP_DETECT_MAGIC_REG,
  ESP_CHIP_BY_ID,
  ESP_CHIP_BY_MAGIC,
  SlipDecoder,
  cmdSync,
  cmdReadReg,
  cmdGetSecurityInfo,
  cmdSpiAttach,
  cmdSpiSetParams,
  cmdChangeBaud,
  cmdFlashBegin,
  cmdFlashData,
  cmdFlashEnd,
  cmdFlashDeflBegin,
  cmdFlashDeflData,
  cmdFlashDeflEnd,
  cmdSpiFlashMd5,
  parseEspResponse,
  parseMd5Response,
  parseSecurityInfoChipId,
  md5Hex,
} from './esp_slip.js';

const ESP_USB_FILTERS = [
  { usbVendorId: 0x303a }, // Espressif USB-Serial/JTAG & TinyUSB
  { usbVendorId: 0x10c4 }, // Silicon Labs CP210x
  { usbVendorId: 0x1a86 }, // WCH CH340 / CH343
  { usbVendorId: 0x0403 }, // FTDI
];

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

export function isWebSerialSupported() {
  return !!(typeof globalThis.navigator !== 'undefined' &&
    globalThis.navigator.serial &&
    typeof globalThis.navigator.serial.requestPort === 'function');
}

/**
 * Compress bytes into zlib (RFC 1950) format using the browser's native
 * CompressionStream('deflate'). Returns null if unavailable.
 */
export async function zlibCompress(bytes) {
  if (typeof globalThis.CompressionStream !== 'function') return null;
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const cs = new globalThis.CompressionStream('deflate');
  const writer = cs.writable.getWriter();
  writer.write(u8);
  writer.close();
  const chunks = [];
  const reader = cs.readable.getReader();
  let total = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    total += value.length;
  }
  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) { out.set(c, off); off += c.length; }
  return out;
}

export class EspRomFlasher {
  constructor({ onLog = null, onProgress = null } = {}) {
    this.port = null;
    this._reader = null;
    this._readLoopPromise = null;
    this._closing = false;
    this._slip = new SlipDecoder(8192);
    this._rxFrames = [];
    this._waiter = null;
    this.chipName = null;
    this.isUsbJtag = false;
    this.baudRate = 115200;
    this.onLog = onLog;
    this.onProgress = onProgress;
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  async connect({ port = null, baudRate = 115200 } = {}) {
    if (!port) {
      if (!isWebSerialSupported()) {
        throw new Error('WebSerial is not available in this browser. Use Chrome, Edge, or Brave on HTTPS or localhost.');
      }
      port = await globalThis.navigator.serial.requestPort({ filters: ESP_USB_FILTERS });
    }
    this.port = port;
    this.baudRate = baudRate;
    try {
      const info = port.getInfo ? port.getInfo() : {};
      this.isUsbJtag = (info.usbVendorId === 0x303a && info.usbProductId === 0x1001);
      const vid = info.usbVendorId ? '0x' + info.usbVendorId.toString(16).padStart(4, '0') : 'unknown';
      const pid = info.usbProductId ? '0x' + info.usbProductId.toString(16).padStart(4, '0') : 'unknown';
      this._log('info', `Opening serial port (${vid}:${pid}${this.isUsbJtag ? ', USB-Serial/JTAG' : ''}) @ ${baudRate} baud...`);
    } catch {}

    await port.open({ baudRate });
    this._startReader();

    await this._enterBootloader();
    await this._sync();
    this.chipName = await this._detectChip();
    this._log('ok', `Synced with ${this.chipName} ROM bootloader`);
    return { chip: this.chipName, port: this.port };
  }

  _startReader() {
    this._closing = false;
    this._slip.reset();
    this._rxFrames = [];
    this._readLoopPromise = (async () => {
      if (!this.port || !this.port.readable) return;
      this._reader = this.port.readable.getReader();
      try {
        while (!this._closing) {
          const { value, done } = await this._reader.read();
          if (done) break;
          if (!value || !value.length) continue;
          const frames = this._slip.feed(value);
          for (const f of frames) {
            if (this._waiter) {
              const w = this._waiter;
              this._waiter = null;
              clearTimeout(w.timer);
              w.resolve(f);
            } else {
              this._rxFrames.push(f);
            }
          }
        }
      } catch (e) {
        if (!this._closing) {
          this._log('sys', `ROM serial read ended: ${e?.message || e}`);
        }
      } finally {
        try { this._reader?.releaseLock(); } catch {}
        this._reader = null;
      }
    })();
  }

  async _stopReader() {
    this._closing = true;
    if (this._waiter) {
      const w = this._waiter;
      this._waiter = null;
      clearTimeout(w.timer);
      w.reject(new Error('Serial reader closed'));
    }
    try { await this._reader?.cancel(); } catch {}
    try { await this._readLoopPromise; } catch {}
    this._readLoopPromise = null;
  }

  async _writeRaw(bytes) {
    if (!this.port || !this.port.writable) throw new Error('Serial port not writable');
    const writer = this.port.writable.getWriter();
    try {
      await writer.write(bytes);
    } finally {
      writer.releaseLock();
    }
  }

  _nextFrame(timeoutMs) {
    if (this._rxFrames.length > 0) {
      return Promise.resolve(this._rxFrames.shift());
    }
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this._waiter = null;
        reject(new Error('ROM response timeout'));
      }, timeoutMs);
      this._waiter = { resolve, reject, timer };
    });
  }

  async _command(op, slipPacket, { timeoutMs = 3000, expectOk = true } = {}) {
    this._rxFrames = [];
    await this._writeRaw(slipPacket);
    const deadline = Date.now() + timeoutMs;
    while (Date.now() < deadline) {
      const left = Math.max(50, deadline - Date.now());
      const frame = await this._nextFrame(left);
      const resp = parseEspResponse(frame);
      if (!resp || resp.op !== op) continue;
      if (expectOk && resp.status !== 0) {
        throw new Error(`ROM command 0x${op.toString(16)} failed: ${resp.errText}`);
      }
      return resp;
    }
    throw new Error(`ROM command 0x${op.toString(16)} timed out`);
  }

  async _setSignals(dtr, rts) {
    if (!this.port || typeof this.port.setSignals !== 'function') return;
    try {
      await this.port.setSignals({ dataTerminalReady: dtr, requestToSend: rts });
    } catch {}
  }

  async _enterBootloader() {
    this._log('info', this.isUsbJtag ? 'Pulsing USB-Serial/JTAG bootloader entry...' : 'Pulsing DTR/RTS bootloader entry...');
    if (this.isUsbJtag) {
      await this._setSignals(false, false);
      await sleep(100);
      await this._setSignals(true, false);
      await sleep(100);
      await this._setSignals(false, true);
      await sleep(100);
      await this._setSignals(true, true);
      await sleep(100);
      await this._setSignals(false, false);
      await sleep(100);
    } else {
      await this._setSignals(false, true);
      await sleep(100);
      await this._setSignals(true, false);
      await sleep(50);
      await this._setSignals(false, false);
      await sleep(100);
    }
    this._rxFrames = [];
    this._slip.reset();
  }

  async _sync(attempts = 10) {
    const pkt = cmdSync();
    for (let i = 0; i < attempts; i++) {
      try {
        const resp = await this._command(ESP_CMD.SYNC, pkt, { timeoutMs: 350, expectOk: false });
        if (resp && resp.status === 0) {
          // Drain trailing 7 extra SYNC responses sent by Espressif ROM
          await sleep(60);
          this._rxFrames = [];
          return;
        }
      } catch {
        if (i === Math.floor(attempts / 2)) {
          await this._enterBootloader();
        }
      }
    }
    throw new Error('Failed to sync with ESP32 ROM bootloader. Hold BOOT, tap RESET, release BOOT, and retry.');
  }

  async _detectChip() {
    try {
      const sec = await this._command(ESP_CMD.GET_SECURITY_INFO, cmdGetSecurityInfo(), { timeoutMs: 1000, expectOk: true });
      const chipId = parseSecurityInfoChipId(sec);
      if (chipId != null && ESP_CHIP_BY_ID[chipId]) {
        return ESP_CHIP_BY_ID[chipId];
      }
    } catch {}

    try {
      const reg = await this._command(ESP_CMD.READ_REG, cmdReadReg(CHIP_DETECT_MAGIC_REG), { timeoutMs: 1000, expectOk: true });
      if (ESP_CHIP_BY_MAGIC[reg.value]) {
        return ESP_CHIP_BY_MAGIC[reg.value];
      }
      return `ESP32 (magic 0x${reg.value.toString(16)})`;
    } catch {
      return 'ESP32';
    }
  }

  async _changeBaud(targetBaud) {
    if (this.isUsbJtag || !targetBaud || targetBaud === this.baudRate) return;
    try {
      this._log('info', `Switching UART baud rate to ${targetBaud}...`);
      await this._command(ESP_CMD.CHANGE_BAUDRATE, cmdChangeBaud(targetBaud, 0), { timeoutMs: 1500 });
      await this._stopReader();
      await this.port.close();
      await this.port.open({ baudRate: targetBaud });
      this.baudRate = targetBaud;
      this._startReader();
      await sleep(50);
      await this._sync(4);
      this._log('ok', `Switched to ${targetBaud} baud`);
    } catch (e) {
      this._log('warn', `Baud change to ${targetBaud} skipped (${e.message}); continuing at ${this.baudRate}`);
    }
  }

  async flashBinary(binBytes, {
    offset = 0x0,
    flashSizeMB = 4,
    compress = true,
    verifyMd5 = true,
    reboot = true,
    flashBaud = 460800,
    blockSize = 1024,
  } = {}) {
    if (!this.port) throw new Error('ESP flasher not connected');
    const data = binBytes instanceof Uint8Array ? binBytes : new Uint8Array(binBytes);
    if (data.length === 0) throw new Error('Firmware image is empty');

    const startTime = Date.now();
    const emit = (phase, doneBytes, totalBytes, detail = '') => {
      if (!this.onProgress) return;
      const elapsedS = Math.max(0.05, (Date.now() - startTime) / 1000);
      const bps = doneBytes / elapsedS;
      this.onProgress({
        phase,
        doneBytes,
        totalBytes,
        pct: totalBytes > 0 ? Math.min(100, (doneBytes / totalBytes) * 100) : 0,
        bps,
        etaS: bps > 0 && totalBytes > doneBytes ? (totalBytes - doneBytes) / bps : 0,
        detail,
      });
    };

    // 1. Attach SPI flash & configure flash geometry
    this._log('info', `Attaching SPI flash (${flashSizeMB} MB)...`);
    await this._command(ESP_CMD.SPI_ATTACH, cmdSpiAttach(0), { timeoutMs: 3000 });
    await this._command(
      ESP_CMD.SPI_SET_PARAMS,
      cmdSpiSetParams({ totalSize: flashSizeMB * 1024 * 1024 }),
      { timeoutMs: 3000 },
    );

    if (!this.isUsbJtag && flashBaud > 115200) {
      await this._changeBaud(flashBaud);
    }

    // 2. Try zlib deflate compression (typically 2-3x faster over serial!)
    let compressed = null;
    if (compress) {
      try {
        compressed = await zlibCompress(data);
        if (compressed && compressed.length < data.length) {
          this._log(
            'info',
            `Compressed ${(data.length / 1024).toFixed(1)} KB → ${(compressed.length / 1024).toFixed(1)} KB ` +
            `(${Math.round((compressed.length / data.length) * 100)}%)`,
          );
        } else {
          compressed = null;
        }
      } catch {
        compressed = null;
      }
    }

    // 3. Erase & Stream Blocks
    const eraseSize = Math.ceil(data.length / 4096) * 4096;
    const eraseTimeout = Math.max(10000, Math.ceil(eraseSize / 4096) * 120);

    if (compressed) {
      const deflBlockSize = 4096;
      const numBlocks = Math.ceil(compressed.length / deflBlockSize);
      emit('erasing', 0, compressed.length, `Erasing ${(eraseSize / 1024).toFixed(0)} KB at 0x${offset.toString(16)}...`);
      this._log('info', `FLASH_DEFL_BEGIN: ${(data.length / 1024).toFixed(1)} KB uncompressed, ${numBlocks} blocks @ 0x${offset.toString(16)}`);
      await this._command(
        ESP_CMD.FLASH_DEFL_BEGIN,
        cmdFlashDeflBegin(eraseSize, numBlocks, deflBlockSize, offset, 0),
        { timeoutMs: eraseTimeout },
      );

      let sent = 0;
      for (let seq = 0; seq < numBlocks; seq++) {
        const slice = compressed.subarray(seq * deflBlockSize, Math.min(compressed.length, (seq + 1) * deflBlockSize));
        await this._command(ESP_CMD.FLASH_DEFL_DATA, cmdFlashDeflData(slice, seq), { timeoutMs: 8000 });
        sent += slice.length;
        emit('flashing', sent, compressed.length, `Block ${seq + 1}/${numBlocks} (deflate)`);
      }

      // Stay in loader so we can run SPI_FLASH_MD5 before resetting
      await this._command(ESP_CMD.FLASH_DEFL_END, cmdFlashDeflEnd(1), { timeoutMs: 5000 });
    } else {
      const numBlocks = Math.ceil(data.length / blockSize);
      emit('erasing', 0, data.length, `Erasing ${(eraseSize / 1024).toFixed(0)} KB at 0x${offset.toString(16)}...`);
      this._log('info', `FLASH_BEGIN: ${(data.length / 1024).toFixed(1)} KB uncompressed, ${numBlocks} blocks @ 0x${offset.toString(16)}`);
      await this._command(
        ESP_CMD.FLASH_BEGIN,
        cmdFlashBegin(eraseSize, numBlocks, blockSize, offset, 0),
        { timeoutMs: eraseTimeout },
      );

      let sent = 0;
      for (let seq = 0; seq < numBlocks; seq++) {
        const slice = data.subarray(seq * blockSize, Math.min(data.length, (seq + 1) * blockSize));
        await this._command(ESP_CMD.FLASH_DATA, cmdFlashData(slice, seq, blockSize), { timeoutMs: 5000 });
        sent += slice.length;
        emit('flashing', sent, data.length, `Block ${seq + 1}/${numBlocks}`);
      }

      await this._command(ESP_CMD.FLASH_END, cmdFlashEnd(1), { timeoutMs: 5000 });
    }

    // 4. Verify flash MD5
    let verifiedMd5 = null;
    if (verifyMd5) {
      emit('verifying', data.length, data.length, 'Verifying SPI flash MD5...');
      const expectedMd5 = md5Hex(data);
      const md5Resp = await this._command(
        ESP_CMD.SPI_FLASH_MD5,
        cmdSpiFlashMd5(offset, data.length),
        { timeoutMs: Math.max(8000, Math.ceil(data.length / 65536) * 800) },
      );
      const gotMd5 = parseMd5Response(md5Resp);
      if (!gotMd5) {
        this._log('warn', 'ROM did not return a parseable MD5 response; skipping strict check');
      } else if (gotMd5 !== expectedMd5) {
        throw new Error(`Flash MD5 mismatch! Expected ${expectedMd5}, device reported ${gotMd5}`);
      } else {
        verifiedMd5 = gotMd5;
        this._log('ok', `Flash MD5 verified: ${gotMd5}`);
      }
    }

    // 5. Hard reset out of ROM bootloader
    if (reboot) {
      await this.hardReset();
    }

    return {
      chip: this.chipName,
      writtenBytes: data.length,
      compressedBytes: compressed ? compressed.length : null,
      md5: verifiedMd5,
      port: this.port,
    };
  }

  async hardReset() {
    if (!this.port) return;
    this._log('info', 'Hard resetting ESP32 into application firmware...');
    try {
      await this._setSignals(false, false);
      await sleep(50);
      await this._setSignals(false, true);
      await sleep(120);
      await this._setSignals(false, false);
      await sleep(80);
    } catch {}
    await this.disconnect();
  }

  async disconnect() {
    await this._stopReader();
    const port = this.port;
    this.port = null;
    if (port) {
      try { await port.close(); } catch {}
    }
  }
}
