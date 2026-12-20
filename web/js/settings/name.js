// Settings -> Name. The board's mDNS hostname, stored in cfg/hostname.json.
// With no file, the firmware keeps the name it was built with. A saved name
// is loaded from LittleFS on the next boot and announced as <name>.local.
import { makeSection, kvRows, setNote, PolledSection } from './common.js';
import { showTabName } from '../tabtitle.js';

// Same label the firmware accepts: letters, digits, and hyphens. The board
// folds capitals to lower case. An underscore is not a hostname.
export function hostnameError(name) {
  const s = (name || '').trim();
  if (!s) return 'Enter a name.';
  if (s.length > 63 || s[0] === '-' || !/^[A-Za-z0-9-]+$/.test(s)) {
    return 'Use letters, digits, and hyphens.';
  }
  return '';
}

export function hostnameStored(source) {
  return source === 'file' ? 'cfg/hostname.json' : 'Built-in default';
}

export class NameSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-name', Infinity);
    const d = makeSection(this.id, 'Name', `
      <div class="kv-list name-status"></div>
      <form class="row name-form">
        <label for="host-name">Hostname</label>
        <input id="host-name" class="name-input" type="text" spellcheck="false" autocomplete="off" maxlength="63">
        <button type="submit" class="pane-btn">Save</button>
      </form>
      <div class="dim name-note"></div>
      <div class="dim">Letters, digits, and hyphens. Save writes cfg/hostname.json. The board loads that file on boot. With no file, it keeps the name it was built with.</div>`);
    d.hidden = true;
    this._status = d.querySelector('.name-status');
    this._name = d.querySelector('#host-name');
    this._note = d.querySelector('.name-note');
    d.querySelector('.name-form').addEventListener('submit', (e) => {
      e.preventDefault();
      this._save(this._name.value);
    });
  }

  async _save(name) {
    const why = hostnameError(name);
    if (why) { setNote(this._note, why, true); return; }
    try {
      const r = await this.ws.call('mdns.hostname', { name: name.trim() });
      if (document.activeElement !== this._name && r.name) this._name.value = r.name;
      setNote(this._note, r.name ? `Saved. This board is ${r.name}.local` : 'Saved.');
      // Renamed the board serving this page (not a peer picked in Settings): the tab follows.
      if (r.name && this.ws === this.app.ws) showTabName(r.name);
    } catch (e) {
      setNote(this._note, e.message, true);
    }
    this.soon();
  }

  async poll() {
    const st = await this.ws.call('mdns.hostname');
    kvRows(this._status, [
      ['Address', st.fqdn || (st.name ? `${st.name}.local` : null)],
      ['Stored', hostnameStored(st.source)],
    ]);
    if (document.activeElement !== this._name && st.name) this._name.value = st.name;
  }
}
