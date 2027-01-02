// Manage Logs Modal (`LogDialog`) — 3 Settings-style collapsible <details class="sect"> sections:
//   1. Automatic Logging: SD status, Record/Pause/Stop controls, auto-log config + primary Apply
//   2. Stored Sessions: compact narrow-phone-safe table (pulsating rec dot, SD/QFP SVG icon,
//      session ID, hh:mm:ss length, size, Open / Export / red Delete SVG icon buttons)
//   3. Cache Management: browser RAM & IndexedDB budgets, live usage readout, Clear browser cache

import { Dialog, askConfirm, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';
import * as idb from '../log/idb.js';
import { ExportCsvDialog } from './export-csv-dialog.js';

let dlgSeq = 0;

function esc(s) {
  return String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
}

export function fmtBytes(n) {
  if (!Number.isFinite(n) || n < 0) return '–';
  if (n < 1024) return `${Math.round(n)} B`;
  if (n < 1048576) return `${(n / 1024).toFixed(1)} KB`;
  if (n < 1073741824) return `${(n / 1048576).toFixed(1)} MB`;
  return `${(n / 1073741824).toFixed(2)} GB`;
}

export function fmtDuration(us) {
  const s = Math.max(0, Math.round((Number(us) || 0) / 1e6));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const ss = s % 60;
  return h ? `${h}h${String(m).padStart(2, '0')}m` : m ? `${m}m${String(ss).padStart(2, '0')}s` : `${ss}s`;
}

export function fmtHMSDuration(us) {
  const n = Number(us);
  if (!Number.isFinite(n) || n <= 0) return '--:--:--';
  const totalSec = Math.max(0, Math.round(n / 1e6));
  const h = Math.floor(totalSec / 3600);
  const m = Math.floor((totalSec % 3600) / 60);
  const s = totalSec % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
}

export function sessionDurationUs(r) {
  if (!r) return 0;
  if (Number(r.dur_us) > 0) return Number(r.dur_us);
  const s = Number(r.t_start_us || 0);
  const e = Number(r.t_end_us || 0);
  return e > s ? (e - s) : 0;
}

export function sessionSizeBytes(r) {
  if (!r) return 0;
  const n = Number(r.mlog_bytes ?? r.bytes ?? 0);
  return Number.isFinite(n) && n > 0 ? n : 0;
}

export function sessionEnergyNwh(r) {
  if (!r) return null;
  const raw = r.energy_nwh ?? r.energyNwh;
  if (raw === undefined || raw === null) return null;
  const n = Number(raw);
  if (!Number.isFinite(n)) return null;
  if (r.has_energy === false && n === 0) return null;
  if (r.has_energy === undefined && n === 0) return null;
  return n;
}

export function fmtWh(energyNwh) {
  if (energyNwh === null || energyNwh === undefined || !Number.isFinite(Number(energyNwh))) return '--';
  const wh = Number(energyNwh) * 1e-9;
  const abs = Math.abs(wh);
  if (abs < 0.001) return `${(wh * 1000).toFixed(2)}mWh`;
  if (abs < 0.1) return `${(wh * 1000).toFixed(1)}mWh`;
  if (abs < 10) return `${wh.toFixed(2)}Wh`;
  if (abs < 100) return `${wh.toFixed(1)}Wh`;
  return `${Math.round(wh)}Wh`;
}

export function nextSessionSort(cur, key) {
  if (!key) return { key: null, dir: 'asc' };
  if (cur?.key !== key) return { key, dir: 'asc' };
  if (cur.dir === 'asc') return { key, dir: 'desc' };
  return { key: null, dir: 'asc' };
}

export function sortSessionEntries(rows, sort = null) {
  const list = (Array.isArray(rows) ? rows : []).map((row, origIdx) => ({ row, origIdx }));
  const key = sort?.key || null;
  if (!key) return list;
  const mult = sort.dir === 'desc' ? -1 : 1;
  list.sort((a, b) => {
    let cmp = 0;
    if (key === 'name') {
      const an = String(a.row?.session_id || '');
      const bn = String(b.row?.session_id || '');
      cmp = an.localeCompare(bn, undefined, { numeric: true, sensitivity: 'base' });
      if (cmp === 0) {
        cmp = String(a.row?.serial || '').localeCompare(String(b.row?.serial || ''), undefined, { numeric: true, sensitivity: 'base' });
      }
    } else if (key === 'duration') {
      const ad = sessionDurationUs(a.row);
      const bd = sessionDurationUs(b.row);
      if (ad <= 0 && bd <= 0) cmp = 0;
      else if (ad <= 0) return 1; // keep unknown durations at the bottom
      else if (bd <= 0) return -1;
      else cmp = ad - bd;
    } else if (key === 'energy') {
      const ae = sessionEnergyNwh(a.row);
      const be = sessionEnergyNwh(b.row);
      if (ae === null && be === null) cmp = 0;
      else if (ae === null) return 1; // keep unknown Wh at the bottom
      else if (be === null) return -1;
      else cmp = ae - be;
    } else if (key === 'size') {
      cmp = sessionSizeBytes(a.row) - sessionSizeBytes(b.row);
    }
    return cmp !== 0 ? cmp * mult : (a.origIdx - b.origIdx);
  });
  return list;
}

const CH_LABELS = ['VBUS', 'IBUS', 'D+', 'D−', 'CC1', 'CC2'];

// Generic SD card SVG (notched corner rectangle + contact pins)
const SVG_SD_CARD = `<svg class="um-store-ico um-store-sd" data-storage="sd" viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.35" stroke-linejoin="round" aria-label="SD card" role="img"><title>SD card</title><path d="M5 1.5h6.5a1 1 0 0 1 1 1v11a1 1 0 0 1-1 1h-7a1 1 0 0 1-1-1V4.5L5 1.5z"/><line x1="6.5" y1="3.5" x2="6.5" y2="6.2"/><line x1="8.5" y1="3.2" x2="8.5" y2="6.2"/><line x1="10.5" y1="3.2" x2="10.5" y2="6.2"/></svg>`;

// Generic SPI flash QFP IC chip SVG (square body with leads on all 4 sides)
const SVG_QFP_CHIP = `<svg class="um-store-ico um-store-flash" data-storage="flash" viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round" aria-label="Internal flash" role="img"><title>Internal flash</title><rect x="4" y="4" width="8" height="8" rx="1"/><line x1="6" y1="1.5" x2="6" y2="4"/><line x1="8" y1="1.5" x2="8" y2="4"/><line x1="10" y1="1.5" x2="10" y2="4"/><line x1="6" y1="12" x2="6" y2="14.5"/><line x1="8" y1="12" x2="8" y2="14.5"/><line x1="10" y1="12" x2="10" y2="14.5"/><line x1="1.5" y1="6" x2="4" y2="6"/><line x1="1.5" y1="8" x2="4" y2="8"/><line x1="1.5" y1="10" x2="4" y2="10"/><line x1="12" y1="6" x2="14.5" y2="6"/><line x1="12" y1="8" x2="14.5" y2="8"/><line x1="12" y1="10" x2="14.5" y2="10"/></svg>`;

// Action button icons (Open in Graph, Rename, Export, Delete)
const SVG_OPEN = `<svg viewBox="0 0 16 16" width="13" height="13" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M2 12.5V3.5"/><path d="M2 12.5h12"/><path d="M4.2 10.2l2.6-3.2 2.4 1.8 4-4.8"/></svg>`;
const SVG_RENAME = `<svg viewBox="0 0 16 16" width="13" height="13" fill="none" stroke="currentColor" stroke-width="1.45" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M11.3 2.3l2.4 2.4-7.8 7.8-3 .6.6-3 7.8-7.8z"/></svg>`;
const SVG_EXPORT = `<svg viewBox="0 0 16 16" width="13" height="13" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M8 2.5v7.5"/><path d="M5 7.2L8 10.2l3-3"/><path d="M2.5 11.5v1.5a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-1.5"/></svg>`;
const SVG_TRASH = `<svg viewBox="0 0 16 16" width="13" height="13" fill="none" stroke="currentColor" stroke-width="1.45" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M2.5 4.2h11"/><path d="M6 4.2V2.8a.8.8 0 0 1 .8-.8h2.4a.8.8 0 0 1 .8.8v1.4"/><path d="M4 4.2l.7 9a1 1 0 0 0 1 .9h4.6a1 1 0 0 0 1-.9l.7-9"/><line x1="6.7" y1="6.8" x2="6.7" y2="11.5"/><line x1="9.3" y1="6.8" x2="9.3" y2="11.5"/></svg>`;

export class LogDialog {
  constructor(store) {
    this.store = store;
    this.app = store.app;
    this.source = null;
    this._uid = ++dlgSeq;
    this._fallbackExportDlg = null;
    this._sort = { key: null, dir: 'asc' };
    this._renaming = null; // { serial, sessionId } | null
    this._renameBusy = false;

    const body = document.createElement('div');
    body.className = 'pd-dlg um-log-body';
    const cliCh = CH_LABELS.map((n, c) =>
      `<label class="pd-check um-log-inline"><input type="checkbox" data-cli-ch="${c}"> <span>${n}</span></label>`).join('');

    body.innerHTML = `
      <details class="sect" data-sect="auto">
        <summary>Automatic Logging</summary>
        <div class="sect-body">
          <div class="um-log-status dim" data-el="dev-status">Checking SD card…</div>
          <div class="um-log-dev-form">
            <div class="pd-dlg-actions">
              <button type="button" class="pane-btn" data-el="rec-start">● Record</button>
              <button type="button" class="pane-btn" data-el="rec-pause">Pause</button>
              <button type="button" class="pane-btn" data-el="rec-stop">Stop</button>
              <span class="dim" data-el="rec-msg"></span>
            </div>
            <label class="pd-check"><input type="checkbox" data-el="dev-enabled"> <span>Auto-log every session to SD card</span></label>
            <div class="um-row">
              <label class="pd-field-row"><span>Auto-start rate</span>
                <select data-el="dev-default-sps">
                  <option value="2">2 SPS</option>
                  <option value="10" selected>10 SPS</option>
                  <option value="50">50 SPS</option>
                  <option value="1000">1000 SPS</option>
                </select>
              </label>
              <label class="pd-field-row"><span>Max size</span><input type="number" data-el="dev-maxmb" min="1" max="32768" step="1" class="um-log-num"> <span class="dim">MB</span></label>
              <label class="pd-field-row" title="When free space falls below this, oldest finished sessions are deleted"><span>Keep free</span><input type="number" data-el="dev-minfree" min="1" max="50" step="1" class="um-log-num"> <span class="dim">%</span></label>
            </div>
            <div class="pd-dlg-actions">
              <button type="button" class="pane-btn btn-primary" data-el="dev-apply">Apply</button>
              <span class="dim" data-el="dev-msg"></span>
            </div>
          </div>
        </div>
      </details>

      <details class="sect" data-sect="sessions" open>
        <summary>Stored Sessions</summary>
        <div class="sect-body">
          <div class="um-sess-head">
            <span class="dim" data-el="sess-summary">0 sessions</span>
            <button type="button" class="pane-btn um-log-small" data-el="sess-refresh">Refresh</button>
          </div>
          <div class="um-log-sessions" data-el="sessions"></div>
        </div>
      </details>

      <details class="sect" data-sect="cache">
        <summary>Cache Management</summary>
        <div class="sect-body">
          <div class="um-log-sub">Cached history channels</div>
          <div class="um-log-row">${cliCh}</div>
          <label class="pd-check"><input type="checkbox" data-el="cli-pd"> <span>USB PD events</span></label>
          <label class="pd-check"><input type="checkbox" data-el="cli-disk"> <span>Save to browser disk (IndexedDB) — evicted ring &amp; history chunks are kept</span></label>
          <div class="um-row">
            <label class="pd-field-row"><span>RAM budget</span><input type="number" data-el="cli-ram" min="8" max="4096" step="8" class="um-log-num"> <span class="dim">MB</span></label>
            <label class="pd-field-row"><span>Disk budget</span><input type="number" data-el="cli-diskmb" min="16" max="65536" step="16" class="um-log-num"> <span class="dim">MB</span></label>
          </div>
          <div class="dim um-log-usage" data-el="cli-usage"></div>
          <div class="pd-dlg-actions">
            <button type="button" class="pane-btn" data-el="cli-clear">Clear browser cache</button>
          </div>
        </div>
      </details>`;

    this._body = body;
    this._q = (name) => body.querySelector(`[data-el="${name}"]`);

    const rawDlg = new Dialog({ id: `um-log-dialog-${this._uid}`, title: 'Manage Logs', body });
    this._dlg = store.trackDialog
      ? store.trackDialog(this.app?.registerDialog ? this.app.registerDialog(rawDlg) : rawDlg)
      : rawDlg;
    this._dlg._panel?.classList?.add('um-log-modal');

    this._wire();
    this._unsub = store.subscribe((reason) => {
      if (!this._dlg?.isOpen) return;
      if (reason === 'list' || reason === 'logs' || reason === 'logcfg' || reason === 'meters') {
        this._paintDevice();
        if (!this._renaming) this._paintSessions();
        this._paintUsage();
      }
    });
  }

  get isOpen() { return !!this._dlg?.isOpen; }

  _wire() {
    const doRec = async (action) => {
      const m = this.source?.kind === 'meter' ? this.source : this.store.allSources().find((s) => s.kind === 'meter');
      if (!m) return;
      const msg = this._q('rec-msg');
      msg.textContent = `${action}…`;
      try {
        await this.store.logControl(m.devId, action);
        msg.textContent = '';
        this._paintDevice();
      } catch (e) {
        msg.textContent = e.message;
      }
    };
    this._q('rec-start').addEventListener('click', () => {
      const m = this.source?.kind === 'meter' ? this.source : this.store.allSources().find((s) => s.kind === 'meter');
      doRec(m?.desc.recState === 'paused' ? 'resume' : 'start');
    });
    this._q('rec-pause').addEventListener('click', () => doRec('pause'));
    this._q('rec-stop').addEventListener('click', () => doRec('stop'));
    this._q('dev-apply').addEventListener('click', () => this._applyDevice());
    this._q('sess-refresh').addEventListener('click', () => this.store.refreshSdLogs(true));
    this._q('cli-clear').addEventListener('click', () => this._clearCache());

    for (const el of this._body.querySelectorAll('[data-cli-ch], [data-el="cli-pd"], [data-el="cli-disk"], [data-el="cli-ram"], [data-el="cli-diskmb"]')) {
      el.addEventListener('change', () => this._applyClient());
    }

    this._q('sessions').addEventListener('dblclick', (e) => {
      const nameEl = e.target.closest?.('.um-sess-name');
      if (!nameEl || this._renaming) return;
      const tr = nameEl.closest?.('tr[data-sess-idx]');
      if (!tr) return;
      const idx = Number(tr.dataset.sessIdx);
      const s = this.store.sdLogs.sessions[idx];
      if (!s || s.active) return;
      this._beginRename(s);
    });

    this._q('sessions').addEventListener('keydown', (e) => {
      const inp = e.target.closest?.('.um-sess-rename-in');
      if (!inp) return;
      if (e.key === 'Enter') {
        e.preventDefault();
        e.stopPropagation();
        this._commitRename(inp.value);
      } else if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this._cancelRename();
      }
    });

    this._q('sessions').addEventListener('click', async (e) => {
      const sortBtn = e.target.closest?.('[data-sort]');
      if (sortBtn) {
        const key = sortBtn.dataset.sort;
        if (!key) return;
        this._sort = nextSessionSort(this._sort, key);
        this._paintSessions();
        const nextBtn = this._q('sessions')?.querySelector?.(`[data-sort="${key}"]`);
        nextBtn?.focus?.({ preventScroll: true });
        return;
      }

      if (e.target.closest?.('[data-rename-ok]')) {
        const inp = this._q('sessions')?.querySelector?.('.um-sess-rename-in');
        await this._commitRename(inp?.value ?? '');
        return;
      }
      if (e.target.closest?.('[data-rename-cancel]')) {
        this._cancelRename();
        return;
      }

      const renBtn = e.target.closest?.('[data-rename]');
      if (renBtn) {
        if (renBtn.disabled) return;
        const idx = Number(renBtn.dataset.rename);
        const s = this.store.sdLogs.sessions[idx];
        if (!s || s.active) return;
        this._beginRename(s);
        return;
      }

      const openBtn = e.target.closest?.('[data-open]');
      if (openBtn) {
        const idx = Number(openBtn.dataset.open);
        const s = this.store.sdLogs.sessions[idx];
        if (!s) return;
        openBtn.disabled = true;
        try {
          await this.store.openSdSession(s);
          this.close();
          this.app.show?.(WIN_IDS.GRAPH);
        } catch (err) {
          toast(`Open SD log failed: ${err?.message || err}`);
        } finally {
          openBtn.disabled = false;
        }
        return;
      }

      const expBtn = e.target.closest?.('[data-export]');
      if (expBtn) {
        const idx = Number(expBtn.dataset.export);
        const s = this.store.sdLogs.sessions[idx];
        if (!s) return;
        const cur = this.store.getSource?.();
        const sdId = `sd:${s.serial || ''}/${s.session_id}`;
        const isOpenedSd = !!(cur && cur.id === sdId);
        const isActiveMeter = !!(
          s.active
          && cur?.kind === 'meter'
          && cur.desc?.serial === s.serial
          && cur.logSessionId === s.session_id
        );
        const isCurrentGraph = isOpenedSd || isActiveMeter;
        const target = isCurrentGraph ? cur : { kind: 'sd-entry', sdRow: s };
        if (typeof this.store.openExportDialog === 'function') {
          this.store.openExportDialog(target, { isCurrentGraph });
        } else {
          if (!this._fallbackExportDlg) this._fallbackExportDlg = new ExportCsvDialog(this.store);
          this._fallbackExportDlg.open(target, { isCurrentGraph });
        }
        return;
      }

      const del = e.target.closest?.('[data-del]');
      if (del) {
        if (del.disabled) return;
        const idx = Number(del.dataset.del);
        const s = this.store.sdLogs.sessions[idx];
        if (!s || s.active) return;
        const confirmFn = this.app?.ui?.confirm
          ? (opts) => this.app.ui.confirm(opts)
          : (opts) => askConfirm(this.app, opts);
        const ok = await confirmFn({
          title: 'Delete SD Session?',
          message: `Delete session "${s.session_id}" (${s.serial || 'meter'}) from the board?`,
          ok: 'Delete',
          danger: true,
        });
        if (!ok) return;
        try {
          await this.store.logDelete(s.serial || '', s.session_id, s.source || 'sd');
          this.store.refreshSdLogs(true);
        } catch (err) {
          toast(`Delete failed: ${err.message}`);
        }
      }
    });
  }

  open(source = this.store.getSource(), opts = null) {
    this.source = source || this.store.getSource();
    const lbl = this.source?.desc?.serial
      ? `${this.source.desc.model} ${this.source.desc.serial}`
      : (this.source?.name || '');
    const title = lbl ? `Manage Logs · ${lbl}` : 'Manage Logs';
    if (typeof this._dlg.setTitle === 'function') {
      this._dlg.setTitle(title);
    } else {
      const titleEl = this._dlg._overlay?.querySelector?.('.dlg-title');
      if (titleEl) titleEl.textContent = title;
    }

    this._paintDevice();
    this._paintClient();
    this._paintSessions();
    this._paintUsage();
    this._dlg.open();

    if (opts?.focus === 'sessions') {
      const sessSect = this._body.querySelector('details[data-sect="sessions"]');
      if (sessSect) sessSect.open = true;
      const sessBox = this._q('sessions');
      sessBox?.scrollIntoView?.({ block: 'nearest' });
      const firstOpen = sessBox?.querySelector?.('[data-open]') || this._q('sess-refresh');
      firstOpen?.focus?.();
    }
    this.store.refreshAll();
    this.store.refreshSdLogs(false);
  }

  _beginRename(s) {
    if (!s || s.active) return;
    this._renaming = { serial: s.serial || '', sessionId: s.session_id };
    this._paintSessions();
    const inp = this._q('sessions')?.querySelector?.('.um-sess-rename-in');
    if (inp) {
      inp.focus?.({ preventScroll: true });
      inp.select?.();
    }
  }

  _cancelRename() {
    const prev = this._renaming;
    this._renaming = null;
    this._paintSessions();
    if (prev) {
      const rows = this.store.sdLogs?.sessions || [];
      const idx = rows.findIndex((r) => (r.serial || '') === prev.serial && r.session_id === prev.sessionId);
      if (idx >= 0) {
        this._q('sessions')?.querySelector?.(`[data-rename="${idx}"]`)?.focus?.({ preventScroll: true });
      }
    }
  }

  async _commitRename(rawName) {
    if (!this._renaming || this._renameBusy) return;
    const { serial, sessionId } = this._renaming;
    const next = String(rawName ?? '').trim();
    if (!next || next === sessionId) {
      this._cancelRename();
      return;
    }
    this._renameBusy = true;
    const inp = this._q('sessions')?.querySelector?.('.um-sess-rename-in');
    if (inp) inp.disabled = true;
    try {
      await this.store.logRename(serial, sessionId, next);
      this._renaming = null;
      this._paintSessions();
    } catch (err) {
      toast(`Rename failed: ${err?.message || err}`);
      if (inp) {
        inp.disabled = false;
        inp.focus?.({ preventScroll: true });
        inp.select?.();
      }
    } finally {
      this._renameBusy = false;
    }
  }

  close() {
    this._renaming = null;
    this._dlg.close();
  }

  _paintDevice() {
    const sd = this.store.sdInfo || {};
    const stEl = this._q('dev-status');
    const state = sd.state || 'none';
    const ok = state === 'ok' || state === 'mounted';
    const m = this.source?.kind === 'meter' ? this.source : this.store.allSources().find((s) => s.kind === 'meter');
    const rs = m?.desc.recState || sd.rec_state || 'stopped';
    const rsLbl = rs === 'recording' ? 'RECORDING' : rs === 'paused' ? 'PAUSED' : 'STOPPED';
    const parts = [
      ok
        ? `SD (${state}): ${fmtBytes(sd.free_bytes)} free of ${fmtBytes(sd.total_bytes || (sd.used_bytes + sd.free_bytes))}`
        : `SD: ${state}`,
      rsLbl,
      sd.auto_log ? 'auto-log ON' : 'auto-log off',
      `${sd.sessions || 0} sessions`,
    ];
    stEl.textContent = parts.join(' · ');

    const hasMeter = !!m && !m.desc.isBootloader;
    this._q('rec-start').disabled = !hasMeter || rs === 'recording';
    this._q('rec-start').textContent = rs === 'paused' ? '▶ Resume' : '● Record';
    this._q('rec-pause').disabled = !hasMeter || rs !== 'recording';
    this._q('rec-stop').disabled = !hasMeter || rs === 'stopped';

    this._q('dev-enabled').checked = !!sd.auto_log;
    const rateEl = this._q('dev-default-sps');
    if (rateEl && document.activeElement !== rateEl) {
      const baseRates = m?.desc?.rates?.length ? [...m.desc.rates] : [2, 10, 50, 1000];
      const defSps = Number(sd.default_sps) || 10;
      if (!baseRates.includes(defSps)) baseRates.push(defSps);
      baseRates.sort((a, b) => a - b);
      const curOpts = [...(rateEl.options || [])].map((o) => Number(o.value));
      if (curOpts.length !== baseRates.length || curOpts.some((v, i) => v !== baseRates[i])) {
        rateEl.replaceChildren(...baseRates.map((r) => {
          const o = document.createElement('option');
          o.value = String(r);
          o.textContent = `${r} SPS`;
          return o;
        }));
      }
      rateEl.value = String(defSps);
    }
    this._q('dev-maxmb').value = String(sd.max_mb ?? sd.quota_mb ?? 100);
    this._q('dev-minfree').value = String(sd.min_free_pct ?? 5);
  }

  async _applyDevice() {
    const msg = this._q('dev-msg');
    const maxMb = Math.max(1, Math.min(32768, Number(this._q('dev-maxmb').value) || 100));
    const minFree = Math.max(1, Math.min(50, Number(this._q('dev-minfree').value) || 5));
    const autoLog = this._q('dev-enabled').checked;
    const defaultSps = Number(this._q('dev-default-sps')?.value) || 10;
    msg.textContent = 'Saving…';
    try {
      await this.store.logConfig({
        auto_log: autoLog,
        default_sps: defaultSps,
        quota_mb: maxMb,
        max_mb: maxMb,
        min_free_pct: minFree,
      });
      msg.textContent = 'Saved on board.';
      this.store.refreshAll();
    } catch (e) {
      msg.textContent = `Save failed: ${e.message}`;
    }
  }

  _paintSessions() {
    const el = this._q('sessions');
    const sumEl = this._q('sess-summary');
    const rows = this.store.sdLogs?.sessions || [];
    const scanning = !!this.store.sdLogs?.scanning;
    if (sumEl) {
      const countText = `${rows.length} session${rows.length === 1 ? '' : 's'}`;
      sumEl.textContent = scanning ? `${countText} · scanning…` : countText;
    }
    if (!rows.length) {
      el.innerHTML = `<div class="dim um-sess-empty">${scanning ? 'Scanning SD card…' : 'No recorded sessions found on board.'}</div>`;
      return;
    }

    const sorted = sortSessionEntries(rows, this._sort);
    const sortArrow = (k) => (this._sort?.key === k ? (this._sort.dir === 'asc' ? ' ▴' : ' ▾') : '');
    const ariaSort = (k) => (this._sort?.key === k ? (this._sort.dir === 'asc' ? 'ascending' : 'descending') : 'none');

    const bodyRows = sorted.map(({ row: r, origIdx: idx }) => {
      const durUs = sessionDurationUs(r);
      const durText = fmtHMSDuration(durUs);
      const whText = fmtWh(sessionEnergyNwh(r));
      const sizeText = fmtBytes(sessionSizeBytes(r));
      const isSd = !r.source || r.source === 'sd';
      const storageSvg = isSd ? SVG_SD_CARD : SVG_QFP_CHIP;
      const recCell = r.active
        ? '<span class="um-rec-dot" title="Recording" aria-label="Recording"></span>'
        : '';
      const metaTip = [r.session_id, r.model, r.serial].filter(Boolean).join(' · ');
      const disActive = r.active ? ' disabled' : '';
      const isEditing = !!(
        this._renaming
        && this._renaming.serial === (r.serial || '')
        && this._renaming.sessionId === r.session_id
      );

      const idCellHtml = isEditing
        ? `<span class="um-sess-rename-wrap">`
            + `<input type="text" class="um-sess-rename-in um-mono" data-nav-own-edit maxlength="31" value="${esc(r.session_id)}" aria-label="New session name">`
            + `<button type="button" class="pane-btn um-sess-act um-sess-ren-ok" data-rename-ok title="Save name" aria-label="Save name">✓</button>`
            + `<button type="button" class="pane-btn um-sess-act um-sess-ren-cancel" data-rename-cancel title="Cancel rename" aria-label="Cancel rename">✕</button>`
          + `</span>`
        : `<span class="um-sess-id-wrap">${storageSvg}<span class="um-sess-name um-mono">${esc(r.session_id)}</span></span>`;

      return `<tr class="um-sess-row${r.active ? ' is-active' : ''}${isEditing ? ' is-renaming' : ''}" data-sess-idx="${idx}">`
        + `<td class="um-sess-rec">${recCell}</td>`
        + `<td class="um-sess-id" title="${esc(metaTip)}">${idCellHtml}</td>`
        + `<td class="um-sess-dur um-mono">${esc(durText)}</td>`
        + `<td class="um-sess-wh um-mono">${esc(whText)}</td>`
        + `<td class="um-sess-size um-mono">${esc(sizeText)}</td>`
        + `<td class="um-sess-act-cell"><span class="um-sess-acts">`
          + `<button type="button" class="pane-btn um-sess-act um-sess-open" data-open="${idx}" title="Open in Graph" aria-label="Open session in Graph">${SVG_OPEN}</button>`
          + `<button type="button" class="pane-btn um-sess-act um-sess-ren" data-rename="${idx}"${disActive} title="Rename session" aria-label="Rename session">${SVG_RENAME}</button>`
          + `<button type="button" class="pane-btn um-sess-act um-sess-exp" data-export="${idx}" title="Export CSV…" aria-label="Export session">${SVG_EXPORT}</button>`
          + `<button type="button" class="pane-btn um-sess-act um-sess-del" data-del="${idx}"${disActive} title="Delete session" aria-label="Delete session">${SVG_TRASH}</button>`
        + `</span></td>`
        + `</tr>`;
    }).join('');

    el.innerHTML = `<table class="um-sess-table">`
      + `<colgroup>`
        + `<col class="um-sess-col-rec">`
        + `<col class="um-sess-col-id">`
        + `<col class="um-sess-col-dur">`
        + `<col class="um-sess-col-wh">`
        + `<col class="um-sess-col-size">`
        + `<col class="um-sess-col-act">`
      + `</colgroup>`
      + `<thead><tr>`
        + `<th class="um-sess-th-rec" scope="col" aria-label="Status"></th>`
        + `<th class="um-sess-th-id" scope="col" aria-sort="${ariaSort('name')}"><button type="button" class="um-sess-sort${this._sort?.key === 'name' ? ' is-sorted' : ''}" data-sort="name">Name${sortArrow('name')}</button></th>`
        + `<th class="um-sess-th-dur" scope="col" aria-sort="${ariaSort('duration')}"><button type="button" class="um-sess-sort um-sess-sort-r${this._sort?.key === 'duration' ? ' is-sorted' : ''}" data-sort="duration">Length${sortArrow('duration')}</button></th>`
        + `<th class="um-sess-th-wh" scope="col" aria-sort="${ariaSort('energy')}"><button type="button" class="um-sess-sort um-sess-sort-r${this._sort?.key === 'energy' ? ' is-sorted' : ''}" data-sort="energy">Wh${sortArrow('energy')}</button></th>`
        + `<th class="um-sess-th-size" scope="col" aria-sort="${ariaSort('size')}"><button type="button" class="um-sess-sort um-sess-sort-r${this._sort?.key === 'size' ? ' is-sorted' : ''}" data-sort="size">Size${sortArrow('size')}</button></th>`
        + `<th class="um-sess-th-act" scope="col" aria-label="Actions"></th>`
      + `</tr></thead>`
      + `<tbody>${bodyRows}</tbody>`
      + `</table>`;
  }

  _paintClient() {
    const cfg = this.store.logCfg;
    for (const box of this._body.querySelectorAll('[data-cli-ch]')) {
      box.checked = !!(cfg.chMask & (1 << Number(box.dataset.cliCh)));
    }
    this._q('cli-pd').checked = !!cfg.pd;
    this._q('cli-disk').checked = !!cfg.saveToDisk;
    this._q('cli-ram').value = String(cfg.ramMb);
    this._q('cli-diskmb').value = String(cfg.diskMb);
    if (!idb.idbAvailable()) {
      this._q('cli-disk').disabled = true;
      if (this._q('cli-disk').parentElement) {
        this._q('cli-disk').parentElement.title = 'IndexedDB is unavailable in this browser context';
      }
    }
  }

  _applyClient() {
    let chMask = 0;
    for (const box of this._body.querySelectorAll('[data-cli-ch]')) {
      if (box.checked) chMask |= 1 << Number(box.dataset.cliCh);
    }
    this.store.setLogConfig({
      chMask,
      pd: this._q('cli-pd').checked,
      saveToDisk: this._q('cli-disk').checked,
      ramMb: Number(this._q('cli-ram').value) || this.store.logCfg.ramMb,
      diskMb: Number(this._q('cli-diskmb').value) || this.store.logCfg.diskMb,
    });
    this._paintUsage();
  }

  async _paintUsage() {
    const el = this._q('cli-usage');
    const u = this.store.memoryUsage();
    const base = `RAM: live ${fmtBytes(u.ringBytes)} + history ${fmtBytes(u.histBytes)} of ${fmtBytes(u.budgetBytes)}`;
    el.textContent = base;
    const d = await idb.diskUsage();
    let txt = `${base} · Disk: ${fmtBytes(d.bytes)} in ${d.chunks} chunk${d.chunks === 1 ? '' : 's'}`;
    if (d.quota) txt += ` (browser allows ${fmtBytes(d.quota)})`;
    el.textContent = txt;
  }

  async _clearCache() {
    const serial = this.source?.desc?.serial || '';
    await idb.clearSerial(serial);
    for (const m of this.store.meters.values()) {
      if (!serial || m.desc.serial === serial) {
        m.hist?.onDisk?.clear();
        m.hist?.chunks?.clear();
        if (m.hist) m.hist.diskListed = false;
      }
    }
    toast('Browser history cache cleared');
    this._paintUsage();
  }

  dispose() {
    this._unsub?.();
    this._fallbackExportDlg?.dispose?.();
    this._dlg?.close?.();
  }
}
