// Settings -> Web assets. Packages the BTGW host serves from this machine,
// plus a zip import. A page served by the board itself has no /api/host/apps;
// the section says so and does not pretend the upload landed on the board.

import { makeSection, setNote, button } from './common.js';

const SECTION = 'sect-assets';

export class AssetsSection {
  constructor(app) {
    this.app = app;
    this.id = SECTION;
    const d = makeSection(SECTION, 'Web assets', `
      <div class="dim">Apps embedded in the BTGW host, and packages imported on this machine. They are served from the host, not stored on the board.</div>
      <div id="asset-list" class="dim"></div>
      <div class="row" id="asset-actions"></div>
      <div id="asset-note" class="dim"></div>
    `);
    this._list = d.querySelector('#asset-list');
    this._note = d.querySelector('#asset-note');
    this._actions = d.querySelector('#asset-actions');
    this._file = document.createElement('input');
    this._file.type = 'file';
    this._file.accept = '.zip,application/zip';
    this._file.hidden = true;
    this._file.addEventListener('change', () => {
      const file = this._file.files && this._file.files[0];
      this._file.value = '';
      if (file) this._import(file);
    });
    this._importBtn = button('Import zip', () => this._file.click());
    this._actions.append(this._importBtn, this._file);
    d.addEventListener('toggle', () => {
      if (d.open) this.refresh();
    });
  }

  async refresh() {
    let res;
    try {
      res = await fetch('/api/host/apps', { cache: 'no-store' });
    } catch {
      setNote(this._note, 'Could not reach the BTGW host.', true);
      return;
    }
    let data = null;
    try {
      data = await res.json();
    } catch {
      data = null;
    }
    if (!res.ok || !data || data.ok === false) {
      this._list.textContent = '';
      this._importBtn.disabled = true;
      setNote(this._note, 'Import is available when this page is served by the BTGW host.');
      return;
    }
    this._importBtn.disabled = false;
    setNote(this._note, '');
    this._draw(data.apps || []);
  }

  _draw(apps) {
    this._list.replaceChildren();
    if (!apps.length) {
      this._list.textContent = 'No web apps on this host yet.';
      return;
    }
    for (const app of apps) {
      const row = document.createElement('div');
      row.className = 'row';
      const label = document.createElement('span');
      const name = app.label || app.id;
      const where = app.source === 'imported' ? 'imported' : 'embedded';
      label.textContent = `${name} — ${where}`;
      row.appendChild(label);
      if (app.href) {
        const link = document.createElement('a');
        link.href = app.href;
        link.textContent = 'Open';
        row.appendChild(link);
      }
      if (app.source === 'imported') {
        row.appendChild(button('Remove', () => this._remove(app.id)));
      }
      this._list.appendChild(row);
    }
  }

  async _import(file) {
    setNote(this._note, `Importing ${file.name}…`);
    let res;
    try {
      res = await fetch(`/api/host/apps?name=${encodeURIComponent(file.name)}`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/zip' },
        body: file,
      });
    } catch {
      setNote(this._note, 'Could not reach the BTGW host.', true);
      return;
    }
    let data = null;
    try {
      data = await res.json();
    } catch {
      data = null;
    }
    if (!res.ok || !data || data.ok === false) {
      setNote(this._note, data?.error || `Import failed (HTTP ${res.status})`, true);
      return;
    }
    setNote(this._note, `Imported ${data.label || data.id}.`);
    this.app._scanLaunchers?.();
    this.refresh();
  }

  async _remove(id) {
    let res;
    try {
      res = await fetch(`/api/host/apps/${encodeURIComponent(id)}`, { method: 'DELETE' });
    } catch {
      setNote(this._note, 'Could not reach the BTGW host.', true);
      return;
    }
    let data = null;
    try {
      data = await res.json();
    } catch {
      data = null;
    }
    if (!res.ok || !data || data.ok === false) {
      setNote(this._note, data?.error || `Remove failed (HTTP ${res.status})`, true);
      return;
    }
    setNote(this._note, `Removed ${id}.`);
    this.app._scanLaunchers?.();
    this.refresh();
  }
}
