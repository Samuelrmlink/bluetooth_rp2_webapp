import test from 'node:test';
import assert from 'node:assert/strict';

import {
  SLIP_END,
  SLIP_ESC,
  SLIP_ESC_END,
  SLIP_ESC_ESC,
  ESP_CMD,
  ESP_DIR_REQ,
  ESP_DIR_RESP,
  ESP_CHIP_BY_ID,
  ESP_CHIP_BY_MAGIC,
  slipEncode,
  SlipDecoder,
  espChecksum,
  cmdSync,
  cmdFlashBegin,
  cmdFlashData,
  cmdFlashDeflBegin,
  cmdFlashDeflData,
  cmdSpiFlashMd5,
  parseEspResponse,
  parseMd5Response,
  parseSecurityInfoChipId,
  md5Hex,
} from '../js/esp_slip.js';
import { zlibCompress } from '../js/esp_flasher.js';

test('SLIP encoder/decoder round-trips special escape bytes across fragmented reads', () => {
  const original = new Uint8Array([0x01, SLIP_END, 0x02, SLIP_ESC, 0x03, SLIP_ESC_END, SLIP_ESC_ESC, 0xff]);
  const encoded = slipEncode(original);
  assert.equal(encoded[0], SLIP_END);
  assert.equal(encoded[encoded.length - 1], SLIP_END);

  // Prefix with noise bytes and feed 2 bytes at a time
  const stream = new Uint8Array([0xaa, 0xbb, ...encoded, 0xcc]);
  const dec = new SlipDecoder();
  const got = [];
  for (let i = 0; i < stream.length; i += 2) {
    got.push(...dec.feed(stream.subarray(i, i + 2)));
  }
  assert.equal(got.length, 1);
  assert.deepEqual(got[0], original);
});

test('ESP XOR checksum and RFC 1321 MD5 test vectors', () => {
  assert.equal(espChecksum(new Uint8Array([])), 0xef);
  assert.equal(espChecksum(new Uint8Array([0xef])), 0x00);
  assert.equal(espChecksum(new Uint8Array([0x10, 0x20])), 0xef ^ 0x10 ^ 0x20);

  assert.equal(md5Hex(''), 'd41d8cd98f00b204e9800998ecf8427e');
  assert.equal(md5Hex('abc'), '900150983cd24fb0d6963f7d28e17f72');
  assert.equal(md5Hex('1234567890'), 'e807f1fcf82d132f9bb018ca6738a19f');
});

test('ESP ROM command builders encode SYNC, FLASH_DATA (0xFF pad), DEFL, and MD5 correctly', () => {
  const dec = new SlipDecoder();

  // SYNC
  const syncRaw = dec.feed(cmdSync())[0];
  assert.equal(syncRaw[0], ESP_DIR_REQ);
  assert.equal(syncRaw[1], ESP_CMD.SYNC);
  assert.equal(new DataView(syncRaw.buffer).getUint16(2, true), 36);
  assert.equal(syncRaw[8], 0x07);
  assert.equal(syncRaw[11], 0x20);
  assert.equal(syncRaw[12], 0x55);

  // FLASH_BEGIN
  const fbRaw = dec.feed(cmdFlashBegin(0x10000, 16, 1024, 0x0, 0))[0];
  assert.equal(fbRaw[1], ESP_CMD.FLASH_BEGIN);
  assert.equal(new DataView(fbRaw.buffer).getUint32(8, true), 0x10000);
  assert.equal(new DataView(fbRaw.buffer).getUint32(12, true), 16);

  // FLASH_DATA with odd padding to blockSize
  const data = new Uint8Array([0x11, 0x22, 0x33]);
  const fdRaw = dec.feed(cmdFlashData(data, 4, 8))[0];
  const dvFd = new DataView(fdRaw.buffer);
  assert.equal(fdRaw[1], ESP_CMD.FLASH_DATA);
  assert.equal(dvFd.getUint16(2, true), 16 + 8);
  assert.equal(dvFd.getUint32(8, true), 8); // sendLen
  assert.equal(dvFd.getUint32(12, true), 4); // seq
  assert.deepEqual(fdRaw.subarray(24, 32), new Uint8Array([0x11, 0x22, 0x33, 0xff, 0xff, 0xff, 0xff, 0xff]));
  assert.equal(dvFd.getUint32(4, true), espChecksum(fdRaw.subarray(24, 32)));

  // FLASH_DEFL_BEGIN + DATA
  const dbRaw = dec.feed(cmdFlashDeflBegin(0x8000, 3, 4096, 0x0, 0))[0];
  assert.equal(dbRaw[1], ESP_CMD.FLASH_DEFL_BEGIN);
  const ddRaw = dec.feed(cmdFlashDeflData(new Uint8Array([0x78, 0x9c, 0x03, 0x00]), 0))[0];
  assert.equal(ddRaw[1], ESP_CMD.FLASH_DEFL_DATA);

  // SPI_FLASH_MD5
  const md5Raw = dec.feed(cmdSpiFlashMd5(0x0, 4096))[0];
  assert.equal(md5Raw[1], ESP_CMD.SPI_FLASH_MD5);
  assert.equal(new DataView(md5Raw.buffer).getUint32(12, true), 4096);
});

test('ESP ROM response parser handles 4-byte ROM status, MD5 hex/bin, and C5/C6 chip IDs', () => {
  // 32 ASCII hex + 4-byte ROM status tail
  const hex = '900150983cd24fb0d6963f7d28e17f72';
  const pkt = new Uint8Array(8 + 36);
  const dv = new DataView(pkt.buffer);
  pkt[0] = ESP_DIR_RESP;
  pkt[1] = ESP_CMD.SPI_FLASH_MD5;
  dv.setUint16(2, 36, true);
  for (let i = 0; i < 32; i++) pkt[8 + i] = hex.charCodeAt(i);
  pkt[40] = 0; pkt[41] = 0; pkt[42] = 0; pkt[43] = 0;

  const parsed = parseEspResponse(pkt);
  assert.equal(parsed.status, 0);
  assert.equal(parseMd5Response(parsed), hex);

  // GET_SECURITY_INFO with chip_id = 23 (ESP32-C5)
  const sec = new Uint8Array(8 + 20 + 4);
  const sdv = new DataView(sec.buffer);
  sec[0] = ESP_DIR_RESP;
  sec[1] = ESP_CMD.GET_SECURITY_INFO;
  sdv.setUint16(2, 24, true);
  sdv.setUint32(8 + 12, 23, true);
  const secParsed = parseEspResponse(sec);
  assert.equal(parseSecurityInfoChipId(secParsed), 23);
  assert.equal(ESP_CHIP_BY_ID[23], 'ESP32-C5');
  assert.equal(ESP_CHIP_BY_ID[13], 'ESP32-C6');
  assert.equal(ESP_CHIP_BY_MAGIC[0x2ce0806f], 'ESP32-C6');
  assert.equal(ESP_CHIP_BY_MAGIC[0x1101406f], 'ESP32-C5');
});

test('zlibCompress produces valid RFC 1950 deflate stream', async () => {
  const input = new Uint8Array(4096).fill(0x41);
  const comp = await zlibCompress(input);
  assert.ok(comp instanceof Uint8Array);
  assert.equal(comp[0], 0x78); // zlib CMF byte
  assert.ok(comp.length < input.length / 4);
});
