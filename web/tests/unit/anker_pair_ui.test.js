import test from 'node:test';
import assert from 'node:assert/strict';

import {
  normalizeMac,
  isValidPrivateKeyHex,
  isUuidV4,
  generateLocalPrivateKeyHex,
  generateGuestUuidV4,
  buttonHintForDevice,
  buildExportFilename,
  parseKeyBundleJson,
  register,
  unregister,
} from '../../../pex/modules/drivers/anker_web/index.js';

test('normalizeMac formats valid addresses and rejects invalid ones', () => {
  assert.equal(normalizeMac('7c:e9:13:60:1f:d8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('7c-e9-13-60-1f-d8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('7ce913601fd8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('not-a-mac'), '');
  assert.equal(normalizeMac(''), '');
});

test('local P-256 key and UUID v4 generators produce valid credentials', () => {
  const k1 = generateLocalPrivateKeyHex();
  const k2 = generateLocalPrivateKeyHex();
  assert.equal(isValidPrivateKeyHex(k1), true);
  assert.equal(isValidPrivateKeyHex(k2), true);
  assert.notEqual(k1, k2);
  assert.equal(isValidPrivateKeyHex('0'.repeat(64)), false);
  assert.equal(isValidPrivateKeyHex('f'.repeat(64)), false);
  assert.equal(isValidPrivateKeyHex('1234'), false);

  const u1 = generateGuestUuidV4();
  const u2 = generateGuestUuidV4();
  assert.equal(isUuidV4(u1), true);
  assert.equal(isUuidV4(u2), true);
  assert.notEqual(u1, u2);
});

test('parseKeyBundleJson handles exported device, cfg/anker.json, and cloud bundles', () => {
  const key = generateLocalPrivateKeyHex();
  const uid = generateGuestUuidV4();

  const single = parseKeyBundleJson(JSON.stringify({
    format: 'btgw-anker-key-v1',
    product_code: 'A2687',
    model: 'Anker Prime 160W Charger',
    serial: 'A2687TEST0000001',
    mac: '7c:e9:13:00:00:01',
    user_id: uid,
    private_key: key,
    guest: true,
    auto_connect: false,
  }));
  assert.equal(single.length, 1);
  assert.equal(single[0].mac, '7C:E9:13:00:00:01');
  assert.equal(single[0].product_code, 'A2687');
  assert.equal(single[0].serial, 'A2687TEST0000001');
  assert.equal(single[0].guest, true);
  assert.equal(single[0].auto_connect, false);

  const cloudMulti = parseKeyBundleJson(JSON.stringify({
    user_id: '0123456789abcdef0123456789abcdef01234567',
    devices: [
      { name: 'SOLIX C1000', sku: 'A1761', sn: 'A1761TEST0000001', mac: 'e8eecc000001' },
      { name: 'Prime 160W', sku: 'A2687', sn: 'A2687TEST0000001', mac: '7C:E9:13:00:00:01' },
    ],
  }));
  assert.equal(cloudMulti.length, 2);
  assert.equal(cloudMulti[0].mac, 'E8:EE:CC:00:00:01');
  assert.equal(cloudMulti[0].user_id, '0123456789abcdef0123456789abcdef01234567');
  assert.equal(cloudMulti[0].guest, false);
  assert.equal(cloudMulti[1].mac, '7C:E9:13:00:00:01');
});

test('buildExportFilename and buttonHintForDevice format cleanly', () => {
  assert.equal(
    buildExportFilename({ product_code: 'A2687', serial: 'A2687TEST0000001', mac: '7C:E9:13:00:00:01' }),
    'anker-key-A2687-A2687TEST0000001-7ce913000001.json',
  );
  assert.match(buttonHintForDevice('A2687', 'Anker Prime 160W'), /touch button/i);
  assert.match(buttonHintForDevice('A1761', 'SOLIX C1000'), /IoT/i);
});

test('register and unregister wire the anker_pair window cleanly', () => {
  const added = [];
  const removed = [];
  const app = {
    ws: { call: async () => ({}), on: () => () => {} },
    addWindow(id, meta, factory) { added.push({ id, meta, factory }); },
    removeWindow(id) { removed.push(id); },
  };
  register(app);
  assert.equal(added.length, 1);
  assert.equal(added[0].id, 'anker_pair');
  assert.equal(added[0].meta.title, 'Anker Pairing');
  assert.equal(added[0].meta.group, 'Anker');
  unregister(app);
  assert.deepEqual(removed, ['anker_pair']);
});
