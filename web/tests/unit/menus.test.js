import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  MENUS, selectionItems, selectionLabel, BAR_DEFAULT, barCatalog, barLayout, placeItem, nudgeItem, removeItem, findItem,
  dynamicMenuButtonHtml, dynamicMenuHtml,
} from '../../js/editor/menus.js';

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

test('a saved bar layout is made safe: unknown ids and repeats go, View stays', () => {
  assert.deepEqual(barLayout(null), BAR_DEFAULT);
  assert.deepEqual(barLayout('junk'), BAR_DEFAULT);
  const l = barLayout({ left: ['save', 'nope', 'save', 7], right: ['sel', 'save'] });
  assert.deepEqual(l, { left: ['save', 'm:view'], center: [], right: ['sel'] });
});

test('the catalog holds every menu, every action but Customize, and the selection', () => {
  const ids = barCatalog().map((c) => c.id);
  assert.equal(new Set(ids).size, ids.length);
  for (const m of MENUS) assert.ok(ids.includes(`m:${m.id}`));
  assert.ok(ids.includes('sel') && ids.includes('save') && ids.includes('vim'));
  assert.ok(!ids.includes('custombar'));
});

test('placing, nudging and removing bar items', () => {
  let l = barLayout(null);
  l = placeItem(l, 'save', 'center');
  assert.deepEqual(l.center, ['save']);
  l = placeItem(l, 'sel', 'center', 0);
  assert.deepEqual(l.center, ['sel', 'save']);
  assert.deepEqual(l.right, []);
  l = nudgeItem(l, 'sel', 'down');
  assert.deepEqual(l.center, ['save', 'sel']);
  l = nudgeItem(l, 'sel', 'up');
  assert.deepEqual(l.center, ['sel', 'save']);
  l = nudgeItem(l, 'save', 'right');
  assert.deepEqual(l.right, ['save']);
  l = nudgeItem(l, 'save', 'right');              // already rightmost: stays
  assert.deepEqual(findItem(l, 'save'), { zone: 'right', index: 0 });
  l = nudgeItem(l, 'm:file', 'left');             // already leftmost: stays
  assert.equal(l.left[1], 'm:file');
  l = placeItem(l, 'm:file', 'left', 4);          // later in the same zone
  assert.deepEqual(l.left, ['sidebar', 'm:pex', 'm:lua', 'm:file', 'm:view', 'm:help']);
  l = removeItem(l, 'save');
  assert.equal(findItem(l, 'save'), null);
  l = removeItem(l, 'm:view');                    // fixed
  assert.ok(findItem(l, 'm:view'));
});

test('dynamic hierarchical editor menus render nested submenus and group headers', () => {
  const spec = {
    id: 'mcu',
    label: 'MCU',
    title: 'MCU Commander',
    items: [
      { group: 'Actions' },
      { act: 'flasher', label: 'MCU Flasher…' },
      '-',
      {
        sub: 'target',
        label: 'Target',
        items: [
          { act: 'reset', label: 'Reset Target' },
          { act: 'halt', label: 'Halt CPU' },
        ],
      },
    ],
  };
  const btnHtml = dynamicMenuButtonHtml(spec);
  assert.match(btnHtml, /data-menu="mcu"/);
  assert.match(btnHtml, />MCU</);
  const menuHtml = dynamicMenuHtml(spec);
  assert.match(menuHtml, /class="mi-group"[^>]*>Actions</);
  assert.match(menuHtml, /data-act="flasher"/);
  assert.match(menuHtml, /data-sub-toggle="target"/);
  assert.match(menuHtml, /class="ed-sub-items" hidden>.*data-act="reset".*data-act="halt"/);
});
