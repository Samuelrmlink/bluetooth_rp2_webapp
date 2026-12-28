import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

globalThis.location = new URL('http://esp32c5.local/');

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(__dirname, '../../..');

const { Features, loadOrder } = await import('../../js/features.js');
const { PeerHost } = await import('../../js/windows/peers.js');
const { b64encode } = await import('../../js/xfer/link.js');
const fsMod = await import('../../js/fs.js');

function createVirtualClock() {
  let now = 0;
  let nextId = 1;
  const timers = new Map();

  function setTimer(fn, delay = 0) {
    const id = nextId++;
    const ms = Math.max(0, Number(delay) || 0);
    const rec = { id, fn, at: now + ms, delay: ms, cancelled: false };
    timers.set(id, rec);
    return {
      _id: id,
      unref() {},
    };
  }

  function clearTimer(handle) {
    if (handle == null) return;
    const id = typeof handle === 'object' ? handle._id : handle;
    const rec = timers.get(id);
    if (rec) {
      rec.cancelled = true;
      timers.delete(id);
    }
  }

  async function flushMicrotasks(rounds = 8) {
    for (let i = 0; i < rounds; i++) {
      await Promise.resolve();
    }
  }

  async function advance(ms) {
    const target = now + ms;
    await flushMicrotasks();
    while (true) {
      let next = null;
      for (const rec of timers.values()) {
        if (rec.cancelled || rec.at > target) continue;
        if (!next || rec.at < next.at || (rec.at === next.at && rec.id < next.id)) {
          next = rec;
        }
      }
      if (!next) break;
      timers.delete(next.id);
      now = next.at;
      next.fn();
      await flushMicrotasks();
    }
    now = target;
    await flushMicrotasks();
  }

  return {
    get now() { return now; },
    get pendingDelays() { return [...timers.values()].map((t) => t.delay); },
    setTimeout: setTimer,
    clearTimeout: clearTimer,
    flushMicrotasks,
    advance,
  };
}

function bootPackLoader({ manifest, fetchImpl, clock }) {
  const src = fs.readFileSync(path.join(REPO, 'web/dev/pack-loader.js'), 'utf8');
  const blobUrls = new Map();
  let blobSeq = 1;
  const appendedHead = [];
  const appendedBody = [];
  const win = {
    indexedDB: null,
  };
  const doc = {
    head: { appendChild(el) { appendedHead.push(el); } },
    body: { textContent: '', appendChild(el) { appendedBody.push(el); } },
    getElementById(id) {
      if (id === 'btgw-manifest') return { textContent: JSON.stringify(manifest) };
      if (id === 'btgw-pack-hide') return { remove() {} };
      return null;
    },
    createElement(tag) {
      return { tag, dataset: {}, textContent: '', type: '' };
    },
  };
  const ctx = {
    window: win,
    document: doc,
    location: { search: '' },
    URLSearchParams,
    Blob,
    AbortController,
    URL: {
      createObjectURL(b) {
        const u = `blob:pack-${blobSeq++}`;
        blobUrls.set(u, b);
        return u;
      },
      revokeObjectURL(u) { blobUrls.delete(u); },
    },
    fetch: fetchImpl,
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    Promise,
    Error,
    Math,
    Date,
    JSON,
    Object,
    RegExp,
    encodeURIComponent,
  };
  vm.runInNewContext(src, ctx, { filename: 'pack-loader.js' });
  return { window: win, document: doc, blobUrls, appendedHead, appendedBody };
}

function makeCorePack(v = 'aaaa1111') {
  return JSON.stringify({
    v,
    entry: 'js/app.js',
    files: { 'js/app.js': 'export const ok = true;' },
    css: [],
  });
}

function makeFeaturePack(v, modPath = 'js/windows/peers.js') {
  return JSON.stringify({
    v,
    modules: [[modPath, 'export const peerOk = true;', []]],
  });
}

function makeFakeApp({ mdnsPeersImpl, wsFsImpl } = {}) {
  const listeners = new Map();
  const windows = new Map();
  const fakeWs = {
    connected: true,
    transport: 'ws',
    on(topic, fn) {
      if (!listeners.has(topic)) listeners.set(topic, new Set());
      listeners.get(topic).add(fn);
      return () => listeners.get(topic)?.delete(fn);
    },
    off(topic, fn) { listeners.get(topic)?.delete(fn); },
    emit(topic, data) {
      for (const fn of listeners.get(topic) || []) fn(data);
    },
    async call(op, params = {}, node = null) {
      if (!node && op === 'mdns.peers') {
        return mdnsPeersImpl ? mdnsPeersImpl() : { enabled: true, peers: [] };
      }
      if (node && op === 'sys.info') {
        return { board: 'fruitjam', modules: ['fs', 'pex'] };
      }
      if (node && op === 'ui.list') {
        return { ui: [] };
      }
      if (node && op === 'fs.read' && wsFsImpl) {
        return wsFsImpl(params, node);
      }
      throw Object.assign(new Error('not found'), { code: 'not_found' });
    },
    scope(peerName) {
      const scoped = new Map();
      return {
        get connected() { return fakeWs.connected; },
        get transport() { return 'ws'; },
        park() {},
        unpark() {},
        close() { scoped.clear(); },
        on(t, fn) {
          if (!scoped.has(t)) scoped.set(t, new Set());
          scoped.get(t).add(fn);
          return () => scoped.get(t)?.delete(fn);
        },
        off(t, fn) { scoped.get(t)?.delete(fn); },
        call(op, params) { return fakeWs.call(op, params, peerName); },
      };
    },
  };
  const app = {
    ws: fakeWs,
    prefs: {},
    popover: null,
    tabsMode: false,
    hostedMode: false,
    bleLink: null,
    serialLink: null,
    windows,
    registerDialog(d) { return d; },
    peersChanged() {},
    log() {},
    window(id) { return windows.get(id)?.win ?? null; },
    show(id) { return windows.get(id)?.win ?? null; },
    addWindow(id, meta) {
      const win = {};
      windows.set(id, { def: { id, ...meta }, el: { closest: () => ({ id: 'pane-park' }) }, win });
      return win;
    },
    removeWindow(id) { windows.delete(id); },
  };
  return { app, fakeWs, windows };
}

test('pack-loader.js stays strict ES5-compatible (no const/let/arrow functions)', () => {
  const src = fs.readFileSync(path.join(REPO, 'web/dev/pack-loader.js'), 'utf8');
  const stripped = src
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/\/\/[^\n]*/g, '')
    .replace(/'(?:\\.|[^'\\])*'/g, "''")
    .replace(/"(?:\\.|[^"\\])*"/g, '""');
  assert.equal(/\b(const|let|class|async|await)\b/.test(stripped), false, 'expected ES5 keywords only');
  assert.equal(/=>/.test(stripped), false, 'expected no arrow functions in pack-loader.js');
});

test('pack-loader.js retries stalled & 5xx pack fetches, resets watchdog per chunk, and fails fast on 404 & hash mismatch', async () => {
  const clock = createVirtualClock();
  const coreText = makeCorePack('aaaa1111');
  const peersText = makeFeaturePack('bbbb2222', 'js/windows/peers.js');
  const midStallText = makeFeaturePack('cccc3333', 'js/windows/mid.js');
  const manifest = {
    core: { pack: 'pack.json', v: 'aaaa1111', bytes: coreText.length },
    shipped: ['peers', 'mid', 'missing404', 'mismatch', 'netfail'],
    owner: {
      'js/windows/peers.js': 'peers',
      'js/windows/mid.js': 'mid',
    },
    table: {
      peers: { pack: 'p/peers.json', v: 'bbbb2222', bytes: peersText.length, requires: [] },
      mid: { pack: 'p/mid.json', v: 'cccc3333', bytes: midStallText.length, requires: [] },
      missing404: { pack: 'p/missing404.json', v: 'dddd4444', bytes: 100, requires: [] },
      mismatch: { pack: 'p/mismatch.json', v: 'eeee5555', bytes: 100, requires: [] },
      netfail: { pack: 'p/netfail.json', v: 'ffff6666', bytes: 100, requires: [] },
    },
  };

  const calls = [];
  const abortedSignals = [];
  const counts = {};

  const fetchImpl = (url, opts = {}) => {
    const u = String(url);
    calls.push({ url: u, at: clock.now, signal: opts.signal || null });
    counts[u] = (counts[u] || 0) + 1;
    const n = counts[u];

    if (u.startsWith('pack.json')) {
      return Promise.resolve({ ok: true, status: 200, text: () => Promise.resolve(coreText) });
    }

    if (u.startsWith('p/peers.json')) {
      // Attempt 1: stalls completely (never resolves) -> watchdog aborts at 8000ms
      if (n === 1) {
        opts.signal?.addEventListener('abort', () => abortedSignals.push('peers-1'));
        return new Promise(() => {});
      }
      // Attempt 2: HTTP 503 -> retried after 1200ms
      if (n === 2) {
        return Promise.resolve({ ok: false, status: 503, text: () => Promise.resolve('busy') });
      }
      // Attempt 3: streams two chunks 5000ms apart (10s total > 8s, must NOT abort because each chunk resets timer!)
      const enc = new TextEncoder().encode(peersText);
      const half = Math.floor(enc.length / 2);
      let step = 0;
      return Promise.resolve({
        ok: true,
        status: 200,
        body: {
          getReader() {
            return {
              read() {
                step++;
                if (step === 1) {
                  return new Promise((resolve) => {
                    clock.setTimeout(() => resolve({ done: false, value: enc.slice(0, half) }), 5000);
                  });
                }
                if (step === 2) {
                  return new Promise((resolve) => {
                    clock.setTimeout(() => resolve({ done: false, value: enc.slice(half) }), 5000);
                  });
                }
                return Promise.resolve({ done: true, value: undefined });
              },
              cancel() { return Promise.resolve(); },
            };
          },
        },
      });
    }

    if (u.startsWith('p/mid.json')) {
      // Attempt 1: delivers first chunk, then stalls forever on chunk 2
      if (n === 1) {
        opts.signal?.addEventListener('abort', () => abortedSignals.push('mid-1'));
        let step = 0;
        return Promise.resolve({
          ok: true,
          status: 200,
          body: {
            getReader() {
              return {
                read() {
                  step++;
                  if (step === 1) return Promise.resolve({ done: false, value: new Uint8Array([123]) });
                  return new Promise(() => {});
                },
                cancel() { return Promise.resolve(); },
              };
            },
          },
        });
      }
      return Promise.resolve({ ok: true, status: 200, text: () => Promise.resolve(midStallText) });
    }

    if (u.startsWith('p/missing404.json')) {
      return Promise.resolve({ ok: false, status: 404, text: () => Promise.resolve('not found') });
    }

    if (u.startsWith('p/mismatch.json')) {
      const wrongHashPack = makeFeaturePack('99999999', 'js/windows/mismatch.js');
      return Promise.resolve({ ok: true, status: 200, text: () => Promise.resolve(wrongHashPack) });
    }

    if (u.startsWith('p/netfail.json')) {
      return Promise.reject(new TypeError('network error'));
    }

    return Promise.resolve({ ok: false, status: 404, text: () => Promise.resolve('') });
  };

  const env = bootPackLoader({ manifest, fetchImpl, clock });
  await clock.flushMicrotasks();
  assert.ok(env.window.btgwPack, 'core pack booted');

  // 1) Stalled fetch + HTTP 503 retry + slow chunked stream that resets stall timer
  const progressEvents = [];
  const peersPromise = env.window.btgwPack.load('peers', (got, total) => progressEvents.push([got, total]));
  await clock.flushMicrotasks();
  assert.equal(counts['p/peers.json?v=bbbb2222'], 1);

  // Trigger 8000ms stall timeout on attempt 1
  await clock.advance(8000);
  assert.ok(abortedSignals.includes('peers-1'), 'stalled fetch aborted via AbortController');
  assert.equal(counts['p/peers.json?v=bbbb2222'], 1, 'waits 500ms backoff before retry 1');

  // Advance 500ms -> attempt 2 fires and gets HTTP 503
  await clock.advance(500);
  assert.equal(counts['p/peers.json?v=bbbb2222'], 2);

  // Advance 1199ms -> attempt 3 not yet fired
  await clock.advance(1199);
  assert.equal(counts['p/peers.json?v=bbbb2222'], 2);

  // Advance 1ms (total 1200ms) -> attempt 3 starts streaming
  await clock.advance(1);
  assert.equal(counts['p/peers.json?v=bbbb2222'], 3);

  // Advance 5000ms (chunk 1 arrives, resets 8000ms timer) + 5000ms (chunk 2 arrives, 10s total > 8s)
  await clock.advance(5000);
  assert.equal(counts['p/peers.json?v=bbbb2222'], 3, 'chunk 1 reset watchdog');
  await clock.advance(5000);
  await peersPromise;
  assert.ok(env.window.btgwPack.urls['js/windows/peers.js'], 'peers module blob created');
  assert.ok(progressEvents.length >= 2, 'progress reported across chunks');

  // 2) Mid-stream stall aborts and succeeds on retry
  const midPromise = env.window.btgwPack.load('mid');
  await clock.flushMicrotasks();
  await clock.advance(8000);
  assert.ok(abortedSignals.includes('mid-1'), 'mid-stream stall aborted');
  await clock.advance(500);
  await midPromise;
  assert.equal(counts['p/mid.json?v=cccc3333'], 2);
  assert.ok(env.window.btgwPack.urls['js/windows/mid.js']);

  // 3) HTTP 404 fails fast (no retry)
  await assert.rejects(env.window.btgwPack.load('missing404'), /HTTP 404/);
  assert.equal(counts['p/missing404.json?v=dddd4444'], 1, '404 must not retry');

  // 4) Hash mismatch fails fast (no retry)
  await assert.rejects(env.window.btgwPack.load('mismatch'), /not the one this page was built with/);
  assert.equal(counts['p/mismatch.json?v=eeee5555'], 1, 'hash mismatch must not retry');

  // 5) Persistent network error retries 2 times (3 total attempts) with 500ms and 1200ms backoff
  let netErr = null;
  const netPromise = env.window.btgwPack.load('netfail').catch((e) => { netErr = e; });
  await clock.flushMicrotasks();
  assert.equal(counts['p/netfail.json?v=ffff6666'], 1);
  await clock.advance(500);
  assert.equal(counts['p/netfail.json?v=ffff6666'], 2);
  await clock.advance(1200);
  assert.equal(counts['p/netfail.json?v=ffff6666'], 3);
  await netPromise;
  assert.ok(netErr instanceof TypeError, 'rejected after exhausting 3 attempts');
  assert.equal(counts['p/netfail.json?v=ffff6666'], 3, 'max 3 total attempts');
});

test('features.json loads peers before files, lua, pex, dev-anker, dev-pinecil, dev-ws2812', () => {
  const table = JSON.parse(fs.readFileSync(path.join(REPO, 'web/features.json'), 'utf8')).features;
  const features = new Features({ table });
  const order = loadOrder(table, features.ids());

  const idx = (id) => {
    const i = order.indexOf(id);
    assert.ok(i >= 0, `expected ${id} in loadOrder`);
    return i;
  };

  // peers must come after its requirements
  for (const req of ['ble', 'web-ble', 'devices']) {
    assert.ok(idx(req) < idx('peers'), `expected ${req} before peers, got ${order.join(', ')}`);
  }

  // peers must come before large editor/PEX/device packs
  for (const later of ['files', 'lua', 'pex', 'dev-anker', 'dev-pinecil', 'dev-ws2812']) {
    assert.ok(idx('peers') < idx(later), `expected peers before ${later}, got ${order.join(', ')}`);
  }
});

test('PeerHost._refresh() retries rapidly (3s, 6s, 12s, capped at 60s), resets on success, and cleans up on _stop()', async () => {
  const origWindow = globalThis.window;
  const origSetTimeout = globalThis.setTimeout;
  const origClearTimeout = globalThis.clearTimeout;
  globalThis.window = {};

  const scheduled = [];
  let seq = 1;
  globalThis.setTimeout = (fn, ms) => {
    const rec = { id: seq++, fn, ms, cleared: false, unref() {} };
    scheduled.push(rec);
    return rec;
  };
  globalThis.clearTimeout = (handle) => {
    if (handle && typeof handle === 'object') handle.cleared = true;
  };

  let failLeft = 4;
  let callCount = 0;
  const { app } = makeFakeApp({
    mdnsPeersImpl: async () => {
      callCount++;
      if (failLeft > 0) {
        failLeft--;
        throw new Error('mdns.peers timed out');
      }
      return { enabled: true, peers: [{ name: 'btgw-fruitjam', ip: '192.168.1.90', port: 80 }] };
    },
  });

  const host = new PeerHost(app);
  try {
    // Initial _refresh() triggered from _start() failed once -> scheduled 3000ms retry
    for (let i = 0; i < 6; i++) await Promise.resolve();
    assert.equal(callCount, 1);
    assert.equal(host._refreshFails, 1);
    assert.equal(scheduled.length, 1);
    assert.equal(scheduled[0].ms, 3000, 'first retry delay should be 3000ms');

    // Trigger retry 1 -> fails -> schedules 6000ms
    scheduled[0].fn();
    for (let i = 0; i < 6; i++) await Promise.resolve();
    assert.equal(callCount, 2);
    assert.equal(host._refreshFails, 2);
    assert.equal(scheduled[1].ms, 6000, 'second retry delay should be 6000ms');

    // Trigger retry 2 -> fails -> schedules 12000ms
    scheduled[1].fn();
    for (let i = 0; i < 6; i++) await Promise.resolve();
    assert.equal(callCount, 3);
    assert.equal(host._refreshFails, 3);
    assert.equal(scheduled[2].ms, 12000, 'third retry delay should be 12000ms');

    // Trigger retry 3 -> fails -> capped at SAFETY_MS (60000ms)
    scheduled[2].fn();
    for (let i = 0; i < 6; i++) await Promise.resolve();
    assert.equal(callCount, 4);
    assert.equal(host._refreshFails, 4);
    assert.equal(scheduled[3].ms, 60000, 'fourth retry delay should be capped at 60000ms');

    // Trigger retry 4 -> succeeds -> resets _refreshFails to 0 and clears _retryTimer
    scheduled[3].fn();
    for (let i = 0; i < 10; i++) await Promise.resolve();
    assert.equal(callCount, 5);
    assert.equal(host._refreshFails, 0, '_refreshFails reset on success');
    assert.equal(host._retryTimer, null, '_retryTimer cleared on success');
    assert.ok(host.peers.has('btgw-fruitjam'), 'peer discovered after fast retries');

    // Subsequent failure starts back at 3000ms and is cleared by _stop()
    failLeft = 1;
    await host._refresh();
    const lastTimer = scheduled[scheduled.length - 1];
    assert.equal(lastTimer.ms, 3000, 'backoff restarts at 3000ms after prior success');
    assert.equal(lastTimer.cleared, false);
    host._stop();
    assert.equal(lastTimer.cleared, true, '_stop() clears pending _retryTimer');
    assert.equal(host._retryTimer, null);
    assert.equal(host._refreshFails, 0);
  } finally {
    host._stop();
    host._dropAll();
    globalThis.setTimeout = origSetTimeout;
    globalThis.clearTimeout = origClearTimeout;
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});

test('PeerHost._refresh() real-clock fast retry recovers quickly after initial mdns.peers timeout', async () => {
  const origWindow = globalThis.window;
  globalThis.window = {};
  let attempts = 0;
  const { app } = makeFakeApp({
    mdnsPeersImpl: async () => {
      attempts++;
      if (attempts === 1) throw new Error('timed out');
      return { enabled: true, peers: [{ name: 'btgw-pico2', ip: '192.168.1.91', port: 80 }] };
    },
  });

  const t0 = Date.now();
  const host = new PeerHost(app, { refreshRetryMs: [25, 50, 100] });
  try {
    for (let i = 0; i < 40; i++) {
      if (host.peers.has('btgw-pico2')) break;
      await new Promise((r) => setTimeout(r, 15));
    }
    const elapsed = Date.now() - t0;
    assert.equal(attempts, 2);
    assert.ok(host.peers.has('btgw-pico2'), 'peer discovered on fast retry');
    assert.ok(elapsed < 1000, `expected rapid recovery, took ${elapsed}ms`);
  } finally {
    host._stop();
    host._dropAll();
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});

test('PeerSession._fetchPeerHttpBytes() enforces <= 2 concurrent HTTP proxy requests, cleans up on errors, and times out stalled fetches', async () => {
  const origFetch = globalThis.fetch;
  const origWindow = globalThis.window;
  globalThis.window = {};
  fsMod.setFsBackend(null);
  fsMod.setTargetHost(null);

  let inFlight = 0;
  let maxInFlight = 0;
  let stallAborted = false;

  globalThis.fetch = async (url, opts = {}) => {
    const u = String(url);
    inFlight++;
    if (inFlight > maxInFlight) maxInFlight = inFlight;
    try {
      if (u.includes('stalled.js')) {
        return await new Promise((_, reject) => {
          opts.signal?.addEventListener('abort', () => {
            stallAborted = true;
            reject(new Error('aborted'));
          });
        });
      }
      await new Promise((r) => setTimeout(r, 35));
      if (u.includes('err_net')) {
        throw new Error('ECONNRESET');
      }
      if (u.includes('missing_file')) {
        return { ok: false, status: 404, arrayBuffer: async () => new ArrayBuffer(0) };
      }
      const b = new TextEncoder().encode(`ok:${u}`);
      return {
        ok: true,
        status: 200,
        arrayBuffer: async () => b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength),
      };
    } finally {
      inFlight--;
    }
  };

  const { app } = makeFakeApp({
    mdnsPeersImpl: async () => ({
      enabled: true,
      peers: [{ name: 'btgw-fruitjam', ip: '192.168.1.90', port: 80 }],
    }),
    wsFsImpl: async (params) => {
      if (params.path === 'js/pexui/stalled.js') {
        const b = new TextEncoder().encode('export const fromWsFallback = true;');
        return { path: params.path, offset: 0, size: b.length, n: b.length, eof: true, data: b64encode(b) };
      }
      throw Object.assign(new Error('not found'), { code: 'not_found' });
    },
  });
  app.prefs.preferHttpBulk = true;

  const host = new PeerHost(app, { httpTimeoutMs: 70 });
  try {
    for (let i = 0; i < 40; i++) {
      if (host.sessionFor('btgw-fruitjam')) break;
      await new Promise((r) => setTimeout(r, 10));
    }
    const session = host.sessionFor('btgw-fruitjam');
    assert.ok(session, 'peer session created');

    // Launch 6 simultaneous HTTP proxy fetches (mix of 200, 404, and network errors)
    const results = await Promise.all([
      session._fetchPeerHttpBytes('js/pexui/a/index.js'),
      session._fetchPeerHttpBytes('js/pexui/err_net_1/index.js'),
      session._fetchPeerHttpBytes('js/pexui/b/index.js'),
      session._fetchPeerHttpBytes('js/pexui/missing_file/index.js'),
      session._fetchPeerHttpBytes('js/pexui/err_net_2/index.js'),
      session._fetchPeerHttpBytes('js/pexui/c/index.js'),
    ]);

    assert.equal(maxInFlight, 2, `expected max concurrency == 2, got ${maxInFlight}`);
    assert.equal(inFlight, 0, 'all fetches completed');
    assert.equal(host._httpActive, 0, 'semaphore active count cleaned up after successes and errors');
    assert.equal(host._httpWaiters.length, 0, 'no dangling semaphore waiters');

    assert.equal(results[0]?.ok, true);
    assert.equal(results[1], null);
    assert.equal(results[2]?.ok, true);
    assert.equal(results[3], null);
    assert.equal(results[4], null);
    assert.equal(results[5]?.ok, true);

    // Stalled HTTP proxy fetch aborts via AbortController timeout and cleanly falls back to WS fs.read
    const fallback = await session.readPeerTextFast('js/pexui/stalled.js');
    assert.equal(stallAborted, true, 'stalled fetch aborted by AbortController timeout');
    assert.equal(fallback.ok, true);
    assert.equal(fallback.text, 'export const fromWsFallback = true;');
    assert.equal(host._httpActive, 0, 'semaphore released cleanly after timeout');
  } finally {
    host._stop();
    host._dropAll();
    globalThis.fetch = origFetch;
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});
