import test from 'node:test';
import assert from 'node:assert/strict';

import {
  validateHostname,
  buildHostnameJson,
  validateWifiConfig,
  buildWifiJson,
  isValidWgKey,
  cidrPrefixToMask,
  parseWireguardConf,
  validateWireguardConfig,
  buildWireguardJson,
  buildConfigTar,
} from '../js/config.js';
import { parseTar } from '../js/tar.js';

const KEY_A = 'AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=';
const KEY_B = 'ICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgICA=';
const KEY_PSK = 'MTIzNDU2Nzg5MDEyMzQ1Njc4OTAxMjM0NTY3ODkwMTI=';

test('Hostname builder matches cfg/hostname.json schema', () => {
  assert.equal(buildHostnameJson('BTGW-Lab-01'), '{"name":"btgw-lab-01"}');
  assert.equal(validateHostname('a'.repeat(45)).warning !== null, true);
  assert.equal(validateHostname('-bad').ok, false);
  assert.equal(validateHostname('bad_name').ok, false);
  assert.equal(validateHostname('').ok, false);
});

test('Wi-Fi builder matches exact positional cfg/wifi.json schema', () => {
  const json = buildWifiJson({
    mode: 'auto',
    coex: 'live',
    ap_ssid: 'BTGW-Setup',
    ap_psk: 'btgw-setup',
    nets: [
      { ssid: 'HomeWiFi', psk: 'supersecret123' },
      { ssid: 'OpenGuest', psk: '' },
    ],
  });
  assert.equal(
    json,
    '{"mode":"auto","coex":"live","ap_ssid":"BTGW-Setup","ap_psk":"btgw-setup","nets":[{"ssid":"HomeWiFi","psk":"supersecret123"},{"ssid":"OpenGuest","psk":""}]}',
  );

  // Validation edge cases matching config.c
  assert.equal(validateWifiConfig({ nets: [{ ssid: 'Ok', psk: 'short' }] }).ok, false);
  assert.equal(validateWifiConfig({ nets: [{ ssid: 'Bad"Quote', psk: '12345678' }] }).ok, false);
  assert.equal(validateWifiConfig({ nets: [{ ssid: 'Dup', psk: '12345678' }, { ssid: 'Dup', psk: '87654321' }] }).ok, false);
  const nine = Array.from({ length: 9 }, (_, i) => ({ ssid: `Net${i}`, psk: '12345678' }));
  assert.equal(validateWifiConfig({ nets: nine }).ok, false);
});

test('WireGuard .conf parser handles standard INI, IPv4+IPv6 CIDR, DNS, MTU, comments, and keys', () => {
  const conf = `
# Generated wg0.conf
[Interface]
PrivateKey = ${KEY_A}
Address = 10.255.255.30/24, fd00:1234::30/64
DNS = 1.1.1.1, 8.8.8.8
ListenPort = 51822
MTU = 1420

[Peer]
; Server peer
PublicKey = ${KEY_B}
PresharedKey = ${KEY_PSK}
Endpoint = 203.0.113.7:51821
AllowedIPs = 10.255.255.0/24, ::/0
PersistentKeepalive = 20
`;

  const parsed = parseWireguardConf(conf);
  assert.equal(parsed.fields.private_key, KEY_A);
  assert.equal(parsed.fields.peer_public_key, KEY_B);
  assert.equal(parsed.fields.preshared_key, KEY_PSK);
  assert.equal(parsed.fields.address, '10.255.255.30');
  assert.equal(parsed.fields.netmask, '255.255.255.0');
  assert.equal(parsed.fields.allowed_ip, '10.255.255.0');
  assert.equal(parsed.fields.allowed_mask, '255.255.255.0');
  assert.equal(parsed.fields.endpoint, '203.0.113.7');
  assert.equal(parsed.fields.endpoint_port, 51821);
  assert.equal(parsed.fields.listen_port, 51822);
  assert.equal(parsed.fields.keepalive, 20);
  assert.equal(parsed.fields.probe_ip, '10.255.255.1');
  assert.deepEqual(parsed.meta.dns, ['1.1.1.1', '8.8.8.8']);
  assert.equal(parsed.meta.mtu, 1420);

  const json = JSON.parse(buildWireguardJson(parsed.fields));
  assert.equal(json.private_key, KEY_A);
  assert.equal(json.peer_public_key, KEY_B);
  assert.equal(json.preshared_key, KEY_PSK);
  assert.equal(json.address, '10.255.255.30');
  assert.equal(json.netmask, '255.255.255.0');
  assert.equal(json.endpoint, '203.0.113.7');
  assert.equal(json.endpoint_port, 51821);
  assert.equal(json.listen_port, 51822);
  assert.equal(json.keepalive, 20);
  assert.equal(json.probe_ip, '10.255.255.1');
});

test('WireGuard parser flags DNS endpoints and validates 32-byte base64 keys', () => {
  assert.equal(isValidWgKey(KEY_A), true);
  assert.equal(isValidWgKey('short'), false);
  assert.equal(isValidWgKey('!'.repeat(44)), false);
  assert.equal(cidrPrefixToMask(0), '0.0.0.0');
  assert.equal(cidrPrefixToMask(24), '255.255.255.0');
  assert.equal(cidrPrefixToMask(32), '255.255.255.255');

  const parsed = parseWireguardConf(`[Interface]\nPrivateKey = ${KEY_A}\nAddress = 10.0.0.2/24\n[Peer]\nPublicKey = ${KEY_B}\nEndpoint = vpn.example.com:51820\nAllowedIPs = 0.0.0.0/0`);
  assert.ok(parsed.warnings.some((w) => /hostname|IPv4/i.test(w)));
  const val = validateWireguardConfig(parsed.fields);
  assert.equal(val.ok, false);
  assert.ok(val.errors.some((e) => /numeric IPv4/i.test(e)));
});

test('buildConfigTar packages hostname, wifi, and wireguard JSON files into valid ustar', () => {
  const built = buildConfigTar({
    hostname: { enabled: true, name: 'btgw-bench' },
    wifi: {
      enabled: true,
      config: { mode: 'sta', coex: 'window', ap_ssid: 'BTGW-Setup', ap_psk: 'btgw-setup', nets: [{ ssid: 'LabNet', psk: 'password123' }] },
    },
    wireguard: {
      enabled: true,
      config: {
        private_key: KEY_A,
        peer_public_key: KEY_B,
        address: '10.99.0.5',
        netmask: '255.255.255.0',
        allowed_ip: '0.0.0.0',
        allowed_mask: '0.0.0.0',
        endpoint: '198.51.100.10',
        endpoint_port: 51820,
        listen_port: 51820,
        keepalive: 25,
      },
    },
  });

  assert.equal(built.ok, true);
  assert.ok(built.tarBytes instanceof Uint8Array);

  const parsed = parseTar(built.tarBytes);
  const byPath = Object.fromEntries(parsed.files.map((f) => [f.path, new TextDecoder().decode(f.data)]));
  assert.deepEqual(JSON.parse(byPath['cfg/hostname.json']), { name: 'btgw-bench' });
  assert.deepEqual(JSON.parse(byPath['cfg/wifi.json']).nets, [{ ssid: 'LabNet', psk: 'password123' }]);
  assert.equal(JSON.parse(byPath['cfg/wireguard.json']).endpoint, '198.51.100.10');
});
