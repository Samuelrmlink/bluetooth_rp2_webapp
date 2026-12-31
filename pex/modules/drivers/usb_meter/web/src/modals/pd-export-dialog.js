// Dedicated USB PD Export Modal (`PdExportDialog`).
//
// Operates in two context-aware modes:
//   - mode === 'export' (opened from USB-PD Analyzer window):
//       Shows Scope (All visible / Marked rows), Format, Profile header selector + '+',
//       rearrangeable 16-column BlockGroups, and prominent primary 'Export' button
//       that downloads the file and closes.
//   - mode === 'config' (opened from ExportCsvDialog's 'USB PD Export Settings…' button):
//       Stacks over ExportCsvDialog, hides Scope, persists every change immediately to
//       browser localStorage, and labels the primary button 'Close' (no download).

import {
  Dialog,
  createBlockGroups,
  guardTapOnlySelect,
  syncSelectOptions,
  toast,
} from '../host-deps.js';
import { PD_COLUMNS } from '../events-columns.js';
import {
  loadPdExportProfiles,
  savePdExportProfiles,
  createPdExportProfile,
  getActivePdExportProfile,
  resolvePdExportFields,
} from '../export-profiles.js';
import { formatExport, exportFilename, downloadText } from '../pd-export.js';
import { NewProfileDialog } from './new-profile-dialog.js';

let dlgSeq = 0;

const PD_COL_BY_KEY = new Map(PD_COLUMNS.map((c) => [c.key, c]));

export class PdExportDialog {
  constructor(store) {
    this.store = store;
    this.app = store.app;
    this._uid = ++dlgSeq;
    this._mode = 'export';
    this._getRows = null;
    this._onConfigChange = null;
    this._profiles = loadPdExportProfiles();

    const headerCtrl = document.createElement('div');
    headerCtrl.className = 'dlg-header-ctrl';
    headerCtrl.innerHTML = `
      <span class="dim">Profile</span>
      <select data-el="pd-profile-pick" aria-label="USB PD export profile"></select>
      <button type="button" class="pane-btn um-prof-add" data-el="pd-profile-add" title="New USB PD export profile" aria-label="New USB PD export profile">+</button>`;
    this._headerCtrl = headerCtrl;

    const body = document.createElement('div');
    body.className = 'pd-dlg um-exp-body um-pd-exp-body';
    body.innerHTML = `
      <div class="um-row um-exp-fmt-row">
        <label class="pd-field-row"><span>Format</span>
          <select data-el="pd-fmt">
            <option value="csv">CSV</option>
            <option value="tsv">TSV</option>
            <option value="json">JSON</option>
          </select>
        </label>
        <label class="pd-field-row" data-el="pd-scope-row"><span>Scope</span>
          <select data-el="pd-scope">
            <option value="all">All visible rows</option>
            <option value="marked">Marked rows only</option>
          </select>
        </label>
      </div>
      <div data-el="pd-fields-host"></div>
      <div class="um-exp-footer">
        <button type="button" class="pane-btn btn-primary um-exp-go" data-el="pd-primary">Export</button>
        <span class="dim" data-el="pd-msg"></span>
      </div>`;

    this._body = body;
    this._q = (name) => body.querySelector(`[data-el="${name}"]`) || headerCtrl.querySelector(`[data-el="${name}"]`);

    const rawDlg = new Dialog({
      id: `um-pd-export-${this._uid}`,
      title: 'USB PD Export',
      body,
      headerExtra: headerCtrl,
    });
    this._dlg = store.trackDialog
      ? store.trackDialog(this.app?.registerDialog ? this.app.registerDialog(rawDlg) : rawDlg)
      : rawDlg;
    this._dlg._panel?.classList?.add('um-exp-modal', 'um-pd-exp-modal');

    const headerEl = this._dlg._overlay?.querySelector?.('.modal-header') || headerCtrl;
    this._unsubPickGuard = guardTapOnlySelect(this._q('pd-profile-pick'), { nearEl: headerEl });

    const bgFactory = this.app?.ui?.createBlockGroups || createBlockGroups;
    this._groups = bgFactory({
      container: this._q('pd-fields-host'),
      groups: [
        { id: 'export', title: 'Export', accent: 'var(--green)', emptyText: 'Move fields here to include in export' },
        { id: 'unused', title: 'Unused', active: false, emptyText: 'Excluded fields' },
      ],
      items: [],
      onChange: (items) => this._onFieldsChange(items),
    });

    this._newProfDlg = new NewProfileDialog(store, {
      title: 'New USB PD Export Profile',
      onCreate: ({ name, cloneFrom }) => this._createProfile(name, cloneFrom),
    });

    this._wire();
  }

  get isOpen() { return !!this._dlg?.isOpen; }

  _wire() {
    this._q('pd-profile-pick').addEventListener('change', () => {
      const next = this._q('pd-profile-pick').value;
      if (!next || !this._profiles.profiles[next]) return;
      this._profiles = savePdExportProfiles({ ...this._profiles, active: next });
      this._paintProfile();
      this._onConfigChange?.(this._profiles);
    });

    this._q('pd-profile-add').addEventListener('click', () => {
      this._newProfDlg.open({
        existingNames: Object.keys(this._profiles.profiles),
        defaultClone: this._profiles.active,
      });
    });

    this._q('pd-fmt').addEventListener('change', () => {
      this._updateActiveProfile({ format: this._q('pd-fmt').value });
    });

    this._q('pd-scope').addEventListener('change', () => {
      this._updateActiveProfile({ scope: this._q('pd-scope').value });
    });

    this._q('pd-primary').addEventListener('click', () => this._onPrimary());
  }

  _createProfile(name, cloneFrom) {
    const res = createPdExportProfile(this._profiles, { name, cloneFrom });
    if (!res.ok) return res;
    this._profiles = savePdExportProfiles(res.state);
    this._paintProfileList();
    this._paintProfile();
    this._onConfigChange?.(this._profiles);
    return { ok: true, name: res.name };
  }

  _updateActiveProfile(patch) {
    const active = this._profiles.active;
    const cur = getActivePdExportProfile(this._profiles);
    const nextState = {
      ...this._profiles,
      profiles: {
        ...this._profiles.profiles,
        [active]: { ...cur, ...patch },
      },
    };
    this._profiles = savePdExportProfiles(nextState);
    this._onConfigChange?.(this._profiles);
  }

  _onFieldsChange(items) {
    const exportFields = [];
    const unusedFields = [];
    for (const it of items) {
      if (it.group === 'export') exportFields.push(it.id);
      else unusedFields.push(it.id);
    }
    this._updateActiveProfile({ exportFields, unusedFields });
    if (exportFields.length && this._q('pd-msg').textContent) {
      this._q('pd-msg').textContent = '';
    }
  }

  _paintProfileList() {
    const names = Object.keys(this._profiles.profiles);
    const pick = this._q('pd-profile-pick');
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
    const prof = getActivePdExportProfile(this._profiles);
    this._q('pd-fmt').value = prof.format;
    this._q('pd-scope').value = prof.scope;

    const items = [];
    for (const key of prof.exportFields) {
      const col = PD_COL_BY_KEY.get(key);
      if (col) items.push({ id: col.key, group: 'export', label: col.label });
    }
    for (const key of prof.unusedFields) {
      const col = PD_COL_BY_KEY.get(key);
      if (col) items.push({ id: col.key, group: 'unused', label: col.label });
    }
    this._groups.setState({ items });
  }

  open(opts = {}) {
    this._profiles = loadPdExportProfiles();
    this._mode = opts?.mode === 'config' ? 'config' : 'export';
    this._getRows = typeof opts?.getRows === 'function' ? opts.getRows : null;
    this._onConfigChange = typeof opts?.onConfigChange === 'function' ? opts.onConfigChange : null;

    this._dlg.setTitle?.(this._mode === 'config' ? 'USB PD Export Settings' : 'USB PD Export');
    const scopeRow = this._q('pd-scope-row');
    if (scopeRow) scopeRow.hidden = this._mode === 'config';
    const primary = this._q('pd-primary');
    if (primary) primary.textContent = this._mode === 'config' ? 'Close' : 'Export';
    const msg = this._q('pd-msg');
    if (msg) msg.textContent = '';

    this._paintProfileList();
    this._paintProfile();
    this._dlg.open();
  }

  toggle(opts = {}) {
    if (this.isOpen) this.close();
    else this.open(opts);
  }

  close() {
    this._newProfDlg?.close?.();
    this._dlg?.close?.();
  }

  _onPrimary() {
    if (this._mode === 'config') {
      this.close();
      return;
    }
    const prof = getActivePdExportProfile(this._profiles);
    const fields = resolvePdExportFields(prof);
    const msg = this._q('pd-msg');
    if (!fields.length) {
      msg.textContent = 'Move at least one field to Export.';
      return;
    }
    const picked = this._getRows
      ? this._getRows(prof.scope)
      : { rows: [], leftOut: 0 };
    if (!picked?.rows?.length) {
      toast('No rows to export');
      msg.textContent = 'No rows to export.';
      return;
    }
    const filename = exportFilename(prof.format);
    const startJobFn = this.app?.ui?.startJob || (this.app?.startJob ? (title, o) => this.app.startJob(title, o) : null);
    const job = startJobFn ? startJobFn(`Exporting ${filename}`, { progress: 0.25 }) : null;
    try {
      const text = formatExport(picked.rows, fields, prof.format);
      const mime = prof.format === 'json'
        ? 'application/json'
        : prof.format === 'tsv'
          ? 'text/tab-separated-values'
          : 'text/csv';
      downloadText(filename, text, mime);
      job?.done(`Exporting ${filename} · ${picked.rows.length} rows`);
      toast(`Exported ${picked.rows.length} PD rows`);
      this.close();
    } catch (e) {
      const errText = e?.message || String(e || 'Export failed');
      job?.fail(errText);
      msg.textContent = `Export failed: ${errText}`;
    }
  }

  dispose() {
    this._unsubPickGuard?.();
    this._groups?.destroy?.();
    this._newProfDlg?.dispose?.();
    this._dlg?.close?.();
  }
}
