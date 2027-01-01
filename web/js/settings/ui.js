// Settings -> UI: how the workspace is arranged, and editor preferences.
// The arrangement is also on the toolbar; app.syncLayoutButtons() keeps the
// two in step through syncLayout().
const SECTION = 'sect-ui';

export class UiSection {
  constructor(app, settings) {
    this.app = app;
    this.settings = settings;
    this.id = SECTION;
    const d = document.createElement('details');
    d.className = 'sect';
    d.id = SECTION;
    d.innerHTML = `
      <summary>UI &amp; Transfers</summary>
      <div class="sect-body">
        <div class="row">
          <label for="layout-mode">Arrangement</label>
          <select id="layout-mode">
            <option value="auto">Auto</option>
            <option value="side">Side by side — root split horizontal</option>
            <option value="stack">Top / bottom — root split vertical</option>
            <option value="tabs">One at a time</option>
          </select>
        </div>
        <div class="dim">Auto follows the screen: side by side in landscape, top/bottom in
          portrait, one at a time when there isn't room for two.</div>
        <hr>
        <div class="row">
          <label><input type="checkbox" id="pref-vim"> Vim keys in the editor</label>
        </div>
        <div class="dim">Normal, insert and visual modes with the everyday motions and
          operators. Off, the editor behaves like a plain text editor.</div>
        <hr>
        <div class="row">
          <label><input type="checkbox" id="pref-http-bulk"> Use HTTP instead of WebSocket for bulk transfers &amp; assets</label>
        </div>
        <div class="dim">Off (default) reuses the existing WebSocket (with adaptive pipelining)
          to save TCP sockets and RAM on the board; on uses bounded HTTP Range slices for faster
          large downloads and peer assets on LAN.</div>
        <hr>
        <div class="row">
          <label><input type="checkbox" id="pref-ops-open-start"> Open Operations modal when an operation starts</label>
        </div>
        <div class="row">
          <label><input type="checkbox" id="pref-ops-open-finish"> Open Operations modal when an operation finishes</label>
        </div>
        <div class="row">
          <label><input type="checkbox" id="pref-ops-auto-dismiss"> Auto-dismiss Operations modal when opened automatically</label>
          <select id="pref-ops-dismiss-sec" aria-label="Auto-dismiss delay">
            <option value="2">2 s</option>
            <option value="3">3 s</option>
            <option value="4">4 s</option>
            <option value="5">5 s</option>
            <option value="8">8 s</option>
            <option value="10">10 s</option>
            <option value="15">15 s</option>
          </select>
        </div>
        <div class="dim">Auto-dismiss closes the Operations modal after all tasks finish, only
          when it opened automatically. Manually opened Operations modals stay open.</div>
      </div>`;
    document.getElementById('settings-body').appendChild(d);
    this._mode = d.querySelector('#layout-mode');
    this._mode.addEventListener('change', () => app.setLayoutMode(this._mode.value));
    this._vim = d.querySelector('#pref-vim');
    this._vim.checked = app.prefs.vim;
    this._vim.addEventListener('change', () => app.setPref('vim', this._vim.checked));
    this._httpBulk = d.querySelector('#pref-http-bulk');
    this._httpBulk.checked = !!app.prefs.preferHttpBulk;
    this._httpBulk.addEventListener('change', () => app.setPref('preferHttpBulk', this._httpBulk.checked));
    this._opsOpenStart = d.querySelector('#pref-ops-open-start');
    this._opsOpenStart.checked = app.prefs.opsAutoOpenStart !== false;
    this._opsOpenStart.addEventListener('change', () => app.setPref('opsAutoOpenStart', this._opsOpenStart.checked));
    this._opsOpenFinish = d.querySelector('#pref-ops-open-finish');
    this._opsOpenFinish.checked = !!app.prefs.opsAutoOpenFinish;
    this._opsOpenFinish.addEventListener('change', () => app.setPref('opsAutoOpenFinish', this._opsOpenFinish.checked));
    this._opsAutoDismiss = d.querySelector('#pref-ops-auto-dismiss');
    this._opsAutoDismiss.checked = !!app.prefs.opsAutoDismiss;
    this._opsDismissSec = d.querySelector('#pref-ops-dismiss-sec');
    this._opsDismissSec.value = String(app.prefs.opsAutoDismissSec || 4);
    this._opsDismissSec.disabled = !this._opsAutoDismiss.checked;
    this._opsAutoDismiss.addEventListener('change', () => {
      this._opsDismissSec.disabled = !this._opsAutoDismiss.checked;
      app.setPref('opsAutoDismiss', this._opsAutoDismiss.checked);
    });
    this._opsDismissSec.addEventListener('change', () => {
      app.setPref('opsAutoDismissSec', Number(this._opsDismissSec.value) || 4);
    });
  }

  syncLayout() {
    if (this._mode.value !== this.app.layoutMode) this._mode.value = this.app.layoutMode;
  }
}
