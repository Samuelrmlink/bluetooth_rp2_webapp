// Shared Virtualized 16-Column USB-PD Sniffer, Decoder & FUSB302B Registers Window (`usb_meter.pd`).
//
// Conforms to the BTGW PEX UI Standard (`docs/PEX_UI_STANDARDS.md`):
// - Boot-loaded MenuBar (`File`, `Data`, `View`, `Logging`, `Device`) + compact right-side event count.
// - Standard Data Grid header contract: resizable columns (drag + dblclick reset + Shift+H/L),
//   drag-to-reorder columns with drop-before/drop-after indicators, hide/show columns via
//   `View -> Columns`, and tap/click column titlebar sorting (asc -> desc -> default).

import { mergeEvents, pdKindStr, pdEventLabel, pdEventClass } from '../events.js';
import { decodePd, sopName } from '../pd-decode.js';
import { PD_COLUMNS, EMPTY_PD_FILTER, rowMatches, sortPdRows, pdColumns, widthOf, clampWidth } from '../events-columns.js';
import { formatExport, exportFilename, downloadText, pickRows } from '../pd-export.js';
import { importPdCsv, importedCells } from '../pd-import.js';
import { PdRing } from '../ring.js';
import { RegsPanel } from '../regs.js';
import { Dialog, openCellMenu, copyWithToast, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';
import { MenuBar } from '../../../../../../../web/js/controls/menubar.js';
import { buildMetersSubmenuItems } from './meter-menus.js';

const FULL_PAINT = 80;
const OVERSCAN = 8;
const ROW_H = 22;
const DECODE_CAP = 8192;
const DRAG_PX = 6;
const PD_PREF_KEY = 'btgw.usbMeter.pdPrefs';
let instanceSeq = 0;

function loadPdPrefs() {
  const def = { filter: { ...EMPTY_PD_FILTER }, follow: true };
  try {
    if (typeof localStorage === 'undefined') return def;
    const raw = JSON.parse(localStorage.getItem(PD_PREF_KEY) || 'null');
    if (!raw || typeof raw !== 'object') return def;
    const f = raw.filter && typeof raw.filter === 'object' ? raw.filter : {};
    return {
      follow: raw.follow !== undefined ? !!raw.follow : true,
      filter: {
        only: !!f.only,
        msg: f.msg !== undefined ? !!f.msg : true,
        event: f.event !== undefined ? !!f.event : true,
        usb: f.usb !== undefined ? !!f.usb : true,
        sop: typeof f.sop === 'string' ? f.sop : '',
        message: typeof f.message === 'string' ? f.message : '',
        q: typeof f.q === 'string' ? f.q : '',
      },
    };
  } catch {
    return def;
  }
}

function savePdPrefs(prefs) {
  try {
    if (typeof localStorage !== 'undefined') {
      localStorage.setItem(PD_PREF_KEY, JSON.stringify(prefs));
    }
  } catch {}
}

const decodeCache = new Map();
function cachedDecode(e) {
  const key = `${e.kind}|${e.sop}|${e.dataHex || ''}`;
  let hit = decodeCache.get(key);
  if (hit) return hit;
  hit = decodePd(e);
  if (decodeCache.size >= DECODE_CAP) decodeCache.clear();
  decodeCache.set(key, hit);
  return hit;
}

export function rowWindow(count, scrollTop, viewHeight, rowHeight = ROW_H, fullAt = FULL_PAINT, overscan = OVERSCAN) {
  const n = Math.max(0, count | 0);
  if (n <= fullAt) return { start: 0, end: n };
  const rowH = rowHeight > 0 ? rowHeight : ROW_H;
  const view = viewHeight > 0 ? viewHeight : rowH;
  const top = Math.max(0, scrollTop || 0);
  const start = Math.max(0, Math.floor(top / rowH) - overscan);
  let end = Math.min(n, Math.ceil((top + view) / rowH) + overscan);
  if (end < start) end = start;
  return { start, end };
}

function usbSummary(e) {
  return e.connect
    ? `CONNECT BUS=${e.bus} ADDR=${e.addr} MODEL=${e.model || '-'} SERIAL=${e.serial || '-'}`
    : 'DISCONNECT';
}

function buildRowObject(m, src, captureT0Us) {
  if (m.isUsb) {
    const e = src.usbRing.get(m.idx);
    const tSec = captureT0Us ? ((e.tUs - captureT0Us) * 1e-6).toFixed(3) : (e.tUs * 1e-6).toFixed(3);
    const sum = usbSummary(e);
    const cells = {
      t: tSec, kind: 'USB_EVENT', sop: '', message: e.connect ? 'Attach' : 'Detach',
      summary: sum, len: '', rev: '', msgid: '', prole: '', drole: '', extended: '',
      ndo: '', sop_n: '', dev_ms: '', t_us: String(Math.round(e.tUs)), data: sum,
    };
    return {
      id: `u:${m.idx}`, isUsb: true, idx: m.idx, tUs: e.tUs, kindClass: 'usb', rowClass: 'pd-attach',
      cells, search: `${cells.kind} ${cells.message} ${cells.summary}`,
    };
  }
  const e = src.pdRing.get(m.idx);
  const dec = e.kind === 'msg' ? cachedDecode(e) : null;
  let cells;
  if (e.fields) {
    cells = importedCells(e, dec);
  } else {
    const tSec = captureT0Us ? ((e.tUs - captureT0Us) * 1e-6).toFixed(3) : (e.tUs * 1e-6).toFixed(3);
    const evLabel = e.kind !== 'msg' ? pdEventLabel(e) : '';
    cells = {
      t: tSec,
      kind: pdKindStr(e.kind),
      sop: dec ? dec.sop : (e.kind === 'msg' ? sopName(e.sop) : ''),
      message: dec ? dec.message : evLabel,
      summary: dec ? dec.summary : '',
      len: e.kind === 'msg' ? String(e.dataLen) : '',
      rev: dec ? dec.rev : '',
      msgid: dec ? dec.msgid : '',
      prole: dec ? dec.prole : '',
      drole: dec ? dec.drole : '',
      extended: dec ? dec.extended : '',
      ndo: dec ? dec.ndo : '',
      sop_n: e.kind === 'msg' ? String(e.sop) : '',
      dev_ms: e.devMs ? String(e.devMs) : '',
      t_us: String(Math.round(e.tUs)),
      data: e.dataHex || evLabel,
    };
  }
  const kindClass = e.kind === 'msg' ? 'msg' : (e.kind === 'usb' ? 'usb' : 'event');
  return {
    id: `p:${m.idx}`, isUsb: false, idx: m.idx, tUs: e.tUs,
    kindClass, rowClass: pdEventClass(e), cells,
    search: `${cells.kind} ${cells.sop} ${cells.message} ${cells.summary} ${cells.prole} ${cells.data}`,
  };
}

function buildColumnsMenuItems() {
  const items = [];
  const groups = new Map();
  for (const c of PD_COLUMNS) {
    if (!groups.has(c.group)) groups.set(c.group, []);
    groups.get(c.group).push(c);
  }
  for (const [g, cols] of groups) {
    items.push({ group: g });
    for (const c of cols) {
      items.push({ act: `col:${c.key}`, label: c.label, check: true, keepOpen: true });
    }
  }
  items.push('-', { act: 'col-reset', label: 'Reset Columns' });
  return items;
}

export class UsbMeterPdWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._uid = ++instanceSeq;
    this._visible = false;
    this._dirty = true;
    const savedPrefs = loadPdPrefs();
    this._follow = savedPrefs.follow;
    this._filter = savedPrefs.filter;
    this._marks = new Set();
    this._allRows = [];
    this._visRows = [];
    this._cursor = { row: -1, col: 0 };
    this._autoBacklogSessions = new Set();

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-pd-bar-host"></div>
        <input type="file" class="um-pd-imp-in" hidden accept=".csv,text/csv">
        <div class="um-pd-wrap" tabindex="0" aria-label="USB-PD events list">
          <table class="um-pd-table">
            <thead></thead>
            <tbody></tbody>
          </table>
        </div>
        <div class="pane-settings s-menu um-pd-menu" hidden></div>
        <div class="pane-settings um-pd-regs-pop" hidden></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._barHost = q('.um-pd-bar-host');
    this._impIn = q('.um-pd-imp-in');
    this._wrap = q('.um-pd-wrap');
    this._table = q('.um-pd-table');
    this._thead = q('thead');
    this._tbody = q('tbody');
    this._menuEl = q('.um-pd-menu');
    this._regsPopEl = q('.um-pd-regs-pop');

    this._countEl = document.createElement('span');
    this._countEl.className = 'um-pd-count um-pd-count-slot dim';
    this._countEl.textContent = '0 events';

    this._regsPanel = new RegsPanel(this._regsPopEl, {
      onRead: () => {
        const src = this.store.getSource();
        if (!src || src.kind !== 'meter') throw new Error('No live meter selected');
        return this.store.control(src.devId, 'read_regs');
      },
    });

    this._buildMenuBar();
    this._buildDialogs();
    this._wireEvents();

    this._unsubStore = store.subscribe((reason) => {
      if (reason === 'samples' || reason === 'view-window') return;
      this._dirty = true;
      if (reason === 'pd' || reason === 'event-selection' || reason === 'backlog' || reason === 'gap' || reason === 'resume' || reason === 'highres') return;
      this._rebuildMetersSubmenu();
      this.menuBar?.sync();
      if (this._visible) this._syncLease();
    });
    this._unsubCols = pdColumns.subscribe(() => {
      this._buildHeader();
      this._dirty = true;
      this.menuBar?.sync();
    });
    this._buildHeader();
    this._rebuildMetersSubmenu();
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.PD, () => (
      this._wrap?.hasAttribute?.('data-nav-active')
        ? [
          { keys: 'H/J/K/L', label: 'cell' },
          { keys: 'Shift+H/L', label: 'col width' },
          { keys: 'Enter', label: 'cell menu' },
          { keys: 'm', label: 'mark' },
          { keys: '/', label: 'filter' },
          { keys: 'c', label: 'columns' },
          { keys: 'e', label: 'export' },
          { keys: 'Esc', label: 'leave table' },
        ]
        : [
          { keys: 'Alt+U / F10', label: 'menu bar' },
          { keys: 'H/J/K/L', label: 'controls' },
          { keys: 'Space', label: 'enter table / press' },
          { keys: '/', label: 'filter' },
          { keys: 'c', label: 'columns' },
          { keys: 'e', label: 'export' },
        ]
    )) || null;
  }

  _buildMenuBar() {
    const menus = [
      {
        id: 'file',
        label: 'File',
        title: 'Import and export USB-PD captures',
        items: [
          { act: 'import', label: 'Import PD CSV…', icon: 'upload', short: 'Import' },
          { act: 'export', label: 'Export (CSV / TSV / JSON)…', icon: 'download', keys: 'E', short: 'Export' },
        ],
      },
      {
        id: 'data',
        label: 'Data',
        title: 'Select active meter or offline capture',
        items: [
          { sub: 'meters', label: 'Meter / Capture', open: false, items: [] },
        ],
      },
      {
        id: 'view',
        label: 'View',
        title: 'Follow live, filter, columns, sorting, and toolbar',
        items: [
          { act: 'follow', label: 'Follow Live', check: true, keepOpen: true, short: 'Follow' },
          '-',
          {
            sub: 'filter',
            label: 'Filter',
            open: false,
            items: [
              { act: 'filter-only', label: 'Show Only Matching', check: true, keepOpen: true },
              '-',
              { act: 'filter-msg', label: 'PD Messages', check: true, keepOpen: true },
              { act: 'filter-event', label: 'PD Events', check: true, keepOpen: true },
              { act: 'filter-usb', label: 'USB Events', check: true, keepOpen: true },
              '-',
              { act: 'open-filter-dlg', label: 'Search Criteria (SOP / Msg / Text)…', keys: '/' },
              { act: 'filter-clear', label: 'Clear Filter' },
            ],
          },
          {
            sub: 'columns',
            label: 'Columns',
            open: false,
            items: buildColumnsMenuItems(),
          },
          '-',
          { act: 'sort-clear', label: 'Reset Sort Order' },
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
      {
        id: 'logging',
        label: 'Logging',
        title: 'PD backlog and log manager',
        items: [
          { act: 'backlog', label: 'Fetch PD Backlog from SD/Ring', short: 'Backlog' },
          '-',
          { act: 'open-log', label: 'Manage Logs & Browser Cache…', short: 'Logs' },
        ],
      },
      {
        id: 'device',
        label: 'Device',
        title: 'Meter PHY diagnostics and registers',
        items: [
          { act: 'open-regs', label: 'FUSB302B PHY Registers…', short: 'PHY Regs' },
        ],
      },
    ];

    const opts = {
      id: 'usb_meter.pd',
      menus,
      slots: { count: this._countEl },
      slotMeta: [{ id: 'count', label: 'Event counter', face: '0 events' }],
      defaultLayout: {
        left: ['m:file', 'm:data', 'm:view', 'm:logging', 'm:device'],
        center: [],
        right: ['count'],
      },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._actionStates(),
      onOpenMenu: (which) => { if (which === 'data') this._rebuildMetersSubmenu(); },
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.appendChild(this.menuBar.el);
  }

  _rebuildMetersSubmenu() {
    this.menuBar?.setSubmenuItems('data', 'meters', buildMetersSubmenuItems(this.store, this.store.getSource()));
  }

  _hasActiveFilter() {
    const f = this._filter;
    return !!(f.only || !f.msg || !f.event || !f.usb || f.sop || f.message || f.q);
  }

  _actionStates() {
    const s = new Map();
    const cur = this.store.getSource();
    const isMeter = !!(cur && cur.kind === 'meter');
    const hasPd = !!(isMeter && cur.desc?.caps?.pd);
    const hasRegs = !!(isMeter && cur.desc?.caps?.regs);

    for (const src of this.store.allSources()) {
      s.set(`src:${src.id}`, { checked: cur?.id === src.id });
    }

    s.set('follow', { checked: !!this._follow });
    s.set('filter-only', { checked: !!this._filter.only });
    s.set('filter-msg', { checked: !!this._filter.msg });
    s.set('filter-event', { checked: !!this._filter.event });
    s.set('filter-usb', { checked: !!this._filter.usb });
    s.set('filter-clear', { disabled: !this._hasActiveFilter() });

    const hidden = new Set(pdColumns.state.hidden);
    const visCount = PD_COLUMNS.length - hidden.size;
    for (const c of PD_COLUMNS) {
      const shown = !hidden.has(c.key);
      s.set(`col:${c.key}`, { checked: shown, disabled: shown && visCount <= 1 });
    }

    const activeSort = pdColumns.state.sort;
    s.set('sort-clear', {
      disabled: !activeSort,
      label: activeSort ? `Reset Sort Order (${activeSort.key} ${activeSort.dir === 'desc' ? '▾' : '▴'})` : 'Reset Sort Order',
    });

    s.set('backlog', { disabled: !hasPd });
    s.set('open-regs', { disabled: !hasRegs });
    return s;
  }

  async _onMenuAction(act) {
    if (act === 'import') { this._impIn.click(); return; }
    if (act === 'export') { this._expDlg?.toggle(); return; }
    if (act.startsWith('src:')) {
      const id = act.slice(4);
      if (id !== 'none') {
        this.store.selectSource(id);
        this._syncLease();
        this._dirty = true;
      }
      return;
    }
    if (act === 'follow') {
      this._follow = !this._follow;
      this._savePrefs();
      this.menuBar?.sync();
      return;
    }
    if (act === 'filter-only') {
      this._filter = { ...this._filter, only: !this._filter.only };
      this._savePrefs();
      this._syncFilterDialogInputs();
      this._dirty = true;
      this.menuBar?.sync();
      return;
    }
    if (act === 'filter-msg' || act === 'filter-event' || act === 'filter-usb') {
      const k = act.slice(7);
      const next = { ...this._filter, [k]: !this._filter[k] };
      if (!next.msg || !next.event || !next.usb) next.only = true;
      this._filter = next;
      this._savePrefs();
      this._syncFilterDialogInputs();
      this._dirty = true;
      this.menuBar?.sync();
      return;
    }
    if (act === 'open-filter-dlg') { this._filterDlg?.toggle(); return; }
    if (act === 'filter-clear') {
      this._filter = { ...EMPTY_PD_FILTER };
      this._savePrefs();
      this._syncFilterDialogInputs();
      this._dirty = true;
      this.menuBar?.sync();
      return;
    }
    if (act.startsWith('col:')) {
      const key = act.slice(4);
      const isHidden = pdColumns.state.hidden.includes(key);
      pdColumns.hide(key, !isHidden);
      return;
    }
    if (act === 'col-reset') {
      pdColumns.reset();
      return;
    }
    if (act === 'sort-clear') {
      pdColumns.setSort(null, null);
      return;
    }
    if (act === 'backlog') {
      const src = this.store.getSource();
      if (!src || src.kind !== 'meter') return;
      const added = await this.store.queryPdBacklog(src.devId, 0, Date.now() * 1000);
      toast(added > 0 ? `Loaded ${added} PD events from backlog` : 'No older PD events in backlog');
      return;
    }
    if (act === 'open-log') {
      this.store.openLogDialog?.(this.store.getSource());
      return;
    }
    if (act === 'open-regs') {
      if (!this.app?.popover) return;
      const anchor = this.menuBar?.el?.querySelector('[data-menu="device"]') || this.menuBar?.el || this.el;
      this.app.popover.open(anchor, this._regsPopEl, `${WIN_IDS.PD}-regs`);
      this._regsPanel.read();
    }
  }

  _savePrefs() {
    savePdPrefs({ follow: !!this._follow, filter: { ...this._filter } });
  }

  _syncFilterDialogInputs() {
    if (!this._filterBody) return;
    for (const cb of this._filterBody.querySelectorAll('input[data-k]')) cb.checked = !!this._filter[cb.dataset.k];
    for (const inp of this._filterBody.querySelectorAll('input[data-t]')) inp.value = this._filter[inp.dataset.t] || '';
  }

  _buildDialogs() {
    // Filter criteria dialog (opened via View -> Filter -> Search Criteria... or '/' key)
    const fBody = document.createElement('div');
    fBody.className = 'scan-dlg';
    fBody.innerHTML = `
      <div class="um-row">
        <label><input type="checkbox" data-k="msg" checked> PD messages</label>
        <label><input type="checkbox" data-k="event" checked> PD events</label>
        <label><input type="checkbox" data-k="usb" checked> USB events</label>
      </div>
      <label class="sd-row"><span>Frame Type (SOP)</span><input type="search" data-t="sop" placeholder="SOP, SOP', Hard Reset, 0xE0"></label>
      <label class="sd-row"><span>Message</span><input type="search" data-t="message" placeholder="Source_Capabilities, Request…"></label>
      <label class="sd-row"><span>Text</span><input type="search" data-t="q" placeholder="Any column text or hex"></label>
      <label class="sd-check"><input type="checkbox" data-k="only"> Show only matching rows</label>
      <div class="sd-actions">
        <button type="button" class="pane-btn um-f-clear">Clear filter</button>
      </div>`;
    this._filterBody = fBody;
    const syncFilter = () => {
      const next = { ...this._filter };
      for (const cb of fBody.querySelectorAll('input[data-k]')) next[cb.dataset.k] = cb.checked;
      for (const inp of fBody.querySelectorAll('input[data-t]')) next[inp.dataset.t] = inp.value;
      if (next.sop || next.message || next.q || !next.msg || !next.event || !next.usb) {
        const onlyBox = fBody.querySelector('input[data-k="only"]');
        if (!this._filter.only && !onlyBox.checked) { onlyBox.checked = true; next.only = true; }
      }
      this._filter = next;
      this._savePrefs();
      this._dirty = true;
      this.menuBar?.sync();
    };
    for (const inp of fBody.querySelectorAll('input')) {
      inp.addEventListener('input', syncFilter);
      inp.addEventListener('change', syncFilter);
    }
    fBody.querySelector('.um-f-clear').addEventListener('click', () => {
      this._filter = { ...EMPTY_PD_FILTER };
      this._savePrefs();
      this._syncFilterDialogInputs();
      this._dirty = true;
      this.menuBar?.sync();
    });
    this._syncFilterDialogInputs();
    this._filterDlg = this.store.trackDialog(
      this.app.registerDialog
        ? this.app.registerDialog(new Dialog({ id: `um-pd-filter-${this._uid}`, title: 'Filter USB-PD Events', body: fBody }))
        : null,
    );

    // Export dialog (CSV / TSV / JSON)
    const eBody = document.createElement('div');
    eBody.className = 'scan-dlg';
    eBody.innerHTML = `
      <div class="um-row">
        <label>Format <select class="um-e-fmt"><option value="csv">CSV</option><option value="tsv">TSV</option><option value="json">JSON</option></select></label>
        <label>Scope <select class="um-e-scope"><option value="all">All visible rows</option><option value="marked">Marked rows only</option></select></label>
        <label><input type="checkbox" class="um-e-allcols"> Include hidden columns</label>
      </div>
      <div class="sd-actions">
        <button type="button" class="pane-btn um-e-go">Download</button>
      </div>`;
    eBody.querySelector('.um-e-go').addEventListener('click', () => {
      const fmt = eBody.querySelector('.um-e-fmt').value;
      const scope = eBody.querySelector('.um-e-scope').value;
      const allCols = eBody.querySelector('.um-e-allcols').checked;
      const picked = pickRows(this._visRows, this._visRows, this._marks, scope);
      if (!picked.rows.length) { toast('No rows to export'); return; }
      const cols = (allCols ? PD_COLUMNS : pdColumns.visible()).map((c) => ({ ...c, on: true }));
      const text = formatExport(picked.rows, cols, fmt);
      const mime = fmt === 'json' ? 'application/json' : fmt === 'tsv' ? 'text/tab-separated-values' : 'text/csv';
      downloadText(exportFilename(fmt), text, mime);
      toast(`Exported ${picked.rows.length} PD rows`);
      this._expDlg?.close();
    });
    this._expDlg = this.store.trackDialog(
      this.app.registerDialog
        ? this.app.registerDialog(new Dialog({ id: `um-pd-exp-${this._uid}`, title: 'Export USB-PD Events', body: eBody }))
        : null,
    );
  }

  _wireEvents() {
    this._impIn.addEventListener('change', () => this._onImportFile());
    this._wrap.addEventListener('scroll', () => {
      if (this._visRows.length > FULL_PAINT) this._paintBody();
    }, { passive: true });
    this._tbody.addEventListener('click', (e) => this._onRowClick(e));
  }

  async _onImportFile() {
    const file = this._impIn.files?.[0];
    this._impIn.value = '';
    if (!file) return;
    const text = await file.text();
    const res = importPdCsv(text);
    if (!res.ok) { toast(res.error); return; }
    const pd = new PdRing(Math.max(64, res.events.length));
    for (const ev of res.events) pd.push(ev);
    this.store.addOfflineCapture({
      id: `offline-pd:${file.name}:${Date.now()}`,
      name: file.name,
      pd,
      meta: { model: 'PD CSV', name: file.name },
    });
    toast(`Imported ${res.events.length} PD events`);
  }

  _buildHeader() {
    const cols = pdColumns.visible();
    const activeSort = pdColumns.state.sort;
    this._table.querySelector('colgroup')?.remove();
    const cg = document.createElement('colgroup');
    this._colEls = cols.map((c) => {
      const col = document.createElement('col');
      col.style.width = `${widthOf(pdColumns.state, c.key)}px`;
      cg.appendChild(col);
      return col;
    });
    const spacerCol = document.createElement('col');
    spacerCol.className = 'um-col-spacer';
    cg.appendChild(spacerCol);
    this._table.prepend(cg);

    const tr = document.createElement('tr');
    cols.forEach((c, idx) => {
      const th = document.createElement('th');
      th.dataset.key = c.key;
      const isSorted = activeSort?.key === c.key;
      th.setAttribute('aria-sort', isSorted ? (activeSort.dir === 'desc' ? 'descending' : 'ascending') : 'none');

      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'um-col-btn';
      btn.title = `${c.label} — click to sort, drag horizontally to reorder`;
      const lbl = document.createElement('span');
      lbl.className = 'um-col-lbl';
      lbl.textContent = c.label;
      btn.appendChild(lbl);
      if (isSorted) {
        const arrow = document.createElement('span');
        arrow.className = 'um-col-sort';
        arrow.setAttribute('aria-hidden', 'true');
        arrow.textContent = activeSort.dir === 'desc' ? '▾' : '▴';
        btn.appendChild(arrow);
      }
      // Tap/click sorts (asc -> desc -> default); horizontal drag > 6px reorders column.
      // Non-passive touchstart + selectstart preventDefault stops iOS Safari's
      // long-press Copy/Look Up text selection callout on column headers.
      btn.addEventListener('touchstart', (e) => { if (e.cancelable) e.preventDefault(); }, { passive: false });
      btn.addEventListener('selectstart', (e) => e.preventDefault());
      btn.addEventListener('pointerdown', (e) => this._startHeaderPointer(e, c, th));
      btn.addEventListener('keydown', (e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          pdColumns.cycleSort(c.key);
        } else if (e.shiftKey && (e.key === 'ArrowLeft' || e.code === 'KeyH')) {
          e.preventDefault();
          pdColumns.move(c.key, -1);
        } else if (e.shiftKey && (e.key === 'ArrowRight' || e.code === 'KeyL')) {
          e.preventDefault();
          pdColumns.move(c.key, 1);
        }
      });
      th.appendChild(btn);

      const handle = document.createElement('span');
      handle.className = 'um-col-resize';
      handle.title = 'Drag to resize; double-click to reset';
      handle.addEventListener('touchstart', (e) => { if (e.cancelable) e.preventDefault(); }, { passive: false });
      handle.addEventListener('selectstart', (e) => e.preventDefault());
      handle.addEventListener('pointerdown', (e) => this._startColResize(e, c, idx));
      handle.addEventListener('dblclick', (e) => {
        e.preventDefault();
        e.stopPropagation();
        pdColumns.width(c.key, c.width);
      });
      th.appendChild(handle);
      tr.appendChild(th);
    });
    const spacerTh = document.createElement('th');
    spacerTh.className = 'um-col-spacer';
    tr.appendChild(spacerTh);
    this._thead.replaceChildren(tr);
  }

  _startHeaderPointer(e, col, th) {
    if (e.isPrimary === false || e.button > 0) return;
    if (e.cancelable) e.preventDefault();
    const btn = e.currentTarget;
    const pid = e.pointerId;
    try { btn.setPointerCapture?.(pid); } catch {}
    const x0 = e.clientX;
    let lastX = x0;
    let dragging = false;
    let beforeKey = undefined;
    let done = false;
    let panRaf = 0;
    const scroller = this._wrap;
    const EDGE_SNAP = 20;
    const PAN_ZONE = 44;
    const PAN_MAX = 14;

    const clearMarks = () => {
      for (const h of this._thead.querySelectorAll?.('th[data-key]') || []) {
        h.classList.remove('is-dragging', 'drop-before', 'drop-after', 'drop-clipped');
      }
    };
    const stopPan = () => {
      if (panRaf && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(panRaf);
      panRaf = 0;
    };
    const getViewBounds = () => {
      const sr = scroller?.getBoundingClientRect?.();
      if (!sr) return { vL: -Infinity, vR: Infinity };
      const winW = typeof window !== 'undefined' && window.innerWidth ? window.innerWidth : Infinity;
      return { vL: Math.max(0, sr.left), vR: Math.min(winW, sr.right) };
    };
    const computeDrop = (rects, srcIdx, clientX, vL, vR) => {
      if (!rects.length || srcIdx < 0) return null;
      const thresholdOf = (r) => {
        if (r.right <= vL) return r.right;
        if (r.left >= vR) return r.left;
        return (Math.max(r.left, vL) + Math.min(r.right, vR)) / 2;
      };
      let insertIdx = rects.length;
      for (let i = 0; i < rects.length; i++) {
        if (clientX < thresholdOf(rects[i])) { insertIdx = i; break; }
      }
      const noOp = insertIdx === srcIdx || insertIdx === srcIdx + 1;
      if (noOp && Number.isFinite(vR) && clientX > x0 && clientX >= vR - EDGE_SNAP && srcIdx < rects.length - 1) {
        insertIdx = srcIdx + 2;
      } else if (noOp && Number.isFinite(vL) && clientX < x0 && clientX <= vL + EDGE_SNAP && srcIdx > 0) {
        insertIdx = srcIdx - 1;
      }
      const changed = insertIdx !== srcIdx && insertIdx !== srcIdx + 1;
      const nextBefore = insertIdx < rects.length ? rects[insertIdx].key : null;
      const markIdx = insertIdx > srcIdx + 1 ? insertIdx - 1 : insertIdx < srcIdx ? insertIdx : srcIdx;
      const markSide = insertIdx > srcIdx + 1 ? 'after' : insertIdx < srcIdx ? 'before' : (insertIdx === srcIdx ? 'before' : 'after');
      const mr = rects[markIdx];
      const clipped = changed && ((markSide === 'after' && mr.right > vR + 1) || (markSide === 'before' && mr.left < vL - 1));
      return { beforeKey: nextBefore, changed, markIdx, markSide, clipped };
    };
    const updateDrop = (clientX) => {
      clearMarks();
      th.classList.add('is-dragging');
      const headers = [...(this._thead.querySelectorAll?.('th[data-key]') || [])];
      const rects = [];
      const validHeaders = [];
      for (const h of headers) {
        const rect = h.getBoundingClientRect?.();
        if (!rect) continue;
        rects.push({ key: h.dataset.key, left: rect.left, right: rect.right });
        validHeaders.push(h);
      }
      const srcIdx = rects.findIndex((r) => r.key === col.key);
      const { vL, vR } = getViewBounds();
      const res = computeDrop(rects, srcIdx, clientX, vL, vR);
      if (!res || !res.changed) { beforeKey = undefined; return; }
      beforeKey = res.beforeKey;
      const markH = validHeaders[res.markIdx];
      if (markH) {
        markH.classList.add(res.markSide === 'before' ? 'drop-before' : 'drop-after');
        if (res.clipped) markH.classList.add('drop-clipped');
      }
    };
    const panStep = () => {
      panRaf = 0;
      if (done || !dragging || !scroller || scroller.scrollWidth <= scroller.clientWidth + 1) return;
      const { vL, vR } = getViewBounds();
      let dx = 0;
      if (lastX >= vR - PAN_ZONE && lastX > x0) {
        const f = Math.min(1, (lastX - (vR - PAN_ZONE)) / PAN_ZONE);
        dx = Math.max(3, Math.round(f * PAN_MAX));
      } else if (lastX <= vL + PAN_ZONE && lastX < x0) {
        const f = Math.min(1, ((vL + PAN_ZONE) - lastX) / PAN_ZONE);
        dx = -Math.max(3, Math.round(f * PAN_MAX));
      }
      if (!dx) return;
      const prev = scroller.scrollLeft;
      scroller.scrollLeft = prev + dx;
      if (scroller.scrollLeft !== prev) {
        updateDrop(lastX);
        if (typeof requestAnimationFrame === 'function') panRaf = requestAnimationFrame(panStep);
      }
    };

    const move = (ev) => {
      if (done || (pid != null && ev.pointerId != null && ev.pointerId !== pid)) return;
      if (!dragging && Math.abs(ev.clientX - x0) >= DRAG_PX) {
        dragging = true;
        th.classList.add('is-dragging');
      }
      if (!dragging) return;
      if (ev.cancelable) ev.preventDefault();
      lastX = ev.clientX;
      updateDrop(lastX);
      if (!panRaf && typeof requestAnimationFrame === 'function') {
        const { vL, vR } = getViewBounds();
        if ((lastX >= vR - PAN_ZONE && lastX > x0) || (lastX <= vL + PAN_ZONE && lastX < x0)) {
          panRaf = requestAnimationFrame(panStep);
        }
      }
    };

    const hasWin = typeof window !== 'undefined' && typeof window.addEventListener === 'function';
    const finish = (ev) => {
      if (done) return;
      if (ev && pid != null && ev.pointerId != null && ev.pointerId !== pid) return;
      done = true;
      stopPan();
      btn.removeEventListener('pointermove', move);
      btn.removeEventListener('pointerup', finish);
      btn.removeEventListener('pointercancel', finish);
      if (hasWin) {
        window.removeEventListener('pointermove', move, true);
        window.removeEventListener('pointerup', finish, true);
        window.removeEventListener('pointercancel', finish, true);
      }
      try { btn.releasePointerCapture?.(pid); } catch {}
      clearMarks();
      if (!dragging) {
        if (ev?.type === 'pointerup') pdColumns.cycleSort(col.key);
        return;
      }
      if (ev?.type !== 'pointercancel' && beforeKey !== undefined && beforeKey !== col.key) {
        pdColumns.place(col.key, beforeKey);
      }
    };

    btn.addEventListener('pointermove', move);
    btn.addEventListener('pointerup', finish);
    btn.addEventListener('pointercancel', finish);
    if (hasWin) {
      window.addEventListener('pointermove', move, { capture: true, passive: false });
      window.addEventListener('pointerup', finish, true);
      window.addEventListener('pointercancel', finish, true);
    }
  }

  _startColResize(e, col, idx) {
    if (e.isPrimary === false || e.button > 0) return;
    if (e.cancelable) e.preventDefault();
    e.stopPropagation();
    const handle = e.currentTarget;
    const colEl = this._colEls?.[idx];
    if (!colEl) return;
    const pid = e.pointerId;
    try { handle.setPointerCapture?.(pid); } catch {}
    const x0 = e.clientX;
    const w0 = widthOf(pdColumns.state, col.key);
    let w = w0;
    let done = false;
    this._table.classList.add('is-resizing');
    handle.classList.add('is-active');
    const move = (ev) => {
      if (done || (pid != null && ev.pointerId != null && ev.pointerId !== pid)) return;
      w = clampWidth(w0 + ev.clientX - x0);
      colEl.style.width = `${w}px`;
      if (ev.cancelable) ev.preventDefault();
    };
    const hasWin = typeof window !== 'undefined' && typeof window.addEventListener === 'function';
    const finish = (ev) => {
      if (done) return;
      if (ev && pid != null && ev.pointerId != null && ev.pointerId !== pid) return;
      done = true;
      handle.removeEventListener('pointermove', move);
      handle.removeEventListener('pointerup', finish);
      handle.removeEventListener('pointercancel', finish);
      if (hasWin) {
        window.removeEventListener('pointermove', move, true);
        window.removeEventListener('pointerup', finish, true);
        window.removeEventListener('pointercancel', finish, true);
      }
      try { handle.releasePointerCapture?.(pid); } catch {}
      this._table.classList.remove('is-resizing');
      handle.classList.remove('is-active');
      if (w !== w0) pdColumns.width(col.key, w);
    };
    handle.addEventListener('pointermove', move);
    handle.addEventListener('pointerup', finish);
    handle.addEventListener('pointercancel', finish);
    if (hasWin) {
      window.addEventListener('pointermove', move, { capture: true, passive: false });
      window.addEventListener('pointerup', finish, true);
      window.addEventListener('pointercancel', finish, true);
    }
  }

  // Keyboard integration via BTGW's attachKeys hook (PeerApp-safe!)
  attachKeys(keys) {
    if (!keys?.nav?.registerList) return;
    this._keys = keys;
    keys.nav.registerList(this._wrap, {
      enter: () => {
        this._moveCursor(this._cursor.row < 0 ? 0 : this._cursor.row, this._cursor.col);
        this.app?.ui?.refreshHints?.();
      },
      move: (d) => this._moveCursor(this._cursor.row + d, this._cursor.col),
      first: () => this._moveCursor(0, this._cursor.col),
      last: () => this._moveCursor(Math.max(0, this._visRows.length - 1), this._cursor.col),
      count: () => this._visRows.length,
      activate: () => {
        const row = this._visRows[this._cursor.row];
        const col = pdColumns.visible()[this._cursor.col];
        if (!row || !col) return;
        const tr = this._tbody.querySelector(`tr[data-row="${this._cursor.row}"]`);
        const td = tr?.cells[this._cursor.col];
        if (td) this._openMenu(row, col, td);
      },
      key: (e) => {
        if (e.altKey || e.ctrlKey || e.metaKey) return false;
        if (e.shiftKey && (e.code === 'ArrowLeft' || e.code === 'KeyH' || e.code === 'ArrowRight' || e.code === 'KeyL')) {
          const col = pdColumns.visible()[this._cursor.col];
          if (!col) return false;
          const delta = (e.code === 'ArrowLeft' || e.code === 'KeyH') ? -12 : 12;
          pdColumns.width(col.key, widthOf(pdColumns.state, col.key) + delta);
          return true;
        }
        if (e.code === 'ArrowLeft' || e.code === 'KeyH') return this._moveCursor(this._cursor.row, this._cursor.col - 1);
        if (e.code === 'ArrowRight' || e.code === 'KeyL') return this._moveCursor(this._cursor.row, this._cursor.col + 1);
        if (e.key === '/') { this._filterDlg?.open(); return true; }
        if (e.code === 'KeyC') { this.menuBar?.openMenu('view'); return true; }
        if (e.code === 'KeyE') { this._expDlg?.open(); return true; }
        if (e.code === 'KeyA' || e.code === 'KeyD') {
          const col = pdColumns.visible()[this._cursor.col];
          if (col) { pdColumns.setSort(col.key, e.code === 'KeyD' ? 'desc' : 'asc'); return true; }
        }
        if (e.code === 'KeyM') {
          const row = this._visRows[this._cursor.row];
          if (row) { this._toggleMark(row.id); return true; }
        }
        return false;
      },
    });
  }

  _moveCursor(rowIdx, colIdx) {
    const n = this._visRows.length;
    const cols = pdColumns.visible();
    if (!n || !cols.length) return false;
    const r = Math.max(0, Math.min(n - 1, rowIdx));
    const c = Math.max(0, Math.min(cols.length - 1, colIdx));
    this._cursor = { row: r, col: c };
    const row = this._visRows[r];
    if (row) this.store.setEventSelection(row.isUsb ? -1 : row.idx, row.isUsb ? row.idx : -1);
    const targetTop = r * ROW_H;
    if (targetTop < this._wrap.scrollTop || targetTop + ROW_H > this._wrap.scrollTop + this._wrap.clientHeight) {
      this._wrap.scrollTop = Math.max(0, targetTop - this._wrap.clientHeight / 2);
    }
    this._paintBody();
    return true;
  }

  _toggleMark(id) {
    if (this._marks.has(id)) this._marks.delete(id);
    else this._marks.add(id);
    this._paintBody();
  }

  _onRowClick(e) {
    const tr = e.target.closest('tr[data-row]');
    const td = e.target.closest('td');
    if (!tr || !td) return;
    const rIdx = Number(tr.dataset.row);
    const cIdx = [...tr.cells].indexOf(td);
    const row = this._visRows[rIdx];
    const col = pdColumns.visible()[cIdx];
    if (!row || !col) return;
    if (e.shiftKey || e.metaKey || e.ctrlKey) {
      this._toggleMark(row.id);
      return;
    }
    this._cursor = { row: rIdx, col: cIdx };
    this.store.setEventSelection(row.isUsb ? -1 : row.idx, row.isUsb ? row.idx : -1);
    this._paintBody();
    this._openMenu(row, col, td);
  }

  _openMenu(row, col, anchor) {
    const value = String(row.cells[col.key] ?? '');
    const cols = pdColumns.visible();
    const items = [
      {
        label: this._marks.has(row.id) ? 'Unmark row' : 'Mark row for export',
        fn: () => this._toggleMark(row.id),
      },
      {
        label: 'Copy row (TSV)',
        fn: () => copyWithToast(cols.map((c) => row.cells[c.key] ?? '').join('\t'), 'Row copied'),
      },
    ];
    if (row.cells.data) {
      items.push({ label: 'Copy raw hex', fn: () => copyWithToast(row.cells.data, 'Hex copied') });
    }
    if (this.app.popover) {
      openCellMenu(this.app, {
        anchor, menuEl: this._menuEl, paneId: `${WIN_IDS.PD}-cell`, wrap: this._wrap,
        title: `${row.cells.t}s · ${row.cells.message || row.cells.kind}`,
        items, value,
      });
    }
  }

  _syncLease() {
    const cur = this.store.getSource();
    if (this._visible && cur?.kind === 'meter') {
      this.store.acquireLease('pd', cur.devId, { wantPd: true });
    } else {
      this.store.releaseLease('pd');
    }
  }

  _maybeAutoPdBacklog() {
    const cur = this.store.getSource();
    if (!cur || cur.kind !== 'meter' || !cur.desc.caps.pd) return;
    if (cur.pdRing.n > 0) return;
    if (!this.store.isSessionLogged(cur)) return;
    const hasLoggedData = cur.desc.logSamples > 0
      || cur.desc.logTEndUs > cur.desc.logTStartUs
      || !!cur.logSessionId
      || cur.ring.n > 0;
    if (!hasLoggedData) return;
    const key = `${cur.devId}:${cur.logSessionId || 'live'}`;
    if (this._autoBacklogSessions.has(key)) return;
    this._autoBacklogSessions.add(key);
    this.store.queryPdBacklog(cur.devId, 0, Date.now() * 1000);
  }

  openSettings() {
    this.menuBar?.openMenu('view');
  }

  onShow() {
    this._visible = true;
    this._dirty = true;
    this._rebuildMetersSubmenu();
    this.menuBar?.sync();
    this._syncLease();
    this._maybeAutoPdBacklog();
  }

  onHide() {
    this._visible = false;
    this.menuBar?.close();
    this.store.releaseLease('pd');
  }

  render() {
    if (!this._visible || !this._dirty) return;
    this._dirty = false;

    const cur = this.store.getSource();
    this._rebuildMetersSubmenu();
    this.menuBar?.sync();

    if (!cur) {
      this._allRows = [];
      this._visRows = [];
      this._countEl.textContent = '0 events';
      this._tbody.replaceChildren();
      return;
    }

    const merged = mergeEvents(cur.pdRing, cur.usbRing);
    this._allRows = merged.map((m) => buildRowObject(m, cur, cur.captureT0Us));
    const filtered = this._filter.only
      ? this._allRows.filter((r) => rowMatches(r, this._filter))
      : this._allRows;
    this._visRows = sortPdRows(filtered, pdColumns.state.sort);

    const total = this._allRows.length;
    const shown = this._visRows.length;
    const sortTag = pdColumns.state.sort ? ` · ${pdColumns.state.sort.key} ${pdColumns.state.sort.dir === 'desc' ? '▾' : '▴'}` : '';
    const filterTag = this._filter.only ? ' (filtered)' : '';
    this._countEl.textContent = (shown === total ? `${total} events` : `${shown} of ${total} events`) + filterTag + sortTag;

    this._paintBody();
    if (this._follow && shown > 0 && !pdColumns.state.sort) {
      this._wrap.scrollTop = this._wrap.scrollHeight;
    }
  }

  _paintBody() {
    const cols = pdColumns.visible();
    const rows = this._visRows;
    const n = rows.length;
    if (!n) {
      this._tbody.replaceChildren();
      return;
    }
    const { start, end } = rowWindow(n, this._wrap.scrollTop, this._wrap.clientHeight, ROW_H);
    const frag = document.createDocumentFragment();

    if (start > 0) {
      const topSpacer = document.createElement('tr');
      topSpacer.className = 'um-spacer-row';
      const td = document.createElement('td');
      td.colSpan = cols.length + 1;
      td.style.height = `${start * ROW_H}px`;
      topSpacer.appendChild(td);
      frag.appendChild(topSpacer);
    }

    const selPd = this.store.selectedPd;
    const selUsb = this.store.selectedUsb;
    const vw = this.store.viewWindow;
    const hasWin = vw && vw.toUs > vw.fromUs;
    const navActive = this._wrap.hasAttribute('data-nav-active');

    for (let i = start; i < end; i++) {
      const r = rows[i];
      const tr = document.createElement('tr');
      tr.dataset.row = String(i);
      if (r.rowClass) tr.classList.add(r.rowClass);
      if (hasWin && r.tUs >= vw.fromUs && r.tUs <= vw.toUs) tr.classList.add('in-window', 'is-in-win');
      const isSel = r.isUsb ? (r.idx === selUsb && selUsb >= 0) : (r.idx === selPd && selPd >= 0);
      if (isSel) tr.classList.add('selected', 'is-sel');
      if (this._marks.has(r.id)) tr.classList.add('marked', 'is-marked');

      for (let c = 0; c < cols.length; c++) {
        const td = document.createElement('td');
        const txt = String(r.cells[cols[c].key] ?? '');
        td.textContent = txt;
        if (txt.length > 16) td.title = txt;
        if (navActive && this._cursor.row === i && this._cursor.col === c) td.classList.add('is-cursor');
        tr.appendChild(td);
      }
      const spTd = document.createElement('td');
      spTd.className = 'um-col-spacer';
      tr.appendChild(spTd);
      frag.appendChild(tr);
    }

    if (end < n) {
      const botSpacer = document.createElement('tr');
      botSpacer.className = 'um-spacer-row';
      const td = document.createElement('td');
      td.colSpan = cols.length + 1;
      td.style.height = `${(n - end) * ROW_H}px`;
      botSpacer.appendChild(td);
      frag.appendChild(botSpacer);
    }

    this._tbody.replaceChildren(frag);
  }

  dispose() {
    this._visible = false;
    this._keys?.nav?.unregisterList?.(this._wrap);
    this._keys = null;
    this._disposeHints?.();
    this.menuBar?.destroy();
    this.store.releaseLease('pd');
    this._unsubStore?.();
    this._unsubCols?.();
  }
}
