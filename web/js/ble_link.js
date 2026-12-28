/**
 * Unified Web Bluetooth transport for BTGW devices.
 *
 * Connects once over Web Bluetooth and discovers BOTH:
 *   1. Nordic UART Service (NUS, 6e400001-...) -> newline-delimited /ws JSON-RPC + async events
 *   2. MCUmgr SMP Service  (8d53dc1d-...)      -> native GATT SMP (fallback when smp.call is absent or NUS is off)
 *
 * Used by WsApi (attachBle), fs.js (SMP fs_mgmt backend), and Settings -> Firmware (OTA).
 */
import {
  SmpClient,
  WsSmpAdapter,
  SMP_OP_READ,
  SMP_OP_WRITE,
  SMP_GROUP_OS,
  SMP_GROUP_IMAGE,
  SMP_GROUP_FS,
  formatSmpErr,
  smpErr,
  inspectFirmwareBytes,
} from './smp.js';

export {
  SmpClient,
  WsSmpAdapter,
  SMP_OP_READ,
  SMP_OP_WRITE,
  SMP_GROUP_OS,
  SMP_GROUP_IMAGE,
  SMP_GROUP_FS,
  formatSmpErr,
  smpErr,
  inspectFirmwareBytes,
};

export const NUS_SVC_UUID = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_RX_UUID  = '6e400002-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_TX_UUID  = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';

export const SMP_SVC_UUID = '8d53dc1d-1db7-4cd3-868b-8a527460aa84';
export const SMP_CHR_UUID = 'da2e7828-fbce-4e01-ae9e-261174997c48';

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

export function isStaleGattErr(err) {
  const msg = String((err && err.message) || err || '');
  return /no longer exist|service.*invalid|characteristic.*invalid|not found in.*server|GATT Server is disconnected/i.test(msg);
}

/**
 * Native GATT MCUmgr SMP frame adapter backed by a BTGWBluetooth connection.
 */
export class BleSmpAdapter {
  constructor(bleLink, { maxFrameSize = 1024 } = {}) {
    this._ble = bleLink;
    this.maxFrameSize = maxFrameSize;
  }

  get connected() {
    return !!(this._ble && this._ble.connected && this._ble.hasSmp);
  }

  async exchange(frame, timeoutMs = 20000) {
    const ble = this._ble;
    if (!this.connected) throw new Error('MCUmgr SMP not connected');

    ble._smpRx = [];
    ble._smpRxLen = 0;
    ble._smpRxWant = null;

    let timer = null;
    const rspPromise = new Promise((resolve, reject) => {
      timer = setTimeout(() => {
        ble._smpPending = null;
        const group = (frame[4] << 8) | frame[5];
        const id = frame[7];
        reject(new Error(`SMP timeout (group=${group}, id=${id})`));
      }, timeoutMs);
      ble._smpPending = { resolve, reject, timer };
    });

    try {
      if (ble._rediscoverPromise) await ble._rediscoverPromise;
      try {
        if (!ble.smpChr) throw new Error('GATT Characteristic no longer exists');
        await ble._writeChunked(ble.smpChr, frame);
      } catch (e) {
        if (ble.connected && isStaleGattErr(e)) {
          ble._log('sys', 'GATT handles invalidated (Service Changed) — re-acquiring SMP/NUS handles...');
          await ble.rediscoverServices(true);
          if (!ble.hasSmp || !ble.smpChr) throw e;
          await ble._writeChunked(ble.smpChr, frame);
        } else {
          throw e;
        }
      }
    } catch (e) {
      clearTimeout(timer);
      ble._smpPending = null;
      throw e;
    }
    return rspPromise;
  }
}

export class BTGWBluetooth extends SmpClient {
  constructor() {
    super(null, { bufSize: 1024 });
    this.adapter = new BleSmpAdapter(this, { maxFrameSize: 1024 });

    this.device = null;
    this.server = null;

    this.nusSvc = null;
    this.nusRx = null;
    this.nusTx = null;
    this.smpSvc = null;
    this.smpChr = null;

    this.hasNus = false;
    this.hasSmp = false;
    this.bleWriteChunk = 180;

    this._nusBuf = '';
    this._nusDec = new TextDecoder();
    this._nusWriteQueue = Promise.resolve();

    this._onDisconnectedBound = () => this._handleDisconnect();
    this._onNusNotifyBound = (ev) => this._onNusNotify(ev);
    this._onSmpNotifyBound = (ev) => this._onSmpNotify(ev);
    this._onServiceChangedBound = () => this._scheduleServiceRefresh();
    this._discoverRetryDelayMs = 200;
    this._gattConnectRetryDelayMs = 300;
    this._userDisconnect = false;
    this._rediscoverPromise = null;
    this._svcRefreshTimer = null;

    this._smpRx = [];
    this._smpRxLen = 0;
    this._smpRxWant = null;
    this._smpPending = null;

    this.onDisconnect = null;
    this.onServicesChanged = null;
    this.onStatus = null;
    this.onLine = null;
    this.onLog = null;
  }

  get connected() {
    return !!(this.device && this.device.gatt && this.device.gatt.connected);
  }

  get smp() {
    return this;
  }

  get name() {
    return this.device ? (this.device.name || this.device.id || 'BTGW') : '';
  }

  _log(dir, text) {
    if (this.onLog) this.onLog(dir, text);
  }

  _setStatus(stage, label) {
    if (this.onStatus) {
      try { this.onStatus(stage, label); } catch {}
    }
  }

  async _discoverWithRetry(fn, label, attempts = 3) {
    let lastErr = null;
    for (let i = 0; i < attempts; i++) {
      if (!this.connected || !this.server) {
        if (!this._userDisconnect && i > 0 && this.device?.gatt && typeof this.device.gatt.connect === 'function') {
          try {
            this.server = await this.device.gatt.connect();
          } catch {}
        }
        if (!this.connected || !this.server) {
          throw new Error('BLE disconnected during service discovery');
        }
      }
      try {
        await fn();
        return true;
      } catch (e) {
        lastErr = e;
        if (i + 1 < attempts && !this._userDisconnect) {
          const stale = isStaleGattErr(e);
          if (!this.connected && !stale) {
            throw new Error('BLE disconnected during service discovery');
          }
          this._setStatus('gatt', 'Updating GATT cache…');
          this._log('sys', `${label} discovery attempt ${i + 1}/${attempts} failed (${e.message}), retrying...`);
          await new Promise((r) => setTimeout(r, this._discoverRetryDelayMs * (i + 1)));
          if (stale && this.device?.gatt && typeof this.device.gatt.connect === 'function') {
            try {
              this._log('sys', `${label} stale GATT handle — reconnecting GATT server...`);
              this.server = await this.device.gatt.connect();
            } catch {}
          }
        }
      }
    }
    this._log('sys', `${label} unavailable (${lastErr ? lastErr.message : 'unknown error'})`);
    return false;
  }

  _bindSvcEvents(svc, attach) {
    if (!svc) return;
    const fn = attach ? svc.addEventListener : svc.removeEventListener;
    if (typeof fn !== 'function') return;
    for (const ev of ['servicechanged', 'serviceremoved', 'serviceadded']) {
      try { fn.call(svc, ev, this._onServiceChangedBound); } catch {}
    }
  }

  _scheduleServiceRefresh() {
    if (!this.connected || this._rediscoverPromise || this._svcRefreshTimer) return;
    this._svcRefreshTimer = setTimeout(() => {
      this._svcRefreshTimer = null;
      if (!this.connected) return;
      this._log('sys', 'Peripheral GATT database changed — refreshing handles in place...');
      this.rediscoverServices(true).catch(() => {});
    }, this._discoverRetryDelayMs);
  }

  async _discoverNus(attempts = 3) {
    this._bindSvcEvents(this.nusSvc, false);
    if (this.nusTx) {
      try { this.nusTx.removeEventListener('characteristicvaluechanged', this._onNusNotifyBound); } catch {}
    }
    this.nusSvc = null;
    this.nusRx = null;
    this.nusTx = null;
    this.hasNus = false;
    return this._discoverWithRetry(async () => {
      const nusSvc = await this.server.getPrimaryService(NUS_SVC_UUID);
      const rx = await nusSvc.getCharacteristic(NUS_RX_UUID);
      const tx = await nusSvc.getCharacteristic(NUS_TX_UUID);
      tx.removeEventListener('characteristicvaluechanged', this._onNusNotifyBound);
      tx.addEventListener('characteristicvaluechanged', this._onNusNotifyBound);
      await tx.startNotifications();
      this.nusSvc = nusSvc;
      this._bindSvcEvents(nusSvc, true);
      this.nusRx = rx;
      this.nusTx = tx;
      this.hasNus = true;
    }, 'NUS BLE-WS service', attempts);
  }

  async _discoverSmp(attempts = 3) {
    this._bindSvcEvents(this.smpSvc, false);
    if (this.smpChr) {
      try { this.smpChr.removeEventListener('characteristicvaluechanged', this._onSmpNotifyBound); } catch {}
    }
    this.smpSvc = null;
    this.smpChr = null;
    this.hasSmp = false;
    return this._discoverWithRetry(async () => {
      const smpSvc = await this.server.getPrimaryService(SMP_SVC_UUID);
      const chr = await smpSvc.getCharacteristic(SMP_CHR_UUID);
      chr.removeEventListener('characteristicvaluechanged', this._onSmpNotifyBound);
      chr.addEventListener('characteristicvaluechanged', this._onSmpNotifyBound);
      await chr.startNotifications();
      this.smpSvc = smpSvc;
      this._bindSvcEvents(smpSvc, true);
      this.smpChr = chr;
      this.hasSmp = true;
    }, 'MCUmgr SMP service', attempts);
  }

  async rediscoverServices(force = false) {
    if (!this.connected || !this.server) return false;
    if (this._rediscoverPromise) return this._rediscoverPromise;
    this._rediscoverPromise = (async () => {
      this._setStatus('gatt', 'Updating GATT cache…');
      if (this._svcRefreshTimer) {
        clearTimeout(this._svcRefreshTimer);
        this._svcRefreshTimer = null;
      }
      if (force && this._discoverRetryDelayMs > 0) {
        await new Promise((r) => setTimeout(r, this._discoverRetryDelayMs));
      }
      if (!this.connected || !this.server) return false;
      if (force && this.device && this.device.gatt && typeof this.device.gatt.connect === 'function') {
        try {
          this.server = await this.device.gatt.connect();
        } catch {}
      }
      let changed = false;
      if (force || !this.hasNus) {
        if (await this._discoverNus(force ? 6 : 2)) changed = true;
      }
      if (force || !this.hasSmp) {
        if (await this._discoverSmp(this.hasNus ? 1 : (force ? 5 : 2))) changed = true;
      }
      if (this.onServicesChanged) this.onServicesChanged();
      return changed;
    })();
    try {
      return await this._rediscoverPromise;
    } finally {
      this._rediscoverPromise = null;
      if (this.connected) this._setStatus('connected', 'Connected (BLE)');
      else this._setStatus('disconnected', 'Disconnected');
    }
  }

  async connect(device = null) {
    if (!device && (!globalThis.navigator || !globalThis.navigator.bluetooth)) {
      throw new Error('Web Bluetooth is not available in this browser. Use Chrome/Brave/Edge on localhost or HTTPS.');
    }
    if (!device) {
      device = await globalThis.navigator.bluetooth.requestDevice({
        filters: [
          { services: [SMP_SVC_UUID] },
          { services: [NUS_SVC_UUID] },
        ],
        optionalServices: [NUS_SVC_UUID, SMP_SVC_UUID],
      });
    }
    if (this.device && this.device !== device) {
      if (this.device.removeEventListener) {
        this.device.removeEventListener('gattserverdisconnected', this._onDisconnectedBound);
      }
      if (this.device.gatt && this.device.gatt.connected) {
        try { this.device.gatt.disconnect(); } catch {}
      }
    }
    this._userDisconnect = false;
    this.device = device;
    if (device.removeEventListener) {
      device.removeEventListener('gattserverdisconnected', this._onDisconnectedBound);
    }
    device.addEventListener('gattserverdisconnected', this._onDisconnectedBound);

    this._setStatus('connecting', 'Negotiating BLE…');
    let server = null;
    for (let attempt = 0; attempt < 3; attempt++) {
      try {
        server = await device.gatt.connect();
        break;
      } catch (e) {
        const msg = String((e && e.message) || e || '');
        const transient = e?.name === 'NetworkError'
          || /NetworkError|Connection attempt failed|GATT operation failed|in progress|disconnected/i.test(msg);
        if (transient && attempt < 2) {
          const delay = this._gattConnectRetryDelayMs * (attempt + 1);
          this._log('sys', `GATT connect attempt ${attempt + 1}/3 failed (${msg}), retrying in ${delay}ms...`);
          await new Promise((r) => setTimeout(r, delay));
          continue;
        }
        throw e;
      }
    }
    this.server = server;
    this.hasNus = false;
    this.hasSmp = false;
    this.nusSvc = null;
    this.nusRx = null;
    this.nusTx = null;
    this.smpSvc = null;
    this.smpChr = null;

    this._setStatus('gatt', 'Updating GATT cache…');
    await this._discoverNus(6);
    await this._discoverSmp(this.hasNus ? 1 : 4);

    if (!this.hasNus && this.connected && this.server && typeof this.server.getPrimaryServices === 'function') {
      try {
        const svcs = await this.server.getPrimaryServices();
        const list = svcs.map((s) => s.uuid).join(', ') || 'none';
        this._log('sys', `OS GATT cache returned services: [${list}]. If NUS (6e400001-...) is missing, clear the OS BLE cache (Linux: "bluetoothctl remove <MAC>"; phone: toggle Bluetooth) and reconnect.`);
      } catch {}
    }

    if (!this.hasNus && !this.hasSmp) {
      this.disconnect();
      throw new Error('Selected BLE device exposes neither NUS BLE-WS nor MCUmgr SMP.');
    }

    if (this.hasSmp) {
      this._setStatus('connecting', 'Negotiating BLE…');
      await this.probeMtu(1024);
    }

    this._setStatus('connected', 'Connected (BLE)');
    this._log('sys', `Connected to ${this.name} (NUS=${this.hasNus ? 'on' : 'off'}, SMP=${this.hasSmp ? 'on' : 'off'}, buf=${this.smpBufSize})`);
  }

  disconnect() {
    this._userDisconnect = true;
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
    this.nusRx = null;
    this.nusTx = null;
    this.smpChr = null;
    this.hasNus = false;
    this.hasSmp = false;
    if (this._smpPending) {
      clearTimeout(this._smpPending.timer);
      this._smpPending.reject(new Error('BLE disconnected'));
      this._smpPending = null;
    }
    this._nusBuf = '';
    this._nusDec = new TextDecoder();
    this._smpRx = [];
    this._smpRxLen = 0;
    this._smpRxWant = null;
    this._setStatus('disconnected', 'Disconnected');
    if (this.onDisconnect) this.onDisconnect();
  }

  // ---- NUS BLE-WS Line Framing ----

  _onNusNotify(ev) {
    const dv = ev.target.value;
    const chunk = this._nusDec.decode(
      new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength),
      { stream: true },
    );
    this._nusBuf += chunk;
    if (this._nusBuf.length > 32768) {
      this._nusBuf = '';
      return;
    }
    let idx;
    while ((idx = this._nusBuf.indexOf('\n')) >= 0) {
      const line = this._nusBuf.slice(0, idx).replace(/\r$/, '');
      this._nusBuf = this._nusBuf.slice(idx + 1);
      if (!line) continue;
      if (this.onLine) this.onLine(line);
    }
  }

  async _writeChunked(chr, bytes) {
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
          const msg = String((e && e.message) || e);
          const transient = /in progress/i.test(msg) || (off === 0 && /unknown reason|unlikely|insufficient/i.test(msg));
          if (transient && attempt < 3) {
            await new Promise((r) => setTimeout(r, 40 * (attempt + 1)));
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

  sendLine(line) {
    if (!this.connected || !this.hasNus) {
      return Promise.reject(new Error('NUS BLE-WS not connected'));
    }
    const payload = line.endsWith('\n') ? line : line + '\n';
    const bytes = textEnc.encode(payload);
    const writePromise = this._nusWriteQueue.then(async () => {
      if (this._rediscoverPromise) await this._rediscoverPromise;
      try {
        if (!this.nusRx) throw new Error('GATT Characteristic no longer exists');
        await this._writeChunked(this.nusRx, bytes);
      } catch (e) {
        if (this.connected && isStaleGattErr(e)) {
          this._log('sys', 'GATT handles invalidated (Service Changed) — re-acquiring NUS/SMP handles...');
          await this.rediscoverServices(true);
          if (!this.hasNus || !this.nusRx) throw e;
          await this._writeChunked(this.nusRx, bytes);
          return;
        }
        throw e;
      }
    });
    this._nusWriteQueue = writePromise.catch(() => {});
    return writePromise;
  }

  // ---- Native GATT MCUmgr SMP Notification Reassembly ----

  _onSmpNotify(ev) {
    const dv = ev.target.value;
    const chunk = new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength).slice();
    if (this._smpRxLen === 0) {
      if (chunk.length < 8) return;
      const plen = (chunk[2] << 8) | chunk[3];
      if (plen > 4096) return;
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
}
