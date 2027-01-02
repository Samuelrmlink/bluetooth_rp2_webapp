import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const pkjsDir = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../src/pkjs');

const { BoardClient, BACKOFF_LADDER } = require(path.join(pkjsDir, 'board_client.js'));
const { PuiAggregator } = require(path.join(pkjsDir, 'aggregator.js'));
const { WatchBridge, normalizeConfig, b64DecodeBytes, b64EncodeBytes, isRoutineZeroErrorDiag } = require(path.join(pkjsDir, 'index.js'));
const settingsPage = require(path.join(pkjsDir, 'settings.js'));

// ---- Deterministic Virtual Clock & Mock Network Harness ----

class VirtualClock {
  constructor(startMs = 1000) {
    this.t = startMs;
    this.nextId = 1;
    this.timers = new Map();
  }
  now = () => this.t;
  setTimeout = (fn, ms) => {
    const id = this.nextId++;
    this.timers.set(id, { id, fn, at: this.t + Math.max(0, ms | 0), delay: ms });
    return id;
  };
  clearTimeout = (id) => {
    this.timers.delete(id);
  };
  activeCount() {
    return this.timers.size;
  }
  advance(deltaMs) {
    const target = this.t + deltaMs;
    while (true) {
      let next = null;
      for (const item of this.timers.values()) {
        if (item.at <= target && (!next || item.at < next.at || (item.at === next.at && item.id < next.id))) {
          next = item;
        }
      }
      if (!next) break;
      this.timers.delete(next.id);
      this.t = next.at;
      next.fn();
    }
    this.t = target;
  }
}

class MemoryStorage {
  constructor() { this.map = new Map(); }
  getItem(k) { return this.map.has(k) ? this.map.get(k) : null; }
  setItem(k, v) { this.map.set(k, String(v)); }
}

function createMockNetwork(boardHandlers) {
  const httpLog = [];
  const wsLog = [];
  const openSockets = new Set();

  function hostOf(url) {
    return url.replace(/^(https?|wss?):\/\//i, '').split('/')[0];
  }

  class MockXHR {
    constructor() {
      this.readyState = 0;
      this.status = 0;
      this.responseText = '';
      this.timeout = 0;
      this.aborted = false;
    }
    open(method, url) {
      this.method = method;
      this.url = url;
      this.host = hostOf(url);
    }
    setRequestHeader() {}
    abort() { this.aborted = true; }
    send(body) {
      const req = JSON.parse(body);
      httpLog.push({ host: this.host, url: this.url, req });
      const handler = boardHandlers[this.host];
      if (!handler || handler.offline) {
        this.readyState = 4;
        this.status = 0;
        if (this.onerror) this.onerror();
        return;
      }
      const result = handler.onOp(req.op, req.params || {}, 'http');
      if (result && result.__error) {
        this.readyState = 4;
        this.status = 200;
        this.responseText = JSON.stringify({ id: req.id, ok: false, error: { code: result.__error } });
        if (this.onreadystatechange) this.onreadystatechange();
        return;
      }
      this.readyState = 4;
      this.status = 200;
      this.responseText = JSON.stringify({ id: req.id, ok: true, result });
      if (this.onreadystatechange) this.onreadystatechange();
    }
  }

  class MockWebSocket {
    constructor(url) {
      this.url = url;
      this.host = hostOf(url);
      this.sent = [];
      this.closed = false;
      this.open = false;
      const rec = { host: this.host, url, ws: this, sent: this.sent };
      wsLog.push(rec);
      openSockets.add(this);
      const handler = boardHandlers[this.host];
      if (handler) handler.lastWs = this;
      // Auto-open synchronously on next micro-step helper or manually via triggerOpen
      if (handler && !handler.offline && !handler.manualWsOpen) {
        queueMicrotask(() => {
          if (this.closed) return;
          this.open = true;
          if (this.onopen) this.onopen();
        });
      }
    }
    triggerOpen() {
      if (this.closed) return;
      this.open = true;
      if (this.onopen) this.onopen();
    }
    triggerClose() {
      if (this.closed) return;
      this.closed = true;
      this.open = false;
      openSockets.delete(this);
      if (this.onclose) this.onclose();
    }
    pushEvent(evt, data) {
      if (this.closed || !this.open || !this.onmessage) return;
      this.onmessage({ data: JSON.stringify({ evt, data }) });
    }
    send(txt) {
      const req = JSON.parse(txt);
      this.sent.push(req);
      const handler = boardHandlers[this.host];
      if (handler && handler.onOp) {
        const res = handler.onOp(req.op, req.params || {}, 'ws');
        if (this.onmessage && !this.closed && res !== undefined) {
          this.onmessage({ data: JSON.stringify({ id: req.id, ok: true, result: res }) });
        }
      }
    }
    close() {
      this.closed = true;
      this.open = false;
      openSockets.delete(this);
    }
  }

  return { MockXHR, MockWebSocket, httpLog, wsLog, openSockets };
}

function createMockPebble(opts = {}) {
  const sent = [];
  let holdAck = !!opts.holdAck;
  let forceNack = !!opts.forceNack;
  const pendingCbs = [];

  return {
    sent,
    setHoldAck(v) { holdAck = v; },
    setForceNack(v) { forceNack = v; },
    flushOne(ok = true) {
      const item = pendingCbs.shift();
      if (!item) return false;
      if (ok) item.ok(); else item.fail({ error: 'nack' });
      return true;
    },
    sendAppMessage(payload, ok, fail) {
      sent.push(payload);
      if (holdAck) {
        pendingCbs.push({ ok, fail });
      } else if (forceNack) {
        fail({ error: 'nack' });
      } else {
        ok();
      }
    }
  };
}

// ---- Test 0: Pure ES5 Compliance & Self-Contained Settings HTML ----

test('PKJS source files are pure ES5 and settings page generates valid data: URL', () => {
  const files = ['settings.js', 'board_client.js', 'aggregator.js', 'index.js'];
  for (const f of files) {
    const src = fs.readFileSync(path.join(pkjsDir, f), 'utf8');
    assert.equal(/\b(const|let)\s+/.test(src), false, `${f} must not use const/let`);
    assert.equal(/=>/.test(src), false, `${f} must not use arrow functions`);
    assert.equal(/`/.test(src), false, `${f} must not use template literals`);
    assert.equal(/\bfetch\s*\(/.test(src), false, `${f} must not use fetch()`);
  }
  const url = settingsPage({
    boards: [{ id: 'b0', name: 'Bench RP2', tag: 'RP2', host: '10.255.255.32', enabled: true }],
    mode: 'auto',
    power: 'balanced'
  });
  assert.ok(url.startsWith('data:text/html;charset=utf-8,'));
  const html = decodeURIComponent(url.slice('data:text/html;charset=utf-8,'.length));
  assert.ok(html.includes('10.255.255.32'));
  assert.ok(html.includes('/api/op'));
  assert.ok(html.includes('pui.open'));
  assert.ok(html.includes('pebble_ui PEX not running'));
  assert.ok(html.includes('pebblejs://close#'));
});

// ---- Test 1: Single-Board Pass-Through vs Multi-Board Namespacing ----

test('Single-board zero-prefix pass-through vs multi-board /<idx> and <idx>:<mod> rewriting', async () => {
  const clock = new VirtualClock();
  const calls = [];
  const handlers = {
    '10.255.255.32': {
      manualWsOpen: true,
      onOp(op, params) {
        calls.push({ host: '10.255.255.32', op, params });
        if (op === 'pui.open' && params.path === '/meter/m_0') {
          return {
            hit: false,
            path: '/meter/m_0',
            hash: 1001,
            s: {
              kind: 'canvas',
              title: 'KM003C',
              btn: { sel: '/meter/m_0/info', up: '/' },
              el: [{ id: 2, type: 'graph', opt: '/meter/m_0/opts' }]
            },
            v: { t: [[1, '20.0V']] }
          };
        }
        if (op === 'pui.act') {
          return {
            ok: true,
            open: '/meter/m_0/sessions/p1',
            modal: { kind: 'graph_adjust', path: '/meter/m_0/y0', gpath: '/meter/m_0' },
            patch: { p: '/meter/m_0', t: [[1, '20.1V']] }
          };
        }
        if (op === 'pui.home') {
          return {
            deck: [['meter', 'm_0']],
            items: [{
              mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0',
              icon: 1, hash: 111, s: { el: [{ type: 'text' }] }, v: { t: [[0, '20.0V']] }
            }]
          };
        }
        return { ok: true };
      }
    },
    '10.255.255.33': {
      manualWsOpen: true,
      onOp(op, params) {
        calls.push({ host: '10.255.255.33', op, params });
        if (op === 'pui.home') {
          return {
            deck: [['anker', 'c1000_0']],
            items: [{
              mod: 'anker', wid: 'c1000_0', title: 'SOLIX C1000', target: '/anker/c1000_0',
              icon: 2, hash: 222, s: { el: [{ type: 'bar' }] }, v: { b: [[0, 82, 204, '82%']] }
            }]
          };
        }
        if (op === 'pui.open' && params.path === '/anker/c1000_0') {
          return {
            hit: false,
            path: '/anker/c1000_0',
            hash: 2002,
            s: { kind: 'canvas', title: 'C1000', btn: { sel: '/anker/c1000_0/menu' }, el: [] },
            v: {}
          };
        }
        return { ok: true };
      }
    }
  };

  // A. Single-board zero-prefix pass-through
  const net1 = createMockNetwork(handlers);
  const agg1 = new PuiAggregator({
    boards: [{ id: 'b0', name: 'Bench', tag: 'RP2', host: '10.255.255.32', enabled: true }],
    XMLHttpRequest: net1.MockXHR,
    WebSocket: net1.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage: new MemoryStorage()
  });
  agg1.resume();

  let reply = null;
  agg1.handleWatchRpc({ id: 1, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.deepEqual(reply.result.deck, [['meter', 'm_0']]);
  assert.equal(reply.result.items[0].mod, 'meter');
  assert.equal(reply.result.items[0].target, '/meter/m_0');

  agg1.handleWatchRpc({ id: 2, op: 'pui.open', params: { path: '/meter/m_0' } }, (r) => { reply = r; });
  assert.equal(reply.result.path, '/meter/m_0');
  assert.equal(reply.result.s.btn.sel, '/meter/m_0/info');
  assert.equal(reply.result.s.el[0].opt, '/meter/m_0/opts');
  agg1.pause();

  // B. Multi-board (2 boards): /0/... & /1/... paths, 0:meter & 1:anker widget IDs
  const net2 = createMockNetwork(handlers);
  const frames = [];
  const agg2 = new PuiAggregator({
    boards: [
      { id: 'b0', name: 'Bench', tag: 'RP2', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'Lab', tag: 'C5', host: '10.255.255.33', enabled: true }
    ],
    XMLHttpRequest: net2.MockXHR,
    WebSocket: net2.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage: new MemoryStorage(),
    sendFrame: (f) => frames.push(JSON.parse(f))
  });
  agg2.resume();

  agg2.handleWatchRpc({ id: 10, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.deepEqual(reply.result.deck, [['0:meter', 'm_0'], ['1:anker', 'c1000_0']]);
  assert.equal(reply.result.items[0].target, '/0/meter/m_0');
  assert.equal(reply.result.items[1].target, '/1/anker/c1000_0');

  // Open /0/meter/m_0 -> strips /0 for board 0, rewrites all internal targets with /0/
  calls.length = 0;
  agg2.handleWatchRpc({ id: 11, op: 'pui.open', params: { path: '/0/meter/m_0' } }, (r) => { reply = r; });
  assert.equal(calls[0].host, '10.255.255.32');
  assert.equal(calls[0].params.path, '/meter/m_0');
  assert.equal(reply.result.path, '/0/meter/m_0');
  assert.equal(reply.result.s.btn.sel, '/0/meter/m_0/info');
  assert.equal(reply.result.s.btn.up, '/'); // root stays "/"
  assert.equal(reply.result.s.el[0].opt, '/0/meter/m_0/opts');

  // pui.act on /0/meter/m_0 -> strips /0, rewrites open, modal, and patch paths!
  agg2.handleWatchRpc({ id: 12, op: 'pui.act', params: { path: '/0/meter/m_0', id: 25 } }, (r) => { reply = r; });
  assert.equal(reply.result.open, '/0/meter/m_0/sessions/p1');
  assert.equal(reply.result.modal.path, '/0/meter/m_0/y0');
  assert.equal(reply.result.modal.gpath, '/0/meter/m_0');
  assert.equal(reply.result.patch.p, '/0/meter/m_0');

  // Live WS pui.patch emitted by board 0 gets rewritten to /0/meter/m_0
  handlers['10.255.255.32'].lastWs.triggerOpen();
  handlers['10.255.255.32'].lastWs.pushEvent('pui.patch', { p: '/meter/m_0', t: [[1, '20.5V']] });
  assert.equal(frames.length, 1);
  assert.equal(frames[0].data.p, '/0/meter/m_0');
  agg2.pause();
});

// ---- Test 2: Merged Root "/" (Flat <= 8, Grouped > 8) & < 948 B 3-Pass Home Budgeter ----

test('Merged Root "/" (flat <= 8 vs grouped > 8) and 3-pass < 948 B Home Deck budgeter', () => {
  const clock = new VirtualClock();
  const storage = new MemoryStorage();

  // Create 2 boards: first with 3 mounts, second with 2 mounts => 5 total (flat!)
  let extraMounts = 0;
  function makeRows(prefix, count) {
    const rows = [];
    for (let i = 0; i < count; i++) {
      rows.push({ id: i, title: `${prefix} Dev ${i}`, sub: 'Online', icon: 1, open: `/dev/${i}` });
    }
    return rows;
  }

  function makeHeavyWidgets(mod, count) {
    const items = [];
    const deck = [];
    for (let i = 0; i < count; i++) {
      const wid = `w_${i}`;
      deck.push([mod, wid]);
      items.push({
        mod, wid,
        title: `Heavy Device ${i}`,
        target: `/${mod}/${wid}`,
        icon: 1,
        hash: 5000 + i,
        s: {
          el: [
            { id: 0, type: 'text', font: 'lg', fg: 255 },
            { id: 1, type: 'graph', series: [{ st: 2, c: 240 }, { st: 3, d: 50, fill: 1, c: 207, fc: 199 }] }
          ]
        },
        v: {
          t: [[0, '20.15V 2.50A', 255], [1, '1h22m10s'], [2, '45.2Wh', 252]],
          g: [[1, 0, 'gIGCg4SFhoeIiQ==', 1], [1, 1, 'PD4/QEFCQ0RFRg==', 1]]
        }
      });
    }
    return { deck, items };
  }

  const handlers = {
    '10.255.255.32': {
      onOp(op, params) {
        if (op === 'pui.open' && params.path === '/') {
          return { hit: false, path: '/', hash: 10 + extraMounts, s: { kind: 'menu', title: 'BTGW Root', rows: makeRows('RP2', 3 + extraMounts) }, v: {} };
        }
        if (op === 'pui.home') return makeHeavyWidgets('meter', 3);
        return { ok: true };
      }
    },
    '10.255.255.33': {
      onOp(op, params) {
        if (op === 'pui.open' && params.path === '/') {
          return { hit: false, path: '/', hash: 20 + extraMounts, s: { kind: 'menu', title: 'BTGW Root', rows: makeRows('C5', 2 + extraMounts) }, v: {} };
        }
        if (op === 'pui.home') return makeHeavyWidgets('anker', 3);
        return { ok: true };
      }
    }
  };

  const net = createMockNetwork(handlers);
  const agg = new PuiAggregator({
    boards: [
      { id: 'b0', name: 'Bench RP2', tag: 'RP2', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'Lab C5', tag: 'C5', host: '10.255.255.33', enabled: true }
    ],
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage
  });
  agg.resume();

  // 1. Flat Root (5 mounts <= 8)
  let reply = null;
  agg.handleWatchRpc({ id: 1, op: 'pui.open', params: { path: '/', have: 0 } }, (r) => { reply = r; });
  assert.equal(reply.result.hit, false);
  assert.equal(reply.result.s.rows.length, 5);
  assert.equal(reply.result.s.rows[0].open, '/0/dev/0');
  assert.equal(reply.result.s.rows[0].badge, 'RP2');
  assert.equal(reply.result.s.rows[3].open, '/1/dev/0');
  assert.equal(reply.result.s.rows[3].badge, 'C5');
  assert.equal(agg.hasAnySocket(), false); // Static Root opens 0 WebSockets!

  // Root cache HIT omits schema
  const rootHash = reply.result.hash;
  agg.handleWatchRpc({ id: 2, op: 'pui.open', params: { path: '/', have: rootHash } }, (r) => { reply = r; });
  assert.equal(reply.result.hit, true);
  assert.equal(reply.result.s, undefined);

  // 2. Grouped Root (5 + 6 = 11 mounts > 8)
  extraMounts = 3;
  agg.handleWatchRpc({ id: 3, op: 'pui.open', params: { path: '/', have: 0 } }, (r) => { reply = r; });
  assert.equal(reply.result.s.rows.length, 2);
  assert.equal(reply.result.s.rows[0].open, '/0');
  assert.equal(reply.result.s.rows[1].open, '/1');
  // Opening grouped board submenu "/1" fetches board 1's root with /1/ prefixes
  agg.handleWatchRpc({ id: 4, op: 'pui.open', params: { path: '/1', have: 0 } }, (r) => { reply = r; });
  assert.equal(reply.result.path, '/1');
  assert.equal(reply.result.s.rows.length, 5);
  assert.equal(reply.result.s.rows[0].open, '/1/dev/0');

  // 3. Cross-board pin order persistence & 3-pass < 948 B Home Deck budgeter (6 heavy cold widgets!)
  agg.handleWatchRpc({
    id: 5,
    op: 'pui.home_set',
    params: { deck: [['1:anker', 'w_0'], ['0:meter', 'w_0'], ['1:anker', 'w_1'], ['0:meter', 'w_1'], ['1:anker', 'w_2'], ['0:meter', 'w_2']] }
  }, (r) => { reply = r; });
  assert.equal(reply.result.ok, true);

  agg.handleWatchRpc({ id: 6, op: 'pui.home', params: {} }, (r) => { reply = r; });
  const wireStr = JSON.stringify(reply.result);
  assert.ok(wireStr.length < 948, `Cold 6-widget pui.home must be < 948 B, got ${wireStr.length} B`);
  assert.deepEqual(reply.result.deck[0], ['1:anker', 'w_0']); // persisted cross-board order!
  assert.deepEqual(reply.result.deck[1], ['0:meter', 'w_0']);
  assert.equal(agg.hasAnySocket(), false); // Home uses stateless HTTP only!
  agg.pause();
});

// ---- Test 3: Cross-Board pui.icons Routing & RAM Caching ----

test('Cross-board pui.icons routes hashes to owning board and caches in RAM', () => {
  const clock = new VirtualClock();
  const iconFetches = { '10.255.255.32': 0, '10.255.255.33': 0 };
  const handlers = {
    '10.255.255.32': {
      onOp(op, params) {
        if (op === 'pui.open' && params.path === '/') {
          return { hit: false, path: '/', hash: 1, s: { kind: 'menu', title: 'R', rows: [{ id: 0, title: 'M0', icon: 100100, open: '/m0' }] }, v: {} };
        }
        if (op === 'pui.icons') {
          iconFetches['10.255.255.32']++;
          return { icons: params.hashes.filter((h) => h === 100100).map((h) => ({ h, w: 24, h_px: 24, fmt: '1b', d: 'AAAA' })) };
        }
        return { ok: true };
      }
    },
    '10.255.255.33': {
      onOp(op, params) {
        if (op === 'pui.open' && params.path === '/') {
          return { hit: false, path: '/', hash: 2, s: { kind: 'menu', title: 'R', rows: [{ id: 0, title: 'A0', icon: 200200, open: '/a0' }] }, v: {} };
        }
        if (op === 'pui.icons') {
          iconFetches['10.255.255.33']++;
          return { icons: params.hashes.filter((h) => h === 200200).map((h) => ({ h, w: 24, h_px: 24, fmt: '1b', d: 'BBBB' })) };
        }
        return { ok: true };
      }
    }
  };

  const net = createMockNetwork(handlers);
  const agg = new PuiAggregator({
    boards: [
      { id: 'b0', name: 'B0', tag: 'RP2', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'B1', tag: 'C5', host: '10.255.255.33', enabled: true }
    ],
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage: new MemoryStorage()
  });
  agg.resume();

  // Discover icon owners via Root "/"
  agg.handleWatchRpc({ id: 1, op: 'pui.open', params: { path: '/', have: 0 } }, () => {});

  // Request icons from BOTH boards in a single watch RPC
  let reply = null;
  agg.handleWatchRpc({ id: 2, op: 'pui.icons', params: { hashes: [100100, 200200] } }, (r) => { reply = r; });
  assert.equal(reply.result.icons.length, 2);
  assert.equal(iconFetches['10.255.255.32'], 1);
  assert.equal(iconFetches['10.255.255.33'], 1);

  // Second request for the same hashes hits RAM cache with ZERO HTTP calls!
  agg.handleWatchRpc({ id: 3, op: 'pui.icons', params: { hashes: [100100, 200200] } }, (r) => { reply = r; });
  assert.equal(reply.result.icons.length, 2);
  assert.equal(iconFetches['10.255.255.32'], 1);
  assert.equal(iconFetches['10.255.255.33'], 1);
  agg.pause();
});

// ---- Test 4: lastSent Dedup, Graph-Append Base64 Coalescing & Diag Absorption ----

test('lastSent dedup, in-flight graph-append base64 coalescing, and local /sys id:99 diag absorption', () => {
  const clock = new VirtualClock();
  const storage = new MemoryStorage();
  storage.setItem('btgw-pui-cfg', JSON.stringify({
    boards: [{ id: 'b0', name: 'Bench', tag: 'RP2', host: '10.255.255.32', enabled: true }],
    mode: 'pkjs',
    power: 'balanced'
  }));
  const pebble = createMockPebble({ holdAck: true });
  let boardDiagCount = 0;
  const handlers = {
    '10.255.255.32': {
      onOp(op) {
        if (op === 'pui.act') boardDiagCount++;
        return { ok: true };
      }
    }
  };
  const net = createMockNetwork(handlers);
  const bridge = new WatchBridge({
    Pebble: pebble,
    storage,
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now
  });

  bridge.onAppMessage({ PUI_CTL: 'resume' });
  pebble.flushOne(true); // ack PUI_STATE: connected
  pebble.sent.length = 0;

  // 1. Exact lastSent dedup for non-append patches
  const pStatic = JSON.stringify({ evt: 'pui.patch', data: { p: '/sys', t: [[1, '1m 00s']] } });
  assert.equal(bridge.enqueueWatchJson(pStatic), true);
  pebble.flushOne(true);
  assert.equal(bridge.enqueueWatchJson(pStatic), false); // exact dup dropped!
  assert.equal(pebble.sent.length, 1);

  // 2. In-flight graph-append base64 coalescing
  // Put an in-flight dummy frame at queue[0] so queued graph patches sit at queue[1]
  bridge.enqueueWatchJson(JSON.stringify({ id: 99, ok: true, result: { ok: true } }));
  const g1 = JSON.stringify({ evt: 'pui.patch', data: { p: '/meter/m_0', t: [[1, '20.0V']], g: [[2, 0, b64EncodeBytes([0x10])], [2, 1, b64EncodeBytes([0xA1])]] } });
  const g2 = JSON.stringify({ evt: 'pui.patch', data: { p: '/meter/m_0', t: [[1, '20.1V']], g: [[2, 0, b64EncodeBytes([0x20])], [2, 1, b64EncodeBytes([0xB2])]] } });
  const g3 = JSON.stringify({ evt: 'pui.patch', data: { p: '/meter/m_0', t: [[1, '20.2V']], g: [[2, 0, b64EncodeBytes([0x30])], [2, 1, b64EncodeBytes([0xC3])]] } });
  assert.equal(bridge.enqueueWatchJson(g1), true);
  assert.equal(bridge.enqueueWatchJson(g2), true);
  assert.equal(bridge.enqueueWatchJson(g3), true);
  assert.equal(bridge.watchQueue.length, 2); // 1 in-flight + 1 coalesced graph patch!

  pebble.flushOne(true); // finish dummy frame -> sends coalesced graph patch!
  const sentCoalesced = JSON.parse(pebble.sent[pebble.sent.length - 1].PUI_MSG);
  assert.equal(sentCoalesced.data.t[0][1], '20.2V');
  assert.deepEqual(b64DecodeBytes(sentCoalesced.data.g[0][2]), [0x10, 0x20, 0x30]);
  assert.deepEqual(b64DecodeBytes(sentCoalesced.data.g[1][2]), [0xA1, 0xB2, 0xC3]);
  pebble.flushOne(true);

  // 3. Routine zero-error /sys id=99 diag absorbed locally (0 HTTP calls!), error > 0 forwarded
  const diagOk = { id: 50, op: 'pui.act', params: { path: '/sys', id: 99, ep: 0, et: 0, eto: 0 } };
  const diagErr = { id: 51, op: 'pui.act', params: { path: '/sys', id: 99, ep: 1, et: 0, eto: 0, err: 'parse' } };
  assert.equal(isRoutineZeroErrorDiag(diagOk), true);
  assert.equal(isRoutineZeroErrorDiag(diagErr), false);

  bridge.onAppMessage({ PUI_MSG: JSON.stringify(diagOk) });
  assert.equal(bridge.diagAbsorbedCount, 1);
  assert.equal(boardDiagCount, 0);
  pebble.flushOne(true);

  bridge.onAppMessage({ PUI_MSG: JSON.stringify(diagErr) });
  assert.equal(boardDiagCount, 1);
  pebble.flushOne(true);
  bridge.pauseAll();
});

// ---- Test 5: Lifecycle, Battery Duty-Cycling, Offline Backoff & Focused WS Board Switch ----

test('Lifecycle: standby/pause/bye/3x-NACK teardown, idle/wake cadence, offline backoff, and focused WS switch with pui.close', () => {
  const clock = new VirtualClock(10000);
  const storage = new MemoryStorage();
  storage.setItem('btgw-pui-cfg', JSON.stringify({
    boards: [
      { id: 'b0', name: 'Bench RP2', tag: 'RP2', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'Lab C5', tag: 'C5', host: '10.255.255.33', enabled: true }
    ],
    mode: 'auto',
    power: 'balanced'
  }));
  const pebble = createMockPebble();

  const b0Ops = [];
  const b1Ops = [];
  let b0HomeCount = 0;
  const handlers = {
    '10.255.255.32': {
      manualWsOpen: true,
      offline: false,
      onOp(op, params, tr) {
        b0Ops.push({ op, params, tr });
        if (op === 'pui.home') {
          b0HomeCount++;
          return {
            deck: [['meter', 'm_0']],
            items: [{ mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0', icon: 1, hash: 1, s: {}, v: { t: [[0, `${b0HomeCount}V`]] } }]
          };
        }
        if (op === 'pui.open') return { hit: false, path: params.path, hash: 11, s: { kind: 'canvas', el: [] }, v: {} };
        return { ok: true };
      }
    },
    '10.255.255.33': {
      manualWsOpen: true,
      offline: false,
      onOp(op, params, tr) {
        b1Ops.push({ op, params, tr });
        if (op === 'pui.home') {
          return {
            deck: [['anker', 'c1000_0']],
            items: [{ mod: 'anker', wid: 'c1000_0', title: 'C1000', target: '/anker/c1000_0', icon: 2, hash: 2, s: {}, v: { b: [[0, 80, 204, '80%']] } }]
          };
        }
        if (op === 'pui.open') return { hit: false, path: params.path, hash: 22, s: { kind: 'canvas', el: [] }, v: {} };
        return { ok: true };
      }
    }
  };

  const net = createMockNetwork(handlers);
  const bridge = new WatchBridge({
    Pebble: pebble,
    storage,
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now
  });

  // 1. Standby on ready -> PUI_CTL: "pause" cancels 1.5 s legacy grace -> 0 sockets, 0 timers, 0 traffic!
  bridge.onReady();
  bridge.onAppMessage({ PUI_CTL: 'pause' });
  clock.advance(5000);
  assert.equal(bridge.standby, true);
  assert.equal(net.openSockets.size, 0);
  assert.equal(clock.activeCount(), 0);
  assert.equal(net.httpLog.length, 0);

  // 2. PUI_CTL: "resume" -> open Home Deck (4 s balanced poll, 0 WebSockets)
  bridge.onAppMessage({ PUI_CTL: 'resume' });
  assert.equal(bridge.standby, false);
  bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 1, op: 'pui.home', params: {} }) });
  assert.equal(net.openSockets.size, 0);
  assert.equal(b0HomeCount, 1);

  // Advance 4000 ms -> balanced home poll fires once
  clock.advance(4000);
  assert.equal(b0HomeCount, 2);

  // 3. PUI_CTL: "idle" -> switches Home poll to 12 s (10-15 s range)
  bridge.onAppMessage({ PUI_CTL: 'idle' });
  clock.advance(8000);
  assert.equal(b0HomeCount, 2); // still silent at 8 s!
  clock.advance(4000);
  assert.equal(b0HomeCount, 3); // fires at 12 s!

  // 4. PUI_CTL: "wake" -> snaps back to active 4 s cadence immediately!
  bridge.onAppMessage({ PUI_CTL: 'wake' });
  assert.equal(b0HomeCount, 4); // immediate wake poll
  clock.advance(4000);
  assert.equal(b0HomeCount, 5); // back to 4 s!

  // 5. Focus live graph on Board 0 -> opens single WS on Board 0 with watch Pipe v2 profile
  bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 2, op: 'pui.open', params: { path: '/0/meter/m_0' } }) });
  assert.equal(net.openSockets.size, 1);
  const ws0 = handlers['10.255.255.32'].lastWs;
  ws0.triggerOpen();
  const sub0 = ws0.sent.find((m) => m.op === 'sys.sub');
  assert.ok(sub0);
  assert.deepEqual(sub0.params.core, []);
  assert.equal(sub0.params.min_interval_ms, 1500);
  assert.equal(sub0.params.burst, 4);

  // Idle while on live graph updates WS min_interval_ms to 12000; wake snaps back to 1500!
  bridge.onAppMessage({ PUI_CTL: 'idle' });
  const subIdle = ws0.sent[ws0.sent.length - 1];
  assert.equal(subIdle.op, 'sys.sub');
  assert.equal(subIdle.params.min_interval_ms, 12000);
  bridge.onAppMessage({ PUI_CTL: 'wake' });
  const subWake = ws0.sent[ws0.sent.length - 1];
  assert.equal(subWake.op, 'sys.sub');
  assert.equal(subWake.params.min_interval_ms, 1500);

  // 6. Switch focused screen to Board 1 -> sends pui.close to Board 0 & closes ws0, opens ws1!
  bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 3, op: 'pui.open', params: { path: '/1/anker/c1000_0' } }) });
  assert.ok(ws0.sent.some((m) => m.op === 'pui.close'), 'Switching boards MUST send pui.close to previous board');
  assert.equal(ws0.closed, true);
  assert.equal(net.openSockets.size, 1);
  const ws1 = handlers['10.255.255.33'].lastWs;
  ws1.triggerOpen();

  // 7. Offline backoff ladder 2 s -> 5 s -> 15 s -> 30 s on Board 1 WS drop
  handlers['10.255.255.33'].offline = true;
  const expected = BACKOFF_LADDER; // [2000, 5000, 15000, 30000]
  const b1Client = bridge.agg.boards[1];
  ws1.triggerClose();
  assert.equal(b1Client.backoffMs, expected[0]); // 2000
  clock.advance(2000);
  handlers['10.255.255.33'].lastWs.triggerClose();
  assert.equal(b1Client.backoffMs, expected[1]); // 5000
  clock.advance(5000);
  handlers['10.255.255.33'].lastWs.triggerClose();
  assert.equal(b1Client.backoffMs, expected[2]); // 15000
  clock.advance(15000);
  handlers['10.255.255.33'].lastWs.triggerClose();
  assert.equal(b1Client.backoffMs, expected[3]); // 30000
  clock.advance(30000);
  handlers['10.255.255.33'].lastWs.triggerClose();
  assert.equal(b1Client.backoffMs, 30000); // capped at 30 s!

  // 8. PUI_CTL: "bye" closes ALL sockets & cancels ALL timers (0 traffic)
  bridge.onAppMessage({ PUI_CTL: 'bye' });
  assert.equal(net.openSockets.size, 0);
  assert.equal(clock.activeCount(), 0);
  assert.equal(bridge.agg.hasAnySocket(), false);
  assert.equal(bridge.agg.hasAnyTimer(), false);

  // 9. 3x consecutive AppMessage NACK auto-pauses cleanly
  handlers['10.255.255.33'].offline = false;
  pebble.setForceNack(true);
  bridge.onAppMessage({ PUI_CTL: 'resume' }); // NACK #1 on PUI_STATE: connected
  assert.equal(bridge.standby, false);
  clock.advance(250); // NACK #2
  assert.equal(bridge.standby, false);
  clock.advance(250); // NACK #3 -> auto-pause!
  assert.equal(bridge.standby, true);
  assert.equal(net.openSockets.size, 0);
  assert.equal(clock.activeCount(), 0);
});

// ---- Test 6: 4-Board Overlapping IDs, Exact Routing (open/act/graph.*), Partial/Full Offline & Error ID Preservation ----

test('4-board overlapping device IDs, exact per-board routing (open/act/graph.*), offline resilience, and req.id preservation', () => {
  const clock = new VirtualClock(20000);
  const storage = new MemoryStorage();
  const opLog = [];

  const handlers = {
    '10.255.255.32': {
      manualWsOpen: true,
      offline: false,
      onOp(op, params) {
        opLog.push({ board: 0, op, params });
        if (op === 'pui.home') {
          return {
            deck: [['meter', 'm_0']],
            items: [{
              mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0',
              icon: 10, hash: 101, s: { el: [{ type: 'text' }] }, v: { t: [[0, '20.0V']] }
            }]
          };
        }
        if (op === 'pui.open' && params.path === '/') {
          return {
            hit: false, path: '/', hash: 10,
            s: { kind: 'menu', title: 'BTGW Root', rows: [{ id: 0, title: 'KM003C', to: '/meter/m_0', lo: '/meter/m_0/opts', ih: 1111 }] },
            v: {}
          };
        }
        if (op === 'pui.open' && params.path === '/meter/m_0') {
          return { hit: false, path: '/meter/m_0', hash: 11, s: { kind: 'canvas', title: 'KM003C', el: [] }, v: {} };
        }
        if (op === 'pui.act') return { ok: true, board: 0, path: params.path, gpath: params.gpath };
        if (op === 'graph.window') return { samples: [1, 2, 3], path: params.path };
        return { ok: true };
      }
    },
    '10.255.255.23': {
      manualWsOpen: true,
      offline: false,
      onOp(op, params) {
        opLog.push({ board: 1, op, params });
        if (op === 'pui.home') {
          return {
            deck: [['meter', 'm_0'], ['anker', 'c1000_0']],
            items: [
              { mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0', icon: 10, hash: 201, s: { el: [{ type: 'text' }] }, v: { t: [[0, '5.0V']] } },
              { mod: 'anker', wid: 'c1000_0', title: 'SOLIX C1000', target: '/anker/c1000_0', icon: 2, hash: 202, s: { el: [{ type: 'bar' }] }, v: { b: [[0, 75, 204, '75%']] } }
            ]
          };
        }
        if (op === 'pui.open' && params.path === '/') {
          return {
            hit: false, path: '/', hash: 20,
            s: {
              kind: 'menu', title: 'BTGW Root',
              rows: [
                { id: 0, title: 'KM003C', open: '/meter/m_0' },
                { id: 1, title: 'C1000', open: '/anker/c1000_0' }
              ]
            },
            v: {}
          };
        }
        if (op === 'pui.act' && params.id === 999) return { __error: 'bad_param' };
        if (op === 'pui.act') return { ok: true, board: 1, path: params.path };
        if (op === 'graph.query') return { board: 1, mod: params.mod };
        return { ok: true };
      }
    },
    '10.255.255.33': {
      manualWsOpen: true,
      offline: false,
      onOp(op, params) {
        opLog.push({ board: 2, op, params });
        if (op === 'pui.home') {
          return {
            deck: [['anker', 'c1000_0']],
            items: [{
              mod: 'anker', wid: 'c1000_0', title: 'SOLIX C1000', target: '/anker/c1000_0',
              icon: 2, hash: 301, s: { el: [{ type: 'bar' }] }, v: { b: [[0, 50, 204, '50%']] }
            }]
          };
        }
        if (op === 'pui.open' && params.path === '/') {
          return {
            hit: false, path: '/', hash: 30,
            s: { kind: 'menu', title: 'BTGW Root', rows: [{ id: 0, title: 'C1000', open: '/anker/c1000_0' }] },
            v: {}
          };
        }
        if (op === 'pui.act') return { ok: true, board: 2, path: params.path };
        return { ok: true };
      }
    },
    '10.255.255.34': {
      manualWsOpen: true,
      offline: true,
      onOp() { return { ok: true }; }
    }
  };

  const net = createMockNetwork(handlers);
  const pushedFrames = [];
  const agg = new PuiAggregator({
    boards: [
      { id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'RP2 Webapp', tag: 'RP2', host: '10.255.255.23', enabled: true },
      { id: 'b2', name: 'Lab C5', tag: 'C5', host: '10.255.255.33', enabled: true },
      { id: 'b3', name: 'Desk C6', tag: 'C6', host: '10.255.255.34', enabled: true }
    ],
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage,
    sendFrame: (txt) => pushedFrames.push(JSON.parse(txt))
  });
  agg.resume();

  // 1. pui.home merges overlapping meter/m_0 (boards 0 & 1) and anker/c1000_0 (boards 1 & 2), tolerating offline board 3
  let reply = null;
  agg.handleWatchRpc({ id: 101, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.equal(reply.id, 101);
  assert.equal(reply.ok, true);
  assert.deepEqual(reply.result.deck, [
    ['0:meter', 'm_0'],
    ['1:meter', 'm_0'],
    ['1:anker', 'c1000_0'],
    ['2:anker', 'c1000_0']
  ]);
  assert.equal(reply.result.items[0].title, 'FJ KM003C');
  assert.equal(reply.result.items[1].title, 'RP2 KM003C');
  assert.equal(reply.result.items[2].title, 'RP2 SOLIX C1000');
  assert.equal(reply.result.items[3].title, 'C5 SOLIX C1000');

  // 2. Merged Root "/" rewrites both `to` + `lo` and `open`, tags each row, and marks offline board 3
  agg.handleWatchRpc({ id: 102, op: 'pui.open', params: { path: '/', have: 0 } }, (r) => { reply = r; });
  assert.equal(reply.ok, true);
  const rows = reply.result.s.rows;
  assert.equal(rows.length, 5); // 1 (b0) + 2 (b1) + 1 (b2) + 1 offline (b3)
  assert.equal(rows[0].to, '/0/meter/m_0');
  assert.equal(rows[0].lo, '/0/meter/m_0/opts');
  assert.equal(rows[0].badge, 'FJ');
  assert.equal(rows[1].open, '/1/meter/m_0');
  assert.equal(rows[1].badge, 'RP2');
  assert.equal(rows[3].open, '/2/anker/c1000_0');
  assert.equal(rows[3].badge, 'C5');
  assert.equal(rows[4].sub, 'Offline');
  assert.equal(rows[4].open, '/3');

  // Opening board submenu /2 sets title to Board 2's name
  agg.handleWatchRpc({ id: 103, op: 'pui.open', params: { path: '/2', have: 0 } }, (r) => { reply = r; });
  assert.equal(reply.result.path, '/2');
  assert.equal(reply.result.s.title, 'Lab C5');

  // 3. pui.act routes to exact owning board and strips both path & gpath prefixes
  opLog.length = 0;
  agg.handleWatchRpc({ id: 104, op: 'pui.act', params: { path: '/0/meter/m_0/y0', gpath: '/0/meter/m_0', id: 'max', val: 250 } }, (r) => { reply = r; });
  assert.equal(opLog[opLog.length - 1].board, 0);
  assert.equal(opLog[opLog.length - 1].params.path, '/meter/m_0/y0');
  assert.equal(opLog[opLog.length - 1].params.gpath, '/meter/m_0');

  agg.handleWatchRpc({ id: 105, op: 'pui.act', params: { path: '/2/anker/c1000_0', id: 11 } }, (r) => { reply = r; });
  assert.equal(opLog[opLog.length - 1].board, 2);
  assert.equal(opLog[opLog.length - 1].params.path, '/anker/c1000_0');

  // Protocol error preserves the watch's exact req.id (106), NOT BoardClient's internal id!
  agg.handleWatchRpc({ id: 106, op: 'pui.act', params: { path: '/1/anker/c1000_0', id: 999 } }, (r) => { reply = r; });
  assert.equal(reply.id, 106);
  assert.equal(reply.ok, false);
  assert.equal(reply.error.code, 'bad_param');

  // Out-of-range board index returns not_found with watch req.id
  agg.handleWatchRpc({ id: 107, op: 'pui.act', params: { path: '/9/meter/m_0', id: 1 } }, (r) => { reply = r; });
  assert.equal(reply.id, 107);
  assert.equal(reply.ok, false);
  assert.equal(reply.error.code, 'not_found');

  // 4. Generic graph.* pass-through routes by path or mod prefix and strips prefixes
  agg.handleWatchRpc({ id: 108, op: 'graph.window', params: { path: '/0/meter/m_0', count: 64 } }, (r) => { reply = r; });
  assert.equal(reply.ok, true);
  assert.equal(reply.result.path, '/meter/m_0');
  assert.equal(opLog[opLog.length - 1].board, 0);

  agg.handleWatchRpc({ id: 109, op: 'graph.query', params: { mod: '1:meter', wid: 'm_0' } }, (r) => { reply = r; });
  assert.equal(reply.ok, true);
  assert.equal(reply.result.board, 1);
  assert.equal(reply.result.mod, 'meter');

  // 5. pui.tree on focused board 0 invalidates rootMenu and emits virtual pui.tree rev
  agg.handleWatchRpc({ id: 110, op: 'pui.open', params: { path: '/0/meter/m_0' } }, () => {});
  handlers['10.255.255.32'].lastWs.triggerOpen();
  pushedFrames.length = 0;
  handlers['10.255.255.32'].lastWs.pushEvent('pui.tree', { rev: 5 });
  assert.equal(pushedFrames.length, 1);
  assert.equal(pushedFrames[0].evt, 'pui.tree');
  assert.equal(agg.boards[0].rootMenu, null);

  // 6. All boards offline -> pui.home returns ok:false offline (with watch req.id) and keeps poll timer
  handlers['10.255.255.32'].offline = true;
  handlers['10.255.255.23'].offline = true;
  handlers['10.255.255.33'].offline = true;
  agg.handleWatchRpc({ id: 111, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.equal(reply.id, 111);
  assert.equal(reply.ok, false);
  assert.equal(reply.error.code, 'offline');
  assert.equal(agg.hasAnyTimer(), true);
  agg.pause();
});

// ---- Test 7: Settings Presets (.32 FJ & .23 RP2), HTTPS Preservation & Live Reconfig ----

test('Settings presets (.32 Fruit Jam, .23 RP2), HTTPS preservation, ID dedup, and live webview reconfig', () => {
  const url = settingsPage({
    boards: [
      { id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'RP2 Webapp', tag: 'RP2', host: '10.255.255.23', enabled: true }
    ],
    mode: 'pkjs',
    power: 'balanced'
  });
  const html = decodeURIComponent(url.slice('data:text/html;charset=utf-8,'.length));
  assert.ok(html.includes('Fruit Jam'));
  assert.ok(html.includes('10.255.255.32'));
  assert.ok(html.includes('10.255.255.23'));
  assert.ok(html.includes('Test All'));
  assert.ok(html.includes('oninput='));
  assert.ok(html.includes('https://'));

  // normalizeConfig preserves https:// and deduplicates colliding IDs
  const norm = normalizeConfig({
    boards: [
      { id: 'dup', name: 'Secure GW', tag: 'sec', host: 'https://gw.example.com:8443/ws', enabled: true },
      { id: 'dup', name: 'RP2', tag: 'rp2', host: '10.255.255.23', enabled: true },
      { id: 'dis', name: 'Off', tag: 'off', host: '10.255.255.34', enabled: false }
    ],
    mode: 'pkjs',
    power: 'live'
  });
  assert.equal(norm.boards.length, 3);
  assert.equal(norm.boards[0].host, 'https://gw.example.com:8443');
  assert.equal(norm.boards[0].tag, 'SEC');
  assert.notEqual(norm.boards[0].id, norm.boards[1].id);
  assert.equal(norm.boards[2].enabled, false);

  // WatchBridge onWebviewClosed pushes pui.tree + PUI_CFG_MODE when active
  const clock = new VirtualClock();
  const storage = new MemoryStorage();
  const pebble = createMockPebble();
  const net = createMockNetwork({});
  const bridge = new WatchBridge({
    Pebble: pebble,
    storage,
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now
  });
  bridge.onAppMessage({ PUI_CTL: 'resume' });
  pebble.sent.length = 0;

  const resp = encodeURIComponent(JSON.stringify({
    boards: [
      { id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'RP2 Webapp', tag: 'RP2', host: '10.255.255.23', enabled: true }
    ],
    mode: 'pkjs',
    power: 'live'
  }));
  bridge.onWebviewClosed(resp);
  assert.equal(bridge.agg.boards.length, 2);
  assert.equal(bridge.agg.boards[1].host, '10.255.255.23');
  const treeMsg = pebble.sent.find((m) => m.PUI_MSG && JSON.parse(m.PUI_MSG).evt === 'pui.tree');
  const modeMsg = pebble.sent.find((m) => m.PUI_CFG_MODE === 'pkjs');
  assert.ok(treeMsg, 'Reconfiguring boards while active must emit pui.tree');
  assert.ok(modeMsg, 'Reconfiguring settings must push PUI_CFG_MODE');
  bridge.pauseAll();
});

// ---- Test 8: Single-Board Offline Recovery & Multi-Board Non-Blocking Early Reply ----

test('Single-board pui.home offline recovery schedules poll and emits pui.tree when board returns', () => {
  const clock = new VirtualClock();
  const storage = new MemoryStorage();
  const pushed = [];
  const handlers = {
    '10.255.255.32': {
      offline: true,
      onOp(op) {
        if (op === 'pui.home') {
          return {
            deck: [['meter', 'm_0']],
            items: [{
              mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0',
              icon: 1, hash: 101, s: { el: [{ type: 'text' }] }, v: { t: [[0, '5.00V']] }
            }]
          };
        }
        return { ok: true };
      }
    }
  };
  const net = createMockNetwork(handlers);
  const agg = new PuiAggregator({
    boards: [{ id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true }],
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage,
    sendFrame: (txt) => pushed.push(JSON.parse(txt))
  });
  agg.resume();

  let reply = null;
  agg.handleWatchRpc({ id: 201, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.equal(reply.id, 201);
  assert.equal(reply.ok, false);
  assert.equal(reply.error.code, 'offline');
  assert.equal(reply.error.message, 'Board offline');
  assert.equal(agg.hasAnyTimer(), true, 'single-board offline pui.home must schedule recovery poll');

  // Board comes back online; next home poll detects new device and pushes pui.tree!
  handlers['10.255.255.32'].offline = false;
  clock.advance(4500);
  const treeEvt = pushed.find((m) => m.evt === 'pui.tree');
  assert.ok(treeEvt, 'single-board recovery must emit pui.tree so watch reloads home');

  // Subsequent explicit pui.home succeeds immediately even if board had been in backoff
  agg.handleWatchRpc({ id: 202, op: 'pui.home', params: {} }, (r) => { reply = r; });
  assert.equal(reply.ok, true);
  assert.equal(reply.result.items[0].title, 'KM003C');

  agg.pause();
  assert.equal(agg.hasAnyTimer(), false);
});

test('Multi-board pui.home and Root "/" reply within grace window when one board hangs (no 4s stall)', () => {
  const clock = new VirtualClock();
  const storage = new MemoryStorage();
  const pushed = [];

  class HangingXHR {
    constructor() { this.readyState = 0; this.status = 0; this.responseText = ''; }
    open(method, url) { this.url = url; this.host = url.replace(/^https?:\/\//i, '').split('/')[0]; }
    setRequestHeader() {}
    abort() { this.aborted = true; }
    send(body) {
      const req = JSON.parse(body);
      if (this.host === '10.255.255.32') {
        this.readyState = 4;
        this.status = 200;
        const result = req.op === 'pui.home'
          ? { deck: [['meter', 'm_0']], items: [{ mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0', icon: 1, hash: 101, s: { el: [{ type: 'text' }] }, v: { t: [[0, '5.0V']] } }] }
          : { hit: false, path: '/', hash: 11, s: { kind: 'menu', title: 'BTGW Root', rows: [{ id: 0, title: 'KM003C', open: '/meter/m_0' }] }, v: {} };
        this.responseText = JSON.stringify({ id: req.id, ok: true, result });
        if (this.onreadystatechange) this.onreadystatechange();
      }
      // 10.255.255.23 hangs silently until BoardClient's 4000 ms timeout fires!
    }
  }

  const agg = new PuiAggregator({
    boards: [
      { id: 'b0', name: 'Fruit Jam', tag: 'FJ', host: '10.255.255.32', enabled: true },
      { id: 'b1', name: 'RP2 Webapp', tag: 'RP2', host: '10.255.255.23', enabled: true }
    ],
    XMLHttpRequest: HangingXHR,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
    storage,
    sendFrame: (txt) => pushed.push(JSON.parse(txt))
  });
  agg.resume();

  // 1. pui.home replies after 650 ms grace (well before 4000 ms hang timeout!)
  let homeReply = null;
  agg.handleWatchRpc({ id: 301, op: 'pui.home', params: {} }, (r) => { homeReply = r; });
  assert.equal(homeReply, null);
  clock.advance(700);
  assert.ok(homeReply, 'pui.home must reply within grace window instead of waiting 4s');
  assert.equal(homeReply.ok, true);
  assert.equal(homeReply.result.items.length, 1);
  assert.equal(homeReply.result.items[0].title, 'FJ KM003C');

  // 2. Merged Root "/" also replies within 650 ms grace with board 1 marked Offline
  let rootReply = null;
  agg.handleWatchRpc({ id: 302, op: 'pui.open', params: { path: '/', have: 0 } }, (r) => { rootReply = r; });
  clock.advance(700);
  assert.ok(rootReply, 'merged root must reply within grace window');
  assert.equal(rootReply.ok, true);
  assert.equal(rootReply.result.s.rows.length, 2);
  assert.equal(rootReply.result.s.rows[0].badge, 'FJ');
  assert.equal(rootReply.result.s.rows[1].sub, 'Offline');

  agg.pause();
  assert.equal(agg.hasAnyTimer(), false, 'pause() must cancel all grace and poll timers');
});

test('WatchBridge wakes from 3-NACK standby when watch sends a new PUI_MSG RPC, but stays paused for BLE pause', () => {
  const clock = new VirtualClock();
  const storage = new MemoryStorage();
  const pebble = createMockPebble();
  const handlers = {
    '10.255.255.32': {
      onOp(op) {
        if (op === 'pui.home') {
          return {
            deck: [['meter', 'm_0']],
            items: [{
              mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0',
              icon: 1, hash: 101, s: { el: [{ type: 'text' }] }, v: { t: [[0, '5.0V']] }
            }]
          };
        }
        return { ok: true };
      }
    }
  };
  const net = createMockNetwork(handlers);
  const bridge = new WatchBridge({
    Pebble: pebble,
    storage,
    XMLHttpRequest: net.MockXHR,
    WebSocket: net.MockWebSocket,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now
  });

  // Boot with explicit resume, then simulate 3 NACKs putting PKJS into sleep standby
  bridge.onAppMessage({ PUI_CTL: 'resume' });
  assert.equal(bridge.standby, false);
  pebble.setForceNack(true);
  bridge.sendToWatch({ PUI_MSG: '{"evt":"pui.tree","data":{"rev":2}}' });
  clock.advance(600);
  assert.equal(bridge.standby, true, '3 consecutive NACKs must enter standby');

  // Now phone link recovers and watch sends pui.home without a fresh resume -> must wake and reply!
  pebble.setForceNack(false);
  pebble.sent.length = 0;
  bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 42, op: 'pui.home', params: {} }) });
  assert.equal(bridge.standby, false);
  const homeReply = pebble.sent
    .filter((m) => m.PUI_MSG)
    .map((m) => JSON.parse(m.PUI_MSG))
    .find((j) => j.id === 42);
  assert.ok(homeReply && homeReply.ok === true, 'pui.home after NACK standby must auto-wake and reply');

  // Explicit BLE pause MUST keep PKJS paused even if a stale PUI_MSG arrives
  bridge.onAppMessage({ PUI_CTL: 'pause' });
  assert.equal(bridge.standby, true);
  pebble.sent.length = 0;
  bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 43, op: 'pui.home', params: {} }) });
  assert.equal(bridge.standby, true);
  assert.equal(pebble.sent.length, 0);
  bridge.pauseAll();
});

test('Default setTimeout/clearTimeout wrappers never invoke with wrong receiver (Android WebView Illegal invocation)', () => {
  const origSet = globalThis.setTimeout;
  const origClear = globalThis.clearTimeout;
  const ids = [];
  // Simulate Android WebView WebIDL brand check on setTimeout/clearTimeout
  globalThis.setTimeout = function strictSetTimeout(fn, ms) {
    if (this !== undefined && this !== globalThis) throw new TypeError('Illegal invocation');
    const id = origSet(fn, ms);
    ids.push(id);
    return id;
  };
  globalThis.clearTimeout = function strictClearTimeout(id) {
    if (this !== undefined && this !== globalThis) throw new TypeError('Illegal invocation');
    return origClear(id);
  };
  try {
    const net = createMockNetwork({
      '10.255.255.32': {
        onOp(op) {
          if (op === 'pui.home') return { deck: [['meter', 'm_0']], items: [{ mod: 'meter', wid: 'm_0', title: 'KM003C', target: '/meter/m_0', icon: 1, hash: 1, s: { el: [] }, v: {} }] };
          return { ok: true };
        }
      }
    });
    const pebble = createMockPebble();
    const bridge = new WatchBridge({
      Pebble: pebble,
      storage: new MemoryStorage(),
      XMLHttpRequest: net.MockXHR,
      WebSocket: net.MockWebSocket
    });
    // Must not throw TypeError: Illegal invocation in onReady, activate, or callOp!
    bridge.onReady();
    bridge.onAppMessage({ PUI_CTL: 'resume' });
    bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 1, op: 'sys.sub', params: {} }) });
    bridge.onAppMessage({ PUI_MSG: JSON.stringify({ id: 2, op: 'pui.home', params: {} }) });
    const home = pebble.sent.filter((m) => m.PUI_MSG).map((m) => JSON.parse(m.PUI_MSG)).find((j) => j.id === 2);
    assert.ok(home && home.ok === true && home.result.items.length === 1);
    bridge.pauseAll();
  } finally {
    for (const id of ids) origClear(id);
    globalThis.setTimeout = origSet;
    globalThis.clearTimeout = origClear;
  }
});
