import { test } from 'node:test';
import assert from 'node:assert/strict';
import { MENUS, selectionItems, selectionLabel } from '../../js/editor/menus.js';

test('every menu action is named once, and the toggles are the View ones', () => {
  const acts = MENUS.flatMap((m) => m.items.filter((i) => i !== '-').map((i) => i.act));
  assert.equal(new Set(acts).size, acts.length);
  const checks = MENUS.flatMap((m) => m.items.filter((i) => i.check).map((i) => `${m.id}:${i.act}`));
  assert.deepEqual(checks, ['view:split', 'view:sidebar', 'view:vim', 'view:buildlog', 'view:svgtext']);
  assert.deepEqual(MENUS.map((m) => m.id), ['file', 'pex', 'lua', 'view', 'help']);
});

test('the selection menu: one file, one folder, several', () => {
  assert.deepEqual(selectionItems([]), []);
  assert.equal(selectionItems([{ path: 'lua/a.lua', dir: false }])[0].label, 'Download a.lua');
  assert.equal(selectionItems([{ path: 'www', dir: true }])[0].id, 'tar');
  const many = selectionItems([{ path: 'a' }, { path: 'b' }, { path: 'c' }]);
  assert.deepEqual(many.map((i) => i.id), ['tar-set', 'delete-set', 'clear']);
  assert.equal(selectionLabel(1), '1 file selected');
  assert.equal(selectionLabel(3), '3 files selected');
  assert.equal(selectionLabel(3, 1), '2 files, 1 folder selected');
  assert.equal(selectionItems([{ path: 'pex', dir: true }, { path: 'lua/a.lua' }]).find((i) => i.id === 'delete-set').label, 'Delete 1 file, 1 folder…');
});
