/**
 * Unified Web Bluetooth transport for BTGW devices.
 *
 * Connects once over Web Bluetooth and discovers BOTH:
 *   1. Nordic UART Service (NUS, 6e400001-...) -> newline-delimited /ws JSON-RPC + async events
 *   2. MCUmgr SMP Service  (8d53dc1d-...)      -> OTA firmware updates & LittleFS file management
 */
import { cborEncode, cborDecode } from "./cbor.js";

export const NUS_SVC_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
export const NUS_RX_UUID  = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
export const NUS_TX_UUID  = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

export const SMP_SVC_UUID = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
export const SMP_CHR_UUID = "da2e7828-fbce-4e01-ae9e-261174997c48";

export const SMP_OP_READ  = 0;
export const SMP_OP_WRITE = 2;
export const SMP_GROUP_OS    = 0;
export const SMP_GROUP_IMAGE = 1;
export const SMP_GROUP_FS    = 8;

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

const FS_ERR_NAMES = {
  2: "invalid name",
  3: "not found",
  4: "is directory",
  5: "open failed",
  6: "seek failed",
  7: "read failed",
  8: "truncate failed",
  9: "delete failed",
  10: "write failed (filesystem full?)",
  11: "offset not valid",
  12: "offset past EOF",
  13: "hash type not supported",
  14: "mount point not found",
  15: "read-only filesystem",
  16: "file empty",
};

const MGMT_ERR_NAMES = {
  1: "unknown",
  2: "no memory",
  3: "invalid argument",
  4: "timeout",
  5: "not found",
  6: "bad state",
  7: "message too large",
  8: "not supported",
  9: "corrupt / hash mismatch",
  10: "busy",
  11: "access denied",
};

export function formatSmpErr(err) {
  if (!err) return "";
  if (err.group === SMP_GROUP_FS && FS_ERR_NAMES[err.rc]) {
    return `${FS_ERR_NAMES[err.rc]} (group=8, rc=${err.rc})`;
  }
  if (err.group === null && MGMT_ERR_NAMES[err.rc]) {
    return `${MGMT_ERR_NAMES[err.rc]} (rc=${err.rc})`;
  }
  return err.group !== null ? `group=${err.group}, rc=${err.rc}` : `rc=${err.rc}`;
}

export function smpErr(rsp) {
  if (!rsp || typeof rsp !== "object") return null;
  if (rsp.err && typeof rsp.err === "object") {
    return { group: rsp.err.group, rc: rsp.err.rc };
  }
  if (typeof rsp.rc === "number" && rsp.rc !== 0) {
    return { group: null, rc: rsp.rc };
  }
  return null;
}

export function isStaleGattErr(err) {
  const msg = String((err && err.message) || err || "");
  return /no longer exist|service.*invalid|characteristic.*invalid|not found in.*server|GATT Server is disconnected/i.test(msg);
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
    const maj = u8[20], mn = u8[21], rev = dv.getUint16(22, true);
    const isDelta = u8.length >= hdrSize + 4 &&
      u8[hdrSize] === 0x42 && u8[hdrSize + 1] === 0x54 &&
      u8[hdrSize + 2] === 0x47 && u8[hdrSize + 3] === 0x44;
    return {
      format: isDelta ? "MCUboot + BTGD Delta" : "MCUboot Full Image",
      version: `${maj}.${mn}.${rev}`,
      size: u8.length,
      innerSize: imgSize,
    };
  }
  if (u8.length >= 80 && u8[0] === 0x42 && u8[1] === 0x54 && u8[2] === 0x47 && u8[3] === 0x44) {
    return {
      format: "Raw BTGD Delta",
      version: "—",
      size: u8.length,
      innerSize: dv.getUint32(44, true),
    };
  }
  if (u8.length > 64 && u8[0] === 0xe9) {
    let ver = "—";
    if (u8.length >= 96 && dv.getUint32(32, true) === 0xabcd5432) {
      const raw = u8.subarray(48, 80);
      const nul = raw.indexOf(0);
      ver = textDec.decode(nul >= 0 ? raw.subarray(0, nul) : raw).trim() || "—";
    }
    return { format: "Legacy ESP32 Signed (.smp.bin)", version: ver, size: u8.length };
  }
  const rp2350Ver = extractRp2350Version(u8, dv);
  if (rp2350Ver) {
    return { format: "RP2350 Firmware Image", version: rp2350Ver, size: u8.length };
  }
  const rp2040Ver = extractRp2040Version(u8, dv);
  if (rp2040Ver) {
    return { format: "RP2040 Firmware Image", version: rp2040Ver, size: u8.length };
  }
  return { format: "Raw / Legacy Signed Image", version: "—", size: u8.length };
}

export class BTGWBluetooth {
  constructor() {
    this.device = null;
    this.server = null;

    this.nusSvc = null;
    this.nusRx = null;
    this.nusTx = null;
    this.smpSvc = null;
    this.smpChr = null;

    this.hasNus = false;
    this.hasSmp = false;
    this.smpBufSize = 1200;
    this.bleWriteChunk = 180; // conservative chunk safe under 247-byte WebBT MTU

    this._reqId = 1;
    this._pendingRpc = new Map();
    this._nusBuf = "";
    this._nusWriteQueue = Promise.resolve();

    this._onDisconnectedBound = () => this._handleDisconnect();
    this._onNusNotifyBound = (ev) => this._onNusNotify(ev);
    this._onSmpNotifyBound = (ev) => this._onSmpNotify(ev);
    this._onServiceChangedBound = () => this._scheduleServiceRefresh();
    this._discoverRetryDelayMs = 200;
    this._rediscoverPromise = null;
    this._svcRefreshTimer = null;

    this._smpSeq = 0;
    this._smpRx = [];
    this._smpRxLen = 0;
    this._smpRxWant = null;
    this._smpPending = null;
    this._smpLock = Promise.resolve();

    this.onDisconnect = null;
    this.onServicesChanged = null;
    this.onEvent = null;
    this.onLog = null;
  }

  get connected() {
    return !!(this.device && this.device.gatt && this.device.gatt.connected);
  }

  get name() {
    return this.device ? (this.device.name || this.device.id || "BTGW") : "";
  }

  _log(dir, text) {
    if (this.onLog) this.onLog(dir, text);
  }

  async _discoverWithRetry(fn, label, attempts = 3) {
    let lastErr = null;
    for (let i = 0; i < attempts; i++) {
      if (!this.connected || !this.server) {
        throw new Error("BLE disconnected during service discovery");
      }
      try {
        await fn();
        return true;
      } catch (e) {
        lastErr = e;
        if (i + 1 < attempts && this.connected) {
          this._log("sys", `${label} discovery attempt ${i + 1}/${attempts} failed (${e.message}), retrying...`);
          await new Promise((r) => setTimeout(r, this._discoverRetryDelayMs * (i + 1)));
        }
      }
    }
    this._log("sys", `${label} unavailable (${lastErr ? lastErr.message : "unknown error"})`);
    return false;
  }

  _bindSvcEvents(svc, attach) {
    if (!svc) return;
    const fn = attach ? svc.addEventListener : svc.removeEventListener;
    if (typeof fn !== "function") return;
    for (const ev of ["servicechanged", "serviceremoved", "serviceadded"]) {
      try { fn.call(svc, ev, this._onServiceChangedBound); } catch {}
    }
  }

  _scheduleServiceRefresh() {
    if (!this.connected || this._rediscoverPromise || this._svcRefreshTimer) return;
    this._svcRefreshTimer = setTimeout(() => {
      this._svcRefreshTimer = null;
      if (!this.connected) return;
      this._log("sys", "Peripheral GATT database changed — refreshing handles in place...");
      this.rediscoverServices(true).catch(() => {});
    }, this._discoverRetryDelayMs);
  }

  async _discoverNus(attempts = 3) {
    this._bindSvcEvents(this.nusSvc, false);
    if (this.nusTx) {
      try { this.nusTx.removeEventListener("characteristicvaluechanged", this._onNusNotifyBound); } catch {}
    }
    this.nusSvc = null;
    this.nusRx = null;
    this.nusTx = null;
    this.hasNus = false;
    return this._discoverWithRetry(async () => {
      const nusSvc = await this.server.getPrimaryService(NUS_SVC_UUID);
      const rx = await nusSvc.getCharacteristic(NUS_RX_UUID);
      const tx = await nusSvc.getCharacteristic(NUS_TX_UUID);
      tx.removeEventListener("characteristicvaluechanged", this._onNusNotifyBound);
      tx.addEventListener("characteristicvaluechanged", this._onNusNotifyBound);
      await tx.startNotifications();
      this.nusSvc = nusSvc;
      this._bindSvcEvents(nusSvc, true);
      this.nusRx = rx;
      this.nusTx = tx;
      this.hasNus = true;
    }, "NUS BLE-WS service", attempts);
  }

  async _discoverSmp(attempts = 3) {
    this._bindSvcEvents(this.smpSvc, false);
    if (this.smpChr) {
      try { this.smpChr.removeEventListener("characteristicvaluechanged", this._onSmpNotifyBound); } catch {}
    }
    this.smpSvc = null;
    this.smpChr = null;
    this.hasSmp = false;
    return this._discoverWithRetry(async () => {
      const smpSvc = await this.server.getPrimaryService(SMP_SVC_UUID);
      const chr = await smpSvc.getCharacteristic(SMP_CHR_UUID);
      chr.removeEventListener("characteristicvaluechanged", this._onSmpNotifyBound);
      chr.addEventListener("characteristicvaluechanged", this._onSmpNotifyBound);
      await chr.startNotifications();
      this.smpSvc = smpSvc;
      this._bindSvcEvents(smpSvc, true);
      this.smpChr = chr;
      this.hasSmp = true;
    }, "MCUmgr SMP service", attempts);
  }

  async rediscoverServices(force = false) {
    if (!this.connected || !this.server) return false;
    if (this._rediscoverPromise) return this._rediscoverPromise;
    this._rediscoverPromise = (async () => {
      if (this._svcRefreshTimer) {
        clearTimeout(this._svcRefreshTimer);
        this._svcRefreshTimer = null;
      }
      if (force && this._discoverRetryDelayMs > 0) {
        // Give Chrome / Android / BlueZ a brief moment to finish background GATT re-discovery
        // after a GATT Service Changed (0x2A05) indication.
        await new Promise((r) => setTimeout(r, this._discoverRetryDelayMs));
      }
      if (!this.connected || !this.server) return false;
      if (force && this.device && this.device.gatt && typeof this.device.gatt.connect === "function") {
        try {
          this.server = await this.device.gatt.connect();
        } catch {}
      }
      let changed = false;
      if (force || !this.hasNus) {
        if (await this._discoverNus(force ? 5 : 2)) changed = true;
      }
      if (force || !this.hasSmp) {
        if (await this._discoverSmp(force ? 5 : 2)) changed = true;
      }
      if (this.onServicesChanged) this.onServicesChanged();
      return changed;
    })();
    try {
      return await this._rediscoverPromise;
    } finally {
      this._rediscoverPromise = null;
    }
  }

  async connect(device = null) {
    if (!device && !navigator.bluetooth) {
      throw new Error("Web Bluetooth is not available in this browser. Use Chrome/Brave/Edge on localhost or HTTPS.");
    }
    if (!device) {
      device = await navigator.bluetooth.requestDevice({
        filters: [
          { services: [SMP_SVC_UUID] },
          { services: [NUS_SVC_UUID] },
        ],
        optionalServices: [NUS_SVC_UUID, SMP_SVC_UUID],
      });
    }
    if (this.device && this.device !== device && this.device.removeEventListener) {
      this.device.removeEventListener("gattserverdisconnected", this._onDisconnectedBound);
    }
    this.device = device;
    if (device.removeEventListener) {
      device.removeEventListener("gattserverdisconnected", this._onDisconnectedBound);
    }
    device.addEventListener("gattserverdisconnected", this._onDisconnectedBound);

    this.server = await device.gatt.connect();
    this.hasNus = false;
    this.hasSmp = false;
    this.nusRx = null;
    this.nusTx = null;
    this.smpChr = null;

    // 1. Discover NUS BLE-WS service (with retry for transient BlueZ/Chrome GATT re-discovery)
    await this._discoverNus(3);

    // 2. Discover MCUmgr SMP service
    await this._discoverSmp(3);

    if (!this.hasNus && !this.hasSmp) {
      this.disconnect();
      throw new Error("Selected BLE device exposes neither NUS BLE-WS nor MCUmgr SMP.");
    }

    // Probe SMP buffer size if SMP is present
    if (this.hasSmp) {
      try {
        const params = await this.smpCall(SMP_OP_READ, SMP_GROUP_OS, 6, {}, 4000);
        if (!smpErr(params) && params.buf_size) {
          this.smpBufSize = Math.min(1024, Number(params.buf_size));
        }
      } catch {
        // default smpBufSize stays 1024
        this.smpBufSize = 1024;
      }
    }

    this._log("sys", `Connected to ${this.name} (NUS=${this.hasNus ? "on" : "off"}, SMP=${this.hasSmp ? "on" : "off"}, buf=${this.smpBufSize})`);
  }

  disconnect() {
    if (this.device && this.device.gatt && this.device.gatt.connected) {
      this.device.gatt.disconnect();
    }
  }

  _handleDisconnect() {
    if (this._svcRefreshTimer) {
      clearTimeout(this._svcRefreshTimer);
      this._svcRefreshTimer = null;
    }
    this._bindSvcEvents(this.nusSvc, false);
    this._bindSvcEvents(this.smpSvc, false);
    this.nusSvc = null;
    this.smpSvc = null;
    for (const [, p] of this._pendingRpc) {
      clearTimeout(p.timer);
      p.reject(new Error("BLE disconnected"));
    }
    this._pendingRpc.clear();
    if (this._smpPending) {
      clearTimeout(this._smpPending.timer);
      this._smpPending.reject(new Error("BLE disconnected"));
      this._smpPending = null;
    }
    this._nusBuf = "";
    this._smpRx = [];
    this._smpRxLen = 0;
    this._smpRxWant = null;
    if (this.onDisconnect) this.onDisconnect();
  }

  // ---- NUS BLE-WS JSON-RPC ----

  _onNusNotify(ev) {
    const dv = ev.target.value;
    const chunk = textDec.decode(new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength));
    this._nusBuf += chunk;
    let idx;
    while ((idx = this._nusBuf.indexOf("\n")) >= 0) {
      const line = this._nusBuf.slice(0, idx).replace(/\r$/, "");
      this._nusBuf = this._nusBuf.slice(idx + 1);
      if (!line) continue;
      let msg;
      try {
        msg = JSON.parse(line);
      } catch {
        this._log("rx", line);
        continue;
      }
      if (typeof msg.id === "number" && this._pendingRpc.has(msg.id)) {
        this._log("rx", line);
        const p = this._pendingRpc.get(msg.id);
        this._pendingRpc.delete(msg.id);
        clearTimeout(p.timer);
        p.resolve(msg);
      } else {
        this._log("evt", line);
        if (this.onEvent) this.onEvent(msg);
      }
    }
  }

  async _writeChunked(chr, bytes) {
    // Use ATT Write Request (with response) so Android/BlueZ/NimBLE flow-control
    // every fragment and never silently drop or race back-to-back writes.
    let step = this.bleWriteChunk;
    for (let off = 0; off < bytes.length; ) {
      const slice = bytes.subarray(off, Math.min(bytes.length, off + step));
      let written = false;
      for (let attempt = 0; attempt < 4; attempt++) {
        try {
          if (chr.writeValueWithResponse) {
            await chr.writeValueWithResponse(slice);
          } else if (chr.writeValue) {
            await chr.writeValue(slice);
          } else {
            await chr.writeValueWithoutResponse(slice);
          }
          written = true;
          break;
        } catch (e) {
          if (isStaleGattErr(e)) throw e;
          const msg = String(e && e.message || e);
          if (/in progress/i.test(msg) && attempt < 3) {
            await new Promise((r) => setTimeout(r, 25 * (attempt + 1)));
            continue;
          }
          if (step > 20) {
            step = 20;
            this.bleWriteChunk = 20;
            break;
          }
          throw e;
        }
      }
      if (written) off += slice.length;
    }
  }

  async rpc(op, params = {}, timeoutMs = 10000) {
    if (!this.connected || !this.hasNus) throw new Error("NUS BLE-WS not connected");
    const id = this._reqId++;
    const payload = JSON.stringify({ id, op, params }) + "\n";
    this._log("tx", payload.trim());

    const replyPromise = new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this._pendingRpc.delete(id);
        reject(new Error(`RPC timeout waiting for ${op}`));
      }, timeoutMs);
      this._pendingRpc.set(id, { resolve, reject, timer });
    });

    const bytes = textEnc.encode(payload);
    const writePromise = this._nusWriteQueue.then(async () => {
      if (this._rediscoverPromise) await this._rediscoverPromise;
      try {
        if (!this.nusRx) throw new Error("GATT Characteristic no longer exists");
        await this._writeChunked(this.nusRx, bytes);
      } catch (e) {
        if (this.connected && isStaleGattErr(e)) {
          this._log("sys", "GATT handles invalidated (Service Changed) — re-acquiring NUS/SMP handles...");
          await this.rediscoverServices(true);
          if (!this.hasNus || !this.nusRx) throw e;
          await this._writeChunked(this.nusRx, bytes);
          return;
        }
        throw e;
      }
    });
    this._nusWriteQueue = writePromise.catch(() => {});
    try {
      await writePromise;
    } catch (e) {
      const p = this._pendingRpc.get(id);
      if (p) {
        clearTimeout(p.timer);
        this._pendingRpc.delete(id);
      }
      throw e;
    }
    return replyPromise;
  }

  // ---- MCUmgr SMP v2 (OTA & File Management) ----

  _onSmpNotify(ev) {
    const dv = ev.target.value;
    const chunk = new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength);
    if (this._smpRxLen === 0) {
      if (chunk.length < 8) return;
      const plen = (chunk[2] << 8) | chunk[3];
      this._smpRxWant = 8 + plen;
    }
    this._smpRx.push(chunk);
    this._smpRxLen += chunk.length;
    if (this._smpRxWant !== null && this._smpRxLen >= this._smpRxWant) {
      const full = new Uint8Array(this._smpRxLen);
      let p = 0;
      for (const c of this._smpRx) { full.set(c, p); p += c.length; }
      const frame = full.subarray(0, this._smpRxWant);
      this._smpRx = [];
      this._smpRxLen = 0;
      this._smpRxWant = null;
      if (this._smpPending) {
        const pend = this._smpPending;
        this._smpPending = null;
        clearTimeout(pend.timer);
        pend.resolve(frame);
      }
    }
  }

  async smpCall(op, group, id, payloadObj = {}, timeoutMs = 20000) {
    const run = async () => {
      if (!this.connected || !this.hasSmp) throw new Error("MCUmgr SMP not connected");
      const seq = (++this._smpSeq) & 0xff;
      const body = cborEncode(payloadObj);
      const frame = new Uint8Array(8 + body.length);
      frame[0] = (1 << 3) | (op & 0x07); // SMP v2
      frame[1] = 0;
      frame[2] = (body.length >>> 8) & 0xff;
      frame[3] = body.length & 0xff;
      frame[4] = (group >>> 8) & 0xff;
      frame[5] = group & 0xff;
      frame[6] = seq;
      frame[7] = id & 0xff;
      frame.set(body, 8);

      this._smpRx = [];
      this._smpRxLen = 0;
      this._smpRxWant = null;

      let timer = null;
      const rspPromise = new Promise((resolve, reject) => {
        timer = setTimeout(() => {
          this._smpPending = null;
          reject(new Error(`SMP timeout (group=${group}, id=${id})`));
        }, timeoutMs);
        this._smpPending = { resolve, reject, timer };
      });

      try {
        if (this._rediscoverPromise) await this._rediscoverPromise;
        try {
          if (!this.smpChr) throw new Error("GATT Characteristic no longer exists");
          await this._writeChunked(this.smpChr, frame);
        } catch (e) {
          if (this.connected && isStaleGattErr(e)) {
            this._log("sys", "GATT handles invalidated (Service Changed) — re-acquiring SMP/NUS handles...");
            await this.rediscoverServices(true);
            if (!this.hasSmp || !this.smpChr) throw e;
            await this._writeChunked(this.smpChr, frame);
          } else {
            throw e;
          }
        }
      } catch (e) {
        clearTimeout(timer);
        this._smpPending = null;
        throw e;
      }
      const raw = await rspPromise;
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

  // ---- High-level File & OTA Helpers ----

  normPath(p) {
    const clean = (p || "").replace(/^\/+/, "");
    if (!clean) return "/lfs";
    return clean.startsWith("lfs/") ? "/" + clean : "/lfs/" + clean;
  }

  async fsList(dir = "") {
    const rdir = this.normPath(dir);
    let off = 0;
    const files = [];
    while (true) {
      const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 5, { name: rdir, off });
      const err = smpErr(rsp);
      if (err) throw new Error(`fs ls failed (rc=${err.rc})`);
      if (Array.isArray(rsp.files)) files.push(...rsp.files);
      if (!rsp.more) break;
      off = rsp.next ?? files.length;
    }
    return files.sort((a, b) => (b.dir ? 1 : 0) - (a.dir ? 1 : 0) || a.name.localeCompare(b.name));
  }

  async fsHash(remote, type = "sha256") {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 2, { name: this.normPath(remote), type });
    const err = smpErr(rsp);
    if (err) throw new Error(`fs hash failed (rc=${err.rc})`);
    return rsp;
  }

  async fsDelete(remote) {
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 6, { name: this.normPath(remote) });
    const err = smpErr(rsp);
    if (err) throw new Error(`fs rm failed (rc=${err.rc})`);
  }

  async fsDownload(remote, onProgress = null) {
    const rname = this.normPath(remote);
    const chunks = [];
    let total = null;
    let off = 0;
    const t0 = performance.now();
    while (true) {
      const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_FS, 0, { name: rname, off });
      const err = smpErr(rsp);
      if (err) throw new Error(`fs download failed (rc=${err.rc})`);
      if (total === null && typeof rsp.len === "number") total = rsp.len;
      const data = rsp.data instanceof Uint8Array ? rsp.data : new Uint8Array(0);
      chunks.push(data);
      off += data.length;
      if (onProgress) onProgress(off, total ?? off, (performance.now() - t0) / 1000);
      if (data.length === 0 || (total !== null && off >= total)) break;
    }
    const out = new Uint8Array(off);
    let p = 0;
    for (const c of chunks) { out.set(c, p); p += c.length; }
    return out;
  }

  async fsUpload(remote, bytes, onProgress = null) {
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const rname = this.normPath(remote);
    const total = u8.length;
    let off = 0;
    const t0 = performance.now();
    while (true) {
      const chunkMax = Math.max(64, this.smpBufSize - 64 - rname.length);
      const data = u8.subarray(off, Math.min(total, off + chunkMax));
      const req = { name: rname, off, data };
      if (off === 0) req.len = total;
      const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_FS, 0, req);
      const err = smpErr(rsp);
      if (err) throw new Error(`fs upload failed: ${formatSmpErr(err)}`);
      off = rsp.off;
      if (onProgress) onProgress(off, total, (performance.now() - t0) / 1000);
      if (off >= total) break;
    }
  }

  async otaStateRead() {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_IMAGE, 0, {});
    const err = smpErr(rsp);
    if (err) throw new Error(`image state-read failed (rc=${err.rc})`);
    return rsp;
  }

  async otaDeltaInfo() {
    const rsp = await this.smpCall(SMP_OP_READ, SMP_GROUP_IMAGE, 7, {});
    return smpErr(rsp) ? null : rsp;
  }

  async otaUpload(bytes, onProgress = null) {
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    const total = u8.length;
    const digestBuf = await crypto.subtle.digest("SHA-256", u8);
    const sha = new Uint8Array(digestBuf);
    let off = 0;
    const t0 = performance.now();
    while (off < total) {
      const overhead = off === 0 ? 115 : 48;
      const chunkMax = Math.max(64, this.smpBufSize - overhead);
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
    if (err) throw new Error(`OTA arm failed (group=${err.group}, rc=${err.rc})`);
    return rsp;
  }

  async otaConfirm(hashBytes = null) {
    const req = { confirm: true };
    if (hashBytes) req.hash = hashBytes;
    const rsp = await this.smpCall(SMP_OP_WRITE, SMP_GROUP_IMAGE, 0, req);
    const err = smpErr(rsp);
    if (err) throw new Error(`OTA confirm failed (group=${err.group}, rc=${err.rc})`);
    return rsp;
  }

  async osReset() {
    return this.smpCall(SMP_OP_WRITE, SMP_GROUP_OS, 5, {});
  }
}
