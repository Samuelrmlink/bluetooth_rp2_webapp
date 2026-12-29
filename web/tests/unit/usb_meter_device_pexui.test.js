import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { gzipSync } from 'node:zlib';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

import * as km003c from '../../../pex/modules/drivers/usb_meter/web_lite/km003c/index.js';
import * as km001 from '../../../pex/modules/drivers/usb_meter/web_lite/km001/index.js';
import * as adv from '../../../pex/modules/drivers/usb_meter/web_lite/adv/index.js';

const here = dirname(fileURLToPath(import.meta.url));
const KM003C_PATH = resolve(here, '../../../pex/modules/drivers/usb_meter/web_lite/km003c/index.js');
const KM001_PATH = resolve(here, '../../../pex/modules/drivers/usb_meter/web_lite/km001/index.js');
const ADV_PATH = resolve(here, '../../../pex/modules/drivers/usb_meter/web_lite/adv/index.js');

function makeMockCanvasCtx() {
  const ops = [];
  return {
    ops,
    strokeStyle: '',
    fillStyle: '',
    lineWidth: 1,
    font: '',
    setTransform(...a) { ops.push(['setTransform', ...a]); },
    clearRect(...a) { ops.push(['clearRect', ...a]); },
    beginPath() { ops.push(['beginPath']); },
    moveTo(x, y) { ops.push(['moveTo', x, y]); },
    lineTo(x, y) { ops.push(['lineTo', x, y]); },
    stroke() { ops.push(['stroke', this.strokeStyle]); },
    fillText(t, x, y) { ops.push(['fillText', t, x, y]); },
  };
}

function makeMockEl({ withCanvas = true } = {}) {
  const ctx = withCanvas ? makeMockCanvasCtx() : null;
  const mkNode = (sel = '') => {
    const classes = new Set();
    return {
      sel,
      value: '',
      checked: false,
      hidden: false,
      disabled: false,
      textContent: '',
      innerHTML: '',
      className: '',
      width: 0,
      height: 0,
      clientWidth: 360,
      clientHeight: 150,
      dataset: {},
      style: {},
      classList: {
        toggle(c, force) {
          if (force === undefined) {
            if (classes.has(c)) classes.delete(c); else classes.add(c);
          } else if (force) classes.add(c); else classes.delete(c);
        },
        contains(c) { return classes.has(c); },
      },
      getContext: (kind) => (kind === '2d' && sel.includes('cv') ? ctx : null),
      addEventListener() {},
    };
  };
  const cache = new Map();
  const get = (sel) => {
    const norm = sel.replace(/\[data-k="([^"]+)"\]/, '[data-k=$1]');
    if (!cache.has(norm)) cache.set(norm, mkNode(norm));
    return cache.get(norm);
  };
  const tabBtns = ['live', 'pd', 'ctrl'].map((t) => {
    const n = mkNode(`tab:${t}`);
    n.dataset.tab = t;
    return n;
  });
  const panes = ['live', 'pd', 'ctrl'].map((t) => {
    const n = mkNode(`pane:${t}`);
    n.dataset.pane = t;
    return n;
  });
  const listeners = new Map();
  return {
    innerHTML: '',
    ctx,
    tabBtns,
    panes,
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(fn);
    },
    dispatch(type, ev) {
      for (const fn of listeners.get(type) || []) fn(ev);
    },
    querySelector: (sel) => get(sel),
    querySelectorAll: (sel) => (sel === '[data-tab]' ? tabBtns : sel === '[data-pane]' ? panes : []),
    node: (k) => get(`[data-k=${k}]`),
  };
}

function makeMockApp(callImpl, opts = {}) {
  const added = [];
  const removed = [];
  const shown = [];
  const subs = new Map();
  const calls = [];
  const windows = new Map();
  let unsubCount = 0;

  const app = {
    peerName: opts.peerName,
    windows,
    ws: {
      transport: opts.transport,
      _node: opts._node,
      async call(op, params) {
        calls.push({ op, params });
        return callImpl ? callImpl(op, params) : {};
      },
      on(topic, fn) {
        if (!subs.has(topic)) subs.set(topic, new Set());
        subs.get(topic).add(fn);
        return () => {
          unsubCount++;
          subs.get(topic)?.delete(fn);
        };
      },
    },
    addWindow(id, meta, factory) {
      added.push({ id, meta, factory });
      windows.set(id, { meta, factory });
    },
    removeWindow(id) {
      removed.push(id);
      windows.delete(id);
    },
    show(id) {
      shown.push(id);
    },
    importBoardModule: opts.importBoardModule,
  };

  const emit = (topic, ev) => {
    for (const fn of subs.get(topic) || []) fn(ev);
  };

  return { app, added, removed, shown, subs, calls, emit, getUnsubCount: () => unsubCount };
}

function encodeFmt2Batch({ t0Us, dts, rows }) {
  const nCh = rows[0].length;
  const stride = 2 + nCh * 4;
  const buf = new ArrayBuffer(rows.length * stride);
  const dv = new DataView(buf);
  for (let i = 0; i < rows.length; i++) {
    const off = i * stride;
    dv.setUint16(off, dts[i], true);
    for (let c = 0; c < nCh; c++) dv.setInt32(off + 2 + c * 4, rows[i][c], true);
  }
  return {
    fmt: 2,
    n_ch: nCh,
    stride,
    t0_us: t0Us,
    seq0: 100,
    n: rows.length,
    b64: Buffer.from(buf).toString('base64'),
  };
}

function encodeFmt1Batch({ tsList, seqList, rows }) {
  const nCh = rows[0].length;
  const stride = 12 + nCh * 4;
  const buf = new ArrayBuffer(rows.length * stride);
  const dv = new DataView(buf);
  for (let i = 0; i < rows.length; i++) {
    const off = i * stride;
    const t = tsList[i];
    dv.setUint32(off, t >>> 0, true);
    dv.setUint32(off + 4, Math.floor(t / 4294967296) >>> 0, true);
    dv.setUint32(off + 8, seqList[i] >>> 0, true);
    for (let c = 0; c < nCh; c++) dv.setInt32(off + 12 + c * 4, rows[i][c], true);
  }
  return {
    fmt: 1,
    n_ch: nCh,
    stride,
    n: rows.length,
    b64: Buffer.from(buf).toString('base64'),
  };
}

const flush = () => new Promise((r) => setTimeout(r, 0));

test('all three USB meter lite modules have zero static imports, strict isolation, and compact budgets', async () => {
  const [srcK3, srcK1, srcAdv] = await Promise.all([
    readFile(KM003C_PATH, 'utf8'),
    readFile(KM001_PATH, 'utf8'),
    readFile(ADV_PATH, 'utf8'),
  ]);

  const staticImportRe = /^\s*import\s+[\s\S]*?\s+from\s+['"]/m;
  const dynImportRe = /\bimport\s*\(/;
  assert.equal(staticImportRe.test(srcK3), false, 'km003c must have zero static imports');
  assert.equal(dynImportRe.test(srcK3), false, 'km003c must have zero dynamic imports');
  assert.equal(staticImportRe.test(srcK1), false, 'km001 must have zero static imports');
  assert.equal(dynImportRe.test(srcK1), false, 'km001 must have zero dynamic imports');
  assert.equal(staticImportRe.test(srcAdv), false, 'adv launcher must have zero static imports');

  // Model isolation: KM001 must not contain KM003C/PD/CC trigger code; KM003C must not contain KM001 5-ch recorder cmds.
  assert.equal(/\b(km003c|pdtest|qctest|cc1|cc2|usb_meter\.pd)\b/i.test(srcK1), false, 'km001 must be PD/KM003C-free');
  assert.equal(/\b(km001|record_start|record_clear|record_config|counters_refresh)\b/i.test(srcK3), false, 'km003c must be KM001-free');

  // Compact budgets (dramatically smaller than full uPlot + tsgraph bundle)
  assert.ok(Buffer.byteLength(srcK3, 'utf8') <= 40 * 1024, 'km003c raw size compact');
  assert.ok(gzipSync(srcK3, { level: 9 }).length <= 13.5 * 1024, 'km003c gzip size compact');
  assert.ok(Buffer.byteLength(srcK1, 'utf8') <= 24 * 1024, 'km001 raw size compact');
  assert.ok(gzipSync(srcK1, { level: 9 }).length <= 8.5 * 1024, 'km001 gzip size compact');
  assert.ok(Buffer.byteLength(srcAdv, 'utf8') <= 10 * 1024, 'adv launcher raw size compact');
  assert.ok(gzipSync(srcAdv, { level: 9 }).length <= 3.8 * 1024, 'adv launcher gzip size compact');
});

test('versioning exports, window metadata, and register/unregister contract match PEX UI spec', () => {
  for (const [mod, winId, title, short] of [
    [km003c, 'usb_meter_km003c', 'KM003C', 'KM003C'],
    [km001, 'usb_meter_km001', 'KM001', 'KM001'],
    [adv, 'usb_meter_adv', 'USB Meters (Advanced)', 'USB Meters (Adv)'],
  ]) {
    assert.equal(mod.MIN_SHELL_API, 1);
    assert.match(mod.UI_VERSION, /^\d+\.\d+\.\d+$/);
    assert.equal(mod.WIN_ID, winId);
    assert.equal(typeof mod.register, 'function');
    assert.equal(typeof mod.unregister, 'function');

    const { app, added, removed } = makeMockApp();
    mod.register(app);
    if (winId === 'usb_meter_adv') {
      // usb_meter_adv eagerly registers lightweight lazy proxies for every suite window
      // so Readout, Meter Graph, USB-PD, Trigger, DFU Flasher, and Hub appear immediately
      // in the window picker without eagerly fetching index.js.
      assert.equal(added.length, 7);
      assert.deepEqual(added.map((a) => a.id), [
        'usb_meter_adv', 'usb_meter', 'usb_meter.readout', 'usb_meter.graph',
        'usb_meter.pd', 'usb_meter.trigger', 'usb_meter.flasher',
      ]);
    } else {
      assert.equal(added.length, 1);
    }
    assert.equal(added[0].id, winId);
    assert.equal(added[0].meta.title, title);
    assert.equal(added[0].meta.short, short);
    assert.equal(added[0].meta.group, 'USB Meters');

    mod.unregister(app);
    assert.ok(removed.includes(winId));
    assert.throws(() => mod.register(null));
  }
  assert.equal(typeof km003c.saveState, 'function');
  assert.equal(typeof km003c.restoreState, 'function');
  assert.equal(typeof km001.saveState, 'function');
  assert.equal(typeof km001.restoreState, 'function');
});

test('pure helpers: model matching, engineering formatting, transport detection', () => {
  // KM003C matcher
  assert.equal(km003c.isKm003cMeter({ driver: 'km003c' }), true);
  assert.equal(km003c.isKm003cMeter({ model: 'POWER-Z KM003C' }), true);
  assert.equal(km003c.isKm003cMeter({ vid: 0x5fc9, pid: 0x0063 }), true);
  assert.equal(km003c.isKm003cMeter({ driver: 'km001', model: 'KM001C' }), false);
  assert.equal(km003c.isKm003cMeter(null), false);

  // KM001 matcher
  assert.equal(km001.isKm001Meter({ driver: 'km001' }), true);
  assert.equal(km001.isKm001Meter({ model: 'KM001-Pro' }), true);
  assert.equal(km001.isKm001Meter({ vid: 0x0483, pid: 0x5750 }), true);
  assert.equal(km001.isKm001Meter({ vid: 0x0416, pid: 0x5f50 }), true);
  assert.equal(km001.isKm001Meter({ driver: 'km003c', model: 'KM003C' }), false);

  // formatEngineering
  assert.equal(km003c.formatEngineering(null, 'V'), '—');
  assert.equal(km003c.formatEngineering(NaN, 'A'), '—');
  assert.equal(km003c.formatEngineering(5.1234, 'V', 4), '5.1234 V');
  assert.equal(km003c.formatEngineering(0.245, 'A', 4), '245.00 mA');
  assert.equal(km003c.formatEngineering(2.5, 'A', 3), '2.500 A');
  assert.equal(km003c.formatEngineering(0.456, 'W', 3), '456.0 mW');
  assert.equal(km003c.formatEngineering(12.345, 'W', 3), '12.345 W');
  assert.equal(km003c.formatEngineering(0.25, 'Wh', 3), '250.00 mWh');
  assert.equal(km003c.formatEngineering(1.5, 'Wh', 3), '1.500 Wh');
  assert.equal(km003c.formatEngineering(1500, 'mAh', 1), '1.500 Ah');
  assert.equal(km003c.formatEngineering(2048, 'B'), '2.0 KB');
  assert.equal(km003c.formatEngineering(2 * 1048576, 'B'), '2.00 MB');

  // detectTransport
  assert.equal(km003c.detectTransport({ ws: {} }), 'ws');
  assert.equal(km003c.detectTransport({ peerName: 'bench-pico', ws: {} }), 'peer_fwd');
  assert.equal(km003c.detectTransport({ ws: { _node: 'node-2' } }), 'peer_fwd');
  assert.equal(km003c.detectTransport({ ws: { transport: 'ble' } }), 'ble');
});

test('decodeSampleBatch decodes binary fmt 2 (delta), binary fmt 1 (uint64), and JSON arrays', () => {
  // Binary fmt 2 (6 ch KM003C)
  const f2 = encodeFmt2Batch({
    t0Us: 1_000_000,
    dts: [0, 10_000, 10_000],
    rows: [
      [5_000_000, 1_000_000, 600_000, 600_000, 1_500_000, 0],
      [9_000_000, 2_000_000, 0, 0, 1_500_000, 0],
      [20_000_000, 3_250_000, 0, 0, 1_500_000, 0],
    ],
  });
  const d2 = km003c.decodeSampleBatch({ ...f2, energy_nwh: 500_000_000, charge_nah: 100_000_000 });
  assert.equal(d2.length, 3);
  assert.equal(d2[0].tUs, 1_000_000);
  assert.equal(d2[1].tUs, 1_010_000);
  assert.equal(d2[2].tUs, 1_020_000);
  assert.equal(d2[2].seq, 102);
  assert.equal(d2[2].values[0], 20_000_000);
  assert.equal(d2[2].values[1], 3_250_000);
  assert.equal(d2[0].energyNwh, 500_000_000);

  // Binary fmt 1 (5 ch KM001, 64-bit timestamp > 2^32)
  const bigTs = 5_000_000_000;
  const f1 = encodeFmt1Batch({
    tsList: [bigTs, bigTs + 100_000],
    seqList: [7, 8],
    rows: [
      [5_100_000, 500_000, 2700, 2700, 315],
      [5_120_000, 510_000, 2710, 2690, 316],
    ],
  });
  const d1 = km001.decodeSampleBatch(f1);
  assert.equal(d1.length, 2);
  assert.equal(d1[0].tUs, bigTs);
  assert.equal(d1[0].seq, 7);
  assert.equal(d1[1].tUs, bigTs + 100_000);
  assert.equal(d1[1].values[2], 2710);
  assert.equal(d1[1].values[4], 316);

  // JSON samples fallback
  const dj = km003c.decodeSampleBatch({
    n_ch: 2,
    samples: [[1000, 5_000_000, 1_500_000], { ts_us: 2000, seq: 9, values: [9_000_000, 2_000_000] }],
  });
  assert.equal(dj.length, 2);
  assert.equal(dj[0].values[0], 5_000_000);
  assert.equal(dj[1].seq, 9);
  assert.equal(dj[1].values[1], 2_000_000);
});

test('decodePdPacket decodes Source_Cap (Fixed + PPS), Request, GoodCRC, VDM, and events', () => {
  // Source_Cap (type=1, ndo=2, SRC/DFP): header 0x21a1 -> LE a1 21
  // PDO1 Fixed 5.0V/3.00A: (100 << 10) | 300 = 0x0001912c -> LE 2c 91 01 00
  // PDO2 PPS 3.3-11.0V/3.0A: (3<<30) | (110<<17) | (33<<8) | 60 = 0xc0dc213c -> LE 3c 21 dc c0
  const cap = km003c.decodePdPacket({ kind: 'msg', cc_pin: 1, tx: 0, meter_ms: 1234, data_hex: 'a1212c9101003c21dcc0' });
  assert.equal(cap.msg, 'Source_Cap');
  assert.equal(cap.cc, 'CC1');
  assert.equal(cap.role, 'SRC/DFP');
  assert.match(cap.summary, /5\.0V\/3\.00A/);
  assert.match(cap.summary, /PPS 3\.3-11\.0V\/3\.0A/);

  // Request (type=2, ndo=1, SNK/UFP): header 0x1082 -> LE 82 10; RDO PDO #2, 2.00A / 3.00A -> (2<<28)|(200<<10)|300 = 0x2003212c
  const req = km003c.decodePdPacket({ kind: 0, cc_pin: 2, tx: 1, data_hex: '82102c210320' });
  assert.equal(req.msg, 'Request');
  assert.equal(req.dir, 'TX');
  assert.equal(req.role, 'SNK/UFP');
  assert.match(req.summary, /PDO #2/);

  // GoodCRC (ctrl type=1, ndo=0): header 0x01a1 -> LE a1 01
  const crc = km003c.decodePdPacket({ kind: 'msg', data_hex: 'a101' });
  assert.equal(crc.msg, 'GoodCRC');

  // Non-message attach, detach, hard_reset events + summarizePdState contract lifecycle
  const att = km003c.decodePdPacket({ kind: 1, cc_pin: 1, ts_us: 500_000 });
  assert.equal(att.kind, 'attach');
  assert.equal(att.msg, 'Attach');
  assert.match(att.summary, /CC1 attached/);

  const det = km003c.decodePdPacket({ kind: 'disconnect', cc_pin: 1, meter_ms: 4200 });
  assert.equal(det.kind, 'detach');
  assert.equal(det.msg, 'Detach');
  assert.match(det.summary, /CC1 detached/);

  const hr = km003c.decodePdPacket({ kind: 3, cc_pin: 1, tx: false, meter_ms: 3000 });
  assert.equal(hr.kind, 'hard_reset');
  assert.equal(hr.msg, 'Hard Reset');

  // Accept (ctrl type=3, ndo=0) & PS_RDY (ctrl type=6, ndo=0)
  const acc = km003c.decodePdPacket({ kind: 'msg', cc_pin: 1, data_hex: 'a301' });
  const rdy = km003c.decodePdPacket({ kind: 'msg', cc_pin: 1, data_hex: 'a601' });
  // Request PDO #1 Fixed 5V/3A -> (1<<28)|(300<<10)|300 = 0x1004b12c -> LE 2c b1 04 10
  const reqFixed = km003c.decodePdPacket({ kind: 'msg', cc_pin: 1, data_hex: '82102cb10410' });
  // Request PDO #2 PPS 9.00V/2.50A -> (2<<28)|(450<<9)|50 = 0x20038432 -> LE 32 84 03 20
  const reqPps = km003c.decodePdPacket({ kind: 'msg', cc_pin: 1, data_hex: '821032840320' });

  const sumFixed = km003c.summarizePdState([att, cap, reqFixed, acc, rdy]);
  assert.equal(sumFixed.attached, true);
  assert.equal(sumFixed.cc, 'CC1');
  assert.equal(sumFixed.attachCount, 1);
  assert.equal(sumFixed.detachCount, 0);
  assert.equal(sumFixed.sourceCaps.length, 2);
  assert.equal(sumFixed.contract.pdoIdx, 1);
  assert.equal(sumFixed.contract.type, 'Fixed');
  assert.equal(sumFixed.contract.label, '5.0V / 3.00A');
  assert.equal(sumFixed.contract.state, 'PS_RDY');

  const sumPps = km003c.summarizePdState([att, cap, reqPps, acc, rdy]);
  assert.equal(sumPps.contract.pdoIdx, 2);
  assert.equal(sumPps.contract.type, 'PPS');
  assert.equal(sumPps.contract.label, '9.00V / 2.50A');
  assert.equal(sumPps.contract.state, 'PS_RDY');

  const sumDet = km003c.summarizePdState([att, cap, reqPps, acc, rdy, hr, det]);
  assert.equal(sumDet.attached, false);
  assert.equal(sumDet.attachCount, 1);
  assert.equal(sumDet.detachCount, 1);
  assert.equal(sumDet.resetCount, 1);
  assert.equal(sumDet.contract.state, 'Detached');
  assert.equal(sumDet.sourceCaps.length, 0);
});

test('KM003C mounted lifecycle: peer_fwd gentle sps, live adc/pd, triggers with confirm gate, lease release, saveState', async () => {
  const statusPayload = {
    meters: [
      {
        dev_id: 1,
        serial: 'KM3C-001',
        model: 'POWER-Z KM003C',
        driver: 'km003c',
        usb_handle: 42,
        streaming: true,
        sps: 50,
        pd_on: true,
        fw_ver: '1.9.8',
        hw_ver: '2.0',
        rates: [2, 10, 50, 1000],
        energy_nwh: 1_500_000_000,
        charge_nah: 300_000_000,
        rec_state: 'idle',
        channels: ['vbus', 'ibus', 'dp', 'dm', 'cc1', 'cc2'].map((id) => ({ id, scale_num: 1, scale_den: 1_000_000 })),
        latest: { ts_us: 1_000_000, values: [5_000_000, 1_000_000, 600_000, 600_000, 1_450_000, 10_000] },
      },
      {
        dev_id: 2,
        serial: 'KM01-IGN',
        model: 'KM001C',
        driver: 'km001',
      },
    ],
    sd: { state: 'mounted' },
    host: { vbus_ctrl: true, vbus_on: true },
  };

  const { app, added, shown, calls, emit, getUnsubCount } = makeMockApp((op, params) => {
    if (op === 'usb_meter.status') return statusPayload;
    if (op === 'usb_meter.vbus') return { ok: true, vbus_on: params.on };
    if (op === 'usb_meter.log_control') return { ok: true, rec_state: params.action === 'start' ? 'recording' : 'stopped', session_id: 'sess01', samples: 12, bytes_written: 1024 };
    return { ok: true };
  }, { peerName: 'remote-pico' });

  const prevConfirm = globalThis.confirm;
  const confirmPrompts = [];
  let confirmResult = false;
  globalThis.confirm = (msg) => { confirmPrompts.push(msg); return confirmResult; };

  km003c.register(app);
  const el = makeMockEl();
  const win = added[0].factory(el);

  try {
    await flush();
    // Filtered out KM001, populated KM003C readout
    assert.equal(el.node('sn').textContent, 'KM3C-001');
    assert.equal(el.node('vbus').textContent, '5.0000 V');
    assert.equal(el.node('cc1').textContent, '1.450V');
    assert.match(el.node('di').textContent, /FW 1\.9\.8/);

    // onShow subscribes with gentle peer_fwd rate (10 Hz)
    win.onShow();
    await flush();
    const subCall = calls.find((c) => c.op === 'usb_meter.subscribe');
    assert.ok(subCall);
    assert.equal(subCall.params.ttl_ms, 30000);
    assert.equal(subCall.params.max_sps, 10);
    assert.equal(subCall.params.pd, true);

    // Live ADC batch updates readouts & draws canvas
    const batch = encodeFmt2Batch({
      t0Us: 2_000_000,
      dts: [0, 500_000],
      rows: [
        [9_000_000, 1_500_000, 0, 0, 1_500_000, 0],
        [9_050_000, 2_000_000, 0, 0, 1_500_000, 0],
      ],
    });
    emit('usb_meter.adc', { serial: 'KM3C-001', ...batch, energy_nwh: 2_000_000_000, charge_nah: 450_000_000 });
    assert.equal(el.node('vbus').textContent, '9.0500 V');
    assert.equal(el.node('ibus').textContent, '2.0000 A');
    assert.equal(el.node('power').textContent, '18.100 W');
    assert.ok(el.ctx.ops.some((o) => o[0] === 'stroke' && o[1] === '#f59e0b'), 'canvas drew VBUS trace');

    // Live PD attach + Source_Cap + Request + PS_RDY + Detach updates summary pills & table
    emit('usb_meter.pd', {
      serial: 'KM3C-001',
      events: [
        { kind: 1, cc_pin: 1, meter_ms: 400 },
        { kind: 'msg', cc_pin: 1, meter_ms: 500, data_hex: 'a1112c910100' },
        { kind: 'msg', cc_pin: 1, meter_ms: 520, data_hex: '82102cb10410' },
        { kind: 'msg', cc_pin: 1, meter_ms: 550, data_hex: 'a601' },
      ],
    });
    assert.equal(el.node('pc').textContent, '4');
    assert.match(el.node('pb2').innerHTML, /Source_Cap/);
    assert.match(el.node('pb2').innerHTML, /Attach/);
    assert.match(el.node('pdl').textContent, /Attached \(CC1\)/);
    assert.match(el.node('pdsum').textContent, /5\.0V \/ 3\.00A.*PS_RDY/);
    assert.match(el.node('pdcap').innerHTML, /5\.0V\/3\.00A/);

    // Backlog button fetches buffered PD events via usb_meter.pd_query
    el.dispatch('click', { target: { dataset: { act: 'pbkl' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.pd_query' && c.params.serial === 'KM3C-001'));

    // Detach updates link pill to Detached
    emit('usb_meter.pd', { serial: 'KM3C-001', events: [{ kind: 2, cc_pin: 1, meter_ms: 900 }] });
    assert.match(el.node('pdl').textContent, /Detached \(CC1\)/);
    assert.match(el.node('pdsum').textContent, /Detached/);

    // Controls: VBUS toggle, SD log toggle, Advanced Graph launcher
    el.dispatch('click', { target: { dataset: { act: 'vb' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.vbus' && c.params.on === false));

    el.dispatch('click', { target: { dataset: { act: 'sd' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.log_control' && c.params.action === 'start'));

    el.dispatch('click', { target: { dataset: { act: 'adv' } } });
    assert.deepEqual(shown, ['usb_meter_adv']);

    // High-voltage trigger blocked when confirm() returns false
    confirmResult = false;
    el.dispatch('click', { target: { dataset: { pdv: '20000', pdo: '5' } } });
    await flush();
    assert.equal(confirmPrompts.length, 1);
    assert.equal(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'pdtest'), false);

    // High-voltage trigger fires when confirm() returns true
    confirmResult = true;
    el.dispatch('click', { target: { dataset: { pdv: '20000', pdo: '5' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'pdtest' && c.params.mv === 20000));

    // Release Trigger does NOT require confirm() and sends pdtest idle + qctest exit
    const beforePrompts = confirmPrompts.length;
    el.dispatch('click', { target: { dataset: { act: 'rel' } } });
    await flush();
    assert.equal(confirmPrompts.length, beforePrompts);
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'pdtest' && c.params.mode === 'idle'));
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'qctest' && c.params.action === 'exit'));

    // saveState / restoreState round-trip across reload
    el.dispatch('click', { target: { dataset: { tab: 'pd' } } });
    el.dispatch('click', { target: { dataset: { act: 'ps' } } });
    const snap = km003c.saveState(app);
    assert.equal(snap.tab, 'pd');
    assert.equal(snap.serial, 'KM3C-001');
    assert.equal(snap.paused, true);
    assert.equal(snap.samples.length, 2);

    // onHide releases lease with ttl_ms: 0
    win.onHide();
    assert.ok(calls.some((c) => c.op === 'usb_meter.subscribe' && c.params.ttl_ms === 0));
  } finally {
    globalThis.confirm = prevConfirm;
    km003c.unregister(app);
  }
  assert.ok(getUnsubCount() >= 5, 'unregister cleaned up event subscriptions');
});

test('KM001 mounted lifecycle: scaling (D+/D- mV, Temp 0.1C), 5-ch recorder controls, confirm erase, WeakMap isolation', async () => {
  const statusPayload = {
    meters: [
      {
        dev_id: 3,
        serial: 'KM01-77',
        model: 'KM001C',
        driver: 'km001',
        streaming: true,
        sps: 10,
        energy_nwh: 500_000_000,
        charge_nah: 120_000_000,
        rec_state: 'idle',
        channels: [
          { id: 'vbus', scale_num: 1, scale_den: 1_000_000 },
          { id: 'ibus', scale_num: 1, scale_den: 1_000_000 },
          { id: 'dp', scale_num: 1, scale_den: 1000 },
          { id: 'dm', scale_num: 1, scale_den: 1000 },
          { id: 'temp', scale_num: 1, scale_den: 10 },
        ],
        latest: { ts_us: 1_000_000, values: [5_120_000, 480_000, 2710, 2690, 325] },
      },
      { dev_id: 9, serial: 'KM3C-IGN', driver: 'km003c', model: 'KM003C' },
    ],
    host: { vbus_ctrl: true, vbus_on: false },
    sd: { state: 'mounted' },
  };

  const { app, added, shown, calls } = makeMockApp((op, params) => {
    if (op === 'usb_meter.status') return statusPayload;
    if (op === 'usb_meter.control' && params.cmd === 'counters') {
      return { ok: true, active_group: 2, recording: true, speed: 1, points: 42, duration_s: 150, charge_uah: 50_000, energy_uwh: 250_000 };
    }
    return { ok: true };
  });

  const prevConfirm = globalThis.confirm;
  let confirmAllow = false;
  globalThis.confirm = () => confirmAllow;

  km001.register(app, { recGroup: 2, winSec: 300 });
  const el = makeMockEl();
  const win = added[0].factory(el);

  try {
    await flush();
    // Exact KM001 scaling check
    assert.equal(el.node('sn').textContent, 'KM01-77');
    assert.equal(el.node('vbus').textContent, '5.1200 V');
    assert.equal(el.node('ibus').textContent, '480.00 mA');
    assert.equal(el.node('dp').textContent, '2.710V');
    assert.equal(el.node('dm').textContent, '2.690V');
    assert.equal(el.node('temp').textContent, '32.5 °C');

    // Read counters & start/stop/config/clear recorder
    el.dispatch('click', { target: { dataset: { act: 'rp' } } });
    await flush();
    assert.match(el.node('rm').textContent, /Ch 3 · REC · Medium · 42 pts/);

    el.dispatch('click', { target: { dataset: { act: 'r1' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'record_start' && c.params.group === 2));

    el.dispatch('click', { target: { dataset: { act: 'r0' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'record_stop'));

    // Erase declined when confirm() is false
    confirmAllow = false;
    el.dispatch('click', { target: { dataset: { act: 'ra' } } });
    await flush();
    assert.equal(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'record_clear'), false);

    // Erase proceeds when confirm() is true
    confirmAllow = true;
    el.dispatch('click', { target: { dataset: { act: 'ra' } } });
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.control' && c.params.cmd === 'record_clear' && c.params.all === true));

    // Advanced Graph button opens usb_meter_adv
    el.dispatch('click', { target: { dataset: { act: 'adv' } } });
    assert.deepEqual(shown, ['usb_meter_adv']);

    // Lease start & release
    win.onShow();
    await flush();
    assert.ok(calls.some((c) => c.op === 'usb_meter.subscribe' && c.params.pd === false && c.params.ttl_ms === 30000));
    win.onHide();
    assert.ok(calls.some((c) => c.op === 'usb_meter.subscribe' && c.params.ttl_ms === 0));

    // Per-app WeakMap isolation with a second app
    const app2 = makeMockApp(() => ({ meters: [] }));
    km001.register(app2.app, { recGroup: 4 });
    assert.equal(km001.saveState(app).recGroup, 2);
    assert.equal(km001.saveState(app2.app).recGroup, 4);
    km001.unregister(app2.app);
  } finally {
    globalThis.confirm = prevConfirm;
    km001.unregister(app);
  }
});

test('usb_meter_adv launcher defers loading until onShow/click, deduplicates, handles errors, and unregisters loaded suite', async () => {
  let importCount = 0;
  let advRegistered = 0;
  let advUnregistered = 0;
  let shouldFail = true;

  const { app, added, removed, shown } = makeMockApp(null, {
    async importBoardModule(path) {
      importCount++;
      assert.equal(path, 'js/pexui/usb_meter/index.js');
      if (shouldFail) throw new Error('network offline');
      return {
        register(a) {
          advRegistered++;
          a.windows.set('usb_meter.graph', {});
        },
        unregister() {
          advUnregistered++;
        },
      };
    },
  });

  adv.register(app);
  const el = makeMockEl();
  const win = added[0].factory(el);

  try {
    // Must NOT load during register() or mount!
    assert.equal(importCount, 0, 'must not fetch advanced bundle during register/mount');

    // First click fails cleanly & shows error
    el.dispatch('click', { target: { dataset: { act: 'load' } } });
    await flush();
    assert.equal(importCount, 1);
    assert.equal(advRegistered, 0);
    assert.match(el.node('st').textContent, /network offline/);
    assert.equal(el.node('lb').disabled, false);

    // Retry via onShow() succeeds, registers advanced module, and opens usb_meter.graph
    shouldFail = false;
    win.onShow();
    win.onShow(); // concurrent call should deduplicate
    await flush();
    assert.equal(importCount, 2, 'deduplicated concurrent loads');
    assert.equal(advRegistered, 1);
    assert.ok(shown.includes('usb_meter.graph'));
  } finally {
    adv.unregister(app);
  }
  assert.equal(advUnregistered, 1, 'unregister() tears down loaded advanced module');
  assert.ok(removed.includes('usb_meter_adv'));
});

test('usb_meter_adv auto-hydrates saved usb_meter.* layout tiles on reload without stealing focus', async () => {
  let importCount = 0;
  let advRegistered = 0;
  const { app, shown } = makeMockApp(async () => ({}), {
    async importBoardModule(entry) {
      importCount++;
      assert.equal(entry, adv.ADV_ENTRY);
      return {
        register(a) {
          advRegistered++;
          a.windows.set('usb_meter.graph', {});
        },
        unregister() {},
      };
    },
  });
  app.wm = { layout: { windows: () => [{ pane: 'usb_meter.graph' }] } };

  adv.register(app);
  await flush();
  try {
    assert.equal(importCount, 1, 'auto-loads advanced bundle when saved layout has usb_meter.*');
    assert.equal(advRegistered, 1);
    assert.equal(shown.length, 0, 'auto-hydration does not steal focus');
  } finally {
    adv.unregister(app);
  }
});

test('usb_meter_adv prefers usb_meter Hub over usb_meter.graph so Readout/PD never eagerly load graphing', async () => {
  const { app, added, shown } = makeMockApp(null, {
    async importBoardModule() {
      return {
        register(a) {
          a.windows.set('usb_meter', {});
          a.windows.set('usb_meter.readout', {});
          a.windows.set('usb_meter.pd', {});
          a.windows.set('usb_meter.graph', {});
        },
        unregister() {},
      };
    },
  });
  adv.register(app);
  const el = makeMockEl();
  const win = added[0].factory(el);
  try {
    win.onShow();
    await flush();
    assert.deepEqual(shown, ['usb_meter'], 'default open lands on usb_meter Hub without opening Graph');
    el.dispatch('click', { target: { dataset: { act: 'pd' } } });
    await flush();
    assert.equal(shown.at(-1), 'usb_meter.pd');
    el.dispatch('click', { target: { dataset: { act: 'readout' } } });
    await flush();
    assert.equal(shown.at(-1), 'usb_meter.readout');
  } finally {
    adv.unregister(app);
  }
});
