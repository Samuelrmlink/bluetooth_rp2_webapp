import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

globalThis.location = new URL('http://gw.local/');

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../..');

const {
  SHELL_API,
  compareVersions,
  pushUiFileOverWs,
  startUiHost,
} = await import('../../js/uihost.js');
const { b64decode } = await import('../../js/xfer/link.js');
const { WsApi } = await import('../../js/wsapi.js');
const { DeviceHost } = await import('../../js/devices/host.js');
const { PeerHost } = await import('../../js/windows/peers.js');
const { autoVersion, SHELL_API: PACK_SHELL_API } = await import('../../../tools/make_pack.mjs');

test('compareVersions: handles semver MAJOR.MINOR.PATCH, leading v, and invalid strings', () => {
  assert.equal(SHELL_API, 1);
  assert.equal(PACK_SHELL_API, 1);
  assert.equal(compareVersions('2.0.4220', '2.0.4210'), 1);
  assert.equal(compareVersions('2.0.4210', '2.0.4220'), -1);
  assert.equal(compareVersions('2.0.4220', '2.0.4220'), 0);
  assert.equal(compareVersions('v2.0.4220', '2.0.4220'), 0);
  assert.equal(compareVersions('2.0.10', '2.0.2'), 1);
  assert.equal(compareVersions('2.1.0', '2.0.9999'), 1);
  assert.equal(compareVersions('3.0.0', '2.9.999'), 1);
  assert.equal(compareVersions('2.0', '2.0.0'), 0);
  assert.equal(compareVersions('2.0.4220', 'dev'), 0);
  assert.equal(compareVersions('', '2.0.4220'), 0);
  assert.equal(compareVersions(null, '2.0.4220'), 0);
  assert.equal(compareVersions(undefined, undefined), 0);
});

test('make_pack.mjs: auto-stamps unified BTGW version and shellApi, and honors explicit --version', () => {
  const gitCount = Number(execFileSync('git', ['rev-list', '--count', 'HEAD'], { cwd: REPO, encoding: 'utf8' }).trim());
  const expectedVer = `2.0.${gitCount * 10}`;
  assert.equal(autoVersion(REPO), expectedVer);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'btgw-pack-ver-'));
  try {
    const outAuto = path.join(tmp, 'auto');
    execFileSync(process.execPath, [
      path.join(REPO, 'tools/make_pack.mjs'),
      '--features', 'peers',
      '--quiet',
      '--out', outAuto,
    ], { cwd: REPO });

    const packAuto = JSON.parse(fs.readFileSync(path.join(outAuto, 'pack.json'), 'utf8'));
    const metaAuto = JSON.parse(fs.readFileSync(path.join(outAuto, 'pack.manifest.json'), 'utf8'));
    const htmlAuto = fs.readFileSync(path.join(outAuto, 'index.html'), 'utf8');
    assert.equal(packAuto.appVersion, expectedVer);
    assert.equal(packAuto.shellApi, 1);
    assert.equal(metaAuto.appVersion, expectedVer);
    assert.equal(metaAuto.shellApi, 1);
    assert.match(htmlAuto, new RegExp(`"appVersion":"${expectedVer.replace(/\./g, '\\.')}"`));
    assert.match(htmlAuto, /"shellApi":1/);
    assert.match(htmlAuto, /shellApi:\s*pack\.shellApi\s*\|\|\s*M\.shellApi\s*\|\|\s*1/);

    const outExplicit = path.join(tmp, 'explicit');
    execFileSync(process.execPath, [
      path.join(REPO, 'tools/make_pack.mjs'),
      '--features', 'peers',
      '--version', '2.1.99',
      '--quiet',
      '--out', outExplicit,
    ], { cwd: REPO });

    const packExp = JSON.parse(fs.readFileSync(path.join(outExplicit, 'pack.json'), 'utf8'));
    const metaExp = JSON.parse(fs.readFileSync(path.join(outExplicit, 'pack.manifest.json'), 'utf8'));
    assert.equal(packExp.appVersion, '2.1.99');
    assert.equal(packExp.shellApi, 1);
    assert.equal(metaExp.appVersion, '2.1.99');
    assert.equal(metaExp.shellApi, 1);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('uihost: warns on MIN_SHELL_API > SHELL_API, still runs register, and adds hint if register throws', async () => {
  const events = new Map();
  const logs = [];
  const removed = [];
  const registered = [];
  const app = {
    log: (src, text) => logs.push([src, text]),
    removeWindow: (id) => removed.push(id),
  };
  const mods = {
    'js/pexui/future_ok/index.js': {
      MIN_SHELL_API: 3,
      register() { registered.push('future_ok'); },
    },
    'js/pexui/future_fail/index.js': {
      MIN_SHELL_API: 4,
      register() { throw new Error('missing app.newApi'); },
    },
  };
  const host = startUiHost(app, {
    call: async () => ({
      ui: [
        { id: 'future_ok', entry: 'js/pexui/future_ok/index.js' },
        { id: 'future_fail', entry: 'js/pexui/future_fail/index.js' },
      ],
    }),
    on: (topic, fn) => { events.set(topic, fn); return () => events.delete(topic); },
    importModule: async (entry) => mods[entry],
  });

  await events.get('_open')();
  assert.deepEqual(registered, ['future_ok']);
  assert.ok(host.loaded.has('future_ok'), 'compatible future module still loads');
  assert.ok(!host.loaded.has('future_fail'), 'throwing future module is cleaned up');
  assert.ok(removed.includes('future_fail'));
  assert.ok(logs.some(([, m]) => /pex ui future_ok requires shell API v3, this page is v1/.test(m)));
  assert.ok(logs.some(([, m]) => /pex ui future_fail requires shell API v4, this page is v1/.test(m)));
  assert.ok(logs.some(([, m]) => /future_fail: missing app\.newApi .*shell API v4/.test(m)));
  host.dispose();
});

test('pushUiFileOverWs + uiHost.updateUiFile: chunks base64 fs.write, retries busy, and triggers ui.reload', async () => {
  const calls = [];
  let busyOnce = true;
  const ws = {
    async call(op, params) {
      calls.push({ op, params });
      if (op === 'fs.write' && params.offset > 0 && busyOnce) {
        busyOnce = false;
        throw Object.assign(new Error('telemetry has the link'), { code: 'busy' });
      }
      if (op === 'ui.reload') return { rev: 12, scope: 'pexui' };
      return { ok: true };
    },
  };

  const src = 'export const MIN_SHELL_API = 1;\nexport function register(app) { app.log("ok", "🔥"); }\n';
  const res = await pushUiFileOverWs(ws, '/js/pexui/anker_a1761/index.js', src, { chunkBytes: 24 });
  assert.equal(res.ok, true);
  assert.equal(res.path, 'js/pexui/anker_a1761/index.js');
  assert.deepEqual(res.reload, { rev: 12, scope: 'pexui' });

  const writes = calls.filter((c) => c.op === 'fs.write');
  assert.ok(writes.length >= 4, 'chunked into multiple fs.write frames');
  assert.equal(writes[0].params.path, 'js/pexui/anker_a1761/index.js');
  assert.equal(writes[0].params.offset, 0);
  assert.equal(writes[0].params.truncate, true);
  for (let i = 1; i < writes.length; i++) {
    assert.equal(writes[i].params.truncate, false);
  }

  // Reassemble written bytes by offset (handling the busy retry cleanly)
  const assembled = new Map();
  for (const w of writes) {
    const chunk = b64decode(w.params.data);
    for (let i = 0; i < chunk.length; i++) assembled.set(w.params.offset + i, chunk[i]);
  }
  const outBytes = new Uint8Array(assembled.size);
  for (const [idx, val] of assembled.entries()) outBytes[idx] = val;
  assert.equal(new TextDecoder().decode(outBytes), src);

  const reloads = calls.filter((c) => c.op === 'ui.reload');
  assert.deepEqual(reloads, [{ op: 'ui.reload', params: { path: 'js/pexui/anker_a1761/index.js', reason: 'ws_update' } }]);

  // Gracefully ignores unknown_op on ui.reload and works via uiHost.updateUiFile()
  const hostCalls = [];
  const host = startUiHost({ log() {}, removeWindow() {} }, {
    call: async (op, params) => {
      hostCalls.push({ op, params });
      if (op === 'ui.reload') throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
      return { ok: true };
    },
    on: () => () => {},
    autoSync: false,
  });
  const res2 = await host.updateUiFile('js/pexui/demo/index.js', 'export function register(){}');
  assert.equal(res2.ok, true);
  assert.equal(res2.reload, null);
  assert.equal(hostCalls.at(-1).op, 'ui.reload');
  host.dispose();
});

test('PeerHost: ui.reload hot-reloads peer PEX UI without page reload, detects newer peer version, and exposes PeerApp.pexUi', async () => {
  const prevPack = globalThis.btgwPack;
  const origWindow = globalThis.window;
  globalThis.btgwPack = { appVersion: '2.0.4100', shellApi: 1 };
  globalThis.window = {};

  const mockLink = {
    connected: true,
    hasNus: true,
    onLine: null,
    onDisconnect: null,
    disconnect() { this.connected = false; },
    async sendLine(line) {
      const req = JSON.parse(line);
      let reply;
      if (!req.node && req.op === 'mdns.peers') {
        reply = {
          id: req.id,
          ok: true,
          result: {
            enabled: true,
            peers: [
              { name: 'PeerNew', ip: '192.168.1.77', port: 80 },
              { name: 'PeerOld', ip: '192.168.1.78', port: 80 },
            ],
          },
        };
      } else if (req.node === 'PeerNew' && req.op === 'sys.info') {
        reply = { id: req.id, ok: true, result: { board: 'esp32c5', version: '2.0.4250', modules: ['fs', 'bt'] } };
      } else if (req.node === 'PeerNew' && req.op === 'ui.list') {
        reply = {
          id: req.id,
          ok: true,
          result: { ui: [{ id: 'anker_a1761', title: 'C1000', entry: 'js/pexui/anker_a1761/index.js' }] },
        };
      } else if (req.node === 'PeerOld' && req.op === 'sys.info') {
        reply = { id: req.id, ok: true, result: { board: 'pico2_w', version: '2.0.4050', modules: ['fs'] } };
      } else if (req.node === 'PeerOld' && req.op === 'ui.list') {
        reply = { node: 'PeerOld', id: req.id, ok: true, result: { ui: [] } };
      } else {
        reply = { node: req.node, id: req.id, ok: false, error: { code: 'unknown_op', message: 'nope' } };
      }
      setTimeout(() => mockLink.onLine?.(JSON.stringify(reply)), 0);
    },
  };

  const ws = new WsApi('');
  ws.attachBle(mockLink);

  const windows = new Map();
  const logs = [];
  const fakeApp = {
    ws,
    prefs: {},
    popover: null,
    tabsMode: false,
    hostedMode: true,
    sysInfo: { version: '2.0.4100' },
    windows,
    registerDialog(d) { return d; },
    peersChanged() {},
    log(src, text) { logs.push([src, text]); },
    window(id) { return windows.get(id)?.win ?? null; },
    show(id) { return windows.get(id)?.win ?? null; },
    addWindow(id, meta, create) {
      const win = id.startsWith('anker_a1761@') || id.startsWith('anker-pps.') ? create({}) : {};
      windows.set(id, { def: { id, ...meta }, el: { closest: () => ({ id: 'pane-park' }) }, win });
      return win;
    },
    removeWindow(id) {
      windows.get(id)?.win?.dispose?.();
      windows.delete(id);
    },
  };

  const importTrace = [];
  let revCounter = 0;
  const host = new PeerHost(fakeApp, {
    importModule: async (entry, opts) => {
      const n = ++revCounter;
      importTrace.push({ entry, rev: opts.rev || null, n });
      return {
        register(peerApp) {
          peerApp.addWindow('anker_a1761', { title: `C1000 v${n}` }, () => ({ ver: n }));
        },
      };
    },
  });

  try {
    for (let i = 0; i < 60; i++) {
      if (host.peers.get('PeerNew')?.info && host.peers.get('PeerOld')?.info && !host._learning) break;
      await new Promise((r) => setTimeout(r, 15));
    }

    const rowNew = host.peers.get('PeerNew');
    const rowOld = host.peers.get('PeerOld');
    assert.equal(rowNew.version, '2.0.4250');
    assert.equal(rowNew.localVersion, '2.0.4100');
    assert.equal(rowNew.newerThanLocal, true);
    assert.equal(rowOld.version, '2.0.4050');
    assert.equal(rowOld.newerThanLocal, false);
    assert.ok(logs.some(([src, msg]) => src === 'mdns' && /Peer PeerNew is v2\.0\.4250 \(this page is v2\.0\.4100\) — open http:\/\/192\.168\.1\.77\//.test(msg)));
    assert.ok(!logs.some(([, msg]) => /Peer PeerOld is/.test(msg)));

    // PeerApp.pexUi points to peer's uiHost
    assert.equal(rowNew.session.facade.pexUi, rowNew.session.uiHost);
    assert.equal(rowNew.uiHost, rowNew.session.uiHost);
    assert.equal(windows.get('anker_a1761@PeerNew').win.ver, 1);

    // Peer DeviceHost skips duplicate built-in anker-pps windows when pex_ui is active on peer
    rowNew.session.deviceHost._onEvent('profile.anker.telemetry', {
      full: true,
      seq: 1,
      addr: 'E8:EE:CC:B6:89:7E',
      product_code: 'A1761',
      model_name: 'SOLIX C1000',
      pex_ui: 'anker_a1761',
      soc: 85,
    });
    assert.equal(windows.has('anker-pps.controls@E8EECCB6897E@PeerNew'), false, 'no duplicate built-in window on peer');

    // Peer ui.reload event hot-swaps peer PEX UI without page reload
    mockLink.onLine?.(JSON.stringify({
      node: 'PeerNew',
      evt: 'ui.reload',
      data: { scope: 'pexui', id: 'anker_a1761', path: 'js/pexui/anker_a1761/index.js', rev: 99 },
    }));
    for (let i = 0; i < 40; i++) {
      if (windows.get('anker_a1761@PeerNew')?.win?.ver === 2) break;
      await new Promise((r) => setTimeout(r, 10));
    }
    assert.equal(importTrace.length, 2);
    assert.equal(importTrace[1].rev, 99);
    assert.equal(windows.get('anker_a1761@PeerNew').win.ver, 2);

    // scope: 'all' also hot-swaps peer PEX UI
    mockLink.onLine?.(JSON.stringify({
      node: 'PeerNew',
      evt: 'ui.reload',
      data: { scope: 'all', rev: 100 },
    }));
    for (let i = 0; i < 40; i++) {
      if (windows.get('anker_a1761@PeerNew')?.win?.ver === 3) break;
      await new Promise((r) => setTimeout(r, 10));
    }
    assert.equal(importTrace.length, 3);
    assert.equal(importTrace[2].rev, 100);
    assert.equal(windows.get('anker_a1761@PeerNew').win.ver, 3);

    // Core scope does NOT trigger pexui reload
    mockLink.onLine?.(JSON.stringify({
      node: 'PeerNew',
      evt: 'ui.reload',
      data: { scope: 'core', path: 'pack.json.gz', rev: 101 },
    }));
    await new Promise((r) => setTimeout(r, 30));
    assert.equal(importTrace.length, 3);

    // Dropping peer unsubscribes ui.reload listener cleanly
    host._drop('PeerNew', rowNew);
    mockLink.onLine?.(JSON.stringify({
      node: 'PeerNew',
      evt: 'ui.reload',
      data: { scope: 'pexui', id: 'anker_a1761', rev: 102 },
    }));
    await new Promise((r) => setTimeout(r, 30));
    assert.equal(importTrace.length, 3);
  } finally {
    host._stop();
    host._dropAll();
    ws.close();
    if (prevPack === undefined) delete globalThis.btgwPack;
    else globalThis.btgwPack = prevPack;
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});

test('DeviceHost: skips redundant built-in Anker windows when pex_ui is active and falls back cleanly when absent', async () => {
  const handlers = new Map();
  const added = [];
  const removed = [];
  const loaded = new Map([['anker_a1761', 'js/pexui/anker_a1761/index.js']]);
  const inflight = new Set(['anker_a2687']);

  const app = {
    ws: { connected: false },
    pexUi: {
      loaded,
      has: (id) => loaded.has(id) || inflight.has(id),
    },
    log() {},
    bus: {
      owner: () => {
        const own = [];
        return {
          on(topic, fn) {
            if (!handlers.has(topic)) handlers.set(topic, new Set());
            handlers.get(topic).add(fn);
            own.push([topic, fn]);
          },
          dispose() {
            for (const [t, fn] of own) handlers.get(t)?.delete(fn);
            own.length = 0;
          },
        };
      },
    },
    addWindow(id) { added.push(id); return { id, mounted: false }; },
    removeWindow(id) { removed.push(id); },
  };

  const host = new DeviceHost(app);

  // 1. Loaded pex_ui -> skipped
  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
    pex_ui: 'anker_a1761',
  });
  assert.equal(host.devices.size, 0);
  assert.deepEqual(added, []);

  // 2. Inflight pex_ui -> also skipped
  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: '7C:E9:13:60:1F:D8',
    product_code: 'A2687',
    pex_ui: 'anker_a2687',
  });
  assert.equal(host.devices.size, 0);
  assert.deepEqual(added, []);

  // 3. pex_ui NOT present in uiHost -> falls back to built-in windows
  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: 'AA:BB:CC:DD:EE:01',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
    pex_ui: 'anker_other',
  });
  assert.equal(host.devices.size, 1);
  assert.deepEqual(added, [
    'anker-pps.controls@AABBCCDDEE01',
    'anker-pps.unclassified@AABBCCDDEE01',
  ]);

  // 4. When ui.added arrives later for 'anker_other', redundant built-in windows are removed
  for (const fn of handlers.get('ui.added') || []) {
    fn({ id: 'anker_other', entry: 'js/pexui/anker_other/index.js' }, 'ui.added');
  }
  assert.equal(host.devices.size, 0);
  assert.deepEqual(removed, [
    'anker-pps.controls@AABBCCDDEE01',
    'anker-pps.unclassified@AABBCCDDEE01',
  ]);

  // 5. Legacy firmware without pex_ui field -> built-in windows unchanged
  added.length = 0;
  host._onEvent('profile.anker.telemetry', {
    addr: 'AA:BB:CC:DD:EE:02',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
  });
  assert.equal(host.devices.size, 1);
  assert.deepEqual(added, [
    'anker-pps.controls@AABBCCDDEE02',
    'anker-pps.unclassified@AABBCCDDEE02',
  ]);

  host.dispose();
});

test('PeersSection: shows firmware versions and Newer UI link opening http://<ip>/ for newer peers', async () => {
  // Minimal DOM stub for Settings -> LAN peers
  function makeEl(tag = 'div') {
    const el = {
      tagName: tag.toUpperCase(),
      className: '',
      id: '',
      textContent: '',
      href: '',
      target: '',
      rel: '',
      title: '',
      checked: false,
      disabled: false,
      hidden: false,
      children: [],
      listeners: new Map(),
      append(...nodes) {
        for (const n of nodes) {
          if (n && n._isFrag) this.children.push(...n.children);
          else if (n) this.children.push(n);
        }
      },
      appendChild(n) { this.append(n); return n; },
      replaceChildren(...nodes) { this.children = []; this.append(...nodes); },
      addEventListener(ev, fn) { this.listeners.set(ev, fn); },
      classList: { toggle() {} },
      querySelector(sel) {
        if (sel === '#peers-enabled') return el._chk;
        if (sel === '.peers-status') return el._status;
        if (sel === '.peers-list') return el._list;
        if (sel === '.peers-scan-btn') return el._scan;
        if (sel === '.peers-note') return el._note;
        return null;
      },
    };
    return el;
  }

  const prevDoc = globalThis.document;
  const prevPack = globalThis.btgwPack;
  const settingsBody = makeEl('div');
  const sectEls = {
    _chk: makeEl('input'),
    _status: makeEl('div'),
    _list: makeEl('div'),
    _scan: makeEl('button'),
    _note: makeEl('div'),
  };
  globalThis.btgwPack = { appVersion: '2.0.4100', shellApi: 1 };
  globalThis.document = {
    createElement(tag) {
      const e = makeEl(tag);
      if (tag === 'details') Object.assign(e, sectEls);
      return e;
    },
    createDocumentFragment() {
      const f = makeEl('#fragment');
      f._isFrag = true;
      return f;
    },
    getElementById(id) {
      return id === 'settings-body' ? settingsBody : null;
    },
  };

  try {
    const { PeersSection } = await import('../../js/settings/peers.js');
    const app = {
      sysInfo: { version: '2.0.4100' },
      settingsSocket: () => ({ connected: true }),
      peerHost: {
        peers: new Map([
          ['BoardNew', { version: '2.0.4300', localVersion: '2.0.4100', newerThanLocal: true }],
          ['BoardSame', { version: '2.0.4100', localVersion: '2.0.4100', newerThanLocal: false }],
        ]),
      },
    };
    const sect = new PeersSection(app, { sectionVisible: () => true });
    sect._syncUi(true, [
      { name: 'BoardNew', ip: '192.168.1.90', port: 80 },
      { name: 'BoardSame', ip: '192.168.1.91', port: 80 },
    ]);

    assert.equal(sectEls._list.children.length, 2);
    const [rowNew, rowSame] = sectEls._list.children;
    assert.equal(rowNew.children[0].textContent, 'BoardNew');
    assert.equal(rowNew.children[1].textContent, 'v2.0.4300');
    assert.equal(rowNew.children[2].tagName, 'A');
    assert.equal(rowNew.children[2].href, 'http://192.168.1.90/');
    assert.equal(rowNew.children[2].target, '_blank');
    assert.match(rowNew.children[2].textContent, /Newer UI/);

    assert.equal(rowSame.children[0].textContent, 'BoardSame');
    assert.equal(rowSame.children[1].textContent, 'v2.0.4100');
    assert.equal(rowSame.children.length, 2, 'no Newer UI link for same-version peer');
  } finally {
    globalThis.document = prevDoc;
    if (prevPack === undefined) delete globalThis.btgwPack;
    else globalThis.btgwPack = prevPack;
  }
});
