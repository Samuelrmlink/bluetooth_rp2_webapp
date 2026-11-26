import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('http://gw.local/');
const { startUiHost } = await import('../../js/uihost.js');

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
    'http://gw.local/js/pexui/pe128128/index.js': { register: (a) => registered.push(['pe', a === app]) },
    'http://gw.local/js/pexui/other/index.js': { register: (a) => registered.push(['other', a === app]) },
    'http://gw.local/js/pexui/bad/index.js': {},
  };
  let listed = rows;
  startUiHost(app, {
    call: async (op) => {
      if (op !== 'ui.list') throw Object.assign(new Error('no'), { code: 'unknown_op' });
      if (listed === 'old') throw Object.assign(new Error('unknown'), { code: 'unknown_op' });
      return { ui: listed };
    },
    on: (topic, fn) => events.set(topic, fn),
    importModule: async (url) => {
      imported.push(url);
      if (!mods[url]) throw new Error(`404 ${url}`);
      return mods[url];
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
    'http://gw.local/js/pexui/pe128128/index.js',
    'http://gw.local/js/pexui/other/index.js',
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
  assert.deepEqual(h.imported, ['http://gw.local/js/pexui/pe128128/index.js']);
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
  assert.equal(h.imported.at(-1), 'http://gw.local/js/pexui/other/index.js');
  await h.events.get('ui.added')({ id: 'bad', title: 'Bad', entry: 'js/pexui/bad/index.js', module: 'lcd' });
  assert.match(h.logs.at(-1)[1], /no register/);
  assert.ok(h.removed.includes('bad'));
});

test('uihost: reconnect drops a pane the list no longer has', async () => {
  const h = harness([{ id: 'pe128128', title: 'LCD', entry: 'js/pexui/pe128128/index.js', module: 'lcd' }]);
  await h.events.get('_open')();
  h.setRows([]);
  await h.events.get('_open')();
  assert.deepEqual(h.removed, ['pe128128']);
});
