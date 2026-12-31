import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

import * as a1761 from '../../../pex/modules/drivers/anker_web/a1761/index.js';
import * as a2687 from '../../../pex/modules/drivers/anker_web/a2687/index.js';

const here = dirname(fileURLToPath(import.meta.url));
const A1761_PATH = resolve(here, '../../../pex/modules/drivers/anker_web/a1761/index.js');
const A2687_PATH = resolve(here, '../../../pex/modules/drivers/anker_web/a2687/index.js');

function makeMockEl() {
  const mkNode = () => ({
    value: '',
    checked: false,
    hidden: false,
    disabled: false,
    open: false,
    textContent: '',
    innerHTML: '',
    className: '',
    dataset: {},
    style: {},
    classList: { toggle() {}, add() {}, remove() {} },
    addEventListener() {},
  });
  const cache = new Map();
  const get = (sel) => {
    if (!cache.has(sel)) cache.set(sel, mkNode());
    return cache.get(sel);
  };
  const listeners = new Map();
  return {
    innerHTML: '',
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(fn);
    },
    dispatch(type, ev) {
      for (const fn of listeners.get(type) || []) fn(ev);
    },
    querySelector: (sel) => get(sel),
    querySelectorAll: () => [],
  };
}

function makeMockApp(callImpl) {
  const added = [];
  const removed = [];
  const subs = new Map();
  const calls = [];
  let unsubCount = 0;

  const app = {
    ws: {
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
    },
    removeWindow(id) {
      removed.push(id);
    },
  };

  function emit(topic, ev) {
    for (const fn of subs.get(topic) || []) fn(ev);
  }

  return { app, added, removed, subs, calls, emit, getUnsubCount: () => unsubCount };
}

test('both device PEX UIs have zero external imports and are model-isolated', async () => {
  const [src1761, src2687] = await Promise.all([
    readFile(A1761_PATH, 'utf8'),
    readFile(A2687_PATH, 'utf8'),
  ]);

  const importRe = /^\s*import\s+.+\s+from\s+['"]/m;
  const dynImportRe = /\bimport\s*\(/;
  assert.equal(importRe.test(src1761), false, 'a1761 must have no static imports');
  assert.equal(dynImportRe.test(src1761), false, 'a1761 must have no dynamic imports');
  assert.equal(importRe.test(src2687), false, 'a2687 must have no static imports');
  assert.equal(dynImportRe.test(src2687), false, 'a2687 must have no dynamic imports');

  // Strict model isolation: no A2687 fields in C1000 UI, no C1000 fields in Prime 160W UI.
  assert.equal(/\b(A2687|backlight_pct|fixed_allocation|charging_protocol)\b/.test(src1761), false);
  assert.equal(/\b(A1761|solar_input_power_w|ac_charge_power_w|ultra_fast_charging)\b/.test(src2687), false);

  // Compact single-file budget (unminified readable ES module)
  assert.ok(Buffer.byteLength(src1761, 'utf8') <= 18 * 1024, 'a1761 should be compact');
  assert.ok(Buffer.byteLength(src2687, 'utf8') <= 22 * 1024, 'a2687 should be compact');
});

test('versioning exports and register/unregister lifecycle match PEX UI contract', () => {
  for (const [mod, winId, title] of [
    [a1761, 'anker_a1761', 'SOLIX C1000'],
    [a2687, 'anker_a2687', 'Prime 160W'],
  ]) {
    assert.equal(mod.MIN_SHELL_API, 1);
    assert.match(mod.UI_VERSION, /^\d+\.\d+\.\d+$/);
    assert.equal(mod.WIN_ID, winId);
    assert.equal(typeof mod.register, 'function');
    assert.equal(typeof mod.unregister, 'function');
    assert.equal(typeof mod.saveState, 'function');
    assert.equal(typeof mod.restoreState, 'function');

    const env = makeMockApp();
    mod.register(env.app, { tab: 'settings', addr: 'AA:BB:CC:DD:EE:FF' });
    assert.equal(env.added.length, 1);
    assert.equal(env.added[0].id, winId);
    assert.equal(env.added[0].meta.title, title);
    assert.equal(env.added[0].meta.short, title);
    assert.equal(env.added[0].meta.group, 'Anker');

    // Before mount, saveState returns pending saved state.
    assert.deepEqual(mod.saveState(env.app), { tab: 'settings', addr: 'AA:BB:CC:DD:EE:FF' });

    mod.unregister(env.app);
    assert.deepEqual(env.removed, [winId]);
  }
});

test('product matching identifies only each module family', () => {
  for (const code of ['A1761', 'a1753', 'A1770', 'A1771']) {
    assert.equal(a1761.matchesProduct(code), true);
    assert.equal(a2687.matchesProduct(code), false);
  }
  assert.equal(a2687.matchesProduct('A2687'), true);
  assert.equal(a2687.matchesProduct('a2687'), true);
  assert.equal(a1761.matchesProduct('A2687'), false);
  assert.equal(a1761.matchesProduct(''), false);
  assert.equal(a2687.matchesProduct(''), false);
});

test('a1761 formatTemp formats °C and °F according to temp_unit', () => {
  assert.equal(a1761.formatTemp(25, { temp_unit: 0 }), '25 °C');
  assert.equal(a1761.formatTemp(25, {}), '25 °C');
  assert.equal(a1761.formatTemp(25, { temp_unit: 1 }), '77 °F');
  assert.equal(a1761.formatTemp(0, { temp_unit: 1 }), '32 °F');
  assert.equal(a1761.formatTemp(30, { temp_unit: 1 }), '86 °F');
  assert.equal(a1761.formatTemp(null, { temp_unit: 1 }), '—');
  assert.equal(a1761.formatTemp(undefined, { temp_unit: 0 }), '—');
});

test('mergeTelemetry handles full snapshots, delta patches, and heartbeats', () => {
  for (const merge of [a1761.mergeTelemetry, a2687.mergeTelemetry]) {
    const full = merge(
      { stale: 1 },
      { full: true, seq: 10, addr: 'E8:EE:CC:00:00:01', battery_pct: 80, total_output_power_w: 120 },
    );
    assert.deepEqual(full, { addr: 'E8:EE:CC:00:00:01', battery_pct: 80, total_output_power_w: 120 });

    const patched = merge(full, { delta: true, seq: 11, total_output_power_w: 250 });
    assert.deepEqual(patched, { addr: 'E8:EE:CC:00:00:01', battery_pct: 80, total_output_power_w: 250 });

    const hb = merge(patched, { delta: true, hb: true, seq: 11 });
    assert.deepEqual(hb, patched);
  }
});

test('anker.set payload shape and error handling for A1761 and A2687', async () => {
  const sent = [];
  const wsOk = {
    async call(op, params) {
      sent.push({ op, params });
      return { ok: true };
    },
  };
  const wsErr = {
    async call() {
      return { error: 'range', message: 'value out of range' };
    },
  };

  await a1761.sendSet(wsOk, 'E8:EE:CC:00:00:01', 'ac_charge_power_w', 700);
  assert.deepEqual(sent[0], {
    op: 'anker.set',
    params: { device: 'E8:EE:CC:00:00:01', field: 'ac_charge_power_w', value: 700 },
  });
  await assert.rejects(() => a1761.sendSet(wsErr, 'E8:EE:CC:00:00:01', 'lcd_brightness', 9), /value out of range/);

  await a2687.sendSet(wsOk, '7C:E9:13:00:00:01', 'backlight_pct', 75);
  assert.deepEqual(sent[1], {
    op: 'anker.set',
    params: { device: '7C:E9:13:00:00:01', field: 'backlight_pct', value: 75 },
  });

  // Switching charging_protocol to 2 (Custom) translates to custom_mode payload.
  await a2687.sendSet(wsOk, '7C:E9:13:00:00:01', 'charging_protocol', 2, {
    custom_mode_number: 3,
    custom_power: { auto_exit: true, c1_w: 100, c2_w: 45, c3_w: 15 },
  });
  assert.deepEqual(sent[2], {
    op: 'anker.set',
    params: {
      device: '7C:E9:13:00:00:01',
      field: 'custom_mode',
      value: { mode: 3, auto_exit: 1, c1_w: 100, c2_w: 45, c3_w: 15 },
    },
  });

  await assert.rejects(() => a2687.sendSet(wsErr, '7C:E9:13:00:00:01', 'c1_on', 0), /value out of range/);
});

test('a2687 customProblem, totalOutputWatts, and portState helpers', () => {
  assert.equal(a2687.customProblem({ c1_w: 100, c2_w: 45, c3_w: 15 }), null);
  assert.equal(a2687.customProblem({ c1_w: 140, c2_w: 0, c3_w: 20 }), null);
  assert.match(a2687.customProblem({ c1_w: 10, c2_w: 0, c3_w: 0 }), /C1/);
  assert.match(a2687.customProblem({ c1_w: 100, c2_w: 60, c3_w: 15 }), /160 W/);

  assert.equal(
    a2687.totalOutputWatts({ c1_w: 65.5, c2_power: { watts: 20.0 }, c3_w: 0 }),
    85.5,
  );
  assert.equal(a2687.portState({ watts: 0, mv: 0, ma: 0 }, 0), 'off');
  assert.equal(a2687.portState({ watts: 45.2, mv: 20000, ma: 2260 }, 1), 'charging');
  assert.equal(a2687.portState({ watts: 0, mv: 5000, ma: 0 }, 1), 'idle');
  assert.equal(a2687.portState({ watts: 0, mv: 0, ma: 0 }, 1), 'empty');
});

test('mounted windows request anker.snapshot, merge delta telemetry, preserve state, and unsubscribe on dispose', () => {
  // Test C1000 mounted flow
  const env1 = makeMockApp();
  a1761.register(env1.app);
  const win1 = env1.added[0].factory(makeMockEl());
  assert.equal(env1.calls[0].op, 'anker.snapshot');

  env1.emit('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: 'E8:EE:CC:00:00:01',
    product_code: 'A1761',
    battery_pct: 92,
    total_output_power_w: 45,
    bms_temp_major_c: 24,
    temp_unit: 0,
  });
  // Unrelated model should be ignored
  env1.emit('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: '7C:E9:13:00:00:01',
    product_code: 'A2687',
    c1_w: 60,
  });
  // Delta update for C1000 merges cleanly
  env1.emit('profile.anker.telemetry', {
    delta: true,
    seq: 2,
    addr: 'E8:EE:CC:00:00:01',
    total_output_power_w: 180,
    temp_unit: 1,
  });
  assert.equal(win1._sample.battery_pct, 92);
  assert.equal(win1._sample.total_output_power_w, 180);
  assert.equal(win1._sample.temp_unit, 1);

  a1761.restoreState(env1.app, { tab: 'settings', addr: 'e8:ee:cc:00:00:01' });
  assert.deepEqual(a1761.saveState(env1.app), { tab: 'settings', addr: 'E8:EE:CC:00:00:01' });

  a1761.unregister(env1.app);
  assert.ok(env1.getUnsubCount() >= 2, 'all bus listeners must be unsubscribed');
  assert.equal(env1.subs.get('profile.anker.telemetry').size, 0);

  // Test Prime 160W mounted flow
  const env2 = makeMockApp();
  a2687.register(env2.app);
  const win2 = env2.added[0].factory(makeMockEl());
  assert.equal(env2.calls[0].op, 'anker.snapshot');

  env2.emit('profile.anker.telemetry', {
    full: true,
    seq: 1,
    addr: '7C:E9:13:00:00:01',
    product_code: 'A2687',
    c1_w: 65.0,
    c2_w: 15.0,
    c3_w: 0,
    backlight_pct: 80,
  });
  env2.emit('profile.anker.telemetry', {
    delta: true,
    seq: 2,
    addr: '7C:E9:13:00:00:01',
    c2_w: 30.0,
  });
  assert.equal(win2._sample.c1_w, 65.0);
  assert.equal(win2._sample.c2_w, 30.0);
  assert.equal(win2._sample.backlight_pct, 80);

  a2687.restoreState(env2.app, { tab: 'display', addr: '7c:e9:13:00:00:01' });
  assert.deepEqual(a2687.saveState(env2.app), { tab: 'display', addr: '7C:E9:13:00:00:01' });

  a2687.unregister(env2.app);
  assert.ok(env2.getUnsubCount() >= 2, 'all bus listeners must be unsubscribed');
  assert.equal(env2.subs.get('profile.anker.telemetry').size, 0);
});

test('a1761 AC output OFF prompts confirm() and cancels write when declined', async () => {
  const env = makeMockApp();
  const el = makeMockEl();
  a1761.register(env.app);
  env.added[0].factory(el);
  env.emit('profile.anker.telemetry', {
    full: true,
    addr: 'E8:EE:CC:00:00:01',
    product_code: 'A1761',
    ac_output_enabled: 1,
  });

  const origConfirm = globalThis.confirm;
  let asked = 0;
  try {
    globalThis.confirm = () => { asked++; return false; };
    el.dispatch('change', { target: { dataset: { set: 'ac_output_enabled', b: '1' }, checked: false } });
    assert.equal(asked, 1);
    assert.equal(env.calls.filter((c) => c.op === 'anker.set').length, 0);

    globalThis.confirm = () => { asked++; return true; };
    el.dispatch('change', { target: { dataset: { set: 'ac_output_enabled', b: '1' }, checked: false } });
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(asked, 2);
    const sets = env.calls.filter((c) => c.op === 'anker.set');
    assert.equal(sets.length, 1);
    assert.deepEqual(sets[0].params, {
      device: 'E8:EE:CC:00:00:01',
      field: 'ac_output_enabled',
      value: 0,
    });
  } finally {
    globalThis.confirm = origConfirm;
    a1761.unregister(env.app);
  }
});

test('a1761 timer increment buttons (-15m, +15m, +1h, Cancel) adjust from live remaining time and stack', async () => {
  const env = makeMockApp(async () => ({ ok: true }));
  const el = makeMockEl();
  a1761.register(env.app);
  env.added[0].factory(el);
  try {
    assert.match(el.innerHTML, /data-tstep="-900"/);
    assert.match(el.innerHTML, /data-tstep="900"/);
    assert.match(el.innerHTML, /data-tstep="3600"/);
    assert.match(el.innerHTML, /data-tstep="0"/);

    env.emit('profile.anker.telemetry', {
      full: true,
      addr: 'E8:EE:CC:00:00:01',
      product_code: 'A1761',
      ac_countdown_s: 1800,
    });

    // +15 m from 1800s -> 2700s
    el.dispatch('click', { target: { dataset: { tf: 'ac_countdown_s', tstep: '900' } } });
    await new Promise((r) => setTimeout(r, 0));
    // +1 h stacked optimistically -> 6300s
    el.dispatch('click', { target: { dataset: { tf: 'ac_countdown_s', tstep: '3600' } } });
    await new Promise((r) => setTimeout(r, 0));
    // -15 m -> 5400s
    el.dispatch('click', { target: { dataset: { tf: 'ac_countdown_s', tstep: '-900' } } });
    await new Promise((r) => setTimeout(r, 0));
    // Cancel -> 0s
    el.dispatch('click', { target: { dataset: { tf: 'ac_countdown_s', tstep: '0' } } });
    await new Promise((r) => setTimeout(r, 0));

    const sets = env.calls.filter((c) => c.op === 'anker.set').map((c) => c.params);
    assert.deepEqual(sets, [
      { device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 2700 },
      { device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 6300 },
      { device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 5400 },
      { device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 0 },
    ]);
  } finally {
    a1761.unregister(env.app);
  }
});

test('a1761 and a2687 support tablist keyboard navigation, app.ui.confirm, focus-visible ring, and registerHints cleanup', async () => {
  for (const [mod, winId, tab1, tab2, confirmField, confirmSample, confirmEv] of [
    [
      a1761, 'anker_a1761', 'power', 'settings',
      'ac_output_enabled',
      { full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761', ac_output_enabled: 1 },
      { target: { dataset: { set: 'ac_output_enabled', b: '1' }, checked: false } },
    ],
    [
      a2687, 'anker_a2687', 'ports', 'display',
      'c1_on',
      { full: true, addr: '7C:E9:13:00:00:01', product_code: 'A2687', c1_on: 1 },
      { target: { dataset: { pon: '1' }, checked: false } },
    ],
  ]) {
    const hints = new Map();
    let disposedHints = 0;
    let refreshedHints = 0;
    let confirmReply = false;
    const confirmCalls = [];

    const env = makeMockApp(async () => ({ ok: true }));
    env.app.ui = {
      registerHints(id, fn) {
        hints.set(id, fn);
        return () => { hints.delete(id); disposedHints++; };
      },
      refreshHints() { refreshedHints++; },
      async confirm(opts) {
        confirmCalls.push(opts);
        return confirmReply;
      },
    };

    const el = makeMockEl();
    const tabBtns = [
      { dataset: { tab: tab1 }, attrs: {}, focused: false, classList: { toggle() {} }, setAttribute(k, v) { this.attrs[k] = v; }, focus() { this.focused = true; } },
      { dataset: { tab: tab2 }, attrs: {}, focused: false, classList: { toggle() {} }, setAttribute(k, v) { this.attrs[k] = v; }, focus() { this.focused = true; } },
    ];
    el.querySelectorAll = (sel) => (sel === '[data-tab]' ? tabBtns : []);

    mod.register(env.app);
    const win = env.added[0].factory(el);

    // Semantic tablist markup
    assert.match(el.innerHTML, /role="tablist"/);
    assert.match(el.innerHTML, /role="tab"/);
    assert.match(el.innerHTML, /role="tabpanel"/);
    assert.match(el.innerHTML, /tabindex="0"/);

    // Dynamic hints registered
    assert.equal(hints.has(winId), true);
    const hintsFn = hints.get(winId);
    assert.equal(typeof hintsFn, 'function');
    assert.ok(hintsFn().some((h) => h.keys.includes('H/J/K/L')));

    // ArrowRight on tab1 switches to tab2 and focuses it
    let prevented = false;
    el.dispatch('keydown', {
      target: tabBtns[0],
      key: 'ArrowRight',
      code: 'ArrowRight',
      preventDefault() { prevented = true; },
      stopPropagation() {},
    });
    assert.equal(prevented, true);
    assert.equal(win._tab, tab2);
    assert.equal(tabBtns[1].focused, true);
    assert.equal(tabBtns[1].attrs['aria-selected'], 'true');
    assert.equal(tabBtns[0].attrs['aria-selected'], 'false');
    assert.ok(refreshedHints >= 1);

    // KeyH switches back to tab1
    el.dispatch('keydown', {
      target: tabBtns[1],
      key: 'h',
      code: 'KeyH',
      preventDefault() {},
      stopPropagation() {},
    });
    assert.equal(win._tab, tab1);
    assert.equal(tabBtns[0].focused, true);

    // Destructive toggle uses app.ui.confirm (declined -> no write; accepted -> writes)
    env.emit('profile.anker.telemetry', confirmSample);
    confirmReply = false;
    el.dispatch('change', confirmEv);
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(confirmCalls.length, 1);
    assert.equal(env.calls.filter((c) => c.op === 'anker.set').length, 0);

    confirmReply = true;
    el.dispatch('change', confirmEv);
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(confirmCalls.length, 2);
    const sets = env.calls.filter((c) => c.op === 'anker.set');
    assert.equal(sets.length, 1);
    assert.equal(sets[0].params.field, confirmField);
    assert.equal(sets[0].params.value, 0);

    // Unregister cleans up hints
    mod.unregister(env.app);
    assert.equal(hints.has(winId), false);
    assert.equal(disposedHints, 1);
  }
});

test('Anker PEX UIs obey Browse-vs-Edit Mode: [data-nav-editing] styles, non-clobbering telemetry, numeric Enter submit, and Space slider adjust', async () => {
  const { handleFieldKey, isFieldEditing } = await import('../../js/nav.js');
  const fs = await import('node:fs');
  const path = await import('node:path');
  const { fileURLToPath } = await import('node:url');
  const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../..');

  for (const rel of [
    'pex/modules/drivers/anker_web/a1761/index.js',
    'pex/modules/drivers/anker_web/a2687/index.js',
    'pex/modules/drivers/anker_web/index.js',
    'pex/modules/anker_sim/web/index.js',
  ]) {
    const src = fs.readFileSync(path.join(repoRoot, rel), 'utf8');
    assert.match(src, /\[data-nav-editing\]/, `${rel} must style [data-nav-editing]`);
  }

  // 1. A1761: numeric timer input (acIn) + live telemetry non-clobbering on focused select
  {
    const env = makeMockApp(async () => ({ ok: true }));
    const el = makeMockEl();
    a1761.register(env.app);
    env.added[0].factory(el);
    try {
      env.emit('profile.anker.telemetry', {
        full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761',
        ac_charge_power_w: 600,
      });

      const acIn = {
        tagName: 'INPUT', type: 'number', value: '30', min: '1', max: '1440', step: '1',
        dataset: { k: 'acIn' }, _attrs: new Map(),
        getAttribute(k) { return this._attrs.get(k) ?? null; },
        setAttribute(k, v) { this._attrs.set(k, String(v)); },
        removeAttribute(k) { this._attrs.delete(k); },
        hasAttribute(k) { return this._attrs.has(k); },
        dispatchEvent() { return true; },
      };

      // Browse mode: j/k do not modify value
      assert.equal(handleFieldKey({ key: 'j', code: 'KeyJ', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, acIn), false);
      assert.equal(acIn.value, '30');

      // Typing digits clears '30' and enters multi-digit typing mode -> '45'
      assert.equal(handleFieldKey({ key: '4', code: 'Digit4', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, acIn), 'consumed');
      assert.equal(acIn.value, '4');
      assert.equal(isFieldEditing(acIn), true);
      assert.equal(handleFieldKey({ key: '5', code: 'Digit5', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, acIn), false);
      acIn.value = '45';

      // Enter exits Edit Mode (returns false so a1761 keydown listener commits timer!)
      const enterRes = handleFieldKey({ key: 'Enter', code: 'Enter', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, acIn);
      assert.equal(enterRes, false);
      assert.equal(isFieldEditing(acIn), false);
      el.dispatch('keydown', { target: acIn, key: 'Enter', code: 'Enter', preventDefault() {}, stopPropagation() {} });
      await new Promise((r) => setTimeout(r, 0));
      const sets = env.calls.filter((c) => c.op === 'anker.set');
      assert.equal(sets.length, 1);
      assert.deepEqual(sets[0].params, { device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 2700 });
    } finally {
      a1761.unregister(env.app);
    }
  }

  // 2. A2687: range slider (blSlider) requires Space to adjust and telemetry does not clobber editing controls
  {
    const env = makeMockApp(async () => ({ ok: true }));
    const el = makeMockEl();
    a2687.register(env.app);
    env.added[0].factory(el);
    try {
      const bl = el.querySelector('[data-k="blSlider"]');
      bl.tagName = 'INPUT'; bl.type = 'range'; bl.min = '25'; bl.max = '100'; bl.step = '5'; bl.value = '50';
      bl._attrs = new Map();
      bl.getAttribute = (k) => bl._attrs.get(k) ?? null;
      bl.setAttribute = (k, v) => bl._attrs.set(k, String(v));
      bl.removeAttribute = (k) => bl._attrs.delete(k);
      bl.hasAttribute = (k) => bl._attrs.has(k);
      bl.dispatchEvent = () => true;

      // Browse mode: l/k pass through without stepping slider
      assert.equal(handleFieldKey({ key: 'l', code: 'KeyL', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, bl), false);
      assert.equal(bl.value, '50');

      // Space enters Adjust Mode; k increments slider by step (50 -> 55)
      assert.equal(handleFieldKey({ key: ' ', code: 'Space', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, bl), 'consumed');
      assert.equal(isFieldEditing(bl), true);
      assert.equal(handleFieldKey({ key: 'k', code: 'KeyK', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, bl), 'consumed');
      assert.equal(bl.value, '55');

      // Incoming telemetry must NOT overwrite blSlider while data-nav-editing is set
      env.emit('profile.anker.telemetry', {
        full: true, addr: '7C:E9:13:00:00:01', product_code: 'A2687', backlight_pct: 25,
      });
      assert.equal(bl.value, '55', 'telemetry must not clobber slider during [data-nav-editing]');

      // Space exits Adjust Mode
      assert.equal(handleFieldKey({ key: ' ', code: 'Space', altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, bl), 'consumed');
      assert.equal(isFieldEditing(bl), false);
    } finally {
      a2687.unregister(env.app);
    }
  }
});
