import test from 'node:test';
import assert from 'node:assert/strict';

import { decodePd, sopName, parseSop } from '../src/pd-decode.js';
import { mergeEvents, pdEventLabel, pdEventClass } from '../src/events.js';
import { formatExport } from '../src/pd-export.js';
import { importPdCsv } from '../src/pd-import.js';
import { PD_COLUMNS, rowMatches, EMPTY_PD_FILTER } from '../src/events-columns.js';
import { PdRing, UsbRing } from '../src/ring.js';
import { parseRegsReply } from '../src/regs.js';

function hexU16LE(v) {
  return (v & 0xff).toString(16).padStart(2, '0') + ((v >> 8) & 0xff).toString(16).padStart(2, '0');
}
function hexU32LE(v) {
  return [v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff]
    .map((b) => b.toString(16).padStart(2, '0'))
    .join('');
}

test('decodePd: Control messages (GoodCRC, Accept, PS_RDY)', () => {
  // GoodCRC: type=1, rev=2 (3.0), prole=Source (1), drole=DFP (1), msgid=3, ndo=0
  const hdr = 1 | (1 << 5) | (2 << 6) | (1 << 8) | (3 << 9);
  const d = decodePd({ kind: 'msg', sop: 0, dataHex: hexU16LE(hdr) });
  assert.equal(d.sop, 'SOP');
  assert.equal(d.message, 'GoodCRC');
  assert.equal(d.rev, '3.0');
  assert.equal(d.prole, 'Source');
  assert.equal(d.drole, 'DFP');
  assert.equal(d.msgid, '3');
  assert.equal(d.undecoded, false);
});

test('decodePd: Source_Capabilities with Fixed PDO & PPS APDO', () => {
  // type=1 (Source_Capabilities), ndo=2, rev=3.0 (2), prole=Source (1)
  const hdr = 1 | (2 << 6) | (1 << 8) | (2 << 12);
  // Fixed 5.00V / 3.00A: V=5000/50=100 (<<10), I=3000/10=300
  const pdo1 = ((100 << 10) | 300) >>> 0;
  // PPS 3.30V-11.00V / 3.00A: kind=3 (<<30), apdo=0, max=11000/100=110 (<<17), min=3300/100=33 (<<8), I=3000/50=60
  const pdo2 = ((3 << 30) | (110 << 17) | (33 << 8) | 60) >>> 0;
  const d = decodePd({ kind: 'msg', sop: 0xe0, dataHex: hexU16LE(hdr) + hexU32LE(pdo1) + hexU32LE(pdo2) });
  assert.equal(d.sop, 'SOP');
  assert.equal(d.message, 'Source_Capabilities');
  assert.equal(d.ndo, '2');
  assert.match(d.summary, /5\.00 V \/ 3\.00 A/);
  assert.match(d.summary, /PPS 3\.30 V–11\.00 V \/ 3\.00 A/);
});

test('decodePd: Request RDO & VDM & Cable SOP\'', () => {
  // Request: type=2, ndo=1, pos=3, op=2.50A (250), max=3.00A (300)
  const reqHdr = 2 | (2 << 6) | (1 << 12);
  const rdo = ((3 << 28) | (250 << 10) | 300) >>> 0;
  const dr = decodePd({ kind: 'msg', sop: 0, dataHex: hexU16LE(reqHdr) + hexU32LE(rdo) });
  assert.equal(dr.message, 'Request');
  assert.equal(dr.summary, 'object 3, 2.50 A op, 3.00 A max');

  // VDM Discover Identity ACK on SOP' (cable plug)
  const vdmHdr = 15 | (2 << 6) | (1 << 8) | (1 << 12);
  const vdm = ((0xff00 << 16) | (1 << 15) | (1 << 6) | 1) >>> 0;
  const dv = decodePd({ kind: 'msg', sop: 1, dataHex: hexU16LE(vdmHdr) + hexU32LE(vdm) });
  assert.equal(dv.sop, "SOP'");
  assert.equal(dv.prole, 'Cable plug');
  assert.equal(dv.drole, '');
  assert.equal(dv.summary, 'SVID ff00 Discover Identity ACK');
});

test('decodePd: extended message and truncated/undecoded handling', () => {
  const extHdr = (1 << 15) | (1 << 12) | (2 << 6) | 2; // Status extended
  const extData = hexU16LE(extHdr) + hexU16LE(16) + '00'.repeat(16);
  const de = decodePd({ kind: 'msg', sop: 0, dataHex: extData });
  assert.equal(de.message, 'Status');
  assert.equal(de.extended, 'yes');
  assert.equal(de.summary, 'extended, 16 bytes');

  const bad = decodePd({ kind: 'msg', sop: 0, dataHex: hexU16LE(1 | (2 << 12)) + 'aabb' });
  assert.equal(bad.undecoded, true);
  assert.equal(bad.summary, 'undecoded');
});

test('sopName & parseSop round-trip', () => {
  assert.equal(sopName(0xe0), 'SOP');
  assert.equal(sopName(0xc0), "SOP'");
  assert.equal(sopName(0xa0), "SOP''");
  assert.equal(parseSop("SOP'"), 1);
  assert.equal(parseSop('0xC0'), 0xc0);
  assert.equal(parseSop('unknown-token'), null);
});

test('events mergeEvents, labels, classes, export & import CSV round-trip', () => {
  const pd = new PdRing(16);
  const usb = new UsbRing(16);
  usb.push({ tUs: 1000, connect: true, bus: 1, addr: 2, model: 'KM003C', serial: 'S1' });
  pd.push({ tUs: 2000, devMs: 2, kind: 'connect', sop: 0, ev: 0x10, dataLen: 0, dataHex: '' });
  pd.push({ tUs: 3000, devMs: 3, kind: 'hard_reset', sop: 0, tx: 1, ev: 0, dataLen: 0, dataHex: '' });
  const merged = mergeEvents(pd, usb);
  assert.equal(merged.length, 3);
  assert.equal(merged[0].isUsb, true);
  assert.equal(pdEventLabel(pd.get(0)), 'Attach CC1');
  assert.equal(pdEventClass(pd.get(1)), 'pd-reset');
  assert.equal(pdEventLabel(pd.get(1)), 'Send Hard Reset');

  const hdr = hexU16LE(3 | (2 << 6)); // Accept
  const rows = [
    {
      id: 'p:0', kindClass: 'msg',
      cells: { t: '1.250', kind: 'PD_MSG', sop: 'SOP', message: 'Accept', summary: '', len: '2', data: hdr },
      search: 'PD_MSG SOP Accept',
    },
  ];
  assert.equal(rowMatches(rows[0], { ...EMPTY_PD_FILTER, only: true, message: 'acc' }), true);
  assert.equal(rowMatches(rows[0], { ...EMPTY_PD_FILTER, only: true, message: 'reject' }), false);

  const csv = formatExport(rows, PD_COLUMNS.map((c) => ({ ...c, on: ['t', 'kind', 'sop', 'data'].includes(c.key) })), 'csv');
  const imp = importPdCsv(csv);
  assert.equal(imp.ok, true);
  assert.equal(imp.events.length, 1);
  assert.equal(imp.events[0].dataHex, hdr);
  assert.equal(imp.events[0].kind, 'msg');
});

test('regs.js parses 24 FUSB302B registers & decodes bit flags', () => {
  const bytes = new Array(24).fill(0);
  bytes[0] = 0x91; // DEVICE_ID @ 0x01
  bytes[1] = 0x05; // SWITCHES0 @ 0x02: PDWN1 | MEAS_CC1
  bytes[20] = 0x24; // STATUS0 @ 0x40: VBUSOK | CRC_CHK
  const hex = bytes.map((b) => b.toString(16).padStart(2, '0')).join('');
  const parsed = parseRegsReply({ chip: 'FUSB302B', data_hex: hex });
  assert.equal(parsed.rows.length, 24);
  assert.equal(parsed.rows[0].name, 'DEVICE_ID');
  assert.equal(parsed.rows[1].addr, 0x02);
  assert.equal(parsed.rows[1].flags, 'PDWN1 MEAS_CC1');
  assert.equal(parsed.rows[20].addr, 0x40);
  assert.equal(parsed.rows[20].flags, 'VBUSOK CRC_CHK');
});
