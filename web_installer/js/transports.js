/**
 * BTGW Post-Flash Deployment Transports & Streaming TAR Engine.
 *
 * Supports all 3 BTGW transports:
 *   1. USB Serial (WebSerial)       — JSON-RPC lines over CDC-ACM / UART
 *   2. Bluetooth LE (WebBluetooth)  — JSON-RPC lines over Nordic UART Service (NUS)
 *   3. USB CDC-NCM / LAN Network    — HTTP POST /api/fs/tar + PUT /api/fs/<path> + WS /ws
 *
 * Streaming TAR Engine (`deployTarArchive`):
 *   - Decompresses `.tar.gz` in the browser automatically via DecompressionStream('gzip').
 *   - Over HTTP: streams raw `.tar` directly via POST /api/fs/tar (and uses PUT /api/fs/<path>
 *     when the archive contains `cfg/` files, since HTTP /api/fs/tar forbids `cfg/`).
 *   - Over Serial / BLE NUS / WS RPC: probes native firmware `fs.untar.begin`/`chunk`/`end`;
 *     if target runs older firmware (unknown op), seamlessly falls back to client-side
 *     `parseTar()` → paced chunked `fs.write`!
 */

import { maybeGunzip, parseTar } from './tar.js';

export const NUS_SVC_UUID = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_RX_UUID = '6e400002-b5a3-f393-e0a9-e50e24dcca9e';
export const NUS_TX_UUID = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';

const BTGW_SERIAL_FILTERS = [
  { usbVendorId: 0x303a }, // Espressif
  { usbVendorId: 0x2e8a }, // Raspberry Pi RP2040 / RP2350
  { usbVendorId: 0x10c4 }, // CP210x
  { usbVendorId: 0x1a86 }, // CH340 / CH343
  { usbVendorId: 0x0403 }, // FTDI
];

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

export function bytesToBase64(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = '';
  const CHUNK = 8192;
  for (let i = 0; i < u8.length; i += CHUNK) {
    const slice = u8.subarray(i, Math.min(u8.length, i + CHUNK));
    bin += String.fromCharCode(...slice);
  }
  return btoa(bin);
}

export function isWebBluetoothSupported() {
  return !!(typeof globalThis.navigator !== 'undefined' &&
    globalThis.navigator.bluetooth &&
    typeof globalThis.navigator.bluetooth.requestDevice === 'function');
}

function isUnknownOpError(err) {
  const code = String(err?.code || '').toLowerCase();
  const msg = String(err?.message || err || '').toLowerCase();
  return (
    code === 'unknown_op' ||
    code === 'not_found' ||
    code === 'not_implemented' ||
    /unknown op|not supported|unsupported op|no such op/i.test(msg)
  );
}

function isBusyError(err) {
  const code = String(err?.code || '').toLowerCase();
  const msg = String(err?.message || err || '').toLowerCase();
  return code === 'busy' || /busy|telemetry has the link/i.test(msg);
}

/**
 * Shared JSON-RPC line request/response multiplexer + Pipe Protocol event bus
 * for Serial, BLE NUS, and persistent WebSocket transports.
 */
export class LineRpcClient {
  constructor({ sendLine, maxChunkBytes = 480, paceMs = 0, onLog = null }) {
    this._sendLine = sendLine;
    this.maxChunkBytes = maxChunkBytes;
    this.paceMs = paceMs;
    this._nextId = 1;
    this._pending = new Map();
    this._eventHandlers = new Set();
    this.onLog = onLog;
  }

  onEvent(handler) {
    if (typeof handler !== 'function') return () => {};
    this._eventHandlers.add(handler);
    return () => this._eventHandlers.delete(handler);
  }

  _emitEvent(msg) {
    for (const fn of this._eventHandlers) {
      try {
        fn(msg);
      } catch (e) {
        if (this.onLog) this.onLog('warn', `Event handler error: ${e?.message || e}`);
      }
    }
  }

  handleLine(line) {
    const trimmed = String(line || '').trim();
    if (!trimmed.startsWith('{')) return;
    let msg;
    try {
      msg = JSON.parse(trimmed);
    } catch {
      return;
    }
    if (msg.id == null) {
      if (typeof msg.ev === 'string' && msg.ev) {
        this._emitEvent(msg);
      }
      return;
    }
    const pend = this._pending.get(msg.id);
    if (!pend) return;
    this._pending.delete(msg.id);
    clearTimeout(pend.timer);
    if (msg.ok === false) {
      const err = new Error(msg.error?.message || msg.error?.code || 'RPC error');
      err.code = msg.error?.code || 'error';
      pend.reject(err);
    } else {
      pend.resolve(msg.result ?? msg);
    }
  }

  async subscribe(topics, opts = {}) {
    const list = Array.isArray(topics) ? topics : [topics];
    return this.callRetryBusy('sys.sub', { events: list }, opts);
  }

  async unsubscribe(topics, opts = {}) {
    const list = Array.isArray(topics) ? topics : [topics];
    return this.callRetryBusy('sys.unsub', { events: list }, opts);
  }

  abortAll(reason = 'Transport disconnected') {
    for (const [id, pend] of this._pending) {
      clearTimeout(pend.timer);
      pend.reject(new Error(reason));
      this._pending.delete(id);
    }
  }

  async call(op, params = {}, timeoutMs = 15000) {
    const id = this._nextId++;
    const payload = JSON.stringify({ id, op, params });
    const rspPromise = new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this._pending.delete(id);
        reject(new Error(`RPC timeout waiting for ${op} (id=${id})`));
      }, timeoutMs);
      this._pending.set(id, { resolve, reject, timer });
    });
    try {
      await this._sendLine(payload);
    } catch (e) {
      const pend = this._pending.get(id);
      if (pend) {
        clearTimeout(pend.timer);
        this._pending.delete(id);
      }
      throw e;
    }
    return rspPromise;
  }

  async callRetryBusy(op, params = {}, { retries = 15, timeoutMs = 15000 } = {}) {
    for (let attempt = 0; attempt <= retries; attempt++) {
      try {
        const res = await this.call(op, params, timeoutMs);
        if (this.paceMs > 0) await sleep(this.paceMs);
        return res;
      } catch (e) {
        if (isBusyError(e) && attempt < retries) {
          await sleep(Math.min(250, 30 * (attempt + 1)));
          continue;
        }
        throw e;
      }
    }
    throw new Error(`${op}: device stayed busy`);
  }
}

// ---- 1. USB Serial (WebSerial) JSON-RPC Transport ----

export class SerialRpcTransport {
  constructor({ onLog = null } = {}) {
    this.kind = 'serial';
    this.port = null;
    this.baudRate = 115200;
    this._reader = null;
    this._readLoop = null;
    this._closing = false;
    this._rxBuf = new Uint8Array(0);
    this._writeQueue = Promise.resolve();
    this.onLog = onLog;
    this.rpc = new LineRpcClient({
      sendLine: (line) => this._sendLine(line),
      maxChunkBytes: 480,
      paceMs: 2,
      onLog,
    });
  }

  get connected() {
    return !!(this.port && !this._closing);
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  async connect({ port = null, baudRate = 115200, autoPickKnown = false } = {}) {
    if (this.connected) await this.disconnect();
    if (!port) {
      if (!globalThis.navigator?.serial) {
        throw new Error('WebSerial is not available in this browser. Use Chrome, Edge, or Brave.');
      }
      if (autoPickKnown && typeof globalThis.navigator.serial.getPorts === 'function') {
        const existing = await globalThis.navigator.serial.getPorts();
        if (existing.length === 1) {
          port = existing[0];
          this._log('info', 'Auto-reconnecting to previously authorized USB Serial port...');
        }
      }
      if (!port) {
        port = await globalThis.navigator.serial.requestPort({ filters: BTGW_SERIAL_FILTERS });
      }
    }

    this.baudRate = Number(baudRate) || 115200;
    await port.open({ baudRate: this.baudRate });
    if (typeof port.setSignals === 'function') {
      try {
        await port.setSignals({ dataTerminalReady: true, requestToSend: false });
      } catch {}
    }

    this.port = port;
    this._closing = false;
    this._rxBuf = new Uint8Array(0);
    this._readLoop = this._runReadLoop();
    this._log('ok', `Connected to BTGW over USB Serial @ ${this.baudRate} baud`);
  }

  async _runReadLoop() {
    const port = this.port;
    if (!port?.readable) return;
    try {
      this._reader = port.readable.getReader();
      while (!this._closing) {
        const { value, done } = await this._reader.read();
        if (done) break;
        if (value?.length) this._feed(value);
      }
    } catch (e) {
      if (!this._closing) this._log('sys', `Serial read ended: ${e?.message || e}`);
    } finally {
      try { this._reader?.releaseLock(); } catch {}
      this._reader = null;
      this.rpc.abortAll('Serial port disconnected');
    }
  }

  _feed(chunk) {
    const merged = new Uint8Array(this._rxBuf.length + chunk.length);
    merged.set(this._rxBuf, 0);
    merged.set(chunk, this._rxBuf.length);
    let start = 0;
    for (let i = 0; i < merged.length; i++) {
      if (merged[i] === 0x0a) {
        let end = i;
        if (end > start && merged[end - 1] === 0x0d) end--;
        if (end > start) {
          const text = textDec.decode(merged.subarray(start, end));
          const trimmed = text.trimStart();
          if (trimmed.startsWith('{')) this.rpc.handleLine(trimmed);
        }
        start = i + 1;
      }
    }
    this._rxBuf = start < merged.length ? merged.slice(start) : new Uint8Array(0);
    if (this._rxBuf.length > 16384) this._rxBuf = new Uint8Array(0);
  }

  _sendLine(line) {
    if (!this.connected || !this.port?.writable) {
      return Promise.reject(new Error('Serial port not connected'));
    }
    const bytes = textEnc.encode(line.endsWith('\n') ? line : line + '\n');
    const port = this.port;
    const p = this._writeQueue.then(async () => {
      if (!this.connected || this.port !== port) throw new Error('Serial port disconnected');
      const writer = port.writable.getWriter();
      try {
        await writer.write(bytes);
      } finally {
        writer.releaseLock();
      }
    });
    this._writeQueue = p.catch(() => {});
    return p;
  }

  call(op, params = {}, opts = {}) {
    return this.rpc.callRetryBusy(op, params, opts);
  }

  onEvent(handler) {
    return this.rpc.onEvent(handler);
  }

  subscribe(topics, opts = {}) {
    return this.rpc.subscribe(topics, opts);
  }

  unsubscribe(topics, opts = {}) {
    return this.rpc.unsubscribe(topics, opts);
  }

  async reboot() {
    this._log('info', 'Sending sys.reboot over USB Serial...');
    await this.call('sys.reboot', {}, { retries: 2, timeoutMs: 4000 }).catch(() => {});
    await sleep(250);
    await this.disconnect();
  }

  async disconnect() {
    this._closing = true;
    this.rpc.abortAll('Disconnected');
    try { await this._reader?.cancel(); } catch {}
    try { await this._readLoop; } catch {}
    const p = this.port;
    this.port = null;
    if (p) {
      if (typeof p.setSignals === 'function') {
        try { await p.setSignals({ dataTerminalReady: false, requestToSend: false }); } catch {}
      }
      try { await p.close(); } catch {}
    }
  }
}

// ---- 2. Bluetooth LE (WebBluetooth BLE NUS) JSON-RPC Transport ----

export class BleNusRpcTransport {
  constructor({ onLog = null } = {}) {
    this.kind = 'ble';
    this.device = null;
    this.server = null;
    this.nusRx = null;
    this.nusTx = null;
    this.bleWriteChunk = 180;
    this._nusBuf = '';
    this._nusDec = new TextDecoder();
    this._writeQueue = Promise.resolve();
    this._onNotifyBound = (ev) => this._onNotify(ev);
    this._onDiscBound = () => this.rpc.abortAll('BLE disconnected');
    this.onLog = onLog;
    this.rpc = new LineRpcClient({
      sendLine: (line) => this._sendLine(line),
      maxChunkBytes: 360, // 360 raw -> 480 b64 chars, safe for BLE NUS line buffer
      paceMs: 8,
      onLog,
    });
  }

  get connected() {
    return !!(this.device?.gatt?.connected && this.nusRx && this.nusTx);
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  async connect({ device = null } = {}) {
    if (!device) {
      if (!isWebBluetoothSupported()) {
        throw new Error('Web Bluetooth is not available in this browser. Use Chrome, Edge, or Brave on HTTPS or localhost.');
      }
      device = await globalThis.navigator.bluetooth.requestDevice({
        filters: [{ services: [NUS_SVC_UUID] }],
        optionalServices: [NUS_SVC_UUID],
      });
    }
    this.device = device;
    device.addEventListener('gattserverdisconnected', this._onDiscBound);
    this._log('info', `Connecting to BLE device "${device.name || device.id}"...`);

    const server = await device.gatt.connect();
    this.server = server;
    const svc = await server.getPrimaryService(NUS_SVC_UUID);
    const rx = await svc.getCharacteristic(NUS_RX_UUID);
    const tx = await svc.getCharacteristic(NUS_TX_UUID);
    tx.addEventListener('characteristicvaluechanged', this._onNotifyBound);
    await tx.startNotifications();

    this.nusRx = rx;
    this.nusTx = tx;
    this._nusBuf = '';
    this._log('ok', `Connected to ${device.name || 'BTGW'} over BLE NUS`);
  }

  _onNotify(ev) {
    const dv = ev.target.value;
    const chunk = this._nusDec.decode(
      new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength),
      { stream: true },
    );
    this._nusBuf += chunk;
    if (this._nusBuf.length > 32768) { this._nusBuf = ''; return; }
    let idx;
    while ((idx = this._nusBuf.indexOf('\n')) >= 0) {
      const line = this._nusBuf.slice(0, idx).replace(/\r$/, '');
      this._nusBuf = this._nusBuf.slice(idx + 1);
      if (line) this.rpc.handleLine(line);
    }
  }

  async _writeChunked(bytes) {
    let step = this.bleWriteChunk;
    for (let off = 0; off < bytes.length;) {
      const slice = bytes.subarray(off, Math.min(bytes.length, off + step));
      let ok = false;
      for (let attempt = 0; attempt < 4; attempt++) {
        try {
          if (this.nusRx.writeValueWithResponse) await this.nusRx.writeValueWithResponse(slice);
          else if (this.nusRx.writeValue) await this.nusRx.writeValue(slice);
          else await this.nusRx.writeValueWithoutResponse(slice);
          ok = true;
          break;
        } catch (e) {
          if (/in progress/i.test(String(e?.message || e)) && attempt < 3) {
            await sleep(40 * (attempt + 1));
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
      if (ok) off += slice.length;
    }
  }

  _sendLine(line) {
    if (!this.connected) return Promise.reject(new Error('BLE NUS not connected'));
    const bytes = textEnc.encode(line.endsWith('\n') ? line : line + '\n');
    const p = this._writeQueue.then(() => this._writeChunked(bytes));
    this._writeQueue = p.catch(() => {});
    return p;
  }

  call(op, params = {}, opts = {}) {
    return this.rpc.callRetryBusy(op, params, opts);
  }

  onEvent(handler) {
    return this.rpc.onEvent(handler);
  }

  subscribe(topics, opts = {}) {
    return this.rpc.subscribe(topics, opts);
  }

  unsubscribe(topics, opts = {}) {
    return this.rpc.unsubscribe(topics, opts);
  }

  async reboot() {
    this._log('info', 'Sending sys.reboot over BLE NUS...');
    await this.call('sys.reboot', {}, { retries: 2, timeoutMs: 4000 }).catch(() => {});
    await sleep(250);
    await this.disconnect();
  }

  async disconnect() {
    this.rpc.abortAll('BLE disconnected');
    if (this.nusTx) {
      try { this.nusTx.removeEventListener('characteristicvaluechanged', this._onNotifyBound); } catch {}
    }
    if (this.device) {
      try { this.device.removeEventListener('gattserverdisconnected', this._onDiscBound); } catch {}
      if (this.device.gatt?.connected) {
        try { this.device.gatt.disconnect(); } catch {}
      }
    }
    this.nusRx = null;
    this.nusTx = null;
    this.server = null;
  }
}

// ---- 3. USB CDC-NCM / LAN Network (HTTP + WebSocket) Transport ----

export class HttpWsTransport {
  constructor({ host = '192.168.8.1', fetchImpl = null, WebSocketImpl = null, onLog = null } = {}) {
    this.kind = 'http';
    this.host = String(host || '192.168.8.1').trim().replace(/^https?:\/\//i, '').replace(/\/+$/, '');
    this._fetch = fetchImpl || globalThis.fetch?.bind(globalThis);
    this._customFetch = !!fetchImpl;
    this._WS = WebSocketImpl || globalThis.WebSocket;
    this.onLog = onLog;
    this._ws = null;
    this._wsRpc = null;
    this._eventHandlers = new Set();
    this._subscribedTopics = new Set();
  }

  get baseUrl() {
    return `http://${this.host}`;
  }

  get wsUrl() {
    return `ws://${this.host}/ws`;
  }

  get connected() {
    return !!(this._ws && this._ws.readyState === 1);
  }

  _log(level, msg) {
    if (this.onLog) this.onLog(level, msg);
  }

  onEvent(handler) {
    if (typeof handler !== 'function') return () => {};
    this._eventHandlers.add(handler);
    return () => this._eventHandlers.delete(handler);
  }

  async connectWs({ timeoutMs = 6000 } = {}) {
    if (this.connected) return this;
    if (!this._WS) throw new Error('WebSocket is not available in this environment');
    this._closeWsOnly();

    const ws = new this._WS(this.wsUrl);
    const rpc = new LineRpcClient({
      sendLine: (line) => {
        if (!this._ws || this._ws.readyState !== 1) {
          return Promise.reject(new Error('WebSocket not connected'));
        }
        this._ws.send(line);
        return Promise.resolve();
      },
      maxChunkBytes: 1200,
      paceMs: 0,
      onLog: this.onLog,
    });
    rpc.onEvent((ev) => {
      for (const fn of this._eventHandlers) {
        try { fn(ev); } catch {}
      }
    });

    await new Promise((resolve, reject) => {
      let settled = false;
      const timer = setTimeout(() => {
        if (settled) return;
        settled = true;
        try { ws.close(); } catch {}
        reject(new Error(`WebSocket connect timeout (${this.wsUrl})`));
      }, timeoutMs);

      ws.addEventListener('open', () => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        this._ws = ws;
        this._wsRpc = rpc;
        resolve();
      });
      ws.addEventListener('message', (ev) => {
        rpc.handleLine(String(ev.data || ''));
      });
      ws.addEventListener('close', () => {
        if (this._ws === ws) {
          this._ws = null;
          this._wsRpc = null;
        }
        rpc.abortAll('WebSocket closed');
      });
      ws.addEventListener('error', () => {
        if (!settled) {
          settled = true;
          clearTimeout(timer);
          reject(new Error(`Cannot connect to ${this.wsUrl}`));
        }
      });
    });

    if (this._subscribedTopics.size > 0) {
      await rpc.subscribe([...this._subscribedTopics]).catch(() => {});
    }
    return this;
  }

  async reconnect({ timeoutMs = 6000 } = {}) {
    this._closeWsOnly();
    return this.connectWs({ timeoutMs });
  }

  _closeWsOnly() {
    if (this._wsRpc) {
      this._wsRpc.abortAll('Reconnecting');
      this._wsRpc = null;
    }
    if (this._ws) {
      const ws = this._ws;
      this._ws = null;
      try { ws.close(); } catch {}
    }
  }

  async subscribe(topics, opts = {}) {
    const list = Array.isArray(topics) ? topics : [topics];
    for (const t of list) this._subscribedTopics.add(t);
    if (!this.connected && this._WS) {
      await this.connectWs({ timeoutMs: opts?.timeoutMs || 6000 });
    }
    if (this._wsRpc) {
      return this._wsRpc.subscribe(list, opts);
    }
    return { subscribed: list };
  }

  async unsubscribe(topics, opts = {}) {
    const list = Array.isArray(topics) ? topics : [topics];
    for (const t of list) this._subscribedTopics.delete(t);
    if (this._wsRpc && this.connected) {
      return this._wsRpc.unsubscribe(list, opts);
    }
    return { unsubscribed: list };
  }

  async call(op, params = {}, opts = {}) {
    const timeoutMs = typeof opts === 'number' ? opts : (opts?.timeoutMs || 8000);
    if (this._wsRpc && this.connected) {
      return this._wsRpc.callRetryBusy(op, params, { timeoutMs, retries: opts?.retries ?? 5 });
    }
    return this.wsCall(op, params, timeoutMs);
  }

  async probe() {
    const res = await this.wsCall('sys.info', {}, 6000);
    this._log('ok', `Reached BTGW at ${this.host}${res?.version ? ` (v${res.version})` : ''}`);
    return res;
  }

  async wsCall(op, params = {}, timeoutMs = 8000) {
    if (this._WS) {
      try {
        return await this._wsSingleCall(op, params, timeoutMs);
      } catch (wsErr) {
        this._log('sys', `WS call ${op} failed (${wsErr.message}); trying HTTP /api/op fallback...`);
      }
    }
    const resp = await this._fetch(`${this.baseUrl}/api/op`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ id: 1, op, params }),
    });
    const body = await resp.json().catch(() => ({}));
    if (!resp.ok || body.ok === false) {
      throw new Error(body?.error?.message || body?.error || `HTTP ${resp.status}`);
    }
    return body.result ?? body;
  }

  _wsSingleCall(op, params, timeoutMs) {
    return new Promise((resolve, reject) => {
      const ws = new this._WS(this.wsUrl);
      let settled = false;
      const done = (fn, val) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        try { ws.close(); } catch {}
        fn(val);
      };
      const timer = setTimeout(() => done(reject, new Error(`WebSocket timeout (${this.wsUrl})`)), timeoutMs);
      ws.addEventListener('open', () => {
        ws.send(JSON.stringify({ id: 1, op, params }));
      });
      ws.addEventListener('message', (ev) => {
        let msg;
        try { msg = JSON.parse(String(ev.data || '')); } catch { return; }
        if (msg.id !== 1) return;
        if (msg.ok === false) {
          done(reject, new Error(msg.error?.message || msg.error?.code || 'RPC error'));
        } else {
          done(resolve, msg.result ?? msg);
        }
      });
      ws.addEventListener('error', () => done(reject, new Error(`Cannot connect to ${this.wsUrl}`)));
    });
  }

  async postTarRaw(tarBytes, { onProgress = null } = {}) {
    const start = Date.now();
    // Use XMLHttpRequest in browser when available so we get live upload progress events
    if (typeof globalThis.XMLHttpRequest === 'function' && this._fetch === globalThis.fetch?.bind(globalThis)) {
      return new Promise((resolve, reject) => {
        const xhr = new globalThis.XMLHttpRequest();
        xhr.open('POST', `${this.baseUrl}/api/fs/tar`, true);
        xhr.setRequestHeader('Content-Type', 'application/x-tar');
        xhr.upload.onprogress = (ev) => {
          if (!onProgress || !ev.lengthComputable) return;
          const elapsedS = Math.max(0.05, (Date.now() - start) / 1000);
          const bps = ev.loaded / elapsedS;
          onProgress({
            phase: 'deploying',
            doneBytes: ev.loaded,
            totalBytes: ev.total,
            pct: (ev.loaded / ev.total) * 100,
            bps,
            etaS: bps > 0 ? (ev.total - ev.loaded) / bps : 0,
            detail: 'Streaming archive to POST /api/fs/tar',
          });
        };
        xhr.onload = () => {
          let json = {};
          try { json = JSON.parse(xhr.responseText || '{}'); } catch {}
          if (xhr.status >= 200 && xhr.status < 300 && json.ok !== false) {
            resolve(json);
          } else {
            reject(new Error(json.error || `HTTP ${xhr.status}`));
          }
        };
        xhr.onerror = () => reject(new Error(`Network error posting to ${this.baseUrl}/api/fs/tar`));
        xhr.send(tarBytes);
      });
    }

    const resp = await this._fetch(`${this.baseUrl}/api/fs/tar`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-tar' },
      body: tarBytes,
    });
    const json = await resp.json().catch(() => ({}));
    if (!resp.ok || json.ok === false) {
      throw new Error(json.error || `HTTP ${resp.status}`);
    }
    if (onProgress) {
      onProgress({
        phase: 'deploying',
        doneBytes: tarBytes.length,
        totalBytes: tarBytes.length,
        pct: 100,
        bps: tarBytes.length / Math.max(0.05, (Date.now() - start) / 1000),
        etaS: 0,
        detail: 'Streamed via POST /api/fs/tar',
      });
    }
    return json;
  }

  async putFile(path, bytes) {
    const clean = String(path || '').replace(/^\/+/, '');
    const resp = await this._fetch(`${this.baseUrl}/api/fs/${clean}`, {
      method: 'PUT',
      headers: { 'Content-Type': 'application/octet-stream' },
      body: bytes,
    });
    const json = await resp.json().catch(() => ({}));
    if (!resp.ok || json.ok === false) {
      throw new Error(`PUT /api/fs/${clean}: ${json.error || `HTTP ${resp.status}`}`);
    }
    return json;
  }

  async postOtaRaw(tarBytes, queryParams = {}, onProgress = null) {
    const progressCb = typeof onProgress === 'function' ? onProgress : onProgress?.onProgress || null;
    const qs = new URLSearchParams();
    for (const [k, v] of Object.entries(queryParams || {})) {
      if (v === undefined || v === null || v === '') continue;
      qs.set(k, typeof v === 'boolean' ? (v ? '1' : '0') : String(v));
    }
    const qstr = qs.toString();
    const url = `${this.baseUrl}/api/ota${qstr ? `?${qstr}` : ''}`;
    const start = Date.now();

    const makeHttpErr = (status, json) => {
      const code = json?.error || `http_${status}`;
      const detail = json?.step_id
        ? `${code} (step=${json.step_id}${json.dst ? `, dst=${json.dst}` : ''})`
        : (json?.message || json?.error || `HTTP ${status}`);
      const err = new Error(`POST /api/ota failed: ${detail}`);
      err.status = status;
      err.code = code;
      err.body = json || {};
      if (json?.step_id) err.stepId = json.step_id;
      if (json?.dst) err.dst = json.dst;
      return err;
    };

    if (typeof globalThis.XMLHttpRequest === 'function' && !this._customFetch) {
      return new Promise((resolve, reject) => {
        const xhr = new globalThis.XMLHttpRequest();
        xhr.open('POST', url, true);
        xhr.setRequestHeader('Content-Type', 'application/x-tar');
        xhr.upload.onprogress = (ev) => {
          if (!progressCb || !ev.lengthComputable) return;
          const elapsedS = Math.max(0.05, (Date.now() - start) / 1000);
          const bps = ev.loaded / elapsedS;
          progressCb({
            phase: 'uploading',
            doneBytes: ev.loaded,
            totalBytes: ev.total,
            pct: (ev.loaded / ev.total) * 100,
            bps,
            etaS: bps > 0 ? (ev.total - ev.loaded) / bps : 0,
            detail: 'Streaming OTA package to POST /api/ota',
          });
        };
        xhr.onload = () => {
          let json = {};
          try { json = JSON.parse(xhr.responseText || '{}'); } catch {}
          if (xhr.status >= 200 && xhr.status < 300 && json.ok !== false) {
            resolve(json);
          } else {
            reject(makeHttpErr(xhr.status, json));
          }
        };
        xhr.onerror = () => reject(new Error(`Network error posting to ${url}`));
        xhr.send(tarBytes);
      });
    }

    const resp = await this._fetch(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-tar' },
      body: tarBytes,
    });
    const json = await resp.json().catch(() => ({}));
    if (!resp.ok || json.ok === false) {
      throw makeHttpErr(resp.status, json);
    }
    if (progressCb) {
      progressCb({
        phase: 'uploading',
        doneBytes: tarBytes.length,
        totalBytes: tarBytes.length,
        pct: 100,
        bps: tarBytes.length / Math.max(0.05, (Date.now() - start) / 1000),
        etaS: 0,
        detail: 'Streamed via POST /api/ota',
      });
    }
    return json;
  }

  async putSdFile(relPath, bytes, onProgress = null) {
    const progressCb = typeof onProgress === 'function' ? onProgress : onProgress?.onProgress || null;
    const clean = String(relPath || '').replace(/^sd:\/*/i, '').replace(/^\/+/, '');
    const url = `${this.baseUrl}/api/sd/files/${clean}`;
    const start = Date.now();

    if (typeof globalThis.XMLHttpRequest === 'function' && !this._customFetch) {
      return new Promise((resolve, reject) => {
        const xhr = new globalThis.XMLHttpRequest();
        xhr.open('PUT', url, true);
        xhr.setRequestHeader('Content-Type', 'application/octet-stream');
        xhr.upload.onprogress = (ev) => {
          if (!progressCb || !ev.lengthComputable) return;
          const elapsedS = Math.max(0.05, (Date.now() - start) / 1000);
          const bps = ev.loaded / elapsedS;
          progressCb({
            phase: 'staging',
            doneBytes: ev.loaded,
            totalBytes: ev.total,
            pct: (ev.loaded / ev.total) * 100,
            bps,
            etaS: bps > 0 ? (ev.total - ev.loaded) / bps : 0,
            detail: `Staging sd:/${clean}`,
          });
        };
        xhr.onload = () => {
          let json = {};
          try { json = JSON.parse(xhr.responseText || '{}'); } catch {}
          if (xhr.status >= 200 && xhr.status < 300 && json.ok !== false) {
            resolve(json);
          } else {
            reject(new Error(`PUT /api/sd/files/${clean}: ${json.error || `HTTP ${xhr.status}`}`));
          }
        };
        xhr.onerror = () => reject(new Error(`Network error uploading to ${url}`));
        xhr.send(bytes);
      });
    }

    const resp = await this._fetch(url, {
      method: 'PUT',
      headers: { 'Content-Type': 'application/octet-stream' },
      body: bytes,
    });
    const json = await resp.json().catch(() => ({}));
    if (!resp.ok || json.ok === false) {
      throw new Error(`PUT /api/sd/files/${clean}: ${json.error || `HTTP ${resp.status}`}`);
    }
    if (progressCb) {
      progressCb({
        phase: 'staging',
        doneBytes: bytes.length,
        totalBytes: bytes.length,
        pct: 100,
        bps: bytes.length / Math.max(0.05, (Date.now() - start) / 1000),
        etaS: 0,
        detail: `Staged sd:/${clean}`,
      });
    }
    return json;
  }

  async reboot() {
    this._log('info', `Sending sys.reboot to ${this.wsUrl}...`);
    await this.call('sys.reboot', {}, 5000).catch(() => {});
  }

  async disconnect() {
    this._closeWsOnly();
  }
}

// ---- Unified Streamable TAR Deployer ----

/**
 * Deploy a `.tar` or `.tar.gz` archive over ANY BTGW transport (HTTP, Serial, BLE NUS).
 *
 * - Automatically decompresses `.tar.gz` in the browser first.
 * - Over HTTP: streams raw `.tar` via POST /api/fs/tar (or per-file PUT /api/fs/<path>
 *   when `allowCfg` is true / archive contains `cfg/` files, since HTTP /api/fs/tar
 *   forbids `cfg/` on firmware).
 * - Over RPC (Serial / BLE NUS): prefers native streaming `fs.untar.begin`/`chunk`/`end`;
 *   if target firmware doesn't implement `fs.untar.begin`, automatically falls back to
 *   client-side `parseTar()` → paced chunked `fs.write`.
 */
export async function deployTarArchive(transport, tarOrGzBytes, {
  label = 'archive.tar',
  allowCfg = false,
  onProgress = null,
  onLog = null,
} = {}) {
  const log = (lvl, msg) => { if (onLog) onLog(lvl, msg); };

  const rawTar = await maybeGunzip(tarOrGzBytes);
  const parsed = parseTar(rawTar);
  const hasCfgFiles = parsed.files.some((f) => f.path === 'cfg' || f.path.startsWith('cfg/'));
  const start = Date.now();

  const emit = (doneBytes, totalBytes, detail) => {
    if (!onProgress) return;
    const elapsedS = Math.max(0.05, (Date.now() - start) / 1000);
    const bps = doneBytes / elapsedS;
    onProgress({
      phase: 'deploying',
      doneBytes,
      totalBytes,
      pct: totalBytes > 0 ? Math.min(100, (doneBytes / totalBytes) * 100) : 100,
      bps,
      etaS: bps > 0 && totalBytes > doneBytes ? (totalBytes - doneBytes) / bps : 0,
      detail,
    });
  };

  // --- Path A: HTTP transport ---
  if (transport.kind === 'http') {
    if (hasCfgFiles || allowCfg) {
      // HTTP POST /api/fs/tar deliberately blocks cfg/ on firmware; PUT /api/fs/<path> writes cfg/ cleanly!
      log('info', `Deploying ${label} (${parsed.files.length} file(s)) via HTTP PUT /api/fs/...`);
      let done = 0;
      const total = Math.max(1, parsed.totalBytes);
      for (const f of parsed.files) {
        emit(done, total, f.path);
        await transport.putFile(f.path, f.data);
        done += f.data.length;
        emit(done, total, f.path);
      }
      log('ok', `Deployed ${label}: ${parsed.files.length} file(s), ${(parsed.totalBytes / 1024).toFixed(1)} KB via PUT /api/fs`);
      return { mode: 'http-put', files: parsed.files.length, bytes: parsed.totalBytes };
    }

    log('info', `Streaming ${label} (${(rawTar.length / 1024).toFixed(1)} KB) via POST /api/fs/tar...`);
    const res = await transport.postTarRaw(rawTar, { onProgress });
    log('ok', `Streamed ${label}: ${res.files ?? parsed.files.length} file(s), ${((res.bytes ?? parsed.totalBytes) / 1024).toFixed(1)} KB`);
    return { mode: 'http-untar', files: res.files ?? parsed.files.length, bytes: res.bytes ?? parsed.totalBytes };
  }

  // --- Path B: RPC transport (USB Serial / BLE NUS) ---
  // Try native streaming fs.untar.begin first
  let useNativeUntar = false;
  let chunkSize = transport.rpc?.maxChunkBytes || 360;
  try {
    const beginRes = await transport.call('fs.untar.begin', { allow_cfg: allowCfg || hasCfgFiles, force: true });
    useNativeUntar = true;
    if (beginRes?.max_chunk && Number(beginRes.max_chunk) > 0) {
      chunkSize = Math.min(chunkSize, Number(beginRes.max_chunk));
    }
    // Align chunk size to multiple of 3 for clean base64 encoding
    chunkSize = Math.max(48, Math.floor(chunkSize / 3) * 3);
    log('info', `Using native streaming fs.untar.* (${chunkSize} B/chunk) for ${label}...`);
  } catch (e) {
    if (!isUnknownOpError(e)) {
      throw e;
    }
    log('info', `Target firmware lacks fs.untar.begin — using client-side streaming untar → fs.write fallback for ${label}`);
  }

  if (useNativeUntar) {
    try {
      let sent = 0;
      for (let off = 0; off < rawTar.length; off += chunkSize) {
        const slice = rawTar.subarray(off, Math.min(rawTar.length, off + chunkSize));
        const res = await transport.call('fs.untar.chunk', { data: bytesToBase64(slice) });
        sent += slice.length;
        emit(sent, rawTar.length, `${label} (${res?.files ?? 0} files extracted)`);
      }
      const endRes = await transport.call('fs.untar.end', {});
      log('ok', `Streamed ${label}: ${endRes?.files ?? parsed.files.length} file(s), ${((endRes?.bytes ?? parsed.totalBytes) / 1024).toFixed(1)} KB (native fs.untar)`);
      return { mode: 'rpc-untar', files: endRes?.files ?? parsed.files.length, bytes: endRes?.bytes ?? parsed.totalBytes };
    } catch (err) {
      await transport.call('fs.untar.abort', {}).catch(() => {});
      throw err;
    }
  }

  // --- Path C: Fallback client-side untar → chunked fs.write ---
  const writeStep = Math.max(48, Math.floor((transport.rpc?.maxChunkBytes || 360) / 3) * 3);
  const totalBytes = Math.max(1, parsed.totalBytes);
  let doneBytes = 0;

  for (let fi = 0; fi < parsed.files.length; fi++) {
    const f = parsed.files[fi];
    const progressLabel = `[${fi + 1}/${parsed.files.length}] ${f.path}`;
    if (f.data.length === 0) {
      emit(doneBytes, totalBytes, progressLabel);
      await transport.call('fs.write', { path: f.path, offset: 0, truncate: true, data: '' });
      continue;
    }
    for (let off = 0; off < f.data.length; off += writeStep) {
      const slice = f.data.subarray(off, Math.min(f.data.length, off + writeStep));
      await transport.call('fs.write', {
        path: f.path,
        offset: off,
        truncate: off === 0,
        data: bytesToBase64(slice),
      });
      doneBytes += slice.length;
      emit(doneBytes, totalBytes, progressLabel);
    }
  }

  log('ok', `Deployed ${label}: ${parsed.files.length} file(s), ${(parsed.totalBytes / 1024).toFixed(1)} KB (fs.write fallback)`);
  return { mode: 'rpc-fs-write', files: parsed.files.length, bytes: parsed.totalBytes };
}
