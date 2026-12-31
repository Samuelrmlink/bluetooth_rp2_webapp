import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

import {
  normalizeMac,
  isValidPrivateKeyHex,
  isUuidV4,
  generateLocalPrivateKeyHex,
  generateGuestUuidV4,
  buttonHintForDevice,
  buildExportFilename,
  parseKeyBundleJson,
  register,
  unregister,
} from '../../../pex/modules/drivers/anker_web/index.js';
import * as ankerSim from '../../../pex/modules/anker_sim/web/index.js';

const here = dirname(fileURLToPath(import.meta.url));
const PAIR_PATH = resolve(here, '../../../pex/modules/drivers/anker_web/index.js');
const SIM_PATH = resolve(here, '../../../pex/modules/anker_sim/web/index.js');

test('normalizeMac formats valid addresses and rejects invalid ones', () => {
  assert.equal(normalizeMac('7c:e9:13:60:1f:d8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('7c-e9-13-60-1f-d8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('7ce913601fd8'), '7C:E9:13:60:1F:D8');
  assert.equal(normalizeMac('not-a-mac'), '');
  assert.equal(normalizeMac(''), '');
});

test('local P-256 key and UUID v4 generators produce valid credentials', () => {
  const k1 = generateLocalPrivateKeyHex();
  const k2 = generateLocalPrivateKeyHex();
  assert.equal(isValidPrivateKeyHex(k1), true);
  assert.equal(isValidPrivateKeyHex(k2), true);
  assert.notEqual(k1, k2);
  assert.equal(isValidPrivateKeyHex('0'.repeat(64)), false);
  assert.equal(isValidPrivateKeyHex('f'.repeat(64)), false);
  assert.equal(isValidPrivateKeyHex('1234'), false);

  const u1 = generateGuestUuidV4();
  const u2 = generateGuestUuidV4();
  assert.equal(isUuidV4(u1), true);
  assert.equal(isUuidV4(u2), true);
  assert.notEqual(u1, u2);
});

test('parseKeyBundleJson handles exported device, cfg/anker.json, and cloud bundles', () => {
  const key = generateLocalPrivateKeyHex();
  const uid = generateGuestUuidV4();

  const single = parseKeyBundleJson(JSON.stringify({
    format: 'btgw-anker-key-v1',
    product_code: 'A2687',
    model: 'Anker Prime 160W Charger',
    serial: 'A2687TEST0000001',
    mac: '7c:e9:13:00:00:01',
    user_id: uid,
    private_key: key,
    guest: true,
    auto_connect: false,
  }));
  assert.equal(single.length, 1);
  assert.equal(single[0].mac, '7C:E9:13:00:00:01');
  assert.equal(single[0].product_code, 'A2687');
  assert.equal(single[0].serial, 'A2687TEST0000001');
  assert.equal(single[0].guest, true);
  assert.equal(single[0].auto_connect, false);

  const cloudMulti = parseKeyBundleJson(JSON.stringify({
    user_id: '0123456789abcdef0123456789abcdef01234567',
    devices: [
      { name: 'SOLIX C1000', sku: 'A1761', sn: 'A1761TEST0000001', mac: 'e8eecc000001' },
      { name: 'Prime 160W', sku: 'A2687', sn: 'A2687TEST0000001', mac: '7C:E9:13:00:00:01' },
    ],
  }));
  assert.equal(cloudMulti.length, 2);
  assert.equal(cloudMulti[0].mac, 'E8:EE:CC:00:00:01');
  assert.equal(cloudMulti[0].user_id, '0123456789abcdef0123456789abcdef01234567');
  assert.equal(cloudMulti[0].guest, false);
  assert.equal(cloudMulti[1].mac, '7C:E9:13:00:00:01');
});

test('buildExportFilename and buttonHintForDevice format cleanly', () => {
  assert.equal(
    buildExportFilename({ product_code: 'A2687', serial: 'A2687TEST0000001', mac: '7C:E9:13:00:00:01' }),
    'anker-key-A2687-A2687TEST0000001-7ce913000001.json',
  );
  assert.match(buttonHintForDevice('A2687', 'Anker Prime 160W'), /touch button/i);
  assert.match(buttonHintForDevice('A1761', 'SOLIX C1000'), /IoT/i);
});

test('register and unregister wire the anker_pair window cleanly', () => {
  const added = [];
  const removed = [];
  const app = {
    ws: { call: async () => ({}), on: () => () => {} },
    addWindow(id, meta, factory) { added.push({ id, meta, factory }); },
    removeWindow(id) { removed.push(id); },
  };
  register(app);
  assert.equal(added.length, 1);
  assert.equal(added[0].id, 'anker_pair');
  assert.equal(added[0].meta.title, 'Anker Pairing');
  assert.equal(added[0].meta.group, 'Anker');
  unregister(app);
  assert.deepEqual(removed, ['anker_pair']);
});

test('anker_pair and anker_sim have zero external imports and include body[data-kbd] focus rings', async () => {
  const [pairSrc, simSrc] = await Promise.all([
    readFile(PAIR_PATH, 'utf8'),
    readFile(SIM_PATH, 'utf8'),
  ]);
  const importRe = /^\s*import\s+.+\s+from\s+['"]/m;
  const dynImportRe = /\bimport\s*\(/;
  assert.equal(importRe.test(pairSrc), false, 'anker_pair must have zero static imports');
  assert.equal(dynImportRe.test(pairSrc), false, 'anker_pair must have zero dynamic imports');
  assert.equal(importRe.test(simSrc), false, 'anker_sim must have zero static imports');
  assert.equal(dynImportRe.test(simSrc), false, 'anker_sim must have zero dynamic imports');
  assert.ok(pairSrc.includes('body[data-kbd]'));
  assert.ok(pairSrc.includes(':focus-visible'));
  assert.ok(simSrc.includes('body[data-kbd]'));
  assert.ok(simSrc.includes(':focus-visible'));
});

function makeMockContainer(tabIds) {
  const mkNode = () => ({
    value: '',
    checked: false,
    hidden: false,
    disabled: false,
    textContent: '',
    innerHTML: '',
    className: '',
    dataset: {},
    style: {},
    options: [],
    classList: { toggle() {}, add() {}, remove() {} },
    addEventListener() {},
    setAttribute() {},
    contains: () => false,
    querySelector: () => null,
    querySelectorAll: () => [],
  });
  const nodes = new Map();
  const listeners = new Map();
  const tabBtns = tabIds.map((id) => ({
    dataset: { tab: id },
    attrs: {},
    focused: false,
    classList: { toggle() {} },
    addEventListener() {},
    setAttribute(k, v) { this.attrs[k] = v; },
    focus() { this.focused = true; },
  }));
  return {
    innerHTML: '',
    tabBtns,
    addEventListener(t, fn) {
      if (!listeners.has(t)) listeners.set(t, []);
      listeners.get(t).push(fn);
    },
    dispatch(t, ev) {
      for (const fn of listeners.get(t) || []) fn(ev);
    },
    querySelector(sel) {
      if (!nodes.has(sel)) nodes.set(sel, mkNode());
      return nodes.get(sel);
    },
    querySelectorAll(sel) {
      if (sel === '.apair-tab' || sel === '.asim-tab') return tabBtns;
      return [];
    },
  };
}

test('anker_pair supports tablist keyboard navigation, dynamic registerHints, and cleanup in dispose()', () => {
  const hints = new Map();
  let disposed = 0;
  let refreshed = 0;
  const added = [];
  const el = makeMockContainer(['devices', 'keys', 'cloud']);
  const app = {
    ws: { call: async () => ({ running: true, known: [], discovered: [] }), on: () => () => {} },
    ui: {
      registerHints(id, fn) { hints.set(id, fn); return () => { hints.delete(id); disposed++; }; },
      refreshHints() { refreshed++; },
    },
    addWindow(id, meta, factory) { added.push({ id, meta, win: factory(el) }); },
    removeWindow() {},
  };

  register(app);
  const win = added[0].win;
  assert.match(el.innerHTML, /role="tablist"/);
  assert.match(el.innerHTML, /role="tab"/);
  assert.match(el.innerHTML, /role="tabpanel"/);
  assert.equal(hints.has('anker_pair'), true);
  assert.equal(typeof hints.get('anker_pair'), 'function');
  assert.ok(hints.get('anker_pair')().some((h) => h.keys.includes('H/J/K/L')));

  // ArrowRight switches devices -> keys
  let prevented = false;
  el.dispatch('keydown', {
    target: el.tabBtns[0],
    key: 'ArrowRight',
    code: 'ArrowRight',
    preventDefault() { prevented = true; },
    stopPropagation() {},
  });
  assert.equal(prevented, true);
  assert.equal(win._tab, 'keys');
  assert.equal(el.tabBtns[1].focused, true);
  assert.equal(el.tabBtns[1].attrs['aria-selected'], 'true');
  assert.ok(refreshed >= 1);

  // End jumps to cloud tab
  el.dispatch('keydown', {
    target: el.tabBtns[1],
    key: 'End',
    code: 'End',
    preventDefault() {},
    stopPropagation() {},
  });
  assert.equal(win._tab, 'cloud');
  assert.equal(el.tabBtns[2].focused, true);

  unregister(app);
  assert.equal(hints.has('anker_pair'), false);
  assert.equal(disposed, 1);
});

test('anker_sim supports tablist keyboard navigation, dynamic registerHints, and cleanup in dispose()', () => {
  const hints = new Map();
  let disposed = 0;
  let refreshed = 0;
  const added = [];
  const el = makeMockContainer(['frames', 'catalog', 'sim', 'inject']);
  const app = {
    ws: { connected: false, call: async () => ({}), on: () => () => {} },
    ui: {
      registerHints(id, fn) { hints.set(id, fn); return () => { hints.delete(id); disposed++; }; },
      refreshHints() { refreshed++; },
    },
    addWindow(id, meta, factory) { added.push({ id, meta, win: factory(el) }); },
    removeWindow() {},
  };

  ankerSim.register(app);
  const win = added[0].win;
  assert.match(el.innerHTML, /role="tablist"/);
  assert.match(el.innerHTML, /role="tab"/);
  assert.match(el.innerHTML, /role="tabpanel"/);
  assert.match(el.innerHTML, /class="asim-log" tabindex="0"/);
  assert.equal(hints.has('anker_sim'), true);
  assert.equal(typeof hints.get('anker_sim'), 'function');
  assert.ok(hints.get('anker_sim')().some((h) => h.keys.includes('H/J/K/L')));

  // KeyL switches frames -> catalog and updates dynamic hints
  el.dispatch('keydown', {
    target: el.tabBtns[0],
    key: 'l',
    code: 'KeyL',
    preventDefault() {},
    stopPropagation() {},
  });
  assert.equal(win._activeTab, 'catalog');
  assert.equal(el.tabBtns[1].focused, true);
  assert.equal(el.tabBtns[1].attrs['aria-selected'], 'true');
  assert.ok(hints.get('anker_sim')().some((h) => h.label.includes('opcode')));
  assert.ok(refreshed >= 1);

  // KeyH switches back to frames
  el.dispatch('keydown', {
    target: el.tabBtns[1],
    key: 'h',
    code: 'KeyH',
    preventDefault() {},
    stopPropagation() {},
  });
  assert.equal(win._activeTab, 'frames');
  assert.equal(el.tabBtns[0].focused, true);

  ankerSim.unregister(app);
  assert.equal(hints.has('anker_sim'), false);
  assert.equal(disposed, 1);
});
