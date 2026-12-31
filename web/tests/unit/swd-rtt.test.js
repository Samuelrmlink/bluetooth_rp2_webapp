import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  hexToBytes,
  bytesToHex,
  parseAddress,
  applyLineEnding,
  createAnsiState,
  parseAnsiSgr,
  formatHexDump,
  buildEfr32AccessCertBody,
  buildEfr32ChallengeMsg,
  buildEfr32UnlockToken,
  EFR32_DEFAULT_UNLOCK_BITS,
  register,
  unregister,
} from '../../../pex/modules/swd/web/index.js';

test('swd_rtt hex helpers and address parser', () => {
  const u8 = hexToBytes('48 65 6c 6c 6f');
  assert.equal(new TextDecoder().decode(u8), 'Hello');
  assert.equal(bytesToHex(u8), '48656c6c6f');
  assert.equal(parseAddress(''), null);
  assert.equal(parseAddress('0x2003a124'), 0x2003a124);
  assert.equal(parseAddress('537108772'), 537108772);
  assert.ok(Number.isNaN(parseAddress('not-an-addr')));
  assert.equal(applyLineEnding('help', 'crlf'), 'help\r\n');
  assert.equal(applyLineEnding('help', 'lf'), 'help\n');
  assert.equal(applyLineEnding('help', 'cr'), 'help\r');
  assert.equal(applyLineEnding('help', 'none'), 'help');
});

test('swd_rtt ANSI SGR parser handles colors, bold, reset, and split escape sequences', () => {
  const st = createAnsiState();
  const s1 = parseAnsiSgr('plain \x1b[1;32mOK\x1b[0m end \x1b[3', st);
  assert.equal(s1.length, 3);
  assert.equal(s1[0].text, 'plain ');
  assert.equal(s1[0].fg, null);
  assert.equal(s1[1].text, 'OK');
  assert.equal(s1[1].bold, true);
  assert.ok(s1[1].fg);
  assert.equal(s1[2].text, ' end ');
  assert.equal(s1[2].fg, null);
  assert.equal(st.tail, '\x1b[3');

  const s2 = parseAnsiSgr('1mERR\x1b[0m', st);
  assert.equal(s2.length, 1);
  assert.equal(s2[0].text, 'ERR');
  assert.ok(s2[0].fg);
  assert.equal(st.tail, '');
});

test('swd_rtt formatHexDump formats 16-byte rows with printable ASCII', () => {
  const data = new Uint8Array([0x53, 0x45, 0x47, 0x47, 0x45, 0x52, 0x00, 0xff]);
  const lines = formatHexDump(data, 0x10);
  assert.equal(lines.length, 1);
  assert.match(lines[0], /^000010: 53 45 47 47 45 52 00 ff/);
  assert.match(lines[0], /\|SEGGER\.\.\|$/);
});

test('swd_rtt register/unregister adds and removes standalone Debug window cleanly', () => {
  const added = [];
  const removed = [];
  const unregisteredHints = [];
  const fakeApp = {
    ws: { connected: false, on() { return () => {}; }, async call() { return {}; } },
    ui: {
      registerHints() { return () => {}; },
      unregisterHints(id) { unregisteredHints.push(id); },
    },
    addWindow(id, meta, factory) { added.push({ id, meta, factory }); },
    removeWindow(id) { removed.push(id); },
  };
  register(fakeApp);
  assert.equal(added.length, 1);
  assert.equal(added[0].id, 'swd_rtt');
  assert.equal(added[0].meta.title, 'RTT Viewer');
  assert.equal(added[0].meta.group, 'Debug');

  unregister(fakeApp);
  assert.deepEqual(removed, ['swd_rtt']);
  assert.deepEqual(unregisteredHints, ['swd_rtt']);
});

test('swd_rtt EFR32MG21 AN1190 unlock token builder signs and verifies with WebCrypto P-256', async () => {
  const kp = await crypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, true, ['sign', 'verify']);
  const pkcs8 = new Uint8Array(await crypto.subtle.exportKey('pkcs8', kp.privateKey));
  const pem = `-----BEGIN PRIVATE KEY-----\n${Buffer.from(pkcs8).toString('base64')}\n-----END PRIVATE KEY-----\n`;

  const serialHex = '0000000000000000540f57fffec9d9ae';
  const challengeHex = '0102030405060708090a0b0c0d0e0f10';
  const built = await buildEfr32UnlockToken({
    serialHex,
    challengeHex,
    commandKeyPem: pem,
    unlockBits: EFR32_DEFAULT_UNLOCK_BITS,
  });

  assert.equal(built.token.length, 220);
  assert.equal(built.tokenHex.length, 440);
  assert.equal(built.cert.length, 156);
  assert.equal(built.cmdPub64.length, 64);

  // Verify magic + access certificate signature (92B body + 64B sig)
  const expectedBody = buildEfr32AccessCertBody(hexToBytes(serialHex), built.cmdPub64, EFR32_DEFAULT_UNLOCK_BITS, 0);
  assert.deepEqual(built.cert.subarray(0, 92), expectedBody);
  const certOk = await crypto.subtle.verify(
    { name: 'ECDSA', hash: 'SHA-256' },
    kp.publicKey,
    built.cert.subarray(92, 156),
    expectedBody,
  );
  assert.equal(certOk, true);

  // Verify 24B challenge signature (bytes 156..220)
  const chalMsg = buildEfr32ChallengeMsg(hexToBytes(challengeHex), EFR32_DEFAULT_UNLOCK_BITS);
  const chalOk = await crypto.subtle.verify(
    { name: 'ECDSA', hash: 'SHA-256' },
    kp.publicKey,
    built.token.subarray(156, 220),
    chalMsg,
  );
  assert.equal(chalOk, true);
});
