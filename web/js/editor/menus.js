// The Editor's menus: File, PEX, Lua, View and Help, from one table of
// actions. Each action is an id (the editor runs `_act_<id>`), a label, an
// optional icon (from the page's sprite) and the key that does the same.
// A `check` action is an on/off: its row carries a tickbox, highlighted
// while on, and its label never changes.
//
// The table is also what a user-arranged toolbar would place (an action
// shown as a button rather than a menu row); nothing here knows where it
// is drawn.

export const MENUS = [
  { id: 'file', label: 'File', title: 'Files: new, upload, download, rename, delete, archives', items: [
    { act: 'new', label: 'New file…', icon: 'new' },
    { act: 'upload', label: 'Upload files…', icon: 'upload' },
    { act: 'restore', label: 'Upload archive (.tar)…', icon: 'upload', short: 'Upload .tar' },
    '-',
    { act: 'save', label: 'Save', icon: 'save', keys: 'Ctrl+S' },
    { act: 'download', label: 'Download this file', icon: 'download' },
    { act: 'export', label: 'Download / Export…', icon: 'download', short: 'Export' },
    { act: 'tarall', label: 'Download everything (.tar)', icon: 'download', short: 'Tar all' },
    '-',
    { act: 'rename', label: 'Rename / move…', short: 'Rename' },
    { act: 'delete', label: 'Delete…', short: 'Delete' },
    { act: 'reload', label: 'Reload from the device', short: 'Reload' },
  ] },
  { id: 'pex', label: 'PEX', title: 'PEX modules: the partition, build, start and stop', items: [
    { act: 'pexpart', label: 'PEX partition…', short: 'Partition' },
    '-',
    { act: 'build', label: 'Build', icon: 'build' },
    { act: 'brun', label: 'Build and run', icon: 'build' },
    '-',
    { act: 'pexstart', label: 'Start module', icon: 'run', keys: 'F5' },
    { act: 'pexstop', label: 'Stop module', icon: 'stop', keys: 'Shift+F5' },
  ] },
  { id: 'lua', label: 'Lua', title: 'Lua scripts: run, stop, stage, commit, revert', items: [
    { act: 'luarun', label: 'Run as a draft', icon: 'run', keys: 'F5' },
    { act: 'luastop', label: 'Stop the script', icon: 'stop', keys: 'Shift+F5' },
    '-',
    { act: 'stage', label: 'Stage (to staged/)', short: 'Stage' },
    { act: 'commit', label: 'Commit staged or draft to lua/', short: 'Commit' },
    { act: 'revert', label: 'Revert: drop the draft or staged copy', short: 'Revert' },
  ] },
  { id: 'view', label: 'View', title: 'Split, the file list, vim keys, the build log', items: [
    { act: 'split', label: 'Split the editor', check: true, keys: 'Alt+\\', short: 'Split' },
    { act: 'flip', label: 'Side by side ↔ one above the other', keys: 'Alt+Shift+\\', short: 'Flip' },
    { act: 'other', label: 'Move this tab to the other half', keys: 'Alt+Shift+O', short: 'Other half' },
    '-',
    { act: 'sidebar', label: 'File list', check: true, keys: 'Alt+B', icon: 'sidebar' },
    { act: 'vim', label: 'Vim keys', check: true, short: 'VIM' },
    { act: 'buildlog', label: 'Build log', check: true, short: 'Log' },
    { act: 'svgtext', label: 'SVG as text', check: true, short: 'SVG text' },
    '-',
    { act: 'custombar', label: 'Customize toolbar…' },
  ] },
  { id: 'help', label: 'Help', title: 'Keybinds, and more to come', items: [
    { act: 'help', label: 'Keybinds', keys: 'Alt+/', short: '?' },
  ] },
];

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

// The menu buttons for the bar, and the menus themselves (parked, shown by
// the popover). icon(id) is the page's sprite <svg>.
export function menuBarHtml() {
  return MENUS.map((m) => `<button type="button" class="tool-btn ed-m" data-menu="${m.id}" aria-haspopup="menu" title="${esc(m.title)}">${esc(m.label)}</button>`).join('');
}

export function renderMenuItemsHtml(items, icon) {
  return (items || []).map((it) => {
    if (it === '-') return '<hr>';
    if (it.group) return `<div class="mi-group" role="presentation">${esc(it.group)}</div>`;
    if (it.sub) {
      const open = !!it.open;
      return `<div class="ed-sub${open ? ' open' : ''}" data-sub="${esc(it.sub)}">`
        + `<button type="button" class="pane-btn ed-mi ed-sub-btn" role="menuitem" aria-haspopup="menu" aria-expanded="${open}" data-sub-toggle="${esc(it.sub)}">`
        + `<span class="mi-icon">${it.icon && icon ? icon(it.icon) : ''}</span>`
        + `<span class="mi-label">${esc(it.label)}</span>`
        + `<span class="mi-chev dim" aria-hidden="true">${open ? '▾' : '▸'}</span></button>`
        + `<div class="ed-sub-items"${open ? '' : ' hidden'}>${renderMenuItemsHtml(it.items, icon)}</div>`
        + '</div>';
    }
    const lead = it.check
      ? '<span class="mi-tick" aria-hidden="true"></span>'
      : `<span class="mi-icon">${it.icon && icon ? icon(it.icon) : ''}</span>`;
    const role = it.check ? 'menuitemcheckbox' : 'menuitem';
    const checked = it.check ? ' aria-checked="false"' : '';
    return `<button type="button" class="pane-btn ed-mi" role="${role}"${checked} data-act="${esc(it.act)}">${lead}`
      + `<span class="mi-label">${esc(it.label)}</span><span class="mi-keys dim">${esc(it.keys || '')}</span></button>`;
  }).join('');
}

export function menusHtml(icon) {
  return MENUS.map((m) => (
    `<div class="ed-menu pane-settings" data-for="${m.id}" role="menu" aria-label="${esc(m.label)}" hidden>${renderMenuItemsHtml(m.items, icon)}</div>`
  )).join('');
}

export function dynamicMenuButtonHtml(spec) {
  return `<button type="button" class="tool-btn ed-m ed-m-dyn" data-menu="${esc(spec.id)}" aria-haspopup="menu" title="${esc(spec.title || spec.label)}">${esc(spec.label)}</button>`;
}

export function dynamicMenuHtml(spec, icon) {
  return `<div class="ed-menu pane-settings" data-for="${esc(spec.id)}" role="menu" aria-label="${esc(spec.label)}" hidden>${renderMenuItemsHtml(spec.items, icon)}</div>`;
}

// One row's state: shown, enabled, ticked, and (for a row whose wording
// follows the file, as Build does) its label and title.
export function setItem(menu, act, { disabled = false, hidden = false, checked, label, title } = {}) {
  const b = menu?.querySelector(`[data-act="${act}"]`);
  if (!b) return;
  b.disabled = disabled;
  b.hidden = hidden;
  if (checked !== undefined) {
    b.setAttribute('aria-checked', String(!!checked));
    b.classList.toggle('is-on', !!checked);
  }
  if (label != null) {
    b.querySelector('.mi-label').textContent = label;
    b.setAttribute('aria-label', label);
  }
  if (title != null) b.title = title;
}

// Separators with nothing shown on one side, or two in a row, are hidden.
export function tidySeparators(menu) {
  let prevShown = false;
  let lastHr = null;
  for (const n of menu.children) {
    if (n.tagName === 'HR') {
      n.hidden = !prevShown;
      if (!n.hidden) { lastHr = n; prevShown = false; }
      continue;
    }
    if (!n.hidden) { prevShown = true; lastHr = null; }
  }
  if (lastHr) lastHr.hidden = true;
}

// The selection label's menu: what can be done with the highlighted rows.
// picked: [{ path, dir }].
export function selectionItems(picked) {
  if (!picked.length) return [];
  if (picked.length === 1) {
    const [p] = picked;
    const name = p.path.split('/').pop();
    return [
      p.dir ? { id: 'tar', label: `Download ${name}/ as .tar` } : { id: 'download', label: `Download ${name}` },
      { id: 'rename', label: 'Rename / move…' },
      { id: 'delete', label: p.dir ? 'Delete folder…' : 'Delete…', danger: true },
      { id: 'clear', label: 'Deselect' },
    ];
  }
  const folders = picked.filter((p) => p.dir).length;
  const what = folders ? selectionLabel(picked.length, folders).replace(/ selected$/, '') : String(picked.length);
  return [
    { id: 'tar-set', label: `Download ${what} as an archive (.tar)` },
    { id: 'delete-set', label: `Delete ${what}…`, danger: true },
    { id: 'clear', label: 'Clear the selection' },
  ];
}

// "2 files selected", "2 files, 1 folder selected": a folder is named as
// one, so a Delete that would take a whole folder never reads as files.
export function selectionLabel(n, folders = 0) {
  if (!n) return '';
  const files = n - folders;
  const part = (k, one, many) => `${k} ${k === 1 ? one : many}`;
  const bits = [];
  if (files) bits.push(part(files, 'file', 'files'));
  if (folders) bits.push(part(folders, 'folder', 'folders'));
  return `${bits.join(', ')} selected`;
}

// --- the bar: what is on it, and where -------------------------------------------
//
// The bar has three zones, left, center and right. Each holds an ordered list
// of item ids:
//   'm:<menu>'  a menu's button (File, PEX ...)
//   'sel'       the selection label ("2 files selected ▾")
//   '<act>'     any action above, as a button: its icon, or its short name
// The layout is a pref (`edBar`), so each person's bar is their own. The View
// menu cannot be taken off: "Customize toolbar…" lives there.

export const ZONES = ['left', 'center', 'right'];
export const ZONE_NAMES = { left: 'Left', center: 'Center', right: 'Right' };
export const BAR_DEFAULT = Object.freeze({
  left: ['sidebar', 'm:file', 'm:pex', 'm:lua', 'm:view', 'm:help'],
  center: [],
  right: ['sel'],
});
export const BAR_FIXED = new Set(['m:view']);

const ACTIONS = new Map(MENUS.flatMap((m) => m.items.filter((i) => i !== '-').map((i) => [i.act, { ...i, menu: m.id }])));

// Every item a bar can hold, in menu order: { id, kind, label, menu?, item? }.
export function barCatalog() {
  const out = [];
  for (const m of MENUS) {
    out.push({ id: `m:${m.id}`, kind: 'menu', label: `${m.label} menu`, menu: m.id });
    for (const it of m.items) {
      if (it === '-' || it.act === 'custombar') continue;
      out.push({ id: it.act, kind: 'act', label: `${m.label}: ${it.label}`, menu: m.id, item: it });
    }
  }
  out.push({ id: 'sel', kind: 'sel', label: 'Selection (n files selected ▾)' });
  return out;
}

const KNOWN = new Set(barCatalog().map((c) => c.id));

// A saved layout, made safe: unknown ids and repeats dropped, View kept. A
// layout that is not one at all is the default.
export function barLayout(pref) {
  if (!pref || typeof pref !== 'object' || !ZONES.some((z) => Array.isArray(pref[z]))) {
    return { left: [...BAR_DEFAULT.left], center: [...BAR_DEFAULT.center], right: [...BAR_DEFAULT.right] };
  }
  const seen = new Set();
  const out = {};
  for (const z of ZONES) {
    out[z] = (Array.isArray(pref[z]) ? pref[z] : []).filter((id) => {
      if (typeof id !== 'string' || !KNOWN.has(id) || seen.has(id)) return false;
      seen.add(id);
      return true;
    });
  }
  for (const id of BAR_FIXED) if (!seen.has(id)) out.left.push(id);
  return out;
}

export function sameLayout(a, b) {
  return ZONES.every((z) => a[z].length === b[z].length && a[z].every((id, i) => id === b[z][i]));
}

// Where an id is: { zone, index }, or null when it is not on the bar.
export function findItem(layout, id) {
  for (const z of ZONES) {
    const i = layout[z].indexOf(id);
    if (i >= 0) return { zone: z, index: i };
  }
  return null;
}

// Put id at zone[index] (taking it from wherever it was); index past the end
// appends. Returns a new layout.
export function placeItem(layout, id, zone, index = Infinity) {
  const out = barLayout(layout);
  const at = findItem(out, id);
  if (at) {
    out[at.zone].splice(at.index, 1);
    if (at.zone === zone && at.index < index) index--;
  }
  const list = out[zone];
  list.splice(Math.max(0, Math.min(index, list.length)), 0, id);
  return out;
}

// One step: 'up' / 'down' moves it within its zone; 'left' takes it to the
// end of the zone on the left, 'right' to the start of the zone on the
// right, so an item walks across the bar in the order it is drawn.
export function nudgeItem(layout, id, dir) {
  const at = findItem(layout, id);
  if (!at) return barLayout(layout);
  const zi = ZONES.indexOf(at.zone);
  if (dir === 'up') return placeItem(layout, id, at.zone, Math.max(0, at.index - 1));
  if (dir === 'down') return placeItem(layout, id, at.zone, at.index + 2);
  if (dir === 'left' && zi > 0) return placeItem(layout, id, ZONES[zi - 1], Infinity);
  if (dir === 'right' && zi < ZONES.length - 1) return placeItem(layout, id, ZONES[zi + 1], 0);
  return barLayout(layout);
}

export function removeItem(layout, id) {
  const out = barLayout(layout);
  if (BAR_FIXED.has(id)) return out;
  for (const z of ZONES) out[z] = out[z].filter((x) => x !== id);
  return out;
}

// What an action looks like as a bar button: its icon when it has one, its
// short name (or label) when not; the full label and key as the tooltip.
export function barButtonHtml(act, icon) {
  const it = ACTIONS.get(act);
  if (!it) return '';
  const tip = it.keys ? `${it.label} (${it.keys})` : it.label;
  const face = it.icon ? icon(it.icon) : `<span class="ed-a-text">${esc(it.short || it.label.replace(/…$/, ''))}</span>`;
  const cls = `tool-btn ed-a${it.icon ? ' ed-a-icon' : ''}${act === 'sidebar' ? ' ed-b-sidebar' : ''}`;
  const pressed = it.check ? ' aria-pressed="false"' : '';
  return `<button type="button" class="${cls}" data-bar-act="${act}"${pressed} title="${esc(tip)}" aria-label="${esc(it.label)}">${face}</button>`;
}

// A bar button's state, from the same state its menu row takes. The label is
// the tooltip (the face stays the icon or short name).
export function setBarButton(btn, { disabled = false, hidden = false, checked, label, title } = {}) {
  if (!btn) return;
  btn.disabled = disabled;
  btn.hidden = hidden;
  if (checked !== undefined) {
    btn.setAttribute('aria-pressed', String(!!checked));
    btn.classList.toggle('on', !!checked);
  }
  if (label != null) btn.setAttribute('aria-label', label);
  if (title != null || label != null) btn.title = title || label;
}

export function actionOf(act) { return ACTIONS.get(act) || null; }
