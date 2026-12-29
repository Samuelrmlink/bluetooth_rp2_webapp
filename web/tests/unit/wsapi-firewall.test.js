// Pipe Protocol v2 Default-Deny Firewall End-to-End Regression Suite
//
// Exercises EVERY PEX module and its real webapp / UI code against a strict
// default-deny (0x0000) firmware firewall simulator matching src/api/pipe_sub.c:
//   - usb_meter (full suite state.js + km003c web_lite + km001 web_lite)
//   - anker (DeviceHost, AnkerPairingWindow, SolixC1000Window a1761, AnkerA2687Window a2687,
//            anker-scp history & screensaver, pairing prompts)
//   - pinecil (DeviceHost)
//   - ws2812 (DeviceHost)
//   - anker_sim (AnkerSimWindow)
//   - swd (SWD RTT window with dynamically named module swd_rp2350)
//   - mcumgr_ble (MCUmgr BLE window)
//   - mcu_commander (swd_rp2350, mcumgr_ble, rl78_tool0 + hot-load via pex.changed)
//   - esp_flasher (esp_flasher.progress / esp_flasher.event)
//   - GattEventsWindow (gatt_raw opt-in for PEX-link BLE notifications)

import test from 'node:test';
import assert from 'node:assert/strict';

import {
  WsApi,
  TOPIC_NAMES,
  TOPIC_BITS,
  topicBitFor,
  topicMaskFromList,
} from '../../js/wsapi.js';
import { Bus } from '../../js/bus.js';
import { DeviceHost } from '../../js/devices/host.js';
import { UsbMeterStore } from '../../../pex/modules/drivers/usb_meter/web/src/state.js';
import { register as registerKm003c } from '../../../pex/modules/drivers/usb_meter/web_lite/km003c/index.js';
import { register as registerKm001 } from '../../../pex/modules/drivers/usb_meter/web_lite/km001/index.js';
import { SolixC1000Window } from '../../../pex/modules/drivers/anker_web/a1761/index.js';
import { register as registerA2687 } from '../../../pex/modules/drivers/anker_web/a2687/index.js';
import { register as registerAnkerPair } from '../../../pex/modules/drivers/anker_web/index.js';
import { register as registerAnkerSim } from '../../../pex/modules/anker_sim/web/index.js';
import { register as registerSwd } from '../../../pex/modules/swd/web/index.js';
import { register as registerMcuMgr } from '../../../pex/modules/mcumgr_ble/web/index.js';
import { register as registerMcuCommander } from '../../../pex/modules/mcu_commander/web/index.js';

// Full catalog matching every event-producing PEX module in the firmware tree.
const ALL_PEX_MODULES = [
  {
    mod: 'usb_meter',
    evs: [
      { id: 0, t: 'usb_meter.readout', r: 'high' },
      { id: 1, t: 'usb_meter.adc', r: 'burst' },
      { id: 2, t: 'usb_meter.pd', r: 'burst' },
      { id: 3, t: 'usb_meter.roster', r: 'state' },
      { id: 4, t: 'usb_meter.warn', r: 'state' },
    ],
  },
  {
    mod: 'km001',
    evs: [
      { id: 0, t: 'usb_meter.ctrl_result', r: 'rpc' },
    ],
  },
  {
    mod: 'anker',
    evs: [
      { id: 0, t: 'profile.anker.telemetry', r: 'med' },
      { id: 1, t: 'profile.anker.gone', r: 'state' },
      { id: 2, t: 'profile.anker.devices', r: 'state' },
      { id: 3, t: 'profile.anker.pair_prompt', r: 'state' },
      { id: 4, t: 'profile.anker.pair_done', r: 'state' },
    ],
  },
  {
    mod: 'pinecil',
    evs: [
      { id: 0, t: 'profile.pinecil.telemetry', r: 'med' },
    ],
  },
  {
    mod: 'ws2812',
    evs: [
      { id: 0, t: 'profile.ws2812.telemetry', r: 'med' },
      { id: 1, t: 'profile.ws2812.gone', r: 'state' },
    ],
  },
  {
    mod: 'anker_sim',
    evs: [
      { id: 0, t: 'anker_sim.frame', r: 'burst' },
      { id: 1, t: 'anker_sim.state', r: 'state' },
      { id: 2, t: 'anker_sim.mark', r: 'state' },
    ],
  },
  {
    mod: 'swd_rp2350',
    evs: [
      { id: 0, t: 'swd.rtt.attached', r: 'state' },
      { id: 1, t: 'swd.rtt.up', r: 'burst' },
      { id: 2, t: 'swd.rtt.log', r: 'med' },
      { id: 3, t: 'swd.job.step', r: 'rpc' },
      { id: 4, t: 'swd.job.done', r: 'rpc' },
    ],
  },
  {
    mod: 'mcumgr_ble',
    evs: [
      { id: 0, t: 'mcumgr.ready', r: 'state' },
      { id: 1, t: 'mcumgr.down', r: 'state' },
      { id: 2, t: 'mcumgr.rsp', r: 'rpc' },
      { id: 3, t: 'mcumgr.progress', r: 'high' },
      { id: 4, t: 'mcumgr.chunk.done', r: 'rpc' },
      { id: 5, t: 'mcumgr.done', r: 'rpc' },
    ],
  },
  {
    mod: 'rl78_tool0',
    evs: [
      { id: 0, t: 'rl78.progress', r: 'high' },
      { id: 1, t: 'rl78.done', r: 'rpc' },
    ],
  },
  {
    mod: 'esp_flasher',
    evs: [
      { id: 0, t: 'esp_flasher.progress', r: 'high' },
      { id: 1, t: 'esp_flasher.event', r: 'state' },
    ],
  },
];

// Strict Pipe Protocol v2 Firmware Firewall Simulator (mirrors src/api/pipe_sub.c)
class StrictFirewallSim {
  constructor(initialMods = ALL_PEX_MODULES, rpcHandler = null) {
    this.rev = 1;
    this.mods = new Map();
    for (const m of initialMods) {
      this.mods.set(m.mod, { mod: m.mod, evs: m.evs.map((e) => ({ ...e })) });
    }
    this.coreMask = 0;         // STRICT 0x0000 DEFAULT-DENY ON CONNECT!
    this.pexRules = new Map(); // modName -> Set<topic | '*'>
    this.sentToDevice = [];
    this.deliveredToClient = [];
    this.blockedByFirewall = [];
    this.rpcHandler = rpcHandler;
    this.socket = null;
  }

  loadModule(modSpec) {
    this.mods.set(modSpec.mod, { mod: modSpec.mod, evs: modSpec.evs.map((e) => ({ ...e })) });
    this.rev++;
    this.emitCore('pex.changed', { reason: 'start', name: modSpec.mod }, TOPIC_BITS.pex_meta);
  }

  servicesPayload() {
    let slot = 0;
    const pex = [];
    for (const m of this.mods.values()) {
      pex.push({
        slot: slot++,
        name: m.mod,
        events: m.evs.map((e) => ({ id: e.id, topic: e.t, rate: e.r })),
      });
    }
    return { proto: 2, rev: this.rev, core: [...TOPIC_NAMES], pex };
  }

  applySub(params = {}, isUnsub = false) {
    const mode = params.mode || (params.add ? 'add' : 'replace');
    if (!isUnsub && mode === 'replace') {
      this.coreMask = 0;
      this.pexRules.clear();
    }
    let bits = 0;
    if (typeof params.mask === 'number') bits |= params.mask;
    if (Array.isArray(params.core)) bits |= topicMaskFromList(params.core);
    else if (Array.isArray(params.topics)) bits |= topicMaskFromList(params.topics);
    if (isUnsub) this.coreMask &= ~bits;
    else this.coreMask |= bits;

    if (params.pex && typeof params.pex === 'object') {
      for (const [mod, evList] of Object.entries(params.pex)) {
        const arr = Array.isArray(evList) ? evList : [evList];
        if (isUnsub) {
          const cur = this.pexRules.get(mod);
          if (!cur) continue;
          for (const e of arr) {
            if (e === '*') cur.clear();
            else cur.delete(e);
          }
          if (!cur.size) this.pexRules.delete(mod);
        } else {
          let cur = this.pexRules.get(mod);
          if (!cur || mode === 'replace') {
            cur = new Set();
            this.pexRules.set(mod, cur);
          }
          for (const e of arr) {
            if (e === '*') { cur.clear(); cur.add('*'); break; }
            cur.add(e);
          }
        }
      }
    }
    const pexOut = {};
    for (const [m, set] of this.pexRules) pexOut[m] = [...set];
    return { mask: this.coreMask, core: TOPIC_NAMES.filter((_, i) => this.coreMask & (1 << i)), pex: pexOut };
  }

  handleClientFrame(raw) {
    const msg = JSON.parse(raw);
    this.sentToDevice.push(msg);
    const reply = (ok, payload) => {
      const frame = ok
        ? { id: msg.id, ok: true, result: payload }
        : { id: msg.id, ok: false, error: payload };
      queueMicrotask(() => this.socket?.onmessage?.({ data: JSON.stringify(frame) }));
    };
    if (msg.op === 'sys.services') {
      reply(true, this.servicesPayload());
      return;
    }
    if (msg.op === 'sys.sub') {
      reply(true, this.applySub(msg.params, false));
      return;
    }
    if (msg.op === 'sys.unsub') {
      reply(true, this.applySub(msg.params, true));
      return;
    }
    if (msg.op === 'sys.ping') {
      reply(true, { uptime_ms: 1000, dropped: 0, sub_mask: this.coreMask, rev: this.rev });
      return;
    }
    if (this.rpcHandler) {
      const res = this.rpcHandler(msg, this);
      if (res !== undefined) {
        reply(true, res);
        return;
      }
    }
    reply(true, { ok: true });
  }

  // Class 3 Core event: strictly requires coreMask & bit
  emitCore(topic, data, explicitBit = null) {
    const bit = explicitBit ?? topicBitFor(topic);
    if (!bit || !(this.coreMask & bit)) {
      this.blockedByFirewall.push({ kind: 'core', topic, data });
      return false;
    }
    this.deliveredToClient.push({ evt: topic, data });
    this.socket?.onmessage?.({ data: JSON.stringify({ evt: topic, data }) });
    return true;
  }

  // Class 3 PEX event: strictly requires pexRules[modName] allowing topic (or '*')
  emitPex(modName, topic, data) {
    const modEntry = this.mods.get(modName);
    const rule = this.pexRules.get(modName);
    const allowed = !!(modEntry && rule && (rule.has('*') || rule.has(topic)));
    if (!allowed) {
      this.blockedByFirewall.push({ kind: 'pex', mod: modName, topic, data });
      return false;
    }
    this.deliveredToClient.push({ evt: topic, data, mod: modName });
    this.socket?.onmessage?.({ data: JSON.stringify({ evt: topic, data }) });
    return true;
  }

  // Class 2 Originating-Pipe async reply: bypasses Class 3 firewall!
  emitToOrigin(rid, topic, data) {
    this.deliveredToClient.push({ evt: topic, rid, data });
    this.socket?.onmessage?.({ data: JSON.stringify({ evt: topic, rid, data }) });
    return true;
  }

  createApi() {
    const sim = this;
    globalThis.WebSocket = class MockFirewallWS {
      constructor(url) {
        this.url = url;
        sim.socket = this;
      }
      send(raw) { sim.handleClientFrame(raw); }
      close() {}
    };
    const api = new WsApi('ws://10.255.255.32/ws');
    api._subDebounceMs = 5;
    api.connect();
    return {
      api,
      bus: new Bus(api),
      open: () => sim.socket.onopen(),
    };
  }
}

// Tiny DOM stub sufficient to mount every PEX window headless in Node.
function makeDomNode(tag = 'div') {
  const listeners = new Map();
  const children = [];
  const classes = new Set();
  const el = {
    tagName: tag.toUpperCase(),
    id: '',
    textContent: '',
    value: '',
    checked: false,
    disabled: false,
    hidden: false,
    open: false,
    dataset: {},
    style: {},
    clientWidth: 320,
    clientHeight: 200,
    scrollTop: 0,
    scrollHeight: 200,
    children,
    classList: {
      add: (...cs) => cs.forEach((c) => classes.add(c)),
      remove: (...cs) => cs.forEach((c) => classes.delete(c)),
      toggle: (c, f) => (f === undefined ? (classes.has(c) ? classes.delete(c) : classes.add(c)) : (f ? classes.add(c) : classes.delete(c))),
      contains: (c) => classes.has(c),
    },
    _innerHTML: '',
    set innerHTML(v) { this._innerHTML = String(v ?? ''); },
    get innerHTML() { return this._innerHTML; },
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type).add(fn);
    },
    removeEventListener(type, fn) { listeners.get(type)?.delete(fn); },
    appendChild(c) { children.push(c); return c; },
    append(...cs) { children.push(...cs); },
    replaceChildren(...cs) { children.length = 0; children.push(...cs); },
    remove() {},
    focus() {},
    select() {},
    setAttribute() {},
    getAttribute() { return null; },
    hasAttribute() { return false; },
    getContext() {
      return {
        setTransform() {}, clearRect() {}, beginPath() {}, moveTo() {}, lineTo() {},
        stroke() {}, fillRect() {}, fillText() {}, save() {}, restore() {},
      };
    },
    querySelector(sel) {
      if (!el._qCache) el._qCache = new Map();
      if (!el._qCache.has(sel)) el._qCache.set(sel, makeDomNode('div'));
      return el._qCache.get(sel);
    },
    querySelectorAll() { return []; },
    closest() { return null; },
  };
  return el;
}

function makeMockApp(api, bus) {
  const windows = new Map();
  const editorTabs = new Map();
  const openedTabs = new Map();
  const logs = [];
  const app = {
    ws: api,
    bus,
    windows,
    editorTabs,
    openedTabs,
    logs,
    prefs: {},
    addWindow(id, meta, factory) {
      const hostEl = makeDomNode('div');
      const win = factory(hostEl, { ws: api, bus: bus.owner(), app });
      windows.set(id, { id, meta, win, el: hostEl });
      return win;
    },
    removeWindow(id) {
      const rec = windows.get(id);
      if (rec) {
        try { rec.win?.dispose?.(); } catch {}
        windows.delete(id);
      }
    },
    registerEditorTab(path, spec) {
      editorTabs.set(path, spec);
    },
    openEditorTab(path) {
      const spec = editorTabs.get(path);
      if (!spec) return null;
      const hostEl = makeDomNode('div');
      const tab = spec.create(hostEl, { ws: api, bus: bus.owner(), app });
      openedTabs.set(path, { path, tab, el: hostEl });
      return tab;
    },
    unregisterEditorTab(path) {
      const rec = openedTabs.get(path);
      if (rec) {
        try { rec.tab?.dispose?.(); } catch {}
        openedTabs.delete(path);
      }
      editorTabs.delete(path);
    },
    registerPexMenuItems() {},
    unregisterPexMenuItems() {},
    window(id) { return windows.get(id)?.win || null; },
    show() {},
    log(src, msg) { logs.push({ src, msg }); },
  };
  return app;
}

if (typeof globalThis.document === 'undefined') {
  globalThis.document = {
    head: makeDomNode('head'),
    getElementById: () => null,
    createElement: (tag) => makeDomNode(tag),
    createTextNode: (text) => ({ nodeType: 3, textContent: String(text ?? '') }),
    createDocumentFragment: () => makeDomNode('fragment'),
  };
}

const tick = (ms = 25) => new Promise((r) => setTimeout(r, ms));

// ---------------------------------------------------------------------------
// 1. Default-Deny Proof
// ---------------------------------------------------------------------------
test('Strict default-deny (0x0000): fresh pipe receives zero unsolicited core or PEX events', async () => {
  const sim = new StrictFirewallSim();
  const { api, open } = sim.createApi();
  open();
  await tick();

  assert.equal(sim.coreMask, 0, 'coreMask stays 0x0000 before any subscription');
  assert.equal(sim.pexRules.size, 0, 'pexRules empty before any subscription');

  assert.equal(sim.emitCore('tel.sample', { heap: 12345 }), false);
  assert.equal(sim.emitCore('char.value', { value: 'deadbeef' }, TOPIC_BITS.gatt_raw), false);
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', { sps: 10 }), false);
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', { addr: 'AA:BB:CC:DD:EE:FF' }), false);
  assert.equal(sim.deliveredToClient.length, 0);
  assert.equal(sim.blockedByFirewall.length, 4);
  api.close();
});

// ---------------------------------------------------------------------------
// 2. usb_meter FULL Suite (state.js) + KM003C Lite + KM001 Lite
// ---------------------------------------------------------------------------
test('usb_meter full suite (state.js) subscribes pipe and receives readout/adc/pd/roster/warn while blocking other PEX modules', async () => {
  const sim = new StrictFirewallSim(ALL_PEX_MODULES, (msg) => {
    if (msg.op === 'usb_meter.status') {
      return {
        meters: [{
          dev_id: 1, serial: 'KM003C-01', driver: 'km003c', model: 'KM003C',
          streaming: true, sps: 10,
          channels: [{ id: 'vbus', scale_num: 1, scale_den: 1e6 }, { id: 'ibus', scale_num: 1, scale_den: 1e6 }],
        }],
        host: { vbus_ctrl: false },
        sd: { state: 'ok' },
      };
    }
    return { ok: true };
  });
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  const state = new UsbMeterStore(app);
  await state.refreshAll();
  await tick();

  // Verify usb_meter subscribed via sys.sub v2
  assert.ok(sim.pexRules.has('usb_meter'), 'usb_meter module subscribed in firewall');

  let sawSamples = 0;
  let sawPd = 0;
  state.subscribe((reason) => {
    if (reason === 'samples') sawSamples++;
    if (reason === 'pd') sawPd++;
  });

  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', {
    serial: 'KM003C-01', dev_id: 1, ts_us: 1000000, seq: 1, streaming: true, sps: 10,
    values: [5000000, 1000000],
  }), true, 'usb_meter.readout passes firewall');
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.pd', {
    serial: 'KM003C-01', dev_id: 1, events: [{ ts_us: 1000000, kind: 1, sop: 0, cc_pin: 1, tx: false, data_len: 0 }],
  }), true, 'usb_meter.pd passes firewall');
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.roster', { meters: [] }), true, 'usb_meter.roster passes');
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.warn', { msg: 'SD slow' }), true, 'usb_meter.warn passes');
  assert.equal(sim.emitToOrigin(7, 'usb_meter.log_chunk', { query_id: 1, done: true }), true, 'Class 2 log_chunk passes');

  assert.equal(sawSamples, 1);
  assert.equal(sawPd, 1);

  // Unrelated PEX modules MUST stay strictly blocked!
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', { addr: '11:22:33:44:55:66' }), false, 'anker blocked while only usb_meter open');
  assert.equal(sim.emitPex('anker_sim', 'anker_sim.frame', {}), false, 'anker_sim blocked');
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.up', { data: 'AA' }), false, 'swd blocked');
  assert.equal(sim.emitCore('tel.sample', { heap: 1 }), false, 'tel.sample blocked');

  state.dispose();
  api.close();
});

test('usb_meter web_lite KM003C and KM001 UIs subscribe pipe and receive live events + ctrl_result', async () => {
  const sim = new StrictFirewallSim(ALL_PEX_MODULES, (msg) => {
    if (msg.op === 'usb_meter.status') {
      return {
        meters: [
          { dev_id: 1, serial: 'K3-1', driver: 'km003c', model: 'KM003C', streaming: true, sps: 10 },
          { dev_id: 2, serial: 'K1-1', driver: 'km001', model: 'KM001C', streaming: true, sps: 10 },
        ],
      };
    }
    return { ok: true };
  });
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerKm003c(app);
  registerKm001(app);
  await tick();

  assert.ok(sim.pexRules.has('usb_meter'), 'lite meter UIs subscribe usb_meter');
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', {
    serial: 'K3-1', dev_id: 1, ts_us: 1000, values: [20000000, 1500000, 0, 0, 0, 0],
  }), true);
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.pd', {
    serial: 'K3-1', dev_id: 1, events: [],
  }), true);
  assert.equal(sim.emitToOrigin(9, 'usb_meter.ctrl_result', {
    serial: 'K1-1', kind: 'offline_list', ok: true, message: 'directory refreshed',
  }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', {}), false, 'anker remains blocked');

  app.removeWindow('usb_meter_km003c');
  app.removeWindow('usb_meter_km001');
  await tick();
  assert.equal(sim.pexRules.has('usb_meter'), false, 'disposing lite meter windows unsubscribes usb_meter');
  api.close();
});

// ---------------------------------------------------------------------------
// 3. anker, pinecil, ws2812 via DeviceHost + anker_web (pairing, a1761, a2687)
// ---------------------------------------------------------------------------
test('DeviceHost (anker, pinecil, ws2812) subscribes BEFORE _open anker.snapshot and discovers all 3 profile PEX modules', async () => {
  let snapshotSawAnkerSub = false;
  const sim = new StrictFirewallSim(ALL_PEX_MODULES, (msg, s) => {
    if (msg.op === 'anker.snapshot') {
      snapshotSawAnkerSub = s.pexRules.has('anker');
      // Firmware immediately pushes full snapshot telemetry inside/after anker.snapshot!
      queueMicrotask(() => {
        s.emitPex('anker', 'profile.anker.telemetry', {
          addr: 'AA:BB:CC:DD:EE:01', product_code: 'A1761', full: true, seq: 1,
          battery_soc: 88, ac_output_power_w: 120,
        });
      });
      return { ok: true };
    }
    return { ok: true };
  });
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);

  // DeviceHost mounts BEFORE socket opens (real app.js boot sequence)
  const host = new DeviceHost(app);
  open();
  await tick(40);

  assert.equal(snapshotSawAnkerSub, true, 'sys.sub opened anker BEFORE _open anker.snapshot executed!');
  assert.ok(sim.pexRules.has('anker'), 'DeviceHost subscribed anker');
  assert.ok(sim.pexRules.has('pinecil'), 'DeviceHost subscribed pinecil');
  assert.ok(sim.pexRules.has('ws2812'), 'DeviceHost subscribed ws2812');

  // Verify Anker C1000 was discovered from the snapshot!
  assert.equal(host.devices.size, 1, 'Anker device discovered via DeviceHost');

  // Pinecil telemetry passes firewall and registers Pinecil device
  assert.equal(sim.emitPex('pinecil', 'profile.pinecil.telemetry', {
    addr: 'AA:BB:CC:DD:EE:02', tip_c: 315, setpoint_c: 320, input_v: 20.1,
  }), true, 'pinecil telemetry passes firewall');
  assert.equal(host.devices.size, 2, 'Pinecil device discovered via DeviceHost');

  // WS2812 telemetry & gone pass firewall
  assert.equal(sim.emitPex('ws2812', 'profile.ws2812.telemetry', {
    on: 1, pin: 16, count: 30, mode: 'rainbow',
  }), true, 'ws2812 telemetry passes firewall');
  assert.equal(host.devices.size, 3, 'WS2812 device discovered via DeviceHost');

  assert.equal(sim.emitPex('ws2812', 'profile.ws2812.gone', {}), true, 'ws2812 gone passes firewall');
  assert.equal(host.devices.size, 2, 'WS2812 device retired on gone');

  // Unrelated PEX modules still blocked
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.adc', {}), false, 'usb_meter blocked when only DeviceHost active');
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.up', {}), false, 'swd blocked');

  host.dispose();
  api.close();
});

test('Anker lightweight PEX UIs (anker_pair, a1761, a2687) subscribe pipe and receive telemetry/gone/devices/pair_prompt', async () => {
  const sim = new StrictFirewallSim();
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerAnkerPair(app);
  const c1000El = makeDomNode('div');
  const c1000 = new SolixC1000Window(c1000El, app);
  registerA2687(app);
  await tick();

  assert.ok(sim.pexRules.has('anker'), 'Anker PEX UIs subscribe anker module');
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', {
    addr: 'AA:BB:CC:DD:EE:10', product_code: 'A1761', full: true, seq: 1, battery_soc: 77,
  }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', {
    addr: 'AA:BB:CC:DD:EE:11', product_code: 'A2687', full: true, seq: 1, total_output_w: 45,
  }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.devices', { changed: true }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.pair_prompt', { addr: 'AA:BB:CC:DD:EE:10', timeout_s: 30 }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.pair_done', { addr: 'AA:BB:CC:DD:EE:10', paired: true }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.gone', { addr: 'AA:BB:CC:DD:EE:10' }), true);
  // Class 2 history & screensaver replies pass even without explicit topic in catalog
  assert.equal(sim.emitToOrigin(12, 'profile.anker.history', { addr: 'AA:BB:CC:DD:EE:11', done: true }), true);
  assert.equal(sim.emitToOrigin(13, 'profile.anker.screensaver', { addr: 'AA:BB:CC:DD:EE:11', step: 'select', status: 0 }), true);

  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', {}), false, 'usb_meter blocked');

  c1000.dispose();
  app.removeWindow('anker_pair');
  app.removeWindow('anker_a2687');
  api.close();
});

// ---------------------------------------------------------------------------
// 4. anker_sim, swd (swd_rp2350), mcumgr_ble, mcu_commander (incl. rl78_tool0 hot-load), esp_flasher
// ---------------------------------------------------------------------------
test('anker_sim PEX UI subscribes pipe and receives frame/state/mark events', async () => {
  const sim = new StrictFirewallSim();
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerAnkerSim(app);
  await tick();

  assert.ok(sim.pexRules.has('anker_sim'), 'anker_sim subscribed');
  assert.equal(sim.emitPex('anker_sim', 'anker_sim.frame', { dir: 'rx', op: '0029' }), true);
  assert.equal(sim.emitPex('anker_sim', 'anker_sim.state', { mode: 'sim', running: true }), true);
  assert.equal(sim.emitPex('anker_sim', 'anker_sim.mark', { label: 'test' }), true);
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', {}), false, 'usb_meter blocked');

  app.removeWindow('anker_sim');
  api.close();
});

test('SWD RTT PEX UI resolves dynamically-named swd_rp2350 via sys.services and receives rtt events', async () => {
  const sim = new StrictFirewallSim();
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerSwd(app);
  await tick(30);

  assert.ok(sim.pexRules.has('swd_rp2350'), 'swd UI resolved swd.* -> swd_rp2350 via sys.services!');
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.attached', { up: 1, down: 1 }), true);
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.up', { ch: 0, hex: '4869' }), true);
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.log', { active: true }), true);
  assert.equal(sim.emitPex('anker', 'profile.anker.telemetry', {}), false);

  app.removeWindow('swd_rtt');
  api.close();
});

test('MCUmgr BLE PEX UI subscribes mcumgr_ble and receives all 6 mcumgr.* events', async () => {
  const sim = new StrictFirewallSim();
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerMcuMgr(app);
  for (const path of app.editorTabs.keys()) app.openEditorTab(path);
  await tick(30);

  assert.ok(sim.pexRules.has('mcumgr_ble'), 'mcumgr_ble subscribed');
  for (const t of ['mcumgr.ready', 'mcumgr.down', 'mcumgr.rsp', 'mcumgr.progress', 'mcumgr.chunk.done', 'mcumgr.done']) {
    assert.equal(sim.emitPex('mcumgr_ble', t, { ok: true }), true, `${t} passes firewall`);
  }
  assert.equal(sim.emitPex('usb_meter', 'usb_meter.readout', {}), false);

  for (const path of [...app.editorTabs.keys()]) app.unregisterEditorTab(path);
  api.close();
});

test('MCU Commander subscribes across swd_rp2350, mcumgr_ble, and hot-loaded rl78_tool0 via pex.changed', async () => {
  // Start WITHOUT swd_rp2350 or rl78_tool0 loaded (MCU Commander launches them on demand!)
  const baseMods = ALL_PEX_MODULES.filter((m) => m.mod !== 'swd_rp2350' && m.mod !== 'rl78_tool0');
  const sim = new StrictFirewallSim(baseMods);
  const { api, bus, open } = sim.createApi();
  const app = makeMockApp(api, bus);
  open();

  registerMcuCommander(app);
  for (const path of app.editorTabs.keys()) app.openEditorTab(path);
  await tick(30);

  // mcumgr_ble is already loaded -> subscribed immediately
  assert.equal(sim.emitPex('mcumgr_ble', 'mcumgr.progress', { pct: 50 }), true);

  // Hot-load swd_rp2350 and rl78_tool0 mid-session -> pex.changed triggers refreshServices + sys.sub!
  sim.loadModule(ALL_PEX_MODULES.find((m) => m.mod === 'swd_rp2350'));
  sim.loadModule(ALL_PEX_MODULES.find((m) => m.mod === 'rl78_tool0'));
  await tick(40);

  assert.ok(sim.pexRules.has('swd_rp2350'), 'hot-loaded swd_rp2350 auto-subscribed after pex.changed!');
  assert.ok(sim.pexRules.has('rl78_tool0'), 'hot-loaded rl78_tool0 auto-subscribed after pex.changed!');
  assert.equal(sim.emitPex('swd_rp2350', 'swd.rtt.up', { ch: 0, hex: '41' }), true);
  assert.equal(sim.emitPex('rl78_tool0', 'rl78.progress', { stage: 'write', done: 1024, total: 4096 }), true);
  assert.equal(sim.emitPex('rl78_tool0', 'rl78.done', { ok: true }), true);
  assert.equal(sim.emitToOrigin(21, 'swd.job.step', { step: 0, rc: 0 }), true);
  assert.equal(sim.emitToOrigin(21, 'swd.job.done', { rc: 0 }), true);

  for (const path of [...app.editorTabs.keys()]) app.unregisterEditorTab(path);
  api.close();
});

test('esp_flasher listeners and GATT Events gatt_raw opt-in pass firewall only while active', async () => {
  const sim = new StrictFirewallSim();
  const { api, open } = sim.createApi();
  open();

  const seenFlash = [];
  const off1 = api.on('esp_flasher.progress', (d) => seenFlash.push(d));
  const off2 = api.on('esp_flasher.event', (d) => seenFlash.push(d));
  await tick(30);

  assert.ok(sim.pexRules.has('esp_flasher'), 'esp_flasher subscribed');
  assert.equal(sim.emitPex('esp_flasher', 'esp_flasher.progress', { phase: 'flash', pct: 40 }), true);
  assert.equal(sim.emitPex('esp_flasher', 'esp_flasher.event', { event: 'promoted' }), true);
  assert.equal(seenFlash.length, 2);

  // Raw BLE notifications on PEX-owned links (gatt_raw) blocked until explicitly requested
  assert.equal(sim.emitCore('char.value', { addr: 'AA', value: '01' }, TOPIC_BITS.gatt_raw), false, 'gatt_raw blocked by default');

  // GattEventsWindow.onShow() calls setInterest('gatt-events', ['gatt', 'gatt_raw'])
  api.setInterest('gatt-events', ['gatt', 'gatt_raw']);
  await tick(30);
  assert.equal(sim.emitCore('char.value', { addr: 'AA', value: '02' }, TOPIC_BITS.gatt_raw), true, 'gatt_raw passes when GATT Events open');

  // Hiding GATT Events & unsubscribing esp_flasher restores strict blocking
  api.clearInterest('gatt-events');
  off1();
  off2();
  await tick(30);
  assert.equal(sim.emitCore('char.value', { addr: 'AA', value: '03' }, TOPIC_BITS.gatt_raw), false, 'gatt_raw blocked again on hide');
  assert.equal(sim.emitPex('esp_flasher', 'esp_flasher.progress', { pct: 99 }), false, 'esp_flasher blocked after off()');

  api.close();
});

test('resolvePexSubs collapses full usb_meter match to compact "*" and NodeView enables pex_meta + refreshServices', async () => {
  const { resolvePexSubs } = await import('../../js/wsapi.js');
  const catalog = {
    rev: 2,
    pex: [{
      slot: 0,
      name: 'usb_meter',
      events: [
        { id: 0, topic: 'usb_meter.readout', rate: 'high' },
        { id: 1, topic: 'usb_meter.adc', rate: 'burst' },
        { id: 2, topic: 'usb_meter.pd', rate: 'burst' },
        { id: 3, topic: 'usb_meter.roster', rate: 'state' },
        { id: 4, topic: 'usb_meter.warn', rate: 'state' },
      ],
    }],
  };
  const pex = resolvePexSubs([
    'usb_meter.readout', 'usb_meter.adc', 'usb_meter.pd', 'usb_meter.roster', 'usb_meter.warn',
    'usb_meter.attached', 'usb_meter.detached', 'usb_meter.samples', 'usb_meter.log_chunk',
    'usb_meter.pd_chunk', 'usb_meter.ctrl_result',
  ], catalog);
  assert.deepEqual(pex, { usb_meter: '*' });
  assert.ok(JSON.stringify(pex).length <= 24, `expected compact pex JSON, got ${JSON.stringify(pex)}`);

  const sim = new StrictFirewallSim();
  const { api, open } = sim.createApi();
  open();
  const scope = api.scope('fruitjam');
  let sawServices = false;
  let sawSub = null;
  const origCall = scope.call.bind(scope);
  scope.call = async (op, params) => {
    if (op === 'sys.services') {
      sawServices = true;
      return catalog;
    }
    if (op === 'sys.sub') {
      sawSub = params;
      return { ok: true, mask: params.mask };
    }
    return origCall(op, params);
  };
  scope.on('usb_meter.readout', () => {});
  scope.on('usb_meter.adc', () => {});
  scope.on('usb_meter.pd', () => {});
  scope.on('usb_meter.roster', () => {});
  scope.on('usb_meter.warn', () => {});
  await tick(90);
  assert.equal(sawServices, true, 'NodeView refreshed sys.services when PEX demand exists');
  assert.ok(sawSub && (sawSub.mask & TOPIC_BITS.pex_meta), 'NodeView includes TOPIC_BITS.pex_meta');
  assert.deepEqual(sawSub.pex, { usb_meter: '*' }, 'NodeView sends compact usb_meter:"*" over peer_fwd');
  api.close();
});
