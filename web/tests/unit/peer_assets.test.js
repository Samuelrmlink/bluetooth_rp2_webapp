import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('http://gw.local/');

const { WsApi } = await import('../../js/wsapi.js');
const { cborEncode, cborDecode } = await import('../../js/cbor.js');
const {
  SMP_OP_READ_RSP,
  SMP_GROUP_FS,
  bytesToBase64,
  base64ToBytes,
} = await import('../../js/smp.js');
const fs = await import('../../js/fs.js');
const {
  boardAssetUrl,
  loadBoardModuleBlob,
  importBoardModule,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const { startUiHost } = await import('../../js/uihost.js');
const { loadExtensions, unloadExtensions } = await import('../../js/extensions.js');
const { PeerHost } = await import('../../js/windows/peers.js');

function makeSmpRsp(op, group, id, seq, obj) {
  const body = cborEncode(obj);
  const frame = new Uint8Array(8 + body.length);
  frame[0] = (1 << 3) | (op & 0x07);
  frame[1] = 0;
  frame[2] = (body.length >>> 8) & 0xff;
  frame[3] = body.length & 0xff;
  frame[4] = (group >>> 8) & 0xff;
  frame[5] = group & 0xff;
  frame[6] = seq & 0xff;
  frame[7] = id & 0xff;
  frame.set(body, 8);
  return frame;
}

function stubBlobUrls() {
  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  const revoked = [];
  let seq = 1;
  URL.createObjectURL = (b) => {
    const u = `blob:peer-test-${seq++}`;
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

test('board_import: cacheScope isolates peers, forceBoardFetch skips pack for board-local paths, and siblings inherit options', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  fs.setFsBackend(null);
  fs.setTargetHost(null);

  const peerBFiles = {
    'js/pexui/demo/index.js':
      "import { kit } from '../../controls/kit.js';\nimport { sub } from './sub.js';\nexport default [kit, sub, 'B'];",
    'js/pexui/demo/sub.js':
      "import { shared } from '../shared/util.js';\nexport const sub = shared;",
    'js/pexui/shared/util.js':
      "export const shared = 'from-B';",
    'js/pexui/demo/style.css':
      "body { background: url('./bg.png'); }",
  };
  const peerCFiles = {
    'js/pexui/demo/index.js':
      "import { sub } from './sub.js';\nexport default [sub, 'C'];",
    'js/pexui/demo/sub.js':
      "export const sub = 'from-C';",
  };
  const fakePack = {
    urls: {
      'js/controls/kit.js': 'blob:core-kit',
      // Even if a pack had a board-local path, forceBoardFetch must skip it.
      'js/pexui/demo/index.js': 'blob:stale-pack-demo',
      'js/pexui/demo/style.css': 'blob:stale-pack-css',
    },
  };

  try {
    const bCalls = [];
    const importedUrls = [];
    await importBoardModule('js/pexui/demo/index.js', {
      pack: fakePack,
      cacheScope: 'peer:boardB',
      forceBoardFetch: true,
      readTextFn: async (p) => {
        bCalls.push(p);
        return peerBFiles[p] != null ? { ok: true, text: peerBFiles[p] } : { ok: false, error: '404' };
      },
      importFn: async (u) => { importedUrls.push(u); return { ok: true, u }; },
    });

    assert.deepEqual(bCalls, ['js/pexui/demo/index.js', 'js/pexui/demo/sub.js', 'js/pexui/shared/util.js']);
    assert.equal(importedUrls.length, 1);
    assert.notEqual(importedUrls[0], 'blob:stale-pack-demo');
    const bEntrySrc = await stub.blobs.get(importedUrls[0]).text();
    assert.match(bEntrySrc, /from 'blob:core-kit'/);
    assert.match(bEntrySrc, /board:\/\/peer:boardB\/js\/pexui\/demo\/index\.js/);

    // Same path under peer:boardC must NOT collide with peer:boardB cache
    const cCalls = [];
    const cUrl = await loadBoardModuleBlob('js/pexui/demo/index.js', {
      pack: fakePack,
      cacheScope: 'peer:boardC',
      forceBoardFetch: true,
      readTextFn: async (p) => {
        cCalls.push(p);
        return peerCFiles[p] != null ? { ok: true, text: peerCFiles[p] } : { ok: false, error: '404' };
      },
    });
    assert.deepEqual(cCalls, ['js/pexui/demo/index.js', 'js/pexui/demo/sub.js']);
    assert.notEqual(cUrl, importedUrls[0]);

    // boardAssetUrl with forceBoardFetch fetches CSS + nested url() via readBlobFn even without BLE/targetHost
    const blobCalls = [];
    const cssUrl = await boardAssetUrl('js/pexui/demo/style.css', {
      pack: fakePack,
      cacheScope: 'peer:boardB',
      forceBoardFetch: true,
      readBlobFn: async (p) => {
        blobCalls.push(p);
        if (p === 'js/pexui/demo/style.css') return { ok: true, blob: new Blob([peerBFiles[p]], { type: 'text/css' }) };
        if (p === 'js/pexui/demo/bg.png') return { ok: true, blob: new Blob([new Uint8Array([9, 8, 7])], { type: 'image/png' }) };
        return { ok: false, error: '404' };
      },
    });
    assert.deepEqual(blobCalls, ['js/pexui/demo/style.css', 'js/pexui/demo/bg.png']);
    assert.notEqual(cssUrl, 'blob:stale-pack-css');
    const cssText = await stub.blobs.get(cssUrl).text();
    assert.match(cssText, /url\("blob:peer-test-\d+"\)/);

    // Clearing peer:boardB must NOT revoke peer:boardC blobs
    const revokedBefore = stub.revoked.length;
    clearBoardModuleCache('', 'peer:boardB');
    assert.ok(stub.revoked.length > revokedBefore);
    assert.ok(!stub.revoked.includes(cUrl), 'peer:boardC cache must survive clearing peer:boardB');
    assert.ok(stub.blobs.has(cUrl));

    // Clearing peer:boardC revokes peer:boardC
    clearBoardModuleCache('', 'peer:boardC');
    assert.ok(stub.revoked.includes(cUrl));
  } finally {
    clearBoardModuleCache();
    stub.restore();
  }
});

test('uihost: dispose unsubscribes listeners, removes panes, and ignores future events', async () => {
  const listeners = new Map();
  const removed = [];
  let unregCount = 0;
  const app = {
    log() {},
    removeWindow: (id) => removed.push(id),
  };
  const host = startUiHost(app, {
    call: async () => ({ ui: [{ id: 'gauge', entry: 'js/pexui/gauge/index.js' }] }),
    on(topic, fn) {
      if (!listeners.has(topic)) listeners.set(topic, new Set());
      listeners.get(topic).add(fn);
      return () => listeners.get(topic)?.delete(fn);
    },
    importModule: async () => ({
      register() {},
      unregister() { unregCount++; },
    }),
    cacheScope: 'peer:NodeA',
  });

  for (const fn of listeners.get('_open')) await fn();
  assert.equal(host.loaded.size, 1);

  host.dispose();
  assert.equal(host.loaded.size, 0);
  assert.equal(unregCount, 1);
  assert.deepEqual(removed, ['gauge']);
  for (const set of listeners.values()) {
    assert.equal(set.size, 0, 'all listeners unsubscribed on dispose');
  }
});

test('PeerHost: loads peer PEX UIs & extensions via peer SMP fs_mgmt, scopes PeerApp, bridges Editor, and cleans up on drop', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();

  // Fake line-framed link (simulates BLE NUS / Serial to Board A forwarding node:"BoardB" to Board B)
  const peerBFiles = {
    '/lfs/js/pexui/dash/index.js': 'export function register() {}',
    '/lfs/js/pexui/dash/icon.png': new Uint8Array([0x89, 0x50, 0x4e, 0x47]),
    '/lfs/js/ext/myext/index.js': 'export function register() {}',
  };
  const peerBDirs = {
    '/lfs/js/ext': [{ name: 'myext', dir: true, size: 0 }],
  };
  const sentFrames = [];

  const mockLink = {
    connected: true,
    hasNus: true,
    onLine: null,
    onDisconnect: null,
    disconnect() { this.connected = false; },
    async sendLine(line) {
      const req = JSON.parse(line);
      sentFrames.push(req);
      let reply;
      if (!req.node && req.op === 'mdns.peers') {
        reply = {
          id: req.id,
          ok: true,
          result: {
            enabled: true,
            peers: [
              { name: 'BoardB', ip: '192.168.1.50', port: 80 },
              { name: 'BoardNoExt', ip: '192.168.1.51', port: 80 },
            ],
          },
        };
      } else if (!req.node && req.op === 'mdns.browse') {
        reply = { id: req.id, ok: true, result: { enabled: true, peers: [] } };
      } else if (req.node === 'BoardB' && req.op === 'sys.info') {
        reply = { id: req.id, ok: true, result: { board: 'esp32c5', modules: ['fs', 'io'], smp_max: 600 } };
      } else if (req.node === 'BoardB' && req.op === 'ui.list') {
        reply = {
          id: req.id,
          ok: true,
          result: { ui: [{ id: 'dash', title: 'Dash', entry: 'js/pexui/dash/index.js' }] },
        };
      } else if (req.node === 'BoardB' && req.op === 'smp.call') {
        const raw = base64ToBytes(req.params.frame);
        const group = (raw[4] << 8) | raw[5];
        const seq = raw[6];
        const cmd = raw[7];
        const body = cborDecode(raw.subarray(8, 8 + ((raw[2] << 8) | raw[3])));
        let rspObj;
        if (group === SMP_GROUP_FS && cmd === 5) {
          const files = peerBDirs[body.name];
          rspObj = files ? { files, more: false } : { err: { group: SMP_GROUP_FS, rc: 3 } };
        } else if (group === SMP_GROUP_FS && cmd === 0) {
          const content = peerBFiles[body.name];
          if (content == null) {
            rspObj = { err: { group: SMP_GROUP_FS, rc: 3 } };
          } else {
            const bytes = content instanceof Uint8Array ? content : new TextEncoder().encode(content);
            rspObj = { off: 0, len: bytes.length, data: bytes };
          }
        } else {
          rspObj = { rc: 8 };
        }
        const rspFrame = makeSmpRsp(SMP_OP_READ_RSP, group, cmd, seq, rspObj);
        reply = { node: 'BoardB', id: req.id, ok: true, result: { frame: bytesToBase64(rspFrame) } };
      } else if (req.node === 'BoardNoExt' && req.op === 'sys.info') {
        reply = { id: req.id, ok: true, result: { board: 'esp32c5', modules: ['fs'], smp_max: 600 } };
      } else if (req.node === 'BoardNoExt' && req.op === 'ui.list') {
        reply = { node: 'BoardNoExt', id: req.id, ok: false, error: { code: 'unknown_op', message: 'unknown' } };
      } else if (req.node === 'BoardNoExt' && req.op === 'smp.call') {
        const raw = base64ToBytes(req.params.frame);
        const rspFrame = makeSmpRsp(SMP_OP_READ_RSP, SMP_GROUP_FS, raw[7], raw[6], { err: { group: SMP_GROUP_FS, rc: 3 } });
        reply = { node: 'BoardNoExt', id: req.id, ok: true, result: { frame: bytesToBase64(rspFrame) } };
      } else {
        reply = { id: req.id, ok: false, error: { code: 'unknown_op', message: 'nope' } };
      }
      setTimeout(() => mockLink.onLine?.(JSON.stringify(reply)), 0);
    },
  };

  const ws = new WsApi('');
  ws.attachBle(mockLink);

  const windows = new Map();
  const removed = [];
  const logs = [];
  const addedMeta = new Map();
  const fakeApp = {
    ws,
    prefs: {},
    popover: null,
    tabsMode: false,
    hostedMode: true,
    bleLink: mockLink,
    windows,
    registerDialog(d) { return d; },
    peersChanged() {},
    log(src, text) { logs.push([src, text]); },
    window(id) { return windows.get(id)?.win ?? null; },
    show(id) { return windows.get(id)?.win ?? null; },
    addWindow(id, meta, create) {
      addedMeta.set(id, meta);
      // Do not invoke real DOM constructors (ConsoleWindow / HardwareWindow) in node unit test;
      // only invoke custom PeerApp.addWindow mountFns (dash/extwin).
      const win = (id.startsWith('dash@') || id.startsWith('extwin@'))
        ? create({ closest: () => null })
        : {};
      windows.set(id, { def: { id, ...meta }, el: { closest: () => ({ id: 'pane-park' }) }, win });
      return win;
    },
    removeWindow(id) {
      const rec = windows.get(id);
      if (!rec) return;
      rec.win?.dispose?.();
      windows.delete(id);
      removed.push(id);
    },
  };

  const origWindow = globalThis.window;
  globalThis.window = {};

  const importRecords = [];
  let dashUnreg = 0;
  let extUnreg = 0;
  let dashWinEvents = [];
  let loadedAssetUrl = null;

  const host = new PeerHost(fakeApp, {
    importModule: async (entry, opts) => {
      importRecords.push({ entry, cacheScope: opts.cacheScope, forceBoardFetch: opts.forceBoardFetch });
      // Actually exercise opts.readTextFn over peerFs -> SmpClient -> WsSmpAdapter -> NodeView!
      const txt = await opts.readTextFn(entry);
      assert.equal(txt.ok, true, `readTextFn(${entry}) succeeded over peer SMP`);
      if (entry === 'js/pexui/dash/index.js') {
        return {
          async register(peerApp) {
            loadedAssetUrl = await peerApp.boardAssetUrl('js/pexui/dash/icon.png');
            peerApp.addWindow('dash', { title: 'Dash', short: 'Dash' }, () => ({
              onShow() { dashWinEvents.push('show'); },
              onHide() { dashWinEvents.push('hide'); },
            }));
          },
          unregister() { dashUnreg++; },
        };
      }
      if (entry === 'js/ext/myext/index.js') {
        return {
          register(peerApp) {
            peerApp.addWindow('extwin', { title: 'My Ext' }, () => ({}));
          },
          unregister() { extUnreg++; },
        };
      }
      throw new Error(`unexpected entry ${entry}`);
    },
  });

  try {
    // 1. Wait for _start() -> mdns.peers -> _learn loop to finish both peers
    for (let i = 0; i < 60; i++) {
      if (host.peers.get('BoardB')?.info && host.peers.get('BoardNoExt')?.info && !host._learning) break;
      await new Promise((r) => setTimeout(r, 15));
    }

    const rowB = host.peers.get('BoardB');
    assert.ok(rowB?.info, 'BoardB learned');
    assert.ok(host.peers.get('BoardNoExt')?.info, 'BoardNoExt learned');

    // Verify zero console errors from BoardNoExt lacking ui.list / js/ext/
    const errLogs = logs.filter(([src]) => src === '!');
    assert.deepEqual(errLogs, [], `expected no error logs, got: ${JSON.stringify(errLogs)}`);

    // Verify smp.call frames carried node: "BoardB" cleanly
    const smpCallsB = sentFrames.filter((f) => f.op === 'smp.call' && f.node === 'BoardB');
    assert.ok(smpCallsB.length >= 3, `expected >= 3 smp.call frames to BoardB, got ${smpCallsB.length}`);
    for (const f of smpCallsB) {
      assert.equal(Object.keys(f)[0], 'node', 'node must be serialized first');
    }

    // Verify both PEX UI and extension imported with peer cacheScope + forceBoardFetch
    assert.deepEqual(importRecords, [
      { entry: 'js/pexui/dash/index.js', cacheScope: 'peer:BoardB', forceBoardFetch: true },
      { entry: 'js/ext/myext/index.js', cacheScope: 'peer:BoardB', forceBoardFetch: true },
    ]);

    // Verify PeerApp.addWindow scoping, group, row.ids/extraIds tracking, and acquire/release wrapping
    assert.ok(windows.has('dash@BoardB'));
    assert.ok(windows.has('extwin@BoardB'));
    assert.equal(addedMeta.get('dash@BoardB').title, 'Dash [BoardB]');
    assert.equal(addedMeta.get('dash@BoardB').group, 'Tools [BoardB]');
    assert.equal(addedMeta.get('extwin@BoardB').title, 'My Ext [BoardB]');
    assert.equal(addedMeta.get('extwin@BoardB').group, 'Tools [BoardB]');
    assert.ok(rowB.ids.includes('dash@BoardB'));
    assert.ok(rowB.ids.includes('extwin@BoardB'));
    assert.ok(rowB.session.extraIds.has('dash@BoardB'));
    assert.ok(rowB.session.extraIds.has('extwin@BoardB'));
    assert.equal(rowB.session.facade.window('dash'), windows.get('dash@BoardB').win);
    assert.equal(rowB.session.facade.show('extwin'), windows.get('extwin@BoardB').win);

    // PeerApp.boardAssetUrl loaded icon.png via peerFs into a blob: URL
    assert.ok(loadedAssetUrl && loadedAssetUrl.startsWith('blob:peer-test-'));
    assert.ok(stub.blobs.has(loadedAssetUrl));

    // onShow / onHide acquire & release peer session cleanly
    assert.equal(rowB.session.held, 0);
    windows.get('dash@BoardB').win.onShow();
    assert.equal(rowB.session.held, 1);
    assert.deepEqual(dashWinEvents, ['show']);
    windows.get('dash@BoardB').win.onHide();
    assert.equal(rowB.session.held, 0);
    assert.deepEqual(dashWinEvents, ['show', 'hide']);

    // Verify same-origin parent bridge in BLE/hosted mode vs direct HTTP mode
    assert.equal(typeof globalThis.window.__btgwPeerBridge, 'function');
    const bridge = globalThis.window.__btgwPeerBridge('BoardB');
    assert.ok(bridge);
    assert.equal(bridge.ws, rowB.session.ws);
    assert.equal(bridge.peerFs, rowB.session.peerFs);
    bridge.acquire();
    assert.equal(rowB.session.held, 1);
    bridge.release();
    assert.equal(rowB.session.held, 0);

    // In direct HTTP mode (non-hosted, non-BLE/Serial):
    // - default preferHttpBulk=false keeps using the WS bridge (zero extra HTTP sockets)
    // - preferHttpBulk=true returns null so the iframe uses direct HTTP peer proxy
    fakeApp.hostedMode = false;
    fakeApp.bleLink = null;
    ws._transport = 'ws';
    assert.ok(globalThis.window.__btgwPeerBridge('BoardB'));
    fakeApp.prefs.preferHttpBulk = true;
    assert.equal(globalThis.window.__btgwPeerBridge('BoardB'), null);
    fakeApp.prefs.preferHttpBulk = false;
    fakeApp.hostedMode = true;

    // Verify no periodic mdns.browse RPC was sent on startup (firmware browses continuously)
    assert.equal(sentFrames.some((f) => f.op === 'mdns.browse'), false, 'must not call mdns.browse on startup');

    // Verify PeerSession created a DeviceHost that registers peer Anker devices under "<Device> [<Peer>]"
    assert.ok(rowB.session.deviceHost, 'PeerSession has its own DeviceHost');
    rowB.session.deviceHost._onEvent('profile.anker.telemetry', {
      full: true,
      seq: 1,
      addr: 'E8:EE:CC:B6:89:7E',
      product_code: 'A1761',
      model_name: 'SOLIX C1000',
      soc: 88,
    });
    const peerAnkerId = 'anker-pps.controls@E8EECCB6897E@BoardB';
    assert.ok(windows.has(peerAnkerId), 'peer Anker window registered with 3-part id');
    assert.equal(addedMeta.get(peerAnkerId).group, 'C1000 [BoardB]');
    assert.equal(addedMeta.get(peerAnkerId).title, 'C1000 · Controls [BoardB]');

    // Drop BoardB -> unloads extensions, disposes uiHost & deviceHost, clears peer:BoardB cache, removes all windows
    host._drop('BoardB', rowB);
    assert.equal(dashUnreg, 1);
    assert.equal(extUnreg, 1);
    assert.equal(rowB.session.uiHost, null);
    assert.equal(rowB.session.deviceHost, null);
    assert.ok(!windows.has(peerAnkerId), 'peer Anker window removed on drop');
    assert.ok(!windows.has('dash@BoardB'));
    assert.ok(!windows.has('extwin@BoardB'));
    assert.ok(!windows.has('editor@BoardB'));
    assert.ok(!windows.has('console@BoardB'));
    assert.ok(stub.revoked.includes(loadedAssetUrl), 'peer:BoardB asset blob revoked on drop');

    // Clean up remaining peer & timers
    host._stop();
    host._dropAll();
  } finally {
    host._stop();
    host._dropAll();
    ws.close();
    clearBoardModuleCache();
    stub.restore();
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});
