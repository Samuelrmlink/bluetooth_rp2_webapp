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
  const mkNode = () => {
    const attrs = new Map();
    const classes = new Set();
    return {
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
      _attrs: attrs,
      _classes: classes,
      getAttribute(k) { return attrs.has(k) ? attrs.get(k) : null; },
      setAttribute(k, v) { attrs.set(k, String(v)); },
      removeAttribute(k) { attrs.delete(k); },
      hasAttribute(k) { return attrs.has(k); },
      classList: {
        toggle(c, f) { if (f === undefined) { if (classes.has(c)) classes.delete(c); else classes.add(c); } else if (f) classes.add(c); else classes.delete(c); },
        add(c) { classes.add(c); },
        remove(c) { classes.delete(c); },
        contains(c) { return classes.has(c); },
      },
      addEventListener() {},
    };
  };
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
  assert.ok(Buffer.byteLength(src1761, 'utf8') <= 20 * 1024, 'a1761 should be compact');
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
  assert.deepEqual(a2687.saveState(env2.app), { addr: '7C:E9:13:00:00:01' });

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

  const acSw = el.querySelector('[data-sw-fb="ac_output_enabled"]');
  acSw.dataset.swFb = 'ac_output_enabled';
  assert.equal(acSw.getAttribute('aria-checked'), 'true');
  assert.equal(acSw.textContent, 'On');

  const origConfirm = globalThis.confirm;
  let asked = 0;
  try {
    globalThis.confirm = () => { asked++; return false; };
    el.dispatch('click', { target: acSw });
    assert.equal(asked, 1);
    assert.equal(env.calls.filter((c) => c.op === 'anker.set').length, 0);
    assert.equal(acSw.getAttribute('aria-checked'), 'true');
    assert.equal(acSw.textContent, 'On');

    globalThis.confirm = () => { asked++; return true; };
    el.dispatch('click', { target: acSw });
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

test('a1761 tablist navigation and a1761/a2687 app.ui.confirm, focus-visible ring, and registerHints cleanup', async () => {
  for (const [mod, winId, tab1, tab2, confirmField, confirmSample, confirmEvType, confirmEv] of [
    [
      a1761, 'anker_a1761', 'power', 'settings',
      'ac_output_enabled',
      { full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761', ac_output_enabled: 1 },
      'click',
      { target: { dataset: { swFb: 'ac_output_enabled' }, getAttribute: () => 'true' } },
    ],
    [
      a2687, 'anker_a2687', null, null,
      'c1_on',
      { full: true, addr: '7C:E9:13:00:00:01', product_code: 'A2687', c1_on: 1 },
      'click',
      { target: { dataset: { swFb: 'c1_on' }, getAttribute: () => 'true' } },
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
    const tabBtns = tab1 ? [
      { dataset: { tab: tab1 }, attrs: {}, focused: false, classList: { toggle() {} }, setAttribute(k, v) { this.attrs[k] = v; }, focus() { this.focused = true; } },
      { dataset: { tab: tab2 }, attrs: {}, focused: false, classList: { toggle() {} }, setAttribute(k, v) { this.attrs[k] = v; }, focus() { this.focused = true; } },
    ] : [];
    el.querySelectorAll = (sel) => (sel === '[data-tab]' ? tabBtns : []);

    mod.register(env.app);
    const win = env.added[0].factory(el);

    if (tab1) {
      assert.match(el.innerHTML, /role="tablist"/);
      assert.match(el.innerHTML, /role="tab"/);
      assert.match(el.innerHTML, /role="tabpanel"/);
      assert.match(el.innerHTML, /tabindex="0"/);
    } else {
      // Prime 160W has no tabs: USB-C cards -> Display & Settings -> Power Mode -> Custom -> Raw
      assert.equal(/role="tablist"/.test(el.innerHTML), false, 'Prime 160W must have no tabs');
      const iPorts = el.innerHTML.indexOf('USB-C1');
      const iDisp = el.innerHTML.indexOf('Display &amp; Settings');
      const iMode = el.innerHTML.indexOf('Power Mode &amp; Allocation');
      const iCust = el.innerHTML.indexOf('Custom Allocation');
      const iRaw = el.innerHTML.indexOf('Raw Telemetry');
      assert.ok(iPorts > 0 && iPorts < iDisp && iDisp < iMode && iMode < iCust && iCust < iRaw,
        'Prime 160W sections must be ordered: USB-C1..3 -> Display & Settings -> Power Mode -> Custom -> Raw');
    }

    // Dynamic hints registered
    assert.equal(hints.has(winId), true);
    const hintsFn = hints.get(winId);
    assert.equal(typeof hintsFn, 'function');
    assert.ok(hintsFn().some((h) => h.keys.includes('H/J/K/L')));

    if (tab1) {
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

      el.dispatch('keydown', {
        target: tabBtns[1],
        key: 'h',
        code: 'KeyH',
        preventDefault() {},
        stopPropagation() {},
      });
      assert.equal(win._tab, tab1);
      assert.equal(tabBtns[0].focused, true);
    }

    // Destructive toggle uses app.ui.confirm (declined -> no write; accepted -> writes)
    env.emit('profile.anker.telemetry', confirmSample);
    confirmReply = false;
    el.dispatch(confirmEvType, confirmEv);
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(confirmCalls.length, 1);
    assert.equal(env.calls.filter((c) => c.op === 'anker.set').length, 0);

    confirmReply = true;
    el.dispatch(confirmEvType, confirmEv);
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

test('a2687 uses On/Off switches (zero checkboxes), mini timers in port boxes, tabless order, and cleans up on dispose', async () => {
  const createdSwitches = [];
  const createdTimers = [];
  let confirmReply = false;
  let confirmCount = 0;

  const env = makeMockApp(async () => ({ ok: true }));
  env.app.ui = {
    async confirm() { confirmCount++; return confirmReply; },
    createSwitch(opts) {
      let val = !!opts.checked;
      let pending = false;
      let destroyed = false;
      const ctl = {
        opts,
        el: { role: 'switch' },
        set(v) { val = !!v; },
        get() { return val; },
        setPending(p) { pending = !!p; },
        isPending: () => pending,
        destroy() { destroyed = true; },
        isDestroyed: () => destroyed,
      };
      createdSwitches.push(ctl);
      return ctl;
    },
    createTimer(opts) {
      let val = opts.value ?? null;
      let disabled = !!opts.disabled;
      let pending = false;
      let destroyed = false;
      const attrs = new Map();
      const t = {
        opts,
        el: {
          setAttribute(k, v) { attrs.set(k, String(v)); },
          removeAttribute(k) { attrs.delete(k); },
          hasAttribute(k) { return attrs.has(k); },
        },
        set(v) { val = v; },
        get() { return val; },
        setDisabled(d) { disabled = !!d; },
        isDisabled: () => disabled,
        setPending(p) { pending = !!p; },
        isPending: () => pending,
        tick() {},
        destroy() { destroyed = true; },
        isDestroyed: () => destroyed,
      };
      createdTimers.push(t);
      return t;
    },
  };

  const el = makeMockEl();
  a2687.register(env.app);
  env.added[0].factory(el);

  assert.equal(/type=["']?checkbox/i.test(el.innerHTML), false, 'Prime 160W must have zero checkboxes');
  assert.equal(/role="tablist"/.test(el.innerHTML), false, 'Prime 160W must have no tabs');
  assert.equal(createdSwitches.length, 6);
  assert.deepEqual(
    createdSwitches.map((s) => [s.opts.ariaLabel, s.opts.variant, s.opts.size, s.opts.showLabel]),
    [
      ['USB-C1 Output', 'inset', 'sm', false],
      ['USB-C2 Output', 'inset', 'sm', false],
      ['USB-C3 Output', 'inset', 'sm', false],
      ['Auto-Rotate', 'track', 'sm', false],
      ['Screensaver', 'track', 'sm', false],
      ['Auto-exit', 'track', 'sm', false],
    ],
  );
  assert.equal(createdTimers.length, 3);
  assert.deepEqual(
    createdTimers.map((t) => [t.opts.ariaLabel, t.opts.variant, t.opts.step, t.opts.max]),
    [
      ['USB-C1 Timer', 'mini', 900, 86400],
      ['USB-C2 Timer', 'mini', 900, 86400],
      ['USB-C3 Timer', 'mini', 900, 86400],
    ],
  );
  assert.ok(createdTimers.every((t) => t.isDisabled()), 'timers start disabled before telemetry');

  // Telemetry enables timers for ON ports and disables for OFF ports
  env.emit('profile.anker.telemetry', {
    full: true, addr: '7C:E9:13:00:00:01', product_code: 'A2687',
    c1_on: 1, c2_on: 0, c3_on: 1,
    c1_timer_remain_s: 1800, c2_timer_remain_s: 0, c3_timer_remain_s: 3600,
    gyroscope: 1, screensaver_enabled: 0,
  });
  assert.equal(createdSwitches[0].get(), true);
  assert.equal(createdSwitches[1].get(), false);
  assert.equal(createdTimers[0].isDisabled(), false);
  assert.equal(createdTimers[1].isDisabled(), true);
  assert.equal(createdTimers[2].isDisabled(), false);
  assert.equal(createdTimers[0].get(), 1800);
  assert.equal(createdTimers[2].get(), 3600);

  // Mini timer onChange writes c1_timer_s and holds optimistic value across stale deltas
  createdTimers[0].opts.onChange(2700);
  await new Promise((r) => setTimeout(r, 0));
  assert.deepEqual(env.calls.at(-1).params, {
    device: '7C:E9:13:00:00:01', field: 'c1_timer_s', value: 2700,
  });
  assert.equal(createdTimers[0].isPending(), true);
  env.emit('profile.anker.telemetry', { delta: true, addr: '7C:E9:13:00:00:01', c1_w: 45 });
  assert.equal(createdTimers[0].get(), 2700, 'stale delta must not snap mini timer back');
  env.emit('profile.anker.telemetry', { delta: true, addr: '7C:E9:13:00:00:01', c1_timer_s: 2700, c1_timer_remain_s: 2699 });
  assert.equal(createdTimers[0].isPending(), false);

  // Turning off USB-C1 prompts confirm and reverts if declined
  confirmReply = false;
  createdSwitches[0].set(false);
  createdSwitches[0].opts.onChange(false);
  await new Promise((r) => setTimeout(r, 0));
  assert.equal(confirmCount, 1);
  assert.equal(createdSwitches[0].get(), true);

  confirmReply = true;
  createdSwitches[0].opts.onChange(false);
  await new Promise((r) => setTimeout(r, 0));
  assert.equal(confirmCount, 2);
  assert.deepEqual(env.calls.at(-1).params, {
    device: '7C:E9:13:00:00:01', field: 'c1_on', value: 0,
  });

  a2687.unregister(env.app);
  assert.ok(createdSwitches.every((s) => s.isDestroyed()), 'all switches must be destroyed');
  assert.ok(createdTimers.every((t) => t.isDestroyed()), 'all mini timers must be destroyed');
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

test('a1761 batteryMode, charging bolt indicator, Remaining label, Input-before-Output order, and DC input rename', () => {
  // Pure helper checks
  assert.equal(a1761.batteryMode({ bms_state_major: 1 }), 'charging');
  assert.equal(a1761.isCharging({ bms_state_major: 1 }), true);
  assert.equal(a1761.batteryMode({ total_input_power_w: 350, total_output_power_w: 100 }), 'charging');
  assert.equal(a1761.batteryMode({ bms_state_major: 2 }), 'discharging');
  assert.equal(a1761.batteryMode({ total_input_power_w: 0, total_output_power_w: 220 }), 'discharging');
  assert.equal(a1761.batteryMode({ bms_state_major: 0, total_input_power_w: 0, total_output_power_w: 0 }), 'idle');
  assert.equal(a1761.batteryMode(null), 'idle');

  const env = makeMockApp();
  const el = makeMockEl();
  a1761.register(env.app);
  env.added[0].factory(el);
  try {
    // 3. Total Input card precedes Total Output card
    const idxIn = el.innerHTML.indexOf('Total Input');
    const idxOut = el.innerHTML.indexOf('Total Output');
    assert.ok(idxIn > 0 && idxOut > 0, 'both Total Input and Total Output cards must be rendered');
    assert.ok(idxIn < idxOut, 'Total Input card must precede Total Output card');

    // 4. DC input label instead of Solar
    assert.match(el.innerHTML, /AC — · DC —/);
    assert.equal(/\bSolar\b/.test(el.innerHTML), false, 'Solar label must be replaced with DC');

    // 1 & 2. Charging via bms_state_major === 1
    env.emit('profile.anker.telemetry', {
      full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761',
      battery_pct: 72, bms_state_major: 1, remaining_time_h: 1.5,
      total_input_power_w: 585, ac_input_power_w: 400, solar_input_power_w: 185,
      total_output_power_w: 50, ac_output_power_w: 50, bms_temp_major_c: 26, temp_unit: 0,
    });
    assert.equal(el.querySelector('[data-k="chgBolt"]').hidden, false);
    assert.equal(el.querySelector('[data-k="socCard"]').classList.contains('is-charging'), true);
    assert.match(el.querySelector('[data-k="socBar"]').className, /\bis-charging\b/);
    assert.equal(el.querySelector('[data-k="remLbl"]').textContent, 'Remaining · Charging');
    assert.equal(el.querySelector('[data-k="rem"]').textContent, '1.5 h');
    assert.equal(el.querySelector('[data-k="inSub"]').textContent, 'AC 400 W · DC 185 W');

    // Charging via input > output even when bms_state_major is 0
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01',
      bms_state_major: 0, total_input_power_w: 200, total_output_power_w: 20,
    });
    assert.equal(el.querySelector('[data-k="chgBolt"]').hidden, false);
    assert.equal(el.querySelector('[data-k="remLbl"]').textContent, 'Remaining · Charging');

    // Discharging
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01',
      bms_state_major: 2, total_input_power_w: 0, total_output_power_w: 310, remaining_time_h: 3.2,
    });
    assert.equal(el.querySelector('[data-k="chgBolt"]').hidden, true);
    assert.equal(el.querySelector('[data-k="socCard"]').classList.contains('is-charging'), false);
    assert.equal(/\bis-charging\b/.test(el.querySelector('[data-k="socBar"]').className), false);
    assert.equal(el.querySelector('[data-k="remLbl"]').textContent, 'Remaining · Runtime');
    assert.equal(el.querySelector('[data-k="rem"]').textContent, '3.2 h');

    // Idle
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01',
      bms_state_major: 0, total_input_power_w: 0, total_output_power_w: 0,
    });
    assert.equal(el.querySelector('[data-k="chgBolt"]').hidden, true);
    assert.equal(el.querySelector('[data-k="remLbl"]').textContent, 'Remaining');
  } finally {
    a1761.unregister(env.app);
  }
});

test('a1761 uses On/Off switches (zero checkboxes) and sliding segmented Ambient Light in both fallback and app.ui modes', async () => {
  const SWITCH_FIELDS = [
    'ac_output_enabled', 'car_output_enabled', 'screen_enabled',
    'ultra_fast_charging', 'car_power_saving', 'smart_ac_output', 'output_port_memory',
  ];

  // --- Mode A: Fallback (no app.ui.createSwitch / createSegmented) ---
  {
    const env = makeMockApp(async () => ({ ok: true }));
    const el = makeMockEl();
    a1761.register(env.app);
    env.added[0].factory(el);
    try {
      assert.equal(/type=["']?checkbox/i.test(el.innerHTML), false, 'C1000 UI must have zero checkboxes');
      for (const f of SWITCH_FIELDS) {
        assert.match(el.innerHTML, new RegExp(`role="switch"[^>]*data-sw-fb="${f}"`));
      }
      assert.equal(/<select[^>]*data-set="ambient_light"/.test(el.innerHTML), false, 'ambient_light must not use <select>');
      assert.match(el.innerHTML, /role="radiogroup"[^>]*data-seg-fb="ambient_light"/);
      assert.match(el.innerHTML, /role="radio"[^>]*data-seg-opt="4"[^>]*data-seg-tone="danger">SOS</);

      env.emit('profile.anker.telemetry', {
        full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761',
        car_output_enabled: 0, ambient_light: 1,
      });
      const carSw = el.querySelector('[data-sw-fb="car_output_enabled"]');
      carSw.dataset.swFb = 'car_output_enabled';
      assert.equal(carSw.getAttribute('aria-checked'), 'false');
      assert.equal(carSw.textContent, 'Off');

      // Clicking fallback switch toggles 0 -> 1
      el.dispatch('click', { target: carSw });
      await new Promise((r) => setTimeout(r, 0));
      assert.deepEqual(env.calls.at(-1).params, {
        device: 'E8:EE:CC:00:00:01', field: 'car_output_enabled', value: 1,
      });

      // Clicking SOS fallback segment writes ambient_light = 4 and marks danger tone
      el.dispatch('click', { target: { dataset: { segOpt: '4' } } });
      await new Promise((r) => setTimeout(r, 0));
      assert.deepEqual(env.calls.at(-1).params, {
        device: 'E8:EE:CC:00:00:01', field: 'ambient_light', value: 4,
      });
      assert.equal(el.querySelector('[data-seg-fb="ambient_light"]').getAttribute('data-tone'), 'danger');
    } finally {
      a1761.unregister(env.app);
    }
  }

  // --- Mode B: Shared app.ui.createSwitch + app.ui.createSegmented ---
  {
    const createdSwitches = [];
    const createdTimers = [];
    let createdSeg = null;
    let createdStep = null;
    let confirmReply = false;
    let confirmCount = 0;

    const env = makeMockApp(async () => ({ ok: true }));
    env.app.ui = {
      async confirm() { confirmCount++; return confirmReply; },
      createSwitch(opts) {
        let val = !!opts.checked;
        let destroyed = false;
        const setCalls = [];
        const ctl = {
          opts,
          el: { role: 'switch' },
          set(v) { val = !!v; setCalls.push(val); },
          get() { return val; },
          destroy() { destroyed = true; },
          isDestroyed: () => destroyed,
          setCalls,
        };
        createdSwitches.push(ctl);
        return ctl;
      },
      createSegmented(opts) {
        let val = opts.value;
        let destroyed = false;
        let layoutCalls = 0;
        const setCalls = [];
        const attrs = new Map();
        const segEl = {
          setAttribute(k, v) { attrs.set(k, String(v)); },
          removeAttribute(k) { attrs.delete(k); },
          hasAttribute(k) { return attrs.has(k); },
          querySelector() { return null; },
        };
        createdSeg = {
          opts,
          el: segEl,
          set(v) { val = v; setCalls.push(v); },
          get() { return val; },
          layout() { layoutCalls++; },
          destroy() { destroyed = true; },
          isDestroyed: () => destroyed,
          setCalls,
          getLayoutCalls: () => layoutCalls,
        };
        return createdSeg;
      },
      createStepper(opts) {
        let val = opts.value ?? null;
        let pending = false;
        let destroyed = false;
        const attrs = new Map();
        createdStep = {
          opts,
          el: {
            setAttribute(k, v) { attrs.set(k, String(v)); },
            removeAttribute(k) { attrs.delete(k); },
            hasAttribute(k) { return attrs.has(k); },
          },
          set(v) { val = v; },
          get() { return val; },
          setPending(p) { pending = !!p; },
          isPending: () => pending,
          destroy() { destroyed = true; },
          isDestroyed: () => destroyed,
        };
        return createdStep;
      },
      createTimer(opts) {
        let val = opts.value ?? null;
        let disabled = !!opts.disabled;
        let destroyed = false;
        const attrs = new Map();
        const t = {
          opts,
          el: {
            setAttribute(k, v) { attrs.set(k, String(v)); },
            removeAttribute(k) { attrs.delete(k); },
            hasAttribute(k) { return attrs.has(k); },
          },
          set(v) { val = v; },
          get() { return val; },
          setDisabled(d) { disabled = !!d; },
          isDisabled: () => disabled,
          tick() {},
          destroy() { destroyed = true; },
          isDestroyed: () => destroyed,
        };
        createdTimers.push(t);
        return t;
      },
    };

    const el = makeMockEl();
    a1761.register(env.app);
    env.added[0].factory(el);

    assert.equal(createdSwitches.length, 7);
    // AC & 12v outputs -> animated inset switch (md), Display -> pill button (md), other 4 -> animated compact track switch (sm)
    assert.deepEqual(
      createdSwitches.map((s) => [s.opts.ariaLabel, s.opts.variant, s.opts.size, s.opts.showLabel]),
      [
        ['AC Output', 'inset', 'md', false],
        ['12v Output', 'inset', 'md', false],
        ['Display', 'pill', 'md', true],
        ['Ultra-Fast Charging', 'track', 'sm', false],
        ['Car Power Saving', 'track', 'sm', false],
        ['Smart AC Output', 'track', 'sm', false],
        ['Output Port Memory', 'track', 'sm', false],
      ],
    );
    // Each shutoff timer sits directly beneath its matching output switch
    const html = el.innerHTML;
    const iAcSw = html.indexOf('data-sw="ac_output_enabled"');
    const iAcTm = html.indexOf('data-tmr="ac_countdown_s"');
    const i12Sw = html.indexOf('data-sw="car_output_enabled"');
    const i12Tm = html.indexOf('data-tmr="car_countdown_s"');
    const iDisp = html.indexOf('data-sw="screen_enabled"');
    assert.ok(iAcSw > 0 && iAcSw < iAcTm && iAcTm < i12Sw && i12Sw < i12Tm && i12Tm < iDisp,
      'timers must sit directly below AC Output and 12v Output before Display');
    // Tabs must use Prime 160W folder-tab style (header buttons must NOT leak border/bg onto nav tab buttons)
    const cssSrc = await readFile(A1761_PATH, 'utf8');
    assert.equal(cssSrc.includes('.hb button'), false, 'nav tabs must not inherit header button chrome');
    assert.match(cssSrc, /& header button/);
    assert.ok(createdSeg, 'ambient_light must mount via app.ui.createSegmented');
    assert.equal(createdSeg.opts.style, 'pill');
    assert.equal(createdSeg.opts.ariaLabel, 'Ambient Light');
    assert.deepEqual(createdSeg.opts.options[4], { value: 4, label: 'SOS', tone: 'danger' });
    assert.ok(createdStep, 'ac_charge_power_w must mount via app.ui.createStepper');
    assert.equal(createdStep.opts.min, 100);
    assert.equal(createdStep.opts.max, 1300);
    assert.equal(createdStep.opts.step, 50);
    assert.equal(createdStep.opts.unit, 'W');
    assert.equal(createdTimers.length, 2, 'AC Timer and 12v Timer must mount via app.ui.createTimer');
    assert.equal(createdTimers[0].opts.ariaLabel, 'AC Timer');
    assert.equal(createdTimers[1].opts.ariaLabel, '12v Timer');
    assert.equal(createdTimers[0].opts.max, 86400);

    // Timers start disabled before telemetry confirms outputs are on
    assert.equal(createdTimers[0].isDisabled(), true);
    assert.equal(createdTimers[1].isDisabled(), true);

    // Telemetry sync updates switches, segmented control, stepper, and timers
    env.emit('profile.anker.telemetry', {
      full: true, addr: 'E8:EE:CC:00:00:01', product_code: 'A1761',
      ac_output_enabled: 1, car_output_enabled: 0, screen_enabled: 1, ambient_light: 2, ac_charge_power_w: 700,
      ac_countdown_s: 3600, car_countdown_s: 900,
    });
    const acCtl = createdSwitches[0];
    assert.equal(acCtl.get(), true);
    assert.equal(createdSeg.get(), 2);
    assert.equal(createdStep.get(), 700);
    assert.equal(createdTimers[0].get(), 3600);
    assert.equal(createdTimers[1].get(), 900);
    // AC inverter ON -> AC timer enabled; DC output OFF -> DC timer greyed out
    assert.equal(createdTimers[0].isDisabled(), false);
    assert.equal(createdTimers[1].isDisabled(), true);

    // Toggle AC off & DC on -> AC timer disabled, DC timer enabled
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ac_output_enabled: 0, car_output_enabled: 1,
    });
    assert.equal(createdTimers[0].isDisabled(), true);
    assert.equal(createdTimers[1].isDisabled(), false);
    // Restore AC on for subsequent assertions
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ac_output_enabled: 1,
    });
    assert.equal(createdTimers[0].isDisabled(), false);

    // Timer onChange sends ac_countdown_s and car_countdown_s
    createdTimers[0].opts.onChange(5400);
    await new Promise((r) => setTimeout(r, 0));
    assert.deepEqual(env.calls.at(-1).params, {
      device: 'E8:EE:CC:00:00:01', field: 'ac_countdown_s', value: 5400,
    });
    // Telemetry must NOT stomp timer while data-nav-editing is active
    createdTimers[0].el.setAttribute('data-nav-editing', 'adjust');
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ac_countdown_s: 1200,
    });
    assert.equal(createdTimers[0].get(), 5400, 'telemetry must not clobber timer during edit');
    createdTimers[0].el.removeAttribute('data-nav-editing');

    // Stepper onChange sends ac_charge_power_w and holds optimistic value across stale telemetry until confirmed
    createdStep.set(650);
    createdStep.opts.onChange(650);
    await new Promise((r) => setTimeout(r, 0));
    assert.deepEqual(env.calls.at(-1).params, {
      device: 'E8:EE:CC:00:00:01', field: 'ac_charge_power_w', value: 650,
    });
    assert.equal(createdStep.isPending(), true, 'stepper must show pending while awaiting telemetry confirmation');
    // Unrelated delta (merged with stale ac_charge_power_w: 700) must NOT snap stepper back to 700!
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', total_output_power_w: 120,
    });
    assert.equal(createdStep.get(), 650, 'stale telemetry must not snap stepper back to 700');
    assert.equal(createdStep.isPending(), true);
    // Telemetry confirming 650 clears pending
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ac_charge_power_w: 650,
    });
    assert.equal(createdStep.get(), 650);
    assert.equal(createdStep.isPending(), false, 'matching telemetry clears pending state');
    env.calls.length = 0;

    // AC Output Off declined -> reverts switch back to true, no anker.set sent
    confirmReply = false;
    acCtl.set(false);
    acCtl.opts.onChange(false);
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(confirmCount, 1);
    assert.equal(acCtl.get(), true, 'declined AC Off must revert switch state');
    assert.equal(env.calls.filter((c) => c.op === 'anker.set').length, 0);

    // AC Output Off accepted -> sends anker.set with 0
    confirmReply = true;
    acCtl.opts.onChange(false);
    await new Promise((r) => setTimeout(r, 0));
    assert.equal(confirmCount, 2);
    assert.deepEqual(env.calls.at(-1).params, {
      device: 'E8:EE:CC:00:00:01', field: 'ac_output_enabled', value: 0,
    });

    // Segmented control onChange sends ambient_light and confirms on matching telemetry
    createdSeg.opts.onChange(4);
    await new Promise((r) => setTimeout(r, 0));
    assert.deepEqual(env.calls.at(-1).params, {
      device: 'E8:EE:CC:00:00:01', field: 'ambient_light', value: 4,
    });
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ambient_light: 4,
    });

    // Telemetry must NOT stomp ambient_light while data-nav-editing is set
    createdSeg.set(3);
    createdSeg.el.setAttribute('data-nav-editing', '');
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ambient_light: 0,
    });
    assert.equal(createdSeg.get(), 3, 'telemetry must not clobber segmented control during data-nav-editing');
    createdSeg.el.removeAttribute('data-nav-editing');
    env.emit('profile.anker.telemetry', {
      delta: true, addr: 'E8:EE:CC:00:00:01', ambient_light: 0,
    });
    assert.equal(createdSeg.get(), 0);

    // Unregister disposes all switches and segmented control
    a1761.unregister(env.app);
    assert.ok(createdSwitches.every((s) => s.isDestroyed()), 'all switches must be destroyed on dispose');
    assert.equal(createdSeg.isDestroyed(), true, 'segmented control must be destroyed on dispose');
    assert.equal(createdStep.isDestroyed(), true, 'stepper must be destroyed on dispose');
    assert.ok(createdTimers.every((t) => t.isDestroyed()), 'all timers must be destroyed on dispose');
  }
});

test('anker-pps legacy plugin swaps Input before Output, renames Solar to DC, and uses segmented Ambient light + stepper AC charge limit', async () => {
  const plugin = await import('../../js/devices/anker-pps/plugin.js');
  const idxIn = plugin.controls.findIndex((c) => c.field === 'total_input_power_w');
  const idxOut = plugin.controls.findIndex((c) => c.field === 'total_output_power_w');
  assert.ok(idxIn >= 0 && idxOut >= 0);
  assert.ok(idxIn < idxOut, 'Input, total must appear before Output, total');

  const dc = plugin.controls.find((c) => c.field === 'solar_input_power_w');
  assert.equal(dc?.label, 'DC input power');

  const amb = plugin.controls.find((c) => c.field === 'ambient_light');
  assert.equal(amb?.kind, 'segmented');
  assert.equal(amb?.style, 'pill');
  assert.deepEqual(amb?.options?.[4], { value: 4, label: 'SOS', tone: 'danger' });

  const chg = plugin.controls.find((c) => c.field === 'ac_charge_power_w');
  assert.equal(chg?.kind, 'stepper');
  assert.equal(chg?.min, 100);
  assert.equal(chg?.max, 1300);
  assert.equal(chg?.step, 50);

  const acSw = plugin.controls.find((c) => c.field === 'ac_output_enabled');
  const dcSw = plugin.controls.find((c) => c.field === 'car_output_enabled');
  const scrSw = plugin.controls.find((c) => c.field === 'screen_enabled');
  assert.equal(acSw?.variant, 'inset');
  assert.equal(dcSw?.variant, 'inset');
  assert.equal(dcSw?.label, '12v output');
  assert.equal(scrSw?.variant, 'pill');

  const acTmr = plugin.controls.find((c) => c.field === 'ac_countdown_s');
  const dcTmr = plugin.controls.find((c) => c.field === 'car_countdown_s');
  assert.equal(dcTmr?.label, '12v timer');
  assert.equal(plugin.controls.indexOf(acTmr), plugin.controls.indexOf(acSw) + 1);
  assert.equal(plugin.controls.indexOf(dcTmr), plugin.controls.indexOf(dcSw) + 1);
  assert.equal(acTmr?.enabledWhen?.({ ac_output_enabled: 0 }), 'AC output is off');
  assert.equal(acTmr?.enabledWhen?.({ ac_output_enabled: 1 }), true);
  assert.equal(dcTmr?.enabledWhen?.({ car_output_enabled: 0 }), '12v output is off');
  assert.equal(dcTmr?.enabledWhen?.({ car_output_enabled: 1 }), true);
});
