import { describe, it } from 'node:test';
import assert from 'node:assert/strict';

import {
  TIMESTAMP_FORMATS,
  timestampHeader,
  formatTimestamp,
  inferWallBaseMs,
  runExport,
} from '../src/log/export.js';
import { buildPdRowCells, formatExport } from '../src/pd-export.js';
import {
  GRAPH_EXPORT_PROFILES_PATH,
  GRAPH_EXPORT_STORAGE_KEY,
  GRAPH_EXPORT_CHANNELS,
  PD_EXPORT_STORAGE_KEY,
  defaultGraphExportProfile,
  normalizeGraphExportProfile,
  normalizeGraphExportProfiles,
  loadGraphExportProfiles,
  saveGraphExportProfiles,
  createGraphExportProfile,
  deleteGraphExportProfile,
  getActiveGraphExportProfile,
  resolveOrderedGraphChannels,
  defaultPdExportProfile,
  normalizePdExportProfiles,
  loadPdExportProfiles,
  savePdExportProfiles,
  createPdExportProfile,
  deletePdExportProfile,
  getActivePdExportProfile,
  resolvePdExportFields,
} from '../src/export-profiles.js';
import { PD_COLUMNS } from '../src/events-columns.js';
import { defaultChannels } from '../src/protocol.js';
import { AdcRing, PdRing } from '../src/ring.js';
import { HistStore, HistBudget } from '../../../../../../web/js/libs/tsgraph/src/log/histstore.js';
import { chunkFromBatch } from '../../../../../../web/js/libs/tsgraph/src/log/planner.js';

function makeMemoryStorage() {
  const map = new Map();
  return {
    getItem(k) { return map.has(k) ? map.get(k) : null; },
    setItem(k, v) { map.set(k, String(v)); },
    removeItem(k) { map.delete(k); },
    _map: map,
  };
}

function makeFakeBoardStore(initialFiles = {}) {
  const files = new Map(Object.entries(initialFiles));
  const writes = [];
  return {
    files,
    writes,
    async fsReadText(path) {
      if (!files.has(path)) return { ok: false, status: 404, error: 'not found' };
      return { ok: true, text: files.get(path) };
    },
    async fsWriteBytes(path, data) {
      const text = typeof data === 'string' ? data : new TextDecoder().decode(data);
      files.set(path, text);
      writes.push({ path, text });
      return { ok: true };
    },
  };
}

const NOOP_IDB = {
  async listSession() { return []; },
  async getChunk() { return null; },
};

// Source_Capabilities (2 PDOs: 5V/3A fixed + 9V/3A fixed):
// Header: ndo=2 (0x2000), msgid=1 (0x0200), prole=Source (0x0100), rev=3.0 (0x0080), drole=DFP (0x0020), type=1 (0x0001) -> 0x23a1 -> LE: a1 23
// PDO1: 5V (100*50mV -> 0x64<<10 = 0x19000), 3A (300*10mA = 0x12c) -> 0x0001912c -> LE: 2c 91 01 00
// PDO2: 9V (180*50mV -> 0xb4<<10 = 0x2d000), 3A (300*10mA = 0x12c) -> 0x0002d12c -> LE: 2c d1 02 00
const SRC_CAP_HEX = 'a1232c9101002cd10200';
// GoodCRC: ndo=0, msgid=1 (0x0200), prole=Sink (0), rev=3.0 (0x0080), type=1 -> 0x0281 -> LE: 81 02
const GOODCRC_HEX = '8102';

describe('Timestamp formats & wall-clock inference', () => {
  it('exposes all 5 timestamp formats with expected headers and formatting', () => {
    assert.deepEqual(
      TIMESTAMP_FORMATS.map((f) => [f.id, f.header]),
      [
        ['utc_ms', 't_utc_ms'],
        ['utc_iso', 't_utc'],
        ['rel_ms', 't_ms'],
        ['rel_s', 't_s'],
        ['rel_hms', 't_elapsed'],
      ],
    );
    assert.equal(timestampHeader('utc_iso'), 't_utc');
    assert.equal(timestampHeader('unknown'), 't_s');

    const wallBaseMs = Date.UTC(2026, 11, 31, 20, 0, 0, 0); // 2026-12-31 20:00:00.000 UTC
    const t0Us = 1_000_000;
    const tUs = 2_250_500; // +1.2505s = +1250.5ms -> rounds to 1251ms

    assert.equal(formatTimestamp(tUs, t0Us, 'utc_ms', wallBaseMs), String(wallBaseMs + 1251));
    assert.equal(formatTimestamp(tUs, t0Us, 'utc_iso', wallBaseMs), '2026-12-31 20:00:01.251');
    assert.equal(formatTimestamp(tUs, t0Us, 'rel_ms', wallBaseMs), '1250.500');
    assert.equal(formatTimestamp(tUs, t0Us, 'rel_s', wallBaseMs), '1.250500');
    assert.equal(formatTimestamp(tUs, t0Us, 'rel_hms', wallBaseMs), '00:00:01.251');
  });

  it('handles rel_hms >= 100 hours without modulo 24h wrap and formats negative offsets cleanly', () => {
    const h125Us = (125 * 3600 + 4 * 60 + 5.678) * 1e6;
    assert.equal(formatTimestamp(h125Us, 0, 'rel_hms'), '125:04:05.678');
    assert.equal(formatTimestamp(500_000, 1_500_000, 'rel_hms'), '-00:00:01.000');
    assert.equal(formatTimestamp(999_999.9, 1_000_000, 'rel_hms'), '00:00:00.000');
  });

  it('infers wallBaseMs from meta, Fruit Jam s<epoch>_* IDs, live meter, and fallback', () => {
    const fixedNow = 1_800_000_000_000;
    assert.equal(
      inferWallBaseMs({ meta: { wall_start_ms: 1700000000123 }, sessionId: 's1798697817_1' }, 0, fixedNow),
      1700000000123,
    );
    assert.equal(
      inferWallBaseMs({ sessionId: 's1798697817_1' }, 0, fixedNow),
      1798697817000,
    );
    assert.equal(
      inferWallBaseMs({ logSessionId: 's1798697817_42' }, 0, fixedNow),
      1798697817000,
    );
    assert.equal(
      inferWallBaseMs({ meta: { session_id: 's1798697817_9' } }, 0, fixedNow),
      1798697817000,
    );
    assert.equal(
      inferWallBaseMs({ kind: 'meter', lastLiveUs: 15_000_000 }, 5_000_000, fixedNow),
      fixedNow - 10_000,
    );
    const ring = new AdcRing(16);
    ring.push({ tUs: 5_000_000, vbusUv: 5_000_000, iUa: 1_000_000 });
    ring.push({ tUs: 12_500_000, vbusUv: 5_000_000, iUa: 1_000_000 });
    assert.equal(
      inferWallBaseMs({ kind: 'meter', ring }, 5_000_000, fixedNow),
      fixedNow - 7_500,
    );
    assert.equal(inferWallBaseMs(null, 0, fixedNow), fixedNow);
  });
});

describe('Custom channel ordering, formats (CSV/TSV/JSON), live & SD exports', () => {
  it('exports custom channel order and excludes unused channels across CSV, TSV, and JSON', async () => {
    const channels = defaultChannels({ cc: true, dpdm: true });
    const ring = new AdcRing(32);
    ring.push({ tUs: 1_000_000, vbusUv: 5_000_000, iUa: 1_500_000, dpUv: 2_700_000, dmUv: 2_000_000, cc1Uv: 1_650_000, cc2Uv: 0, energyNwh: 12_000_000 });
    ring.push({ tUs: 2_000_000, vbusUv: 9_000_000, iUa: 2_000_000, dpUv: 600_000, dmUv: 300_000, cc1Uv: 1_650_000, cc2Uv: 50_000, energyNwh: 25_000_000 });

    const session = { kind: 'meter', ring, hist: null, logSessionId: 's1798697817_1' };
    const orderedChannels = [
      { id: 'energy', isEnergy: true, unit: 'Wh' },
      { id: 'dm', chIdx: 3, unit: 'V' },
      { id: 'vbus', chIdx: 0, unit: 'V' },
    ];

    // CSV with UTC ISO inferred from s1798697817_1
    const csvRes = await runExport({
      session, channels, from: 1_000_000, to: 2_000_000, t0Us: 1_000_000,
      orderedChannels, format: 'csv', tsFormat: 'utc_iso', current: true, idb: NOOP_IDB,
    });
    assert.equal(csvRes.mime, 'text/csv;charset=utf-8');
    assert.equal(csvRes.ext, 'csv');
    assert.equal(csvRes.blob, csvRes.csv);
    assert.equal(csvRes.rows, 2);
    const csvLines = (await csvRes.blob.text()).trim().split('\n');
    assert.equal(csvLines[0], 't_utc,energy_wh,dm_v,vbus_v');
    assert.equal(csvLines[1], `${formatTimestamp(1_000_000, 1_000_000, 'utc_iso', 1798697817000)},0.012000000,2.000000,5.000000`);
    assert.equal(csvLines[2], `${formatTimestamp(2_000_000, 1_000_000, 'utc_iso', 1798697817000)},0.025000000,0.300000,9.000000`);

    // TSV with rel_ms
    const tsvRes = await runExport({
      session, channels, from: 1_000_000, to: 2_000_000, t0Us: 1_000_000,
      orderedChannels, format: 'tsv', tsFormat: 'rel_ms', current: true, idb: NOOP_IDB,
    });
    assert.equal(tsvRes.mime, 'text/tab-separated-values;charset=utf-8');
    assert.equal(tsvRes.ext, 'tsv');
    const tsvLines = (await tsvRes.blob.text()).trim().split('\n');
    assert.equal(tsvLines[0], 't_ms\tenergy_wh\tdm_v\tvbus_v');
    assert.equal(tsvLines[1], '0.000\t0.012000000\t2.000000\t5.000000');

    // JSON with rel_hms
    const jsonRes = await runExport({
      session, channels, from: 1_000_000, to: 2_000_000, t0Us: 1_000_000,
      orderedChannels, format: 'json', tsFormat: 'rel_hms', current: true, idb: NOOP_IDB,
    });
    assert.equal(jsonRes.mime, 'application/json;charset=utf-8');
    assert.equal(jsonRes.ext, 'json');
    const parsed = JSON.parse(await jsonRes.blob.text());
    assert.equal(parsed.length, 2);
    assert.deepEqual(Object.keys(parsed[0]), ['t_elapsed', 'energy_wh', 'dm_v', 'vbus_v']);
    assert.equal(parsed[0].t_elapsed, '00:00:00.000');
    assert.equal(parsed[0].dm_v, 2);
    assert.equal(parsed[0].vbus_v, 5);
    assert.equal(parsed[1].t_elapsed, '00:00:01.000');
    assert.equal(parsed[1].vbus_v, 9);
  });

  it('stitches live meter HistStore + ring without boundary duplicates and handles unopened SD sessions cleanly', async () => {
    const channels = defaultChannels({ cc: true, dpdm: true });
    const hist = new HistStore({
      serial: 'KM01',
      session: 's1798697817_1',
      budget: new HistBudget({ limitBytes: 1024 * 1024, idb: NOOP_IDB }),
      idb: NOOP_IDB,
    });
    const earlyBatch = [
      { tUs: 1_000_000, values: new Int32Array([5_000_000, 1_000_000, 0, 0, 0, 0]), energyNwh: 1_000_000 },
      { tUs: 2_000_000, values: new Int32Array([5_100_000, 1_000_000, 0, 0, 0, 0]), energyNwh: 2_000_000 },
      { tUs: 3_000_000, values: new Int32Array([5_200_000, 1_000_000, 0, 0, 0, 0]), energyNwh: 3_000_000 },
    ];
    hist.add(chunkFromBatch(earlyBatch, channels, { from: 1_000_000, to: 3_000_001, t0Us: 1_000_000 }));

    const ring = new AdcRing(32);
    // Ring starts at t=3_000_000 (overlaps last HistStore sample) and continues to 4_000_000
    ring.push({ tUs: 3_000_000, vbusUv: 5_200_000, iUa: 1_000_000, energyNwh: 3_000_000 });
    ring.push({ tUs: 4_000_000, vbusUv: 5_300_000, iUa: 1_000_000, energyNwh: 4_000_000 });

    const liveSession = { kind: 'meter', ring, hist, desc: { serial: 'KM01' }, logSessionId: 's1798697817_1' };
    let fetchCalls = 0;
    const liveRes = await runExport({
      session: liveSession,
      channels,
      from: 1_000_000,
      to: 4_000_000,
      t0Us: 1_000_000,
      chMask: 0x03,
      includeEnergy: false,
      current: true,
      fetchRange: async () => { fetchCalls++; return null; },
      idb: NOOP_IDB,
    });
    assert.equal(fetchCalls, 0, 'fully covered HistStore+ring range should not invoke fetchRange');
    assert.equal(liveRes.rows, 4);
    const liveLines = (await liveRes.blob.text()).trim().split('\n');
    assert.equal(liveLines[0], 't_s,vbus_v,ibus_a');
    assert.equal(liveLines[1], '0.000000,5.000000,1.000000');
    assert.equal(liveLines[3], '2.000000,5.200000,1.000000');
    assert.equal(liveLines[4], '3.000000,5.300000,1.000000');

    // Unopened SD session (current: false) must NOT read liveSession.ring/hist/idb
    const sdBatch = [
      { tUs: 10_000_000, values: new Int32Array([12_000_000, 2_500_000, 0, 0, 0, 0]), energyNwh: 50_000_000 },
      { tUs: 11_000_000, values: new Int32Array([12_100_000, 2_500_000, 0, 0, 0, 0]), energyNwh: 60_000_000 },
    ];
    const sdRes = await runExport({
      session: liveSession,
      channels,
      from: 0,
      to: Number.MAX_SAFE_INTEGER,
      t0Us: 10_000_000,
      chMask: 0x03,
      includeEnergy: false,
      current: false,
      fetchRange: async () => chunkFromBatch(sdBatch, channels, { from: 10_000_000, to: 11_000_001, t0Us: 10_000_000 }),
      idb: {
        async listSession() { throw new Error('must not query live IDB for current:false'); },
      },
    });
    assert.equal(sdRes.rows, 2);
    const sdLines = (await sdRes.blob.text()).trim().split('\n');
    assert.equal(sdLines[1], '0.000000,12.000000,2.500000');
    assert.equal(sdLines[2], '1.000000,12.100000,2.500000');
  });
});

describe('buildPdRowCells & chronological ADC + USB PD interleaving', () => {
  it('builds all 16 PD_COLUMNS cells consistently for PD_MSG, PD_EVENT, and USB_EVENT', () => {
    const msgEv = { tUs: 1_500_000, devMs: 500, kind: 'msg', sop: 0, dataLen: 10, dataHex: SRC_CAP_HEX };
    const cells = buildPdRowCells(msgEv, { t0Us: 1_000_000, tsFormat: 'rel_ms' });
    for (const col of PD_COLUMNS) {
      assert.ok(col.key in cells, `missing PD_COLUMNS key "${col.key}"`);
    }
    assert.equal(cells.t, '500.000');
    assert.equal(cells.kind, 'PD_MSG');
    assert.equal(cells.sop, 'SOP');
    assert.equal(cells.message, 'Source_Capabilities');
    assert.equal(cells.summary, '5.00 V / 3.00 A, 9.00 V / 3.00 A');
    assert.equal(cells.len, '10');
    assert.equal(cells.rev, '3.0');
    assert.equal(cells.msgid, '1');
    assert.equal(cells.prole, 'Source');
    assert.equal(cells.drole, 'DFP');
    assert.equal(cells.ndo, '2');
    assert.equal(cells.sop_n, '0');
    assert.equal(cells.dev_ms, '500');
    assert.equal(cells.t_us, '1500000');
    assert.equal(cells.data, SRC_CAP_HEX);

    const attachEv = { tUs: 1_100_000, devMs: 100, kind: 'connect', ccPin: 1, ev: 0x10 };
    const attachCells = buildPdRowCells(attachEv, { t0Us: 1_000_000 });
    assert.equal(attachCells.kind, 'PD_EVENT');
    assert.equal(attachCells.message, 'Attach CC1');
    assert.equal(attachCells.data, 'Attach CC1');

    const usbEv = { tUs: 1_200_000, isUsb: true, connect: 1, bus: 1, addr: 3, model: 'KM003C', serial: 'ABC' };
    const usbCells = buildPdRowCells(usbEv, { t0Us: 1_000_000 });
    assert.equal(usbCells.kind, 'USB_EVENT');
    assert.equal(usbCells.message, 'Attach');
    assert.match(usbCells.summary, /MODEL=KM003C/);

    // Verify formatExport compatibility
    const csv = formatExport([{ cells }], [{ key: 'message', label: 'Message', on: true }, { key: 'summary', label: 'Summary', on: true }], 'csv');
    assert.equal(csv, 'Message,Summary\nSource_Capabilities,"5.00 V / 3.00 A, 9.00 V / 3.00 A"\n');
  });

  it('chronologically interleaves ADC samples and deduplicated PD events across CSV, TSV, and JSON', async () => {
    const channels = defaultChannels({ cc: true, dpdm: true });
    const ring = new AdcRing(32);
    ring.push({ tUs: 1_000_000, vbusUv: 5_000_000, iUa: 500_000, energyNwh: 1_000_000 });
    ring.push({ tUs: 2_000_000, vbusUv: 9_000_000, iUa: 1_500_000, energyNwh: 3_000_000 });

    const pdRing = new PdRing(32);
    const evBefore = { tUs: 900_000, kind: 'connect', ccPin: 1, ev: 0x10 };
    const evMid = { tUs: 1_500_000, kind: 'msg', sop: 0, dataLen: 10, dataHex: SRC_CAP_HEX };
    pdRing.push(evBefore);
    pdRing.push(evMid);

    // fetchPd returns a duplicate of evMid + an event after the last ADC sample
    const evAfter = { tUs: 2_500_000, kind: 'msg', sop: 0, dataLen: 2, dataHex: GOODCRC_HEX };
    const fetchPd = async () => [{ ...evMid }, evAfter];

    const session = { kind: 'meter', ring, pdRing, hist: null };
    const orderedChannels = [
      { id: 'vbus', chIdx: 0, unit: 'V' },
      { id: 'ibus', chIdx: 1, unit: 'A' },
    ];
    const pdFields = [
      { key: 'kind', label: 'Event Type' },
      { key: 'message', label: 'Message' },
      { key: 'summary', label: 'Summary' },
    ];

    // CSV (checks comma escaping in PD summary!)
    const csvRes = await runExport({
      session, channels, from: 900_000, to: 2_500_000, t0Us: 1_000_000,
      orderedChannels, format: 'csv', tsFormat: 'rel_s',
      interleavePd: true, pdFields, formatPdEvent: buildPdRowCells,
      current: true, fetchPd, idb: NOOP_IDB,
    });
    assert.equal(csvRes.rows, 5);
    assert.equal(csvRes.pdEvents.length, 3);
    const csvLines = (await csvRes.blob.text()).trim().split('\n');
    assert.equal(csvLines[0], 'type,t_s,vbus_v,ibus_a,Event Type,Message,Summary');
    assert.equal(csvLines[1], 'PD,-0.100000,,,PD_EVENT,Attach CC1,');
    assert.equal(csvLines[2], 'ADC,0.000000,5.000000,0.500000,,,');
    assert.equal(csvLines[3], 'PD,0.500000,,,PD_MSG,Source_Capabilities,"5.00 V / 3.00 A, 9.00 V / 3.00 A"');
    assert.equal(csvLines[4], 'ADC,1.000000,9.000000,1.500000,,,');
    assert.equal(csvLines[5], 'PD,1.500000,,,PD_MSG,GoodCRC,');

    // TSV
    const tsvRes = await runExport({
      session, channels, from: 900_000, to: 2_500_000, t0Us: 1_000_000,
      orderedChannels, format: 'tsv', tsFormat: 'rel_ms',
      interleavePd: true, pdFields, formatPdEvent: buildPdRowCells,
      current: true, fetchPd, idb: NOOP_IDB,
    });
    const tsvLines = (await tsvRes.blob.text()).trim().split('\n');
    assert.equal(tsvLines[0], 'type\tt_ms\tvbus_v\tibus_a\tEvent Type\tMessage\tSummary');
    assert.equal(tsvLines[3], 'PD\t500.000\t\t\tPD_MSG\tSource_Capabilities\t5.00 V / 3.00 A, 9.00 V / 3.00 A');

    // JSON
    const jsonRes = await runExport({
      session, channels, from: 900_000, to: 2_500_000, t0Us: 1_000_000,
      orderedChannels, format: 'json', tsFormat: 'rel_s',
      interleavePd: true, pdFields, formatPdEvent: buildPdRowCells,
      current: true, fetchPd, idb: NOOP_IDB,
    });
    const items = JSON.parse(await jsonRes.blob.text());
    assert.equal(items.length, 5);
    assert.deepEqual(items.map((x) => x.type), ['pd', 'adc', 'pd', 'adc', 'pd']);
    assert.deepEqual(items[1], { type: 'adc', t_s: '0.000000', vbus_v: 5, ibus_a: 0.5 });
    assert.deepEqual(items[2], {
      type: 'pd',
      t_s: '0.500000',
      kind: 'PD_MSG',
      message: 'Source_Capabilities',
      summary: '5.00 V / 3.00 A, 9.00 V / 3.00 A',
    });
  });
});

describe('Graph Export Profiles (LFS2 + localStorage) & USB PD Export Profiles', () => {
  it('matches protocol.js defaultChannels() indices 100%', () => {
    const protoChs = defaultChannels({ cc: true, dpdm: true });
    for (const ch of GRAPH_EXPORT_CHANNELS) {
      if (ch.isEnergy) continue;
      assert.equal(protoChs[ch.chIdx].id, ch.id, `chIdx mismatch for ${ch.id}`);
    }
  });

  it('normalizes Graph Export profiles with strict disjoint partition and Default fallback', () => {
    const empty = normalizeGraphExportProfiles(null);
    assert.equal(empty.version, 1);
    assert.equal(empty.active, 'Default');
    assert.deepEqual(empty.profiles.Default, defaultGraphExportProfile());

    const messy = normalizeGraphExportProfile({
      format: 'invalid',
      tsFormat: 'bogus',
      interleavePd: 1,
      exportChannels: ['ibus', 'vbus', 'vbus', 'unknown_ch'],
      unusedChannels: ['vbus', 'cc1', 'cc1'],
    });
    assert.equal(messy.format, 'csv');
    assert.equal(messy.tsFormat, 'rel_s');
    assert.equal(messy.interleavePd, true);
    assert.deepEqual(messy.exportChannels, ['ibus', 'vbus']);
    // Every remaining channel appears exactly once in unusedChannels, no overlap with exportChannels
    const all = [...messy.exportChannels, ...messy.unusedChannels];
    assert.equal(all.length, GRAPH_EXPORT_CHANNELS.length);
    assert.equal(new Set(all).size, GRAPH_EXPORT_CHANNELS.length);
    assert.equal(messy.unusedChannels[0], 'cc1');
  });

  it('loads/saves Graph Export profiles on board LFS2 with localStorage fallback & CRUD', async () => {
    const store = makeFakeBoardStore();
    const storage = makeMemoryStorage();

    // Initial load with empty board & storage -> Default
    let state = await loadGraphExportProfiles(store, storage);
    assert.equal(state.active, 'Default');

    // Modify Default and create a cloned profile + from-scratch profile
    state.profiles.Default.format = 'tsv';
    state.profiles.Default.tsFormat = 'utc_iso';
    state.profiles.Default.interleavePd = true;
    state.profiles.Default.exportChannels = ['vbus', 'ibus'];
    state.profiles.Default.unusedChannels = ['dp', 'dm', 'cc1', 'cc2', 'energy'];

    const dup = createGraphExportProfile(state, { name: 'default' });
    assert.equal(dup.ok, false);
    const blank = createGraphExportProfile(state, { name: '   ' });
    assert.equal(blank.ok, false);

    const cloned = createGraphExportProfile(state, { name: 'Lab Clone', cloneFrom: 'Default' });
    assert.equal(cloned.ok, true);
    assert.equal(cloned.state.active, 'Lab Clone');
    assert.equal(cloned.state.profiles['Lab Clone'].format, 'tsv');
    assert.equal(cloned.state.profiles['Lab Clone'].interleavePd, true);
    assert.deepEqual(cloned.state.profiles['Lab Clone'].exportChannels, ['vbus', 'ibus']);

    const scratch = createGraphExportProfile(cloned.state, { name: 'Clean Slate' });
    assert.equal(scratch.ok, true);
    assert.equal(scratch.state.active, 'Clean Slate');
    assert.deepEqual(scratch.state.profiles['Clean Slate'], defaultGraphExportProfile());

    // Save to board LFS2 + localStorage mirror
    const saveRes = await saveGraphExportProfiles(store, scratch.state, storage);
    assert.equal(saveRes.ok, true);
    assert.equal(saveRes.persistedToBoard, true);
    assert.ok(store.files.has(GRAPH_EXPORT_PROFILES_PATH));
    assert.ok(storage.getItem(GRAPH_EXPORT_STORAGE_KEY));

    // Reload from board LFS2 into fresh storage
    const freshStorage = makeMemoryStorage();
    const reloaded = await loadGraphExportProfiles(store, freshStorage);
    assert.equal(reloaded.active, 'Clean Slate');
    assert.deepEqual(Object.keys(reloaded.profiles), ['Default', 'Lab Clone', 'Clean Slate']);

    // Fallback to localStorage when board FS fails/unavailable
    const offlineStore = {
      async fsReadText() { return { ok: false, status: 503, error: 'offline' }; },
      async fsWriteBytes() { return { ok: false, error: 'offline' }; },
    };
    const fromCache = await loadGraphExportProfiles(offlineStore, storage);
    assert.equal(fromCache.active, 'Clean Slate');

    // Delete profiles down to last remaining
    const del1 = deleteGraphExportProfile(reloaded, 'Clean Slate');
    assert.equal(del1.ok, true);
    assert.equal(del1.state.active, 'Default');
    const del2 = deleteGraphExportProfile(del1.state, 'Lab Clone');
    assert.equal(del2.ok, true);
    const delLast = deleteGraphExportProfile(del2.state, 'Default');
    assert.equal(delLast.ok, false);

    // Resolve ordered channels for runExport
    const activeProf = getActiveGraphExportProfile(del2.state);
    const ordered = resolveOrderedGraphChannels(activeProf, defaultChannels({ cc: true, dpdm: true }));
    assert.deepEqual(ordered.map((c) => [c.id, c.chIdx]), [['vbus', 0], ['ibus', 1]]);
  });

  it('loads, saves, creates, clones, and deletes USB PD export profiles in localStorage', () => {
    const storage = makeMemoryStorage();

    const init = loadPdExportProfiles(storage);
    assert.equal(init.active, 'Default');
    const def = defaultPdExportProfile();
    assert.deepEqual(init.profiles.Default, def);
    assert.equal(def.exportFields.length + def.unusedFields.length, PD_COLUMNS.length);

    init.profiles.Default.format = 'json';
    init.profiles.Default.scope = 'marked';
    init.profiles.Default.exportFields = ['message', 'summary', 'data'];

    const cloned = createPdExportProfile(init, { name: 'PD Compact', cloneFrom: 'Default' });
    assert.equal(cloned.ok, true);
    assert.equal(cloned.state.active, 'PD Compact');
    assert.equal(cloned.state.profiles['PD Compact'].format, 'json');
    assert.equal(cloned.state.profiles['PD Compact'].scope, 'marked');
    assert.deepEqual(cloned.state.profiles['PD Compact'].exportFields, ['message', 'summary', 'data']);

    const scratch = createPdExportProfile(cloned.state, { name: 'Fresh PD' });
    assert.equal(scratch.ok, true);
    assert.deepEqual(scratch.state.profiles['Fresh PD'], def);

    savePdExportProfiles(scratch.state, storage);
    assert.ok(storage.getItem(PD_EXPORT_STORAGE_KEY));

    const reloaded = loadPdExportProfiles(storage);
    assert.equal(reloaded.active, 'Fresh PD');

    // Switch active back to PD Compact and test getActivePdExportProfile + resolvePdExportFields
    reloaded.active = 'PD Compact';
    savePdExportProfiles(reloaded, storage);
    const active = getActivePdExportProfile(storage);
    assert.deepEqual(active.exportFields, ['message', 'summary', 'data']);
    const fields = resolvePdExportFields(active);
    assert.deepEqual(fields, [
      { key: 'message', label: 'Message', on: true },
      { key: 'summary', label: 'Summary', on: true },
      { key: 'data', label: 'Data', on: true },
    ]);

    // Delete & last-remaining protection
    const d1 = deletePdExportProfile(reloaded, 'Fresh PD');
    assert.equal(d1.ok, true);
    const d2 = deletePdExportProfile(d1.state, 'PD Compact');
    assert.equal(d2.ok, true);
    const dLast = deletePdExportProfile(d2.state, 'Default');
    assert.equal(dLast.ok, false);

    // Normalize malformed PD state
    const bad = normalizePdExportProfiles({ active: 'Nope', profiles: { A: { format: 'xml', scope: 'x', exportFields: ['data', 'data', 'fake'] } } });
    assert.equal(bad.active, 'A');
    assert.equal(bad.profiles.A.format, 'csv');
    assert.equal(bad.profiles.A.scope, 'all');
    assert.deepEqual(bad.profiles.A.exportFields, ['data']);
    assert.equal(bad.profiles.A.unusedFields.length, PD_COLUMNS.length - 1);
  });
});
