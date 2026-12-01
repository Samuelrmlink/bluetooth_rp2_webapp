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
    { act: 'restore', label: 'Upload archive (.tar)…', icon: 'upload' },
    '-',
    { act: 'save', label: 'Save', icon: 'save', keys: 'Ctrl+S' },
    { act: 'download', label: 'Download this file', icon: 'download' },
    { act: 'tarall', label: 'Download everything (.tar)', icon: 'download' },
    '-',
    { act: 'rename', label: 'Rename / move…' },
    { act: 'delete', label: 'Delete…' },
    { act: 'reload', label: 'Reload from the device' },
  ] },
  { id: 'pex', label: 'PEX', title: 'PEX modules: the partition, build, start and stop', items: [
    { act: 'pexpart', label: 'PEX partition…' },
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
    { act: 'stage', label: 'Stage (to staged/)' },
    { act: 'commit', label: 'Commit staged or draft to lua/' },
    { act: 'revert', label: 'Revert: drop the draft or staged copy' },
  ] },
  { id: 'view', label: 'View', title: 'Split, the file list, vim keys, the build log', items: [
    { act: 'split', label: 'Split the editor', check: true, keys: 'Alt+\\' },
    { act: 'flip', label: 'Side by side ↔ one above the other', keys: 'Alt+Shift+\\' },
    { act: 'other', label: 'Move this tab to the other half', keys: 'Alt+Shift+O' },
    '-',
    { act: 'sidebar', label: 'File list', check: true, keys: 'Alt+B' },
    { act: 'vim', label: 'Vim keys', check: true },
    { act: 'buildlog', label: 'Build log', check: true },
    { act: 'svgtext', label: 'SVG as text', check: true },
  ] },
  { id: 'help', label: 'Help', title: 'Keybinds, and more to come', items: [
    { act: 'help', label: 'Keybinds', keys: 'Alt+/' },
  ] },
];

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);

// The menu buttons for the bar, and the menus themselves (parked, shown by
// the popover). icon(id) is the page's sprite <svg>.
export function menuBarHtml() {
  return MENUS.map((m) => `<button type="button" class="tool-btn ed-m" data-menu="${m.id}" aria-haspopup="menu" title="${esc(m.title)}">${esc(m.label)}</button>`).join('');
}

export function menusHtml(icon) {
  return MENUS.map((m) => {
    const rows = m.items.map((it) => {
      if (it === '-') return '<hr>';
      const lead = it.check
        ? '<span class="mi-tick" aria-hidden="true"></span>'
        : `<span class="mi-icon">${it.icon ? icon(it.icon) : ''}</span>`;
      const role = it.check ? 'menuitemcheckbox' : 'menuitem';
      const checked = it.check ? ' aria-checked="false"' : '';
      return `<button type="button" class="pane-btn ed-mi" role="${role}"${checked} data-act="${it.act}">${lead}`
        + `<span class="mi-label">${esc(it.label)}</span><span class="mi-keys dim">${esc(it.keys || '')}</span></button>`;
    }).join('');
    return `<div class="ed-menu pane-settings" data-for="${m.id}" role="menu" aria-label="${esc(m.label)}" hidden>${rows}</div>`;
  }).join('');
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
