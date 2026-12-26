// Settings -> LAN peers: enable/disable outbound mDNS peer discovery
// (cfg/peers.json) and show currently discovered BTGW boards on the LAN.
import { makeSection, kvRows, setNote, PolledSection } from './common.js';
import { compareVersions } from '../uihost.js';

function peerUrl(p, fallbackMeta) {
  const ip = p.ip || (Array.isArray(p.ips) && p.ips[0]) || fallbackMeta?.ip || '';
  if (!ip) return '';
  const port = Number(p.port || fallbackMeta?.port || 80);
  return port && port !== 80 ? `http://${ip}:${port}/` : `http://${ip}/`;
}

export class PeersSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-peers', 15000, {
      topics: ['mdns.peer'],
      interest: ['mdns'],
    });
    const d = makeSection(this.id, 'LAN peers', `
      <div class="row">
        <label><input type="checkbox" id="peers-enabled"> Discover other BTGW boards on LAN (mDNS)</label>
      </div>
      <div class="kv-list peers-status"></div>
      <div class="peers-list"></div>
      <div class="row">
        <button type="button" class="pane-btn peers-scan-btn">Scan now</button>
      </div>
      <div class="dim peers-note"></div>
      <div class="dim">Stored in cfg/peers.json. Turning this off stops outbound mDNS peer queries and closes peer links while keeping this board reachable at its .local address.</div>`);
    d.hidden = true;
    this._chk = d.querySelector('#peers-enabled');
    this._status = d.querySelector('.peers-status');
    this._list = d.querySelector('.peers-list');
    this._scan = d.querySelector('.peers-scan-btn');
    this._note = d.querySelector('.peers-note');
    this._saving = false;
    this._chk.addEventListener('change', () => this._toggle(this._chk.checked));
    this._scan.addEventListener('click', () => this._scanNow());
  }

  onDevice() {
    setNote(this._note, '');
    this.soon();
  }

  _syncUi(enabled, peers) {
    const on = enabled !== false;
    if (!this._saving) this._chk.checked = on;
    this._scan.disabled = !on;
    const list = Array.isArray(peers) ? peers.filter((p) => p && !p.self && p.name) : [];
    const names = list.map((p) => p.name);
    kvRows(this._status, [
      ['Discovery', on ? 'Enabled' : 'Disabled'],
      ['Peers', !on ? '—' : names.length ? `${names.length} (${names.join(', ')})` : 'None'],
    ]);
    this._renderPeerList(on ? list : []);
  }

  _renderPeerList(list) {
    if (!this._list) return;
    if (!list.length) {
      this._list.replaceChildren();
      return;
    }
    const localVer = String(globalThis.btgwPack?.appVersion || this.app.sysInfo?.version || '').trim();
    const frag = document.createDocumentFragment();
    for (const p of list) {
      const peerRow = this.app.peerHost?.peers?.get?.(p.name);
      const tableMeta = this.app.peerHost?._table?.[p.name];
      const peerVer = String(peerRow?.version || peerRow?.info?.version || p.version || '').trim();
      const effectiveLocal = String(peerRow?.localVersion || localVer).trim();
      const newer = peerRow?.newerThanLocal ?? !!(peerVer && effectiveLocal && compareVersions(peerVer, effectiveLocal) > 0);
      const url = peerUrl(p, tableMeta);

      const row = document.createElement('div');
      row.className = 'row peer-entry';

      const nameEl = document.createElement('span');
      nameEl.className = 'peer-name';
      nameEl.textContent = p.name;
      row.appendChild(nameEl);

      if (peerVer) {
        const verEl = document.createElement('span');
        verEl.className = 'dim peer-ver';
        verEl.textContent = `v${peerVer.replace(/^v/i, '')}`;
        row.appendChild(verEl);
      }

      if (newer && url) {
        const link = document.createElement('a');
        link.className = 'pane-btn peer-newer-ui';
        link.href = url;
        link.target = '_blank';
        link.rel = 'noopener noreferrer';
        link.textContent = 'Newer UI ↗';
        link.title = `Peer is v${peerVer.replace(/^v/i, '')} (this page is v${effectiveLocal.replace(/^v/i, '')}) — open ${url}`;
        row.appendChild(link);
      }

      frag.appendChild(row);
    }
    this._list.replaceChildren(frag);
  }

  async _toggle(on) {
    this._saving = true;
    this._scan.disabled = !on;
    setNote(this._note, on ? 'Enabling peer discovery…' : 'Disabling peer discovery…');
    try {
      const r = await this.ws.call('mdns.peers_config', { enabled: on });
      const actual = r?.enabled !== false;
      this._chk.checked = actual;
      this._scan.disabled = !actual;
      if (this.ws === this.app.ws) {
        this.app.peerHost?.setEnabled?.(actual);
      }
      setNote(this._note, actual ? 'Peer discovery enabled.' : 'Peer discovery disabled.');
      if (!actual) this._syncUi(false, []);
    } catch (e) {
      this._chk.checked = !on;
      this._scan.disabled = on;
      setNote(this._note, e.message, true);
    } finally {
      this._saving = false;
    }
    this.soon();
  }

  async _scanNow() {
    setNote(this._note, 'Scanning LAN…');
    try {
      const r = await this.ws.call('mdns.browse');
      this._syncUi(r?.enabled, r?.peers);
      setNote(this._note, r?.enabled === false ? 'Peer discovery is disabled.' : 'Scan sent.');
    } catch (e) {
      setNote(this._note, e.message, true);
    }
    this.soon();
  }

  async poll() {
    const r = await this.ws.call('mdns.peers');
    let enabled = r?.enabled;
    if (typeof enabled !== 'boolean') {
      try {
        const c = await this.ws.call('mdns.peers_config');
        if (typeof c?.enabled === 'boolean') enabled = c.enabled;
      } catch {
        enabled = true;
      }
    }
    this._syncUi(enabled, r?.peers);
    if (this.ws === this.app.ws && typeof enabled === 'boolean' && this.app.peerHost) {
      if (this.app.peerHost.enabled !== enabled) this.app.peerHost.setEnabled(enabled);
    }
  }
}
