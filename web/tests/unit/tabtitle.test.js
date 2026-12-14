import { test } from 'node:test';
import assert from 'node:assert/strict';

const store = new Map();
globalThis.sessionStorage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, String(v)) };
globalThis.document = { title: 'Bluetooth Gateway' };
const { showTabName, restoreTabName, boardName } = await import('../../js/tabtitle.js');

test('a shown name is kept for the tab and restored on the next load', () => {
  showTabName('  ');
  assert.equal(document.title, 'Bluetooth Gateway');
  showTabName('bench-c6');
  assert.equal(document.title, 'bench-c6');
  document.title = 'Bluetooth Gateway';
  restoreTabName();
  assert.equal(document.title, 'bench-c6');
});

test('the name: sys.info hostname, else mdns.hostname, else none', async () => {
  const ws = (reply) => ({ call: async (op) => { if (op !== 'mdns.hostname') throw new Error(op); return reply; } });
  assert.equal(await boardName(ws({}), { hostname: 'xiao-c6', modules: ['mdns'] }), 'xiao-c6');
  assert.equal(await boardName(ws({ name: 'pico2w' }), { modules: ['mdns'] }), 'pico2w');
  assert.equal(await boardName(ws({ fqdn: 'pico2w.local' }), { modules: ['mdns'] }), 'pico2w');
  assert.equal(await boardName(ws({ name: 'x' }), { modules: ['fs'] }), '');
  assert.equal(await boardName({ call: async () => { throw new Error('no'); } }, { modules: ['mdns'] }), '');
});
