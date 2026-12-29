import test from 'node:test';
import assert from 'node:assert/strict';
import { WsApi } from '../../js/wsapi.js';

test('WsApi sends periodic sys.ping keepalives on idle serial and BLE NUS links and stops on detach/disconnect', async () => {
  const sent = [];
  const makeLink = () => ({
    connected: true,
    hasNus: true,
    onLine: null,
    onDisconnect: null,
    async sendLine(line) {
      sent.push(JSON.parse(line));
    },
    disconnect() {
      this.connected = false;
    },
  });

  const api = new WsApi('ws://127.0.0.1/ws');
  api.keepaliveMs = 40;
  api._subDebounceMs = 5;

  const serial = makeLink();
  api.attachSerial(serial);
  // Wait for 2 keepalive intervals with no other RPCs
  await new Promise((r) => setTimeout(r, 110));
  const pingsSerial = sent.filter((m) => m.op === 'sys.ping');
  assert.ok(pingsSerial.length >= 1, `expected >= 1 sys.ping on idle serial link, got ${pingsSerial.length}`);

  // Detaching stops keepalive timer cleanly
  api.detachLink();
  const countAfterDetach = sent.length;
  await new Promise((r) => setTimeout(r, 90));
  assert.equal(sent.length, countAfterDetach, 'no keepalives sent after detachLink');

  // BLE NUS link also sends sys.ping when idle and stops when link disconnects
  const ble = makeLink();
  api.attachBle(ble);
  await new Promise((r) => setTimeout(r, 110));
  const pingsBle = sent.slice(countAfterDetach).filter((m) => m.op === 'sys.ping');
  assert.ok(pingsBle.length >= 1, `expected >= 1 sys.ping on idle BLE NUS link, got ${pingsBle.length}`);

  ble.onDisconnect();
  const countAfterBleDisc = sent.length;
  await new Promise((r) => setTimeout(r, 90));
  assert.equal(sent.length, countAfterBleDisc, 'no keepalives sent after BLE disconnect');
});
