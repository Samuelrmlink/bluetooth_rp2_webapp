import { test } from 'node:test';
import assert from 'node:assert/strict';
import { formatValue, parseInput, parseFormat, buildFormat, formatPlaceholder, formatLabel, resolveWriteFormat, copyVariants, defaultFormat, formatKey, rememberFormat, permissions, actionsFor, uuidDisplay, byteLength } from '../../js/gattfmt.js';
import { GattLog } from '../../js/gattlog.js';

test('formats show the same bytes three ways', () => {
  assert.equal(formatValue('6400ff', 'hex'), '64 00 ff');
  assert.equal(formatValue('6400ff', 'dec'), '100 0 255');
  assert.equal(formatValue('6d6f636b', 'str'), 'mock');
  assert.equal(formatValue('', 'hex'), '');
});

test('string view truncates at the first \\0 null terminator, escapes other non-printables, and keeps UTF-8', () => {
  assert.equal(formatValue('410a5c', 'str'), 'A\\n\\\\');
  assert.equal(formatValue('41004243', 'str'), 'A', 'bytes after the first NUL are discarded in string view');
  assert.equal(formatValue('41004243', 'hex'), '41 00 42 43', 'all bytes including NUL and trailing garbage stay visible in hex view');
  assert.equal(formatValue('53795246000000', 'str'), 'SyRF', 'trailing null terminators are hidden in string view');
  assert.equal(formatValue('53795246000000', 'hex'), '53 79 52 46 00 00 00', 'zeros stay visible in hex view');
  assert.equal(formatValue('004142', 'str'), '', 'leading NUL yields empty string');
  assert.equal(formatValue('ff41', 'str'), '\\xffA');
  assert.equal(formatValue('c3a9', 'str'), 'é');
  assert.equal(formatValue('c3', 'str'), '\\xc3', 'a truncated sequence is shown as its byte');
});

test('decimal decoding supports bytes and big/little-endian integer formats', () => {
  assert.equal(formatValue('6400ff', 'dec'), '100 0 255');
  assert.equal(formatValue('6400ff', 'dec:i8'), '100 0 -1');
  assert.equal(formatValue('3412', 'dec:u16le'), '4660');
  assert.equal(formatValue('3412', 'dec:u16be'), '13330');
  assert.equal(formatValue('34127856', 'dec:u16le'), '4660 22136');
  assert.equal(formatValue('ffff', 'dec:i16le'), '-1');
  assert.equal(formatValue('8000', 'dec:i16be'), '-32768');
  assert.equal(formatValue('78563412', 'dec:u32le'), '305419896');
  assert.equal(formatValue('12345678', 'dec:u32be'), '305419896');
  assert.equal(formatValue('feffffff', 'dec:i32le'), '-2');
  // 64-bit exact BigInt (8129136965354693882 = 0x70d07efffe76a4fa)
  assert.equal(formatValue('faa476feff7ed070', 'dec:u64le'), '8129136965354693882');
  assert.equal(formatValue('70d07efffe76a4fa', 'dec:u64be'), '8129136965354693882');
  assert.equal(formatValue('ffffffffffffffff', 'dec:i64le'), '-1');
  // Whole value (any byte length)
  assert.equal(formatValue('010203', 'dec:ube'), '66051');
  assert.equal(formatValue('030201', 'dec:ule'), '66051');
  // Partial / short buffers
  assert.equal(formatValue('3412ab', 'dec:u16le'), '4660 (+1 B: ab)');
  assert.equal(formatValue('3412', 'dec:u32le'), '(need 4 B, got 2 B: 34 12)');

  // parseFormat / buildFormat / formatPlaceholder round-trip
  assert.deepEqual(parseFormat('dec:u16be'), { base: 'dec', decType: 'u16', endian: 'be', hasEndian: true });
  assert.equal(buildFormat('dec', 'u8', 'be'), 'dec');
  assert.equal(buildFormat('dec', 'i8', 'be'), 'dec:i8');
  assert.equal(buildFormat('dec', 'u32', 'le'), 'dec:u32le');
  assert.equal(buildFormat('dec', 'u', 'be'), 'dec:ube');
  assert.match(formatPlaceholder('dec:i16be'), /i16 BE/);

  // parseInput encoding for multi-byte LE/BE integers
  assert.deepEqual(parseInput('4660', 'dec:u16le'), { ok: true, hex: '3412' });
  assert.deepEqual(parseInput('4660', 'dec:u16be'), { ok: true, hex: '1234' });
  assert.deepEqual(parseInput('-1', 'dec:i16le'), { ok: true, hex: 'ffff' });
  assert.deepEqual(parseInput('8129136965354693882', 'dec:u64le'), { ok: true, hex: 'faa476feff7ed070' });
  assert.deepEqual(parseInput('66051', 'dec:ube'), { ok: true, hex: '010203' });
  assert.deepEqual(parseInput('66051', 'dec:ule'), { ok: true, hex: '030201' });
  assert.equal(parseInput('70000', 'dec:u16le').ok, false);
  assert.equal(parseInput('-1', 'dec:u16le').ok, false);
});

test('typed input parses per format; each format round-trips', () => {
  assert.deepEqual(parseInput('64 00 FF', 'hex'), { ok: true, hex: '6400ff' });
  assert.deepEqual(parseInput('0x64:00', 'hex'), { ok: true, hex: '6400' });
  assert.equal(parseInput('6', 'hex').ok, false);
  assert.equal(parseInput('zz', 'hex').ok, false);
  assert.deepEqual(parseInput('100 0, 255', 'dec'), { ok: true, hex: '6400ff' });
  assert.equal(parseInput('256', 'dec').ok, false);
  assert.equal(parseInput('1.5', 'dec').ok, false);
  assert.deepEqual(parseInput('A\\x00é', 'str'), { ok: true, hex: '4100c3a9' });
  assert.equal(parseInput('\\q', 'str').ok, false);
  for (const hex of ['', '00', '6400ff', '41000a5cff', 'c3a9e282ac']) {
    for (const f of ['hex', 'dec']) {
      assert.equal(parseInput(formatValue(hex, f), f).hex, hex, `${hex} via ${f}`);
    }
  }
  for (const hex of ['', '410a5cff', 'c3a9e282ac']) {
    assert.equal(parseInput(formatValue(hex, 'str'), 'str').hex, hex, `${hex} via str`);
  }
  assert.equal(byteLength('6400ff'), 3);
});

test('known characteristics start readable; anything else starts as hex', () => {
  assert.equal(defaultFormat('2a00'), 'str');
  assert.equal(defaultFormat('00002a29-0000-1000-8000-00805f9b34fb'), 'str');
  assert.equal(defaultFormat('2a19'), 'dec');
  assert.equal(defaultFormat('2a37'), 'hex');
  assert.equal(defaultFormat('8c850003-0302-41c5-b46e-cf057c562025'), 'hex');
});

test('remembered formats are keyed by service/characteristic and capped', () => {
  assert.equal(formatKey('0000180f-0000-1000-8000-00805f9b34fb', '2A19'), '180f/2a19');
  let m = {};
  for (let i = 0; i < 6; i++) m = rememberFormat(m, `k${i}`, 'dec', 4);
  assert.deepEqual(Object.keys(m), ['k2', 'k3', 'k4', 'k5']);
  m = rememberFormat(m, 'k2', 'str', 4);
  assert.deepEqual(Object.keys(m), ['k3', 'k4', 'k5', 'k2'], 're-chosen moves to the end');
});

test('only permitted actions are offered', () => {
  assert.deepEqual(permissions(['read', 'write_no_response']), ['Read', 'Write (no response)']);
  assert.deepEqual(actionsFor(['read']), { read: true, notify: false, indicate: false, write: false, chooseResponse: false, response: false });
  assert.equal(actionsFor(['write_no_response']).write, true);
  assert.equal(actionsFor(['write_no_response']).response, false, 'no-response only: never with response');
  assert.equal(actionsFor(['write', 'write_no_response']).chooseResponse, true);
  assert.equal(actionsFor(['write']).chooseResponse, false);
});

test('UUIDs: 16-bit with names, 128-bit named, full when space fits, or abbreviated', () => {
  assert.deepEqual(uuidDisplay('2a19'), { text: '2a19 Battery Level', title: '2a19', is128: false });
  assert.equal(uuidDisplay('00002a19-0000-1000-8000-00805f9b34fb').text, '2a19 Battery Level');
  assert.equal(uuidDisplay('abcd').text, 'abcd');
  const anker = '8c850003-0302-41c5-b46e-cf057c562025';
  assert.equal(uuidDisplay(anker).text, 'Anker telemetry');
  assert.equal(uuidDisplay(anker, false, true).text, 'Anker telemetry');
  assert.equal(uuidDisplay(anker, true).text, anker);
  const custom = '12345678-1234-5678-9abc-def012345678';
  assert.equal(uuidDisplay(custom).text, '12345678…');
  assert.equal(uuidDisplay(custom, false, true).text, custom);
  assert.equal(uuidDisplay(custom).title, custom);
});

test('the GATT log keeps the last value per characteristic, and is capped', () => {
  const log = new GattLog(3);
  const seen = [];
  log.subscribe((e) => seen.push(e && e.src));
  log.add({ addr: 'A', id: '1.0', src: 'read', hex: '01' });
  log.add({ addr: 'A', id: '1.0', src: 'write', hex: '02' });
  log.add({ addr: 'A', id: '1.0', src: 'error', note: 'x' });
  log.add({ addr: 'B', id: '1.0', src: 'notify', hex: '0304' });
  assert.equal(log.items.length, 3);
  assert.equal(log.last('A', '1.0').hex, '01', 'a write or an error is not a value');
  assert.equal(log.last('B', '1.0').len, 2);
  assert.equal(log.list('B').length, 1);
  assert.deepEqual(seen, ['read', 'write', 'error', 'notify']);
});

test('copyVariants offers spaced/compact/C hex, decimal, string, base64, and current format', () => {
  assert.equal(formatLabel('hex'), 'Hex');
  assert.equal(formatLabel('str'), 'String');
  assert.equal(formatLabel('dec'), 'Decimal (bytes)');
  assert.equal(formatLabel('dec:u16le'), 'u16 LE');
  assert.equal(formatLabel('dec:ube'), 'Whole BE');

  const vHex = copyVariants('6d6f636b', 'hex');
  const byId = Object.fromEntries(vHex.map((v) => [v.id, v]));
  assert.equal(byId.current, undefined, 'hex format does not duplicate Hex (spaces) as a separate Current entry');
  assert.equal(byId.hex_spaced.text, '6d 6f 63 6b');
  assert.equal(byId.hex_compact.text, '6d6f636b');
  assert.equal(byId.hex_c.text, '0x6d, 0x6f, 0x63, 0x6b');
  assert.equal(byId.dec_bytes.text, '109 111 99 107');
  assert.equal(byId.str.text, 'mock');
  assert.equal(byId.b64.text, 'bW9jaw==');

  const vDec = copyVariants('3412', 'dec:u16le');
  assert.equal(vDec[0].id, 'current');
  assert.equal(vDec[0].label, 'Current (u16 LE)');
  assert.equal(vDec[0].text, '4660');
  assert.equal(vDec.find((v) => v.id === 'hex_spaced').text, '34 12');
  assert.equal(vDec.find((v) => v.id === 'hex_compact').text, '3412');
});

test('write input formats support plain UTF-8, text + NUL, Base64, and C/Python hex arrays', () => {
  assert.equal(resolveWriteFormat('same', 'str'), 'str');
  assert.equal(resolveWriteFormat('hex', 'str'), 'hex');
  // Plain text sends backslashes literally (no Python-style escape parsing)
  assert.deepEqual(parseInput('A\\nB', 'text'), { ok: true, hex: '415c6e42' });
  assert.deepEqual(parseInput('é', 'text'), { ok: true, hex: 'c3a9' });
  // Text + NUL appends trailing 0x00
  assert.deepEqual(parseInput('hi', 'text_nul'), { ok: true, hex: '686900' });
  assert.deepEqual(parseInput('', 'text_nul'), { ok: true, hex: '00' });
  // Base64 (padded, unpadded, whitespace-tolerant)
  assert.deepEqual(parseInput('bW9jaw==', 'b64'), { ok: true, hex: '6d6f636b' });
  assert.deepEqual(parseInput('bW9jaw', 'b64'), { ok: true, hex: '6d6f636b' });
  assert.deepEqual(parseInput(' AQID ', 'b64'), { ok: true, hex: '010203' });
  assert.equal(parseInput('***', 'b64').ok, false);
  assert.equal(parseInput('abcde', 'b64').ok, false);
  // Hex accepts C / Python / JSON array punctuation
  assert.deepEqual(parseInput('{0x01, 0xa0, 0xff};', 'hex'), { ok: true, hex: '01a0ff' });
  assert.deepEqual(parseInput('[0xde, 0xad]', 'hex'), { ok: true, hex: 'dead' });
});
