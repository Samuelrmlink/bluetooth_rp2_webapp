import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('https://host.tail.ts.net/');

const { WsApi } = await import('../../js/wsapi.js');
const { cborEncode, cborDecode } = await import('../../js/cbor.js');
const { BTGWBluetooth, inspectFirmwareBytes } = await import('../../js/ble_link.js');
const fs = await import('../../js/fs.js');
const { gzipText, gunzipBytes, isGzipBytes } = await import('../../js/gz.js');
const { readChunks } = await import('../../js/xfer/wsfile.js');
const {
  rewriteModuleSpecifiers,
  resolveRelPath,
  normalizeRelPath,
  loadBoardModuleBlob,
  boardAssetUrl,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const { lanUiTargets } = await import('../../js/settings/wifi.js');
const { fsRows } = await import('../../js/settings/system.js');

test('WsApi attaches BTGWBluetooth for RPC calls, async events, and clean detach', async () => {
  const api = new WsApi('');
  const opens = [];
  const closes = [];
  const evts = [];
  api.on('_open', () => opens.push(1));
  api.on('_close', () => closes.push(1));
  api.on('scan.device', (d) => evts.push(d));

  const mockBle = {
    connected: true,
    hasNus: true,
    onLine: null,
    onDisconnect: null,
    sent: [],
    disconnect() {
      this.connected = false;
      this.onDisconnect?.();
    },
    async sendLine(line) {
      this.sent.push(line);
      const req = JSON.parse(line);
      setTimeout(() => {
        this.onLine?.(JSON.stringify({ id: req.id, ok: true, result: { echo: req.op } }));
      }, 0);
    },
  };

  api.attachBle(mockBle);
  assert.equal(api.connected, true);
  assert.equal(api.transport, 'ble');
  assert.equal(opens.length, 1);

  const res = await api.call('sys.info');
  assert.deepEqual(res, { echo: 'sys.info' });

  mockBle.onLine(JSON.stringify({ evt: 'scan.device', data: { rssi: -55 } }));
  assert.deepEqual(evts, [{ rssi: -55 }]);

  api.detachBle();
  assert.equal(api.connected, false);
  assert.equal(closes.length, 1);
});

test('fs.js BLE backend handles list, read, write, mkdir, rename, delete, and 404 mapping', async () => {
  const store = new Map([
    ['cfg/bt.json', new TextEncoder().encode('{"ble_mode":"always"}')],
  ]);
  const dirs = new Set(['cfg']);
  const mockBle = {
    async fsList(dir) {
      if (dir === 'missing') {
        const e = new Error('not found');
        e.smpErr = { group: 8, rc: 3 };
        throw e;
      }
      if (!dir) {
        return [{ name: 'cfg', dir: true, size: 0 }];
      }
      return [{ name: 'bt.json', dir: false, size: store.get('cfg/bt.json').length }];
    },
    async fsDownload(p, onProg) {
      const v = store.get(p);
      if (!v) {
        const e = new Error('not found');
        e.smpErr = { group: 8, rc: 3 };
        throw e;
      }
      onProg?.(v.length, v.length, 0.01);
      return v;
    },
    async fsUpload(p, bytes) {
      store.set(p, new Uint8Array(bytes));
    },
    async fsDelete(p) {
      store.delete(p);
    },
    async fsMkdir(p) {
      dirs.add(p);
    },
    async fsRename(a, b) {
      store.set(b, store.get(a));
      store.delete(a);
    },
  };

  fs.setFsBackend(fs.createBleFsBackend(mockBle));
  try {
    assert.equal(fs.isBleFs(), true);
    const root = await fs.list('');
    assert.equal(root.ok, true);
    assert.equal(root.files[0].name, 'cfg');

    const miss = await fs.list('missing');
    assert.equal(miss.ok, false);
    assert.equal(miss.status, 404);

    const txt = await fs.readText('cfg/bt.json');
    assert.equal(txt.ok, true);
    assert.equal(txt.text, '{"ble_mode":"always"}');

    const w = await fs.write('cfg/new.txt', 'hello ble');
    assert.equal(w.ok, true);
    assert.equal((await fs.readText('cfg/new.txt')).text, 'hello ble');

    assert.equal((await fs.mkdir('js/pexui/demo')).ok, true);
    assert.equal(dirs.has('js/pexui/demo'), true);

    assert.equal((await fs.rename('cfg/new.txt', 'cfg/moved.txt')).ok, true);
    assert.equal((await fs.readText('cfg/moved.txt')).text, 'hello ble');

    assert.equal((await fs.remove('cfg/moved.txt')).ok, true);
    assert.equal((await fs.readText('cfg/moved.txt')).status, 404);
    assert.equal(fs.tarUrl(''), null);
  } finally {
    fs.setFsBackend(null);
  }
});

test('fs.js setTargetHost switches apiUrl between HTTPS proxy and direct host', () => {
  fs.setTargetHost('192.168.1.205', { viaProxy: true });
  assert.equal(fs.apiUrl('/api/fs/cfg/bt.json'), '/api/target/192.168.1.205/api/fs/cfg/bt.json');
  fs.setTargetHost('192.168.1.205:8080', { viaProxy: false });
  assert.equal(fs.apiUrl('/api/fs/'), 'https://192.168.1.205:8080/api/fs/');
  fs.setTargetHost(null);
});

test('board_import rewrites BTGW core imports to @btgw/ and sibling board files/assets to blob URLs', async () => {
  assert.equal(normalizeRelPath('/js/pexui/demo/../demo/index.js'), 'js/pexui/demo/index.js');
  assert.equal(resolveRelPath('js/pexui/demo/index.js', '../../controls/kit.js'), 'js/controls/kit.js');

  const boardFiles = {
    'js/pexui/demo/index.js':
      "import { makeBtn } from '../../controls/kit.js';\nimport { helper } from './helper.js';\nexport const x = [makeBtn, helper];",
    'js/pexui/demo/helper.js':
      "export const helper = 42;",
    'js/pexui/demo/style.css':
      "body { background: url('./icon.png'); }",
  };
  const fakePack = { urls: { 'js/controls/kit.js': 'blob:core-kit' } };

  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  const revoked = [];
  let seq = 1;
  URL.createObjectURL = (b) => { const u = `blob:test-${seq++}`; blobs.set(u, b); return u; };
  URL.revokeObjectURL = (u) => { revoked.push(u); blobs.delete(u); };

  try {
    const entryUrl = await loadBoardModuleBlob('js/pexui/demo/index.js', {
      pack: fakePack,
      readTextFn: async (p) => (boardFiles[p] != null ? { ok: true, text: boardFiles[p] } : { ok: false, error: '404' }),
    });
    const entrySrc = await blobs.get(entryUrl).text();
    assert.match(entrySrc, /from 'blob:core-kit'/);
    assert.match(entrySrc, /from 'blob:test-1'/);

    fs.setTargetHost('192.168.1.205', { viaProxy: true });
    const cssUrl = await boardAssetUrl('js/pexui/demo/style.css', {
      readBlobFn: async (p) => {
        if (p === 'js/pexui/demo/style.css') return { ok: true, blob: new Blob([boardFiles[p]], { type: 'text/css' }) };
        if (p === 'js/pexui/demo/icon.png') return { ok: true, blob: new Blob([new Uint8Array([1, 2, 3])], { type: 'image/png' }) };
        return { ok: false, error: '404' };
      },
    });
    const cssText = await blobs.get(cssUrl).text();
    assert.match(cssText, /url\("blob:test-\d+"\)/);

    clearBoardModuleCache('js/pexui/demo');
    assert.ok(revoked.length >= 3);
  } finally {
    fs.setTargetHost(null);
    URL.createObjectURL = origCreate;
    URL.revokeObjectURL = origRevoke;
  }
});

test('lanUiTargets builds direct LAN links for Full boards and hosted WS links for Lite boards', () => {
  const loc = new URL('https://fw13-rocky.tail88a79.ts.net/');
  const full = lanUiTargets(
    { mode: 'sta', ip: '192.168.1.205' },
    { hostname: 'ESP32C6-a0f26277f390', assets: 1 },
    loc,
  );
  assert.equal(full.isLite, false);
  assert.equal(full.mdnsUrl, 'http://ESP32C6-a0f26277f390.local/');
  assert.equal(full.ipUrl, 'http://192.168.1.205/');
  assert.equal(full.primaryUrl, 'http://ESP32C6-a0f26277f390.local/');

  const lite = lanUiTargets(
    { mode: 'sta', ip: '192.168.1.205' },
    { hostname: 'ESP32C6-a0f26277f390', assets: 0 },
    loc,
  );
  assert.equal(lite.isLite, true);
  assert.equal(lite.primaryUrl, 'https://fw13-rocky.tail88a79.ts.net/?host=192.168.1.205');

  assert.equal(lanUiTargets({ mode: 'ap', ip: '0.0.0.0' }, {}, loc), null);
});

test('CBOR, inspectFirmwareBytes, and fsRows usable estimate sanity', () => {
  const sample = { name: '/lfs/a', off: 0, len: 5, data: new Uint8Array([1, 2, 3, 4, 5]) };
  assert.deepEqual(cborDecode(cborEncode(sample)), sample);
  const rows = fsRows({ size: 393216, used: 380928, free: 12288, block: 4096, blocks: 96 });
  assert.match(rows[1][1], /12\.0 KB/);
  assert.equal(rows[3][0], 'Usable (est.)');
  assert.match(rows[3][1], /4\.0 KB/);
  assert.equal(typeof new BTGWBluetooth().fsMkdir, 'function');
  assert.equal(inspectFirmwareBytes(new Uint8Array(10)).format, 'Raw / Legacy Signed Image');
});

test('uihost and extensions deregister all board-loaded windows on disconnect', async () => {
  const { startUiHost } = await import('../../js/uihost.js');
  const { loadExtensions, unloadExtensions } = await import('../../js/extensions.js');

  const handlers = new Map();
  const windows = new Map();
  const removed = [];
  let unregCalls = 0;
  const app = {
    windows,
    ws: {},
    log() {},
    addWindow(id) { windows.set(id, { id }); },
    removeWindow(id) { windows.delete(id); removed.push(id); },
  };
  const emit = async (topic, d) => {
    for (const fn of handlers.get(topic) || []) await fn(d);
  };

  const host = startUiHost(app, {
    clearOnClose: true,
    call: async () => ({ ui: [{ id: 'restomod', title: 'Restomod', entry: 'js/pexui/restomod/index.js' }] }),
    on(topic, fn) {
      if (!handlers.has(topic)) handlers.set(topic, new Set());
      handlers.get(topic).add(fn);
    },
    importModule: async () => ({
      register(a) { a.addWindow('restomod'); },
      unregister() { unregCalls++; },
    }),
  });

  await emit('_open', {});
  assert.equal(host.loaded.size, 1);
  assert.ok(windows.has('restomod'));

  await loadExtensions(app, {
    absent: async () => false,
    listDir: async () => ({ ok: true, files: [{ name: 'custom', dir: true }] }),
    importModule: async () => ({
      register(a) { a.addWindow('ext-custom'); },
      unregister() { unregCalls++; },
    }),
  });
  assert.ok(windows.has('ext-custom'));

  await emit('_close', {});
  unloadExtensions(app);
  assert.equal(host.loaded.size, 0);
  assert.equal(windows.size, 0);
  assert.equal(unregCalls, 2);
  assert.deepEqual(removed, ['restomod', 'ext-custom']);
});

test('BTGWBluetooth emits Negotiating BLE and Updating GATT cache statuses on connect and rediscover', async () => {
  const ble = new BTGWBluetooth();
  ble._discoverRetryDelayMs = 1;
  const stages = [];
  ble.onStatus = (stage, label) => stages.push([stage, label]);

  let nusTries = 0;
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
        nusTries++;
        if (nusTries === 1) throw new Error('cache refreshing');
        return fakeSvc;
      }
      throw new Error('no smp');
    },
  };
  const fakeDevice = {
    name: 'ESP32C6-test',
    addEventListener() {},
    removeEventListener() {},
    gatt: {
      connected: true,
      async connect() { return fakeServer; },
      disconnect() { this.connected = false; },
    },
  };

  await ble.connect(fakeDevice);
  assert.deepEqual(stages[0], ['connecting', 'Negotiating BLE…']);
  assert.ok(stages.some(([s, l]) => s === 'gatt' && l === 'Updating GATT cache…'));
  assert.deepEqual(stages.at(-1), ['connected', 'Connected (BLE)']);

  stages.length = 0;
  await ble.rediscoverServices(true);
  assert.deepEqual(stages[0], ['gatt', 'Updating GATT cache…']);
  assert.deepEqual(stages.at(-1), ['connected', 'Connected (BLE)']);
});

test('BLE fsDownloadWithMeta and fs.js decompress gzip-encoded downloads while keeping raw option', async () => {
  const plainText = '{"ssid":"MyWifi","auto":true}';
  const gzBlob = await gzipText(plainText);
  const gzBytes = new Uint8Array(await gzBlob.arrayBuffer());
  assert.equal(isGzipBytes(gzBytes), true);

  // Exercise BTGWBluetooth.fsDownloadWithMeta directly with a mocked SMP exchange.
  const ble = new BTGWBluetooth();
  ble.smpBufSize = 256;
  const splitAt = Math.min(12, gzBytes.length);
  ble.smpCall = async (op, group, id, payload) => {
    assert.equal(op, 0);
    assert.equal(group, 8);
    assert.equal(id, 0);
    assert.equal(payload.name, '/lfs/p/wifi.json.gz');
    if (payload.off === 0) {
      return { off: 0, len: gzBytes.length, enc: 'gzip', data: gzBytes.slice(0, splitAt) };
    }
    return { off: payload.off, data: gzBytes.slice(payload.off) };
  };

  const dl = await ble.fsDownloadWithMeta('p/wifi.json.gz');
  assert.equal(dl.encoding, 'gzip');
  assert.deepEqual(dl.bytes, gzBytes);

  // Exercise fs.js BLE backend: default reads decompress; raw:true keeps compressed bytes.
  fs.setFsBackend(fs.createBleFsBackend(ble));
  try {
    const unpacked = await fs.readFileStream('p/wifi.json.gz');
    assert.equal(unpacked.ok, true);
    assert.equal(unpacked.encoding, 'gzip');
    assert.equal(unpacked.decompressed, true);
    assert.equal(unpacked.total, gzBytes.length);
    assert.equal(new TextDecoder().decode(unpacked.bytes), plainText);

    const txt = await fs.readText('p/wifi.json.gz');
    assert.equal(txt.ok, true);
    assert.equal(txt.text, plainText);

    const blob = await fs.readBlob('p/wifi.json.gz');
    assert.equal(blob.ok, true);
    assert.equal(blob.blob.type, 'application/json');
    assert.equal(await blob.blob.text(), plainText);

    const raw = await fs.readFileStream('p/wifi.json.gz', { raw: true });
    assert.equal(raw.ok, true);
    assert.equal(raw.encoding, 'gzip');
    assert.equal(raw.decompressed, false);
    assert.deepEqual(raw.bytes, gzBytes);
  } finally {
    fs.setFsBackend(null);
  }
});

test('WS readChunks propagates encoding: "gzip" from fs.read offset 0 and decompresses cleanly', async () => {
  const plainText = 'hello over websocket gzip transport';
  const gzBytes = new Uint8Array(await (await gzipText(plainText)).arrayBuffer());
  const b64 = Buffer.from(gzBytes).toString('base64');

  const r = await readChunks(async (op, params) => {
    assert.equal(op, 'fs.read');
    assert.equal(params.path, 'p/note.txt.gz');
    return {
      size: gzBytes.length,
      offset: 0,
      eof: true,
      encoding: 'gzip',
      data: b64,
    };
  }, 'p/note.txt.gz');

  assert.equal(r.ok, true);
  assert.equal(r.encoding, 'gzip');
  assert.deepEqual(r.bytes, gzBytes);
  const out = await gunzipBytes(r.bytes);
  assert.equal(new TextDecoder().decode(out), plainText);
});

test('BTGWBluetooth._onSmpNotify ignores malformed/short/oversize notifications and recovers', async () => {
  const ble = new BTGWBluetooth();
  let resolved = null;
  ble._smpPending = {
    resolve: (f) => { resolved = f; },
    reject: () => {},
    timer: setTimeout(() => {}, 10000),
  };

  const emit = (arr) => {
    const u8 = new Uint8Array(arr);
    ble._onSmpNotify({ target: { value: new DataView(u8.buffer, u8.byteOffset, u8.byteLength) } });
  };

  // Short garbage (<8 bytes) and absurd length header (>4096) must be ignored cleanly
  emit([1, 2, 3]);
  emit([0x09, 0x00, 0xff, 0xff, 0x00, 0x08, 0x01, 0x00, 0xa0]);
  assert.equal(resolved, null);
  assert.equal(ble._smpRxLen, 0);

  // Subsequent valid 2-fragment SMP response must reassemble cleanly even if underlying buffer is mutated
  const body = cborEncode({ ok: true });
  const frame = new Uint8Array(8 + body.length);
  frame[0] = 0x09;
  frame[2] = (body.length >> 8) & 0xff;
  frame[3] = body.length & 0xff;
  frame[5] = 8;
  frame[6] = 42;
  frame.set(body, 8);

  const shared = new Uint8Array(frame.length);
  shared.set(frame.subarray(0, 8), 0);
  ble._onSmpNotify({ target: { value: new DataView(shared.buffer, 0, 8) } });
  shared.fill(0xee); // overwrite shared buffer before chunk 2 arrives!
  shared.set(frame.subarray(8), 0);
  ble._onSmpNotify({ target: { value: new DataView(shared.buffer, 0, frame.length - 8) } });

  assert.ok(resolved instanceof Uint8Array);
  assert.deepEqual(resolved, frame);
  clearTimeout(ble._smpPending?.timer);
});
