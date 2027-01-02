import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('http://gw.local/');
const { startUiHost, uiModuleUrl } = await import('../../js/uihost.js');

function harness(rows) {
  const events = new Map();
  const removed = [];
  const imported = [];
  const registered = [];
  const logs = [];
  const app = {
    log: (src, text) => logs.push([src, text]),
    removeWindow: (id) => removed.push(id),
  };
  const mods = {
    'js/pexui/pe128128/index.js': { register: (a) => registered.push(['pe', a === app]) },
    'js/pexui/other/index.js': { register: (a) => registered.push(['other', a === app]) },
    'js/pexui/bad/index.js': {},
  };
  let listed = rows;
  startUiHost(app, {
    call: async (op) => {
      if (op !== 'ui.list') throw Object.assign(new Error('no'), { code: 'unknown_op' });
      if (listed === 'old') throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
      return { ui: listed };
    },
    on: (topic, fn) => events.set(topic, fn),
    importModule: async (entry) => {
      imported.push(entry);
      if (!mods[entry]) throw new Error(`404 ${entry}`);
      return mods[entry];
    },
  });
  return { events, removed, imported, registered, logs, setRows: (r) => { listed = r; } };
}

test('uihost: connect imports each pane and calls register(app)', async () => {
  const h = harness([
    { id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' },
    { id: 'other', title: 'Other', entry: 'js/pexui/other/index.js', module: 'o' },
  ]);
  await h.events.get('_open')();
  assert.deepEqual(h.imported, [
    'js/pexui/pe128128/index.js',
    'js/pexui/other/index.js',
  ]);
  assert.deepEqual(h.registered, [['pe', true], ['other', true]]);
  assert.deepEqual(h.removed, []);
});

test('uihost: unknown_op stays quiet', async () => {
  const h = harness('old');
  await h.events.get('_open')();
  assert.deepEqual(h.imported, []);
  assert.deepEqual(h.logs, []);
  assert.deepEqual(h.removed, []);
});

test('uihost: added is imported once, removed drops that window', async () => {
  const h = harness([]);
  await h.events.get('_open')();
  const added = h.events.get('ui.added');
  const row = { id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' };
  await added(row);
  await added(row);
  assert.deepEqual(h.imported, ['js/pexui/pe128128/index.js']);
  h.events.get('ui.removed')({ id: 'pe128128' });
  assert.deepEqual(h.removed, ['pe128128']);
  await h.events.get('_open')();
  assert.deepEqual(h.imported.length, 1, 'a pane that left the list is not imported again');
});

test('uihost: a changed entry reloads, a broken one is reported', async () => {
  const h = harness([{ id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' }]);
  await h.events.get('_open')();
  await h.events.get('ui.added')({ id: 'pe128128', title: 'LCD', entry: 'js/pexui/other/index.js', module: 'lcd' });
  assert.deepEqual(h.removed, ['pe128128']);
  assert.equal(h.imported.at(-1), 'js/pexui/other/index.js');
  await h.events.get('ui.added')({ id: 'bad', title: 'Bad', entry: 'js/pexui/bad/index.js', module: 'lcd' });
  assert.match(h.logs.at(-1)[1], /no register/);
  assert.ok(h.removed.includes('bad'));
});

test('uihost: the default importer asks for the path once', async () => {
  const abs = 'http://gw.local/js/pexui/pe128128/index.js';
  assert.equal(uiModuleUrl('js/pexui/pe128128/index.js'), abs);
  assert.equal(uiModuleUrl('/js/pexui/pe128128/index.js'), abs);
  assert.equal(uiModuleUrl(abs), abs);
  assert.equal(uiModuleUrl(uiModuleUrl('js/pexui/pe128128/index.js')), abs);

  const seen = [];
  globalThis.__btgwUiImport = async (url) => {
    seen.push(url);
    return { register() {} };
  };
  try {
    const events = new Map();
    const app = { log() {}, removeWindow() {} };
    startUiHost(app, {
      call: async () => ({ ui: [{ id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' }] }),
      on: (topic, fn) => events.set(topic, fn),
    });
    await events.get('_open')();
    assert.deepEqual(seen, [abs]);
  } finally {
    delete globalThis.__btgwUiImport;
  }
});

test('uihost: reconnect drops a pane the list no longer has', async () => {
  const h = harness([{ id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' }]);
  await h.events.get('_open')();
  h.setRows([]);
  await h.events.get('_open')();
  assert.deepEqual(h.removed, ['pe128128']);
});

test('uihost: transient _close -> _open keeps loaded PEX UIs in memory without re-importing', async () => {
  const row = { id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' };
  const h = harness([row]);
  await h.events.get('_open')();
  assert.equal(h.imported.length, 1);
  assert.equal(h.registered.length, 1);

  // Mobile tab backgrounding drops WS (_close) then reconnects (_open).
  h.events.get('_close')();
  assert.deepEqual(h.removed, [], 'transient disconnect must keep mounted PEX UI in memory');

  await h.events.get('_open')();
  assert.equal(h.imported.length, 1, 'reconnect to same entry must not re-import PEX UI');
  assert.equal(h.registered.length, 1, 'reconnect to same entry must not re-register PEX UI');
  assert.deepEqual(h.removed, []);
});

test('uihost: calls optional unregister(app) when a PEX pane is removed', async () => {
  const events = new Map();
  const calls = [];
  const app = { log() {}, removeWindow(id) { calls.push(`rm:${id}`); } };
  startUiHost(app, {
    call: async () => ({ ui: [{ id: 'mcu_commander', title: 'MCU Commander', entry: 'js/pexui/mcu_commander/index.js', module: 'mcu_commander' }] }),
    on: (topic, fn) => events.set(topic, fn),
    importModule: async () => ({
      register() { calls.push('reg'); },
      unregister() { calls.push('unreg'); },
    }),
  });
  await events.get('_open')();
  events.get('ui.removed')({ id: 'mcu_commander' });
  assert.deepEqual(calls, ['reg', 'unreg', 'rm:mcu_commander']);
});

test('pex ui modules: mcumgr_ble and mcu_commander register/unregister PEX dropdown & virtual tabs cleanly', async () => {
  const menus = new Map();
  const tabs = new Map();
  const mockApp = {
    registerPexMenuItems(id, items, onAction) { menus.set(id, { items, onAction }); },
    unregisterPexMenuItems(id) { menus.delete(id); },
    registerEditorTab(path, spec) { tabs.set(path, spec); },
    unregisterEditorTab(path) { tabs.delete(path); },
    openEditorTab() {},
    log() {},
  };

  const mcuMod = await import('../../../pex/modules/mcu_commander/web/index.js');
  const bleMod = await import('../../../pex/modules/mcumgr_ble/web/index.js');

  mcuMod.register(mockApp);
  bleMod.register(mockApp);

  assert.ok(menus.has('mcu_commander'), 'mcu_commander registers PEX dropdown items');
  assert.ok(menus.has('mcumgr_ble'), 'mcumgr_ble registers PEX dropdown items');
  for (const p of ['pex://mcumgr-ble', 'pex://mcu-flasher', 'pex://mcu-rtt', 'pex://mcu-memory', 'pex://mcu-io']) {
    assert.ok(tabs.has(p), `registers virtual editor tab ${p}`);
  }

  mcuMod.unregister(mockApp);
  bleMod.unregister(mockApp);
  assert.equal(menus.size, 0, 'all PEX dropdown entries removed on unregister');
  assert.equal(tabs.size, 0, 'all virtual editor tabs removed on unregister');
});

test('uihost: serializes multi-pane ui.list sync to avoid MCU WS contention', async () => {
  const events = new Map();
  let active = 0;
  let peak = 0;
  const order = [];
  const app = { log() {}, removeWindow() {} };
  const rows = ['a', 'b', 'c', 'd'].map((id) => ({
    id, title: id, entry: `js/pexui/${id}/index.js`, module: id,
  }));
  startUiHost(app, {
    call: async () => ({ ui: rows }),
    on: (t, fn) => events.set(t, fn),
    importModule: async (entry) => {
      active++;
      peak = Math.max(peak, active);
      await new Promise((r) => setTimeout(r, 8));
      active--;
      order.push(entry);
      return { register() {} };
    },
  });
  await events.get('_open')();
  assert.equal(peak, 1, 'ui.list imports must run serially by default (maxConcurrent=1)');
  assert.equal(order.length, 4);
});

test('uihost: retries transient busy/network errors automatically, cancels on remove, does not retry 404/bad module', async () => {
  const events = new Map();
  const registered = [];
  const logs = [];
  const attempts = new Map();
  const app = { log: (s, m) => logs.push([s, m]), removeWindow() {} };

  const host = startUiHost(app, {
    retryDelaysMs: [15, 25],
    call: async () => ({
      ui: [
        { id: 'anker_a1761', title: 'SOLIX C1000', entry: 'js/pexui/anker_a1761/index.js', module: 'anker' },
        { id: 'missing', title: 'Missing', entry: 'js/pexui/missing/index.js', module: 'm' },
        { id: 'transient_drop', title: 'Drop', entry: 'js/pexui/drop/index.js', module: 'd' },
      ],
    }),
    on: (t, fn) => events.set(t, fn),
    importModule: async (entry) => {
      const n = (attempts.get(entry) || 0) + 1;
      attempts.set(entry, n);
      if (entry.includes('anker_a1761')) {
        if (n === 1) throw Object.assign(new Error('telemetry has the link'), { code: 'busy' });
        if (n === 2) throw new TypeError('Load failed'); // iOS Safari transient fetch error
        return { register: () => registered.push('anker_a1761') };
      }
      if (entry.includes('missing')) {
        throw Object.assign(new Error('not found'), { status: 404, code: 'not_found' });
      }
      throw Object.assign(new Error('fs.read timed out'), { code: 'timeout' });
    },
  });

  await events.get('_open')();
  assert.equal(host.loaded.has('anker_a1761'), false, 'failed first attempt');
  assert.equal(attempts.get('js/pexui/missing/index.js'), 1);

  // Remove transient_drop while its retry timer is pending — must cancel retry!
  events.get('ui.removed')({ id: 'transient_drop' });

  await new Promise((r) => setTimeout(r, 90));
  assert.equal(host.loaded.has('anker_a1761'), true, 'anker_a1761 recovered via automatic retry');
  assert.deepEqual(registered, ['anker_a1761']);
  assert.equal(attempts.get('js/pexui/missing/index.js'), 1, '404 must not be retried');
  assert.equal(attempts.get('js/pexui/drop/index.js'), 1, 'removed pane retry must be cancelled');
  assert.ok(logs.some(([, m]) => /retrying in/.test(m)));

  host.dispose();
});
