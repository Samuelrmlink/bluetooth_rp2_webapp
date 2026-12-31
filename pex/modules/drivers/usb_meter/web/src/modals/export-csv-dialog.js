// Dedicated Graph & Session Export Modal (`ExportCsvDialog`).
//
// Features:
//   - Modal header profile selector + '+' button (matching Settings' mDNS picker)
//     backed by board LFS2 (`cfg/usb_meter_export_profiles.json`) with localStorage cache.
//   - Read-only target header (NO redundant session selector dropdown).
//   - Data Range radios: All Data / Visible Data (greyed out when exporting an unopened SD row).
//   - Format (CSV / TSV / JSON) & 5 Timestamp Formats (UTC ms, UTC ISO, rel ms, rel s, rel hms).
//   - Standard rearrangeable `BlockGroups` (Export / Unused) with unavailable channels greyed out.
//   - Optional chronological USB PD interleaving + 'USB PD Export Settings…' button opening
//     `PdExportDialog` in config mode stacked cleanly on top.
//   - Handles live meter recordings, opened SD sessions, unopened SD rows, and local offline files.

import {
  Dialog,
  createBlockGroups,
  guardTapOnlySelect,
  syncSelectOptions,
} from '../host-deps.js';
import { chunkFromBatch } from '../log/planner.js';
import { TIMESTAMP_FORMATS, runExport, downloadBlob } from '../log/export.js';
import { defaultChannels, decodeSampleBatch, decodePdEvent } from '../protocol.js';
import { buildPdRowCells } from '../pd-export.js';
import {
  GRAPH_EXPORT_CHANNELS,
  normalizeGraphExportProfiles,
  loadGraphExportProfiles,
  saveGraphExportProfiles,
  createGraphExportProfile,
  getActiveGraphExportProfile,
  resolveOrderedGraphChannels,
  getActivePdExportProfile,
  resolvePdExportFields,
} from '../export-profiles.js';
import { NewProfileDialog } from './new-profile-dialog.js';
import { PdExportDialog } from './pd-export-dialog.js';

let dlgSeq = 0;

// Safe upper-bound timestamp (31+ years in µs) well below Number.MAX_SAFE_INTEGER
// so `to + 1` in interval arithmetic never loses integer precision.
const MAX_EXPORT_US = 1e15;

const GRAPH_CH_BY_ID = new Map(GRAPH_EXPORT_CHANNELS.map((c) => [c.id, c]));

function esc(s) {
  return String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
}

function formatButtonLabel(fmt) {
  if (fmt === 'tsv') return 'Export TSV';
  if (fmt === 'json') return 'Export JSON';
  return 'Export CSV';
}

export class ExportCsvDialog {
  constructor(store) {
    this.store = store;
    this.app = store.app;
    this._uid = ++dlgSeq;
    this._target = null;
    this._isCurrentGraph = false;
    this._profiles = normalizeGraphExportProfiles(null);
    this._export = null;
    this._saveTimer = null;
    this._saveDirty = false;
    this._loadSeq = 0;
    this._fallbackPdDlg = null;

    const headerCtrl = document.createElement('div');
    headerCtrl.className = 'dlg-header-ctrl';
    headerCtrl.innerHTML = `
      <span class="dim">Profile</span>
      <select data-el="profile-pick" aria-label="Export profile"></select>
      <button type="button" class="pane-btn um-prof-add" data-el="profile-add" title="New export profile" aria-label="New export profile">+</button>`;
    this._headerCtrl = headerCtrl;

    const tsOpts = TIMESTAMP_FORMATS.map((f) =>
      `<option value="${esc(f.id)}">${esc(f.label)}</option>`).join('');

    const body = document.createElement('div');
    body.className = 'pd-dlg um-exp-body';
    body.innerHTML = `
      <div class="um-exp-target dim" data-el="target-info">Target: —</div>
      <div class="um-row um-exp-range-row">
        <span class="dim">Data Range</span>
        <label class="pd-check um-log-inline"><input type="radio" name="um-exp-range-${this._uid}" value="all" data-el="range-all" checked> <span>All Data</span></label>
        <label class="pd-check um-log-inline" data-el="range-visible-lbl"><input type="radio" name="um-exp-range-${this._uid}" value="visible" data-el="range-visible"> <span>Visible Data</span></label>
      </div>
      <div class="um-row um-exp-fmt-row">
        <label class="pd-field-row"><span>Format</span>
          <select data-el="exp-format">
            <option value="csv">CSV</option>
            <option value="tsv">TSV</option>
            <option value="json">JSON</option>
          </select>
        </label>
        <label class="pd-field-row"><span>Timestamp</span>
          <select data-el="exp-ts">${tsOpts}</select>
        </label>
      </div>
      <div data-el="ch-groups-host"></div>
      <div class="um-exp-pd-box">
        <div class="um-row um-exp-pd-top">
          <label class="pd-check"><input type="checkbox" data-el="exp-pd-interleave"> <span>Include USB PD traffic interleaved between ADC samples</span></label>
          <span class="dim um-exp-pd-hint" data-el="exp-pd-hint" hidden></span>
        </div>
        <div class="um-row um-exp-pd-sub">
          <span class="dim">Interleaved ADC and USB PD rows share one file (may be harder to parse).</span>
          <button type="button" class="pane-btn um-log-small" data-el="exp-pd-cfg">USB PD Export Settings…</button>
        </div>
      </div>
      <div class="um-exp-footer">
        <button type="button" class="pane-btn btn-primary um-exp-go" data-el="exp-go">Export CSV</button>
        <button type="button" class="pane-btn" data-el="exp-cancel" hidden>Cancel</button>
        <span class="dim" data-el="exp-msg"></span>
      </div>`;

    this._body = body;
    this._q = (name) => body.querySelector(`[data-el="${name}"]`) || headerCtrl.querySelector(`[data-el="${name}"]`);

    const rawDlg = new Dialog({
      id: `um-export-csv-${this._uid}`,
      title: 'Export CSV',
      body,
      headerExtra: headerCtrl,
    });
    this._dlg = store.trackDialog
      ? store.trackDialog(this.app?.registerDialog ? this.app.registerDialog(rawDlg) : rawDlg)
      : rawDlg;
    this._dlg._panel?.classList?.add('um-exp-modal');
    this._dlg.onClose = () => { this.flushSave(); };

    const headerEl = this._dlg._overlay?.querySelector?.('.modal-header') || headerCtrl;
    this._unsubPickGuard = guardTapOnlySelect(this._q('profile-pick'), { nearEl: headerEl });

    const bgFactory = this.app?.ui?.createBlockGroups || createBlockGroups;
    this._groups = bgFactory({
      container: this._q('ch-groups-host'),
      groups: [
        { id: 'export', title: 'Export', accent: 'var(--green)', emptyText: 'Move channels here to include in export' },
        { id: 'unused', title: 'Unused', active: false, emptyText: 'Excluded channels' },
      ],
      items: [],
      onChange: (items) => this._onChannelsChange(items),
    });

    this._newProfDlg = new NewProfileDialog(store, {
      title: 'New Export Profile',
      onCreate: ({ name, cloneFrom }) => this._createProfile(name, cloneFrom),
    });

    this._wire();
  }

  get isOpen() { return !!this._dlg?.isOpen; }

  _wire() {
    this._q('profile-pick').addEventListener('change', () => {
      const next = this._q('profile-pick').value;
      if (!next || !this._profiles.profiles[next]) return;
      this._profiles = normalizeGraphExportProfiles({ ...this._profiles, active: next });
      this._paintProfile();
      this._persistProfilesNow();
    });

    this._q('profile-add').addEventListener('click', () => {
      this._newProfDlg.open({
        existingNames: Object.keys(this._profiles.profiles),
        defaultClone: this._profiles.active,
      });
    });

    this._q('exp-format').addEventListener('change', () => {
      const fmt = this._q('exp-format').value;
      this._q('exp-go').textContent = formatButtonLabel(fmt);
      this._updateActiveProfile({ format: fmt });
    });

    this._q('exp-ts').addEventListener('change', () => {
      this._updateActiveProfile({ tsFormat: this._q('exp-ts').value });
    });

    this._q('exp-pd-interleave').addEventListener('change', () => {
      this._updateActiveProfile({ interleavePd: !!this._q('exp-pd-interleave').checked });
    });

    this._q('exp-pd-cfg').addEventListener('click', () => {
      if (typeof this.store.openPdExportDialog === 'function') {
        this.store.openPdExportDialog({ mode: 'config' });
      } else {
        if (!this._fallbackPdDlg) this._fallbackPdDlg = new PdExportDialog(this.store);
        this._fallbackPdDlg.open({ mode: 'config' });
      }
    });

    this._q('exp-go').addEventListener('click', () => this._runExport());
    this._q('exp-cancel').addEventListener('click', () => {
      if (!this._export) return;
      this._export.signal.cancelled = true;
      this._export.job?.request?.();
    });
  }

  _normalizeTarget(target) {
    const t = target || this.store.getSource?.() || null;
    if (!t) return null;
    if (t.kind) return t;
    if (t.session_id) return { kind: 'sd-entry', sdRow: t };
    return t;
  }

  _availableChannelIds() {
    const allIds = GRAPH_EXPORT_CHANNELS.map((c) => c.id);
    const t = this._target;
    if (!t) return new Set(allIds);

    if (t.kind === 'sd-entry') {
      const sdRow = t.sdRow || {};
      if (Array.isArray(sdRow.channels) && sdRow.channels.length) {
        const set = new Set(sdRow.channels.map((c) => c?.id).filter(Boolean));
        if (set.has('vbus') && set.has('ibus')) set.add('energy');
        return set;
      }
      return new Set(allIds);
    }

    const desc = t.desc || null;
    const caps = desc?.caps || null;
    const channels = desc?.channels || t.ring?.channels || null;
    const avail = new Set();

    if (Array.isArray(channels) && channels.length) {
      for (const ch of channels) {
        if (ch?.id) avail.add(ch.id);
      }
      if (avail.has('vbus') && avail.has('ibus')) avail.add('energy');
    } else {
      for (const id of allIds) avail.add(id);
    }

    if (caps) {
      if (caps.cc === false) { avail.delete('cc1'); avail.delete('cc2'); }
      if (caps.dpdm === false) { avail.delete('dp'); avail.delete('dm'); }
    }
    return avail;
  }

  _targetHasPd() {
    const t = this._target;
    if (!t) return false;
    if (t.kind === 'sd-entry') return !!t.sdRow?.has_pd;
    if (t.kind === 'sd') return !!(t.meta?.has_pd || t.desc?.caps?.pd || t.pdRing?.n > 0);
    if (t.kind === 'meter') return !!(t.desc?.caps?.pd || t.pdRing?.n > 0);
    if (t.kind === 'offline') return !!(t.pdRing?.n > 0);
    return false;
  }

  _targetDescription() {
    const t = this._target;
    if (!t) return 'Target: No session available';
    if (t.kind === 'meter') {
      const model = t.desc?.model || 'USB Meter';
      const id = t.desc?.serial || `#${t.devId}`;
      return `Target: Live · ${model} ${id}`;
    }
    if (t.kind === 'sd-entry') {
      const r = t.sdRow || {};
      const who = r.serial || r.model || '';
      const srcTag = r.source && r.source !== 'sd' ? r.source.toUpperCase() : 'SD';
      return `Target: ${srcTag} · ${r.session_id}${who ? ` (${who})` : ''}`;
    }
    if (t.kind === 'sd') {
      const sid = t.sessionId || t.meta?.session_id || t.name || 'session';
      const who = t.serial || t.desc?.serial || t.meta?.serial || '';
      return `Target: SD · ${sid}${who ? ` (${who})` : ''}`;
    }
    return `Target: File · ${t.name || 'Capture'}`;
  }

  async _createProfile(name, cloneFrom) {
    const res = createGraphExportProfile(this._profiles, { name, cloneFrom });
    if (!res.ok) return res;
    this._profiles = res.state;
    this._paintProfileList();
    this._paintProfile();
    await this._persistProfilesNow();
    return { ok: true, name: res.name };
  }

  _updateActiveProfile(patch) {
    const active = this._profiles.active;
    const cur = getActiveGraphExportProfile(this._profiles);
    this._profiles = normalizeGraphExportProfiles({
      ...this._profiles,
      profiles: {
        ...this._profiles.profiles,
        [active]: { ...cur, ...patch },
      },
    });
    this._scheduleSave();
  }

  _onChannelsChange(items) {
    const cur = getActiveGraphExportProfile(this._profiles);
    const wasExport = new Set(cur.exportChannels);
    const exportChannels = [];
    const unusedChannels = [];
    const disabledExport = [];
    const disabledUnused = [];

    for (const it of items) {
      if (it.disabled) {
        if (wasExport.has(it.id)) disabledExport.push(it.id);
        else disabledUnused.push(it.id);
      } else if (it.group === 'export') {
        exportChannels.push(it.id);
      } else {
        unusedChannels.push(it.id);
      }
    }
    exportChannels.push(...disabledExport);
    unusedChannels.push(...disabledUnused);

    this._updateActiveProfile({ exportChannels, unusedChannels });
    if (exportChannels.length && this._q('exp-msg').textContent) {
      this._q('exp-msg').textContent = '';
    }
  }

  _scheduleSave() {
    this._saveDirty = true;
    clearTimeout(this._saveTimer);
    this._saveTimer = setTimeout(() => {
      this._saveTimer = null;
      if (this._saveDirty) this._persistProfilesNow();
    }, 120);
    this._saveTimer.unref?.();
  }

  flushSave() {
    if (this._saveTimer) {
      clearTimeout(this._saveTimer);
      this._saveTimer = null;
    }
    if (this._saveDirty) {
      return this._persistProfilesNow();
    }
    return Promise.resolve(null);
  }

  async _persistProfilesNow() {
    this._saveDirty = false;
    const snap = this._profiles;
    return saveGraphExportProfiles(this.store, snap);
  }

  _paintProfileList() {
    const names = Object.keys(this._profiles.profiles);
    const pick = this._q('profile-pick');
    syncSelectOptions(
      pick,
      names.map((n) => ({ value: n, label: n })),
      this._profiles.active,
    );
    if (pick && pick.value !== this._profiles.active) {
      pick.value = this._profiles.active;
    }
  }

  _paintProfile() {
    const prof = getActiveGraphExportProfile(this._profiles);
    this._q('exp-format').value = prof.format;
    this._q('exp-ts').value = prof.tsFormat;
    this._q('exp-pd-interleave').checked = !!prof.interleavePd;
    this._q('exp-go').textContent = formatButtonLabel(prof.format);

    const avail = this._availableChannelIds();
    const exportItems = [];
    const unusedItems = [];
    const disabledItems = [];

    for (const id of prof.exportChannels) {
      const ch = GRAPH_CH_BY_ID.get(id);
      if (!ch) continue;
      if (avail.has(id)) {
        exportItems.push({ id: ch.id, group: 'export', label: ch.label });
      } else {
        disabledItems.push({
          id: ch.id,
          group: 'unused',
          label: ch.label,
          disabled: true,
          title: 'Channel unavailable on this meter/session',
        });
      }
    }
    for (const id of prof.unusedChannels) {
      const ch = GRAPH_CH_BY_ID.get(id);
      if (!ch) continue;
      if (avail.has(id)) {
        unusedItems.push({ id: ch.id, group: 'unused', label: ch.label });
      } else {
        disabledItems.push({
          id: ch.id,
          group: 'unused',
          label: ch.label,
          disabled: true,
          title: 'Channel unavailable on this meter/session',
        });
      }
    }

    this._groups.setState({ items: [...exportItems, ...unusedItems, ...disabledItems] });
  }

  _paintTarget() {
    this._q('target-info').textContent = this._targetDescription();

    const rangeAll = this._q('range-all');
    const rangeVis = this._q('range-visible');
    const rangeVisLbl = this._q('range-visible-lbl');

    if (this._isCurrentGraph) {
      rangeVis.disabled = false;
      rangeVisLbl.classList.remove('is-disabled');
      rangeVisLbl.title = '';
    } else {
      rangeVis.disabled = true;
      rangeVis.checked = false;
      rangeAll.checked = true;
      rangeVisLbl.classList.add('is-disabled');
      rangeVisLbl.title = 'Open this session in Meter Graph to export Visible Data';
    }

    const hint = this._q('exp-pd-hint');
    if (hint) {
      const hasPd = this._targetHasPd();
      hint.textContent = hasPd ? '' : '(no PD data detected on this session)';
      hint.hidden = hasPd || !this._target;
    }

    this._q('exp-go').disabled = !this._target || !!this._export;
  }

  open(target = this.store.getSource?.(), opts = null) {
    this._target = this._normalizeTarget(target);
    const cur = this.store.getSource?.();
    if (opts && typeof opts.isCurrentGraph === 'boolean') {
      this._isCurrentGraph = opts.isCurrentGraph;
    } else {
      this._isCurrentGraph = !!(this._target && cur && this._target === cur);
    }

    this._q('exp-msg').textContent = '';
    this._q('range-all').checked = true;
    this._q('range-visible').checked = false;

    this._paintTarget();
    this._paintProfileList();
    this._paintProfile();
    this._dlg.open();

    // Load persisted Graph Export Profiles from board LFS2 (with localStorage fallback).
    const seq = ++this._loadSeq;
    loadGraphExportProfiles(this.store)
      .then((loaded) => {
        if (seq !== this._loadSeq || !loaded || this._saveDirty) return;
        this._profiles = loaded;
        this._paintProfileList();
        this._paintProfile();
      })
      .catch(() => {});
  }

  close() {
    this._newProfDlg?.close?.();
    this._dlg?.close?.();
  }

  _makeLogFetcher({ serial, sessionId, source = 'sd', channels, t0Ref, onPage = null }) {
    return async (a, b, sig) => {
      const all = [];
      let cursor = 0;
      for (let page = 0; page < 20000; page++) {
        if (sig?.cancelled) throw new Error('cancelled');
        const res = await this.store._callLogQueryPage({
          serial: serial || '',
          session_id: sessionId || '',
          source,
          t_start_us: a > 0 ? Math.floor(a) : 0,
          t_end_us: b < MAX_EXPORT_US ? Math.ceil(b) : 0,
          max_points: 200,
          cursor,
        }, sig);
        if (res?.__cancelled || res?.cancelled) throw new Error('cancelled');
        const batch = decodeSampleBatch(res, channels);
        if (batch.length) all.push(...batch);
        const totalEst = Number(res?.total || 0);
        const nextCur = Number(res?.cursor_next || 0);
        const done = !res || !!res.done || !nextCur || nextCur <= cursor;
        onPage?.({
          page: page + 1,
          points: all.length,
          total: totalEst,
          cursor: nextCur,
          done,
        });
        if (done) break;
        cursor = nextCur;
      }
      if (!all.length) return null;
      const baseT0 = t0Ref.value || all[0].tUs;
      if (!t0Ref.value) t0Ref.value = baseT0;
      return chunkFromBatch(all, channels, {
        from: all[0].tUs,
        to: all[all.length - 1].tUs + 1,
        t0Us: baseT0,
      });
    };
  }

  _makePdFetcher({ serial, sessionId, source = 'sd', onPage = null }) {
    return async (a, b, sig) => {
      const evs = [];
      let cursor = 0;
      for (let page = 0; page < 20000; page++) {
        if (sig?.cancelled) throw new Error('cancelled');
        const pr = await this.store._callPdQueryPage({
          serial: serial || '',
          session_id: sessionId || '',
          source,
          t_start_us: a > 0 ? Math.floor(a) : 0,
          t_end_us: b < MAX_EXPORT_US ? Math.ceil(b) : 0,
          max_events: 20,
          cursor,
        }, sig);
        if (pr?.__cancelled || pr?.cancelled) throw new Error('cancelled');
        const dec = (Array.isArray(pr?.events) ? pr.events : []).map(decodePdEvent).filter(Boolean);
        if (dec.length) evs.push(...dec);
        const nextCur = Number(pr?.cursor_next || 0);
        const done = !pr || !!pr.done || !nextCur || nextCur <= cursor;
        onPage?.({ page: page + 1, events: evs.length, done });
        if (done) break;
        cursor = nextCur;
      }
      return evs;
    };
  }

  async _runExport() {
    if (this._export || !this._target) return;
    await this.flushSave();

    const msg = this._q('exp-msg');
    const go = this._q('exp-go');
    const cancel = this._q('exp-cancel');
    const prof = getActiveGraphExportProfile(this._profiles);
    const avail = this._availableChannelIds();
    const t = this._target;

    let session = null;
    let channels = null;
    let current = true;
    let from = 0;
    let to = 0;
    let t0Us = 0;
    let baseName = 'usb-meter';
    let fetchRange = null;
    let fetchPd = null;

    const wantVisible = this._isCurrentGraph && !!this._q('range-visible').checked;
    const interleavePd = !!this._q('exp-pd-interleave').checked;
    const pdFields = interleavePd ? resolvePdExportFields(getActivePdExportProfile()) : null;
    const formatPdEvent = interleavePd ? ((ev, ctx) => buildPdRowCells(ev, ctx)) : null;
    const t0Ref = { value: 0 };
    const signal = { cancelled: false };
    let job = null;
    let exportFileName = '';
    const onAdcPage = ({ points, total, cursor, done }) => {
      if (total > 0) {
        const frac = Math.min(0.95, Math.max(0.02, (cursor > 0 ? cursor : points) / total));
        const pct = Math.round(frac * 100);
        const label = `${pct}% · ${points} pts`;
        msg.textContent = `Exporting… ${label}`;
        job?.set(`Exporting ${exportFileName} · ${label}`, frac, { indeterminate: false });
      } else {
        const label = `${points} pts`;
        msg.textContent = `Exporting… ${label}`;
        job?.set(`Exporting ${exportFileName} · ${label}`, done ? 0.92 : null, { indeterminate: !done });
      }
    };
    const onPdPage = ({ events }) => {
      const label = `PD ${events} events`;
      msg.textContent = `Exporting… ${label}`;
      job?.set(`Exporting ${exportFileName} · ${label}`, null, { indeterminate: true });
    };

    if (t.kind === 'sd-entry') {
      const sdRow = t.sdRow;
      if (!sdRow?.session_id) {
        msg.textContent = 'SD session not found.';
        return;
      }
      current = false;
      channels = sdRow.channels || defaultChannels({ cc: true, dpdm: true });
      session = {
        kind: 'sd',
        serial: sdRow.serial || '',
        sessionId: sdRow.session_id,
        meta: sdRow,
      };
      baseName = `${sdRow.serial || 'meter'}-${sdRow.session_id}`.replace(/[^A-Za-z0-9_-]/g, '_');
      const startUs = Number(sdRow.t_start_us || 0);
      const endUs = Number(sdRow.t_end_us || 0)
        || (startUs > 0 && sdRow.dur_us ? startUs + Number(sdRow.dur_us) : MAX_EXPORT_US);
      t0Us = startUs;
      t0Ref.value = startUs;
      from = startUs;
      to = Math.max(startUs, endUs);

      if (typeof this.store._callLogQueryPage === 'function') {
        fetchRange = this._makeLogFetcher({
          serial: sdRow.serial || '',
          sessionId: sdRow.session_id,
          source: sdRow.source || 'sd',
          channels,
          t0Ref,
          onPage: onAdcPage,
        });
      }
      if (interleavePd && typeof this.store._callPdQueryPage === 'function') {
        fetchPd = this._makePdFetcher({
          serial: sdRow.serial || '',
          sessionId: sdRow.session_id,
          source: sdRow.source || 'sd',
          onPage: onPdPage,
        });
      }
    } else if (t.kind === 'sd') {
      session = t;
      current = true;
      channels = session.desc?.channels || defaultChannels({ cc: true, dpdm: true });
      const sdMeta = session.meta || {};
      const sdSerial = session.serial || session.desc?.serial || sdMeta.serial || '';
      const sdSessId = session.sessionId || session.logSessionId || sdMeta.session_id || '';
      const sdSource = sdMeta.source || 'sd';
      baseName = `${sdSerial || 'meter'}-${sdSessId || 'session'}`.replace(/[^A-Za-z0-9_-]/g, '_');
      const startUs = Number(sdMeta.t_start_us || session.captureT0Us || 0);
      const endUs = Number(sdMeta.t_end_us || 0)
        || (startUs > 0 && sdMeta.dur_us ? startUs + Number(sdMeta.dur_us) : MAX_EXPORT_US);
      t0Us = startUs;
      t0Ref.value = startUs;
      from = startUs;
      to = Math.max(startUs, endUs);

      if (wantVisible && this.store.viewWindow?.toUs > this.store.viewWindow?.fromUs) {
        from = Math.max(0, Math.floor(this.store.viewWindow.fromUs));
        to = Math.ceil(this.store.viewWindow.toUs);
      }
      if (typeof this.store._callLogQueryPage === 'function') {
        fetchRange = this._makeLogFetcher({
          serial: sdSerial,
          sessionId: sdSessId,
          source: sdSource,
          channels,
          t0Ref,
          onPage: onAdcPage,
        });
      }
      if (interleavePd && typeof this.store._callPdQueryPage === 'function') {
        fetchPd = this._makePdFetcher({
          serial: sdSerial,
          sessionId: sdSessId,
          source: sdSource,
          onPage: onPdPage,
        });
      }
    } else {
      // Live meter (`kind === 'meter'`) or local offline capture (`kind === 'offline'`)
      session = t;
      current = true;
      channels = session.desc?.channels || session.ring?.channels || defaultChannels(session.desc?.caps || {});
      baseName = (session.desc?.serial || session.desc?.model || session.name || 'meter')
        .replace(/[^A-Za-z0-9_-]/g, '_');
      const ringFirst = session.ring?.n ? session.ring.timeAt(0) : 0;
      const ringLast = session.ring?.n ? session.ring.timeAt(session.ring.n - 1) : 0;
      t0Us = Number(session.desc?.logTStartUs || session.captureT0Us || ringFirst || 0);
      t0Ref.value = t0Us;
      from = t0Us || ringFirst;
      to = Math.max(
        from,
        Number(session.desc?.logTEndUs || 0),
        Number(session.lastLiveUs || 0),
        ringLast,
      );

      if (wantVisible && this.store.viewWindow?.toUs > this.store.viewWindow?.fromUs) {
        from = Math.max(0, Math.floor(this.store.viewWindow.fromUs));
        to = Math.ceil(this.store.viewWindow.toUs);
      }

      if (session.kind === 'meter' && this.store.isSessionLogged?.(session)) {
        const serial = session.desc?.serial || '';
        const sessionId = session.logSessionId || session.desc?.logSessionId || '';
        if (typeof this.store._callLogQueryPage === 'function') {
          fetchRange = this._makeLogFetcher({
            serial,
            sessionId,
            source: 'sd',
            channels,
            t0Ref,
            onPage: onAdcPage,
          });
        }
        if (interleavePd && session.desc?.caps?.pd && typeof this.store._callPdQueryPage === 'function') {
          fetchPd = this._makePdFetcher({ serial, sessionId, source: 'sd', onPage: onPdPage });
        }
      }
    }

    const orderedChannels = resolveOrderedGraphChannels(prof, channels).filter((c) => avail.has(c.id));
    if (!orderedChannels.length) {
      msg.textContent = 'Move at least one channel to Export.';
      return;
    }

    const ext = prof.format === 'tsv' ? 'tsv' : prof.format === 'json' ? 'json' : 'csv';
    exportFileName = `${baseName}.${ext}`;
    const startJobFn = this.app?.ui?.startJob || (this.app?.startJob ? (title, o) => this.app.startJob(title, o) : null);
    job = startJobFn ? startJobFn(`Exporting ${exportFileName}`, {
      onAbort: () => { signal.cancelled = true; },
    }) : null;
    this._export = { signal, job };
    go.disabled = true;
    cancel.hidden = false;
    msg.textContent = 'Exporting…';

    try {
      const res = await runExport({
        session,
        channels,
        from,
        to,
        t0Us,
        orderedChannels,
        format: prof.format,
        tsFormat: prof.tsFormat,
        interleavePd,
        pdFields,
        formatPdEvent,
        current,
        fetchRange,
        fetchPd,
        wantPd: false,
        signal,
        onProgress: (p) => {
          const frac = Math.min(0.99, Math.max(0, p.done / Math.max(1, p.total)));
          const pct = Math.round(frac * 100);
          msg.textContent = `Exporting… ${pct}% (${p.fetched} fetched, ${p.cached} cached)`;
          job?.set(`Exporting ${exportFileName} · ${pct}%`, frac);
        },
      });
      if (signal.cancelled) throw new Error('cancelled');
      downloadBlob(`${baseName}.${res.ext}`, res.blob);
      msg.textContent = `Exported ${res.rows} rows (${res.ext.toUpperCase()}).`;
      job?.done(`Exporting ${baseName}.${res.ext} · ${res.rows} rows`);
    } catch (e) {
      if (signal.cancelled || e?.message === 'cancelled') {
        msg.textContent = 'Cancelled.';
        job?.aborted();
      } else {
        const errText = e?.message || String(e || 'Export failed');
        msg.textContent = `Export failed: ${errText}`;
        job?.fail(errText);
      }
    } finally {
      this._export = null;
      go.disabled = !this._target;
      cancel.hidden = true;
    }
  }

  dispose() {
    this.flushSave();
    this._unsubPickGuard?.();
    this._groups?.destroy?.();
    this._newProfDlg?.dispose?.();
    this._fallbackPdDlg?.dispose?.();
    this._dlg?.close?.();
  }
}
