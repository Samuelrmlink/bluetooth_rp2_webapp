import test from 'node:test';
import assert from 'node:assert/strict';

import { km003cTheme, formatKm3Digits, DIN44_GLYPHS } from '../src/values/km003c.js';
import { extractPdContract, classifyFallbackProtocol } from '../src/values/km003c-pd.js';
import { SampleRing, PdRing } from '../src/ring.js';
import { defaultChannels, normalizeChannel, METER_AXIS } from '../src/protocol.js';

function hexU16LE(v) {
  return (v & 0xff).toString(16).padStart(2, '0') + ((v >> 8) & 0xff).toString(16).padStart(2, '0');
}

function hexU32LE(v) {
  return [v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff]
    .map((b) => b.toString(16).padStart(2, '0'))
    .join('');
}

function buildPdMsg(type, revBits, dob = [], { prole = 1, extended = 0 } = {}) {
  const hdr = (type & 0x1f) | ((revBits & 3) << 6) | ((prole & 1) << 8) | ((dob.length & 7) << 12) | ((extended & 1) << 15);
  return hexU16LE(hdr) + dob.map(hexU32LE).join('');
}

function fixedPdo(mv, ma) {
  return ((((mv / 50) & 0x3ff) << 10) | ((ma / 10) & 0x3ff)) >>> 0;
}

function ppsApdo(minMv, maxMv, ma) {
  return ((3 << 30) | (((maxMv / 100) & 0xff) << 17) | (((minMv / 100) & 0xff) << 8) | ((ma / 50) & 0x7f)) >>> 0;
}

function eprAvsApdo(minMv, maxMv, pdpW) {
  return ((3 << 30) | (1 << 28) | (((maxMv / 100) & 0x1ff) << 17) | (((minMv / 100) & 0xff) << 8) | (pdpW & 0xff)) >>> 0;
}

function sprAvsApdo(max9to15Ma, max15to20Ma) {
  return ((3 << 30) | (2 << 28) | (((max9to15Ma / 10) & 0x3ff) << 10) | ((max15to20Ma / 10) & 0x3ff)) >>> 0;
}

function fixedRdo(pos, opMa, maxMa = opMa) {
  return (((pos & 0xf) << 28) | (((opMa / 10) & 0x3ff) << 10) | ((maxMa / 10) & 0x3ff)) >>> 0;
}

function ppsRdo(pos, mv, ma) {
  return (((pos & 0xf) << 28) | (((mv / 20) & 0x7ff) << 9) | ((ma / 50) & 0x7f)) >>> 0;
}

function avsRdo(pos, mv, ma) {
  return (((pos & 0xf) << 28) | (((mv / 25) & 0xfff) << 9) | ((ma / 50) & 0x7f)) >>> 0;
}

// Minimal SVG DOM stub for headless Node testing
class FakeEl {
  constructor(tag) {
    this.tagName = tag;
    this.attrs = new Map();
    this.children = [];
    this.textContent = '';
  }
  setAttribute(k, v) { this.attrs.set(k, String(v)); }
  getAttribute(k) { return this.attrs.get(k) ?? null; }
  appendChild(c) { this.children.push(c); return c; }
  append(...cs) { for (const c of cs) this.children.push(c); }
  replaceChildren(...cs) { this.children = [...cs]; }
  queryAll(pred, out = []) {
    if (pred(this)) out.push(this);
    for (const c of this.children) c.queryAll(pred, out);
    return out;
  }
  queryOne(pred) {
    return this.queryAll(pred)[0] || null;
  }
}

function withFakeDom(fn) {
  const prev = globalThis.document;
  globalThis.document = {
    createElementNS: (_ns, tag) => new FakeEl(tag),
  };
  try {
    return fn();
  } finally {
    if (prev === undefined) delete globalThis.document;
    else globalThis.document = prev;
  }
}

test('formatKm3Digits matches KM003C firmware 9-char "%d.%03d %03d" truncation', () => {
  assert.equal(formatKm3Digits(0), '0.000 000');
  assert.equal(formatKm3Digits(5.012345), '5.012 345');
  assert.equal(formatKm3Digits(20.04512), '20.045 12');
  assert.equal(formatKm3Digits(139.7158), '139.715 8');
  assert.equal(formatKm3Digits(-1.854321), '1.854 321');
  assert.equal(formatKm3Digits(NaN), '0.000 000');
  for (const ch of '0123456789.-') {
    assert.ok(DIN44_GLYPHS[ch] && DIN44_GLYPHS[ch].length > 8, `glyph ${ch} defined`);
  }
});

test('extractPdContract: Fixed PDO, PPS renegotiation, Reject, VDM SVID, Hard Reset, and Detach', () => {
  const pdRing = new PdRing(64);
  assert.equal(extractPdContract(pdRing).active, false);

  const srcCaps = buildPdMsg(1, 2, [
    fixedPdo(5000, 3000),
    fixedPdo(9000, 3000),
    fixedPdo(15000, 3000),
    fixedPdo(20000, 3250),
    ppsApdo(3300, 11000, 3000),
  ]);
  const accept = buildPdMsg(3, 2, []);
  const reject = buildPdMsg(4, 2, []);
  const psRdy = buildPdMsg(6, 2, []);

  // Attach on CC1 + Fixed 20V 3.25A (65W)
  pdRing.push({ tUs: 100, kind: 'connect', sop: 0, ev: 0x10, dataHex: '' });
  pdRing.push({ tUs: 200, kind: 'msg', sop: 0, ev: 0, dataHex: srcCaps });
  pdRing.push({ tUs: 300, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [fixedRdo(4, 3250, 3250)], { prole: 0 }) });
  pdRing.push({ tUs: 400, kind: 'msg', sop: 0, ev: 0, dataHex: accept });
  pdRing.push({ tUs: 500, kind: 'msg', sop: 0, ev: 0, dataHex: psRdy });

  // SOP' cable plug message must NOT disturb port contract
  pdRing.push({ tUs: 550, kind: 'msg', sop: 1, ev: 0, dataHex: buildPdMsg(15, 2, [((0xff00 << 16) | (1 << 15) | (1 << 6) | 1) >>> 0, 0x1234]) });

  // SOP Discover Identity ACK (Apple VID 0x05ac)
  pdRing.push({ tUs: 600, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(15, 2, [((0xff00 << 16) | (1 << 15) | (1 << 6) | 1) >>> 0, 0x05ac]) });

  const c1 = extractPdContract(pdRing);
  assert.equal(c1.active, true);
  assert.equal(c1.ccPin, 1);
  assert.equal(c1.pdoType, 'FIX');
  assert.equal(c1.pos, 4);
  assert.equal(c1.volts, 20);
  assert.equal(c1.amps, 3.25);
  assert.equal(c1.watts, 65);
  assert.equal(c1.line1, 'PD3.0 65W');
  assert.equal(c1.line2, 'Pos:4 FIX:20V-3.25A');
  assert.equal(c1.line3, 'SRC:5 SVID:0x05ac Apple');

  // Cached hit returns identical object
  assert.strictEqual(extractPdContract(pdRing), c1);

  // Rejected request preserves existing 20V Fixed contract
  pdRing.push({ tUs: 700, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [fixedRdo(1, 1000, 1000)], { prole: 0 }) });
  pdRing.push({ tUs: 750, kind: 'msg', sop: 0, ev: 0, dataHex: reject });
  const cRej = extractPdContract(pdRing);
  assert.equal(cRej.line1, 'PD3.0 65W');
  assert.equal(cRej.line2, 'Pos:4 FIX:20V-3.25A');

  // Live renegotiation to PPS APDO 9.00V / 3.00A (27W)
  pdRing.push({ tUs: 800, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [ppsRdo(5, 9000, 3000)], { prole: 0 }) });
  pdRing.push({ tUs: 850, kind: 'msg', sop: 0, ev: 0, dataHex: accept });
  const cPps = extractPdContract(pdRing);
  assert.equal(cPps.pdoType, 'PPS');
  assert.equal(cPps.pos, 5);
  assert.equal(cPps.volts, 9);
  assert.equal(cPps.amps, 3);
  assert.equal(cPps.watts, 27);
  assert.equal(cPps.line1, 'PD3.0 27W');
  assert.equal(cPps.line2, 'Pos:5 PPS:9.00V-3.00A');

  // Hard Reset clears active contract until re-advertised, keeps CC pin
  pdRing.push({ tUs: 900, kind: 'hard_reset', sop: 5, ev: 0, dataHex: '' });
  const cHr = extractPdContract(pdRing);
  assert.equal(cHr.active, false);

  // Re-establish on PD 2.0 9V 2A (18W)
  pdRing.push({ tUs: 950, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(1, 1, [fixedPdo(5000, 3000), fixedPdo(9000, 2000)]) });
  pdRing.push({ tUs: 980, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 1, [fixedRdo(2, 2000, 2000)], { prole: 0 }) });
  pdRing.push({ tUs: 990, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(6, 1, []) }); // PS_RDY without Accept
  const cPd2 = extractPdContract(pdRing);
  assert.equal(cPd2.active, true);
  assert.equal(cPd2.ccPin, 1);
  assert.equal(cPd2.line1, 'PD2.0 18W');
  assert.equal(cPd2.line2, 'Pos:2 FIX:9V-2.00A');
  assert.equal(cPd2.line3, 'SRC:2');

  // Detach clears everything
  pdRing.push({ tUs: 1000, kind: 'disconnect', sop: 0, ev: 0, dataHex: '' });
  const cDet = extractPdContract(pdRing);
  assert.equal(cDet.active, false);
  assert.equal(cDet.ccPin, 0);
});

test('extractPdContract: PD 3.1 EPR_Source_Capabilities + EPR AVS, PD 3.2 SPR AVS, and mid-stream VBUS fallback', () => {
  // Chunked EPR_Source_Capabilities (9 slots: 5 SPR + 2 zero pads + 2 EPR = 7 real PDOs)
  const eprPdos = [
    fixedPdo(5000, 3000),
    fixedPdo(9000, 3000),
    fixedPdo(15000, 3000),
    fixedPdo(20000, 5000),
    ppsApdo(3300, 21000, 5000),
    0,
    0,
    fixedPdo(28000, 5000),
    eprAvsApdo(15000, 28000, 140),
  ];
  const rawBytes = new Uint8Array(eprPdos.length * 4);
  const dv = new DataView(rawBytes.buffer);
  eprPdos.forEach((p, i) => dv.setUint32(i * 4, p, true));
  const toHex = (arr) => [...arr].map((b) => b.toString(16).padStart(2, '0')).join('');

  // Chunk 0 (26 bytes) + Chunk 1 (10 bytes), ext type = 17
  const dataSize = rawBytes.length; // 36 bytes
  const chunk0 = hexU16LE((1 << 15) | (7 << 12) | (2 << 6) | (1 << 8) | 17)
    + hexU16LE((1 << 15) | (0 << 11) | dataSize)
    + toHex(rawBytes.subarray(0, 26));
  const chunk1 = hexU16LE((1 << 15) | (3 << 12) | (2 << 6) | (1 << 8) | 17)
    + hexU16LE((1 << 15) | (1 << 11) | dataSize)
    + toHex(rawBytes.subarray(26));

  const eprReq = buildPdMsg(9, 2, [avsRdo(9, 28000, 5000), eprPdos[8]], { prole: 0 });
  const accept = buildPdMsg(3, 2, []);

  const cEpr = extractPdContract([
    { tUs: 10, kind: 'connect', sop: 0, ev: 0x20, dataHex: '' },
    { tUs: 20, kind: 'msg', sop: 0, ev: 0, dataHex: chunk0 },
    { tUs: 30, kind: 'msg', sop: 0, ev: 0, dataHex: chunk1 },
    { tUs: 40, kind: 'msg', sop: 0, ev: 0, dataHex: eprReq },
    { tUs: 50, kind: 'msg', sop: 0, ev: 0, dataHex: accept },
  ]);
  assert.equal(cEpr.active, true);
  assert.equal(cEpr.isEpr, true);
  assert.equal(cEpr.ccPin, 2);
  assert.equal(cEpr.pdoType, 'AVS');
  assert.equal(cEpr.srcCount, 7, 'zero-padded EPR slots excluded from SRC count');
  assert.equal(cEpr.line1, 'PD3.1 EPR 140W');
  assert.equal(cEpr.line2, 'Pos:9 AVS:28.00V-5.00A');
  assert.equal(cEpr.line3, 'SRC:7');

  // PD 3.2 SPR AVS APDO (subtype 2)
  const cSprAvs = extractPdContract([
    { tUs: 10, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(1, 2, [fixedPdo(5000, 3000), sprAvsApdo(3000, 2250)]) },
    { tUs: 20, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [avsRdo(2, 15000, 3000)], { prole: 0 }) },
    { tUs: 30, kind: 'msg', sop: 0, ev: 0, dataHex: accept },
  ]);
  assert.equal(cSprAvs.isSprAvs, true);
  assert.equal(cSprAvs.isEpr, false);
  assert.equal(cSprAvs.line1, 'PD3.2 45W');
  assert.equal(cSprAvs.line2, 'Pos:2 AVS:15.00V-3.00A');

  // Mid-stream PPS Request without seen Source_Capabilities -> VBUS heuristic
  const cMid = extractPdContract([
    { tUs: 10, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [ppsRdo(6, 9000, 3000)], { prole: 0 }) },
    { tUs: 20, kind: 'msg', sop: 0, ev: 0, dataHex: accept },
  ], { vbusV: 9.02 });
  assert.equal(cMid.active, true);
  assert.equal(cMid.line1, 'PD3.0 27W');
  assert.equal(cMid.line2, 'Pos:6 PPS?:9.00V-3.00A');
  assert.equal(cMid.line3, 'SRC: [ N/A ]');
});

test('classifyFallbackProtocol matches KM003C QC/Apple/Samsung/DCP/FCP rules', () => {
  assert.equal(classifyFallbackProtocol(5.05, 2.71, 2.70).line1, 'Apple 2.4A');
  assert.equal(classifyFallbackProtocol(5.02, 0.02, 0.01).line1, 'DCP');
  assert.equal(classifyFallbackProtocol(5.02, 1.25, 1.24).line1, 'DCP');
  assert.equal(classifyFallbackProtocol(5.02, 0.60, 0.01).line1, 'QC2.0 5V');
  assert.equal(classifyFallbackProtocol(5.02, 0.60, 0.01).line2, 'FCP | SCP | AFC');
  assert.equal(classifyFallbackProtocol(9.05, 3.25, 0.60).line1, 'QC2.0 9V');
  assert.equal(classifyFallbackProtocol(9.05, 1.20, 1.20).line1, 'Samsung 2.0A');
  assert.equal(classifyFallbackProtocol(9.05, 1.20, 1.20).line2, 'SFCP 9V');
  assert.equal(classifyFallbackProtocol(12.05, 0.60, 0.60).line1, 'QC2.0 12V');
  assert.equal(classifyFallbackProtocol(20.05, 3.25, 3.25).line1, 'QC2.0 20V');
  assert.equal(classifyFallbackProtocol(6.40, 0.60, 3.25).line1, 'QC3.0 | QC3+');
  assert.equal(classifyFallbackProtocol(2.50, 0.0, 0.0).line1, '[ N/A ]');
  assert.equal(classifyFallbackProtocol(5.0, NaN, NaN).line1, '[ N/A ]');
});

test('km003cTheme SVG renderer updates DIN digits, bars, arrows, temp, CC highlight, and live PD/fallback transitions', () => {
  withFakeDom(() => {
    const chs = defaultChannels({ cc: true, dpdm: true, temp: true });
    const ring = new SampleRing(chs, 16);
    const pdRing = new PdRing(32);
    const container = new FakeEl('div');
    const theme = Object.create(km003cTheme);
    theme.mount(container);

    const svg = container.children[0];
    assert.equal(svg.tagName, 'svg');
    assert.equal(svg.getAttribute('viewBox'), '0 0 240 240');

    const desc = {
      vMax: 50, iMax: 6, pMax: 300,
      energyNwh: 12_345_600_000, chargeNah: 615_400_000,
      online: true, channels: chs,
    };

    // 1. No sample yet -> blank digits, zero bar width, no arrow
    theme.render({ ring, pdRing, desc });
    assert.equal(theme._vbusGroup.getAttribute('data-value'), '-');
    assert.equal(theme._arrow.getAttribute('d'), '');
    assert.equal(theme._ccBar.getAttribute('opacity'), '0');

    // 2. Live sample + Fixed PD 20V 3.25A on CC1
    ring.pushSample(1_000_000, 1, [20_045_120, 2_345_678, 12_000, 11_000, 1_624_000, 2_000, 34_200], desc.energyNwh, desc.chargeNah);
    pdRing.push({ tUs: 100, kind: 'connect', sop: 0, ev: 0x10, dataHex: '' });
    pdRing.push({ tUs: 200, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(1, 2, [fixedPdo(5000, 3000), fixedPdo(20000, 3250), ppsApdo(3300, 11000, 3000)]) });
    pdRing.push({ tUs: 300, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [fixedRdo(2, 3250, 3250)], { prole: 0 }) });
    pdRing.push({ tUs: 400, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(3, 2, []) });

    theme.render({ ring, pdRing, desc });
    assert.equal(theme._vbusGroup.getAttribute('data-value'), '20.045 12');
    assert.equal(theme._ibusGroup.getAttribute('data-value'), '2.345 678');
    assert.equal(theme._pwrGroup.getAttribute('data-value'), '47.019 39');
    assert.ok(Number(theme._vbusFill.getAttribute('width')) > 90);
    assert.ok(theme._arrow.getAttribute('d').length > 20, 'forward current arrow shown');
    assert.equal(theme._temp.textContent, '34.2°C');
    assert.equal(theme._tempGroup.getAttribute('opacity'), '1');
    assert.match(theme._energy.textContent, /12\.346Wh · 615\.4mAh/);
    assert.equal(theme._protoLine1.textContent, 'PD3.0 65W');
    assert.equal(theme._protoLine2.textContent, 'Pos:2 FIX:20V-3.25A');
    assert.equal(theme._protoLine3.textContent, 'SRC:3');
    assert.equal(theme._ccBar.getAttribute('opacity'), '1');
    assert.equal(theme._ccBar.getAttribute('y'), String(177 + 1 + 2 * 14)); // CC1 row (slot 2)
    assert.equal(theme._auxSlots[2].val.textContent, '1.624V');

    // 3. Renegotiate to PPS on CC2 + reverse current
    pdRing.push({ tUs: 500, kind: 'disconnect', sop: 0, ev: 0, dataHex: '' });
    pdRing.push({ tUs: 600, kind: 'connect', sop: 0, ev: 0x20, dataHex: '' });
    pdRing.push({ tUs: 700, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(1, 2, [fixedPdo(5000, 3000), ppsApdo(3300, 11000, 3000)]) });
    pdRing.push({ tUs: 800, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(2, 2, [ppsRdo(2, 9000, 3000)], { prole: 0 }) });
    pdRing.push({ tUs: 900, kind: 'msg', sop: 0, ev: 0, dataHex: buildPdMsg(3, 2, []) });
    ring.pushSample(2_000_000, 2, [9_012_345, -1_854_321, 4_000, 3_000, 1_000, 1_580_000, 31_000], desc.energyNwh, desc.chargeNah);

    theme.render({ ring, pdRing, desc });
    assert.equal(theme._vbusGroup.getAttribute('data-value'), '9.012 345');
    assert.equal(theme._ibusGroup.getAttribute('data-value'), '1.854 321');
    assert.equal(theme._protoLine1.textContent, 'PD3.0 27W');
    assert.equal(theme._protoLine2.textContent, 'Pos:2 PPS:9.00V-3.00A');
    assert.equal(theme._ccBar.getAttribute('opacity'), '1');
    assert.equal(theme._ccBar.getAttribute('y'), String(177 + 1 + 3 * 14)); // CC2 row (slot 3)

    // 4. Detach -> fallback to Apple 2.4A, hide CC highlight & hide arrow below 150 uA
    pdRing.push({ tUs: 1000, kind: 'disconnect', sop: 0, ev: 0, dataHex: '' });
    ring.pushSample(3_000_000, 3, [5_098_765, 50, 2_710_000, 2_705_000, 0, 0, 29_500], 0, 0);
    theme.render({ ring, pdRing, desc: { ...desc, energyNwh: 0, chargeNah: 0 } });
    assert.equal(theme._protoLine1.textContent, 'Apple 2.4A');
    assert.equal(theme._protoLine2.textContent, '[ N/A ]');
    assert.equal(theme._protoLine3.textContent, '');
    assert.equal(theme._ccBar.getAttribute('opacity'), '0');
    assert.equal(theme._arrow.getAttribute('d'), '', 'arrow hidden below 150 uA');

    // 5. Non-KM003C meter with custom aux channel falls back to dynamic badge
    const customChs = [
      normalizeChannel({ id: 'vbus', label: 'VBUS', unit: 'V', axis: METER_AXIS.VOLT, decimals: 4, scale_num: 1, scale_den: 1_000_000 }, 0),
      normalizeChannel({ id: 'ibus', label: 'IBUS', unit: 'A', axis: METER_AXIS.CURR, decimals: 4, scale_num: 1, scale_den: 1_000_000 }, 1),
      normalizeChannel({ id: 'vaux', label: 'AUX', unit: 'V', axis: METER_AXIS.VOLT, decimals: 2, scale_num: 1, scale_den: 1_000_000, color_rgb: 0xffaa00 }, 2),
    ];
    const customRing = new SampleRing(customChs, 8);
    customRing.pushSample(1_000_000, 1, [5_000_000, 500_000, 3_300_000], 0, 0);
    theme.render({ ring: customRing, pdRing: null, desc: { vMax: 24, iMax: 5, pMax: 120, online: true, channels: customChs } });
    assert.equal(theme._auxSlots[0].badge.getAttribute('opacity'), '1');
    assert.equal(theme._auxSlots[0].lbl.textContent, 'AUX');
    assert.equal(theme._auxSlots[0].val.textContent, '3.30V');
    assert.equal(theme._auxSlots[1].badge.getAttribute('opacity'), '0');
  });
});
