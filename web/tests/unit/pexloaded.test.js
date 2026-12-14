import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadedRows, poolLine } from '../../js/editor/pexpart.js';

// A module loaded from its file is in pex.list, never in pex.installed.
test('loaded rows: every module in RAM, where it runs, and whether it is installed too', () => {
  const list = {
    pool: { size: 73728, free: 70200, largest: 69200, static: false },
    modules: [
      { name: 'hello', state: 'loaded', version: '0.1.0', xip: false, code: 180, rw: 4 },
      { name: 'anker', state: 'running', version: '1.2.0', xip: true, code: 9000, rw: 300 },
      { name: 'x#2', state: 'loaded' },
    ],
  };
  const rows = loadedRows(list, new Set(['anker']));
  assert.deepEqual(rows.map((r) => r.name), ['anker', 'hello']);
  assert.equal(rows[0].where, 'flash (in place)');
  assert.equal(rows[0].installed, true);
  assert.equal(rows[1].where, 'RAM pool');
  assert.equal(rows[1].installed, false);
  assert.deepEqual(loadedRows(null), []);
  assert.match(poolLine(list.pool), /RAM pool 72(\.0)? KB · free/);
  assert.equal(poolLine(null), '');
});
