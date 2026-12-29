import { test } from 'node:test';
import assert from 'node:assert/strict';
import { compareValues, sortRows } from '../../js/controls/grid.js';
import { scanFilter } from '../../js/windows/scanner.js';
import { bindingsFor, matches } from '../../js/keys.js';

const col = (key, type) => ({ key, type, get: (r) => r[key] });

test('numbers sort as numbers, both ways, blanks last either way', () => {
  const rows = [{ v: -70 }, { v: null }, { v: -5 }, { v: -100 }, { v: '' }];
  assert.deepEqual(sortRows(rows, col('v', 'num'), 1).map((r) => r.v), [-100, -70, -5, null, '']);
  assert.deepEqual(sortRows(rows, col('v', 'num'), -1).map((r) => r.v), [-5, -70, -100, null, '']);
});

test('text sorts naturally and ignores case', () => {
  const rows = ['dev10', 'Dev2', 'alpha', 'dev1'].map((v) => ({ v }));
  assert.deepEqual(sortRows(rows, col('v'), 1).map((r) => r.v), ['alpha', 'dev1', 'Dev2', 'dev10']);
  assert.equal(compareValues('ABC', 'abc'), 0);
});

test('sorting is stable: equal keys keep their order', () => {
  const rows = [{ v: 1, i: 0 }, { v: 0, i: 1 }, { v: 1, i: 2 }, { v: 0, i: 3 }];
  assert.deepEqual(sortRows(rows, col('v', 'num'), 1).map((r) => r.i), [1, 3, 0, 2]);
  assert.deepEqual(sortRows(rows, col('v', 'num'), -1).map((r) => r.i), [0, 2, 1, 3]);
});

const DEVS = [
  { addr: 'E8:EE:CC:B6:89:7E', name: 'ASHDJW61F45100348', rssi: -60, mfg_data: 'ffff027c', service_uuids: ['ff09'] },
  { addr: '11:22:33:44:55:66', name: 'HRM-9000', rssi: -80, service_uuids: ['0000180d-0000-1000-8000-00805f9b34fb'] },
  { addr: 'AA:BB:CC:DD:EE:FF', rssi: -95, mfg_data: '4c0012020003' },
];
const pick = (f) => DEVS.filter(scanFilter(f)).map((d) => d.addr.slice(0, 2));

test('scan filter: empty matches everything', () => {
  assert.deepEqual(pick({}), ['E8', '11', 'AA']);
  assert.deepEqual(pick({ name: ' ', mfg: '', service: '', rssi: '' }), ['E8', '11', 'AA']);
});

test('scan filter: name matches part of the name or the address, any case', () => {
  assert.deepEqual(pick({ name: 'hrm' }), ['11']);
  assert.deepEqual(pick({ name: 'dd:ee' }), ['AA']);
});

test('scan filter: mfg is a hex prefix, spaces and colons ignored', () => {
  assert.deepEqual(pick({ mfg: '4C 00' }), ['AA']);
  assert.deepEqual(pick({ mfg: '0012' }), []);
});

test('scan filter: service matches short or full UUIDs', () => {
  assert.deepEqual(pick({ service: '180d' }), ['11']);
  assert.deepEqual(pick({ service: 'FF09' }), ['E8']);
});

test('scan filter: rssi is a floor; a device with no RSSI counts as -127', () => {
  assert.deepEqual(pick({ rssi: '-80' }), ['E8', '11']);
  assert.deepEqual(DEVS.concat({ addr: 'X' }).filter(scanFilter({ rssi: -100 })).length, 3);
});

const altN = { code: 'KeyN', altKey: true, shiftKey: false, ctrlKey: false, metaKey: false };
const first = (ctx, e) => bindingsFor(ctx).find((b) => b.combos.some((c) => matches(e, c)))?.id;

test('Alt+N steps filter boxes in a Scanner filter box, windows everywhere else', () => {
  assert.equal(first('scanner-filter', altN), 'scanner-filter-next');
  assert.equal(first('scanner-filter', { ...altN, shiftKey: true }), 'scanner-filter-prev');
  assert.equal(first('scanner', altN), 'cycle-next');
  assert.equal(first('workspace', altN), 'cycle-next');
  assert.equal(first('editor', altN), 'cycle-next');
});

test('the Scanner keeps every workspace binding', () => {
  const ws = bindingsFor('workspace').map((b) => b.id);
  const sc = new Set(bindingsFor('scanner').map((b) => b.id));
  for (const id of ws) assert.ok(sc.has(id), id);
});

// --- column order, visibility and widths (controls/gridmodel.js) -------------
import { columnOrder, visibleColumns, moveColumn, placeColumn, setWidth, clampWidth, nextSort, computeColumnDropTarget, MIN_W } from '../../js/controls/gridmodel.js';

const COLS = [{ key: 'act', pinned: true, width: 80 }, { key: 'a', width: 100 }, { key: 'b', width: 60 }, { key: 'c', width: 200 }];

test('order: remembered, minus gone columns, new ones slotted after their predecessor', () => {
  assert.deepEqual(columnOrder(COLS, []), ['act', 'a', 'b', 'c']);
  assert.deepEqual(columnOrder(COLS, ['c', 'a', 'act', 'gone']), ['act', 'c', 'a', 'b'], 'pinned leads');
});

test('hidden columns are left out; a pinned or fixed one never is', () => {
  const vis = (st) => visibleColumns(COLS, st).map((c) => c.key);
  assert.deepEqual(vis({ hidden: ['b'] }), ['act', 'a', 'c']);
  assert.deepEqual(vis({ hidden: ['act'] }), ['act', 'a', 'b', 'c']);
});

test('moving a column steps over hidden ones and stops at the ends', () => {
  const st = { hidden: ['b'] };
  assert.deepEqual(moveColumn(COLS, st, 'a', 1), ['act', 'b', 'c', 'a']);
  assert.deepEqual(moveColumn(COLS, st, 'a', -1), ['act', 'a', 'b', 'c'], 'cannot pass the pinned column');
  assert.deepEqual(moveColumn(COLS, {}, 'c', 1), ['act', 'a', 'b', 'c'], 'already last');
  assert.deepEqual(moveColumn(COLS, {}, 'act', 1), ['act', 'a', 'b', 'c'], 'pinned does not move');
  assert.deepEqual(placeColumn(COLS, {}, 'c', 'a'), ['act', 'c', 'a', 'b']);
  assert.deepEqual(placeColumn(COLS, {}, 'c', 'act'), ['act', 'c', 'a', 'b'], 'dropped before pinned = first after it');
  assert.deepEqual(placeColumn(COLS, {}, 'act', null), ['act', 'a', 'b', 'c']);
});

test('widths clamp, and the default width is not stored', () => {
  assert.equal(clampWidth(3), MIN_W);
  assert.deepEqual(setWidth(COLS, {}, 'b', 30), { b: 30 });
  assert.deepEqual(setWidth(COLS, { widths: { b: 30 } }, 'b', 60), {});
});

test('sort cycles ascending, descending, default', () => {
  assert.deepEqual(nextSort(null, 'a'), { key: 'a', dir: 'asc' });
  assert.deepEqual(nextSort({ key: 'a', dir: 'asc' }, 'a'), { key: 'a', dir: 'desc' });
  assert.equal(nextSort({ key: 'a', dir: 'desc' }, 'a'), null);
  assert.deepEqual(nextSort({ key: 'a', dir: 'desc' }, 'b'), { key: 'b', dir: 'asc' });
});

test('a column declared hidden starts hidden, until visibility is chosen', () => {
  const cols = [{ key: 'a' }, { key: 'b', hidden: true }];
  assert.deepEqual(visibleColumns(cols, {}).map((c) => c.key), ['a']);
  assert.deepEqual(visibleColumns(cols, { hidden: [] }).map((c) => c.key), ['a', 'b']);
});

test('column drag: swaps past wide right/left neighbors whose far edge is off-screen and snaps at visible edges', () => {
  // Narrow 390px viewport: A=[0..80], B=[80..600] (midpoint 340, right edge 210px off-screen!), C=[600..700]
  const wideRight = [
    { key: 'a', left: 0, right: 80 },
    { key: 'b', left: 80, right: 600 },
    { key: 'c', left: 600, right: 700 },
  ];
  // Visible midpoint of B is (80 + 390) / 2 = 235 -> dragging A to 245 crosses B!
  const r1 = computeColumnDropTarget(wideRight, 0, 245, 40, 0, 390);
  assert.equal(r1.changed, true);
  assert.equal(r1.beforeKey, 'c');
  assert.equal(r1.markIdx, 1);
  assert.equal(r1.markSide, 'after');
  assert.equal(r1.clipped, true);

  // Barely peeking right neighbor: A=[280..375], B=[375..900] -> dragging A to visible edge 380 snaps right past B
  const edgeRight = [
    { key: 'a', left: 280, right: 375 },
    { key: 'b', left: 375, right: 900 },
  ];
  const r2 = computeColumnDropTarget(edgeRight, 0, 380, 320, 0, 390);
  assert.equal(r2.changed, true);
  assert.equal(r2.beforeKey, null);
  assert.equal(r2.markIdx, 1);
  assert.equal(r2.markSide, 'after');
  assert.equal(r2.clipped, true);

  // Completely off-screen right neighbor: A=[300..390], B=[390..800] -> dragging A to 380 snaps right past B
  const offRight = [
    { key: 'a', left: 300, right: 390 },
    { key: 'b', left: 390, right: 800 },
  ];
  const r3 = computeColumnDropTarget(offRight, 0, 380, 340, 0, 390);
  assert.equal(r3.changed, true);
  assert.equal(r3.beforeKey, null);
  assert.equal(r3.markIdx, 1);

  // Wide left neighbor clipped on left: A=[-400..120], B=[120..220] -> visible midpoint of A is 60
  const wideLeft = [
    { key: 'a', left: -400, right: 120 },
    { key: 'b', left: 120, right: 220 },
  ];
  const l1 = computeColumnDropTarget(wideLeft, 1, 55, 160, 0, 390);
  assert.equal(l1.changed, true);
  assert.equal(l1.beforeKey, 'a');
  assert.equal(l1.markIdx, 0);
  assert.equal(l1.markSide, 'before');
  assert.equal(l1.clipped, true);

  // Completely off-screen left neighbor: A=[-400..0], B=[0..100] -> dragging B left to x=12 snaps before A
  const offLeft = [
    { key: 'a', left: -400, right: 0 },
    { key: 'b', left: 0, right: 100 },
  ];
  const l2 = computeColumnDropTarget(offLeft, 1, 12, 60, 0, 390);
  assert.equal(l2.changed, true);
  assert.equal(l2.beforeKey, 'a');
  assert.equal(l2.markIdx, 0);
  assert.equal(l2.clipped, true);

  // Normal fully visible columns preserve standard midpoint drag
  const normal = [
    { key: 'a', left: 0, right: 100 },
    { key: 'b', left: 100, right: 200 },
    { key: 'c', left: 200, right: 300 },
  ];
  const n1 = computeColumnDropTarget(normal, 0, 160, 40, 0, 1000);
  assert.equal(n1.changed, true);
  assert.equal(n1.beforeKey, 'c');
  assert.equal(n1.clipped, false);
});
