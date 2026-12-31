// Reusable lightweight "New Export Profile" stacking modal used by both
// ExportCsvDialog (Graph LFS2 profiles) and PdExportDialog (USB PD localStorage profiles).

import { Dialog } from '../host-deps.js';

let seq = 0;

export class NewProfileDialog {
  constructor(store, { title = 'New Export Profile', onCreate = null } = {}) {
    this.store = store;
    this.app = store.app;
    this._onCreate = onCreate;
    this._uid = ++seq;
    this._busy = false;

    const body = document.createElement('div');
    body.className = 'pd-dlg um-prof-dlg-body';
    body.innerHTML = `
      <label class="um-prof-field">
        <span class="dim">Profile name</span>
        <input type="text" data-el="prof-name" placeholder="e.g. Lab CSV" autocomplete="off">
      </label>
      <label class="um-prof-field">
        <span class="dim">Start from</span>
        <select data-el="prof-source"></select>
      </label>
      <div class="um-err" data-el="prof-err" hidden></div>
      <div class="um-exp-footer">
        <button type="button" class="pane-btn" data-el="prof-cancel">Cancel</button>
        <button type="button" class="pane-btn btn-primary" data-el="prof-create">Create</button>
      </div>`;

    this._body = body;
    this._q = (name) => body.querySelector(`[data-el="${name}"]`);

    const rawDlg = new Dialog({ id: `um-new-profile-${this._uid}`, title, body });
    this._dlg = store.trackDialog
      ? store.trackDialog(this.app?.registerDialog ? this.app.registerDialog(rawDlg) : rawDlg)
      : rawDlg;
    this._dlg._panel?.classList?.add('um-prof-modal');

    this._q('prof-cancel').addEventListener('click', () => this.close());
    this._q('prof-create').addEventListener('click', () => this._submit());
    this._q('prof-name').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        this._submit();
      }
    });
  }

  get isOpen() { return !!this._dlg?.isOpen; }

  open({ existingNames = [], defaultClone = '' } = {}) {
    const nameIn = this._q('prof-name');
    const srcSel = this._q('prof-source');
    const errEl = this._q('prof-err');

    nameIn.value = '';
    errEl.textContent = '';
    errEl.hidden = true;

    const opts = [];
    const scratch = document.createElement('option');
    scratch.value = '';
    scratch.textContent = 'Start from scratch';
    opts.push(scratch);

    for (const name of existingNames) {
      const o = document.createElement('option');
      o.value = String(name);
      o.textContent = `Clone from: ${name}`;
      opts.push(o);
    }
    srcSel.replaceChildren(...opts);
    srcSel.value = defaultClone && existingNames.includes(defaultClone) ? defaultClone : '';

    this._dlg.open();
    nameIn.focus?.({ preventScroll: true });
  }

  close() {
    this._dlg?.close?.();
  }

  async _submit() {
    if (this._busy) return;
    const nameIn = this._q('prof-name');
    const srcSel = this._q('prof-source');
    const errEl = this._q('prof-err');
    const createBtn = this._q('prof-create');

    const name = String(nameIn.value || '').trim();
    const cloneFrom = String(srcSel.value || '').trim() || null;

    errEl.textContent = '';
    errEl.hidden = true;
    this._busy = true;
    createBtn.disabled = true;

    try {
      const res = await this._onCreate?.({ name, cloneFrom });
      if (!res || res.ok === false) {
        errEl.textContent = res?.error || 'Could not create profile.';
        errEl.hidden = false;
        nameIn.focus?.({ preventScroll: true });
        return;
      }
      this.close();
    } catch (err) {
      errEl.textContent = err?.message || String(err);
      errEl.hidden = false;
    } finally {
      this._busy = false;
      createBtn.disabled = false;
    }
  }

  dispose() {
    this._dlg?.close?.();
  }
}
