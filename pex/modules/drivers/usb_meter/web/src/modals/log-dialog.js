// Logging Dialog (`LogDialog`) — 3-section modal matching km003c_rp2_webapp:
//   1. Device logging: SD status, auto-log toggle, max_mb & min_free_pct, sessions table + delete
//   2. This browser: RAM & Disk (IDB) cache budgets, live usage readout, Clear browser cache
//   3. Export: session / visible range selector, channel checkboxes, streaming 64 KiB ADC CSV + PD CSV

import { Dialog, askConfirm, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';
import { CH_ENERGY, chunkFromBatch } from '../log/planner.js';
import { runExport, downloadBlob } from '../log/export.js';
import * as idb from '../log/idb.js';
import { defaultChannels, decodeSampleBatch, decodePdEvent } from '../protocol.js';
import { pdColumns } from '../events-columns.js';
import { formatExport } from '../pd-export.js';
import { decodePd, sopName } from '../pd-decode.js';
import { pdKindStr, pdEventLabel } from '../events.js';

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

const CH_LABELS = ['VBUS', 'IBUS', 'D+', 'D−', 'CC1', 'CC2'];

export class LogDialog {
  constructor(store) {
    this.store = store;
    this.app = store.app;
    this.source = null;
    this._export = null;
    this._uid = ++dlgSeq;

    const body = document.createElement('div');
    body.className = 'pd-dlg um-log-body';
    const cliCh = CH_LABELS.map((n, c) =>
      `<label class="pd-check um-log-inline"><input type="checkbox" data-cli-ch="${c}"> <span>${n}</span></label>`).join('');
    const expCh = CH_LABELS.map((n, c) =>
      `<label class="pd-check um-log-inline"><input type="checkbox" data-exp-ch="${c}" checked> <span>${n}</span></label>`).join('');

    body.innerHTML = `
      <div class="pd-dlg-group">Device logging</div>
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
          <button type="button" class="pane-btn" data-el="dev-apply">Apply</button>
          <span class="dim" data-el="dev-msg"></span>
        </div>
        <div class="um-log-sub">Sessions on board <button type="button" class="pane-btn um-log-small" data-el="sess-refresh">Refresh</button></div>
        <div class="um-log-sessions" data-el="sessions"></div>
      </div>

      <div class="pd-dlg-group">This browser</div>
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

      <div class="pd-dlg-group">Export</div>
      <label class="pd-field-row"><span>Session</span><select data-el="exp-session"></select></label>
      <div class="um-row">
        <label class="pd-check um-log-inline"><input type="radio" name="um-exp-range-${this._uid}" value="session" checked> <span>Whole session</span></label>
        <label class="pd-check um-log-inline"><input type="radio" name="um-exp-range-${this._uid}" value="view"> <span>What the graph shows</span></label>
      </div>
      <div class="um-log-row">${expCh}<label class="pd-check um-log-inline"><input type="checkbox" data-exp-ch="energy" checked> <span>Energy</span></label></div>
      <label class="pd-check"><input type="checkbox" data-el="exp-pd" checked> <span>USB PD events (separate CSV file)</span></label>
      <div class="pd-dlg-actions">
        <button type="button" class="pane-btn" data-el="exp-go">Export CSV</button>
        <button type="button" class="pane-btn" data-el="exp-cancel" hidden>Cancel</button>
        <span class="dim" data-el="exp-msg"></span>
      </div>`;

    this._body = body;
    this._q = (name) => body.querySelector(`[data-el="${name}"]`);

    this._dlg = store.trackDialog(
      this.app.registerDialog
        ? this.app.registerDialog(new Dialog({ id: `um-log-dialog-${this._uid}`, title: 'Logging & Export', body }))
        : new Dialog({ id: `um-log-dialog-${this._uid}`, title: 'Logging & Export', body }),
    );
    this._dlg._panel?.classList?.add('um-log-modal');

    this._wire();
    this._unsub = store.subscribe((reason) => {
      if (!this._dlg?.isOpen) return;
      if (reason === 'list' || reason === 'logs' || reason === 'logcfg' || reason === 'meters') {
        this._paintDevice();
        this._paintSessions();
        this._paintExportSessions();
        this._paintUsage();
      }
    });
  }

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
    this._q('exp-go').addEventListener('click', () => this._runExport());
    this._q('exp-cancel').addEventListener('click', () => {
      if (this._export) this._export.signal.cancelled = true;
    });

    for (const el of this._body.querySelectorAll('[data-cli-ch], [data-el="cli-pd"], [data-el="cli-disk"], [data-el="cli-ram"], [data-el="cli-diskmb"]')) {
      el.addEventListener('change', () => this._applyClient());
    }

    this._q('sessions').addEventListener('click', async (e) => {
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
      const del = e.target.closest?.('[data-del]');
      if (del) {
        const idx = Number(del.dataset.del);
        const s = this.store.sdLogs.sessions[idx];
        if (!s) return;
        const ok = await askConfirm(this.app, {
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
    const titleEl = this._dlg._overlay?.querySelector?.('.dlg-title');
    if (titleEl) {
      const lbl = this.source?.desc?.serial
        ? `${this.source.desc.model} ${this.source.desc.serial}`
        : (this.source?.name || '');
      titleEl.textContent = lbl ? `Logging · ${lbl}` : 'Logging & Export';
    }
    this._paintDevice();
    this._paintClient();
    this._paintSessions();
    this._paintExportSessions();
    this._paintUsage();
    this._dlg.open();
    if (opts?.focus === 'sessions') {
      const sessBox = this._q('sessions');
      sessBox?.scrollIntoView?.({ block: 'nearest' });
      const firstOpen = sessBox?.querySelector?.('[data-open]') || this._q('sess-refresh');
      firstOpen?.focus?.();
    }
    this.store.refreshAll();
    this.store.refreshSdLogs(false);
  }

  close() {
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
    const rows = this.store.sdLogs?.sessions || [];
    const scanning = !!this.store.sdLogs?.scanning;
    if (!rows.length) {
      el.innerHTML = `<div class="dim">${scanning ? 'Scanning SD card…' : 'No recorded sessions found on board.'}</div>`;
      return;
    }
    const header = scanning ? '<div class="dim">Scanning SD card for more sessions…</div>' : '';
    el.innerHTML = header + rows.map((r, idx) => {
      const durUs = r.dur_us || (r.t_end_us > r.t_start_us ? (r.t_end_us - r.t_start_us) : 0);
      const dur = durUs ? fmtDuration(durUs) : (r.samples ? `${r.samples} pts` : 'SD');
      const size = fmtBytes(r.mlog_bytes ?? r.bytes ?? 0);
      const state = r.active ? '<b>recording</b>' : esc(r.source || 'sd');
      const openBtn = `<button type="button" class="pane-btn um-log-small" data-open="${idx}">Open</button>`;
      const del = r.active ? '' : `<button type="button" class="pane-btn um-log-small" data-del="${idx}">Delete</button>`;
      return `<div class="um-log-sess-row">`
        + `<span class="um-mono">${esc(r.session_id)}</span>`
        + `<span class="dim">${esc(r.model || r.serial || '')}</span>`
        + `<span>${esc(dur)}</span>`
        + `<span>${esc(size)}</span>`
        + `<span class="dim">${state}</span>`
        + `<span class="um-log-sess-acts">${openBtn}${del}</span></div>`;
    }).join('');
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
      this._q('cli-disk').parentElement.title = 'IndexedDB is unavailable in this browser context';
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

  _paintExportSessions() {
    const sel = this._q('exp-session');
    const opts = [];
    if (this.source) {
      const lbl = this.source.kind === 'meter'
        ? `Live · ${this.source.desc.model} ${this.source.desc.serial || `#${this.source.devId}`} (${this.source.ring.n} pts)`
        : `${this.source.name} (${this.source.ring.n} pts)`;
      opts.push(`<option value="__current__" selected>${esc(lbl)}</option>`);
    }
    const sdRows = this.store.sdLogs?.sessions || [];
    sdRows.forEach((r, idx) => {
      opts.push(`<option value="sd:${idx}">SD · ${esc(r.session_id)} · ${esc(r.model || r.serial || '')} (${r.samples || 0} pts)</option>`);
    });
    sel.innerHTML = opts.join('') || '<option value="">(no session)</option>';
    this._q('exp-go').disabled = opts.length === 0;
  }

  async _runExport() {
    if (this._export) return;
    const val = this._q('exp-session').value;
    if (!val) return;
    const msg = this._q('exp-msg');
    const go = this._q('exp-go');
    const cancel = this._q('exp-cancel');

    let chMask = 0;
    let includeEnergy = false;
    for (const box of this._body.querySelectorAll('[data-exp-ch]')) {
      if (!box.checked) continue;
      if (box.dataset.expCh === 'energy') { chMask |= CH_ENERGY; includeEnergy = true; }
      else chMask |= 1 << Number(box.dataset.expCh);
    }
    if (!(chMask & 0x3f)) {
      msg.textContent = 'Pick at least one channel.';
      return;
    }

    const wantView = this._body.querySelector(`input[name="um-exp-range-${this._uid}"]:checked`)?.value === 'view';
    const wantPd = this._q('exp-pd').checked;

    const signal = { cancelled: false };
    this._export = { signal };
    go.disabled = true;
    cancel.hidden = false;
    msg.textContent = 'Exporting…';

    try {
      let session = this.source;
      let channels = session?.desc?.channels || defaultChannels({ cc: true, dpdm: true });
      let current = true;
      let from = 0;
      let to = 0;
      let t0Us = 0;
      let baseName = 'usb-meter';
      let fetchRange = null;
      let fetchPd = null;

      if (val.startsWith('sd:')) {
        const sdRow = this.store.sdLogs.sessions[Number(val.slice(3))];
        if (!sdRow) throw new Error('SD session not found');
        current = false;
        channels = defaultChannels({ cc: true, dpdm: true });
        baseName = `${sdRow.serial || 'meter'}-${sdRow.session_id}`;
        from = 0;
        to = Number.MAX_SAFE_INTEGER;
        t0Us = 0;

        fetchRange = async (a, b, sig) => {
          const all = [];
          let cursor = 0;
          for (let page = 0; page < 48; page++) {
            if (sig?.cancelled) throw new Error('cancelled');
            const res = await this.store._callLogQueryPage({
              serial: sdRow.serial || '',
              session_id: sdRow.session_id,
              source: sdRow.source || 'sd',
              t_start_us: a > 0 ? Math.floor(a) : 0,
              t_end_us: b < Number.MAX_SAFE_INTEGER ? Math.ceil(b) : 0,
              max_points: 200,
              cursor,
            });
            const batch = decodeSampleBatch(res, channels);
            if (batch.length) all.push(...batch);
            if (!res || res.done || !res.cursor_next || res.cursor_next <= cursor) break;
            cursor = Number(res.cursor_next);
          }
          if (!all.length) return null;
          if (!t0Us) t0Us = all[0].tUs;
          return chunkFromBatch(all, channels, { from: all[0].tUs, to: all[all.length - 1].tUs + 1, t0Us });
        };

        if (wantPd && sdRow.has_pd) {
          fetchPd = async (a, b, sig) => {
            const evs = [];
            let cursor = 0;
            for (let page = 0; page < 48; page++) {
              if (sig?.cancelled) throw new Error('cancelled');
              const pr = await this.store._callPdQueryPage({
                serial: sdRow.serial || '',
                session_id: sdRow.session_id,
                source: sdRow.source || 'sd',
                t_start_us: a > 0 ? Math.floor(a) : 0,
                t_end_us: b < Number.MAX_SAFE_INTEGER ? Math.ceil(b) : 0,
                max_events: 10,
                cursor,
              });
              const dec = (Array.isArray(pr?.events) ? pr.events : []).map(decodePdEvent).filter(Boolean);
              if (dec.length) evs.push(...dec);
              if (!pr || pr.done || !pr.cursor_next || pr.cursor_next <= cursor) break;
              cursor = Number(pr.cursor_next);
            }
            return evs;
          };
        }
      } else {
        if (!session) throw new Error('No active session');
        baseName = (session.desc?.serial || session.name || 'meter').replace(/[^A-Za-z0-9_-]/g, '_');
        t0Us = session.captureT0Us || (session.ring.n ? session.ring.timeAt(0) : 0);
        const oldest = session.ring.n ? session.ring.timeAt(0) : t0Us;
        const newest = session.ring.n ? session.ring.timeAt(session.ring.n - 1) : oldest;
        from = t0Us || oldest;
        to = Math.max(from, newest);
        if (wantView && this.store.viewWindow.toUs > this.store.viewWindow.fromUs) {
          from = Math.max(0, Math.floor(this.store.viewWindow.fromUs));
          to = Math.ceil(this.store.viewWindow.toUs);
        }
        if (session.kind === 'meter' && this.store.isSessionLogged(session)) {
          fetchRange = async (a, b, sig) => {
            const all = [];
            let cursor = 0;
            for (let page = 0; page < 24; page++) {
              if (sig?.cancelled) throw new Error('cancelled');
              const res = await this.store._callLogQueryPage({
                serial: session.desc.serial,
                session_id: session.logSessionId || '',
                t_start_us: Math.floor(a),
                t_end_us: Math.ceil(b),
                max_points: 200,
                cursor,
              });
              const batch = decodeSampleBatch(res, channels);
              if (batch.length) all.push(...batch);
              if (!res || res.done || !res.cursor_next || res.cursor_next <= cursor) break;
              cursor = Number(res.cursor_next);
            }
            return all.length ? chunkFromBatch(all, channels, { from: a, to: b + 1, t0Us }) : null;
          };
        }
      }

      const res = await runExport({
        session,
        channels,
        from,
        to,
        t0Us,
        chMask,
        includeEnergy,
        current,
        fetchRange,
        fetchPd,
        wantPd,
        signal,
        onProgress: (p) => {
          const pct = Math.round((100 * p.done) / Math.max(1, p.total));
          msg.textContent = `Exporting… ${pct}% (${p.fetched} fetched, ${p.cached} cached)`;
        },
      });

      downloadBlob(`${baseName}.csv`, res.csv);
      let pdNote = '';
      if (wantPd && res.pdEvents.length) {
        const pdCsv = this._formatPdCsv(res.pdEvents, t0Us);
        downloadBlob(`${baseName}-pd-events.csv`, new Blob([pdCsv], { type: 'text/csv;charset=utf-8' }));
        pdNote = `, ${res.pdEvents.length} PD events`;
      }
      msg.textContent = `Exported ${res.rows} rows${pdNote}.`;
    } catch (e) {
      msg.textContent = e?.message === 'cancelled' ? 'Cancelled.' : `Export failed: ${e?.message || e}`;
    } finally {
      this._export = null;
      go.disabled = false;
      cancel.hidden = true;
    }
  }

  _formatPdCsv(events, t0Us) {
    const rows = events.map((e) => {
      const dec = e.kind === 'msg' ? decodePd(e) : null;
      const tSec = t0Us ? ((e.tUs - t0Us) * 1e-6).toFixed(6) : (e.tUs * 1e-6).toFixed(6);
      const evLabel = e.kind !== 'msg' ? pdEventLabel(e) : '';
      return {
        cells: {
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
        },
      };
    });
    const fields = pdColumns.visible().map((c) => ({ key: c.key, label: c.label, on: true }));
    return formatExport(rows, fields, 'csv');
  }

  dispose() {
    this._unsub?.();
    this._dlg?.close?.();
  }
}
