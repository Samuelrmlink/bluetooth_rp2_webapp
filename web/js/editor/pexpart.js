// The PEX partition, drawn in one editor tab (path pex://partition). It is
// not a file: every .pex shares it. Start and Stop act on the selected
// installed module by name, so the file does not have to be in the tree.
// Pack is pex.compact. Uninstall is pex.uninstall for that module: the
// file in pex/ stays, and a running copy has to be stopped and unloaded
// first. A running module stays where it is during Pack. There is no
// reserved growth gap: a replacement is written into free space before
// the old copy is dropped, so a gap kept "for growth" is the space that
// replacement needs.

import { bytes } from './filemenu.js';

export const PEX_PART = 'pex://partition';
export const SECTOR = 4096;
export const INDEX_SECTORS = 2;

/** The picture pex.installed draws: one cell per sector, modules by offset. */
export function partitionModel(info) {
  const size = Number(info?.size) || 0;
  const sectors = Math.floor(size / SECTOR);
  const indexSectors = Math.min(INDEX_SECTORS, sectors);
  const indexBytes = indexSectors * SECTOR;
  const free = Number(info?.free) || 0;
  const largest = Number(info?.largest) || 0;
  const data = Math.max(0, size - indexBytes);
  const modules = (info?.modules || []).map((m) => {
    const start = Math.floor(Number(m.offset) / SECTOR);
    const count = Math.max(0, Math.ceil(Number(m.size) / SECTOR));
    return { ...m, start, count };
  }).sort((a, b) => a.start - b.start || String(a.name).localeCompare(String(b.name)));
  const cells = [];
  for (let s = 0; s < sectors; s++) {
    if (s < indexSectors) { cells.push({ kind: 'index', sector: s }); continue; }
    const mod = modules.find((m) => s >= m.start && s < m.start + m.count);
    cells.push(mod ? { kind: 'module', sector: s, name: mod.name } : { kind: 'free', sector: s });
  }
  return {
    mounted: info?.mounted !== false && !!info,
    size, sectors, indexBytes, used: Math.max(0, data - free), free, largest,
    fragmented: free > largest,
    rwArea: Number(info?.rw_area) || 0,
    rwRoom: Number(info?.rw_room) || 0,
    seq: info?.seq,
    moves: Number(info?.moves) || 0,
    modules, cells,
  };
}

/** A failed refresh must not wipe a partition the tab is already showing.
 *  `pex.installed` is allowed to fail (older firmware, a timed-out call) and
 *  that used to replace the picture with "Asking the device…". */
export function mergePartition(prev, inst) {
  if (inst && Array.isArray(inst.modules)) return inst;
  return prev ?? null;
}

/** Which header buttons apply to the selected installed module. `state` is
 *  the live pex.list state. Start is refused only while it is running.
 *  Stop stays available for anything still resident, including a stopped copy. */
export function partitionActions(mod, state) {
  if (!mod) return { start: false, stop: false, remove: false, state: '' };
  const live = state || (mod.loaded ? 'loaded' : '');
  const resident = live === 'running' || live === 'loaded' || live === 'stopped'
    || live === 'exited' || live === 'faulted';
  return { start: live !== 'running', stop: resident, remove: true, state: live };
}

/** The modules in RAM now (pex.list), installed or not: a module loaded
 *  from its file in pex/ never reaches the partition, so the partition map
 *  alone missed it. `where` is how it runs: in place from flash (xip) or
 *  copied into the RAM pool. */
export function loadedRows(list, installed = new Set()) {
  const mods = Array.isArray(list?.modules) ? list.modules : [];
  return mods
    .filter((m) => m && m.name && !String(m.name).includes('#'))
    .map((m) => ({
      name: String(m.name),
      state: m.state || '',
      version: m.version || '',
      where: m.xip === true ? 'flash (in place)' : m.xip === false ? 'RAM pool' : '',
      code: Number(m.code) || 0,
      rw: Number(m.rw) || 0,
      installed: installed.has(String(m.name)),
    }))
    .sort((a, b) => a.name.localeCompare(b.name));
}

/** The RAM pool line, from pex.list.pool; '' when the firmware has none. */
export function poolLine(pool) {
  if (!pool || !Number(pool.size)) return '';
  const free = Number(pool.free) || 0;
  const largest = Number(pool.largest) || 0;
  return `RAM pool ${bytes(Number(pool.size))} · free ${bytes(free)} · largest block ${bytes(largest)}`
    + (pool.static === false ? ' · allocated at boot' : '');
}

function el(tag, cls, text) {
  const n = document.createElement(tag);
  if (cls) n.className = cls;
  if (text != null) n.textContent = text;
  return n;
}

export class PexPartition {
  constructor(surface, { onPack, onUpload, onSelect, onRemove, onStart, onStop, onToggle } = {}) {
    this.el = document.createElement('div');
    this.el.className = 'ed-pexpart';
    this.el.hidden = true;
    surface.appendChild(this.el);
    this.onPack = onPack || (() => {});
    this.onUpload = onUpload || null;
    this.onSelect = onSelect || (() => {});
    this.onRemove = onRemove || (() => {});
    this.onStart = onStart || (() => {});
    this.onStop = onStop || (() => {});
    this.onToggle = onToggle || null;
    this._selected = null;
    this._fileIn = document.createElement('input');
    this._fileIn.type = 'file';
    this._fileIn.accept = '.pex';
    this._fileIn.className = 'ed-px-file';
    this._fileIn.hidden = true;
    this._fileIn.addEventListener('change', () => {
      const f = this._fileIn.files?.[0];
      this._fileIn.value = '';
      if (f && this.onUpload) this.onUpload(f);
    });
    surface.appendChild(this._fileIn);
    this.el.addEventListener('click', (e) => {
      const act = (cls, fn) => {
        const btn = e.target.closest(cls);
        if (!btn) return false;
        if (!btn.disabled && btn.dataset.pex) fn(btn.dataset.pex);
        return true;
      };
      if (act('.ed-px-start', (name) => this.onStart(name))) return;
      if (act('.ed-px-stop', (name) => this.onStop(name))) return;
      if (e.target.closest('.ed-px-upload')) { this._fileIn.click(); return; }
      if (e.target.closest('.ed-px-pack')) { this.onPack(); return; }
      if (act('.ed-px-remove', (name) => this.onRemove(name))) return;
      const row = e.target.closest('[data-pex]');
      if (row?.dataset.pex) this.onSelect(row.dataset.pex);
    });
    this.el.addEventListener('focusin', (e) => {
      const row = e.target?.closest?.('tr[data-pex]');
      if (row?.dataset.pex && row.dataset.pex !== this._selected) {
        this.onSelect(row.dataset.pex);
      }
    });
    this.el.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      const row = e.target?.closest?.('tr[data-pex]');
      if (!row?.dataset.pex) return;
      if (e.code === 'Space' || e.code === 'Enter' || e.code === 'NumpadEnter') {
        e.preventDefault();
        e.stopPropagation();
        if (this.onToggle) this.onToggle(row.dataset.pex);
        else this.onSelect(row.dataset.pex);
      }
    });
  }

  get shown() { return !this.el.hidden; }

  hide() { this.el.hidden = true; }

  focusDefault() {
    if (this.el.hidden) return false;
    const target = this.el.querySelector('tr[data-pex].is-sel')
      || this.el.querySelector('tr[data-pex]')
      || this.el.querySelector('.ed-px-head button:not(:disabled):not([hidden])');
    target?.focus?.({ preventScroll: true });
    return !!target;
  }

  // list: pex.list (the modules in RAM and the pool), shown under the map.
  show(info, { selected = null, states = null, list = null } = {}) {
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    let snap = null;
    if (ae && this.el.contains(ae)) {
      const row = ae.closest?.('tr[data-pex]');
      if (row?.dataset.pex) {
        snap = { kind: 'row', name: row.dataset.pex, loaded: !!row.closest('.ed-px-loaded') };
      } else if (ae.tagName === 'BUTTON') {
        const cls = ['ed-px-start', 'ed-px-stop', 'ed-px-remove', 'ed-px-upload', 'ed-px-pack'].find((c) => ae.classList.contains(c));
        if (cls) snap = { kind: 'btn', cls };
      }
    }
    this._selected = selected;
    this.el.hidden = false;
    this.el.replaceChildren(...this._nodes(info, selected, states || {}), ...this._loaded(info, list, selected));
    if (snap) {
      let next = null;
      if (snap.kind === 'row') {
        const sel = `[data-pex="${typeof CSS !== 'undefined' && CSS.escape ? CSS.escape(snap.name) : snap.name}"]`;
        next = this.el.querySelector(`${snap.loaded ? 'table.ed-px-loaded' : 'table.ed-px-table:not(.ed-px-loaded)'} tr${sel}`)
          || this.el.querySelector(`tr${sel}`)
          || this.el.querySelector('tr[data-pex]');
      } else if (snap.kind === 'btn') {
        const same = this.el.querySelector(`.${snap.cls}`);
        next = same && !same.disabled && !same.hidden ? same
          : this.el.querySelector('.ed-px-head button:not(:disabled):not([hidden])')
            || this.el.querySelector('tr[data-pex]');
      }
      next?.focus?.({ preventScroll: true });
    }
  }

  _loaded(info, list, selected) {
    if (!list) return [];
    const installed = new Set((info?.modules || []).map((x) => x.name));
    const rows = loadedRows(list, installed);
    const out = [el('h4', 'ed-px-h', 'Loaded')];
    const pool = poolLine(list.pool);
    if (pool) out.push(el('div', 'ed-px-note dim ed-px-pool', pool));
    if (!rows.length) {
      out.push(el('div', 'ed-px-note dim', 'No module is loaded. Start one from its file in pex/ or from the partition above.'));
      return out;
    }
    const table = el('table', 'ed-px-table ed-px-loaded');
    const thead = document.createElement('thead');
    const hr = document.createElement('tr');
    for (const h of ['Name', 'State', 'Version', 'Runs from', 'Code', 'RW', 'Installed']) hr.appendChild(el('th', '', h));
    thead.appendChild(hr);
    const tbody = document.createElement('tbody');
    for (const r of rows) {
      const tr = document.createElement('tr');
      tr.dataset.pex = r.name;
      tr.tabIndex = 0;
      tr.setAttribute('aria-selected', String(r.name === selected));
      if (r.name === selected) tr.classList.add('is-sel');
      for (const v of [r.name, r.state || '—', r.version || '—', r.where || '—', bytes(r.code), bytes(r.rw), r.installed ? 'yes' : 'no']) {
        tr.appendChild(el('td', '', String(v)));
      }
      tbody.appendChild(tr);
    }
    table.append(thead, tbody);
    out.push(table);
    return out;
  }

  _nodes(info, selected, states) {
    if (!info) {
      return [el('div', 'ed-px-note dim', 'Asking the device for the PEX partition…')];
    }
    const m = partitionModel(info);
    const head = el('div', 'ed-px-head');
    // The selection may be installed, or only loaded (from its file): Start
    // and Stop act on either; Uninstall only on an installed one.
    const inst = m.modules.find((x) => x.name === selected);
    const mod = inst || (selected && states[selected] ? { name: selected, loaded: true } : null);
    const act = partitionActions(mod, mod ? states[mod.name] : '');
    if (!inst) act.remove = false;
    head.append(
      el('div', 'ed-px-sum',
        `${bytes(m.size)} partition · index ${bytes(m.indexBytes)} · used ${bytes(m.used)} · free ${bytes(m.free)} · largest run ${bytes(m.largest)} · RW area ${bytes(m.rwArea)} · RW room ${bytes(m.rwRoom)}`),
      el('button', 'pane-btn ed-px-start', 'Start'),
      el('button', 'pane-btn ed-px-stop', 'Stop'),
      el('button', 'pane-btn ed-px-remove', 'Uninstall'),
      el('button', 'pane-btn ed-px-upload', 'Upload .pex'),
      el('button', 'pane-btn ed-px-pack', 'Pack'),
    );
    const bind = (cls, on, title) => {
      const btn = head.querySelector(cls);
      btn.type = 'button';
      btn.disabled = !on;
      if (mod && on) btn.dataset.pex = mod.name;
      btn.title = title;
    };
    bind('.ed-px-start', act.start, mod
      ? (act.state === 'running' ? `${mod.name} is already running.` : `Start ${mod.name}${inst ? ' (loading it from the partition if it is not loaded)' : ''}.`)
      : 'Select a module in a table.');
    bind('.ed-px-stop', act.stop, mod
      ? `Stop and unload ${mod.name}.`
      : 'Select a module in a table.');
    bind('.ed-px-remove', act.remove, inst
      ? `Remove ${inst.name} from the partition. The file in pex/ stays. A running copy has to be stopped and unloaded first.`
      : mod ? `${mod.name} is not installed in the partition.` : 'Select an installed module in the table.');
    const upBtn = head.querySelector('.ed-px-upload');
    upBtn.type = 'button';
    upBtn.hidden = !this.onUpload;
    upBtn.title = 'Stream a .pex file directly into the PEX partition without using LittleFS.';
    head.querySelector('.ed-px-pack').type = 'button';
    head.querySelector('.ed-px-pack').title = 'Slide installed files together. A running module stays where it is.';
    const noteText = m.fragmented
      ? `Free space is in more than one piece: ${bytes(m.free)} free, largest run ${bytes(m.largest)}. Pack slides the files together. A running module stays where it is.`
      : m.free === 0
      ? 'No free space. Pack can only gather a gap a running module left behind. A replacement is written into free space before the old copy is dropped, so installing a larger file needs a free run while the old copy is still there.'
      : 'Pack slides installed files together and leaves the free space as one run. A running module stays where it is. A replacement is written into that free space before the old copy is dropped, so a gap kept for growth would be the space the replacement needs.';
    const note = el('div', 'ed-px-note dim', noteText);
    const map = el('div', 'ed-px-map');
    map.setAttribute('role', 'img');
    map.setAttribute('aria-label', 'PEX partition, one cell per 4 KB sector');
    for (const c of m.cells) {
      const cell = el('span', `ed-px-cell is-${c.kind === 'module' ? 'mod' : c.kind}`);
      if (c.kind === 'module') {
        cell.dataset.pex = c.name;
        if (c.name === selected) cell.classList.add('is-sel');
      }
      cell.title = c.kind === 'index' ? `sector ${c.sector}: index`
        : c.kind === 'free' ? `sector ${c.sector}: free`
        : `sector ${c.sector}: ${c.name}`;
      map.appendChild(cell);
    }
    const legend = el('div', 'ed-px-legend dim');
    for (const [cls, label] of [['is-index', 'index'], ['is-mod', 'installed'], ['is-free', 'free'], ['is-sel', 'selected']]) {
      const item = el('span');
      item.append(el('span', `ed-px-swatch ed-px-cell ${cls}`), document.createTextNode(label));
      legend.appendChild(item);
    }
    const table = el('table', 'ed-px-table');
    const thead = document.createElement('thead');
    const hr = document.createElement('tr');
    for (const h of ['Name', 'State', 'Version', 'Offset', 'Size', 'Code', 'RW', 'Signed', 'XIP']) {
      hr.appendChild(el('th', '', h));
    }
    thead.appendChild(hr);
    const tbody = document.createElement('tbody');
    for (const rowMod of m.modules) {
      const tr = document.createElement('tr');
      tr.dataset.pex = rowMod.name;
      tr.tabIndex = 0;
      tr.setAttribute('aria-selected', String(rowMod.name === selected));
      if (rowMod.name === selected) tr.classList.add('is-sel');
      const rowAct = partitionActions(rowMod, states[rowMod.name]);
      for (const v of [rowMod.name, rowAct.state || '—', rowMod.version, bytes(rowMod.offset), bytes(rowMod.size), bytes(rowMod.code), bytes(rowMod.rw),
        rowMod.signed ? 'yes' : 'no', rowMod.xip_ready ? 'yes' : 'no']) {
        tr.appendChild(el('td', '', String(v ?? '')));
      }
      tbody.appendChild(tr);
    }
    table.append(thead, tbody);
    const detail = el('div', 'ed-px-detail');
    if (!selected) detail.textContent = 'Select an installed module. Start and Stop run it from the partition, with no file in the list. Uninstall removes that copy. The file in pex/, if there is one, stays.';
    else if (!inst) {
      detail.textContent = mod
        ? `${selected} is loaded (${states[selected]}) from its file, not from the partition. Start and Stop act on it; install it from the file's menu to keep a copy here.`
        : `${selected} is not in the partition. Install it from the file's menu. The copy in pex/ stays either way.`;
    } else {
      detail.textContent = `${mod.name} ${mod.version} · ${mod.model} · offset ${bytes(mod.offset)} · ${bytes(mod.size)} · code ${bytes(mod.code)} · RW ${bytes(mod.rw)} · ${mod.signed ? 'signed' : 'unsigned'} · ${act.state || 'not loaded'} · ${mod.xip_ready ? 'runs from flash' : 'loads into RAM'}. Start and Stop use this installed copy.`;
    }
    const meta = el('div', 'ed-px-note dim', `index #${m.seq ?? '—'} · ${m.moves} move${m.moves === 1 ? '' : 's'}`);
    return [head, note, map, legend, table, detail, meta];
  }
}
