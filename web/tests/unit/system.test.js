import { test } from 'node:test';
import assert from 'node:assert/strict';
import { buildInfoRows, heapRows, fsRows, psramRows, fetchArena, restartText, REBOOT_CONFIRM } from '../../js/settings/system.js';
import { firmwareStatusRows } from '../../js/settings/firmware.js';

const heap = {
  arena: { bytes: 163840, used: 18016, peak: 133768, free_bytes: 145824, largest_free: 55120,
           free_blocks: 9, alloc_fails: 2, alloc_fail_last: 192 },
  objects: { table: { n: 10, bytes: 3000 }, short_string: { n: 50, bytes: 5000 }, upvalue: { n: 0, bytes: 0 }, total: 8000 },
  tables: [{ name: 'registry', bytes: 2048 }],
  threads: [],
};

test('heap rows: used, fragmentation, failures, objects by size', () => {
  const rows = Object.fromEntries(heapRows(heap));
  assert.equal(rows.Used, '17.6 KB of 160.0 KB (peak 130.6 KB)');
  assert.match(rows['Largest free block'], /^53\.8 KB of 142\.4 KB free, in 9 pieces$/);
  assert.equal(rows['Failed allocations'], '2 (last 192 B)');
  assert.ok(rows.Objects.startsWith('short string 4.9 KB (50)'), rows.Objects);   // largest first, empty types left out
  assert.equal(rows['Largest tables'], 'registry 2.0 KB');
  assert.equal(rows.Coroutines, 'none');
});

test('the arena is fetched 1 KB at a time, in order', async () => {
  const calls = [];
  const ws = { call: async (op, p) => { calls.push(p.offset); return { size: 2500, base: 7, header: 16, hex: 'ab'.repeat(Math.min(1024, 2500 - p.offset)) }; } };
  const a = await fetchArena(ws);
  assert.deepEqual(calls, [0, 1024, 2048]);
  assert.equal(a.hex.length, 5000);
  assert.deepEqual([a.base, a.header, a.size], [7, 16, 2500]);
});

test('reboot confirm says a requested reboot starts the list', () => {
  assert.match(REBOOT_CONFIRM, /start again on this reboot/);
  assert.match(REBOOT_CONFIRM, /watchdog reset/);
  assert.match(REBOOT_CONFIRM, /second reset/);
});

test('what a VM rebuild did, in words', () => {
  assert.equal(restartText({ stopped: 0, resumed: 0, before: 17560, after: 15640, largest_free_before: 61640, largest_free: 144000 }),
    'Lua VM rebuilt: 0 script(s) stopped; arena 17.1 KB → 15.3 KB, largest free block 60.2 KB → 140.6 KB.');
  assert.match(restartText({ stopped: 2, resumed: 2, before: 1, after: 1 }), /2 script\(s\) stopped and started again/);
});

test('LittleFS rows format used, free, and filesystem size from fs.info or /api/fs', () => {
  const fromOp = Object.fromEntries(fsRows({ mounted: true, size: 1228800, used: 450560, free: 778240, block_size: 4096 }));
  assert.equal(fromOp.Used, '440.0 KB (36.7%)');
  assert.equal(fromOp.Free, '760.0 KB (63.3%)');
  assert.equal(fromOp['Filesystem size'], '1.17 MB (300 × 4 KB blocks)');

  const fromApi = Object.fromEntries(fsRows({ total: 1228800, free: 819200, block: 4096 }));
  assert.equal(fromApi.Used, '400.0 KB (33.3%)');
  assert.equal(fromApi.Free, '800.0 KB (66.7%)');

  const unmounted = Object.fromEntries(fsRows({ mounted: false, size: 0 }));
  assert.equal(unmounted.Status, 'not mounted');
});

test('PSRAM rows appear only when detected and format size, free, and cache', () => {
  assert.deepEqual(psramRows(null), []);
  assert.deepEqual(psramRows({ present: false, size: 0 }), []);

  const rows = Object.fromEntries(psramRows({
    present: true,
    cs_pin: 47,
    size: 8388608,
    used: 430104,
    free: 7958480,
    largest_free: 7958480,
    alloc_count: 1,
    cache_count: 1,
    cache_bytes: 430080,
  }));
  assert.equal(rows.Used, '420.0 KB (5.1%)');
  assert.equal(rows.Free, '7.59 MB (94.9%) · largest block 7.59 MB');
  assert.equal(rows['Total size'], '8.00 MB (GP47)');
  assert.equal(rows.Allocations, '1 active');
  assert.equal(rows['Image cache'], '1 entry (420.0 KB)');
});

test('build info rows surface architecture-tagged build number and toolchain details', () => {
  assert.deepEqual(buildInfoRows(null), []);
  const rows = Object.fromEntries(buildInfoRows({
    board: 'adafruit_fruit_jam',
    arch: 'rp2350-riscv',
    version: '2.0.4384',
    build_number: '2.0.4384-rp2350-riscv+8d4844b',
    uptime_ms: 3665000,
    build: {
      number: '2.0.4384-rp2350-riscv+8d4844b',
      arch: 'rp2350-riscv',
      cpu: 'Hazard3 RV32IMAC',
      pex_arch: 'h3',
      git: '8d4844b',
      branch: 'dev',
      date: '2026-12-28T21:30:00Z',
      compiler: 'GCC 16.1.0',
      sdk: 'Pico SDK 2.3.0',
      type: 'Release',
    },
  }));
  assert.equal(rows['Build number'], '2.0.4384-rp2350-riscv+8d4844b');
  assert.equal(rows.Version, '2.0.4384');
  assert.equal(rows.Architecture, 'rp2350-riscv (Hazard3 RV32IMAC)');
  assert.equal(rows.Board, 'adafruit_fruit_jam');
  assert.equal(rows['PEX target'], 'h3');
  assert.equal(rows['Git commit'], '8d4844b (dev)');
  assert.equal(rows.Built, '2026-12-28T21:30:00Z');
  assert.equal(rows.Toolchain, 'GCC 16.1.0 · Pico SDK 2.3.0 · Release');
  assert.equal(rows.Uptime, '1 h 1 min');

  // Legacy firmware without build object still degrades gracefully.
  const legacy = Object.fromEntries(buildInfoRows({
    firmware: 'btgw-esp32c5',
    board: 'esp32c5',
    version: '2.0.4370',
    uptime_ms: 45000,
  }));
  assert.equal(legacy['Build number'], undefined);
  assert.equal(legacy.Version, '2.0.4370');
  assert.equal(legacy.Board, 'esp32c5');
  assert.equal(legacy.Uptime, '45 s');
});

test('firmware status rows show build number, architecture, and per-slot architectures', () => {
  const rows = Object.fromEntries(firmwareStatusRows(
    { active: 'B', version: '2.0.4384', other_version: '2.0.4380', arch: 'rp2350-riscv', other_arch: 'rp2350-arm', buy_pending: false, c6_ok: true },
    {
      board: 'adafruit_fruit_jam',
      arch: 'rp2350-riscv',
      version: '2.0.4384',
      build_number: '2.0.4384-rp2350-riscv+8d4844b',
      uptime_ms: 7200000,
      assets: 1,
      clients: 2,
      build: { number: '2.0.4384-rp2350-riscv+8d4844b', arch: 'rp2350-riscv', cpu: 'Hazard3 RV32IMAC', git: '8d4844b', branch: 'dev', date: '2026-12-28T21:30:00Z' },
    },
  ));
  assert.equal(rows['Build number'], '2.0.4384-rp2350-riscv+8d4844b');
  assert.equal(rows.Architecture, 'rp2350-riscv (Hazard3 RV32IMAC)');
  assert.equal(rows.Board, 'adafruit_fruit_jam');
  assert.equal(rows.Version, '2.0.4384 (slot B · rp2350-riscv)');
  assert.equal(rows['Other slot'], '2.0.4380 (rp2350-arm)');
  assert.equal(rows['Git commit'], '8d4844b (dev)');
  assert.equal(rows.Built, '2026-12-28T21:30:00Z');
});
