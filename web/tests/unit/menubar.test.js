import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import zlib from 'node:zlib';
import { ZONES, renderMenuItemsHtml, tidySeparators, normalizeLayout } from '../../js/controls/menubar.js';
import { buildCatalog, placeItem, nudgeItem, removeItem, findItem } from '../../js/controls/barcustom.js';

test('menubar.js stays within strict 5.5 KiB unminified gzipped boot budget', () => {
  const src = fs.readFileSync(new URL('../../js/controls/menubar.js', import.meta.url));
  const gz = zlib.gzipSync(src, { level: 9 }).length;
  assert.ok(gz <= 5632, `menubar.js gz=${gz} B exceeds 5632 B (5.5 KiB) budget`);
});

test('renderMenuItemsHtml renders actions, check, radio, groups, danger, keepOpen, and submenus', () => {
  const html = renderMenuItemsHtml([
    { act: 'live', label: 'Follow Live', check: true, checked: true, keys: 'L' },
    { group: 'Rates' },
    { act: 'rate-10', label: '10 SPS', radio: 'rate', checked: true, keepOpen: true },
    { act: 'rate-50', label: '50 SPS', radio: 'rate', checked: false },
    '-',
    { sub: 'ch', label: 'Channels', items: [
      { act: 'ch-v', label: 'VBUS', check: true, keepOpen: true },
      { act: 'ch-wh', label: 'Energy (Wh)', check: true, disabled: true },
    ] },
    { act: 'restart', label: 'Restart Recording…', danger: true },
  ]);
  assert.match(html, /role="menuitemcheckbox" aria-checked="true" data-act="live"/);
  assert.match(html, /class="mi-group"[^>]*>Rates</);
  assert.match(html, /role="menuitemradio" aria-checked="true" data-act="rate-10" data-keep-open="1"/);
  assert.match(html, /data-sub-toggle="ch"/);
  assert.match(html, /data-act="ch-wh"[^>]*disabled/);
  assert.match(html, /mi-danger[^>]*data-act="restart"/);
});

test('buildCatalog, normalizeLayout, placeItem, nudgeItem, removeItem enforce fixed items', () => {
  const menus = [
    { id: 'file', label: 'File', items: [{ act: 'open', label: 'Open' }] },
    { id: 'view', label: 'View', items: [{ act: 'live', label: 'Follow Live', check: true }, { act: 'custombar', label: 'Customize toolbar…' }] },
  ];
  const cat = buildCatalog(menus, [{ id: 'status', label: 'Status' }]);
  const known = new Set(cat.map((c) => c.id));
  assert.ok(known.has('m:file') && known.has('m:view') && known.has('live') && known.has('status'));
  assert.ok(!known.has('custombar'));

  const def = { left: ['m:file', 'm:view'], center: [], right: ['status'] };
  const safe = normalizeLayout({ left: ['bogus', 'm:file'], right: ['status'] }, def, known, ['m:view']);
  assert.deepEqual(safe, { left: ['m:file', 'm:view'], center: [], right: ['status'] });

  const ctx = { defaultLayout: def, known, fixed: ['m:view'] };
  let l = placeItem(safe, 'live', 'center', 0, ctx);
  assert.deepEqual(l.center, ['live']);
  l = nudgeItem(l, 'live', 'right', ctx);
  assert.deepEqual(l.right, ['live', 'status']);
  l = removeItem(l, 'm:view', ['m:view']);
  assert.ok(findItem(l, 'm:view'));
  l = removeItem(l, 'live', ['m:view']);
  assert.equal(findItem(l, 'live'), null);
  assert.deepEqual(ZONES, ['left', 'center', 'right']);
});

test('tidySeparators collapses leading, trailing, and duplicate separators', () => {
  const mk = (tag, hidden = false) => ({ tagName: tag, hidden, classList: { contains: () => false }, children: [] });
  const hrs = [mk('HR'), mk('BUTTON'), mk('HR'), mk('HR'), mk('BUTTON', true), mk('HR')];
  tidySeparators({ children: hrs });
  assert.equal(hrs[0].hidden, true);
  assert.equal(hrs[2].hidden, true);
  assert.equal(hrs[3].hidden, true);
  assert.equal(hrs[5].hidden, true);
});
