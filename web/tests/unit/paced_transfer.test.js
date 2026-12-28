import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';

globalThis.location = new URL('http://btgw-test.local/');

const { TransferPacer, PACE_MODES } = await import('../../js/xfer/pacer.js');
const { b64encode } = await import('../../js/xfer/link.js');
const { readChunks } = await import('../../js/xfer/wsfile.js');
const {
  downloadBoardFile,
  startBoardDownload,
  parseContentRange,
  buildDownloadUrl,
} = await import('../../js/xfer/downloader.js');
const {
  EXPORT_FORMATS,
  exportBoardFile,
  createMemorySink,
  suggestedFilename,
} = await import('../../js/xfer/exporters.js');
const { readPrefs, writePrefs } = await import('../../js/prefs.js');
const { PeerHost } = await import('../../js/windows/peers.js');
const fs = await import('../../js/fs.js');

function sha256Hex(bytes) {
  return createHash('sha256').update(bytes).digest('hex');
}

function makePatternBytes(len) {
  const out = new Uint8Array(len);
  for (let i = 0; i < len; i++) {
    out[i] = (i * 31 + (i >> 8) * 17 + 7) & 0xff;
  }
  return out;
}

function createVirtualPacerClock() {
  let now = 0;
  const sleeps = [];
  return {
    get now() { return now; },
    sleeps,
    nowFn: () => now,
    advance(ms) { now += ms; },
    sleepFn: async (ms, signal) => {
      if (signal?.aborted) {
        const err = new Error('aborted');
        err.name = 'AbortError';
        throw err;
      }
      sleeps.push(ms);
      now += ms;
    },
  };
}

test('TransferPacer: gentle, balanced, and fast presets stay within +/-15% of target rate (slices & WS chunks)', async () => {
  for (const mode of ['gentle', 'balanced', 'fast']) {
    const targetBps = PACE_MODES[mode].maxBytesPerSec;

    // 1. HTTP Range slices
    const vc1 = createVirtualPacerClock();
    const p1 = new TransferPacer({ mode, now: vc1.nowFn, sleep: vc1.sleepFn });
    const sliceLen = p1.httpSliceBytes;
    const slices = 8;
    for (let i = 0; i < slices; i++) {
      await p1.beforeSlice();
      vc1.advance(15); // simulated 15ms network fetch
      await p1.afterSlice(sliceLen, 15);
    }
    const bps1 = (sliceLen * slices) / (vc1.now / 1000);
    assert.ok(
      bps1 >= targetBps * 0.85 && bps1 <= targetBps * 1.15,
      `${mode} slice rate ${Math.round(bps1)} B/s out of +/-15% around ${targetBps} B/s`,
    );

    // 2. Small 480 B WS fs.read chunks
    const vc2 = createVirtualPacerClock();
    const p2 = new TransferPacer({ mode, now: vc2.nowFn, sleep: vc2.sleepFn });
    const chunkLen = 480;
    const chunks = 80;
    for (let i = 0; i < chunks; i++) {
      await p2.beforeChunk();
      vc2.advance(1);
      await p2.afterChunk(chunkLen, 1, null, { isSlice: false });
    }
    const bps2 = (chunkLen * chunks) / (vc2.now / 1000);
    assert.ok(
      bps2 >= targetBps * 0.85 && bps2 <= targetBps * 1.15,
      `${mode} WS chunk rate ${Math.round(bps2)} B/s out of +/-15% around ${targetBps} B/s`,
    );
  }
});

test('TransferPacer: auto mode adapts down on live WS traffic & high RPC latency and ramps back up when quiet', async () => {
  const vc = createVirtualPacerClock();
  const pacer = new TransferPacer({ mode: 'auto', now: vc.nowFn, sleep: vc.sleepFn });

  assert.equal(pacer.effectiveCapBps, 96 * 1024);
  assert.equal(pacer.httpSliceBytes, 32768);

  // Attach to a fake WsApi and verify passive wildcard observation + RPC latency tracking
  const listeners = new Map();
  let origCalls = 0;
  const fakeWs = {
    on(topic, fn, opts) {
      assert.equal(opts?.passive, true, 'attachWs must subscribe passively so sys.sub is untouched');
      if (!listeners.has(topic)) listeners.set(topic, new Set());
      listeners.get(topic).add(fn);
      return () => listeners.get(topic)?.delete(fn);
    },
    async call(op) {
      origCalls++;
      vc.advance(op === 'sys.ping' ? 280 : 10);
      return { ok: true };
    },
  };
  const detach = pacer.attachWs(fakeWs);

  // Burst of live telemetry events should pull effectiveCapBps down to 24-32 KB/s & shrink slice to 16 KiB
  for (let i = 0; i < 6; i++) {
    for (const fn of listeners.get('*') || []) {
      fn({ evt: 'usb_meter.sample', data: { v: 5.01, a: 1.23, seq: i } });
    }
  }
  assert.ok(pacer.effectiveCapBps <= 32 * 1024, `expected <= 32KB/s under live telemetry, got ${pacer.effectiveCapBps}`);
  assert.equal(pacer.httpSliceBytes, 16384);
  assert.equal(pacer.stats().congested, true);

  // Elevated interactive WS RPC latency pulls cap down to 24 KB/s
  await fakeWs.call('sys.ping');
  assert.equal(origCalls, 1);
  assert.equal(pacer.effectiveCapBps, 24 * 1024);

  // Advance past congestion window and run quiet chunks -> cap smoothly ramps back up
  vc.advance(4000);
  const capBefore = pacer.effectiveCapBps;
  for (let i = 0; i < 12; i++) {
    await pacer.afterSlice(16384, 20);
  }
  assert.ok(pacer.effectiveCapBps > capBefore, 'cap should ramp back up once link is quiet');
  assert.ok(pacer.effectiveCapBps >= 96 * 1024, `expected recovery >= 96KB/s, got ${pacer.effectiveCapBps}`);

  detach();
  assert.equal(listeners.get('*').size, 0, 'detach removes wildcard listener cleanly');
});

test('TransferPacer: pause/resume and AbortSignal cleanup during pause and sleep', async () => {
  const pacer = new TransferPacer({ mode: 'gentle' });
  pacer.pause();
  assert.equal(pacer.paused, true);

  let resumed = false;
  const waitP = pacer.beforeChunk().then(() => { resumed = true; });
  await new Promise((r) => setTimeout(r, 15));
  assert.equal(resumed, false, 'beforeChunk must block while paused');

  pacer.resume();
  await waitP;
  assert.equal(resumed, true);
  assert.equal(pacer._resumeWaiters.size, 0);

  // Abort while paused rejects immediately and removes waiter
  pacer.pause();
  const ac1 = new AbortController();
  const pAbortedPause = pacer.beforeChunk(ac1.signal);
  assert.equal(pacer._resumeWaiters.size, 1);
  ac1.abort();
  await assert.rejects(pAbortedPause, (e) => e.name === 'AbortError');
  assert.equal(pacer._resumeWaiters.size, 0);
  pacer.resume();

  // Abort during inter-slice sleep rejects immediately without waiting full sleep
  const ac2 = new AbortController();
  const t0 = Date.now();
  const pAbortedSleep = pacer.afterSlice(32768, 0, ac2.signal);
  setTimeout(() => ac2.abort(), 15);
  await assert.rejects(pAbortedSleep, (e) => e.name === 'AbortError');
  assert.ok(Date.now() - t0 < 250, 'abort during sleep must cancel timer promptly');
});

test('downloadBoardFile with preferHttpBulk: false makes 0 fetch() calls, paces WS fs.read, and survives pause/resume', async () => {
  const origFetch = globalThis.fetch;
  let fetchCalls = 0;
  globalThis.fetch = async () => {
    fetchCalls++;
    throw new Error('fetch() must NOT be called when preferHttpBulk is false');
  };

  const payload = makePatternBytes(9876);
  const expectedHash = sha256Hex(payload);
  let reads = 0;
  let busyInjected = false;
  let pausedOnce = false;
  const progressEvents = [];

  const vc = createVirtualPacerClock();
  const pacer = new TransferPacer({ mode: 'balanced', now: vc.nowFn, sleep: vc.sleepFn });

  let ctrlRef = null;
  const fakeCall = async (op, params) => {
    assert.equal(op, 'fs.read');
    assert.equal(params.path, 'sd/logs/sample.bin');
    reads++;
    if (!busyInjected && reads === 3) {
      busyInjected = true;
      throw Object.assign(new Error('busy'), { code: 'busy' });
    }
    const off = params.offset;
    const len = Math.min(params.len, payload.length - off);
    const slice = payload.subarray(off, off + len);
    if (!pausedOnce && off > 3000 && ctrlRef) {
      pausedOnce = true;
      ctrlRef.pause();
      setTimeout(() => ctrlRef.resume(), 15);
    }
    return {
      offset: off,
      size: payload.length,
      n: slice.length,
      eof: off + slice.length >= payload.length,
      data: b64encode(slice),
    };
  };

  try {
    const res = await downloadBoardFile({
      path: 'sd/logs/sample.bin',
      app: { prefs: { preferHttpBulk: false }, ws: { transport: 'ws' } },
      call: fakeCall,
      pacer,
      onController: (c) => { ctrlRef = c; },
      onProgress: (p) => progressEvents.push(p),
    });

    assert.equal(fetchCalls, 0, 'zero HTTP fetch calls when preferHttpBulk is false');
    assert.equal(res.ok, true);
    assert.equal(res.via, 'WS');
    assert.equal(res.size, payload.length);
    assert.equal(sha256Hex(res.bytes), expectedHash);
    assert.equal(pausedOnce, true);
    assert.ok(progressEvents.length >= 10);
    assert.ok(progressEvents.every((p) => p.via === 'WS'));
  } finally {
    globalThis.fetch = origFetch;
  }
});

test('downloadBoardFile with preferHttpBulk: true uses bounded 206 Range slices, exact pause/resume, and 200 fallback', async () => {
  const payload = makePatternBytes(100 * 1024 + 321); // ~100.3 KiB
  const expectedHash = sha256Hex(payload);
  const rangesSeen = [];
  let pausedOnce = false;
  let ctrlRef = null;

  const vc = createVirtualPacerClock();
  const pacer = new TransferPacer({ mode: 'balanced', now: vc.nowFn, sleep: vc.sleepFn });

  const mockRangeFetch = async (url, opts) => {
    assert.equal(url, '/api/sd/files/captures/test.lmlg');
    const rangeHdr = opts?.headers?.Range || '';
    rangesSeen.push(rangeHdr);
    const m = /^bytes=(\d+)-(\d+)$/.exec(rangeHdr);
    assert.ok(m, `expected bounded Range header, got ${rangeHdr}`);
    const start = Number(m[1]);
    const end = Math.min(Number(m[2]), payload.length - 1);
    assert.ok(end - start + 1 <= 32768, `slice too large: ${end - start + 1}`);
    const slice = payload.subarray(start, end + 1);
    if (!pausedOnce && start > 0 && ctrlRef) {
      pausedOnce = true;
      ctrlRef.pause();
      setTimeout(() => ctrlRef.resume(), 15);
    }
    return {
      ok: true,
      status: 206,
      headers: new Headers({
        'Content-Range': `bytes ${start}-${end}/${payload.length}`,
        'Content-Length': String(slice.length),
      }),
      arrayBuffer: async () => slice.buffer.slice(slice.byteOffset, slice.byteOffset + slice.byteLength),
    };
  };

  // 1. Bounded 206 Range slicing with pause/resume
  const r206 = await downloadBoardFile({
    path: 'sd/captures/test.lmlg',
    app: { prefs: { preferHttpBulk: true }, ws: { transport: 'ws' } },
    fetchFn: mockRangeFetch,
    pacer,
    onController: (c) => { ctrlRef = c; },
  });
  assert.equal(r206.ok, true);
  assert.equal(r206.via, 'HTTP Range');
  assert.equal(r206.size, payload.length);
  assert.equal(sha256Hex(r206.bytes), expectedHash);
  assert.equal(pausedOnce, true);
  assert.equal(rangesSeen.length, 4, `expected 4 slices for ~100KiB at 32KiB/slice, got ${rangesSeen.length}`);

  // 2. Legacy 200 OK on small file (<= 64 KiB) succeeds directly via HTTP without WS
  const smallBytes = makePatternBytes(4096);
  let wsCalledSmall = false;
  const rSmall200 = await downloadBoardFile({
    path: 'cfg/net.json',
    preferHttpBulk: true,
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    call: async () => { wsCalledSmall = true; throw new Error('should not call WS'); },
    fetchFn: async () => ({
      ok: true,
      status: 200,
      headers: new Headers({ 'Content-Length': String(smallBytes.length) }),
      arrayBuffer: async () => smallBytes.buffer.slice(0),
    }),
  });
  assert.equal(rSmall200.ok, true);
  assert.equal(rSmall200.via, 'HTTP');
  assert.equal(wsCalledSmall, false);
  assert.equal(sha256Hex(rSmall200.bytes), sha256Hex(smallBytes));

  // 3. Legacy 200 OK on large file (> 64 KiB) cancels un-ranged body and falls back to paced WS fs.read
  const largeBytes = makePatternBytes(80 * 1024);
  let bodyCancelled = false;
  let wsFallbackReads = 0;
  const rLarge200 = await downloadBoardFile({
    path: 'pack.json.gz',
    preferHttpBulk: true,
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    fetchFn: async () => ({
      ok: true,
      status: 200,
      headers: new Headers({ 'Content-Length': String(largeBytes.length) }),
      body: {
        async cancel() { bodyCancelled = true; },
      },
      arrayBuffer: async () => { throw new Error('must not drain large 200 OK body'); },
    }),
    call: async (op, params) => {
      assert.equal(op, 'fs.read');
      wsFallbackReads++;
      const off = params.offset;
      const len = Math.min(params.len, largeBytes.length - off);
      const slice = largeBytes.subarray(off, off + len);
      return {
        offset: off,
        size: largeBytes.length,
        n: slice.length,
        eof: off + slice.length >= largeBytes.length,
        data: b64encode(slice),
      };
    },
  });
  assert.equal(bodyCancelled, true, 'un-ranged large 200 OK body must be cancelled immediately');
  assert.ok(wsFallbackReads > 10, 'must fall back to chunked WS fs.read');
  assert.equal(rLarge200.ok, true);
  assert.equal(rLarge200.via, 'WS');
  assert.equal(sha256Hex(rLarge200.bytes), sha256Hex(largeBytes));

  // 4. URL helpers and Content-Range parsing sanity
  assert.equal(buildDownloadUrl('sd/logs/a b.csv', { peer: 'btgw-fj', apiUrlFn: (u) => u }), '/api/peer/btgw-fj/api/sd/files/logs/a%20b.csv');
  assert.deepEqual(parseContentRange('bytes 0-32767/102400'), { start: 0, end: 32767, total: 102400 });
  assert.deepEqual(parseContentRange('bytes */0'), { start: null, end: null, total: 0 });
});

test('preferHttpBulk persists in prefs.js, gates PeerSession._canUseHttpProxy(), and WS FS falls back only on unknown_op', async () => {
  const origStorage = globalThis.localStorage;
  const store = new Map();
  globalThis.localStorage = {
    getItem: (k) => (store.has(k) ? store.get(k) : null),
    setItem: (k, v) => store.set(k, String(v)),
    removeItem: (k) => store.delete(k),
  };

  try {
    // Default is false
    assert.equal(readPrefs().preferHttpBulk, false);

    // Non-boolean garbage coerces back to false
    store.set('btgw.prefs', JSON.stringify({ preferHttpBulk: 'yes' }));
    assert.equal(readPrefs().preferHttpBulk, false);

    // Persisting true survives reload
    writePrefs({ preferHttpBulk: true });
    assert.equal(readPrefs().preferHttpBulk, true);
    writePrefs({ preferHttpBulk: false });
    assert.equal(readPrefs().preferHttpBulk, false);

    // PeerSession._canUseHttpProxy() respects app.prefs.preferHttpBulk
    fs.setFsBackend(null);
    fs.setTargetHost(null);
    const origWindow = globalThis.window;
    globalThis.window = {};
    const fakeWs = {
      connected: true,
      transport: 'ws',
      on: () => () => {},
      off: () => {},
      call: async (op) => (op === 'mdns.peers' ? { enabled: true, peers: [{ name: 'peer-a', ip: '192.168.1.50', port: 80 }] } : {}),
      scope: () => ({
        connected: true, transport: 'ws', park() {}, unpark() {}, close() {},
        on: () => () => {}, off: () => {}, call: async () => ({}),
      }),
    };
    const fakeApp = {
      ws: fakeWs,
      prefs: { preferHttpBulk: false },
      hostedMode: false,
      bleLink: null,
      serialLink: null,
      windows: new Map(),
      peersChanged() {},
      log() {},
      addWindow() { return {}; },
      removeWindow() {},
    };
    const host = new PeerHost(fakeApp);
    try {
      for (let i = 0; i < 30 && !host.sessionFor('peer-a'); i++) {
        await new Promise((r) => setTimeout(r, 10));
      }
      const sess = host.sessionFor('peer-a');
      assert.ok(sess);
      assert.equal(sess._canUseHttpProxy(), false, 'HTTP proxy disabled when preferHttpBulk is false');
      assert.equal(host._usePeerBridge(), true, 'Peer Editor iframe reuses parent WS when preferHttpBulk is false');

      fakeApp.prefs.preferHttpBulk = true;
      assert.equal(sess._canUseHttpProxy(), true, 'HTTP proxy enabled when preferHttpBulk is true');
      assert.equal(host._usePeerBridge(), false);
    } finally {
      host._stop();
      host._dropAll();
      if (origWindow === undefined) delete globalThis.window;
      else globalThis.window = origWindow;
    }

    // createWsFsBackend with createHttpFsFallback() falls back ONLY on unknown_op and allows installPex on WS
    const origFetch = globalThis.fetch;
    const httpHits = [];
    globalThis.fetch = async (url, opts) => {
      httpHits.push({ method: opts?.method || 'GET', url: String(url) });
      if (String(url).includes('/api/pex/install')) {
        return { ok: true, status: 200, json: async () => ({ ok: true, installed: true }) };
      }
      return { ok: true, status: 200, json: async () => ({ ok: true, files: [{ name: 'a.lua', size: 10 }] }) };
    };
    try {
      const legacyWs = {
        call: async (op) => {
          if (op === 'fs.list') throw Object.assign(new Error('unknown op'), { code: 'unknown_op' });
          throw Object.assign(new Error('not found'), { code: 'not_found' });
        },
      };
      const be = fs.createWsFsBackend(legacyWs, { transport: 'ws', fallback: fs.createHttpFsFallback() });
      fs.setFsBackend(be);
      assert.equal(fs.isBleFs(), true);
      assert.equal(fs.isWsFs(), true);

      const listRes = await fs.list('');
      assert.equal(listRes.ok, true);
      assert.equal(listRes.files[0].name, 'a.lua');
      assert.ok(httpHits.some((h) => h.url === '/api/fs/'));

      const pexRes = await fs.installPex(new Uint8Array([1, 2, 3]));
      assert.equal(pexRes.ok, true);
      assert.ok(httpHits.some((h) => h.method === 'POST' && h.url === '/api/pex/install'));
    } finally {
      fs.setFsBackend(null);
      globalThis.fetch = origFetch;
    }
  } finally {
    if (origStorage === undefined) delete globalThis.localStorage;
    else globalThis.localStorage = origStorage;
  }
});

test('exporters: raw, gzip (round-trip via DecompressionStream), csv, ndjson, json, and tsgraph formats', async () => {
  const vc = createVirtualPacerClock();
  const makeWsCallForBytes = (bytes) => async (op, params) => {
    assert.equal(op, 'fs.read');
    const off = params.offset;
    const len = Math.min(params.len, bytes.length - off);
    const slice = bytes.subarray(off, off + len);
    return {
      offset: off,
      size: bytes.length,
      n: slice.length,
      eof: off + slice.length >= bytes.length,
      data: b64encode(slice),
    };
  };

  assert.deepEqual(Object.keys(EXPORT_FORMATS).sort(), ['csv', 'gzip', 'json', 'ndjson', 'raw', 'tsgraph']);
  assert.equal(suggestedFilename('sd/logs/run.json', 'gzip'), 'run.json.gz');
  assert.equal(suggestedFilename('sd/logs/run.json', 'tsgraph'), 'run.tsgraph.json');

  // 1. Raw binary
  const rawSrc = makePatternBytes(2500);
  const rawSink = createMemorySink();
  const rRaw = await exportBoardFile({
    path: 'sd/bin/sample.bin',
    format: 'raw',
    preferHttpBulk: false,
    call: makeWsCallForBytes(rawSrc),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: rawSink,
  });
  assert.equal(rRaw.ok, true);
  assert.equal(sha256Hex(rRaw.bytes), sha256Hex(rawSrc));

  // 2. Gzip round-trip via native DecompressionStream
  const gzSink = createMemorySink('application/gzip');
  const rGz = await exportBoardFile({
    path: 'sd/bin/sample.bin',
    format: 'gzip',
    preferHttpBulk: false,
    call: makeWsCallForBytes(rawSrc),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: gzSink,
  });
  assert.equal(rGz.ok, true);
  assert.equal(rGz.bytes[0], 0x1f);
  assert.equal(rGz.bytes[1], 0x8b);
  const decompStream = new Blob([rGz.bytes]).stream().pipeThrough(new DecompressionStream('gzip'));
  const roundTripped = new Uint8Array(await new Response(decompStream).arrayBuffer());
  assert.equal(sha256Hex(roundTripped), sha256Hex(rawSrc));

  // 3. CSV from JSON array
  const tsJson = JSON.stringify([
    { t: 0, volts: 5.01, amps: 1.2 },
    { t: 1, volts: 5.02, amps: 1.25 },
    { t: 2, volts: 4.99, amps: 1.3 },
  ]);
  const tsJsonBytes = new TextEncoder().encode(tsJson);
  const csvSink = createMemorySink('text/csv');
  const rCsv = await exportBoardFile({
    path: 'sd/logs/meter.json',
    format: 'csv',
    preferHttpBulk: false,
    call: makeWsCallForBytes(tsJsonBytes),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: csvSink,
  });
  assert.equal(rCsv.ok, true);
  const csvText = new TextDecoder().decode(rCsv.bytes);
  assert.equal(csvText.trim(), 't,volts,amps\n0,5.01,1.2\n1,5.02,1.25\n2,4.99,1.3');

  // 3b. CSV binary hex-dump fallback
  const binCsvSink = createMemorySink('text/csv');
  const binSample = new Uint8Array([0x00, 0x01, 0x41, 0x42, 0xff]);
  const rBinCsv = await exportBoardFile({
    path: 'sd/raw.bin',
    format: 'csv',
    preferHttpBulk: false,
    call: makeWsCallForBytes(binSample),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: binCsvSink,
  });
  assert.equal(rBinCsv.ok, true);
  const binCsvText = new TextDecoder().decode(rBinCsv.bytes);
  assert.match(binCsvText, /^offset,hex,ascii\n0,00 01 41 42 ff,\.\.AB\./);

  // 4. NDJSON from JSON array
  const ndSink = createMemorySink('application/x-ndjson');
  const rNd = await exportBoardFile({
    path: 'sd/logs/meter.json',
    format: 'ndjson',
    preferHttpBulk: false,
    call: makeWsCallForBytes(tsJsonBytes),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: ndSink,
  });
  assert.equal(rNd.ok, true);
  const ndLines = new TextDecoder().decode(rNd.bytes).trim().split('\n').map((l) => JSON.parse(l));
  assert.equal(ndLines.length, 3);
  assert.equal(ndLines[1].volts, 5.02);

  // 5. JSON bundle
  const jsonSink = createMemorySink('application/json');
  const rJson = await exportBoardFile({
    path: 'sd/logs/meter.json',
    format: 'json',
    preferHttpBulk: false,
    call: makeWsCallForBytes(tsJsonBytes),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: jsonSink,
  });
  assert.equal(rJson.ok, true);
  const parsedBundle = JSON.parse(new TextDecoder().decode(rJson.bytes));
  assert.equal(parsedBundle.path, 'sd/logs/meter.json');
  assert.equal(parsedBundle.bytes, tsJsonBytes.length);
  assert.equal(parsedBundle.data.length, 3);
  assert.ok(parsedBundle.exportedAt);

  // 6. tsgraph offline bundle from CSV
  const csvBytes = new TextEncoder().encode(csvText);
  const tgSink = createMemorySink('application/json');
  const rTg = await exportBoardFile({
    path: 'sd/logs/meter.csv',
    format: 'tsgraph',
    preferHttpBulk: false,
    call: makeWsCallForBytes(csvBytes),
    pacer: new TransferPacer({ mode: 'fast', now: vc.nowFn, sleep: vc.sleepFn }),
    sink: tgSink,
  });
  assert.equal(rTg.ok, true);
  const tg = JSON.parse(new TextDecoder().decode(rTg.bytes));
  assert.equal(tg.format, 'tsgraph-capture');
  assert.equal(tg.version, 1);
  assert.equal(tg.timeKey, 't');
  assert.equal(tg.series.length, 2);
  assert.deepEqual(tg.series[0], { name: 'volts', unit: '', t: [0, 1, 2], v: [5.01, 5.02, 4.99] });
  assert.deepEqual(tg.series[1], { name: 'amps', unit: '', t: [0, 1, 2], v: [1.2, 1.25, 1.3] });
});

test('wsfile: readChunks supports optional pacer without altering default unpaced behavior', async () => {
  const data = makePatternBytes(1500);
  const vc = createVirtualPacerClock();
  const pacer = new TransferPacer({ mode: 'gentle', now: vc.nowFn, sleep: vc.sleepFn });
  const r = await readChunks(async (op, params) => {
    assert.equal(op, 'fs.read');
    const slice = data.subarray(params.offset, Math.min(data.length, params.offset + params.len));
    return {
      offset: params.offset,
      size: data.length,
      n: slice.length,
      eof: params.offset + slice.length >= data.length,
      data: b64encode(slice),
    };
  }, 'a.bin', { pacer });
  assert.equal(r.ok, true);
  assert.equal(sha256Hex(r.bytes), sha256Hex(data));
  assert.ok(vc.sleeps.length >= 1, 'pacer slept between chunks');
});
