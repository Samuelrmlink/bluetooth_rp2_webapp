import { test } from 'node:test';
import assert from 'node:assert/strict';
import { bondEntries, discoverableView, isUnknownOp } from '../../js/settings/bluetooth.js';

test('empty LE slots are not bonded devices', () => {
  const rows = bondEntries([
    { index: 0, addr: '00:00:00:00:00:00', addr_type: 254 },
    { index: 1, addr: '00:00:00:00:00:00', addr_type: 254 },
    { index: 2, addr: 'AA:BB:CC:DD:EE:FF', addr_type: 0, transport: 'le' },
  ]);
  assert.deepEqual(rows, [{ addr: 'AA:BB:CC:DD:EE:FF', kind: 'LE' }]);
});

test('a Classic link key is labeled Classic', () => {
  const rows = bondEntries([
    { index: 0, addr: '24:24:B7:25:B0:E0', addr_type: 0, transport: 'classic' },
  ]);
  assert.deepEqual(rows, [{ addr: '24:24:B7:25:B0:E0', kind: 'Classic' }]);
});

test('an older list without a transport is LE', () => {
  assert.deepEqual(bondEntries([{ addr: '11:22:33:44:55:66', addr_type: 1 }]), [
    { addr: '11:22:33:44:55:66', kind: 'LE' },
  ]);
  assert.deepEqual(bondEntries([]), []);
  assert.deepEqual(bondEntries(null), []);
});

test('isUnknownOp detects unknown_op error code and message', () => {
  assert.equal(isUnknownOp(Object.assign(new Error('unknown'), { code: 'unknown_op' })), true);
  assert.equal(isUnknownOp(new Error('unknown_op: bt.discoverable')), true);
  assert.equal(isUnknownOp(Object.assign(new Error('timed out'), { code: 'timeout' })), false);
  assert.equal(isUnknownOp(null), false);
});

test('discoverableView: BLE-only firmware with peripheral enabled shows BLE toggle only', () => {
  const off = discoverableView(
    { ble_supported: true, ble: false, ble_active: false, classic_supported: false, classic: false },
    null,
    { classic: false, bnep: false },
  );
  assert.equal(off.showBle, true);
  assert.equal(off.ble, false);
  assert.equal(off.bleStatus, 'off');
  assert.match(off.bleNote, /scanning and outgoing BLE connections still work/);
  assert.equal(off.showClassic, false);
  assert.equal(off.classic, null);

  const adv = discoverableView(
    { ble_supported: true, ble: true, ble_active: true, classic_supported: false, classic: false },
    null,
    { classic: false, bnep: false },
  );
  assert.equal(adv.ble, true);
  assert.equal(adv.bleStatus, 'advertising');
  assert.match(adv.bleNote, /Advertising as a BLE peripheral/);

  const idle = discoverableView(
    { ble_supported: true, ble: true, ble_active: false, classic_supported: false, classic: false },
    null,
    { classic: false, bnep: false },
  );
  assert.equal(idle.ble, true);
  assert.equal(idle.bleStatus, 'enabled (idle)');
  assert.match(idle.bleNote, /idle/);
});

test('discoverableView: BLE-only firmware without peripheral hides both toggles', () => {
  const v = discoverableView(
    { ble_supported: false, ble: false, ble_active: false, classic_supported: false, classic: false },
    null,
    { classic: false, bnep: false },
  );
  assert.equal(v.showBle, false);
  assert.equal(v.showClassic, false);
  assert.equal(v.bleStatus, null);
  assert.equal(v.classicStatus, null);
});

test('discoverableView: Classic + BLE firmware shows both toggles independently', () => {
  const v = discoverableView(
    { ble_supported: true, ble: true, ble_active: true, classic_supported: true, classic: false },
    null,
    { classic: true, bnep: true },
  );
  assert.equal(v.showBle, true);
  assert.equal(v.ble, true);
  assert.equal(v.bleStatus, 'advertising');
  assert.equal(v.showClassic, true);
  assert.equal(v.classic, false);
  assert.equal(v.classicStatus, 'off');
  assert.match(v.classicNote, /Classic \(BR\/EDR\) link/);
  assert.match(v.classicNote, /Synced with Phone network\./);

  const vNoBnep = discoverableView(
    { ble_supported: true, ble: false, ble_active: false, classic_supported: true, classic: true },
    null,
    { classic: true, bnep: false },
  );
  assert.equal(vNoBnep.ble, false);
  assert.equal(vNoBnep.classic, true);
  assert.equal(vNoBnep.classicStatus, 'on');
  assert.match(vNoBnep.classicNote, /when BNEP is enabled/);
});

test('discoverableView: legacy firmware without bt.discoverable falls back to classic.nap', () => {
  const legacyClassic = discoverableView(null, { listen: true }, { classic: true, bnep: true });
  assert.equal(legacyClassic.hasOp, false);
  assert.equal(legacyClassic.showBle, false);
  assert.equal(legacyClassic.showClassic, true);
  assert.equal(legacyClassic.classic, true);
  assert.equal(legacyClassic.classicStatus, 'on');

  const legacyClassicOff = discoverableView(null, { listen: false }, { classic: true, bnep: false });
  assert.equal(legacyClassicOff.showBle, false);
  assert.equal(legacyClassicOff.showClassic, true);
  assert.equal(legacyClassicOff.classic, false);
  assert.equal(legacyClassicOff.classicStatus, 'off');

  const legacyBleOnly = discoverableView(null, null, { classic: false, bnep: false });
  assert.equal(legacyBleOnly.showBle, false);
  assert.equal(legacyBleOnly.showClassic, false);
});
