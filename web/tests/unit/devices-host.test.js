import { test } from 'node:test';
import assert from 'node:assert/strict';
import { DeviceHost } from '../../js/devices/host.js';

function fakeApp() {
  const removed = [];
  const handlers = new Map();
  const app = {
    removed,
    emit(topic, data) {
      for (const fn of handlers.get(topic) || []) fn(data, topic);
    },
    log() {},
    bus: {
      owner: () => ({
        on(topic, fn) {
          if (!handlers.has(topic)) handlers.set(topic, new Set());
          handlers.get(topic).add(fn);
        },
      }),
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
});
