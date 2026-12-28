import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

globalThis.location = new URL('http://esp32c5.local/');

const __dirname = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(__dirname, '../../..');

const { readChunks, writeChunks } = await import('../../js/xfer/wsfile.js');
const { b64encode, b64decode } = await import('../../js/xfer/link.js');
const { startUiHost } = await import('../../js/uihost.js');
const {
  rewriteModuleSpecifiers,
  loadBoardModuleBlob,
  importBoardModule,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const { gzipText } = await import('../../js/gz.js');
const { WsApi } = await import('../../js/wsapi.js');
const { PeerHost } = await import('../../js/windows/peers.js');
const fs = await import('../../js/fs.js');

function stubBlobUrls() {
  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  const revoked = [];
  let seq = 1;
  URL.createObjectURL = (b) => {
    const u = `blob:usb-meter-test-${seq++}`;
    blobs.set(u, b);
    return u;
  };
  URL.revokeObjectURL = (u) => {
    revoked.push(u);
    blobs.delete(u);
  };
  return {
    blobs,
    revoked,
    restore() {
      URL.createObjectURL = origCreate;
      URL.revokeObjectURL = origRevoke;
    },
  };
}

test('wsfile: readChunks and writeChunks retry peer_fwd_busy with backoff without advancing offset', async () => {
  const payload = new TextEncoder().encode('hello peer_fwd_busy world');
  const readOffsets = [];
  let readBusyLeft = 2;
  const t0 = Date.now();
  const r = await readChunks(async (op, params) => {
    assert.equal(op, 'fs.read');
    readOffsets.push(params.offset);
    if (readBusyLeft > 0) {
      readBusyLeft--;
      throw Object.assign(new Error('peer_fwd FIFO full'), { code: 'peer_fwd_busy' });
    }
    return { data: b64encode(payload), size: payload.length, n: payload.length, eof: true, offset: 0 };
  }, 'js/pexui/usb_meter/index.js');
  const readElapsed = Date.now() - t0;

  assert.equal(r.ok, true);
  assert.equal(new TextDecoder().decode(r.bytes), 'hello peer_fwd_busy world');
  assert.deepEqual(readOffsets, [0, 0, 0]);
  // 40ms + 80ms = 120ms expected backoff (allow timer jitter)
  assert.ok(readElapsed >= 80, `expected >= 80ms peer_fwd_busy backoff, got ${readElapsed}ms`);

  // Exceeding busyCap returns code: 'peer_fwd_busy'
  const rCap = await readChunks(async () => {
    throw Object.assign(new Error('still busy'), { code: 'peer_fwd_busy' });
  }, 'a.txt', { busyCap: 1 });
  assert.equal(rCap.ok, false);
  assert.equal(rCap.code, 'peer_fwd_busy');

  // writeChunks retries peer_fwd_busy with backoff and preserves offset/bytes
  const written = [];
  let writeBusyLeft = 1;
  const tw0 = Date.now();
  const w = await writeChunks(async (op, params) => {
    assert.equal(op, 'fs.write');
    written.push({ offset: params.offset, truncate: params.truncate, bytes: b64decode(params.data) });
    if (writeBusyLeft > 0) {
      writeBusyLeft--;
      throw Object.assign(new Error('peer_fwd FIFO full'), { code: 'peer_fwd_busy' });
    }
    return { ok: true };
  }, 'js/pexui/usb_meter/index.js', payload);
  const writeElapsed = Date.now() - tw0;

  assert.equal(w.ok, true);
  assert.equal(w.got, payload.length);
  assert.equal(written.length, 2);
  assert.equal(written[0].offset, 0);
  assert.equal(written[1].offset, 0);
  assert.equal(written[1].truncate, true);
  assert.ok(writeElapsed >= 25, `expected >= 25ms write peer_fwd_busy backoff, got ${writeElapsed}ms`);

  const wCap = await writeChunks(async () => {
    throw Object.assign(new Error('fifo stuck'), { code: 'peer_fwd_busy' });
  }, 'a.txt', payload, { busyCap: 1 });
  assert.equal(wCap.ok, false);
  assert.equal(wCap.code, 'peer_fwd_busy');
});

test('uihost: sync() loads panes concurrently so a slow/failing pane never blocks another pane', async () => {
  const removed = [];
  const registered = [];
  const logs = [];
  const app = {
    log: (src, text) => logs.push([src, text]),
    removeWindow: (id) => removed.push(id),
  };

  let releaseSlow;
  const slowGate = new Promise((r) => { releaseSlow = r; });

  const host = startUiHost(app, {
    autoSync: false,
    call: async () => ({ ui: [] }),
    on: () => () => {},
    importModule: async (entry) => {
      if (entry === 'js/pexui/stale/index.js') {
        return { register() { registered.push('stale'); } };
      }
      if (entry === 'js/pexui/slow_pane/index.js') {
        await slowGate;
        return { register() { registered.push('slow_pane'); } };
      }
      if (entry === 'js/pexui/bad_pane/index.js') {
        throw new Error('boom');
      }
      if (entry === 'js/pexui/fast_pane/index.js') {
        return { register() { registered.push('fast_pane'); } };
      }
      throw new Error(`unexpected ${entry}`);
    },
  });

  try {
    // Load initial pane that will later be dropped by sync()
    await host.sync({ ui: [{ id: 'stale', entry: 'js/pexui/stale/index.js' }] });
    assert.ok(host.loaded.has('stale'));

    // Start concurrent sync with [slow_pane, bad_pane, fast_pane] (stale omitted)
    const syncDone = host.sync({
      ui: [
        { id: 'slow_pane', entry: 'js/pexui/slow_pane/index.js' },
        { id: 'bad_pane', entry: 'js/pexui/bad_pane/index.js' },
        { id: 'fast_pane', entry: 'js/pexui/fast_pane/index.js' },
      ],
    });

    // Give microtasks a chance to settle while slow_pane is STILL blocked
    await new Promise((r) => setTimeout(r, 20));

    // stale must already be removed synchronously before slow_pane finishes
    assert.ok(removed.includes('stale'), 'stale pane removed without waiting for slow_pane');
    // fast_pane must already be loaded & registered even though slow_pane is still pending!
    assert.ok(host.loaded.has('fast_pane'), 'fast_pane loaded concurrently while slow_pane is blocked');
    assert.ok(registered.includes('fast_pane'));
    assert.ok(!host.loaded.has('slow_pane'), 'slow_pane still pending');

    // Now release slow_pane and finish sync
    releaseSlow();
    await syncDone;

    assert.ok(host.loaded.has('slow_pane'));
    assert.ok(host.loaded.has('fast_pane'));
    assert.ok(!host.loaded.has('bad_pane'));
    assert.ok(logs.some(([, m]) => /pex ui bad_pane: boom/.test(m)));
  } finally {
    host.dispose();
  }
});

test('board_import: rewriteModuleSpecifiers distinguishes static vs dynamic imports and stays 1-arg compatible', async () => {
  const sample = [
    'import{a}from"./static_a.js";',
    'import"./side.js";',
    'export*from"./reexp.js";',
    'const m=await import("./lazy.js");',
    'const c=await import("../../fs.js");',
  ].join('');

  // 2-arg caller sees { dynamic }
  const seen = [];
  const out2 = await rewriteModuleSpecifiers(sample, async (spec, info) => {
    seen.push({ spec, dynamic: info.dynamic });
    if (info.dynamic && spec === './lazy.js') {
      return { replace: 'globalThis.__lazy("lazy.js")' };
    }
    return `MAP:${spec}`;
  });
  assert.deepEqual(seen, [
    { spec: './static_a.js', dynamic: false },
    { spec: './side.js', dynamic: false },
    { spec: './reexp.js', dynamic: false },
    { spec: './lazy.js', dynamic: true },
    { spec: '../../fs.js', dynamic: true },
  ]);
  assert.ok(out2.includes('const m=await globalThis.__lazy("lazy.js");'));
  assert.ok(out2.includes('const c=await import("MAP:../../fs.js");'));

  // 1-arg caller remains 100% backwards-compatible
  const out1 = await rewriteModuleSpecifiers(sample, async (spec) => `ONE:${spec}`);
  assert.ok(out1.includes('const m=await import("ONE:./lazy.js");'));
  assert.ok(out1.includes('from"ONE:./static_a.js"'));
});

test('board_import: loadBoardModuleBlob defers dynamic board-local imports (including real usb_meter bundle) and runs them lazily on demand', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();

  const realUsbMeterPath = resolve(REPO_ROOT, 'pex/modules/drivers/usb_meter/web/dist/index.js');
  const realUsbMeterSrc = readFileSync(realUsbMeterPath, 'utf8');
  const realUsbGraphPath = resolve(REPO_ROOT, 'pex/modules/drivers/usb_meter/web/dist/graph.js');
  const realUsbGraphSrc = readFileSync(realUsbGraphPath, 'utf8');
  const realTsgraphPath = resolve(REPO_ROOT, 'web/js/libs/tsgraph/dist/tsgraph.js');
  const realTsgraphSrc = readFileSync(realTsgraphPath, 'utf8');

  const files = {
    'js/pexui/usb_meter/index.js': realUsbMeterSrc,
    'js/pexui/usb_meter/graph.js': realUsbGraphSrc,
    'js/libs/tsgraph.js': realTsgraphSrc,
    'js/pexui/usb_meter/sqlite.js': 'import { h } from "./sqlite_helper.js"; export const parseCaptureDb = () => h;',
    'js/pexui/usb_meter/sqlite_helper.js': 'export const h = "parsed-ok";',
    'js/pexui/demo/index.js': 'import { s } from "./static_sib.js"; export const go = () => import("./lazy_sib.js");',
    'js/pexui/demo/static_sib.js': 'export const s = 1;',
    'js/pexui/demo/lazy_sib.js': 'export const lazyVal = 42;',
  };
  const fakePack = {
    urls: {
      'js/controls/cellmenu.js': 'blob:pack-cellmenu',
      'js/controls/confirm.js': 'blob:pack-confirm',
      'js/splitter.js': 'blob:pack-splitter',
      'js/toast.js': 'blob:pack-toast',
      'js/fs.js': 'blob:pack-fs',
      'js/modals/dialog.js': 'blob:pack-dialog',
    },
  };

  try {
    // 1. Real usb_meter bundle: sqlite.js MUST NOT be fetched during initial load!
    const fetchedMeter = [];
    const importedBlobs = [];
    const meterUrl = await loadBoardModuleBlob('js/pexui/usb_meter/index.js', {
      pack: fakePack,
      cacheScope: 'peer:btgw-fruitjam',
      forceBoardFetch: true,
      readTextFn: async (p) => {
        fetchedMeter.push(p);
        return files[p] != null ? { ok: true, text: files[p] } : { ok: false, status: 404, error: 'not found' };
      },
      importFn: async (u) => {
        importedBlobs.push(u);
        return { url: u, src: await stub.blobs.get(u).text() };
      },
    });

    assert.deepEqual(
      fetchedMeter,
      ['js/pexui/usb_meter/index.js'],
      'core usb_meter bundle (Readout/USB-PD/Hub) must NOT download graph.js, tsgraph.js, or sqlite.js eagerly',
    );
    const meterRewritten = await stub.blobs.get(meterUrl).text();
    const dynMatch = /globalThis\.__btgwBoardDynImport\("([^"]+)","js\/pexui\/usb_meter\/sqlite\.js"\)/.exec(meterRewritten);
    assert.ok(dynMatch, 'dynamic import("./sqlite.js") rewritten to globalThis.__btgwBoardDynImport(...)');
    const graphDynMatch = /globalThis\.__btgwBoardDynImport\("([^"]+)","js\/pexui\/usb_meter\/graph\.js"\)/.exec(meterRewritten);
    assert.ok(graphDynMatch, 'dynamic import("./graph.js") rewritten to globalThis.__btgwBoardDynImport(...)');
    assert.equal(typeof globalThis.__btgwBoardDynImport, 'function');

    // Static core imports were rewritten to pack URLs
    assert.ok(meterRewritten.includes('"blob:pack-fs"'));
    // Zero unrewritten relative imports remain anywhere
    const leftover = meterRewritten.match(/(?:import|export)[^;\n]{0,120}(?:from\s*|\(\s*)['"]\.\.?\//g);
    assert.equal(leftover, null, `no unrewritten relative imports allowed: ${JSON.stringify(leftover)}`);

    // 2a. Lazily loading graph.js pulls in graph.js AND its tsgraph.js dependency on demand
    const graphMod = await globalThis.__btgwBoardDynImport(graphDynMatch[1], 'js/pexui/usb_meter/graph.js');
    assert.ok(graphMod.url.startsWith('blob:'));
    assert.ok(fetchedMeter.includes('js/pexui/usb_meter/graph.js'), 'graph.js fetched lazily');
    assert.ok(fetchedMeter.includes('js/libs/tsgraph.js'), 'tsgraph.js fetched lazily only when graph.js loads');

    // 2b. Now actually execute the dynamic import -> lazily fetches sqlite.js AND its static sibling sqlite_helper.js
    const token = dynMatch[1];
    const mod1 = await globalThis.__btgwBoardDynImport(token, 'js/pexui/usb_meter/sqlite.js');
    assert.deepEqual(fetchedMeter, [
      'js/pexui/usb_meter/index.js',
      'js/pexui/usb_meter/graph.js',
      'js/libs/tsgraph.js',
      'js/pexui/usb_meter/sqlite.js',
      'js/pexui/usb_meter/sqlite_helper.js',
    ]);
    assert.equal(importedBlobs.length, 2);
    assert.match(mod1.src, /from "blob:usb-meter-test-/);

    // Second invocation reuses cached promise without refetching
    const mod2 = await globalThis.__btgwBoardDynImport(token, 'js/pexui/usb_meter/sqlite.js');
    assert.equal(mod2, mod1);
    assert.equal(fetchedMeter.length, 5);

    // 3. Verify static sibling imports ARE still eagerly resolved while dynamic siblings stay lazy
    const fetchedDemo = [];
    const demoUrl = await loadBoardModuleBlob('js/pexui/demo/index.js', {
      cacheScope: 'peer:btgw-fruitjam',
      forceBoardFetch: true,
      readTextFn: async (p) => {
        fetchedDemo.push(p);
        return files[p] != null ? { ok: true, text: files[p] } : { ok: false, status: 404, error: 'not found' };
      },
      importFn: async (u) => ({ url: u }),
    });
    assert.deepEqual(fetchedDemo, ['js/pexui/demo/index.js', 'js/pexui/demo/static_sib.js']);
    const demoSrc = await stub.blobs.get(demoUrl).text();
    assert.match(demoSrc, /from "blob:usb-meter-test-\d+"/);
    assert.match(demoSrc, /globalThis\.__btgwBoardDynImport\("[^"]+","js\/pexui\/demo\/lazy_sib\.js"\)/);

    // 4. Clearing peer:btgw-fruitjam cleans up its dynamic import contexts
    clearBoardModuleCache('', 'peer:btgw-fruitjam');
    await assert.rejects(
      () => globalThis.__btgwBoardDynImport(token, 'js/pexui/usb_meter/sqlite.js'),
      /context expired/,
    );
  } finally {
    clearBoardModuleCache();
    stub.restore();
  }
});

test('PeerSession HTTP-first readPeerTextFast/readPeerBlobFast (.gz fallback, 405/501 caching, WS fallback) & PeerApp.importBoardModule', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  fs.setFsBackend(null);
  fs.setTargetHost(null);

  const origFetch = globalThis.fetch;
  const origWindow = globalThis.window;
  globalThis.window = {};

  const meterSrc = 'export function register(app){app.addWindow("usb_meter",{title:"USB Meter"},()=>({}));} export const loadDb = () => import("./sqlite.js");';
  const meterGz = new Uint8Array(await (await gzipText(meterSrc)).arrayBuffer());
  const advSrc = 'export async function register(app){ const m = await app.importBoardModule("js/pexui/usb_meter/index.js"); app.addWindow("usb_meter_adv",{title:"USB Meter Adv"},()=>({ meterLoaded: !!m })); }';
  const iconBytes = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 1, 2, 3]);
  const wsOnlySrc = 'export const fromWs = true;';

  const fetchLog = [];
  let httpMode = 'ok'; // 'ok' | 'fail_network' | 'unsupported_501'
  globalThis.fetch = async (url) => {
    const u = String(url);
    fetchLog.push(u);
    if (httpMode === 'fail_network') throw new Error('network down');
    if (httpMode === 'unsupported_501') {
      return { ok: false, status: 501, arrayBuffer: async () => new ArrayBuffer(0) };
    }
    if (u === '/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter/index.js') {
      return { ok: false, status: 404, arrayBuffer: async () => new ArrayBuffer(0) };
    }
    if (u === '/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter/index.js.gz') {
      return {
        ok: true,
        status: 200,
        arrayBuffer: async () => meterGz.buffer.slice(meterGz.byteOffset, meterGz.byteOffset + meterGz.byteLength),
      };
    }
    if (u === '/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter_adv/index.js') {
      const b = new TextEncoder().encode(advSrc);
      return { ok: true, status: 200, arrayBuffer: async () => b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength) };
    }
    if (u === '/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter/icon.png') {
      return { ok: true, status: 200, arrayBuffer: async () => iconBytes.buffer.slice(iconBytes.byteOffset, iconBytes.byteOffset + iconBytes.byteLength) };
    }
    return { ok: false, status: 404, arrayBuffer: async () => new ArrayBuffer(0) };
  };

  // Fake WS transport (direct LAN mode: transport='ws', hostedMode=false, no BLE/Serial)
  const wsFrames = [];
  const listeners = new Map();
  const fakeWs = {
    connected: true,
    transport: 'ws',
    on(topic, fn) {
      if (!listeners.has(topic)) listeners.set(topic, new Set());
      listeners.get(topic).add(fn);
      return () => listeners.get(topic)?.delete(fn);
    },
    off(topic, fn) { listeners.get(topic)?.delete(fn); },
    async call(op, params = {}, node = null) {
      wsFrames.push({ op, params, node });
      if (!node && op === 'mdns.peers') {
        return { enabled: true, peers: [{ name: 'btgw-fruitjam', ip: '192.168.1.90', port: 80 }] };
      }
      if (node === 'btgw-fruitjam' && op === 'sys.info') {
        return { board: 'fruitjam', modules: ['fs', 'sd', 'pex'] };
      }
      if (node === 'btgw-fruitjam' && op === 'ui.list') {
        return {
          ui: [
            { id: 'usb_meter', title: 'USB Meter', entry: 'js/pexui/usb_meter/index.js' },
            { id: 'usb_meter_adv', title: 'USB Meter Adv', entry: 'js/pexui/usb_meter_adv/index.js' },
          ],
        };
      }
      if (node === 'btgw-fruitjam' && op === 'fs.read') {
        if (params.path === 'js/pexui/ws_only/index.js') {
          const b = new TextEncoder().encode(wsOnlySrc);
          return { path: params.path, offset: 0, size: b.length, n: b.length, eof: true, data: b64encode(b) };
        }
        throw Object.assign(new Error('not found'), { code: 'not_found' });
      }
      if (node === 'btgw-fruitjam' && op === 'fs.list') {
        throw Object.assign(new Error('not found'), { code: 'not_found' });
      }
      throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
    },
    scope(peerName) {
      const scopedListeners = new Map();
      return {
        get connected() { return true; },
        get transport() { return 'ws'; },
        park() {},
        unpark() {},
        close() { scopedListeners.clear(); },
        on(t, fn) {
          if (!scopedListeners.has(t)) scopedListeners.set(t, new Set());
          scopedListeners.get(t).add(fn);
          return () => scopedListeners.get(t)?.delete(fn);
        },
        off(t, fn) { scopedListeners.get(t)?.delete(fn); },
        call(op, params) { return fakeWs.call(op, params, peerName); },
      };
    },
  };

  const windows = new Map();
  const fakeApp = {
    ws: fakeWs,
    prefs: { preferHttpBulk: true },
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
    addWindow(id, meta, create) {
      const win = id.startsWith('usb_meter') ? create({ closest: () => null }) : {};
      windows.set(id, { def: { id, ...meta }, el: { closest: () => ({ id: 'pane-park' }) }, win });
      return win;
    },
    removeWindow(id) { windows.delete(id); },
  };

  const importedModules = [];
  const host = new PeerHost(fakeApp, {
    importModule: async (entry, opts) => {
      importedModules.push({ entry, cacheScope: opts.cacheScope, forceBoardFetch: opts.forceBoardFetch });
      const blobUrl = await loadBoardModuleBlob(entry, {
        ...opts,
        importFn: async (u) => ({ url: u }),
      });
      const src = await stub.blobs.get(blobUrl).text();
      if (entry === 'js/pexui/usb_meter/index.js') {
        assert.match(src, /globalThis\.__btgwBoardDynImport\("[^"]+","js\/pexui\/usb_meter\/sqlite\.js"\)/);
        return {
          register(peerApp) {
            peerApp.addWindow('usb_meter', { title: 'USB Meter' }, () => ({ ok: true }));
          },
        };
      }
      if (entry === 'js/pexui/usb_meter_adv/index.js') {
        return {
          async register(peerApp) {
            const m = await peerApp.importBoardModule('js/pexui/usb_meter/index.js');
            peerApp.addWindow('usb_meter_adv', { title: 'USB Meter Adv' }, () => ({ ok: !!m }));
          },
        };
      }
      return { src };
    },
  });

  try {
    for (let i = 0; i < 60; i++) {
      if (host.peers.get('btgw-fruitjam')?.info && !host._learning) break;
      await new Promise((r) => setTimeout(r, 15));
    }

    const row = host.peers.get('btgw-fruitjam');
    assert.ok(row?.info, 'peer learned');
    assert.ok(windows.has('usb_meter@btgw-fruitjam'));
    assert.ok(windows.has('usb_meter_adv@btgw-fruitjam'));
    assert.equal(windows.get('usb_meter_adv@btgw-fruitjam').win.ok, true);

    // Verify HTTP-first proxy was used for both PEX UIs (including .gz fallback for usb_meter) with ZERO WS fs.read calls!
    assert.ok(fetchLog.includes('/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter/index.js'));
    assert.ok(fetchLog.includes('/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter/index.js.gz'));
    assert.ok(fetchLog.includes('/api/peer/btgw-fruitjam/api/fs/js/pexui/usb_meter_adv/index.js'));
    assert.equal(wsFrames.filter((f) => f.op === 'fs.read').length, 0, 'HTTP-first avoids WS fs.read completely');

    // Verify readPeerBlobFast via HTTP proxy
    const iconBlob = await row.session.readPeerBlobFast('js/pexui/usb_meter/icon.png');
    assert.equal(iconBlob.ok, true);
    assert.equal(iconBlob.blob.type, 'image/png');
    assert.deepEqual(new Uint8Array(await iconBlob.blob.arrayBuffer()), iconBytes);

    // Verify seamless WS fallback when HTTP returns 404 on both plain and .gz
    const wsOnly = await row.session.readPeerTextFast('js/pexui/ws_only/index.js');
    assert.equal(wsOnly.ok, true);
    assert.equal(wsOnly.text, wsOnlySrc);
    assert.ok(wsFrames.some((f) => f.op === 'fs.read' && f.params.path === 'js/pexui/ws_only/index.js'));

    // Verify seamless WS fallback on network throw
    httpMode = 'fail_network';
    const wsAfterErr = await row.session.readPeerTextFast('js/pexui/ws_only/index.js');
    assert.equal(wsAfterErr.ok, true);
    assert.equal(wsAfterErr.text, wsOnlySrc);

    // Verify 501 sets _httpProxyUnsupported and stops future HTTP probes
    httpMode = 'unsupported_501';
    const fetchesBefore501 = fetchLog.length;
    const r501 = await row.session.readPeerTextFast('js/pexui/ws_only/index.js');
    assert.equal(r501.ok, true);
    assert.equal(r501.text, wsOnlySrc);
    assert.equal(fetchLog.length, fetchesBefore501 + 1, '501 should not probe .gz');
    assert.equal(row.session._httpProxyUnsupported, true);
    assert.equal(host._httpProxyUnsupported, true);

    // Next call must NOT call fetch() at all!
    const rCached = await row.session.readPeerTextFast('js/pexui/ws_only/index.js');
    assert.equal(rCached.ok, true);
    assert.equal(fetchLog.length, fetchesBefore501 + 1, 'subsequent call skips unsupported HTTP proxy');

    // Verify PeerApp.importBoardModule is exposed and uses peer cacheScope
    assert.equal(typeof row.session.facade.importBoardModule, 'function');
    assert.ok(importedModules.every((m) => m.cacheScope === 'peer:btgw-fruitjam' && m.forceBoardFetch === true));
  } finally {
    host._stop();
    host._dropAll();
    clearBoardModuleCache();
    stub.restore();
    globalThis.fetch = origFetch;
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});

test('app.js exposes importBoardModule on App', () => {
  const appSrc = readFileSync(resolve(REPO_ROOT, 'web/js/app.js'), 'utf8');
  assert.match(appSrc, /import\s*\{[^}]*\bimportBoardModule\b[^}]*\}\s*from\s*'\.\/board_import\.js'/);
  assert.match(appSrc, /this\.importBoardModule\s*=/);
});

test('board_import: js/libs/* is board-local and prefers local host copy with seamless peer fallback', async () => {
  const { isBoardLocalPath, isSharedLibPath } = await import('../../js/board_import.js');
  assert.equal(isBoardLocalPath('js/libs/tsgraph.js'), true);
  assert.equal(isSharedLibPath('js/libs/tsgraph.js'), true);
  assert.equal(isSharedLibPath('js/pexui/usb_meter/index.js'), false);

  const stub = stubBlobUrls();
  clearBoardModuleCache();
  try {
    // Case 1: local host carries js/libs/tsgraph.js -> peer readTextFn is NOT called
    let peerReads = 0;
    const uLocal = await loadBoardModuleBlob('js/libs/tsgraph.js', {
      cacheScope: 'peer:fruitjam-local-hit',
      forceBoardFetch: true,
      readLocalTextFn: async () => ({ ok: true, text: 'export const fromLocal = true;' }),
      readTextFn: async () => { peerReads++; return { ok: true, text: 'export const fromPeer = true;' }; },
    });
    assert.equal(peerReads, 0, 'local host copy avoids peer proxy fetch');
    assert.match(await stub.blobs.get(uLocal).text(), /fromLocal = true/);

    // Case 2: local host (e.g. ESP32-C6) returns 404 -> falls back seamlessly to peer board .gz
    const peerCalls = [];
    const uPeer = await loadBoardModuleBlob('js/libs/tsgraph.js', {
      cacheScope: 'peer:fruitjam-c6-fallback',
      forceBoardFetch: true,
      readLocalTextFn: async () => ({ ok: false, status: 404 }),
      readTextFn: async (p) => {
        peerCalls.push(p);
        if (p === 'js/libs/tsgraph.js') return { ok: false, status: 404 };
        if (p === 'js/libs/tsgraph.js.gz') return { ok: true, text: 'export const fromPeerGz = true;' };
        return { ok: false, status: 404 };
      },
    });
    assert.deepEqual(peerCalls, ['js/libs/tsgraph.js', 'js/libs/tsgraph.js.gz']);
    assert.match(await stub.blobs.get(uPeer).text(), /fromPeerGz = true/);
  } finally {
    clearBoardModuleCache();
    stub.restore();
  }
});
