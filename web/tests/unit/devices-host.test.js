import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DeviceHost } from '../../js/devices/host.js';

function fakeApp({ connected = false, onCall = null } = {}) {
  const removed = [];
  const handlers = new Map();
  const calls = [];
  let disposedScopes = 0;
  const ws = {
    connected,
    call(op, params = {}) {
      calls.push({ op, params });
      if (onCall) return onCall(op, params);
      return Promise.resolve({ ok: true });
    },
  };
  const app = {
    ws,
    calls,
    removed,
    get disposedScopes() { return disposedScopes; },
    emit(topic, data) {
      for (const fn of handlers.get(topic) || []) fn(data, topic);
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
            disposedScopes++;
            for (const [t, fn] of own) handlers.get(t)?.delete(fn);
            own.length = 0;
          },
        };
      },
    },
    addWindow(id) {
      return { id, mounted: true };
    },
    removeWindow(id) { removed.push(id); },
  };
  return app;
}

test('profile.anker.gone removes that device even while a window is open', () => {
  const app = fakeApp();
  const host = new DeviceHost(app);
  host._onEvent('profile.anker.telemetry', {
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
  });
  host._onEvent('profile.anker.telemetry', {
    addr: '7C:E9:13:60:1F:D8',
    product_code: 'A2687',
  });
  assert.equal(host.devices.size, 2);

  host._onEvent('profile.anker.gone', { addr: 'e8:ee:cc:b6:89:7e', product_code: 'A1761' });

  assert.equal(host.devices.size, 1);
  assert.ok(host.devices.has('7CE913601FD8'));
  assert.deepEqual(app.removed, [
    'anker-pps.controls@E8EECCB6897E',
    'anker-pps.unclassified@E8EECCB6897E',
  ]);
});

test('profile.ws2812.gone removes the strip and leaves an addressed device', () => {
  const app = fakeApp();
  const host = new DeviceHost(app);
  host._onEvent('profile.anker.telemetry', { addr: '7C:E9:13:60:1F:D8', product_code: 'A2687' });
  host._onEvent('profile.ws2812.telemetry', { on: 0, pin: 0, mode: 'solid' });
  assert.equal(host.devices.size, 2);
  host._onEvent('profile.ws2812.gone', {});
  assert.equal(host.devices.size, 1);
  assert.ok(host.devices.has('7CE913601FD8'));
  assert.deepEqual(app.removed, [
    'ws2812.controls@ws2812-telemetry',
    'ws2812.unclassified@ws2812-telemetry',
  ]);
});

test('profile.anker.gone with no address or an unknown device leaves the rest', () => {
  const app = fakeApp();
  const host = new DeviceHost(app);
  host._onEvent('profile.anker.telemetry', { addr: '7C:E9:13:60:1F:D8', product_code: 'A2687' });
  host._onEvent('profile.anker.gone', {});
  host._onEvent('profile.anker.gone', { addr: '11:22:33:44:55:66' });
  assert.equal(host.devices.size, 1);
  assert.equal(app.removed.length, 0);
});

test('connection _close deregisters all discovered device windows and allows clean re-registration', () => {
  const app = fakeApp();
  const host = new DeviceHost(app);
  host._onEvent('profile.anker.telemetry', {
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
  });
  assert.equal(host.devices.size, 1);

  app.emit('_close', {});
  assert.equal(host.devices.size, 0);
  assert.deepEqual(app.removed, [
    'anker-pps.controls@E8EECCB6897E',
    'anker-pps.unclassified@E8EECCB6897E',
  ]);

  // Reconnect + fresh telemetry re-registers cleanly
  host._onEvent('profile.anker.telemetry', {
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
  });
  assert.equal(host.devices.size, 1);
  host.dispose();
});

test('full snapshot strips protocol metadata, sequential delta merges, and heartbeat refreshes seen without redraw', () => {
  const app = fakeApp({ connected: true });
  const host = new DeviceHost(app);
  app.calls.length = 0;

  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 10,
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
    soc: 80,
    ac_out_w: 120,
  });

  const dev = host.devices.get('E8EECCB6897E');
  assert.ok(dev);
  assert.equal(dev.hasFull, true);
  assert.equal(dev.seq, 10);
  assert.equal('full' in dev.sample, false);
  assert.equal('delta' in dev.sample, false);
  assert.equal('seq' in dev.sample, false);
  assert.equal('hb' in dev.sample, false);
  assert.equal(dev.sample.soc, 80);
  assert.equal(dev.sample.ac_out_w, 120);

  let draws = 0;
  dev.listeners.add(() => { draws++; });

  // Sequential delta (seq === 11): merges and fires listeners
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    seq: 11,
    addr: 'E8:EE:CC:B6:89:7E',
    ac_out_w: 150,
  });
  assert.equal(dev.seq, 11);
  assert.equal(dev.sample.soc, 80);
  assert.equal(dev.sample.ac_out_w, 150);
  assert.equal('delta' in dev.sample, false);
  assert.equal('seq' in dev.sample, false);
  assert.equal(draws, 1);

  // Heartbeat with matching seq: refreshes seen/gone without firing listeners or resyncing
  dev.seen = 1;
  dev.gone = true;
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    hb: true,
    seq: 11,
    addr: 'E8:EE:CC:B6:89:7E',
  });
  assert.ok(dev.seen > 1);
  assert.equal(dev.gone, false);
  assert.equal(draws, 1);
  assert.equal(app.calls.length, 0);

  // Full snapshot replaces sample cleanly (drops removed fields)
  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 20,
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
    model_name: 'SOLIX C1000',
    soc: 79,
  });
  assert.equal(dev.seq, 20);
  assert.equal(dev.sample.soc, 79);
  assert.equal('ac_out_w' in dev.sample, false);
  assert.equal(draws, 2);

  host.dispose();
});

test('unknown-device delta and seq gap trigger debounced anker.snapshot auto-resync', () => {
  const app = fakeApp({ connected: true });
  const host = new DeviceHost(app);
  app.calls.length = 0;

  // Delta for unknown device: must NOT register half-populated device, requests snapshot
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    seq: 5,
    addr: 'AA:BB:CC:DD:EE:FF',
    soc: 42,
  });
  assert.equal(host.devices.size, 0);
  assert.equal(app.calls.length, 1);
  assert.equal(app.calls[0].op, 'anker.snapshot');
  assert.deepEqual(app.calls[0].params, { device: 'AA:BB:CC:DD:EE:FF' });

  // Second delta within 2 s cooldown is debounced
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    seq: 6,
    addr: 'AA:BB:CC:DD:EE:FF',
    soc: 43,
  });
  assert.equal(app.calls.length, 1);

  // Register device with full snapshot, then send a seq gap (seq 10 -> 13)
  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 10,
    addr: '11:22:33:44:55:66',
    product_code: 'A1761',
    soc: 50,
  });
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    seq: 13,
    addr: '11:22:33:44:55:66',
    soc: 55,
  });
  const dev = host.devices.get('112233445566');
  assert.equal(dev.sample.soc, 55);
  assert.equal(dev.seq, 13);
  assert.equal(app.calls.length, 2);
  assert.equal(app.calls[1].op, 'anker.snapshot');
  assert.deepEqual(app.calls[1].params, { device: '11:22:33:44:55:66' });

  // Heartbeat with seq mismatch after cooldown cleared triggers snapshot
  host._resyncAt.clear();
  host._onEvent('profile.anker.telemetry', {
    delta: true,
    hb: true,
    seq: 99,
    addr: '11:22:33:44:55:66',
  });
  assert.equal(app.calls.length, 3);
  assert.equal(app.calls[2].op, 'anker.snapshot');

  host.dispose();
});

test('legacy telemetry payloads without full/delta keep shallow-merge compatibility', () => {
  const app = fakeApp();
  const host = new DeviceHost(app);
  host._onEvent('profile.pinecil.telemetry', { temp_c: 320, power_w: 18 });
  host._onEvent('profile.pinecil.telemetry', { temp_c: 325 });
  const dev = host.devices.get('pinecil-telemetry');
  assert.ok(dev);
  assert.equal(dev.sample.temp_c, 325);
  assert.equal(dev.sample.power_w, 18);
  host.dispose();
});

test('dispose tears down scope, timer, and windows; pauseEviction suppresses sweep during grace', () => {
  const app = fakeApp({ connected: true });
  const host = new DeviceHost(app);
  // Request snapshot on _open (and silently ignore unknown_op)
  const errApp = fakeApp({
    connected: true,
    onCall: () => Promise.reject(Object.assign(new Error('unknown_op'), { code: 'unknown_op' })),
  });
  const errHost = new DeviceHost(errApp);
  errApp.emit('_open', {});
  assert.ok(errApp.calls.some((c) => c.op === 'anker.snapshot'));
  errHost.dispose();

  host._onEvent('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: 'E8:EE:CC:B6:89:7E',
    product_code: 'A1761',
  });
  const dev = host.devices.get('E8EECCB6897E');
  // Simulate unmounted window and stale timestamp
  for (const w of dev.windows.values()) w.mounted = false;
  dev.seen = Date.now() - 60000;

  host.pauseEviction(15000);
  host._sweep();
  assert.equal(host.devices.size, 1, 'eviction suppressed during grace window');
  assert.equal(dev.gone, false);

  // Expire grace window -> sweep evicts stale device
  host._graceUntil = Date.now() - 1;
  host._sweep();
  assert.equal(host.devices.size, 0);

  // Re-add and verify dispose() cleans everything up
  host._onEvent('profile.ws2812.telemetry', { on: 1 });
  assert.equal(host.devices.size, 1);
  host.dispose();
  assert.equal(host.devices.size, 0);
  assert.equal(host._timer, 0);
  assert.equal(app.disposedScopes, 1);
  // Events after dispose are ignored
  app.emit('profile.ws2812.telemetry', { on: 1 });
  assert.equal(host.devices.size, 0);
});

test('DeviceHost defers pex_ui telemetry until ui.list syncs, preventing legacy window race', () => {
  const loaded = new Set();
  const app = fakeApp();
  let synced = false;
  app.pexUi = {
    get synced() { return synced; },
    has: (id) => loaded.has(id),
    loaded,
  };
  const host = new DeviceHost(app);
  try {
    // Telemetry arrives BEFORE initial ui.list sync completes
    host._onEvent('profile.anker.telemetry', {
      full: true,
      seq: 1,
      addr: 'E8:EE:CC:B6:89:7E',
      product_code: 'A1761',
      pex_ui: 'anker_a1761',
    });
    assert.equal(host.devices.size, 0, 'legacy window must wait while pexUi.synced === false');

    // ui.list arrives WITH anker_a1761 -> legacy window never registers
    loaded.add('anker_a1761');
    host.onPexUiAdded('anker_a1761');
    synced = true;
    host.onPexUiSynced();
    assert.equal(host.devices.size, 0, 'legacy window suppressed when pex_ui is present');

    // Second device whose pex_ui is NOT in ui.list falls back cleanly after sync
    synced = false;
    host._onEvent('profile.anker.telemetry', {
      full: true,
      seq: 1,
      addr: '7C:E9:13:60:1F:D8',
      product_code: 'A2687',
      pex_ui: 'anker_a2687',
    });
    assert.equal(host.devices.size, 0);
    synced = true;
    host.onPexUiSynced();
    assert.equal(host.devices.size, 1, 'fallback legacy window registers when pex_ui absent from ui.list');
  } finally {
    host.dispose();
  }
});
