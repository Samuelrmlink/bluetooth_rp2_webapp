import test from 'node:test';
import assert from 'node:assert/strict';

import {
  UF2_BLOCK_SIZE,
  UF2_FAMILY,
  buildUf2,
  parseUf2,
  extractAddressRange,
  patchUf2WithLfs,
} from '../js/uf2.js';
import {
  PICOBOOT_VID,
  PICOBOOT_PID_RP2350,
  PICOBOOT_MAGIC,
  PC_CMD,
  PicobootFlasher,
} from '../js/picoboot.js';
import {
  ESP_PART_TABLE_OFFSET,
  parseEspPartitionTable,
  patchEspMergedBinWithLfs,
  EspRomFlasher,
} from '../js/esp_flasher.js';
import { ESP_CMD, ESP_DIR_RESP, slipEncode, SlipDecoder } from '../js/esp_slip.js';
import { isLfsWasmAvailable, injectFilesIntoLfs } from '../js/lfs_wasm.js';

function buildEspPartitionTable(entries) {
  const buf = new Uint8Array(0xc00);
  buf.fill(0xff);
  const dv = new DataView(buf.buffer);
  const enc = new TextEncoder();
  let off = 0;
  for (const e of entries) {
    buf[off] = 0xaa;
    buf[off + 1] = 0x50;
    buf[off + 2] = e.type;
    buf[off + 3] = e.subtype;
    dv.setUint32(off + 4, e.offset, true);
    dv.setUint32(off + 8, e.size, true);
    buf.fill(0, off + 12, off + 28);
    const nb = enc.encode(e.name).subarray(0, 15);
    buf.set(nb, off + 12);
    dv.setUint32(off + 28, e.flags || 0, true);
    off += 32;
  }
  // MD5 sentinel marker
  buf[off] = 0xeb;
  buf[off + 1] = 0xeb;
  return buf;
}

test('extractAddressRange + patchUf2WithLfs sparse UF2 round-trip skips 0xFF pages and renumbers blocks', () => {
  const lfsBase = 0x10250000;
  const lfsSize = 16 * 1024; // 4 x 4KB sectors (64 x 256B pages)

  // Original factory UF2: partition table + app + old LittleFS block
  const pt = new Uint8Array(256).fill(0xaa);
  const app = new Uint8Array(512).fill(0xbb);
  const oldLfs = new Uint8Array(lfsSize).fill(0xff);
  oldLfs.fill(0x12, 0, 512);
  oldLfs.fill(0x34, 4096, 4352);

  const origUf2 = buildUf2([
    { addr: 0x10000000, data: pt, familyId: UF2_FAMILY.ABSOLUTE },
    { addr: 0x10010000, data: app, familyId: UF2_FAMILY.ABSOLUTE },
    { addr: lfsBase, data: oldLfs, familyId: UF2_FAMILY.ABSOLUTE },
  ]);

  const extracted = extractAddressRange(origUf2, lfsBase, lfsSize, UF2_FAMILY.ABSOLUTE);
  assert.deepEqual(extracted.data, oldLfs);

  // Build new sparse LittleFS image: only 3 non-0xFF pages out of 64!
  const newLfs = new Uint8Array(lfsSize).fill(0xff);
  for (let i = 0; i < 256; i++) newLfs[i] = (i * 3) & 0xff;               // page 0
  for (let i = 0; i < 256; i++) newLfs[4096 + i] = (0xa0 + (i & 0x3f));   // page 16
  for (let i = 0; i < 256; i++) newLfs[12288 + i] = (0x50 + (i & 0x1f));  // page 48

  const patchedUf2 = patchUf2WithLfs(origUf2, lfsBase, newLfs, UF2_FAMILY.ABSOLUTE);
  // Expect 1 (PT) + 2 (App) + 3 (sparse LFS pages) = 6 blocks total!
  const nBlocks = patchedUf2.length / UF2_BLOCK_SIZE;
  assert.equal(nBlocks, 6, `Expected 6 sparse UF2 blocks, got ${nBlocks}`);

  // Verify blockNo / numBlocks sequential across entire UF2
  const dv = new DataView(patchedUf2.buffer);
  for (let i = 0; i < nBlocks; i++) {
    const off = i * UF2_BLOCK_SIZE;
    assert.equal(dv.getUint32(off + 20, true), i);
    assert.equal(dv.getUint32(off + 24, true), nBlocks);
  }

  // Verify non-LFS regions intact and LittleFS recovered byte-for-byte
  const parsed = parseUf2(patchedUf2, { targetMcu: 'rp2350' });
  assert.deepEqual(parsed.segments[0].data, pt);
  assert.deepEqual(parsed.segments[1].data, app);

  const recovered = extractAddressRange(patchedUf2, lfsBase, lfsSize, UF2_FAMILY.ABSOLUTE);
  assert.equal(recovered.foundBlocks, 3);
  assert.deepEqual(recovered.data, newLfs);
});

test('PicobootFlasher merges extraEraseRanges for sparse LittleFS sectors', async () => {
  const erases = [];
  const mockDevice = {
    vendorId: PICOBOOT_VID,
    productId: PICOBOOT_PID_RP2350,
    productName: 'RP2350 Boot',
    opened: false,
    configuration: {
      interfaces: [{
        interfaceNumber: 0,
        alternates: [{
          alternateSetting: 0,
          interfaceClass: 0xff,
          interfaceSubclass: 0x00,
          interfaceProtocol: 0x01,
          endpoints: [
            { type: 'bulk', direction: 'out', endpointNumber: 1 },
            { type: 'bulk', direction: 'in', endpointNumber: 2 },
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
        if (u8[8] === PC_CMD.FLASH_ERASE) {
          const dv = new DataView(u8.buffer, u8.byteOffset);
          erases.push({ addr: dv.getUint32(16, true), size: dv.getUint32(20, true) });
        }
      }
      return { status: 'ok', bytesWritten: u8.length };
    },
    async transferIn() {
      return { status: 'ok', data: new DataView(new ArrayBuffer(0)) };
    },
  };

  const uf2 = buildUf2([
    { addr: 0x10000000, data: new Uint8Array(256).fill(0x42), familyId: UF2_FAMILY.ABSOLUTE },
    { addr: 0x10250000, data: new Uint8Array(256).fill(0x77), familyId: UF2_FAMILY.ABSOLUTE },
  ]);

  const pb = new PicobootFlasher();
  await pb.connect({ device: mockDevice });
  await pb.flashUf2(uf2, {
    reboot: false,
    extraEraseRanges: [{ addr: 0x10250000, size: 16384 }],
  });

  // Sector at 0x10000000 (4KB) + coalesced full LittleFS erase 0x10250000 (16KB)
  assert.deepEqual(erases, [
    { addr: 0x10000000, size: 4096 },
    { addr: 0x10250000, size: 16384 },
  ]);
});

test('parseEspPartitionTable + patchEspMergedBinWithLfs round-trip on realistic ESP32 partition table', () => {
  const ptBin = buildEspPartitionTable([
    { name: 'nvs',      type: 0x01, subtype: 0x02, offset: 0x9000,  size: 0x6000 },
    { name: 'otadata',  type: 0x01, subtype: 0x00, offset: 0xf000,  size: 0x2000 },
    { name: 'ota_0',    type: 0x00, subtype: 0x10, offset: 0x10000, size: 0x20000 },
    { name: 'littlefs', type: 0x01, subtype: 0x81, offset: 0x30000, size: 0x8000 },
    { name: 'pex',      type: 0x01, subtype: 0x82, offset: 0x38000, size: 0x8000 },
  ]);

  const merged = new Uint8Array(0x40000).fill(0xff);
  merged.fill(0xe9, 0x2000, 0x2100); // bootloader
  merged.set(ptBin, ESP_PART_TABLE_OFFSET);
  merged.fill(0x5a, 0x10000, 0x10400); // app
  merged.fill(0x99, 0x38000, 0x38200); // pex

  const table = parseEspPartitionTable(merged);
  assert.equal(table.partitions.length, 5);
  assert.equal(table.app?.name, 'ota_0');
  assert.equal(table.littlefs?.name, 'littlefs');
  assert.equal(table.littlefs?.offset, 0x30000);
  assert.equal(table.littlefs?.size, 0x8000);
  assert.equal(table.pex?.offset, 0x38000);

  const lfsPayload = new Uint8Array(0x4000);
  for (let i = 0; i < lfsPayload.length; i++) lfsPayload[i] = (i * 7) & 0xff;

  const patched = patchEspMergedBinWithLfs(merged, lfsPayload);
  assert.equal(patched.length, merged.length);
  assert.deepEqual(patched.subarray(0x30000, 0x34000), lfsPayload);
  // Remainder of littlefs partition is erased 0xFF, and pex partition is untouched
  assert.equal(patched[0x34000], 0xff);
  assert.equal(patched[0x38000], 0x99);
  assert.equal(patched[0x10000], 0x5a);

  // Oversized LittleFS image must be rejected
  assert.throws(
    () => patchEspMergedBinWithLfs(merged, new Uint8Array(0x9000)),
    /exceeds ESP32 partition size/i,
  );
});

test('EspRomFlasher.flashRegions flashes multiple regions in one session', async () => {
  const seenOps = [];
  const flashBegins = [];
  const dec = new SlipDecoder();
  const pendingResponses = [];
  let waitResolver = null;

  const pushResp = (op) => {
    const resp = new Uint8Array(12);
    resp[0] = ESP_DIR_RESP;
    resp[1] = op;
    new DataView(resp.buffer).setUint16(2, 4, true);
    const frame = slipEncode(resp);
    if (waitResolver) {
      const r = waitResolver;
      waitResolver = null;
      r({ value: frame, done: false });
    } else {
      pendingResponses.push(frame);
    }
  };

  const mockPort = {
    getInfo: () => ({ usbVendorId: 0x303a, usbProductId: 0x1001 }),
    async open() {},
    async close() {},
    async setSignals() {},
    writable: {
      getWriter() {
        return {
          async write(bytes) {
            for (const f of dec.feed(bytes)) {
              const op = f[1];
              seenOps.push(op);
              if (op === ESP_CMD.FLASH_BEGIN) {
                const dv = new DataView(f.buffer, f.byteOffset);
                flashBegins.push({ eraseSize: dv.getUint32(8, true), offset: dv.getUint32(20, true) });
              }
              pushResp(op);
            }
          },
          releaseLock() {},
        };
      },
    },
    readable: {
      getReader() {
        return {
          async read() {
            if (pendingResponses.length) return { value: pendingResponses.shift(), done: false };
            return new Promise((resolve) => { waitResolver = resolve; });
          },
          async cancel() {
            if (waitResolver) {
              const r = waitResolver;
              waitResolver = null;
              r({ value: undefined, done: true });
            }
          },
          releaseLock() {},
        };
      },
    },
  };

  const flasher = new EspRomFlasher();
  flasher.port = mockPort;
  flasher.isUsbJtag = true;
  flasher.chipName = 'ESP32-C5';
  flasher._startReader();

  const res = await flasher.flashRegions([
    { offset: 0x10000, data: new Uint8Array(1024).fill(0xaa), label: 'app' },
    { offset: 0x30000, data: new Uint8Array(512).fill(0xbb), label: 'littlefs' },
  ], { compress: false, verifyMd5: false, reboot: false });

  await flasher.disconnect();

  assert.equal(res.regions.length, 2);
  assert.equal(res.totalWrittenBytes, 1536);
  assert.equal(seenOps.filter((op) => op === ESP_CMD.SPI_ATTACH).length, 1);
  assert.deepEqual(flashBegins, [
    { eraseSize: 4096, offset: 0x10000 },
    { eraseSize: 4096, offset: 0x30000 },
  ]);
});

test('isLfsWasmAvailable gracefully returns false on 404 and injectFilesIntoLfs handles mock WASM', async () => {
  const avail = await isLfsWasmAvailable({
    wasmUrl: './wasm/lfs.wasm',
    fetchImpl: async () => ({ ok: false, status: 404 }),
  });
  assert.equal(avail, false);

  // Exercise injectFilesIntoLfs with a mock WASM instance to verify transfer & unmount flow
  const mem = new WebAssembly.Memory({ initial: 2 });
  let mounted = false;
  const written = [];
  const imgBuf = new Uint8Array(4 * 4096).fill(0xff);
  const mockWasm = {
    exports: {
      memory: mem,
      lfs_shim_buf: () => 1024,
      lfs_shim_buf_size: () => 4096,
      lfs_shim_mount: (bs, bc) => {
        assert.equal(bs, 4096);
        assert.equal(bc, 4);
        mounted = true;
        return 0;
      },
      lfs_shim_write_file: (pathPtr, dataPtr, len) => {
        const u8 = new Uint8Array(mem.buffer);
        let end = pathPtr;
        while (u8[end] !== 0) end++;
        const path = new TextDecoder().decode(u8.subarray(pathPtr, end));
        const data = u8.slice(dataPtr, dataPtr + len);
        written.push({ path, text: new TextDecoder().decode(data) });
        imgBuf[0] = 0x55; // mark modified
        return 0;
      },
      lfs_shim_unmount: () => { mounted = false; return 0; },
    },
    setImage(buf) { imgBuf.set(buf); },
    getImage: () => imgBuf,
  };

  const out = await injectFilesIntoLfs(
    new Uint8Array(4 * 4096).fill(0xff),
    [{ path: 'cfg/hostname.json', bytes: '{"name":"injected"}' }],
    { blockSize: 4096, wasmInstance: mockWasm },
  );
  assert.equal(mounted, false);
  assert.deepEqual(written, [{ path: 'cfg/hostname.json', text: '{"name":"injected"}' }]);
  assert.equal(out[0], 0x55);
});
