// Settings › SD card format arithmetic (js/sd-format.js), which mirrors
// src/log/sd_api.c.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { GIB, defaultFs, defaultCluster, alignSectors, derive, fmtBytes, fmtCluster, CLUSTERS } from '../../js/settings/sd-format.js';
import { sdRows } from '../../js/settings/sdcard.js';
import { createWsFsBackend } from '../../js/fs.js';

const CARD_64 = 62_537_072_640; // the bench card's CSD size
const CARD_32 = 31_914_983_424;
const CARD_8 = 7_948_206_080;
const CARD_256M = 255_852_544;

test('the default filesystem follows the SD classes: exFAT above 32 GiB', () => {
  assert.equal(defaultFs(CARD_64), 'exfat');
  assert.equal(defaultFs(CARD_32), 'fat32'); // a "32 GB" card is under 32 GiB
  assert.equal(defaultFs(CARD_8), 'fat32');
  assert.equal(defaultFs(33 * GIB), 'exfat');
});

test('default clusters: the SD formatter for exFAT, by size for FAT32', () => {
  assert.equal(defaultCluster('exfat', CARD_64), 131072);
  assert.equal(defaultCluster('exfat', CARD_32), 32768);
  assert.equal(defaultCluster('exfat', 512 * GIB), 262144);
  assert.equal(defaultCluster('fat32', CARD_64), 32768);
  assert.equal(defaultCluster('fat32', 2 * GIB), 16384);
  assert.equal(defaultCluster('fat32', 1e9), 8192);
  assert.equal(defaultCluster('fat32', CARD_256M), 4096);
  assert.equal(alignSectors(CARD_32), 8192);
  assert.equal(alignSectors(CARD_64), 32768);
});

test('every default is a choice FatFs takes, either filesystem, any card from 1 GB', () => {
  // Below ~260 MB even 4 KB clusters are too few for FAT32: said, not hidden.
  assert.match(derive('fat32', 4096, CARD_256M).why, /too few clusters/);
  for (const bytes of [1e9, CARD_8, CARD_32, CARD_64, 512 * GIB]) {
    for (const fs of ['fat32', 'exfat']) {
      const d = derive(fs, defaultCluster(fs, bytes), bytes);
      assert.ok(d.ok, `${fs} on ${bytes}: ${d.why}`);
      assert.ok(CLUSTERS[fs].includes(defaultCluster(fs, bytes)));
    }
  }
});

test('FAT32 needs enough clusters: a big cluster on a small card is refused', () => {
  const d = derive('fat32', 65536, CARD_256M);
  assert.equal(d.ok, false);
  assert.match(d.why, /too few clusters/);
  assert.equal(derive('fat32', 65536, CARD_64).ok, true);
  assert.equal(derive('exfat', 3000, CARD_64).ok, false);
});

test('what a format writes: FAT32 two FATs, exFAT one plus a bitmap', () => {
  const f = derive('fat32', 32768, CARD_64);
  // 62.5 GB / 32 KB = ~1.9 M clusters * 4 B * 2 FATs = ~15 MB
  assert.ok(f.fatBytes > 14e6 && f.fatBytes < 16e6, String(f.fatBytes));
  const e = derive('exfat', 131072, CARD_64);
  assert.ok(e.fatBytes > 1.8e6 && e.fatBytes < 2.0e6, String(e.fatBytes));
  assert.ok(e.writeSectors < f.writeSectors / 5);
  assert.ok(e.estSeconds < f.estSeconds);
});

test('formatting of sizes', () => {
  assert.equal(fmtBytes(CARD_64), '62.5 GB');
  assert.equal(fmtBytes(512), '512 B');
  assert.equal(fmtCluster(131072), '128 KB');
  assert.equal(fmtCluster(1048576), '1 MB');
});

test('sdRows displays mounted filesystem format, cluster size, sectors/cluster, and FAT geometry', () => {
  const rows = Object.fromEntries(sdRows({
    state: 'ok',
    mounted: true,
    fs: 'fat32',
    total: 31e9,
    free: 30e9,
    card: { type: 'SDHC', bytes: 31e9 },
    geom: {
      sector_bytes: 512,
      sectors_per_cluster: 64,
      cluster_bytes: 32768,
      clusters: 973568,
      fat_sectors: 7608,
      n_fats: 2,
    },
    bus: { type: 'spi', width: 1, clock_khz: 25000 },
  }));
  assert.equal(rows.Filesystem, 'FAT32');
  assert.match(rows.Cluster, /32 KB.*64 sectors\/cluster.*512 B\/sector/);
  assert.match(rows.Geometry, /973,568 clusters.*FAT.*× 2/);
  assert.equal(rows.Bus, 'SPI 1-bit · 25.0 MHz');
});

test('createWsFsBackend routes sdStatus, sdFormat, and sdBench over JSON-RPC', async () => {
  const calls = [];
  const fakeWs = {
    async call(op, params) {
      calls.push([op, params]);
      if (op === 'sd.status') return { ok: true, state: 'ok', mounted: true, fs: 'fat32', geom: { cluster_bytes: 32768 } };
      return { ok: true };
    },
  };
  const be = createWsFsBackend(fakeWs, { transport: 'ble' });
  const st = await be.sdStatus();
  assert.equal(st.ok, true);
  assert.equal(st.fs, 'fat32');
  assert.equal(st.geom.cluster_bytes, 32768);
  const fm = await be.sdFormat('fat32', 32768);
  assert.equal(fm.ok, true);
  const bm = await be.sdBench(10);
  assert.equal(bm.ok, true);
  assert.deepEqual(calls, [
    ['sd.status', {}],
    ['sd.format', { fs: 'fat32', cluster: 32768 }],
    ['sd.bench', { mb: 10 }],
  ]);
});

test('sdRows renders canonical ESP32 SPI status payload without CID', () => {
  const rows = Object.fromEntries(sdRows({
    state: 'ok',
    mounted: true,
    fs: 'fat32',
    total: 15_931_539_456,
    free: 15_000_000_000,
    card: { type: 'SDHC', bytes: 15_931_539_456 },
    geom: {
      sector_bytes: 512,
      sectors_per_cluster: 64,
      cluster_bytes: 32768,
      clusters: 486192,
      fat_sectors: 3800,
      n_fats: 2,
    },
    bus: { type: 'spi', width: 1, clock_khz: 12000 },
  }));
  assert.equal(rows.State, 'ready');
  assert.equal(rows.Filesystem, 'FAT32');
  assert.equal(rows['Made by'], null);
  assert.equal(rows.Bus, 'SPI 1-bit · 12.0 MHz');
  assert.match(rows.Space, /free of/);
});

test('sdRows shows pending bus switch and createWsFsBackend routes sdSetBus', async () => {
  const rows = Object.fromEntries(sdRows({
    state: 'ok',
    mounted: true,
    fs: 'fat32',
    total: 31e9,
    free: 30e9,
    bus: { type: 'sdio', width: 4, clock_khz: 25000, configured: 'spi', modes: ['sdio', 'spi'], reboot_required: true },
  }));
  assert.equal(rows.Bus, 'SDIO 4-bit · 25.0 MHz (reboot -> SPI)');

  const calls = [];
  const be = createWsFsBackend({
    async call(op, params) {
      calls.push([op, params]);
      return { ok: true, bus: params.bus, active: 'sdio', reboot_required: true };
    },
  }, { transport: 'ws' });
  const r = await be.sdSetBus('spi', true);
  assert.equal(r.ok, true);
  assert.deepEqual(calls, [['sd.set_bus', { bus: 'spi', reboot: true }]]);
});
