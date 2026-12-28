import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('https://pc-host.local:8443/');

const { WsApi } = await import('../../js/wsapi.js');
const { BTGWSerial } = await import('../../js/serial_link.js');
const { BTGWBluetooth } = await import('../../js/ble_link.js');
const { gzipText } = await import('../../js/gz.js');
const {
  loadBoardModuleBlob,
  importBoardModule,
  clearBoardModuleCache,
} = await import('../../js/board_import.js');
const {
  queryAllWindows,
  startWindowBackend,
  describeTransportStatus,
  wireMissingTileProgress,
} = await import('../../js/winquery.js');

const enc = new TextEncoder();

// Minimal DOM shim for testing wireMissingTileProgress (_wireMissingTile)
function createMockDom() {
  class MockEl {
    constructor(tag) {
      this.tagName = tag.toUpperCase();
      this.className = '';
      this.textContent = '';
      this.type = '';
      this.disabled = false;
      this.children = [];
      this.parentNode = null;
      this._attrs = new Map();
      this._listeners = new Map();
    }
    get isConnected() {
      let cur = this;
      while (cur) {
        if (cur._rootConnected) return true;
        cur = cur.parentNode;
      }
      return false;
    }
    appendChild(child) {
      child.parentNode = this;
      this.children.push(child);
      return child;
    }
    append(...nodes) {
      for (const n of nodes) this.appendChild(n);
    }
    setAttribute(k, v) { this._attrs.set(k, String(v)); }
    getAttribute(k) { return this._attrs.has(k) ? this._attrs.get(k) : null; }
    removeAttribute(k) { this._attrs.delete(k); }
    addEventListener(type, fn) {
      if (!this._listeners.has(type)) this._listeners.set(type, new Set());
      this._listeners.get(type).add(fn);
    }
    click() {
      for (const fn of this._listeners.get('click') || []) fn();
    }
    querySelector(sel) {
      const cls = sel.startsWith('.') ? sel.slice(1) : null;
      for (const c of this.children) {
        const classes = String(c.className || '').split(/\s+/);
        if (cls ? classes.includes(cls) : c.tagName === sel.toUpperCase()) return c;
        const deep = c.querySelector(sel);
        if (deep) return deep;
      }
      return null;
    }
    querySelectorAll(sel) {
      const out = [];
      const cls = sel.startsWith('.') ? sel.slice(1) : null;
      const walk = (node) => {
        for (const c of node.children) {
          const classes = String(c.className || '').split(/\s+/);
          if (cls ? classes.includes(cls) : c.tagName === sel.toUpperCase()) out.push(c);
          walk(c);
        }
      };
      walk(this);
      return out;
    }
  }
  const origDoc = globalThis.document;
  globalThis.document = {
    createElement: (tag) => new MockEl(tag),
    querySelector: () => null,
  };
  return {
    MockEl,
    makePlaceholder() {
      const ph = new MockEl('div');
      ph._rootConnected = true;
      return ph;
    },
    restore() {
      globalThis.document = origDoc;
    },
  };
}

function stubBlobUrls() {
  const origCreate = URL.createObjectURL;
  const origRevoke = URL.revokeObjectURL;
  const blobs = new Map();
  let seq = 1;
  URL.createObjectURL = (b) => {
    const u = `blob:pc-serial-ble-${seq++}`;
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

function makeLargeWindowCatalog() {
  const mods = [
    ['usb_meter_km003c', 'KM003C USB-C Meter — Live µA/°C', 'km003c', true, 'running', false],
    ['anker_a1761', 'SOLIX C1000 — 1056 Wh', 'anker', false, 'installed', true],
    ['anker_a2687', 'Anker 250W Prime Charger', 'anker', false, 'installed', true],
    ['anker_pair', 'Anker Pairing', 'anker', false, 'installed', true],
    ['swd_rtt', 'SWD RTT Console', 'swd_efr32mg21', false, 'installed', true],
    ['mcu_commander', 'MCU Commander', 'swd_efr32mg21', false, 'installed', true],
    ['rm_mode', 'RM Mode Controller', 'rm_mode', false, 'loaded', true],
    ['pinecil_v2', 'Pinecil V2 — 320°C', 'pinecil', false, 'missing', false],
    ['ws2812_fx', 'WS2812 Effects', 'ws2812', false, 'installed', true],
    ['ina228_mon', 'INA228 Power Monitor', 'ina228', false, 'installed', true],
    ['can_sniffer', 'CAN Bus Sniffer', 'can_bus', false, 'missing', false],
    ['ble_hid_kbd', 'BLE HID Keyboard', 'ble_hid', false, 'installed', true],
  ];
  return mods.map(([id, title, module, registered, backend, can_start]) => ({
    id,
    title,
    entry: `js/pexui/${id}/index.js`,
    module,
    registered,
    ui_present: true,
    backend,
    can_start,
  }));
}

async function flushMicrotasks(n = 8) {
  for (let i = 0; i < n; i++) await Promise.resolve();
  await new Promise((r) => setTimeout(r, 10));
}

test('USB Serial (BTGWSerial + WsApi): large 12-window ui.query, startWindowBackend, PEX events, and slow-transport defaults', async () => {
  const catalog = makeLargeWindowCatalog();
  let ankerState = 'installed';
  const rxChunks = [];
  let rxResolve = null;

  const pushBoardBytes = (text) => {
    const bytes = enc.encode(text);
    // Split into 64-byte USB CDC packets to exercise line reassembly
    for (let off = 0; off < bytes.length; off += 64) {
      rxChunks.push(bytes.subarray(off, Math.min(bytes.length, off + 64)));
    }
    if (rxResolve) {
      const r = rxResolve;
      rxResolve = null;
      r();
    }
  };

  let closed = false;
  const sentOps = [];
  const fakePort = {
    getInfo: () => ({ usbVendorId: 0x303a, usbProductId: 0x1001 }),
    async open() {},
    async setSignals() {},
    async close() { closed = true; },
    addEventListener() {},
    removeEventListener() {},
    readable: {
      getReader() {
        return {
          async read() {
            while (!rxChunks.length && !closed) {
              await new Promise((r) => { rxResolve = r; });
            }
            if (closed && !rxChunks.length) return { value: undefined, done: true };
            return { value: rxChunks.shift(), done: false };
          },
          async cancel() {
            closed = true;
            if (rxResolve) { const r = rxResolve; rxResolve = null; r(); }
          },
          releaseLock() {},
        };
      },
    },
    writable: {
      getWriter() {
        return {
          async write(bytes) {
            const line = new TextDecoder().decode(bytes).trim();
            const req = JSON.parse(line);
            sentOps.push(req);
            if (req.op === 'ui.query') {
              const filtered = req.params?.id
                ? catalog.filter((w) => w.id === req.params.id)
                : catalog;
              const updated = filtered.map((w) => (
                w.module === 'anker'
                  ? { ...w, backend: ankerState, registered: ankerState === 'running', can_start: ankerState !== 'running' }
                  : w
              ));
              const reply = JSON.stringify({ id: req.id, ok: true, result: { windows: updated } });
              assert.ok(reply.length > 1500 || !!req.params?.id, `expected large reply (${reply.length} B)`);
              pushBoardBytes(`${reply}\n`);
            } else if (req.op === 'pex.load') {
              if (req.params?.name === 'anker') ankerState = 'loaded';
              pushBoardBytes(JSON.stringify({ id: req.id, ok: true, result: { loaded: true } }) + '\n');
            } else if (req.op === 'pex.start') {
              if (req.params?.name === 'anker') ankerState = 'running';
              pushBoardBytes(JSON.stringify({ id: req.id, ok: true, result: { running: true } }) + '\n');
            } else {
              pushBoardBytes(JSON.stringify({ id: req.id, ok: true, result: {} }) + '\n');
            }
          },
          releaseLock() {},
        };
      },
    },
  };

  const serial = new BTGWSerial();
  await serial.connect({ baudRate: 115200, port: fakePort });
  const ws = new WsApi('');
  ws.attachSerial(serial);
  assert.equal(ws.transport, 'serial');
  assert.equal(ws.connected, true);

  let peerQueried = 0;
  let synced = 0;
  const app = {
    ws,
    serialLink: serial,
    windows: new Map(),
    pexUi: { async sync() { synced++; } },
    peers: { peers: new Map() },
  };

  // Query all 12 windows (~2.2 KB JSON) over USB Serial
  const q = await queryAllWindows(app, { includeStopped: true, includeBuiltin: false });
  assert.deepEqual(q.boardsQueried, ['local']);
  assert.equal(q.windows.length, 12);
  assert.equal(q.windows.find((w) => w.id === 'usb_meter_km003c').backend, 'running');
  assert.equal(q.windows.find((w) => w.id === 'anker_a1761').backend, 'installed');
  assert.equal(q.windows.find((w) => w.id === 'anker_a1761').canStart, true);
  assert.equal(peerQueried, 0);

  // Start stopped PEX module over USB Serial
  const started = await startWindowBackend(app, 'anker_a1761');
  assert.equal(started.ok, true);
  assert.equal(started.started, true);
  assert.equal(started.module, 'anker');
  assert.equal(ankerState, 'running');
  assert.equal(synced, 1);

  // Verify all async PEX event topics route cleanly over USB Serial
  const gotEvents = [];
  for (const topic of ['ui.added', 'ui.removed', 'ui.reload', 'pex.changed', 'usb_meter.sample', 'anker.telemetry']) {
    ws.on(topic, (d) => gotEvents.push([topic, d]));
  }
  pushBoardBytes(
    JSON.stringify({ evt: 'ui.added', data: { id: 'anker_a1761', entry: 'js/pexui/anker_a1761/index.js' } }) + '\n' +
    JSON.stringify({ evt: 'ui.reload', data: { path: 'js/pexui/anker_a1761/index.js' } }) + '\n' +
    JSON.stringify({ evt: 'ui.removed', data: { id: 'anker_a1761' } }) + '\n' +
    JSON.stringify({ evt: 'pex.changed', data: { name: 'anker', state: 'running' } }) + '\n' +
    JSON.stringify({ evt: 'usb_meter.sample', data: { vbus_mv: 5021, ibus_ma: 410 } }) + '\n' +
    JSON.stringify({ evt: 'anker.telemetry', data: { soc: 88, temp_c: 29.5 } }) + '\n',
  );
  await flushMicrotasks();
  assert.deepEqual(gotEvents.map((e) => e[0]), [
    'ui.added', 'ui.reload', 'ui.removed', 'pex.changed', 'usb_meter.sample', 'anker.telemetry',
  ]);

  ws.detachSerial();
  await serial.disconnect();
});

test('BLE NUS (BTGWBluetooth + WsApi): 20-byte MTU chunked UTF-8 reassembly, large ui.query, startWindowBackend, and PEX events', async () => {
  const catalog = makeLargeWindowCatalog();
  let kmState = 'installed';

  const ble = new BTGWBluetooth();
  // Wire mock connected BLE NUS device directly to test _onNusNotify chunk reassembly + sendLine
  ble.device = { name: 'BTGW-C5', gatt: { connected: true, disconnect() { this.connected = false; ble._handleDisconnect(); } } };
  ble.hasNus = true;
  ble.hasSmp = true;
  ble.bleWriteChunk = 20;

  const emitNusBytes = (text, mtuChunk = 20) => {
    const raw = enc.encode(text);
    for (let off = 0; off < raw.length; off += mtuChunk) {
      const slice = raw.slice(off, Math.min(raw.length, off + mtuChunk));
      ble._onNusNotify({ target: { value: new DataView(slice.buffer, slice.byteOffset, slice.byteLength) } });
    }
  };

  let rxAccum = '';
  ble.nusRx = {
    async writeValueWithResponse(slice) {
      rxAccum += new TextDecoder().decode(slice);
      let idx;
      while ((idx = rxAccum.indexOf('\n')) >= 0) {
        const line = rxAccum.slice(0, idx);
        rxAccum = rxAccum.slice(idx + 1);
        const req = JSON.parse(line);
        if (req.op === 'ui.query') {
          const rows = (req.params?.id ? catalog.filter((w) => w.id === req.params.id) : catalog).map((w) => (
            w.module === 'km003c'
              ? { ...w, backend: kmState, registered: kmState === 'running', can_start: kmState !== 'running' }
              : w
          ));
          const json = JSON.stringify({ id: req.id, ok: true, result: { windows: rows } }) + '\n';
          // Deliberately use 19-byte chunks so multi-byte UTF-8 (µ, °, —) splits across notifications
          setTimeout(() => emitNusBytes(json, 19), 0);
        } else if (req.op === 'pex.load') {
          if (req.params?.name === 'km003c') kmState = 'loaded';
          setTimeout(() => emitNusBytes(JSON.stringify({ id: req.id, ok: true, result: {} }) + '\n', 20), 0);
        } else if (req.op === 'pex.start') {
          if (req.params?.name === 'km003c') kmState = 'running';
          setTimeout(() => emitNusBytes(JSON.stringify({ id: req.id, ok: true, result: {} }) + '\n', 20), 0);
        } else {
          setTimeout(() => emitNusBytes(JSON.stringify({ id: req.id, ok: true, result: {} }) + '\n', 20), 0);
        }
      }
    },
  };

  const ws = new WsApi('');
  ws.attachBle(ble);
  assert.equal(ws.transport, 'ble');
  assert.equal(ws.connected, true);

  let synced = 0;
  const app = {
    ws,
    bleLink: ble,
    windows: new Map(),
    pexUi: { async sync() { synced++; } },
    peers: { peers: new Map() },
  };

  // Large 12-window reply with UTF-8 split across 19-byte BLE MTU chunks
  const q = await queryAllWindows(app, { includeStopped: true, includeBuiltin: false });
  assert.equal(q.windows.length, 12);
  const km = q.windows.find((w) => w.id === 'usb_meter_km003c');
  assert.equal(km.title, 'KM003C USB-C Meter — Live µA/°C');
  assert.equal(km.backend, 'installed');
  assert.equal(km.canStart, true);

  // Start km003c over BLE NUS
  const st = await startWindowBackend(app, 'usb_meter_km003c');
  assert.equal(st.ok, true);
  assert.equal(st.started, true);
  assert.equal(kmState, 'running');
  assert.equal(synced, 1);

  // Async PEX events over fragmented BLE NUS notifications
  const evts = [];
  ws.on('usb_meter.sample', (d) => evts.push(['usb_meter.sample', d]));
  ws.on('anker.telemetry', (d) => evts.push(['anker.telemetry', d]));
  emitNusBytes(
    JSON.stringify({ evt: 'usb_meter.sample', data: { label: '5.0V · 120µA · 28°C' } }) + '\n' +
    JSON.stringify({ evt: 'anker.telemetry', data: { name: 'SOLIX — C1000', watts: 145 } }) + '\n',
    17,
  );
  assert.equal(evts.length, 2);
  assert.equal(evts[0][1].label, '5.0V · 120µA · 28°C');
  assert.equal(evts[1][1].name, 'SOLIX — C1000');

  ws.detachBle();
});

test('BLE SMP-only (hasNus: false): queryAllWindows and startWindowBackend report unavailable immediately without timing out', async () => {
  const bleSmpOnly = {
    connected: true,
    hasNus: false,
    hasSmp: true,
    onLine: null,
    onDisconnect: null,
    disconnect() { this.connected = false; },
  };
  const ws = new WsApi('');
  ws.attachBle(bleSmpOnly);
  assert.equal(ws.transport, 'ble');
  assert.equal(ws.connected, false);

  const app = {
    ws,
    bleLink: bleSmpOnly,
    hostedMode: true,
    windows: new Map(),
  };

  const t0 = Date.now();
  const q = await queryAllWindows(app, { id: 'usb_meter_km003c', includeBuiltin: false });
  const elapsed = Date.now() - t0;
  assert.ok(elapsed < 500, `BLE SMP-only query should not hang (took ${elapsed}ms)`);
  assert.equal(q.transportError, 'ble_smp_only');
  assert.match(q.transportMessage, /SMP only/i);
  assert.equal(q.windows.length, 1);
  assert.equal(q.windows[0].backend, 'unavailable');
  assert.equal(q.windows[0].canStart, false);

  const st = await startWindowBackend(app, 'usb_meter_km003c');
  assert.equal(st.ok, false);
  assert.equal(st.error, 'ble_smp_only');
});

test('board_import in hostedMode over Serial/BLE loads js/libs/tsgraph.js from PC host first and js/pexui/* from board fs.read', async () => {
  const stub = stubBlobUrls();
  clearBoardModuleCache();
  const hostFetches = [];
  const boardReads = [];

  const tsgraphSrc = 'export const TSGRAPH_FROM = "pc-host";\n';
  const tsgraphGzBuf = await (await gzipText(tsgraphSrc)).arrayBuffer();
  const pexUiSrc = "import { TSGRAPH_FROM } from '../../libs/tsgraph.js';\nexport const loaded = TSGRAPH_FROM;\n";

  const mockFetch = async (url) => {
    hostFetches.push(String(url));
    if (String(url).endsWith('/js/libs/tsgraph.js')) {
      return { ok: false, status: 404 };
    }
    if (String(url).endsWith('/js/libs/tsgraph.js.gz')) {
      return {
        ok: true,
        status: 200,
        async arrayBuffer() { return tsgraphGzBuf.slice(0); },
      };
    }
    return { ok: false, status: 404 };
  };

  const boardReadText = async (p) => {
    boardReads.push(p);
    if (p === 'js/pexui/usb_meter/index.js') return { ok: true, text: pexUiSrc };
    if (p === 'js/libs/only_on_board.js') return { ok: true, text: 'export const B = 1;\n' };
    return { ok: false, status: 404, error: 'not found' };
  };

  try {
    const entryBlobUrl = await loadBoardModuleBlob('js/pexui/usb_meter/index.js', {
      hostedMode: true,
      fetchFn: mockFetch,
      hostBaseUrl: 'https://pc-host.local:8443/',
      readTextFn: boardReadText,
    });
    assert.ok(entryBlobUrl.startsWith('blob:'));
    // Board fs.read must ONLY be called for js/pexui/usb_meter/index.js — NEVER for js/libs/tsgraph.js!
    assert.deepEqual(boardReads, ['js/pexui/usb_meter/index.js']);
    assert.ok(hostFetches.some((u) => u.endsWith('/js/libs/tsgraph.js')));
    assert.ok(hostFetches.some((u) => u.endsWith('/js/libs/tsgraph.js.gz')));

    // Verify the tsgraph blob contains the PC host copy
    const allBlobTexts = await Promise.all([...stub.blobs.values()].map((b) => b.text()));
    assert.ok(allBlobTexts.some((t) => t.includes('TSGRAPH_FROM = "pc-host"')));

    // When PC host returns 404 for a lib, fall back cleanly to board fs.read
    const importedUrls = [];
    await importBoardModule('js/libs/only_on_board.js', {
      hostedMode: true,
      fetchFn: mockFetch,
      hostBaseUrl: 'https://pc-host.local:8443/',
      readTextFn: boardReadText,
      importFn: async (u) => { importedUrls.push(u); return { ok: true }; },
    });
    assert.ok(importedUrls[0].startsWith('blob:'));
    assert.ok(boardReads.includes('js/libs/only_on_board.js'));
  } finally {
    clearBoardModuleCache();
    stub.restore();
  }
});

test('describeTransportStatus & wireMissingTileProgress label all transports and react live to _open / _close', async () => {
  // 1. Pure status labeling across all transport modes
  assert.equal(
    describeTransportStatus({ hostedMode: true, ws: { connected: false, transport: 'ws' } }).label,
    'Not connected — select Host, USB Serial, or BLE',
  );
  assert.equal(
    describeTransportStatus({ hostedMode: false, ws: { connected: false, transport: 'ws' } }).label,
    'Connecting to host…',
  );
  assert.equal(
    describeTransportStatus({ ws: { connected: true, transport: 'ws' }, sysInfo: { version: '2.0.4302' } }).label,
    'Connected (v2.0.4302)',
  );
  assert.equal(
    describeTransportStatus({ ws: { connected: true, transport: 'serial' }, sysInfo: { version: '2.0.4302' } }).label,
    'Connected via USB Serial (v2.0.4302)',
  );
  assert.equal(
    describeTransportStatus({ ws: { connected: true, transport: 'ble' }, bleLink: { connected: true, hasNus: true }, sysInfo: { version: '2.0.4302' } }).label,
    'Connected via BLE NUS (v2.0.4302)',
  );
  const smpStatus = describeTransportStatus({
    ws: { connected: false, transport: 'ble' },
    bleLink: { connected: true, hasNus: false, hasSmp: true },
  });
  assert.equal(smpStatus.label, 'Connected via BLE (SMP only — PEX RPC requires BLE NUS)');
  assert.equal(smpStatus.canQueryPex, false);

  // 2. Live DOM progress screen transitions: Disconnected (hosted) -> USB Serial -> Unplug -> BLE SMP-only -> BLE NUS
  const dom = createMockDom();
  try {
    const ws = new WsApi('');
    const app = {
      ws,
      hostedMode: true,
      bleLink: null,
      serialLink: null,
      sysInfo: null,
      windows: new Map(),
      pexUi: { async sync() {} },
      queryWindows(opts) { return queryAllWindows(this, opts); },
      startWindowBackend(rec, opts) { return startWindowBackend(this, rec, opts); },
    };

    const ph = dom.makePlaceholder();
    wireMissingTileProgress(app, 'usb_meter_km003c', ph);
    await flushMicrotasks();

    const stepStates = () => ph.querySelectorAll('.bp-state').map((el) => el.textContent);
    const stepDots = () => ph.querySelectorAll('.bp-dot').map((el) => el.className);
    const actionBtn = () => ph.querySelector('button');

    // Initial: disconnected in hostedMode
    assert.deepEqual(stepStates(), [
      'Not connected — select Host, USB Serial, or BLE',
      'Waiting for connection…',
    ]);
    assert.ok(stepDots()[0].includes('bp-warn'));

    // Plug in USB Serial -> _open triggers live refresh -> Step 1 shows USB Serial + version, Step 2 offers Start km003c
    let kmState = 'installed';
    const mockSerial = {
      connected: true,
      onLine: null,
      onDisconnect: null,
      disconnect() { this.connected = false; this.onDisconnect?.(); },
      async sendLine(line) {
        const req = JSON.parse(line);
        setTimeout(() => {
          if (req.op === 'ui.query') {
            this.onLine?.(JSON.stringify({
              id: req.id,
              ok: true,
              result: {
                windows: [{
                  id: 'usb_meter_km003c',
                  title: 'KM003C',
                  module: 'km003c',
                  registered: kmState === 'running',
                  ui_present: true,
                  backend: kmState,
                  can_start: kmState !== 'running',
                }],
              },
            }));
          } else if (req.op === 'pex.load') {
            kmState = 'loaded';
            this.onLine?.(JSON.stringify({ id: req.id, ok: true, result: {} }));
          } else if (req.op === 'pex.start') {
            kmState = 'running';
            this.onLine?.(JSON.stringify({ id: req.id, ok: true, result: {} }));
          } else {
            this.onLine?.(JSON.stringify({ id: req.id, ok: true, result: {} }));
          }
        }, 0);
      },
    };
    app.sysInfo = { version: '2.0.4302' };
    app.serialLink = mockSerial;
    ws.attachSerial(mockSerial);
    await flushMicrotasks();

    assert.deepEqual(stepStates(), [
      'Connected via USB Serial (v2.0.4302)',
      'km003c installed (stopped)',
    ]);
    assert.equal(actionBtn().textContent, 'Start km003c');

    // Click "Start km003c" button on progress screen
    actionBtn().click();
    await flushMicrotasks();
    assert.equal(kmState, 'running');
    assert.equal(stepStates()[1], 'km003c started');

    // Unplug USB Serial -> _close immediately resets progress screen to disconnected hosted prompt
    app.sysInfo = null;
    app.serialLink = null;
    mockSerial.disconnect();
    await flushMicrotasks();

    assert.deepEqual(stepStates(), [
      'Not connected — select Host, USB Serial, or BLE',
      'Waiting for connection…',
    ]);

    // Connect BLE SMP-only (no NUS) -> clear warning & unavailable status
    app.bleLink = { connected: true, hasNus: false, hasSmp: true, onLine: null, onDisconnect: null, disconnect() {} };
    ws.attachBle(app.bleLink);
    for (const fn of app._missingTileChecks) fn();
    await flushMicrotasks();

    assert.deepEqual(stepStates(), [
      'Connected via BLE (SMP only — PEX RPC requires BLE NUS)',
      'Unavailable (BLE SMP only)',
    ]);
    assert.ok(stepDots()[0].includes('bp-warn'));
    assert.ok(stepDots()[1].includes('bp-err'));

    // Upgrade to BLE NUS -> _open triggers live probe showing Connected via BLE NUS
    const mockBleNus = {
      connected: true,
      hasNus: true,
      hasSmp: true,
      onLine: null,
      onDisconnect: null,
      disconnect() { this.connected = false; this.onDisconnect?.(); },
      async sendLine(line) {
        const req = JSON.parse(line);
        setTimeout(() => {
          this.onLine?.(JSON.stringify({
            id: req.id,
            ok: true,
            result: {
              windows: [{
                id: 'usb_meter_km003c',
                title: 'KM003C',
                module: 'km003c',
                registered: true,
                ui_present: true,
                backend: 'running',
                can_start: false,
              }],
            },
          }));
        }, 0);
      },
    };
    app.sysInfo = { version: '2.0.4302' };
    app.bleLink = mockBleNus;
    ws.attachBle(mockBleNus);
    await flushMicrotasks();

    assert.deepEqual(stepStates(), [
      'Connected via BLE NUS (v2.0.4302)',
      'km003c running',
    ]);
    assert.ok(stepDots()[0].includes('bp-ok'));
    assert.ok(stepDots()[1].includes('bp-ok'));

    ws.detachBle();
  } finally {
    dom.restore();
  }
});
