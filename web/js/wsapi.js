/*
 * The websocket API client.
 *
 * Two jobs, kept apart: request/reply correlation by `id`, which turns an op
 * into a promise, and an event emitter for everything unsolicited. The
 * firmware guarantees a reply carries the `id` it was sent and an event never
 * does, so the split is unambiguous.
 *
 * DOM-free and unit-tested; the panes are what own the DOM.
 */

export const TOPIC_NAMES = Object.freeze([
  'sys', 'tel', 'scan', 'gatt', 'security', 'profile',
  'fs', 'pex', 'mdns', 'net', 'log', 'script',
]);

export const TOPIC_BITS = Object.freeze({
  sys: 1 << 0,
  tel: 1 << 1,
  scan: 1 << 2,
  gatt: 1 << 3,
  security: 1 << 4,
  profile: 1 << 5,
  fs: 1 << 6,
  pex: 1 << 7,
  mdns: 1 << 8,
  net: 1 << 9,
  log: 1 << 10,
  script: 1 << 11,
});

export const TOPIC_MASK_ALL = (1 << TOPIC_NAMES.length) - 1;
export const TOPIC_MASK_PARKED_PEER =
  TOPIC_BITS.sys | TOPIC_BITS.profile | TOPIC_BITS.fs | TOPIC_BITS.pex | TOPIC_BITS.script;

const PREFIX_BIT = Object.freeze({
  sys: TOPIC_BITS.sys,
  bt: TOPIC_BITS.sys,
  dev: TOPIC_BITS.sys,
  classic: TOPIC_BITS.sys,
  ota: TOPIC_BITS.sys,
  launch: TOPIC_BITS.sys,
  crashlog: TOPIC_BITS.sys,
  tel: TOPIC_BITS.tel,
  scan: TOPIC_BITS.scan,
  char: TOPIC_BITS.gatt,
  gatt: TOPIC_BITS.gatt,
  svc: TOPIC_BITS.gatt,
  desc: TOPIC_BITS.gatt,
  notify: TOPIC_BITS.gatt,
  bond: TOPIC_BITS.security,
  sec: TOPIC_BITS.security,
  security: TOPIC_BITS.security,
  pair: TOPIC_BITS.security,
  profile: TOPIC_BITS.profile,
  fs: TOPIC_BITS.fs,
  sd: TOPIC_BITS.fs,
  pex: TOPIC_BITS.pex,
  ui: TOPIC_BITS.pex,
  mdns: TOPIC_BITS.mdns,
  peer: TOPIC_BITS.mdns,
  wifi: TOPIC_BITS.net,
  eth: TOPIC_BITS.net,
  wg: TOPIC_BITS.net,
  uplink: TOPIC_BITS.net,
  net: TOPIC_BITS.net,
  nap: TOPIC_BITS.net,
  log: TOPIC_BITS.log,
  console: TOPIC_BITS.log,
  script: TOPIC_BITS.script,
  lua: TOPIC_BITS.script,
});

// Map an event topic or domain prefix to its 12-bit mask bit (mirrors src/api/topic_mask.c).
export function topicBitFor(topic) {
  if (typeof topic !== 'string' || !topic) return 0;
  if (topic === '_open' || topic === '_close' || topic === '*') return 0;
  if (topic === 'all') return TOPIC_MASK_ALL;
  if (topic === 'none') return 0;
  let clean = topic.trim();
  while (clean.endsWith('*') || clean.endsWith('.')) clean = clean.slice(0, -1);
  if (!clean) return TOPIC_MASK_ALL;
  if (clean in TOPIC_BITS) return TOPIC_BITS[clean];
  const dot = clean.indexOf('.');
  const head = dot >= 0 ? clean.slice(0, dot) : clean;
  return PREFIX_BIT[head] ?? TOPIC_BITS.pex;
}

export function topicMaskFromList(topics) {
  if (typeof topics === 'number' && Number.isFinite(topics)) {
    return (topics & TOPIC_MASK_ALL) >>> 0;
  }
  if (typeof topics === 'string') return topicBitFor(topics);
  let mask = 0;
  if (topics && typeof topics[Symbol.iterator] === 'function') {
    for (const t of topics) mask |= topicBitFor(t);
  }
  return mask & TOPIC_MASK_ALL;
}

export function topicNamesFromMask(mask) {
  const m = Number(mask) || 0;
  const out = [];
  for (let i = 0; i < TOPIC_NAMES.length; i++) {
    if (m & (1 << i)) out.push(TOPIC_NAMES[i]);
  }
  return out;
}

function isUnknownOpError(err) {
  return err?.code === 'unknown_op' || err?.code === 'unsupported'
    || /unknown_op|unknown op/i.test(String(err?.message || ''));
}

export class WsApi {
  constructor(url, node) {
    this._url = url || `ws://${location.host}/ws`;
    // A frame opened for one other board pins that board. Every call on this
    // socket names it, and events for any other board are ignored. The main
    // page leaves this empty and uses scope() instead of a second socket.
    this._node = node || '';
    this._scopes = new Map();
    this._ws = null;
    this._link = null;
    this._transport = 'ws';
    this._nextId = 1;
    this._pending = new Map();      // id -> {resolve, reject, timer}
    this._listeners = new Map();    // topic -> Set<fn>
    this._activeBits = new Map();   // fn -> number (topic bit contributed by non-passive listener)
    this._interests = new Map();    // owner -> number (bitmask)
    this._subCap = null;            // optional bitmask cap (e.g. dormancy quiet mode)
    this._subUnsupported = false;
    this._subMaskSent = null;
    this._subTimer = 0;
    this._subDebounceMs = 60;
    this._connected = false;
    this._backoff = 500;
    this._closed = false;
    this._parked = false;
    this._retry = 0;
    this._keepaliveTimer = 0;
    this._lastTxAt = 0;
    this.keepaliveMs = 15000;
    this.timeoutMs = 10000;
  }

  get connected() { return this._connected; }
  get transport() { return this._transport; }
  get link() { return this._link; }
  get ble() { return this._transport === 'ble' ? this._link : null; }
  get serial() { return this._transport === 'serial' ? this._link : null; }
  get url() { return this._url; }

  // Switch the WebSocket endpoint at runtime (hosted mode). Detaches any BLE
  // link, drops the current socket, and dials the new URL.
  setUrl(url) {
    this._closed = false;
    this._parked = false;
    clearTimeout(this._retry);
    const wasConnected = this._connected;
    this._silence();
    this._transport = 'ws';
    this._url = url;
    if (wasConnected) this._emit('_close', {});
    if (url) this.connect();
  }

  // Attach an already-connected line-framed link (BLE NUS or Web Serial) as the
  // active JSON-RPC + event transport. Every window, Settings section, and bus
  // scope runs over it without knowing the transport changed.
  attachLink(link, transportName) {
    this._closed = false;
    this._parked = false;
    clearTimeout(this._retry);
    const wasConnected = this._connected;
    this._silence();
    if (wasConnected) this._emit('_close', {});
    this._link = link;
    this._transport = transportName;
    link.onLine = (line) => this._onText(line);
    const prevDisc = link.onDisconnect;
    link.onDisconnect = () => {
      if (this._link !== link) return;
      this._stopKeepalive();
      this._link = null;
      const was = this._connected;
      this._connected = false;
      for (const [, p] of this._pending) {
        clearTimeout(p.timer);
        p.reject(new Error('disconnected'));
      }
      this._pending.clear();
      if (prevDisc) prevDisc();
      if (was) this._emit('_close', {});
    };
    const ready = transportName === 'ble'
      ? !!(link.connected && link.hasNus)
      : !!link.connected;
    if (ready) {
      this._connected = true;
      this._lastTxAt = Date.now();
      this._subUnsupported = false;
      this._subMaskSent = null;
      this._emit('_open', {});
      this._scheduleSub();
      this._startKeepalive();
    }
  }

  _startKeepalive() {
    this._stopKeepalive();
    if (!this._link || !(this.keepaliveMs > 0)) return;
    this._keepaliveTimer = setInterval(() => {
      if (!this._connected || !this._link) return;
      if (typeof document !== 'undefined' && document.visibilityState === 'hidden') return;
      if (Date.now() - this._lastTxAt < this.keepaliveMs) return;
      this.call('sys.ping', {}).catch(() => {});
    }, this.keepaliveMs);
    this._keepaliveTimer?.unref?.();
  }

  _stopKeepalive() {
    if (this._keepaliveTimer) {
      clearInterval(this._keepaliveTimer);
      this._keepaliveTimer = 0;
    }
  }

  // Disconnect the active line-framed link cleanly without triggering WebSocket
  // auto-reconnect.
  detachLink() {
    clearTimeout(this._retry);
    const link = this._link;
    const was = this._connected;
    this._silence();
    this._transport = 'ws';
    if (link) {
      try { link.disconnect(); } catch { /* already closed */ }
    }
    if (was) this._emit('_close', {});
  }

  // Attach an already-connected BTGWBluetooth link (NUS BLE-WS).
  attachBle(bleLink) {
    this.attachLink(bleLink, 'ble');
  }

  // Disconnect BLE cleanly without triggering WebSocket auto-reconnect.
  detachBle() {
    this.detachLink();
  }

  // Attach an already-connected BTGWSerial link (USB CDC-ACM / UART).
  attachSerial(serialLink) {
    this.attachLink(serialLink, 'serial');
  }

  // Disconnect Serial cleanly without triggering WebSocket auto-reconnect.
  detachSerial() {
    this.detachLink();
  }

  // The same page socket, aimed at one other board. Calls send `node` first.
  // Events for that board stay on this view; the page's own listeners do not
  // see them. Closing the view does not close the page socket.
  scope(node) {
    if (!node || node === this._node) return this;
    if (this._node) return this;
    let view = this._scopes.get(node);
    if (!view) {
      view = new NodeView(this, node);
      this._scopes.set(node, view);
    }
    return view;
  }

  // Stop reconnecting and drop listeners. A parked socket is not closed:
  // the same object dials again later, and its listeners are still there.
  close() {
    this._closed = true;
    clearTimeout(this._retry);
    clearTimeout(this._subTimer);
    this._subTimer = 0;
    this._silence();
    this._listeners.clear();
    this._activeBits.clear();
    this._interests.clear();
  }

  // Force an immediate WebSocket reconnect (used on sleep/wake liveness failure).
  reconnectNow() {
    if (this._closed || this._transport !== 'ws' || !this._url) return false;
    this._parked = false;
    this._backoff = 500;
    clearTimeout(this._retry);
    this._retry = 0;
    const was = this._connected;
    this._silence();
    if (was) this._emit('_close', {});
    this.connect();
    return true;
  }

  // Drop the live socket and do not dial again until unpark(). Remote tools
  // share one socket per board and park it while none of them is on screen,
  // so a file request still has a proxy slot.
  park() {
    if (this._closed) return;
    this._parked = true;
    clearTimeout(this._retry);
    this._silence();
  }

  unpark() {
    if (this._closed) return;
    this._parked = false;
    this.connect();
  }

  _silence() {
    clearTimeout(this._subTimer);
    this._subTimer = 0;
    this._stopKeepalive();
    this._subMaskSent = null;
    this._subUnsupported = false;
    const ws = this._ws;
    this._ws = null;
    const link = this._link;
    this._link = null;
    if (link) link.onLine = null;
    this._connected = false;
    if (ws) {
      ws.onopen = null;
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try { ws.close(); } catch { /* already closed */ }
    }
    for (const [, p] of this._pending) {
      clearTimeout(p.timer);
      p.reject(new Error('disconnected'));
    }
    this._pending.clear();
  }

  connect() {
    if (this._closed || this._parked || this._ws || this._link || !this._url) return;
    this._transport = 'ws';
    const ws = new WebSocket(this._url);
    this._ws = ws;
    ws.onopen = () => {
      this._connected = true;
      this._backoff = 500;
      this._subUnsupported = false;
      this._subMaskSent = null;
      this._emit('_open', {});
      this._scheduleSub();
    };
    ws.onclose = () => {
      clearTimeout(this._subTimer);
      this._subTimer = 0;
      this._subMaskSent = null;
      this._subUnsupported = false;
      this._connected = false;
      this._ws = null;
      // Every in-flight request is now unanswerable; fail them rather than
      // leaving callers waiting on a socket that is gone.
      for (const [, p] of this._pending) {
        clearTimeout(p.timer);
        p.reject(new Error('disconnected'));
      }
      this._pending.clear();
      this._emit('_close', {});
      if (this._closed || this._parked) return;
      this._retry = setTimeout(() => this.connect(), this._backoff);
      this._backoff = Math.min(this._backoff * 2, 10000);
    };
    ws.onerror = () => { /* onclose always follows; handled there */ };
    ws.onmessage = (ev) => this._onText(ev.data);
  }

  _onText(text) {
    let msg;
    try { msg = JSON.parse(text); } catch { return; }

    if (msg.evt !== undefined) {
      const node = msg.node || '';
      // A pinned socket is already that board. Anything else is the entry
      // board, or a second hop, and is not delivered here.
      if (this._node) {
        if (node !== this._node) return;
        this._emit(msg.evt, msg.data);
        this._emit('*', { evt: msg.evt, data: msg.data, node });
        return;
      }
      if (node) {
        this._scopes.get(node)?._deliver(msg.evt, msg.data);
        return;
      }
      this._emit(msg.evt, msg.data);
      this._emit('*', { evt: msg.evt, data: msg.data });
      return;
    }
    if (this._node && (msg.node || '') !== this._node) return;
    const p = this._pending.get(msg.id);
    if (!p) return;                  // a reply to a request we gave up on
    this._pending.delete(msg.id);
    clearTimeout(p.timer);
    if (msg.ok) p.resolve(msg.result);
    else p.reject(Object.assign(new Error(msg.error?.message || 'error'),
                                { code: msg.error?.code || 'error' }));
  }

  /** Call an op. Resolves with `result`, rejects with an Error carrying .code.
   *  `node` is optional and names another board; this board forwards it. */
  call(op, params = {}, node, timeoutMs) {
    return new Promise((resolve, reject) => {
      if (!this._connected) { reject(new Error('not connected')); return; }
      const id = this._nextId++;
      const ms = timeoutMs != null ? timeoutMs : this.timeoutMs;
      const timer = setTimeout(() => {
        this._pending.delete(id);
        reject(Object.assign(new Error(`${op} timed out`), { code: 'timeout' }));
      }, ms);
      this._pending.set(id, { resolve, reject, timer });
      /* `node` is the other board's mDNS name. It is serialized first so the
       * board that holds this socket can forward the op. Omit it for the
       * board this socket is already talking to. A pinned socket fills it in. */
      const dest = node || this._node;
      const msg = dest ? { node: dest, id, op, params } : { id, op, params };
      const wire = JSON.stringify(msg);
      this._lastTxAt = Date.now();
      if (this._link) {
        this._link.sendLine(wire).catch((err) => {
          const p = this._pending.get(id);
          if (!p) return;
          this._pending.delete(id);
          clearTimeout(p.timer);
          p.reject(err instanceof Error ? err : new Error(String(err)));
        });
      } else {
        this._ws.send(wire);
      }
    });
  }

  on(topic, fn, opts = null) {
    if (!this._listeners.has(topic)) this._listeners.set(topic, new Set());
    this._listeners.get(topic).add(fn);
    if (!opts?.passive) {
      const bit = topicBitFor(opts?.topic || topic);
      if (bit) {
        this._activeBits.set(fn, (this._activeBits.get(fn) || 0) | bit);
        this._scheduleSub();
      }
    }
    return () => this.off(topic, fn);
  }

  off(topic, fn) {
    this._listeners.get(topic)?.delete(fn);
    if (this._activeBits.delete(fn)) this._scheduleSub();
  }

  setInterest(owner, topics) {
    if (!owner) return;
    const mask = topicMaskFromList(topics);
    const prev = this._interests.get(owner);
    if (mask) this._interests.set(owner, mask);
    else this._interests.delete(owner);
    if (prev !== (mask || undefined)) this._scheduleSub();
  }

  clearInterest(owner) {
    if (!owner) return;
    if (this._interests.delete(owner)) this._scheduleSub();
  }

  setSubCap(maskOrNull, { immediate = false } = {}) {
    const next = maskOrNull == null ? null : (Number(maskOrNull) & TOPIC_MASK_ALL);
    if (next === this._subCap) return;
    this._subCap = next;
    if (immediate) this.syncSub({ immediate: true });
    else this._scheduleSub();
  }

  computeSubMask() {
    let mask = TOPIC_BITS.sys;
    for (const b of this._activeBits.values()) mask |= b;
    for (const b of this._interests.values()) mask |= b;
    if (this._subCap != null) mask = (mask & this._subCap) | TOPIC_BITS.sys;
    return mask & TOPIC_MASK_ALL;
  }

  _hasSubDemand() {
    return this._interests.size > 0 || this._activeBits.size > 0 || this._subCap != null;
  }

  _scheduleSub() {
    if (!this._connected || this._subUnsupported || !this._hasSubDemand()) return;
    clearTimeout(this._subTimer);
    this._subTimer = setTimeout(() => {
      this._subTimer = 0;
      this.syncSub({ immediate: true });
    }, this._subDebounceMs);
    this._subTimer.unref?.();
  }

  async syncSub({ immediate = true, force = false } = {}) {
    if (!immediate) {
      this._scheduleSub();
      return null;
    }
    clearTimeout(this._subTimer);
    this._subTimer = 0;
    if (!this._connected || this._subUnsupported) return null;
    const mask = this.computeSubMask();
    if (!force && mask === this._subMaskSent) return null;
    this._subMaskSent = mask;
    try {
      return await this.call('sys.sub', { mask, topics: topicNamesFromMask(mask) });
    } catch (e) {
      if (isUnknownOpError(e)) {
        this._subUnsupported = true;
      } else if (this._subMaskSent === mask) {
        this._subMaskSent = null;
      }
      return null;
    }
  }

  _emit(topic, data) {
    for (const fn of this._listeners.get(topic) || []) {
      // One bad listener must not stop the others, or a render error in one
      // pane silently kills every other pane's updates.
      try { fn(data); } catch (e) { console.error('listener for', topic, e); }
    }
    if (this._node || (topic !== '_open' && topic !== '_close')) return;
    for (const view of this._scopes.values()) view._deliver(topic, data);
  }
}

// One other board on a shared page socket. It has the WsApi methods the
// windows and Settings use, and it does not open or close that socket.
class NodeView {
  constructor(api, node) {
    this._api = api;
    this._node = node;
    this._listeners = new Map();
    this._activeBits = new Map();
    this._interests = new Map();
    this._parked = true;
    this._subCap = null;
    this._subUnsupported = false;
    this._subMaskSent = null;
    this._subTimer = 0;
  }

  get connected() { return this._api.connected; }
  get transport() { return this._api.transport; }
  get parked() { return this._parked; }

  connect() { this._api.connect(); }

  unpark() {
    this._parked = false;
    this._api.unpark();
    this._scheduleSub();
  }

  // The page socket stays up. Parking a board narrows its upstream topic mask
  // to lightweight domains (never scan/gatt/log) so peer_fwd stays quiet.
  park() {
    this._parked = true;
    this._scheduleSub();
  }

  close() {
    clearTimeout(this._subTimer);
    this._subTimer = 0;
    this._listeners.clear();
    this._activeBits.clear();
    this._interests.clear();
    this._api._scopes.delete(this._node);
  }

  call(op, params = {}, node, timeoutMs) {
    return this._api.call(op, params, node || this._node, timeoutMs);
  }

  on(topic, fn, opts = null) {
    if (!this._listeners.has(topic)) this._listeners.set(topic, new Set());
    this._listeners.get(topic).add(fn);
    if (!opts?.passive) {
      const bit = topicBitFor(opts?.topic || topic);
      if (bit) {
        this._activeBits.set(fn, (this._activeBits.get(fn) || 0) | bit);
        this._scheduleSub();
      }
    }
    return () => this.off(topic, fn);
  }

  off(topic, fn) {
    this._listeners.get(topic)?.delete(fn);
    if (this._activeBits.delete(fn)) this._scheduleSub();
  }

  setInterest(owner, topics) {
    if (!owner) return;
    const mask = topicMaskFromList(topics);
    const prev = this._interests.get(owner);
    if (mask) this._interests.set(owner, mask);
    else this._interests.delete(owner);
    if (prev !== (mask || undefined)) this._scheduleSub();
  }

  clearInterest(owner) {
    if (!owner) return;
    if (this._interests.delete(owner)) this._scheduleSub();
  }

  setSubCap(maskOrNull, { immediate = false } = {}) {
    const next = maskOrNull == null ? null : (Number(maskOrNull) & TOPIC_MASK_ALL);
    if (next === this._subCap) return;
    this._subCap = next;
    if (immediate) this.syncSub({ immediate: true });
    else this._scheduleSub();
  }

  computeSubMask() {
    let mask = TOPIC_BITS.sys;
    for (const b of this._activeBits.values()) mask |= b;
    for (const b of this._interests.values()) mask |= b;
    if (this._parked) mask = (mask & TOPIC_MASK_PARKED_PEER) | TOPIC_BITS.sys;
    if (this._subCap != null) mask = (mask & this._subCap) | TOPIC_BITS.sys;
    return mask & TOPIC_MASK_ALL;
  }

  _scheduleSub() {
    if (!this.connected || this._subUnsupported) return;
    if (!this._interests.size && !this._activeBits.size && this._subCap == null && !this._parked) return;
    clearTimeout(this._subTimer);
    this._subTimer = setTimeout(() => {
      this._subTimer = 0;
      this.syncSub({ immediate: true });
    }, this._api._subDebounceMs ?? 60);
    this._subTimer.unref?.();
  }

  async syncSub({ immediate = true, force = false } = {}) {
    if (!immediate) {
      this._scheduleSub();
      return null;
    }
    clearTimeout(this._subTimer);
    this._subTimer = 0;
    if (!this.connected || this._subUnsupported) return null;
    const mask = this.computeSubMask();
    if (!force && mask === this._subMaskSent) return null;
    this._subMaskSent = mask;
    try {
      return await this.call('sys.sub', { mask, topics: topicNamesFromMask(mask) });
    } catch (e) {
      if (isUnknownOpError(e)) {
        this._subUnsupported = true;
      } else if (this._subMaskSent === mask) {
        this._subMaskSent = null;
      }
      return null;
    }
  }

  _deliver(topic, data) {
    if (topic === '_open') {
      this._subUnsupported = false;
      this._subMaskSent = null;
      if (this._interests.size || this._activeBits.size || this._subCap != null) this._scheduleSub();
    } else if (topic === '_close') {
      clearTimeout(this._subTimer);
      this._subTimer = 0;
      this._subMaskSent = null;
      this._subUnsupported = false;
    }
    for (const fn of this._listeners.get(topic) || []) {
      try { fn(data); } catch (e) { console.error('listener for', topic, e); }
    }
    if (topic === '_open' || topic === '_close' || topic === '*') return;
    const wrap = { evt: topic, data, node: this._node };
    for (const fn of this._listeners.get('*') || []) {
      try { fn(wrap); } catch (e) { console.error('listener for *', e); }
    }
  }
}
