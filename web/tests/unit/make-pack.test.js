import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { kconfigFeatures, chooseFeatures, closure } from '../../../tools/make_pack.mjs';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../..');
const TABLE = JSON.parse(fs.readFileSync(path.join(REPO, 'web/features.json'), 'utf8')).features;

function withTempKconfig(lines, fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'btgw-kcfg-'));
  const file = path.join(dir, 'sdkconfig');
  fs.writeFileSync(file, lines.join('\n') + '\n');
  try {
    return fn(file);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

test('kconfigFeatures maps ESP32-C5 BLE sdkconfig and excludes hostOnly features', () => {
  const ids = withTempKconfig([
    'CONFIG_C5_RADIO_WIFI=y',
    'CONFIG_ESP_WIFI_ENABLED=y',
    'CONFIG_C5_BLE=y',
    'CONFIG_BTGW_WIREGUARD=y',
    'CONFIG_ETH_W5500_SPI=1',
    '# CONFIG_BTGW_SD_SPI is not set',
  ], (f) => kconfigFeatures(TABLE, f));
  const set = new Set(ids);
  for (const want of ['files', 'pex', 'ble', 'devices', 'dev-anker', 'dev-pinecil', 'peers', 'name', 'web-ble', 'wifi', 'ethernet', 'wireguard']) {
    assert.ok(set.has(want), `expected ${want} in ${[...set]}`);
  }
  for (const drop of ['host-assets', 'lua', 'nap', 'sd', 'dev-ws2812']) {
    assert.ok(!set.has(drop), `did not expect ${drop} in ${[...set]}`);
  }
});

test('kconfigFeatures enables sd on ESP32 when CONFIG_BTGW_SD_SPI=y and drops peers when BLE is off', () => {
  const ids = withTempKconfig([
    'CONFIG_C5_RADIO_WIFI=y',
    'CONFIG_ESP_WIFI_ENABLED=y',
    'CONFIG_BTGW_WIREGUARD=y',
    'CONFIG_BTGW_SD_SPI=y',
    'CONFIG_ETH_W5500_SPI=1',
  ], (f) => kconfigFeatures(TABLE, f));
  const set = new Set(ids);
  assert.ok(set.has('sd'));
  assert.ok(set.has('name'));
  assert.ok(set.has('wireguard'));
  assert.ok(set.has('ethernet'));
  assert.ok(!set.has('ble'));
  assert.ok(!set.has('peers'), 'peers requires ble and must be pruned when ble is absent');
  assert.ok(!set.has('host-assets'));
});

test('kconfigFeatures maps RP2 .config and includes dev-ws2812 when CONFIG_IO_PINS=y', () => {
  const ids = withTempKconfig([
    'CONFIG_PEX=y',
    'CONFIG_BT_LE=y',
    'CONFIG_IO_PINS=y',
    'CONFIG_NET_WIFI=y',
    'CONFIG_NET_MDNS=y',
    'CONFIG_NET_WIREGUARD=y',
    'CONFIG_SD=y',
  ], (f) => kconfigFeatures(TABLE, f));
  const set = new Set(ids);
  assert.ok(set.has('dev-ws2812'));
  assert.ok(set.has('sd'));
  assert.ok(set.has('wireguard'));
  assert.ok(!set.has('ethernet'));
  assert.ok(!set.has('host-assets'));
});

test('esp32-ble and esp32c6-noble profiles ship WireGuard, SD, Ethernet, and web-ble', () => {
  const blePick = chooseFeatures({ profile: 'esp32-ble' }, TABLE);
  const bleShip = closure(TABLE, blePick.ids);
  for (const want of ['core', 'files', 'pex', 'wifi', 'ble', 'web-ble', 'peers', 'name', 'wireguard', 'sd', 'ethernet']) {
    assert.ok(bleShip.has(want), `esp32-ble missing ${want}`);
  }
  assert.ok(!bleShip.has('host-assets'));

  const c6Pick = chooseFeatures({ profile: 'esp32c6-noble' }, TABLE);
  const c6Ship = closure(TABLE, c6Pick.ids);
  for (const want of ['core', 'files', 'pex', 'wifi', 'web-ble', 'name', 'wireguard', 'sd', 'ethernet']) {
    assert.ok(c6Ship.has(want), `esp32c6-noble missing ${want}`);
  }
  assert.ok(!c6Ship.has('ble'));
  assert.ok(!c6Ship.has('host-assets'));
});
