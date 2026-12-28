import test from 'node:test';
import assert from 'node:assert/strict';

import {
  UF2_BLOCK_SIZE,
  UF2_FAMILY,
  UF2_FLAG_NOT_MAIN_FLASH,
  buildUf2,
  parseUf2,
  planFlashOps,
} from '../js/uf2.js';
import {
  PICOBOOT_MAGIC,
  PICOBOOT_VID,
  PICOBOOT_PID_RP2350,
  PC_CMD,
  EXCLUSIVE_MODE,
  REBOOT2_FLAG_NORMAL,
  encodeExclusiveCmd,
  encodeExitXipCmd,
  encodeFlashEraseCmd,
  encodeWriteCmd,
  encodeRebootRp2040Cmd,
  encodeReboot2Rp2350Cmd,
  parsePicobootStatus,
  PicobootFlasher,
} from '../js/picoboot.js';

test('UF2 parser handles multi-segment RP2350 provision UF2 (PT + App + CYW43)', () => {
  const pt = new Uint8Array(512).fill(0xaa);
  const app = new Uint8Array(1024);
  for (let i = 0; i < app.length; i++) app[i] = i & 0xff;
  const blob = new Uint8Array(768).fill(0x55);

  const uf2 = buildUf2([
    { addr: 0x10000000, data: pt, familyId: UF2_FAMILY.ABSOLUTE },
    { addr: 0x10002000, data: app, familyId: UF2_FAMILY.ABSOLUTE },
    { addr: 0x10200000, data: blob, familyId: UF2_FAMILY.ABSOLUTE },
  ]);

  const parsed = parseUf2(uf2, { targetMcu: 'rp2350' });
  assert.equal(parsed.segments.length, 3);
  assert.equal(parsed.segments[0].addr, 0x10000000);
  assert.equal(parsed.segments[0].data.length, 512);
  assert.equal(parsed.segments[1].addr, 0x10002000);
  assert.deepEqual(parsed.segments[1].data, app);
  assert.equal(parsed.segments[2].addr, 0x10200000);
  assert.equal(parsed.segments[2].data.length, 768);
  assert.equal(parsed.totalBytes, 512 + 1024 + 768);

  const plan = planFlashOps(parsed.segments);
  // 0x10000000 (512B -> sector 0x10000000..0x10001000), 0x10002000 (sector 0x10002000..0x10003000), 0x10200000 (sector 0x10200000..0x10201000)
  assert.equal(plan.erases.length, 3);
  assert.deepEqual(plan.erases[0], { addr: 0x10000000, size: 4096 });
  assert.deepEqual(plan.erases[1], { addr: 0x10002000, size: 4096 });
  assert.deepEqual(plan.erases[2], { addr: 0x10200000, size: 4096 });
  assert.equal(plan.totalEraseBytes, 12288);
  assert.equal(plan.writes[0].data.length % 256, 0);
});

test('UF2 parser filters by target MCU family and skips NOT_MAIN_FLASH blocks', () => {
  const rp2040Block = buildUf2([{ addr: 0x10000000, data: new Uint8Array(256).fill(0x11), familyId: UF2_FAMILY.RP2040 }]);
  const rp2350Block = buildUf2([{ addr: 0x10000000, data: new Uint8Array(256).fill(0x22), familyId: UF2_FAMILY.RP2350_ARM_S }]);
  const ignoredBlock = buildUf2([{ addr: 0x10000400, data: new Uint8Array(256).fill(0x33), familyId: UF2_FAMILY.RP2350_ARM_S }]);
  new DataView(ignoredBlock.buffer).setUint32(8, UF2_FLAG_NOT_MAIN_FLASH, true);

  const combined = new Uint8Array(rp2040Block.length + rp2350Block.length + ignoredBlock.length);
  combined.set(rp2040Block, 0);
  combined.set(rp2350Block, rp2040Block.length);
  combined.set(ignoredBlock, rp2040Block.length + rp2350Block.length);

  const p2350 = parseUf2(combined, { targetMcu: 'rp2350' });
  assert.equal(p2350.acceptedBlocks, 1);
  assert.equal(p2350.skippedBlocks, 2);
  assert.equal(p2350.segments[0].data[0], 0x22);

  const p2040 = parseUf2(combined, { targetMcu: 'rp2040' });
  assert.equal(p2040.acceptedBlocks, 1);
  assert.equal(p2040.segments[0].data[0], 0x11);
});

test('UF2 parser rejects corrupt magic and unaligned lengths', () => {
  assert.throws(() => parseUf2(new Uint8Array(100)), /multiple of 512/i);
  const bad = new Uint8Array(UF2_BLOCK_SIZE);
  assert.throws(() => parseUf2(bad), /Invalid UF2 magic/i);
});

test('PICOBOOT command packet encoding and alignment checks', () => {
  const ex = encodeExclusiveCmd(7, EXCLUSIVE_MODE.EXCLUSIVE_AND_EJECT);
  const dvEx = new DataView(ex.buffer);
  assert.equal(ex.length, 32);
  assert.equal(dvEx.getUint32(0, true), PICOBOOT_MAGIC);
  assert.equal(dvEx.getUint32(4, true), 7);
  assert.equal(ex[8], PC_CMD.EXCLUSIVE_ACCESS);
  assert.equal(ex[9], 1);
  assert.equal(ex[16], 2);

  const xip = encodeExitXipCmd(8);
  assert.equal(xip[8], PC_CMD.EXIT_XIP);
  assert.equal(xip[9], 0);

  const er = encodeFlashEraseCmd(9, 0x10002000, 0x4000);
  const dvEr = new DataView(er.buffer);
  assert.equal(er[8], PC_CMD.FLASH_ERASE);
  assert.equal(dvEr.getUint32(16, true), 0x10002000);
  assert.equal(dvEr.getUint32(20, true), 0x4000);
  assert.throws(() => encodeFlashEraseCmd(9, 0x10000100, 0x1000), /4 KB alignment/);

  const wr = encodeWriteCmd(10, 0x10002100, 512);
  const dvWr = new DataView(wr.buffer);
  assert.equal(wr[8], PC_CMD.WRITE);
  assert.equal(dvWr.getUint32(12, true), 512);
  assert.equal(dvWr.getUint32(16, true), 0x10002100);
  assert.equal(dvWr.getUint32(20, true), 512);
  assert.throws(() => encodeWriteCmd(10, 0x10002010, 256), /256 B alignment/);

  const rb2040 = encodeRebootRp2040Cmd(11, 300);
  assert.equal(rb2040[8], PC_CMD.REBOOT);
  assert.equal(new DataView(rb2040.buffer).getUint32(24, true), 300);

  const rb2350 = encodeReboot2Rp2350Cmd(12, 250, REBOOT2_FLAG_NORMAL);
  assert.equal(rb2350[8], PC_CMD.REBOOT2);
  assert.equal(rb2350[9], 16);
  assert.equal(new DataView(rb2350.buffer).getUint32(20, true), 250);

  const stBuf = new ArrayBuffer(16);
  const stDv = new DataView(stBuf);
  stDv.setUint32(0, 12, true);
  stDv.setUint32(4, 5, true);
  stDv.setUint8(8, PC_CMD.FLASH_ERASE);
  stDv.setUint8(9, 0);
  const st = parsePicobootStatus(stDv);
  assert.equal(st.statusName, 'BAD_ALIGNMENT');
  assert.equal(st.cmdId, PC_CMD.FLASH_ERASE);
});

test('PicobootFlasher executes full mock USB flash sequence', async () => {
  const cmds = [];
  const writtenChunks = [];
  const mockDevice = {
    vendorId: PICOBOOT_VID,
    productId: PICOBOOT_PID_RP2350,
    productName: 'RP2350 Boot',
    opened: false,
    configuration: {
      interfaces: [{
        interfaceNumber: 1,
        alternates: [{
          alternateSetting: 0,
          interfaceClass: 0xff,
          interfaceSubclass: 0x00,
          interfaceProtocol: 0x01,
          endpoints: [
            { type: 'bulk', direction: 'out', endpointNumber: 3 },
            { type: 'bulk', direction: 'in', endpointNumber: 4 },
          ],
        }],
      }],
    },
    async open() { this.opened = true; },
    async close() { this.opened = false; },
    async selectConfiguration() {},
    async claimInterface() {},
    async releaseInterface() {},
    async clearHalt() {},
    async controlTransferOut() { return { status: 'ok' }; },
    async transferOut(_ep, data) {
      const u8 = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
      if (u8.length === 32 && new DataView(u8.buffer, u8.byteOffset).getUint32(0, true) === PICOBOOT_MAGIC) {
        cmds.push(u8[8]);
      } else if (u8.length > 0) {
        writtenChunks.push(u8.slice());
      }
      return { status: 'ok', bytesWritten: u8.length };
    },
    async transferIn() {
      return { status: 'ok', data: new DataView(new ArrayBuffer(0)) };
    },
  };

  const uf2 = buildUf2([{ addr: 0x10000000, data: new Uint8Array(512).fill(0x42), familyId: UF2_FAMILY.RP2350_ARM_S }]);
  const flasher = new PicobootFlasher();
  await flasher.connect({ device: mockDevice });
  const res = await flasher.flashUf2(uf2, { reboot: true });

  assert.equal(res.mcu, 'rp2350');
  assert.equal(res.writtenBytes, 512);
  assert.deepEqual(cmds, [
    PC_CMD.EXCLUSIVE_ACCESS,
    PC_CMD.EXIT_XIP,
    PC_CMD.FLASH_ERASE,
    PC_CMD.WRITE,
    PC_CMD.REBOOT2,
  ]);
  assert.equal(writtenChunks.length, 1);
  assert.equal(writtenChunks[0].length, 512);
  assert.equal(writtenChunks[0][0], 0x42);
});
