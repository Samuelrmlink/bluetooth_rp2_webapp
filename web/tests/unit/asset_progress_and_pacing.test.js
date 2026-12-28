import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('http://10.255.255.32/');

const {
  AssetProgressTracker,
  assetProgress,
  formatAssetProgress,
  shortAssetLabel,
} = await import('../../js/asset_progress.js');
const { gzipText } = await import('../../js/gz.js');
const { b64encode } = await import('../../js/xfer/link.js');
const {
  importBoardModule,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const { register: registerAdv, unregister: unregisterAdv } = await import(
  '../../../pex/modules/drivers/usb_meter/web_lite/adv/index.js'
);

function stubBlobUrls() {
  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  let seq = 1;
  URL.createObjectURL = (b) => {
    const u = `blob:ap-test-${seq++}`;
    blobs.set(u, b);
    return u;
  };
  URL.revokeObjectURL = (u) => { blobs.delete(u); };
  return {
    blobs,
    restore() {
      URL.createObjectURL = origCreate;
      URL.revokeObjectURL = origRevoke;
    },
  };
}

function makeMockWs(files, { transport = 'ws', onRead = null } = {}) {
  const listeners = new Map();
  const calls = [];
  return {
    transport,
    connected: true,
    calls,
    on(topic, fn) {
      if (!listeners.has(topic)) listeners.set(topic, new Set());
      listeners.get(topic).add(fn);
      return () => listeners.get(topic)?.delete(fn);
    },
    emit(evt, data) {
      for (const fn of listeners.get(evt) || []) fn(data);
      for (const fn of listeners.get('*') || []) fn({ evt, data });
    },
    async call(op, params = {}, node) {
      calls.push({ op, params, node });
      if (op === 'fs.read') {
        const p = String(params.path || '').replace(/^\/+/, '');
        const bytes = files.get(p);
        if (!bytes) {
          const e = new Error('not found');
          e.code = 'not_found';
          throw e;
        }
        onRead?.(p, params);
        const off = Number(params.offset) || 0;
        const len = Math.min(Number(params.len) || 480, bytes.length - off);
        const slice = bytes.subarray(off, off + Math.max(0, len));
        return {
          offset: off,
          size: bytes.length,
          n: slice.length,
          eof: off + slice.length >= bytes.length,
          data: b64encode(slice),
        };
      }
      const e = new Error(`unknown op ${op}`);
      e.code = 'unknown_op';
      throw e;
    },
  };
}

test('AssetProgressTracker & formatAssetProgress track single, multi-file, indeterminate, and cleanup on failure', () => {
  const tr = new AssetProgressTracker();
  const seen = [];
  const off = tr.onChange((snap) => seen.push(formatAssetProgress(snap)));

  assert.equal(shortAssetLabel('js/pexui/usb_meter/index.js.gz', 'btgw-fruitjam'), 'usb_meter/index.js [btgw-fruitjam]');
  assert.equal(shortAssetLabel('js/libs/tsgraph.js'), 'tsgraph.js');

  const h1 = tr.begin({ path: 'js/pexui/usb_meter/index.js', peer: 'btgw-fruitjam', transport: 'WS' });
  let f = formatAssetProgress(tr.summary());
  assert.equal(f.busy, true);
  assert.equal(f.indeterminate, true);
  assert.match(f.text, /usb_meter\/index\.js \[btgw-fruitjam\].*WS/);

  h1.update({ got: 36864, total: 73728, transport: 'WS' });
  f = formatAssetProgress(tr.summary());
  assert.equal(f.indeterminate, false);
  assert.equal(Math.round(f.frac * 100), 50);
  assert.match(f.text, /36\.0 KB \/ 72\.0 KB · WS/);

  const h2 = tr.begin({ path: 'js/libs/tsgraph.js', transport: 'HTTP Range' });
  h2.update({ got: 32768, total: 65536, transport: 'HTTP Range' });
  f = formatAssetProgress(tr.summary());
  assert.match(f.text, /1\/2/);

  h1.done();
  f = formatAssetProgress(tr.summary());
  assert.match(f.text, /2\/2/);
  assert.match(f.text, /tsgraph\.js/);

  h2.fail();
  f = formatAssetProgress(tr.summary());
  assert.equal(f.busy, false);
  assert.equal(tr.summary().active, 0);
  assert.ok(seen.length >= 5);
  off();
});

test('local board asset import respects preferHttpBulk: false (0 fetch calls, paced WS + top progress bar + live telemetry)', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  assetProgress.clear();

  const tsgraphBody = `export const LIB_TAG = "tsgraph-ws";\n// ${'x'.repeat(2400)}\n`;
  const meterBody = `import { LIB_TAG } from '../../libs/tsgraph.js';\nexport const OK = LIB_TAG;\n// ${'y'.repeat(1800)}\n`;
  const files = new Map([
    ['js/pexui/usb_meter/index.js.gz', new Uint8Array(await (await gzipText(meterBody)).arrayBuffer())],
    ['js/libs/tsgraph.js.gz', new Uint8Array(await (await gzipText(tsgraphBody)).arrayBuffer())],
  ]);

  let telemetryEmits = 0;
  const ws = makeMockWs(files, {
    transport: 'ws',
    onRead: () => {
      // Simulate live USB meter readout traffic while assets are streaming.
      telemetryEmits++;
      ws.emit('usb_meter.readout', { dev_id: 1, seq: telemetryEmits, values: [5000000, 1200000] });
    },
  });

  let fetchCalls = 0;
  const mockFetch = async () => { fetchCalls++; throw new Error('fetch must not be called when preferHttpBulk=false'); };

  const topEvents = [];
  const offTop = assetProgress.onChange((s) => topEvents.push(formatAssetProgress(s)));
  const inlineEvents = [];

  const app = {
    ws,
    prefs: { preferHttpBulk: false },
    hostedMode: false,
  };

  try {
    let importedUrl = '';
    const res = await importBoardModule('js/pexui/usb_meter/index.js', {
      app,
      fetchFn: mockFetch,
      onProgress: (ev) => inlineEvents.push(ev),
      importFn: async (u) => { importedUrl = u; return { imported: u }; },
    });

    assert.ok(res.imported.startsWith('blob:ap-test-'));
    assert.equal(fetchCalls, 0, 'must make 0 HTTP fetch() calls when preferHttpBulk is false');
    assert.ok(ws.calls.filter((c) => c.op === 'fs.read').length >= 4, 'streamed multi-chunk WS fs.read');
    assert.ok(telemetryEmits >= 2, 'live telemetry flowed alongside asset transfer');

    // Top toolbar progress saw both usb_meter/index.js and tsgraph.js, then hid cleanly
    assert.ok(topEvents.some((e) => e.busy && e.text.includes('usb_meter/index.js') && e.text.includes('WS')));
    assert.ok(topEvents.some((e) => e.busy && e.text.includes('tsgraph.js') && e.text.includes('WS')));
    assert.equal(assetProgress.summary().active, 0, 'top progress bar clears to idle');

    // Inline onProgress received both files
    assert.ok(inlineEvents.some((e) => e.path === 'js/pexui/usb_meter/index.js' && e.via === 'WS' && e.total > 0));
    assert.ok(inlineEvents.some((e) => e.path === 'js/libs/tsgraph.js' && e.via === 'WS' && e.total > 0));

    // Rewritten blob references the blob URL created for tsgraph.js
    const meterText = await stub.blobs.get(importedUrl).text();
    assert.match(meterText, /from\s*['"]blob:ap-test-\d+['"]/);
  } finally {
    offTop();
    clearBoardModuleCache();
    assetProgress.clear();
    stub.restore();
  }
});

test('local board asset import with preferHttpBulk: true uses bounded HTTP 206 Range slices and drives top progress bar', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  assetProgress.clear();

  const bodyBytes = new TextEncoder().encode(`export const MOD = "ranged";\n// ${'z'.repeat(40000)}\n`);
  const rangeHeaders = [];
  const mockFetch = async (url, init = {}) => {
    const rng = init?.headers?.Range || '';
    rangeHeaders.push({ url: String(url), range: rng });
    const m = /^bytes=(\d+)-(\d+)$/.exec(rng);
    assert.ok(m, `expected Range header, got: ${rng}`);
    const start = Number(m[1]);
    const end = Math.min(Number(m[2]), bodyBytes.length - 1);
    const slice = bodyBytes.subarray(start, end + 1);
    return {
      ok: true,
      status: 206,
      headers: {
        get(k) {
          if (k.toLowerCase() === 'content-range') return `bytes ${start}-${end}/${bodyBytes.length}`;
          if (k.toLowerCase() === 'content-length') return String(slice.length);
          return null;
        },
      },
      async arrayBuffer() { return slice.buffer.slice(slice.byteOffset, slice.byteOffset + slice.byteLength); },
    };
  };

  const ws = makeMockWs(new Map(), { transport: 'ws' });
  const topEvents = [];
  const offTop = assetProgress.onChange((s) => topEvents.push(formatAssetProgress(s)));
  const app = { ws, prefs: { preferHttpBulk: true }, hostedMode: false };

  try {
    await importBoardModule('js/pexui/bigmod/index.js', {
      app,
      fetchFn: mockFetch,
      importFn: async (u) => ({ u }),
    });
    assert.ok(rangeHeaders.length >= 2, `expected >= 2 bounded HTTP Range slices, got ${rangeHeaders.length}`);
    assert.equal(ws.calls.filter((c) => c.op === 'fs.read').length, 0, 'no WS fs.read needed when HTTP 206 succeeds');
    assert.ok(topEvents.some((e) => e.busy && e.text.includes('bigmod/index.js') && e.text.includes('HTTP Range')));
    assert.equal(assetProgress.summary().active, 0);
  } finally {
    offTop();
    clearBoardModuleCache();
    assetProgress.clear();
    stub.restore();
  }
});

test('USB Serial and BLE NUS asset loading never uses HTTP even when preferHttpBulk is true, and reports transport badges', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  assetProgress.clear();

  for (const transport of ['serial', 'ble']) {
    clearBoardModuleCache();
    assetProgress.clear();
    const expectedVia = transport === 'serial' ? 'Serial' : 'BLE';
    const tsHostBody = `export const HOST_LIB = "${transport}";\n`;
    const pexBody = `import { HOST_LIB } from '../../libs/tsgraph.js';\nexport const OUT = HOST_LIB;\n// ${'q'.repeat(1200)}\n`;

    const files = new Map([
      ['js/pexui/meter_x/index.js', new TextEncoder().encode(pexBody)],
    ]);
    const ws = makeMockWs(files, { transport });
    const fetchUrls = [];
    const mockFetch = async (url) => {
      fetchUrls.push(String(url));
      if (String(url).endsWith('/js/libs/tsgraph.js')) {
        const b = new TextEncoder().encode(tsHostBody);
        return {
          ok: true,
          status: 200,
          headers: { get: (k) => (k.toLowerCase() === 'content-length' ? String(b.length) : null) },
          async arrayBuffer() { return b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength); },
        };
      }
      throw new Error(`unexpected HTTP fetch on ${transport}: ${url}`);
    };

    const topEvents = [];
    const offTop = assetProgress.onChange((s) => topEvents.push(formatAssetProgress(s)));
    const app = {
      ws,
      prefs: { preferHttpBulk: true }, // must be ignored for board files on Serial/BLE!
      hostedMode: true,
    };

    try {
      await importBoardModule('js/pexui/meter_x/index.js', {
        app,
        hostedMode: true,
        fetchFn: mockFetch,
        hostBaseUrl: 'https://pc-host.local:8443/',
        importFn: async (u) => ({ u }),
      });
      // Board PEX UI used WS fs.read over Serial/BLE, NEVER /api/fs/...
      assert.equal(fetchUrls.some((u) => u.includes('/api/fs/')), false, `${transport} must never fetch /api/fs`);
      assert.ok(fetchUrls.some((u) => u.endsWith('/js/libs/tsgraph.js')), 'PC host served js/libs/tsgraph.js');
      assert.ok(topEvents.some((e) => e.busy && e.text.includes('meter_x/index.js') && e.text.includes(expectedVia)));
      assert.ok(topEvents.some((e) => e.busy && e.text.includes('tsgraph.js') && e.text.includes('Host')));
      assert.equal(assetProgress.summary().active, 0);
    } finally {
      offTop();
    }
  }

  clearBoardModuleCache();
  assetProgress.clear();
  stub.restore();
});

test('USB Meters (Adv) launcher forwards live asset progress to UI and opens usb_meter.graph', async () => {
  const statusUpdates = [];
  const btnUpdates = [];
  const shown = [];
  const fakeEl = {
    innerHTML: '',
    addEventListener() {},
    querySelector(sel) {
      if (sel === '[data-k=st]') return { set textContent(v) { statusUpdates.push(v); }, set className(_) {} };
      if (sel === '[data-k=lb]') return { set textContent(v) { btnUpdates.push(v); }, set disabled(_) {} };
      return null;
    },
  };

  let mountFn = null;
  const windows = new Map();
  const fakeApp = {
    windows,
    addWindow(id, meta, create) {
      if (id === 'usb_meter_adv') mountFn = create;
      windows.set(id, { id, meta });
    },
    removeWindow(id) { windows.delete(id); },
    window(id) { return windows.get(id) || null; },
    show(id) { shown.push(id); },
    async importBoardModule(entry, opts = {}) {
      assert.equal(entry, 'js/pexui/usb_meter/index.js');
      assert.equal(typeof opts.onProgress, 'function', 'adv launcher must pass onProgress');
      opts.onProgress({ label: 'usb_meter/index.js', got: 36864, total: 73728, via: 'WS' });
      opts.onProgress({ label: 'tsgraph.js', got: 65536, total: 65536, via: 'WS' });
      return {
        register(app) { app.addWindow('usb_meter.graph', { title: 'Meters Graph' }, () => ({})); },
        unregister(app) { app.removeWindow('usb_meter.graph'); },
      };
    },
  };

  registerAdv(fakeApp);
  const inst = mountFn(fakeEl);
  await inst.load();

  assert.ok(statusUpdates.some((s) => s.includes('usb_meter/index.js') && s.includes('36.0 KB / 72.0 KB') && s.includes('WS')));
  assert.ok(btnUpdates.some((b) => b.includes('50%')));
  assert.ok(statusUpdates.some((s) => s.includes('tsgraph.js') && s.includes('64.0 KB / 64.0 KB')));
  assert.deepEqual(shown, ['usb_meter.graph']);

  unregisterAdv(fakeApp);
});

test('wsfile readChunks adaptive pipelining reassembles out-of-order replies, slashes cwnd on busy, and keeps sd/ sequential', async () => {
  const { readChunks } = await import('../../js/xfer/wsfile.js');
  const payload = new Uint8Array(480 * 14 + 123);
  for (let i = 0; i < payload.length; i++) payload[i] = (i * 29 + (i >> 6)) & 0xff;

  let inflight = 0;
  let peakInflight = 0;
  let busyInjected = false;
  const call = async (op, params) => {
    inflight++;
    if (inflight > peakInflight) peakInflight = inflight;
    // Deliberately vary latency so replies arrive out-of-order!
    const delay = ((params.offset / 480) % 2 === 0) ? 12 : 3;
    await new Promise((r) => setTimeout(r, delay));
    inflight--;
    if (!busyInjected && params.offset === 480 * 4) {
      busyInjected = true;
      const e = new Error('telemetry has the link');
      e.code = 'busy';
      throw e;
    }
    const len = Math.min(params.len || 480, payload.length - params.offset);
    const slice = payload.subarray(params.offset, params.offset + len);
    return {
      offset: params.offset,
      size: payload.length,
      n: slice.length,
      eof: params.offset + slice.length >= payload.length,
      data: b64encode(slice),
    };
  };

  const res = await readChunks(call, 'js/libs/tsgraph.js.gz');
  assert.equal(res.ok, true);
  assert.equal(busyInjected, true);
  assert.ok(peakInflight >= 3, `expected pipelined inflight >= 3, got ${peakInflight}`);
  assert.deepEqual(res.bytes, payload, 'out-of-order + busy retry must reassemble byte-for-byte');

  // SD card paths stay strictly sequential (peakInflight === 1)
  let sdPeak = 0;
  let sdIn = 0;
  const sdCall = async (op, params) => {
    sdIn++;
    if (sdIn > sdPeak) sdPeak = sdIn;
    await new Promise((r) => setTimeout(r, 4));
    sdIn--;
    const len = Math.min(params.len || 480, payload.length - params.offset);
    const slice = payload.subarray(params.offset, params.offset + len);
    return {
      offset: params.offset,
      size: payload.length,
      n: slice.length,
      eof: params.offset + slice.length >= payload.length,
      data: b64encode(slice),
    };
  };
  const sdRes = await readChunks(sdCall, 'sd/test.bin');
  assert.equal(sdRes.ok, true);
  assert.equal(sdPeak, 1, 'sd/ paths must remain single-slot sequential');
  assert.deepEqual(sdRes.bytes, payload);
});

