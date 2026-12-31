import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

globalThis.location = new URL('https://host.local/');

const __dirname = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = resolve(__dirname, '../../..');

const fs = await import('../../js/fs.js');
const { gzipText } = await import('../../js/gz.js');
const { b64encode, b64decode } = await import('../../js/xfer/link.js');
const {
  rewriteModuleSpecifiers,
  loadBoardModuleBlob,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const { startUiHost } = await import('../../js/uihost.js');
const { BTGWBluetooth } = await import('../../js/ble_link.js');
const { WsApi } = await import('../../js/wsapi.js');
const { PeerHost } = await import('../../js/windows/peers.js');

test('board_import rewrites ALL imports in real minified usb_meter/web/dist/index.js with zero unrewritten relative imports', async () => {
  const realPath = resolve(REPO_ROOT, 'pex/modules/drivers/usb_meter/web/dist/index.js');
  const src = readFileSync(realPath, 'utf8');

  const seen = [];
  const rewritten = await rewriteModuleSpecifiers(src, async (spec) => {
    seen.push(spec);
    return `REWRITTEN:${spec}`;
  });

  const expected = [
    '../../controls/blockgroups.js',
    '../../controls/cellmenu.js',
    '../../controls/confirm.js',
    '../../controls/gridmodel.js',
    '../../controls/menubar.js',
    '../../splitter.js',
    '../../toast.js',
    '../../fs.js',
    '../../modals/dialog.js',
    '../../modals/settings.js',
    './graph.js',
    './log-dialog.js',
    './sqlite.js',
  ];
  assert.deepEqual(
    [...new Set(seen)].sort(),
    [...expected].sort(),
    'core index.js has zero ../../libs/tsgraph.js import and keeps ./graph.js + ./sqlite.js dynamic',
  );

  // Also verify lazy graph.js bundle rewrites ../../libs/tsgraph.js cleanly with zero leftover relative imports
  const graphPath = resolve(REPO_ROOT, 'pex/modules/drivers/usb_meter/web/dist/graph.js');
  const graphSrc = readFileSync(graphPath, 'utf8');
  const graphSeen = [];
  const graphRewritten = await rewriteModuleSpecifiers(graphSrc, async (spec) => {
    graphSeen.push(spec);
    return `REWRITTEN:${spec}`;
  });
  assert.ok(graphSeen.includes('../../libs/tsgraph.js'), 'graph.js imports ../../libs/tsgraph.js');
  const graphLeftover = graphRewritten.match(/(?:import|export)[^;\n]{0,120}(?:from\s*|\(\s*)['"]\.\.?\//g);
  assert.equal(graphLeftover, null, `found unrewritten relative imports in graph.js: ${JSON.stringify(graphLeftover)}`);

  for (const spec of expected) {
    assert.ok(rewritten.includes(`"REWRITTEN:${spec}"`), `expected rewritten ${spec}`);
  }

  // Assert zero unrewritten relative import/export specifiers remain anywhere in the bundle
  const leftover = rewritten.match(/(?:import|export)[^;\n]{0,120}(?:from\s*|\(\s*)['"]\.\.?\//g);
  assert.equal(leftover, null, `found unrewritten relative imports: ${JSON.stringify(leftover)}`);
});

test('board_import handles zero-whitespace static imports, exports, dynamic import, and pack.urls resolution', async () => {
  const sample = [
    'import{a as b}from"../../x.js";',
    'import*as c from"../../fs.js";',
    'import"../../side.js";',
    'import def,{k}from"./d.js";',
    'export{x}from"./y.js";',
    'export*from"./z.js";',
    'export*as ns from"./w.js";',
    'const s=await import("./sqlite.js");',
    'const u=import.meta.url;',
  ].join('');

  const specs = [];
  const out = await rewriteModuleSpecifiers(sample, async (spec) => {
    specs.push(spec);
    return `@mapped/${spec}`;
  });

  assert.deepEqual(specs, [
    '../../x.js',
    '../../fs.js',
    '../../side.js',
    './d.js',
    './y.js',
    './z.js',
    './w.js',
    './sqlite.js',
  ]);
  assert.ok(out.includes('const u=import.meta.url;'), 'import.meta.url must remain untouched');

  // Verify loadBoardModuleBlob uses pack.urls[path] directly (even for non-core feature pack files)
  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  let seq = 1;
  URL.createObjectURL = (b) => { const u = `blob:imp-${seq++}`; blobs.set(u, b); return u; };
  URL.revokeObjectURL = (u) => { blobs.delete(u); };
  clearBoardModuleCache();

  try {
    const fakePack = {
      urls: {
        'js/controls/cellmenu.js': 'blob:pack-cellmenu',
        'js/windows/editor.js': 'blob:pack-feature-editor',
      },
    };
    const fetched = [];
    const u = await loadBoardModuleBlob('js/pexui/usb_meter/index.js', {
      pack: fakePack,
      readTextFn: async (p) => {
        fetched.push(p);
        if (p === 'js/pexui/usb_meter/index.js') {
          return {
            ok: true,
            text: 'import{a}from"../../controls/cellmenu.js";import{E}from"../../windows/editor.js";import("./sqlite.js");',
          };
        }
        if (p === 'js/pexui/usb_meter/sqlite.js') {
          return { ok: true, text: 'export const sql = 1;' };
        }
        return { ok: false, status: 404, error: 'not found' };
      },
    });
    const text = await blobs.get(u).text();
    assert.ok(text.includes('from"blob:pack-cellmenu"'));
    assert.ok(text.includes('from"blob:pack-feature-editor"'));
    assert.deepEqual(fetched, ['js/pexui/usb_meter/index.js']);
    assert.match(text, /globalThis\.__btgwBoardDynImport\([^)]*"js\/pexui\/usb_meter\/sqlite\.js"\)/);
  } finally {
    clearBoardModuleCache();
    URL.createObjectURL = origCreate;
    URL.revokeObjectURL = origRevoke;
  }
});

test('createWsFsBackend: paginated fs.list, chunked fs.read + .gz fallback + gunzip, chunked fs.write, mkdir/rm/rename/stat/info, and sd/', async () => {
  const files = new Map();
  const dirs = new Set(['', 'js', 'js/pexui', 'js/pexui/usb_meter', 'sd', 'sd/meter_logs']);

  // Store a gzipped JS module (> 480 B uncompressed) under .gz only
  const bigModule = 'export function register(app){return "' + 'A'.repeat(1200) + '";}';
  const bigModuleGz = new Uint8Array(await (await gzipText(bigModule)).arrayBuffer());
  files.set('js/pexui/usb_meter/index.js.gz', bigModuleGz);

  // Store a plain SD log file > 480 B so fs.read chunks multiple times
  const sdLogText = 'ts,v,i\n' + Array.from({ length: 80 }, (_, i) => `${i},5.01,1.23`).join('\n');
  files.set('sd/meter_logs/run1.csv', new TextEncoder().encode(sdLogText));

  // Create 70 files in 'many' dir to verify pagination (max=64 -> 2 pages)
  dirs.add('many');
  for (let i = 0; i < 70; i++) {
    const n = String(i).padStart(2, '0');
    files.set(`many/f${n}.txt`, new TextEncoder().encode(`v${n}`));
  }

  const calls = [];
  const mockWs = {
    async call(op, params = {}) {
      calls.push({ op, params });
      if (op === 'fs.list') {
        const dir = params.path || '';
        if (!dirs.has(dir)) throw Object.assign(new Error('not found'), { code: 'not_found' });
        const prefix = dir ? `${dir}/` : '';
        const found = new Map();
        for (const d of dirs) {
          if (!d || d === dir) continue;
          if (dir === '' && d === 'sd') continue; // simulate LittleFS root omitting virtual sd
          if (d.startsWith(prefix)) {
            const rest = d.slice(prefix.length);
            if (!rest.includes('/')) found.set(rest, { name: rest, path: d, size: 0, dir: true });
          }
        }
        for (const [p, buf] of files) {
          if (p.startsWith(prefix)) {
            const rest = p.slice(prefix.length);
            if (!rest.includes('/')) found.set(rest, { name: rest, path: p, size: buf.length, dir: false });
          }
        }
        const all = [...found.values()].sort((a, b) => a.name.localeCompare(b.name));
        const off = Number(params.offset) || 0;
        const max = Number(params.max) || 64;
        const slice = all.slice(off, off + max);
        const more = off + slice.length < all.length;
        return {
          path: dir,
          offset: off,
          total: all.length,
          more,
          ...(more ? { next_offset: off + slice.length } : {}),
          entries: slice,
        };
      }
      if (op === 'fs.read') {
        const buf = files.get(params.path);
        if (!buf) throw Object.assign(new Error('not found'), { code: 'not_found' });
        const off = Number(params.offset) || 0;
        const len = Math.min(Number(params.len) || 480, 480);
        const slice = buf.subarray(off, off + len);
        const eof = off + slice.length >= buf.length;
        return {
          path: params.path,
          offset: off,
          size: buf.length,
          n: slice.length,
          eof,
          ...(off === 0 && params.path.endsWith('.gz') ? { encoding: 'gzip' } : {}),
          data: b64encode(slice),
        };
      }
      if (op === 'fs.write') {
        const chunk = b64decode(params.data || '');
        assert.ok(chunk.length <= 480, 'fs.write chunk must be <= 480 raw bytes');
        let cur = params.truncate ? new Uint8Array(0) : (files.get(params.path) || new Uint8Array(0));
        const off = Number(params.offset) || 0;
        const next = new Uint8Array(Math.max(cur.length, off + chunk.length));
        next.set(cur, 0);
        next.set(chunk, off);
        files.set(params.path, next);
        return { path: params.path, offset: off, n: chunk.length, size: next.length };
      }
      if (op === 'fs.mkdir') {
        dirs.add(params.path);
        return { path: params.path, created: true };
      }
      if (op === 'fs.rm') {
        const had = files.delete(params.path) || dirs.delete(params.path);
        if (!had) throw Object.assign(new Error('not found'), { code: 'not_found' });
        return { path: params.path, removed: true };
      }
      if (op === 'fs.rename') {
        const buf = files.get(params.from);
        if (!buf) throw Object.assign(new Error('not found'), { code: 'not_found' });
        files.set(params.to, buf);
        files.delete(params.from);
        return { from: params.from, to: params.to, renamed: true };
      }
      if (op === 'fs.stat') {
        if (files.has(params.path)) return { path: params.path, exists: true, size: files.get(params.path).length, dir: false };
        if (dirs.has(params.path)) return { path: params.path, exists: true, size: 0, dir: true };
        return { path: params.path, exists: false, size: 0, dir: false };
      }
      if (op === 'fs.info') {
        return { mounted: true, size: 1048576, used: 262144, free: 786432, block_size: 4096 };
      }
      throw Object.assign(new Error('unknown op'), { code: 'unknown_op' });
    },
  };

  const backend = fs.createWsFsBackend(mockWs, { transport: 'ble' });
  fs.setFsBackend(backend);
  fs.setSd(true);
  try {
    assert.equal(fs.fsSupportsSd(), true);

    // 1. Root listing includes virtual sd folder when setSd(true)
    const root = await fs.list('');
    assert.equal(root.ok, true);
    assert.ok(root.files.some((f) => f.name === 'sd' && f.dir && f.sd));
    assert.ok(root.files.some((f) => f.name === 'js' && f.dir));

    // 2. Paginated fs.list (70 entries -> 2 pages)
    const many = await fs.list('many');
    assert.equal(many.ok, true);
    assert.equal(many.files.length, 70);
    const listManyCalls = calls.filter((c) => c.op === 'fs.list' && c.params.path === 'many');
    assert.equal(listManyCalls.length, 2);
    assert.equal(listManyCalls[0].params.offset, 0);
    assert.equal(listManyCalls[1].params.offset, 64);

    // 3. SD directory listing & chunked SD file read (> 480 B)
    const sdList = await fs.list('sd/meter_logs');
    assert.equal(sdList.ok, true);
    assert.equal(sdList.sd, true);
    assert.equal(sdList.files[0].name, 'run1.csv');

    const progress = [];
    const sdRead = await fs.readFileStream('sd/meter_logs/run1.csv', {
      onProgress: (p) => progress.push(p),
    });
    assert.equal(sdRead.ok, true);
    assert.equal(new TextDecoder().decode(sdRead.bytes), sdLogText);
    assert.ok(progress.length >= 2, 'multi-chunk read reports progress');

    // 4. Transparent .gz fallback + gunzip on js/pexui/usb_meter/index.js
    const modTxt = await fs.readText('js/pexui/usb_meter/index.js');
    assert.equal(modTxt.ok, true);
    assert.equal(modTxt.text, bigModule);

    const modBlob = await fs.readBlob('js/pexui/usb_meter/index.js');
    assert.equal(modBlob.ok, true);
    assert.equal(modBlob.blob.type, 'text/javascript');
    assert.equal(await modBlob.blob.text(), bigModule);

    // 5. Chunked write (> 480 B) & 0-byte empty file write on LittleFS and sd/
    const bigPayload = 'Z'.repeat(1100);
    const wBig = await backend.writeFile('sd/meter_logs/out.txt', bigPayload);
    assert.equal(wBig.ok, true);
    assert.equal((await fs.readText('sd/meter_logs/out.txt')).text, bigPayload);
    const writeCalls = calls.filter((c) => c.op === 'fs.write' && c.params.path === 'sd/meter_logs/out.txt');
    assert.equal(writeCalls.length, 3);
    assert.equal(writeCalls[0].params.truncate, true);
    assert.equal(writeCalls[1].params.truncate, false);
    assert.equal(writeCalls[2].params.truncate, false);

    const wEmpty = await backend.writeText('sd/meter_logs/empty.txt', '');
    assert.equal(wEmpty.ok, true);
    assert.equal((await fs.readText('sd/meter_logs/empty.txt')).text, '');

    // 6. mkdir, rename, rm, stat, info on sd/
    assert.equal((await fs.mkdir('sd/new_dir')).ok, true);
    assert.equal((await fs.rename('sd/meter_logs/empty.txt', 'sd/meter_logs/renamed.txt')).ok, true);
    const st = await backend.stat('sd/meter_logs/renamed.txt');
    assert.equal(st.ok, true);
    assert.equal(st.exists, true);
    assert.equal((await backend.rm('sd/meter_logs/renamed.txt')).ok, true);
    assert.equal((await fs.readText('sd/meter_logs/renamed.txt')).status, 404);

    const info = await backend.usage();
    assert.equal(info.ok, true);
    assert.equal(info.mounted, true);
    assert.equal(info.block_size, 4096);
  } finally {
    fs.setFsBackend(null);
    fs.setSd(false);
  }
});

test('fs.js HTTP readText/readBlob/readFileStream fall back to .gz on 404 and gunzip raw gzip bytes', async () => {
  const plain = 'export const ok = 123;';
  const gzBytes = new Uint8Array(await (await gzipText(plain)).arrayBuffer());
  const origFetch = globalThis.fetch;

  fs.setFsBackend(null);
  fs.setTargetHost(null);
  globalThis.fetch = async (url) => {
    if (String(url).endsWith('/api/fs/js/pexui/usb_meter/index.js')) {
      return { ok: false, status: 404, json: async () => ({ ok: false, error: 'not found' }) };
    }
    if (String(url).endsWith('/api/fs/js/pexui/usb_meter/index.js.gz')) {
      return {
        ok: true,
        status: 200,
        headers: { get: (k) => String(k).toLowerCase() === 'content-length' ? String(gzBytes.length) : null },
        arrayBuffer: async () => gzBytes.buffer.slice(gzBytes.byteOffset, gzBytes.byteOffset + gzBytes.byteLength),
      };
    }
    return { ok: false, status: 404, json: async () => ({ ok: false, error: 'not found' }) };
  };

  try {
    const t = await fs.readText('js/pexui/usb_meter/index.js');
    assert.equal(t.ok, true);
    assert.equal(t.text, plain);

    const b = await fs.readBlob('js/pexui/usb_meter/index.js');
    assert.equal(b.ok, true);
    assert.equal(b.blob.type, 'text/javascript');
    assert.equal(await b.blob.text(), plain);

    const s = await fs.readFileStream('js/pexui/usb_meter/index.js');
    assert.equal(s.ok, true);
    assert.equal(s.decompressed, true);
    assert.equal(new TextDecoder().decode(s.bytes), plain);
  } finally {
    globalThis.fetch = origFetch;
  }
});

test('uihost: autoSync:false defers ui.list until explicit sync() is called (eliminates _open race)', async () => {
  const handlers = new Map();
  let listCalls = 0;
  const imported = [];
  const app = { log() {}, removeWindow() {} };

  const host = startUiHost(app, {
    autoSync: false,
    call: async (op) => {
      if (op === 'ui.list') {
        listCalls++;
        return { ui: [{ id: 'usb_meter', entry: 'js/pexui/usb_meter/index.js' }] };
      }
      throw new Error(`unexpected ${op}`);
    },
    on: (topic, fn) => {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
      return () => handlers.get(topic)?.delete(fn);
    },
    importModule: async (entry) => {
      imported.push(entry);
      return { register() {} };
    },
  });

  assert.equal(handlers.has('_open'), false, 'autoSync:false must not subscribe to raw _open');
  assert.equal(listCalls, 0);

  await host.sync();
  assert.equal(listCalls, 1);
  assert.deepEqual(imported, ['js/pexui/usb_meter/index.js']);
  host.dispose();
});

test('BTGWBluetooth: disconnects previous device, retries transient gatt.connect, 6x NUS + stale-GATT reconnect, 1-shot SMP when NUS up', async () => {
  const ble = new BTGWBluetooth();
  ble._gattConnectRetryDelayMs = 1;
  ble._discoverRetryDelayMs = 1;

  let prevDisconnected = 0;
  ble.device = {
    name: 'old-board',
    removeEventListener() {},
    gatt: {
      connected: true,
      disconnect() { this.connected = false; prevDisconnected++; },
    },
  };

  let gattConnects = 0;
  let nusAttempts = 0;
  let smpAttempts = 0;
  const fakeChr = {
    addEventListener() {},
    removeEventListener() {},
    async startNotifications() {},
    async writeValueWithResponse() {},
  };
  const fakeSvc = {
    addEventListener() {},
    removeEventListener() {},
    async getCharacteristic() { return fakeChr; },
  };
  const fakeServer = {
    async getPrimaryService(uuid) {
      if (uuid.startsWith('6e400001')) {
        nusAttempts++;
        if (nusAttempts === 1) throw new Error('GATT Service no longer exists');
        if (nusAttempts < 5) throw new Error('cache warming');
        return fakeSvc;
      }
      smpAttempts++;
      throw new Error('no SMP service on Fruit Jam');
    },
  };
  const newDev = {
    name: 'btgw-fruitjam',
    addEventListener() {},
    removeEventListener() {},
    gatt: {
      connected: false,
      async connect() {
        gattConnects++;
        if (gattConnects <= 2) {
          const e = new Error('Connection attempt failed.');
          e.name = 'NetworkError';
          throw e;
        }
        this.connected = true;
        return fakeServer;
      },
      disconnect() { this.connected = false; },
    },
  };

  await ble.connect(newDev);
  assert.equal(prevDisconnected, 1, 'previous device cleanly disconnected');
  assert.equal(gattConnects, 4, '3 connect attempts + 1 stale-GATT reconnect');
  assert.equal(nusAttempts, 5, 'NUS succeeded on 5th of 6 attempts');
  assert.equal(smpAttempts, 1, 'SMP probed 1-shot when NUS is already up');
  assert.equal(ble.hasNus, true);
  assert.equal(ble.hasSmp, false);
});

test('PeerHost learns a non-SMP board (btgw-fruitjam) via peer WS fs.*, loads gzipped usb_meter PEX UI, and lists sd/', async () => {
  const realModText = 'export function register(app){app.addWindow("usb_meter",{title:"Meter Readout"},()=>({}));}';
  const realModGz = new Uint8Array(await (await gzipText(realModText)).arrayBuffer());
  const sent = [];

  const mockLink = {
    connected: true,
    hasNus: true,
    onLine: null,
    onDisconnect: null,
    disconnect() { this.connected = false; },
    async sendLine(line) {
      const req = JSON.parse(line);
      sent.push(req);
      let reply;
      if (!req.node && req.op === 'mdns.peers') {
        reply = { id: req.id, ok: true, result: { enabled: true, peers: [{ name: 'btgw-fruitjam', ip: '192.168.1.90', port: 80 }] } };
      } else if (req.node === 'btgw-fruitjam' && req.op === 'sys.info') {
        // Note: NO smp_max, NO SMP service, HAS sd module!
        reply = { id: req.id, ok: true, result: { board: 'fruitjam', modules: ['fs', 'sd', 'pex'] } };
      } else if (req.node === 'btgw-fruitjam' && req.op === 'ui.list') {
        reply = { id: req.id, ok: true, result: { ui: [{ id: 'usb_meter', title: 'USB Meter', entry: 'js/pexui/usb_meter/index.js' }] } };
      } else if (req.node === 'btgw-fruitjam' && req.op === 'fs.read') {
        if (req.params.path === 'js/pexui/usb_meter/index.js.gz') {
          const off = req.params.offset || 0;
          const slice = realModGz.subarray(off, off + (req.params.len || 480));
          reply = {
            node: 'btgw-fruitjam',
            id: req.id,
            ok: true,
            result: {
              path: req.params.path,
              offset: off,
              size: realModGz.length,
              n: slice.length,
              eof: off + slice.length >= realModGz.length,
              encoding: off === 0 ? 'gzip' : undefined,
              data: b64encode(slice),
            },
          };
        } else {
          reply = { node: 'btgw-fruitjam', id: req.id, ok: false, error: { code: 'not_found', message: 'not found' } };
        }
      } else if (req.node === 'btgw-fruitjam' && req.op === 'fs.list') {
        if (req.params.path === 'sd/meter_logs') {
          reply = {
            node: 'btgw-fruitjam',
            id: req.id,
            ok: true,
            result: { path: 'sd/meter_logs', offset: 0, total: 1, more: false, entries: [{ name: 'session.csv', path: 'sd/meter_logs/session.csv', size: 123, dir: false }] },
          };
        } else {
          reply = { node: 'btgw-fruitjam', id: req.id, ok: false, error: { code: 'not_found', message: 'not found' } };
        }
      } else {
        reply = { node: req.node, id: req.id, ok: false, error: { code: 'unknown_op', message: 'unknown' } };
      }
      setTimeout(() => mockLink.onLine?.(JSON.stringify(reply)), 0);
    },
  };

  const ws = new WsApi('');
  ws.attachBle(mockLink);
  const windows = new Map();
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
    log() {},
    window(id) { return windows.get(id)?.win ?? null; },
    show(id) { return windows.get(id)?.win ?? null; },
    addWindow(id, meta, create) {
      const win = id.startsWith('usb_meter@') ? create({ closest: () => null }) : {};
      windows.set(id, { def: { id, ...meta }, el: { closest: () => ({ id: 'pane-park' }) }, win });
      return win;
    },
    removeWindow(id) { windows.delete(id); },
  };

  const origWindow = globalThis.window;
  globalThis.window = {};

  let fetchedText = null;
  const host = new PeerHost(fakeApp, {
    importModule: async (entry, opts) => {
      const r = await opts.readTextFn(entry);
      assert.equal(r.ok, true, 'peerFs readTextFn must succeed via WS fs.read .gz fallback');
      fetchedText = r.text;
      return {
        register(peerApp) {
          peerApp.addWindow('usb_meter', { title: 'Meter Readout' }, () => ({}));
        },
      };
    },
  });

  try {
    for (let i = 0; i < 60; i++) {
      if (host.peers.get('btgw-fruitjam')?.info && !host._learning) break;
      await new Promise((r) => setTimeout(r, 15));
    }

    const row = host.peers.get('btgw-fruitjam');
    assert.ok(row?.info, 'btgw-fruitjam learned');
    assert.equal(fetchedText, realModText);
    assert.ok(windows.has('usb_meter@btgw-fruitjam'), 'usb_meter window registered from non-SMP peer');
    assert.equal(row.session.peerSmp.adapter.maxFrameSize, 600, 'peerSmp maxFrameSize capped at 600');

    // Verify ZERO smp.call frames were needed for btgw-fruitjam
    assert.equal(sent.filter((f) => f.op === 'smp.call').length, 0);

    // Verify SD card listing works over peerFs
    row.session.acquire();
    const sdRes = await row.session.peerFs.list('sd/meter_logs');
    row.session.release();
    assert.equal(sdRes.ok, true);
    assert.equal(sdRes.files[0].name, 'session.csv');
  } finally {
    host._stop();
    host._dropAll();
    ws.close();
    if (origWindow === undefined) delete globalThis.window;
    else globalThis.window = origWindow;
  }
});

test('createWsFsBackend keeps SD fs.read strictly sequential (maxInflight=1)', async () => {
  const payload = new Uint8Array(2048);
  for (let i = 0; i < payload.length; i++) payload[i] = i & 0xff;
  let inflight = 0;
  let peakInflight = 0;
  const mockWs = {
    async call(op, params) {
      assert.equal(op, 'fs.read');
      inflight++;
      if (inflight > peakInflight) peakInflight = inflight;
      await new Promise((r) => setTimeout(r, 2));
      inflight--;
      const off = params.offset || 0;
      const len = Math.min(params.len || 480, 480);
      const slice = payload.subarray(off, off + len);
      return {
        path: params.path,
        offset: off,
        size: payload.length,
        n: slice.length,
        eof: off + slice.length >= payload.length,
        data: b64encode(slice),
      };
    },
  };
  const backend = fs.createWsFsBackend(mockWs, { transport: 'ws' });
  const r = await backend.readFileStream('sd/meter_logs/test.mlog');
  assert.equal(r.ok, true);
  assert.equal(r.bytes.length, payload.length);
  assert.equal(peakInflight, 1, 'SD reads over WS must stay strictly sequential (maxInflight=1)');
});

test('createWsFsBackend falls back to HTTP on SD busy without permanently disabling WS', async () => {
  let wsListCalls = 0;
  let wsReadCalls = 0;
  let busyMode = true;
  const mockWs = {
    async call(op, params) {
      if (op === 'fs.list') {
        wsListCalls++;
        if (busyMode && String(params.path).startsWith('sd')) {
          throw Object.assign(new Error('sd card is busy'), { code: 'busy' });
        }
        return { path: params.path, offset: 0, total: 1, more: false, entries: [{ name: 'ws_ok.txt', dir: false, size: 7 }] };
      }
      if (op === 'fs.read') {
        wsReadCalls++;
        if (busyMode && String(params.path).startsWith('sd')) {
          throw Object.assign(new Error('sd card is busy'), { code: 'busy' });
        }
        return { path: params.path, offset: 0, size: 2, n: 2, eof: true, data: b64encode(new Uint8Array([65, 66])) };
      }
      throw Object.assign(new Error('unexpected'), { code: 'unknown_op' });
    },
  };
  let fbListCalls = 0;
  let fbReadCalls = 0;
  const fallback = {
    async list(dir) {
      fbListCalls++;
      return { ok: true, files: [{ name: 'b5068_1.mlog', dir: false, size: 3279492 }], sd: true };
    },
    async readFileStream(path) {
      fbReadCalls++;
      return { ok: true, bytes: new Uint8Array([1, 2, 3, 4]), total: 4, size: 4, decompressed: false };
    },
  };
  const backend = fs.createWsFsBackend(mockWs, { transport: 'ws', fallback });

  const listed = await backend.list('sd/meter_logs/022862');
  assert.equal(listed.ok, true);
  assert.equal(fbListCalls, 1, 'SD list busy over WS must fall back to HTTP');
  assert.equal(listed.files[0].name, 'b5068_1.mlog');
  assert.ok(wsListCalls >= 2, 'WS was retried before falling back');

  const readRes = await backend.readFileStream('sd/meter_logs/022862/b5068_1.mlog');
  assert.equal(readRes.ok, true);
  assert.equal(fbReadCalls, 1, 'SD read busy over WS must fall back to HTTP');
  assert.equal(readRes.bytes.length, 4);
  assert.ok(wsReadCalls >= 2, 'WS fs.read was retried before falling back');

  // Once SD is no longer busy, WS must still be used (not permanently added to unsupported).
  busyMode = false;
  const listed2 = await backend.list('sd/meter_logs/022862');
  assert.equal(listed2.ok, true);
  assert.equal(fbListCalls, 1, 'HTTP fallback not called when WS succeeds');
  assert.equal(listed2.files[0].name, 'ws_ok.txt');
});
