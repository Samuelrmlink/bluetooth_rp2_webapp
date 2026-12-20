import test from 'node:test';
import assert from 'node:assert/strict';

import { parseCapture, exportRingCsv, CaptureParseError, CAPTURE_HEADER } from '../src/capture.js';
import { openSqlite, looksLikeSqlite, SqliteError } from '../src/sqlite.js';
import { parseCaptureDb } from '../src/capture-db.js';
import { decodePd } from '../src/pd-decode.js';
import { parseMencrypt, bootGen, checkFirmwareCompat, LEGACY_APP_CEILING } from '../src/mencrypt.js';

// --- Helper: build a minimal valid SQLite 3 database in memory --------------
function encodeVarint(n) {
  let v = BigInt(n);
  if (v < 0x80n) return [Number(v)];
  const parts = [];
  parts.unshift(Number(v & 0x7fn));
  v >>= 7n;
  while (v > 0n) {
    parts.unshift(Number((v & 0x7fn) | 0x80n));
    v >>= 7n;
  }
  return parts;
}

function encodeRecord(values) {
  const te = new TextEncoder();
  const types = [];
  const body = [];
  for (const val of values) {
    if (val === null || val === undefined) {
      types.push(...encodeVarint(0));
    } else if (typeof val === 'number' && Number.isInteger(val) && val >= -128 && val <= 127) {
      types.push(...encodeVarint(1));
      body.push(val & 0xff);
    } else if (typeof val === 'number') {
      types.push(...encodeVarint(7));
      const b = new ArrayBuffer(8);
      new DataView(b).setFloat64(0, val, false);
      body.push(...new Uint8Array(b));
    } else if (val instanceof Uint8Array) {
      types.push(...encodeVarint(12 + val.length * 2));
      body.push(...val);
    } else {
      const enc = te.encode(String(val));
      types.push(...encodeVarint(13 + enc.length * 2));
      body.push(...enc);
    }
  }
  const hdrLen = encodeVarint(types.length + 1); // fits in 1 byte for small records
  const hdr = [...encodeVarint(types.length + hdrLen.length), ...types];
  return new Uint8Array([...hdr, ...body]);
}

function buildLeafPage(pageSize, isPage1, records) {
  const page = new Uint8Array(pageSize);
  const dv = new DataView(page.buffer);
  const hdrOff = isPage1 ? 100 : 0;
  page[hdrOff] = 13; // table leaf B-tree page
  dv.setUint16(hdrOff + 3, records.length, false);
  let contentOff = pageSize;
  for (let i = 0; i < records.length; i++) {
    const rec = encodeRecord(records[i]);
    const cell = new Uint8Array([...encodeVarint(rec.length), ...encodeVarint(i + 1), ...rec]);
    contentOff -= cell.length;
    page.set(cell, contentOff);
    dv.setUint16(hdrOff + 8 + i * 2, contentOff, false);
  }
  dv.setUint16(hdrOff + 5, contentOff, false);
  return page;
}

function buildSqliteDb(tablesSpec) {
  const pageSize = 4096;
  const masterRows = tablesSpec.map((t, idx) => ['table', t.name, t.name, idx + 2, t.sql]);
  const p1 = buildLeafPage(pageSize, true, masterRows);
  const magic = 'SQLite format 3\0';
  for (let i = 0; i < magic.length; i++) p1[i] = magic.charCodeAt(i);
  const dv = new DataView(p1.buffer);
  dv.setUint16(16, pageSize, false);
  p1[18] = 1; p1[19] = 1; // format write/read versions
  dv.setUint32(56, 1, false); // UTF-8

  const out = new Uint8Array(pageSize * (1 + tablesSpec.length));
  out.set(p1, 0);
  tablesSpec.forEach((t, idx) => {
    out.set(buildLeafPage(pageSize, false, t.rows), pageSize * (idx + 1));
  });
  return out;
}

test('capture.js: neutral CSV parse, vendor rejection, and CSV export round-trip', () => {
  const sampleCsv = [
    '# km-offline v1 model=KM003C points=3 name=Bench Run 1',
    CAPTURE_HEADER,
    '0.000,5.012345,1.250000,6.265431,0.000100,0.000500',
    '0.100,9.000000,2.000000,18.000000,0.000200,0.001000',
    '0.200,20.000000,-0.500000,-10.000000,0.000250,0.001500',
  ].join('\n');

  const cap = parseCapture(sampleCsv);
  assert.equal(cap.points, 3);
  assert.equal(cap.meta.model, 'KM003C');
  assert.equal(cap.meta.name, 'Bench Run 1');
  assert.equal(cap.ring.vbusUv[0], 5_012_345);
  assert.equal(cap.ring.iUa[2], -500_000);
  assert.equal(cap.ring.energyNwh[2], 1_500_000);

  // Round-trip via exportRingCsv
  const exported = exportRingCsv(cap.ring, { format: 'neutral', model: 'KM003C', name: 'Bench Run 1' });
  const reparsed = parseCapture(exported);
  assert.equal(reparsed.points, 3);
  assert.equal(reparsed.ring.vbusUv[1], 9_000_000);
  assert.equal(reparsed.ring.iUa[2], -500_000);

  // Vendor dialect export format checks
  const pz3 = exportRingCsv(cap.ring, { format: 'powerz3' });
  assert.match(pz3, /^ElapsedTime,Unix,VBUS,IBUS,DP,DM,CC1,CC2,TEMP,CHARGE,ENERGY/);
  assert.throws(() => parseCapture(pz3), CaptureParseError);
});

test('sqlite.js + capture-db.js: reads ChargerLAB .db recorder database', () => {
  const dbBytes = buildSqliteDb([
    {
      name: 'session1',
      sql: 'CREATE TABLE session1(ElapsedTime TEXT, Unix REAL, VBUS REAL, IBUS REAL, DP REAL, DM REAL, CC1 REAL, CC2 REAL, TEMP REAL, CHARGE REAL, ENERGY REAL)',
      rows: [
        ['0:00:00.000', 1700000000.0, 5.05, 1.5, 0.6, 0.6, 1.2, 0.0, 31.5, 0.01, 0.05],
        ['0:00:01.000', 1700000001.0, 9.01, 2.2, 0.6, 0.6, 1.2, 0.0, 32.0, 0.02, 0.12],
      ],
    },
    {
      name: 'session1_param',
      sql: 'CREATE TABLE session1_param(name TEXT, Unix REAL, StartTime TEXT, SamplingRate TEXT)',
      rows: [['USB-C Test', 1700000000.0, '2026-01-01', '1.0']],
    },
  ]);

  assert.equal(looksLikeSqlite(dbBytes), true);
  const db = openSqlite(dbBytes);
  assert.equal(db.tables().length, 2);

  const cap = parseCaptureDb(dbBytes);
  assert.equal(cap.points, 2);
  assert.equal(cap.meta.name, 'USB-C Test');
  assert.equal(cap.meta.interval_ms, '1000');
  assert.equal(cap.ring.n, 2);
  assert.ok(Math.abs(cap.ring.valueAt(0, cap.ring.at(1)) - 9.01) < 1e-4);
  const tempIdx = cap.ring.channelIndex('temp');
  assert.ok(tempIdx >= 0);
  assert.ok(Math.abs(cap.ring.valueAt(tempIdx, cap.ring.at(1)) - 32.0) < 0.1);
});

test('sqlite.js + capture-db.js: reads ChargerLAB .sqlite PD analyzer database', () => {
  // Raw GoodCRC frame: 0x61 0x01 (type=1, rev=2, prole=Source)
  const rawPd = new Uint8Array([0x61, 0x01]);
  const dbBytes = buildSqliteDb([
    {
      name: 'pd_chart',
      sql: 'CREATE TABLE pd_chart(Time REAL, VBUS REAL, IBUS REAL, CC1 REAL, CC2 REAL)',
      rows: [
        [0.0, 5.0, 0.2, 1.65, 0.0],
        [0.5, 9.0, 1.8, 1.65, 0.0],
      ],
    },
    {
      name: 'pd_table',
      sql: 'CREATE TABLE pd_table(Time REAL, Vbus REAL, Ibus REAL, Raw BLOB)',
      rows: [[0.25, 5.0, 0.2, rawPd]],
    },
  ]);

  const cap = parseCaptureDb(dbBytes);
  assert.equal(cap.points, 2);
  assert.ok(cap.pd);
  assert.equal(cap.pd.n, 1);
  const ev = cap.pd.get(0);
  assert.equal(ev.dataHex, '6101');
  assert.equal(decodePd(ev).message, 'GoodCRC');

  assert.throws(() => openSqlite(new Uint8Array(10)), SqliteError);
});

test('mencrypt.js: Qt QDataStream parser & HW 2.1 vs 2.4 ceiling check', () => {
  const strings = ['hdr0', 'hdr1', 'hdr2', 'KM003C', '2.0.7', '2026-01-15', '1234abcd', String(0x72000), 'Initial release'];
  const parts = [];
  const pushU32 = (v) => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, v, false); parts.push(b); };
  pushU32(strings.length);
  for (const s of strings) {
    pushU32(s.length * 2);
    const b = new Uint8Array(s.length * 2);
    for (let i = 0; i < s.length; i++) {
      const code = s.charCodeAt(i);
      b[i * 2] = code >> 8;
      b[i * 2 + 1] = code & 0xff;
    }
    parts.push(b);
  }
  const body = new Uint8Array(64).fill(0x5a);
  pushU32(body.length);
  parts.push(body);
  const total = parts.reduce((n, p) => n + p.length, 0);
  const buf = new Uint8Array(total);
  let off = 0;
  for (const p of parts) { buf.set(p, off); off += p.length; }

  const fw = parseMencrypt(buf);
  assert.equal(fw.model, 'KM003C');
  assert.equal(fw.version, '2.0.7');
  assert.equal(fw.size, 0x72000);
  assert.equal(fw.crc, 0x1234abcd);
  assert.equal(bootGen('2.1'), 'legacy');
  assert.equal(bootGen('2.4'), 'current');

  // > LEGACY_APP_CEILING blocked on HW 2.1, allowed on HW 2.4
  assert.ok(fw.size > LEGACY_APP_CEILING);
  assert.match(checkFirmwareCompat(fw, { model: 'KM003C', hwVer: '2.1', isBootloader: false }), /legacy bootloader ceiling/);
  assert.equal(checkFirmwareCompat(fw, { model: 'KM003C', hwVer: '2.4', isBootloader: false }), '');
  assert.match(checkFirmwareCompat(fw, { model: 'KM001C', hwVer: '2.4', isBootloader: false }), /Firmware is for KM003C/);
});
