// Shared Virtualized 16-Column USB-PD Sniffer, Decoder & FUSB302B Registers Window (`usb_meter.pd`).

import { mergeEvents, pdKindStr, pdEventLabel, pdEventClass } from '../events.js';
import { decodePd, sopName } from '../pd-decode.js';
import { PD_COLUMNS, EMPTY_PD_FILTER, rowMatches, pdColumns, widthOf, clampWidth } from '../events-columns.js';
import { formatExport, exportFilename, downloadText, pickRows } from '../pd-export.js';
import { importPdCsv, importedCells } from '../pd-import.js';
import { PdRing } from '../ring.js';
import { RegsPanel } from '../regs.js';
import { Dialog, openCellMenu, copyWithToast, syncSelectOptions, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';

const FULL_PAINT = 80;
const OVERSCAN = 8;
const ROW_H = 22;
const DECODE_CAP = 8192;
let instanceSeq = 0;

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

export class UsbMeterPdWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._uid = ++instanceSeq;
    this._visible = false;
    this._dirty = true;
    this._follow = true;
    this._filter = { ...EMPTY_PD_FILTER };
    this._marks = new Set();
    this._allRows = [];
    this._visRows = [];
    this._cursor = { row: -1, col: 0 };
    this._lastSig = '';
    this._autoBacklogSessions = new Set();
    this._keys = null;
    this._ac = new AbortController();

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-pd-src" aria-label="Meter or capture"></select>
          <button type="button" class="pane-btn um-pd-filter-btn" title="Filter (/ in list)">Filter</button>
          <button type="button" class="pane-btn um-pd-cols-btn" title="Columns (c in list)">Columns</button>
          <button type="button" class="pane-btn um-pd-exp-btn" title="Export CSV/TSV/JSON">Export</button>
          <button type="button" class="pane-btn um-pd-imp-btn" title="Import PD CSV">Import</button>
          <input type="file" class="um-pd-imp-in" hidden accept=".csv,text/csv">
          <button type="button" class="pane-btn um-pd-backlog-btn" title="Fetch PD backlog from SD/ring">Backlog</button>
          <label><input type="checkbox" class="um-pd-follow" checked> Follow</label>
          <span class="um-spacer"></span>
          <span class="um-pd-count dim">0 events</span>
          <button type="button" class="pane-btn um-pd-regs-btn" title="FUSB302B PHY registers" hidden>PHY Regs</button>
        </div>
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
    this._srcSel = q('.um-pd-src');
    this._filterBtn = q('.um-pd-filter-btn');
    this._colsBtn = q('.um-pd-cols-btn');
    this._expBtn = q('.um-pd-exp-btn');
    this._impBtn = q('.um-pd-imp-btn');
    this._impIn = q('.um-pd-imp-in');
    this._backlogBtn = q('.um-pd-backlog-btn');
    this._followCb = q('.um-pd-follow');
    this._countEl = q('.um-pd-count');
    this._regsBtn = q('.um-pd-regs-btn');
    this._wrap = q('.um-pd-wrap');
    this._table = q('.um-pd-table');
    this._thead = q('thead');
    this._tbody = q('tbody');
    this._menuEl = q('.um-pd-menu');
    this._regsPopEl = q('.um-pd-regs-pop');

    this._regsPanel = new RegsPanel(this._regsPopEl, {
      onRead: () => {
        const src = this.store.getSource();
        if (!src || src.kind !== 'meter') throw new Error('No live meter selected');
        return this.store.control(src.devId, 'read_regs');
      },
    });

    this._buildDialogs();
    this._wireEvents();

    this._unsubStore = store.subscribe((reason) => {
      if (reason === 'samples' || reason === 'view-window') return;
      this._dirty = true;
      if (this._visible) this._syncLease();
    });
    this._unsubCols = pdColumns.subscribe(() => {
      this._buildHeader();
      this._dirty = true;
    });
    this._buildHeader();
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
          { keys: 'H/J/K/L', label: 'controls' },
          { keys: 'Space', label: 'enter table / press' },
          { keys: '/', label: 'filter' },
          { keys: 'c', label: 'columns' },
          { keys: 'e', label: 'export' },
          { keys: 'Alt+HJKL', label: 'focus window' },
        ]
    )) || null;
  }

  _buildDialogs() {
    // Filter dialog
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
    const syncFilter = () => {
      const next = { ...this._filter };
      for (const cb of fBody.querySelectorAll('input[data-k]')) next[cb.dataset.k] = cb.checked;
      for (const inp of fBody.querySelectorAll('input[data-t]')) next[inp.dataset.t] = inp.value;
      if (next.sop || next.message || next.q || !next.msg || !next.event || !next.usb) {
        const onlyBox = fBody.querySelector('input[data-k="only"]');
        if (!this._filter.only && !onlyBox.checked) { onlyBox.checked = true; next.only = true; }
      }
      this._filter = next;
      this._dirty = true;
    };
    for (const inp of fBody.querySelectorAll('input')) {
      inp.addEventListener('input', syncFilter);
      inp.addEventListener('change', syncFilter);
    }
    fBody.querySelector('.um-f-clear').addEventListener('click', () => {
      this._filter = { ...EMPTY_PD_FILTER };
      for (const cb of fBody.querySelectorAll('input[data-k]')) cb.checked = !!this._filter[cb.dataset.k];
      for (const inp of fBody.querySelectorAll('input[data-t]')) inp.value = '';
      this._dirty = true;
    });
    this._filterDlg = this.store.trackDialog(
      this.app.registerDialog
        ? this.app.registerDialog(new Dialog({ id: `um-pd-filter-${this._uid}`, title: 'Filter USB-PD Events', body: fBody }))
        : null,
    );

    // Columns dialog (16 columns grouped by When/Event/Header/Raw)
    const cBody = document.createElement('div');
    cBody.className = 'scan-dlg cols-dlg';
    const groups = new Map();
    for (const c of PD_COLUMNS) {
      if (!groups.has(c.group)) groups.set(c.group, []);
      groups.get(c.group).push(c);
    }
    for (const [g, cols] of groups) {
      const h = document.createElement('div');
      h.className = 'cd-group';
      h.textContent = g;
      cBody.appendChild(h);
      for (const c of cols) {
        const lbl = document.createElement('label');
        lbl.className = 'sd-check';
        lbl.innerHTML = `<input type="checkbox" data-col="${c.key}"> <span></span>`;
        lbl.querySelector('span').textContent = c.label;
        lbl.querySelector('input').addEventListener('change', (e) => pdColumns.hide(c.key, !e.target.checked));
        cBody.appendChild(lbl);
      }
    }
    const cAct = document.createElement('div');
    cAct.className = 'sd-actions';
    cAct.innerHTML = '<button type="button" class="pane-btn um-c-reset">Reset columns</button>';
    cAct.querySelector('.um-c-reset').addEventListener('click', () => pdColumns.reset());
    cBody.appendChild(cAct);
    this._colsDlg = this.store.trackDialog(
      this.app.registerDialog
        ? this.app.registerDialog(new Dialog({ id: `um-pd-cols-${this._uid}`, title: 'USB-PD Columns', body: cBody }))
        : null,
    );
    if (this._colsDlg) {
      this._colsDlg.onOpen = () => {
        const hidden = new Set(pdColumns.state.hidden);
        for (const cb of cBody.querySelectorAll('input[data-col]')) cb.checked = !hidden.has(cb.dataset.col);
      };
    }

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
    this._srcSel.addEventListener('change', () => {
      this.store.selectSource(this._srcSel.value);
      this._syncLease();
    });
    this._filterBtn.addEventListener('click', () => this._filterDlg?.toggle());
    this._colsBtn.addEventListener('click', () => this._colsDlg?.toggle());
    this._expBtn.addEventListener('click', () => this._expDlg?.toggle());
    this._impBtn.addEventListener('click', () => this._impIn.click());
    this._impIn.addEventListener('change', () => this._onImportFile());
    this._followCb.addEventListener('change', () => { this._follow = this._followCb.checked; });
    this._backlogBtn.addEventListener('click', async () => {
      const src = this.store.getSource();
      if (!src || src.kind !== 'meter') return;
      const added = await this.store.queryPdBacklog(src.devId, 0, Date.now() * 1000);
      toast(added > 0 ? `Loaded ${added} PD events from backlog` : 'No older PD events in backlog');
    });
    this._regsBtn.addEventListener('click', () => {
      if (!this.app.popover) return;
      this.app.popover.open(this._regsBtn, this._regsPopEl, `${WIN_IDS.PD}-regs`);
      this._regsPanel.read();
    });
    this._wrap.addEventListener('scroll', () => {
      if (this._visRows.length > FULL_PAINT) this._paintBody();
    }, { passive: true });
    this._tbody.addEventListener('click', (e) => this._onRowClick(e));
    this._wrap.addEventListener('focusout', () => {
      this._paintBody();
      this.app?.ui?.refreshHints?.();
    }, { signal: this._ac.signal });
    this.el.addEventListener('keydown', (e) => {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      if (this.app?.popover?.isOpen) return;
      const ae = typeof document !== 'undefined' ? document.activeElement : null;
      const tag = String(ae?.tagName || e.target?.tagName || '').toUpperCase();
      if (tag === 'TEXTAREA' || (tag === 'INPUT' && !['checkbox', 'radio', 'button'].includes(String(ae?.type || '').toLowerCase()))) return;
      if (e.key === '/') { e.preventDefault(); this._filterDlg?.open(); }
      else if (e.code === 'KeyC' || e.key === 'c') { e.preventDefault(); this._colsDlg?.open(); }
      else if (e.code === 'KeyE' || e.key === 'e') { e.preventDefault(); this._expDlg?.open(); }
    }, { signal: this._ac.signal });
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
      const lbl = document.createElement('span');
      lbl.className = 'um-col-lbl';
      lbl.textContent = c.label;
      th.appendChild(lbl);

      const handle = document.createElement('span');
      handle.className = 'um-col-resize';
      handle.title = 'Drag to resize; double-click to reset';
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

  _startColResize(e, col, idx) {
    if (e.button > 0) return;
    e.preventDefault();
    e.stopPropagation();
    const handle = e.currentTarget;
    const colEl = this._colEls?.[idx];
    if (!colEl) return;
    handle.setPointerCapture?.(e.pointerId);
    const x0 = e.clientX;
    const w0 = widthOf(pdColumns.state, col.key);
    let w = w0;
    this._table.classList.add('is-resizing');
    handle.classList.add('is-active');
    const move = (ev) => {
      if (ev.pointerId !== e.pointerId) return;
      w = clampWidth(w0 + ev.clientX - x0);
      colEl.style.width = `${w}px`;
      ev.preventDefault();
    };
    const finish = (ev) => {
      if (ev && ev.pointerId !== e.pointerId) return;
      handle.removeEventListener('pointermove', move);
      handle.removeEventListener('pointerup', finish);
      handle.removeEventListener('pointercancel', finish);
      try { handle.releasePointerCapture?.(e.pointerId); } catch {}
      this._table.classList.remove('is-resizing');
      handle.classList.remove('is-active');
      if (w !== w0) pdColumns.width(col.key, w);
    };
    handle.addEventListener('pointermove', move);
    handle.addEventListener('pointerup', finish);
    handle.addEventListener('pointercancel', finish);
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
        if (e.code === 'KeyC') { this._colsDlg?.open(); return true; }
        if (e.code === 'KeyE') { this._expDlg?.open(); return true; }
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

  onShow() {
    this._visible = true;
    this._dirty = true;
    this._syncLease();
    this._maybeAutoPdBacklog();
  }

  onHide() {
    this._visible = false;
    this.store.releaseLease('pd');
  }

  render() {
    if (!this._visible || !this._dirty) return;
    this._dirty = false;

    const sources = this.store.allSources();
    const cur = this.store.getSource();
    syncSelectOptions(
      this._srcSel,
      sources.map((s) => ({
        value: s.id,
        label: s.kind === 'meter'
          ? `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`
          : `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`,
      })),
      cur ? cur.id : undefined,
    );

    const hasRegs = !!(cur?.kind === 'meter' && cur.desc.caps.regs);
    this._regsBtn.hidden = !hasRegs;
    this._backlogBtn.hidden = !(cur?.kind === 'meter' && cur.desc.caps.pd);

    if (!cur) {
      this._allRows = [];
      this._visRows = [];
      this._countEl.textContent = '0 events';
      this._tbody.replaceChildren();
      return;
    }

    const merged = mergeEvents(cur.pdRing, cur.usbRing);
    this._allRows = merged.map((m) => buildRowObject(m, cur, cur.captureT0Us));
    this._visRows = this._filter.only
      ? this._allRows.filter((r) => rowMatches(r, this._filter))
      : this._allRows;

    const total = this._allRows.length;
    const shown = this._visRows.length;
    this._countEl.textContent = shown === total ? `${total} events` : `${shown} of ${total} events`;
    this._filterBtn.classList.toggle('on', !!this._filter.only);

    this._paintBody();
    if (this._follow && shown > 0) {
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
    this._ac?.abort?.();
    this._keys?.nav?.unregisterList?.(this._wrap);
    this._keys = null;
    this.store.releaseLease('pd');
    this._disposeHints?.();
    this._unsubStore?.();
    this._unsubCols?.();
  }
}
