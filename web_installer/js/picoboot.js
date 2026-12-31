/**
 * Pure-JS WebUSB PICOBOOT Flasher for RP2040 & RP2350 + Mass-Storage Fallback.
 *
 * Implements the Raspberry Pi PICOBOOT vendor USB protocol:
 *   VID 0x2E8A, PID 0x0003 (RP2040) / PID 0x000F (RP2350)
 *   Interface Class 0xFF, Subclass 0x00, Protocol 0x01
 *
 * Commands: EXCLUSIVE_ACCESS, EXIT_XIP, FLASH_ERASE (4 KB aligned),
 *           WRITE (256 B aligned), REBOOT (RP2040), REBOOT2 (RP2350).
 */

import { parseUf2, planFlashOps, FLASH_SECTOR_SIZE, FLASH_PAGE_SIZE } from './uf2.js';

export const PICOBOOT_VID = 0x2e8a;
export const PICOBOOT_PID_RP2040 = 0x0003;
export const PICOBOOT_PID_RP2350 = 0x000f;

export const PICOBOOT_MAGIC = 0x431fd10b;
export const PICOBOOT_IF_RESET = 0x41;
export const PICOBOOT_GET_CMD_STATUS = 0x42;

export const PC_CMD = {
  EXCLUSIVE_ACCESS: 0x01,
  REBOOT: 0x02,
  FLASH_ERASE: 0x03,
  READ: 0x84,
  WRITE: 0x05,
  EXIT_XIP: 0x06,
  ENTER_CMD_XIP: 0x07,
  EXEC: 0x08,
  VECTORIZE_FLASH: 0x09,
  REBOOT2: 0x0a,
  GET_INFO: 0x8b,
};

export const EXCLUSIVE_MODE = {
  NOT_EXCLUSIVE: 0,
  EXCLUSIVE: 1,
  EXCLUSIVE_AND_EJECT: 2,
};

export const REBOOT2_FLAG_NORMAL = 0x0000;
export const REBOOT2_FLAG_NO_RETURN_ON_SUCCESS = 0x0100;

export const PICOBOOT_STATUS_NAMES = {
  0: 'OK',
  1: 'UNKNOWN_CMD',
  2: 'INVALID_CMD_LENGTH',
  3: 'INVALID_TRANSFER_LENGTH',
  4: 'INVALID_ADDRESS',
  5: 'BAD_ALIGNMENT',
  6: 'INTERLEAVED_WRITE',
  7: 'REBOOTING',
  8: 'UNKNOWN_ERROR',
  9: 'INVALID_STATE',
  10: 'NOT_PERMITTED',
  11: 'INVALID_ARG',
  12: 'BUFFER_TOO_SMALL',
  13: 'PRECONDITION_NOT_MET',
  14: 'MODIFIED_DATA',
  15: 'INVALID_DATA',
  16: 'NOT_FOUND',
  17: 'UNSUPPORTED_MODIFICATION',
};

export function isWebUsbSupported() {
  return !!(typeof globalThis.navigator !== 'undefined' &&
    globalThis.navigator.usb &&
    typeof globalThis.navigator.usb.requestDevice === 'function');
}

export function isDirectoryPickerSupported() {
  return !!(typeof globalThis.window !== 'undefined' &&
    typeof globalThis.window.showDirectoryPicker === 'function');
}

/**
 * Encode a 32-byte little-endian PICOBOOT command packet.
 */
export function encodePicobootCmd(cmdId, token, cmdSize, transferLength, writeArgs = null) {
  const pkt = new Uint8Array(32);
  const dv = new DataView(pkt.buffer);
  dv.setUint32(0, PICOBOOT_MAGIC, true);
  dv.setUint32(4, token >>> 0, true);
  pkt[8] = cmdId & 0xff;
  pkt[9] = cmdSize & 0xff;
  dv.setUint16(10, 0, true);
  dv.setUint32(12, transferLength >>> 0, true);
  if (typeof writeArgs === 'function') {
    writeArgs(dv, pkt);
  }
  return pkt;
}

export function encodeExclusiveCmd(token, exclusive = EXCLUSIVE_MODE.EXCLUSIVE_AND_EJECT) {
  return encodePicobootCmd(PC_CMD.EXCLUSIVE_ACCESS, token, 1, 0, (_dv, pkt) => {
    pkt[16] = exclusive & 0xff;
  });
}

export function encodeExitXipCmd(token) {
  return encodePicobootCmd(PC_CMD.EXIT_XIP, token, 0, 0);
}

export function encodeFlashEraseCmd(token, addr, size) {
  if ((addr % FLASH_SECTOR_SIZE) !== 0 || (size % FLASH_SECTOR_SIZE) !== 0) {
    throw new Error(`FLASH_ERASE requires 4 KB alignment (addr=0x${addr.toString(16)}, size=0x${size.toString(16)})`);
  }
  return encodePicobootCmd(PC_CMD.FLASH_ERASE, token, 8, 0, (dv) => {
    dv.setUint32(16, addr >>> 0, true);
    dv.setUint32(20, size >>> 0, true);
  });
}

export function encodeWriteCmd(token, addr, size) {
  if ((addr % FLASH_PAGE_SIZE) !== 0 || (size % FLASH_PAGE_SIZE) !== 0) {
    throw new Error(`WRITE requires 256 B alignment (addr=0x${addr.toString(16)}, size=0x${size.toString(16)})`);
  }
  return encodePicobootCmd(PC_CMD.WRITE, token, 8, size, (dv) => {
    dv.setUint32(16, addr >>> 0, true);
    dv.setUint32(20, size >>> 0, true);
  });
}

export function encodeRebootRp2040Cmd(token, delayMs = 250, pc = 0, sp = 0) {
  return encodePicobootCmd(PC_CMD.REBOOT, token, 12, 0, (dv) => {
    dv.setUint32(16, pc >>> 0, true);
    dv.setUint32(20, sp >>> 0, true);
    dv.setUint32(24, delayMs >>> 0, true);
  });
}

export function encodeReboot2Rp2350Cmd(token, delayMs = 250, flags = REBOOT2_FLAG_NORMAL, p0 = 0, p1 = 0) {
  return encodePicobootCmd(PC_CMD.REBOOT2, token, 16, 0, (dv) => {
    dv.setUint32(16, flags >>> 0, true);
    dv.setUint32(20, delayMs >>> 0, true);
    dv.setUint32(24, p0 >>> 0, true);
    dv.setUint32(28, p1 >>> 0, true);
  });
}

export function parsePicobootStatus(dataView) {
  if (!dataView || dataView.byteLength < 10) {
    return { token: 0, statusCode: 8, statusName: 'UNKNOWN_ERROR', cmdId: 0, inProgress: false };
  }
  const token = dataView.getUint32(0, true);
  const statusCode = dataView.getUint32(4, true);
  const cmdId = dataView.getUint8(8);
  const inProgress = dataView.getUint8(9) !== 0;
  return {
    token,
    statusCode,
    statusName: PICOBOOT_STATUS_NAMES[statusCode] || `STATUS_${statusCode}`,
    cmdId,
    inProgress,
  };
}

export class PicobootFlasher {
  constructor({ onLog = null, onProgress = null } = {}) {
    this.device = null;
    this.mcu = null;
    this.ifaceNumber = -1;
    this.epOut = -1;
    this.epIn = -1;
    this._token = 1;
    this.onLog = onLog;
    this.onProgress = onProgress;
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  _nextToken() {
    const t = this._token >>> 0;
    this._token = (this._token + 1) >>> 0;
    if (this._token === 0) this._token = 1;
    return t;
  }

  async connect({ mcuHint = null, device = null } = {}) {
    if (!device) {
      if (!isWebUsbSupported()) {
        throw new Error('WebUSB is not available in this browser. Use Chrome, Edge, or Brave — or use the Mass-Storage Drive fallback.');
      }
      const filters = [];
      if (!mcuHint || mcuHint === 'rp2040') filters.push({ vendorId: PICOBOOT_VID, productId: PICOBOOT_PID_RP2040 });
      if (!mcuHint || mcuHint === 'rp2350') filters.push({ vendorId: PICOBOOT_VID, productId: PICOBOOT_PID_RP2350 });
      device = await globalThis.navigator.usb.requestDevice({ filters });
    }

    this.device = device;
    this.mcu = device.productId === PICOBOOT_PID_RP2040 ? 'rp2040' : 'rp2350';
    this._log('info', `Selected USB device ${device.productName || this.mcu.toUpperCase()} (VID=0x${device.vendorId.toString(16)} PID=0x${device.productId.toString(16)})`);

    if (!device.opened) {
      await device.open();
    }
    if (!device.configuration) {
      await device.selectConfiguration(1);
    }

    let found = null;
    for (const iface of device.configuration.interfaces) {
      for (const alt of iface.alternates) {
        if (alt.interfaceClass === 0xff && alt.interfaceSubclass === 0x00 && alt.interfaceProtocol === 0x01) {
          let epOut = -1;
          let epIn = -1;
          for (const ep of alt.endpoints) {
            if (ep.type === 'bulk' && ep.direction === 'out') epOut = ep.endpointNumber;
            if (ep.type === 'bulk' && ep.direction === 'in') epIn = ep.endpointNumber;
          }
          if (epOut >= 0 && epIn >= 0) {
            found = { ifaceNumber: iface.interfaceNumber, altSetting: alt.alternateSetting, epOut, epIn };
            break;
          }
        }
      }
      if (found) break;
    }

    if (!found) {
      throw new Error('PICOBOOT vendor interface (class 0xFF, subclass 0x00, protocol 0x01) not found on USB device.');
    }

    await device.claimInterface(found.ifaceNumber);
    if (found.altSetting !== 0) {
      await device.selectAlternateInterface(found.ifaceNumber, found.altSetting);
    }

    this.ifaceNumber = found.ifaceNumber;
    this.epOut = found.epOut;
    this.epIn = found.epIn;

    await this.resetInterface();
    this._log('ok', `PICOBOOT connected (${this.mcu.toUpperCase()}, iface #${this.ifaceNumber}, EP OUT ${this.epOut} / IN ${this.epIn})`);
    return { mcu: this.mcu };
  }

  async resetInterface() {
    try {
      await this.device.clearHalt('out', this.epOut);
      await this.device.clearHalt('in', this.epIn);
    } catch {}
    await this.device.controlTransferOut({
      requestType: 'vendor',
      recipient: 'interface',
      request: PICOBOOT_IF_RESET,
      value: 0,
      index: this.ifaceNumber,
    });
  }

  async getCommandStatus() {
    const res = await this.device.controlTransferIn({
      requestType: 'vendor',
      recipient: 'interface',
      request: PICOBOOT_GET_CMD_STATUS,
      value: 0,
      index: this.ifaceNumber,
    }, 16);
    return parsePicobootStatus(res.data);
  }

  async _execCmd(pkt, dataOut = null) {
    const cmdId = pkt[8];
    const isIn = (cmdId & 0x80) !== 0;
    const transferLen = new DataView(pkt.buffer, pkt.byteOffset, pkt.byteLength).getUint32(12, true);

    const outRes = await this.device.transferOut(this.epOut, pkt);
    if (outRes.status === 'stall') {
      await this.device.clearHalt('out', this.epOut);
      const st = await this.getCommandStatus();
      throw new Error(`PICOBOOT cmd 0x${cmdId.toString(16)} stalled: ${st.statusName} (${st.statusCode})`);
    }

    let rxData = null;
    if (transferLen > 0) {
      if (isIn) {
        const inRes = await this.device.transferIn(this.epIn, transferLen);
        if (inRes.status === 'stall') {
          await this.device.clearHalt('in', this.epIn);
          const st = await this.getCommandStatus();
          throw new Error(`PICOBOOT IN data stalled: ${st.statusName} (${st.statusCode})`);
        }
        rxData = inRes.data;
      } else {
        const dRes = await this.device.transferOut(this.epOut, dataOut);
        if (dRes.status === 'stall') {
          await this.device.clearHalt('out', this.epOut);
          const st = await this.getCommandStatus();
          throw new Error(`PICOBOOT OUT data stalled: ${st.statusName} (${st.statusCode})`);
        }
      }
    }

    // Status ZLP handshake
    if (isIn) {
      const ack = await this.device.transferOut(this.epOut, new Uint8Array(0));
      if (ack.status === 'stall') {
        await this.device.clearHalt('out', this.epOut);
        const st = await this.getCommandStatus();
        throw new Error(`PICOBOOT IN ACK stalled: ${st.statusName} (${st.statusCode})`);
      }
    } else {
      const ack = await this.device.transferIn(this.epIn, 64);
      if (ack.status === 'stall') {
        await this.device.clearHalt('in', this.epIn);
        const st = await this.getCommandStatus();
        throw new Error(`PICOBOOT OUT ACK stalled: ${st.statusName} (${st.statusCode})`);
      }
    }
    return rxData;
  }

  async flashUf2(uf2Bytes, { reboot = true, writeChunkSize = 4096, extraEraseRanges = [] } = {}) {
    if (!this.device) throw new Error('PICOBOOT device not connected');

    const parsed = parseUf2(uf2Bytes, { targetMcu: this.mcu });
    const plan = planFlashOps(parsed.segments);

    if (Array.isArray(extraEraseRanges) && extraEraseRanges.length > 0) {
      const merged = [...plan.erases];
      for (const r of extraEraseRanges) {
        if (!r || !(r.size > 0)) continue;
        const s = Math.floor((r.addr >>> 0) / FLASH_SECTOR_SIZE) * FLASH_SECTOR_SIZE;
        const e = Math.ceil(((r.addr >>> 0) + r.size) / FLASH_SECTOR_SIZE) * FLASH_SECTOR_SIZE;
        merged.push({ addr: s >>> 0, size: (e - s) >>> 0 });
      }
      merged.sort((a, b) => a.addr - b.addr);
      const coalesced = [];
      for (const er of merged) {
        if (coalesced.length > 0) {
          const prev = coalesced[coalesced.length - 1];
          if (er.addr <= prev.addr + prev.size) {
            const end = Math.max(prev.addr + prev.size, er.addr + er.size);
            prev.size = (end - prev.addr) >>> 0;
            continue;
          }
        }
        coalesced.push({ addr: er.addr, size: er.size });
      }
      plan.erases = coalesced;
      plan.totalEraseBytes = coalesced.reduce((acc, e) => acc + e.size, 0);
    }

    this._log(
      'info',
      `UF2 parsed: ${parsed.acceptedBlocks} blocks, ${parsed.segments.length} segment(s), ` +
      `erase ${(plan.totalEraseBytes / 1024).toFixed(0)} KB, write ${(plan.totalWriteBytes / 1024).toFixed(1)} KB`,
    );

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

    // 1. Exclusive access (ejects mass storage drive cleanly so host OS won't interfere)
    this._log('info', 'Requesting PICOBOOT exclusive access...');
    await this._execCmd(encodeExclusiveCmd(this._nextToken(), EXCLUSIVE_MODE.EXCLUSIVE_AND_EJECT));

    // 2. Exit XIP before flash erase/write
    this._log('info', 'Exiting XIP...');
    await this._execCmd(encodeExitXipCmd(this._nextToken()));

    // 3. Erase all touched 4 KB sectors
    let erased = 0;
    const ERASE_BATCH = 64 * 1024; // 64 KB per erase command for responsive progress
    for (const er of plan.erases) {
      for (let off = 0; off < er.size; off += ERASE_BATCH) {
        const len = Math.min(ERASE_BATCH, er.size - off);
        const addr = (er.addr + off) >>> 0;
        emit('erasing', erased, plan.totalEraseBytes, `Erasing 0x${addr.toString(16)}`);
        await this._execCmd(encodeFlashEraseCmd(this._nextToken(), addr, len));
        erased += len;
      }
    }
    emit('erasing', plan.totalEraseBytes, plan.totalEraseBytes, 'Erase complete');
    this._log('ok', `Erased ${(plan.totalEraseBytes / 1024).toFixed(0)} KB across ${plan.erases.length} region(s)`);

    // 4. Write all 256 B-aligned pages
    const step = Math.max(FLASH_PAGE_SIZE, Math.floor(writeChunkSize / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE);
    let written = 0;
    for (const seg of plan.writes) {
      for (let off = 0; off < seg.data.length; off += step) {
        const chunk = seg.data.subarray(off, Math.min(seg.data.length, off + step));
        const addr = (seg.addr + off) >>> 0;
        await this._execCmd(encodeWriteCmd(this._nextToken(), addr, chunk.length), chunk);
        written += chunk.length;
        emit('flashing', written, plan.totalWriteBytes, `Writing 0x${addr.toString(16)}`);
      }
    }
    this._log('ok', `Flashed ${(written / 1024).toFixed(1)} KB to ${this.mcu.toUpperCase()} flash`);

    // 5. Reboot out of bootloader
    if (reboot) {
      this._log('info', `Rebooting ${this.mcu.toUpperCase()} into application firmware...`);
      try {
        if (this.mcu === 'rp2040') {
          await this._execCmd(encodeRebootRp2040Cmd(this._nextToken(), 250));
        } else {
          await this._execCmd(encodeReboot2Rp2350Cmd(this._nextToken(), 250, REBOOT2_FLAG_NORMAL));
        }
      } catch (e) {
        // USB disconnect immediately on reboot is normal
        this._log('sys', `Reboot command sent (${e.message})`);
      }
      await this.disconnect();
    } else {
      await this._execCmd(encodeExclusiveCmd(this._nextToken(), EXCLUSIVE_MODE.NOT_EXCLUSIVE));
    }

    return {
      mcu: this.mcu,
      segments: parsed.segments.length,
      writtenBytes: written,
      erasedBytes: plan.totalEraseBytes,
    };
  }

  async rebootNow() {
    if (!this.device) return;
    try {
      if (this.mcu === 'rp2040') {
        await this._execCmd(encodeRebootRp2040Cmd(this._nextToken(), 200));
      } else {
        await this._execCmd(encodeReboot2Rp2350Cmd(this._nextToken(), 200, REBOOT2_FLAG_NORMAL));
      }
    } catch {}
    await this.disconnect();
  }

  async disconnect() {
    if (!this.device) return;
    const d = this.device;
    this.device = null;
    try {
      if (this.ifaceNumber >= 0) await d.releaseInterface(this.ifaceNumber);
    } catch {}
    try {
      await d.close();
    } catch {}
    this.ifaceNumber = -1;
  }
}

/**
 * Fallback flasher for RP2040/RP2350: write `.uf2` directly onto the mounted
 * `RPI-RP2` / `RP2350` mass-storage drive via File System Access API.
 */
export async function flashUf2ToMassStorage(uf2Bytes, filename = 'btgw-firmware.uf2', { onLog = null, onProgress = null } = {}) {
  if (!isDirectoryPickerSupported()) {
    throw new Error('File System Access API (showDirectoryPicker) is not supported in this browser. Download the .uf2 file and copy it manually.');
  }
  const bytes = uf2Bytes instanceof Uint8Array ? uf2Bytes : new Uint8Array(uf2Bytes);
  // Sanity-check UF2 before writing to drive
  parseUf2(bytes);
  if (onLog) onLog('info', 'Select the mounted RPI-RP2 or RP2350 USB drive...');
  const dirHandle = await globalThis.window.showDirectoryPicker({ mode: 'readwrite' });
  const safeName = filename.endsWith('.uf2') ? filename : `${filename}.uf2`;
  const fileHandle = await dirHandle.getFileHandle(safeName, { create: true });
  const writable = await fileHandle.createWritable();
  const CHUNK = 65536;
  const start = Date.now();
  for (let off = 0; off < bytes.length; off += CHUNK) {
    const slice = bytes.subarray(off, Math.min(bytes.length, off + CHUNK));
    await writable.write(slice);
    if (onProgress) {
      const done = Math.min(bytes.length, off + slice.length);
      const elapsedS = Math.max(0.05, (Date.now() - start) / 1000);
      const bps = done / elapsedS;
      onProgress({
        phase: 'flashing',
        doneBytes: done,
        totalBytes: bytes.length,
        pct: (done / bytes.length) * 100,
        bps,
        etaS: bps > 0 ? (bytes.length - done) / bps : 0,
        detail: `Copying ${safeName} to ${dirHandle.name}`,
      });
    }
  }
  await writable.close();
  if (onLog) onLog('ok', `Copied ${safeName} (${(bytes.length / 1024).toFixed(1)} KB) to ${dirHandle.name}. Board will reboot automatically.`);
  return { drive: dirHandle.name, writtenBytes: bytes.length };
}
