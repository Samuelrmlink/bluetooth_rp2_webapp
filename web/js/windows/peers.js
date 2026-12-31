// One Tools heading per other board heard on _btgw._tcp.
//
// Every board gets Editor [<name>] and Console [<name>]. Scanner, GATT, and
// GATT Events are added when that board's sys.info says it has LE. Hardware
// is added when it lists the io module. The heading is "Tools [<name>]".
// The page's own Tools heading is unchanged; those rows gain [Local] only
// while one of these windows is registered.
//
// The editor is this same page in an iframe, because a second EditorWindow
// would reuse the editor's dialog ids. The frame opens /ws and pins `node`
// to this board. Every other window shares the outer page's /ws and sends
// the same `node`. Nothing dials /ws/peer/<name>.

import { Bus } from '../bus.js';
import { DeviceStore } from '../gattdb.js';
import { GattLog } from '../gattlog.js';
import { DeviceHost } from '../devices/host.js';
import { SmpClient, WsSmpAdapter } from '../smp.js';
import { createWsFsBackend, createSmpFsBackend, getTargetHost, isBleFs, mimeForPath } from '../fs.js';
import { isGz, isGzipBytes, gunzipBytes } from '../gz.js';
import { boardAssetUrl, clearBoardModuleCache, importBoardModule, readHostedLocalLibText } from '../board_import.js';
import { TransferPacer } from '../xfer/pacer.js';
import { downloadBoardFile, readPacedBoardAsset } from '../xfer/downloader.js';
import { loadExtensions, unloadExtensions } from '../extensions.js';
import { startUiHost, compareVersions } from '../uihost.js';
import { ConsoleWindow } from './console.js';
import { ScannerWindow } from './scanner.js';
import { GattWindow } from './gatt.js';
import { GattEventsWindow } from './gattevents.js';
import { HardwareWindow } from './hardware.js';
import { peerRoles, roleTitle, scopeOf, toolGroup } from './peercaps.js';
import { applyPeerMap } from './peertrack.js';

const SAFETY_MS = 60000;
const REFRESH_RETRY_MS = [3000, 6000, 12000, SAFETY_MS];
const LEARN_BACKOFF_MS = [2000, 4000, 8000, 16000, 30000];
const PEER_HTTP_TIMEOUT_MS = 5000;

const TOOLS = {
  console: ConsoleWindow,
  scanner: ScannerWindow,
  gatt: GattWindow,
  'gatt-events': GattEventsWindow,
  hardware: HardwareWindow,
};

export function editorTitle(name) {
  return roleTitle('Editor', name);
}

function waitOpen(ws, ms = 4000) {
  if (ws.connected) return Promise.resolve();
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { off(); reject(new Error('timed out')); }, ms);
    const off = ws.on('_open', () => { clearTimeout(timer); off(); resolve(); });
  });
}

function usePeerBridge(app) {
  return !!(
    !app?.prefs?.preferHttpBulk
    || isBleFs()
    || app?.bleLink?.connected
    || app?.serialLink?.connected
    || app?.ws?.transport === 'ble'
    || app?.ws?.transport === 'serial'
    || app?.hostedMode
    || getTargetHost()
  );
}

// The app object a remote window sees. devices and the GATT log are that
// board's, so its scanner cannot show the page's own radio. Prefs start as
// a copy and stay here: writing them through would replace the local
// scanner's saved filters.
class PeerApp {
  constructor(session) {
    this._s = session;
    this._app = session.app;
    this.ws = session.ws;
    this.bus = session.bus;
    this.peerName = session.name;
    this.peerFs = session.peerFs;
    this.devices = session.devices;
    this.gattLog = session.gattLog;
    this.prefs = { ...session.app.prefs };
    this.popover = session.app.popover;
  }

  get tabsMode() { return this._app.tabsMode; }
  get wm() { return this._app._layout || this._app.wm || null; }
  get windows() { return this._app.windows; }
  get features() { return this._app.features; }
  get keys() { return this._app.keys; }
  get ui() { return this._app.ui || null; }
  startJob(title, opts) { return this._app.startJob?.(title, opts) || null; }
  get sysInfo() { return this._s.info || null; }
  get pexUi() { return this._s.uiHost || null; }
  get deviceHost() { return this._s.deviceHost || null; }

  _scopeId(id) {
    const s = String(id || '');
    const suffix = `@${this._s.name}`;
    return s.endsWith(suffix) ? s : `${s}${suffix}`;
  }

  boardAssetUrl(path, opts = {}) {
    return boardAssetUrl(path, {
      ...opts,
      app: this._s.app,
      peer: this._s.name,
      ws: this._s.ws,
      fallbackFs: this._s.peerSmpFs,
      readBlobFn: opts.readBlobFn || ((p, cb) => this._s.readPeerBlobFast(p, cb)),
      cacheScope: opts.cacheScope ?? `peer:${this._s.name}`,
      forceBoardFetch: opts.forceBoardFetch ?? true,
    });
  }

  importBoardModule(entry, opts = {}) {
    const doImport = this._s.host?._importBoardModule || importBoardModule;
    return doImport(entry, {
      ...opts,
      app: this._s.app,
      peer: this._s.name,
      ws: this._s.ws,
      fallbackFs: this._s.peerSmpFs,
      readTextFn: opts.readTextFn || ((p, cb) => this._s.readPeerTextFast(p, cb)),
      readLocalTextFn: opts.readLocalTextFn || ((p, cb) => this._s.readLocalLibTextFast(p, cb)),
      cacheScope: opts.cacheScope ?? `peer:${this._s.name}`,
      forceBoardFetch: opts.forceBoardFetch ?? true,
    });
  }

  addWindow(id, opts = {}, mountFn) {
    const scopedId = this._scopeId(id);
    const baseTitle = opts?.title || String(id || scopedId);
    const titleTag = `[${this._s.name}]`;
    const title = baseTitle.includes(titleTag) ? baseTitle : roleTitle(baseTitle, this._s.name);
    const baseShort = opts?.short || baseTitle;
    const short = baseShort.includes(titleTag) ? baseShort : roleTitle(baseShort, this._s.name);
    const rawGroup = opts?.group;
    const group = !rawGroup || rawGroup === 'Tools'
      ? toolGroup(this._s.name)
      : (rawGroup.includes(titleTag) ? rawGroup : roleTitle(rawGroup, this._s.name));
    const meta = {
      ...opts,
      title,
      short,
      group,
      peer: this._s.name,
    };
    const session = this._s;
    const win = this._app.addWindow(scopedId, meta, (el) => {
      const w = typeof mountFn === 'function' ? mountFn(el) : null;
      if (!w || typeof w !== 'object') {
        let heldHere = false;
        return {
          onShow() {
            if (!heldHere) { heldHere = true; session.acquire(); }
          },
          onHide() {
            if (heldHere) { heldHere = false; session.release(); }
          },
          dispose() {
            if (heldHere) { heldHere = false; session.release(); }
          },
        };
      }
      const show = w.onShow?.bind(w);
      const hide = w.onHide?.bind(w);
      const disp = w.dispose?.bind(w);
      let heldHere = false;
      w.onShow = () => {
        if (!heldHere) {
          heldHere = true;
          session.acquire();
        }
        show?.();
      };
      w.onHide = () => {
        hide?.();
        if (heldHere) {
          heldHere = false;
          session.release();
        }
      };
      w.dispose = () => {
        if (heldHere) {
          heldHere = false;
          session.release();
        }
        disp?.();
      };
      return w;
    });
    session.trackExtraId(scopedId);
    return win;
  }

  removeWindow(id) {
    const scopedId = this._scopeId(id);
    const hasScoped = this._s.extraIds.has(scopedId) || this._app.windows?.has?.(scopedId);
    const target = hasScoped ? scopedId : id;
    this._s.untrackExtraId(scopedId);
    this._s.untrackExtraId(id);
    this._app.removeWindow?.(target);
  }

  window(id) {
    const scopedId = this._scopeId(id);
    return this._app.window?.(scopedId) ?? this._app.window?.(id) ?? null;
  }

  show(id) {
    const scopedId = this._scopeId(id);
    return this._app.show?.(scopedId) ?? this._app.show?.(id) ?? null;
  }

  openFile(path) {
    return this._app.openPeerFile?.(this._s.name, path);
  }

  registerDialog(d) { return this._app.registerDialog(d); }

  setPref(key, value) {
    this.prefs[key] = value;
    for (const id of this._s.toolIds) {
      this._app.windows.get(id)?.win.onPrefs?.(this.prefs);
    }
  }

  showDevice(addr) {
    this._app.show(`gatt@${this._s.name}`)?.showDevice(addr);
  }

  log(src, text, level = src === '!' ? 'error' : undefined) {
    this._app.window(`console@${this._s.name}`)?.add?.('info', src, text, level);
  }
}

class PeerSession {
  constructor(app, name, host = null) {
    this.app = app;
    this.name = name;
    this.host = host;
    this._httpProxyUnsupported = false;
    this.scope = scopeOf(name);
    this.info = null;
    this.toolIds = [];
    this.extraIds = new Set();
    this._rowIds = null;
    this.uiHost = null;
    this._scopes = [];
    this.held = 0;
    this.ws = app.ws.scope(name);
    this.bus = new Bus(this.ws);
    const smpAdapter = new WsSmpAdapter(this.ws, { maxFrameSize: 600 });
    this.peerSmp = new SmpClient(smpAdapter, { bufSize: 600 });
    this.peerSmpFs = createSmpFsBackend(this.peerSmp, { transport: 'ws' });
    this.peerFs = createWsFsBackend(this.ws, { transport: 'ws', fallback: this.peerSmpFs });
    this.devices = new DeviceStore().bind(this.ws);
    this.gattLog = new GattLog(500);
    this._gl = this.bus.owner();
    this._scopes.push(this._gl);
    this._gl.on('char.value', (d) => this.gattLog.add({
      addr: d.addr, id: d.id, uuid: d.uuid, src: d.source || 'notify', hex: d.value || '',
    }), { passive: true });
    this._gl.on('gatt.op_failed', (d) => this.gattLog.add({
      addr: d.addr,
      src: 'error',
      note: `${d.op} failed, ATT error 0x${Number(d.att_error).toString(16).padStart(2, '0')} (characteristic #${d.chr})`,
    }), { passive: true });
    this.facade = new PeerApp(this);
    this.deviceHost = new DeviceHost(this.facade);
    // The page socket is often already open when this board is first heard.
    this._up = !!this.ws.connected;
    this.ws.on('_open', () => {
      this._up = true;
      this._visibleCall('onConnect');
    });
    // A handshake that never opened is a retry, not a drop the Console
    // should announce. Park does not emit this event.
    this.ws.on('_close', () => {
      if (!this._up) return;
      this._up = false;
      this._visibleCall('onDisconnect');
    });
  }

  bindRowIds(ids) {
    this._rowIds = ids;
  }

  _canUseHttpProxy() {
    if (!this.app?.prefs?.preferHttpBulk) return false;
    if (this._httpProxyUnsupported || this.host?._httpProxyUnsupported) return false;
    if (usePeerBridge(this.app)) return false;
    if (typeof fetch !== 'function') return false;
    if (typeof location === 'undefined' || !location?.protocol) return false;
    return location.protocol === 'http:' || location.protocol === 'https:';
  }

  _wsViaLabel() {
    const t = this.app?.ws?.transport || this.ws?.transport || 'ws';
    if (t === 'ble') return 'BLE';
    if (t === 'serial') return 'Serial';
    return 'WS';
  }

  async _fetchPeerHttpBytes(path, onProgress = null) {
    if (!this._canUseHttpProxy()) return null;
    const cleanPath = String(path || '').replace(/^\/+/, '');
    if (!cleanPath || cleanPath.includes('..')) return null;
    const run = async () => {
      if (!this._canUseHttpProxy()) return null;
      const timeoutMs = this.host?._httpTimeoutMs ?? PEER_HTTP_TIMEOUT_MS;
      let proxyUnsupported = false;
      // Bounded HTTP Range slices via downloadBoardFile + TransferPacer so
      // peer_proxy & single-threaded ESP32 httpd slots are released between
      // slices and live telemetry/RPCs are never starved.
      const fetchWithTimeout = async (url, init = {}) => {
        const ctrl = typeof AbortController === 'function' ? new AbortController() : null;
        const outer = init.signal;
        const onOuter = () => { try { ctrl?.abort(); } catch {} };
        if (outer) {
          if (outer.aborted) onOuter();
          else outer.addEventListener('abort', onOuter, { once: true });
        }
        let timer = null;
        try {
          const res = await new Promise((resolve, reject) => {
            timer = setTimeout(() => {
              try { ctrl?.abort(); } catch {}
              reject(new Error('peer http timeout'));
            }, timeoutMs);
            fetch(url, { ...init, ...(ctrl ? { signal: ctrl.signal } : {}) }).then(resolve, reject);
          });
          if (res.status === 405 || res.status === 501) {
            proxyUnsupported = true;
            this._httpProxyUnsupported = true;
            if (this.host) this.host._httpProxyUnsupported = true;
          }
          return res;
        } finally {
          if (timer != null) clearTimeout(timer);
          outer?.removeEventListener?.('abort', onOuter);
        }
      };

      const tryRange = (rel) => downloadBoardFile({
        path: rel,
        peer: this.name,
        app: this.app,
        ws: this.app?.ws || this.ws,
        // Disable internal WS fallback here so readPeerTextFast can handle
        // .gz fallback first and then fall through to paced peerFs (WS + SMP).
        allowWsFallback: false,
        preferHttpBulk: true,
        paceMode: 'auto',
        fetchFn: fetchWithTimeout,
        onProgress,
      });

      try {
        let r = await tryRange(cleanPath);
        if (!r.ok && !proxyUnsupported && r.status === 404 && !isGz(cleanPath)) {
          r = await tryRange(`${cleanPath}.gz`);
        }
        if (!r.ok || !(r.bytes instanceof Uint8Array)) return null;
        let bytes = r.bytes;
        let decompressed = false;
        if (!isGz(cleanPath) && isGzipBytes(bytes)) {
          try {
            bytes = await gunzipBytes(bytes);
            decompressed = true;
          } catch {
            // Truncated or corrupt gzip body over HTTP proxy: discard and fall
            // back to reliable chunked WS fs.read instead of importing binary junk.
            return null;
          }
        }
        return { ok: true, bytes, decompressed, path: cleanPath, via: r.via || 'HTTP Range' };
      } catch {
        return null;
      }
    };
    return this.host?._withHttpSlot ? this.host._withHttpSlot(run) : run();
  }

  async readLocalLibTextFast(path, onProgress = null) {
    const cleanPath = String(path || '').replace(/^\/+/, '');
    if (!cleanPath.startsWith('js/libs/') || cleanPath.includes('..')) return { ok: false, status: 404 };
    // PC host webapp: stream directly from the local PC host (zero MCU traffic).
    if (this.app?.hostedMode) {
      return readHostedLocalLibText(cleanPath, { onProgress });
    }
    // MCU-hosted webapp: strictly respect app.prefs.preferHttpBulk!
    // - preferHttpBulk === true  -> bounded HTTP Range slices from local board
    // - preferHttpBulk === false -> paced WS fs.read from local board (0 extra HTTP sockets)
    // Falls back cleanly to peer if 404 (e.g. ESP32-C6 without tsgraph.js.gz).
    if (this.app?.ws && typeof this.app.ws.call === 'function') {
      return readPacedBoardAsset(cleanPath, {
        app: this.app,
        peer: '',
        paceMode: 'auto',
        onProgress,
      });
    }
    // Fallback for lightweight unit test fakes without app.ws.call when preferHttpBulk is true
    if (!this._canUseHttpProxy()) return { ok: false, status: 404 };
    try {
      let res = await fetch(`/${cleanPath}`, { cache: 'no-cache' });
      if (!res.ok && res.status === 404 && !isGz(cleanPath)) {
        res = await fetch(`/${cleanPath}.gz`, { cache: 'no-cache' });
      }
      if (!res.ok) return { ok: false, status: res.status };
      let bytes = new Uint8Array(await res.arrayBuffer());
      if (!isGz(cleanPath) && isGzipBytes(bytes)) {
        bytes = await gunzipBytes(bytes);
      }
      onProgress?.({ got: bytes.byteLength, total: bytes.byteLength, via: 'HTTP' });
      return { ok: true, text: new TextDecoder().decode(bytes), via: 'HTTP' };
    } catch {
      return { ok: false, status: 0 };
    }
  }

  async readPeerTextFast(path, onProgress = null) {
    const http = await this._fetchPeerHttpBytes(path, onProgress);
    if (http?.ok) {
      return { ok: true, text: new TextDecoder().decode(http.bytes), via: http.via || 'HTTP Range' };
    }
    const pacer = new TransferPacer({ mode: 'auto' });
    const detach = pacer.attachWs(this.app?.ws || this.ws);
    const via = this._wsViaLabel();
    try {
      return await this.peerFs.readText(path, {
        pacer,
        onProgress: onProgress ? (st) => onProgress({ ...st, via }) : undefined,
      });
    } finally {
      detach();
    }
  }

  async readPeerBlobFast(path, onProgress = null) {
    const http = await this._fetchPeerHttpBytes(path, onProgress);
    if (http?.ok) {
      const cleanPath = String(path || '').replace(/^\/+/, '');
      return { ok: true, blob: new Blob([http.bytes], { type: mimeForPath(cleanPath) }), via: http.via || 'HTTP Range' };
    }
    const pacer = new TransferPacer({ mode: 'auto' });
    const detach = pacer.attachWs(this.app?.ws || this.ws);
    const via = this._wsViaLabel();
    try {
      return await this.peerFs.readBlob(path, {
        pacer,
        onProgress: onProgress ? (st) => onProgress({ ...st, via }) : undefined,
      });
    } finally {
      detach();
    }
  }

  trackExtraId(id) {
    this.extraIds.add(id);
    if (this._rowIds && !this._rowIds.includes(id)) this._rowIds.push(id);
  }

  untrackExtraId(id) {
    this.extraIds.delete(id);
    if (this._rowIds) {
      const idx = this._rowIds.indexOf(id);
      if (idx >= 0) this._rowIds.splice(idx, 1);
    }
  }

  ctx(owner) {
    const bus = this.bus.owner();
    this._scopes.push(bus);
    return { app: this.facade, ws: this.ws, bus, owner, scope: this.scope };
  }

  acquire() {
    this.held++;
    if (this.held === 1) this.ws.unpark();
  }

  release() {
    this.held = Math.max(0, this.held - 1);
    if (this.held === 0) {
      // Park is not a drop. The next open is a fresh connect.
      this._up = false;
      this.ws.park();
    }
  }

  _visibleCall(method) {
    for (const id of this.toolIds) {
      const rec = this.app.windows.get(id);
      if (!rec?.el || rec.el.closest('#pane-park')) continue;
      rec.win[method]?.();
    }
  }

  dispose() {
    if (this.deviceHost) {
      this.deviceHost.dispose();
      this.deviceHost = null;
    }
    unloadExtensions(this.facade);
    if (this.uiHost) {
      this.uiHost.dispose();
      this.uiHost = null;
    }
    for (const id of [...this.extraIds]) {
      this.untrackExtraId(id);
      this.app.removeWindow?.(id);
    }
    clearBoardModuleCache('', `peer:${this.name}`);
    for (const scope of this._scopes) scope.dispose();
    this.devices.dispose();
    this.gattLog.dispose();
    this.ws.close();
  }
}

export class PeerHost {
  constructor(app, {
    importModule = null,
    maxHttp = 2,
    refreshRetryMs = REFRESH_RETRY_MS,
    httpTimeoutMs = PEER_HTTP_TIMEOUT_MS,
  } = {}) {
    this.app = app;
    this._importBoardModule = importModule;
    this._maxHttp = Math.max(1, Number(maxHttp) || 2);
    this._httpTimeoutMs = Math.max(50, Number(httpTimeoutMs) || PEER_HTTP_TIMEOUT_MS);
    this._refreshRetryMs = Array.isArray(refreshRetryMs) && refreshRetryMs.length
      ? refreshRetryMs
      : REFRESH_RETRY_MS;
    this._httpActive = 0;
    this._httpWaiters = [];
    this.peers = new Map();
    this._table = {};
    this._timer = null;
    this._retryTimer = null;
    this._refreshFails = 0;
    this._learnTimer = null;
    this._offPeer = null;
    this._flight = false;
    this._learning = false;
    this._enabled = true;
    this._httpProxyUnsupported = false;
    this._installBridge();
    app.ws.on('_open', () => {
      this._enabled = true;
      this._start();
    });
    app.ws.on('_close', () => this._stop());
    if (app.ws.connected) this._start();
  }

  async _withHttpSlot(fn) {
    if (this._httpActive < this._maxHttp) {
      this._httpActive++;
    } else {
      await new Promise((resolve) => this._httpWaiters.push(resolve));
    }
    try {
      return await fn();
    } finally {
      const next = this._httpWaiters.shift();
      if (next) {
        next();
      } else {
        this._httpActive = Math.max(0, this._httpActive - 1);
      }
    }
  }

  _usePeerBridge() {
    return usePeerBridge(this.app);
  }

  _installBridge() {
    if (typeof window === 'undefined') return;
    window.__btgwPeerBridge = (peerName) => {
      if (!this._usePeerBridge()) return null;
      const session = this.sessionFor(peerName);
      if (!session) return null;
      return {
        ws: session.ws,
        peerFs: session.peerFs,
        peerSmp: session.peerSmp,
        acquire: () => session.acquire(),
        release: () => session.release(),
      };
    };
  }

  get enabled() { return this._enabled; }

  setEnabled(on) {
    const next = !!on;
    this._enabled = next;
    if (!next) {
      this._stop();
      this._dropAll();
      return;
    }
    if (this.app.ws.connected) {
      this._start();
    }
  }

  _dropAll() {
    for (const [name, row] of [...this.peers]) {
      this._drop(name, row);
    }
    this._table = {};
    this._announce();
  }

  sessionFor(name) {
    return this.peers.get(name)?.session || null;
  }

  async reloadPlugin(prefixOrId, rev = null) {
    const out = [];
    for (const row of this.peers.values()) {
      const list = await row.session.deviceHost?.reloadPlugin?.(prefixOrId, rev);
      if (Array.isArray(list) && list.length) out.push(...list);
    }
    return out;
  }

  pauseEviction(ms = 15000) {
    for (const row of this.peers.values()) {
      row.session.deviceHost?.pauseEviction?.(ms);
    }
  }

  setSubCap(maskOrNull, opts = {}) {
    for (const row of this.peers.values()) {
      row.session.ws.setSubCap?.(maskOrNull, opts);
    }
  }

  _clearRetryTimer() {
    if (this._retryTimer != null) {
      clearTimeout(this._retryTimer);
      this._retryTimer = null;
    }
  }

  _start() {
    if (!this._enabled || this._timer) return;
    this._refreshFails = 0;
    this._clearRetryTimer();
    this._offPeer = this.app.ws.on('mdns.peer', (data) => {
      if (this._enabled) this._apply(data);
    });
    this._refresh();
    this._timer = setInterval(() => {
      if (!this._enabled) return;
      if (typeof document !== 'undefined' && document.hidden) return;
      this._refresh();
    }, SAFETY_MS);
    this._timer.unref?.();
  }

  _stop() {
    clearInterval(this._timer);
    this._timer = null;
    this._clearRetryTimer();
    this._refreshFails = 0;
    clearTimeout(this._learnTimer);
    this._learnTimer = null;
    this._offPeer?.();
    this._offPeer = null;
  }

  async _refresh() {
    if (this._flight || !this._enabled) return;
    this._clearRetryTimer();
    this._flight = true;
    let r;
    try {
      r = await this.app.ws.call('mdns.peers');
    } catch {
      // Not connected yet, timed out, or this image has no peer list.
      if (this._enabled && this.app.ws.connected) {
        const idx = Math.min(this._refreshFails, this._refreshRetryMs.length - 1);
        const delay = Math.min(this._refreshRetryMs[idx], SAFETY_MS);
        this._refreshFails++;
        this._clearRetryTimer();
        this._retryTimer = setTimeout(() => {
          this._retryTimer = null;
          if (!this._enabled || !this.app.ws.connected) return;
          this._refresh();
        }, delay);
        this._retryTimer.unref?.();
      }
      return;
    } finally {
      this._flight = false;
    }
    this._refreshFails = 0;
    this._clearRetryTimer();
    if (r?.enabled === false) {
      this.setEnabled(false);
      return;
    }
    if (!this._enabled) return;
    this._apply({ peers: Array.isArray(r?.peers) ? r.peers : [] });
  }

  // `msg` is one mdns.peer event, or `{ peers }` from mdns.peers.
  // A board with no address never gets a session. `down` removes one
  // immediately unless a tool window is on screen; the next snapshot
  // removes it once that window is gone.
  _apply(msg) {
    const next = applyPeerMap(this._table, msg, Date.now());
    const kept = { ...next.peers };
    for (const [name, row] of this.peers) {
      if (kept[name]) continue;
      if (this._onScreen(row) && this._table[name]) {
        kept[name] = this._table[name];
        continue;
      }
      this._drop(name, row);
    }
    for (const name of Object.keys(kept)) {
      if (this.peers.has(name)) continue;
      const session = new PeerSession(this.app, name, this);
      const row = {
        ids: [],
        session,
        info: null,
        fails: 0,
        nextTry: 0,
        offs: [],
        version: '',
        localVersion: '',
        newerThanLocal: false,
        get uiHost() { return this.session.uiHost; },
      };
      row.session.bindRowIds(row.ids);
      this.peers.set(name, row);
      this._addRoles(name, row, peerRoles(null));
    }
    this._table = kept;
    this._announce();
    this._scheduleLearn();
  }

  _announce() {
    const names = [...this.peers.keys()];
    const key = names.join('\n');
    if (key === this._announced) return;
    this._announced = key;
    this.app.peersChanged(names);
  }

  _onScreen(row) {
    return row.ids.some((id) => {
      const el = this.app.windows.get(id)?.el;
      return el && !el.closest('#pane-park');
    });
  }

  _addRoles(name, row, roles) {
    const group = toolGroup(name);
    const added = [];
    for (const role of roles) {
      const id = `${role.id}@${name}`;
      if (row.ids.includes(id)) continue;
      const title = roleTitle(role.title, name);
      if (role.id === 'editor') {
        this.app.addWindow(id, { title, short: title, group, peer: name }, (el) => this._view(el, name));
      } else {
        const Ctor = TOOLS[role.id];
        if (!Ctor) continue;
        this.app.addWindow(id, { title, short: title, group, peer: name }, (el) => this._mount(row.session, Ctor, id, el));
        row.session.toolIds.push(id);
      }
      row.ids.push(id);
      added.push(role.title);
    }
    if (added.length) this.app.log('mdns', `${group} — ${added.join(', ')}`);
  }

  // Read sys.info on the page socket, with this board's name in `node`.
  async _learn(name, row) {
    const borrowed = row.session.held === 0;
    if (borrowed) row.session.acquire();
    try {
      await waitOpen(row.session.ws, 4000);
      const info = await row.session.ws.call('sys.info');
      if (this.peers.get(name) !== row) return;
      row.info = info || {};
      row.session.info = row.info;
      this.app._notifyMissingTiles?.();
      row.fails = 0;
      row.nextTry = 0;

      const localVer = String(globalThis.btgwPack?.appVersion || this.app.sysInfo?.version || '').trim();
      const peerVer = String(row.info?.version || '').trim();
      row.version = peerVer;
      row.localVersion = localVer;
      row.newerThanLocal = !!(peerVer && localVer && compareVersions(peerVer, localVer) > 0);
      if (row.newerThanLocal) {
        const meta = this._table[name];
        const ip = meta?.ip || `${name}.local`;
        const port = Number(meta?.port) || 80;
        const url = port !== 80 ? `http://${ip}:${port}/` : `http://${ip}/`;
        this.app.log?.('mdns', `Peer ${name} is v${peerVer.replace(/^v/i, '')} (this page is v${localVer.replace(/^v/i, '')}) — open ${url} for latest built-in UI`);
      }

      const smpMax = Number(row.info.smp_max) || 0;
      if (smpMax > 0) {
        const eff = Math.min(smpMax, 600);
        row.session.peerSmp.adapter.maxFrameSize = eff;
        row.session.peerSmp.smpBufSize = Math.min(row.session.peerSmp.smpBufSize, eff);
      }
      this._addRoles(name, row, peerRoles(row.info));

      const cacheScope = `peer:${name}`;
      const peerImport = (entry, rev) => row.session.facade.importBoardModule(entry, { rev });

      if (!row.session.uiHost) {
        row.session.uiHost = startUiHost(row.session.facade, {
          call: (op, p) => row.session.ws.call(op, p),
          on: (t, fn) => row.session.ws.on(t, fn),
          importModule: peerImport,
          cacheScope,
        });
      }
      if (!row._offUiReload) {
        row._offUiReload = row.session.ws.on('ui.reload', (ev) => {
          if (!ev || typeof ev !== 'object') return;
          const scope = String(ev.scope || 'all');
          if (scope === 'pexui' || scope === 'all') {
            row.session.uiHost?.reload?.({
              id: typeof ev.id === 'string' ? ev.id : '',
              path: typeof ev.path === 'string' ? ev.path : '',
              rev: Number(ev.rev) > 0 ? Number(ev.rev) : Date.now(),
            });
          }
        });
        if (typeof row._offUiReload === 'function') row.offs.push(row._offUiReload);
      }
      try {
        const uiList = await row.session.ws.call('ui.list');
        if (this.peers.get(name) !== row) return;
        await row.session.uiHost.sync(uiList);
      } catch (e) {
        if (e?.code !== 'unknown_op' && e?.code !== 'unsupported') {
          // Stay quiet on older firmware without ui.list.
        }
      }
      if (this.peers.get(name) !== row) return;

      await row.session.deviceHost?.requestSnapshot?.();
      if (this.peers.get(name) !== row) return;

      // Defer optional peer js/ext/ scanning until every peer has completed
      // Phase 1 (sys.info, ui.list, device snapshot) so peer_fwd slots on
      // 2-socket boards (Pico 2 W) are never held open while other peers wait.
      row._extPending = true;
    } catch {
      const delay = LEARN_BACKOFF_MS[Math.min(row.fails || 0, LEARN_BACKOFF_MS.length - 1)];
      row.fails = (row.fails || 0) + 1;
      row.nextTry = Date.now() + delay;
    } finally {
      if (borrowed) row.session.release();
    }
  }

  async _learnExtensions(name, row) {
    row._extPending = false;
    const borrowed = row.session.held === 0;
    if (borrowed) row.session.acquire();
    try {
      await waitOpen(row.session.ws, 4000);
      if (this.peers.get(name) !== row) return;
      const cacheScope = `peer:${name}`;
      const peerImport = (entry, rev) => row.session.facade.importBoardModule(entry, { rev });
      await loadExtensions(row.session.facade, {
        listDir: (d) => row.session.peerFs.list(d),
        absent: async () => false,
        importModule: peerImport,
        cacheScope,
      });
    } catch {
      // Boards without js/ext/ stay quiet.
    } finally {
      if (borrowed) row.session.release();
    }
  }

  _scheduleLearn() {
    if (this._learning || !this._enabled) return;
    clearTimeout(this._learnTimer);
    this._learnTimer = null;
    const now = Date.now();
    let earliest = Infinity;
    // Phase 1: learn sys.info, ui.list, and active devices on every peer first.
    for (const [name, row] of this.peers) {
      if (row.info) continue;
      if (row.nextTry && now < row.nextTry) {
        if (row.nextTry < earliest) earliest = row.nextTry;
        continue;
      }
      this._learning = true;
      this._learn(name, row).finally(() => {
        this._learning = false;
        this._scheduleLearn();
      });
      return;
    }
    // Phase 2: once no peer is ready for Phase 1, scan optional js/ext/ one at a time.
    for (const [name, row] of this.peers) {
      if (!row.info || !row._extPending) continue;
      this._learning = true;
      this._learnExtensions(name, row).finally(() => {
        this._learning = false;
        this._scheduleLearn();
      });
      return;
    }
    if (Number.isFinite(earliest)) {
      const wait = Math.max(250, earliest - now);
      this._learnTimer = setTimeout(() => {
        this._learnTimer = null;
        this._scheduleLearn();
      }, wait);
      this._learnTimer.unref?.();
    }
  }

  _drop(name, row) {
    for (const off of row.offs || []) {
      try { off(); } catch {}
    }
    if (Array.isArray(row.offs)) row.offs.length = 0;
    row._offUiReload = null;
    row.session.dispose();
    for (const id of [...row.ids]) this.app.removeWindow(id);
    row.ids.length = 0;
    this.peers.delete(name);
    this.app.log('mdns', `${toolGroup(name)} went quiet — its windows were removed`);
  }

  _mount(session, Ctor, owner, el) {
    const win = new Ctor(el, session.ctx(owner));
    const show = win.onShow?.bind(win);
    const hide = win.onHide?.bind(win);
    win.onShow = () => {
      const live = session.ws.connected;
      session.acquire();
      show?.();
      // Already dialed (another of this board's windows, or Settings).
      // A fresh dial notifies from _open once the socket is up.
      if (live) win.onConnect?.();
    };
    win.onHide = () => {
      hide?.();
      session.release();
    };
    return win;
  }

  // The frame is built the first time the window is shown, and kept after
  // that, so switching to another pane does not throw away the open files.
  // Visibility messages let hidden peer Editor iframes pause all polling.
  _view(el, name) {
    el.classList.add('pane-peer-editor');
    let frame = null;
    let visible = false;
    const host = this;
    const sendVisibility = (v) => {
      try {
        frame?.contentWindow?.postMessage({ type: 'btgw:visibility', visible: !!v }, location.origin);
      } catch { /* frame not ready */ }
    };
    return {
      onShow() {
        visible = true;
        if (frame) {
          sendVisibility(true);
          return;
        }
        host._installBridge();
        const q = new URLSearchParams(location.search);
        q.delete('ws');
        q.set('peer', name);
        q.set('embed', '1');
        frame = document.createElement('iframe');
        frame.className = 'peer-editor-frame';
        frame.title = editorTitle(name);
        frame.addEventListener('load', () => sendVisibility(visible));
        frame.src = `${location.pathname}?${q.toString()}`;
        el.appendChild(frame);
      },
      onHide() {
        visible = false;
        sendVisibility(false);
      },
    };
  }
}
