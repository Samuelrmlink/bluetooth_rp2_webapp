// Settings -> WiFi. Every wifi.* op is asynchronous on the device -- nothing
// touches the radio from inside a request -- so a join or a scan is
// "accepted", and this section learns the outcome by polling wifi.status.
// Networks heard are merged across sweeps and forgotten after 30 s unseen,
// because wifi.scan_results only holds the latest sweep.
import { makeSection, kvRows, button, setNote, PolledSection } from './common.js';

const AP_TTL_MS = 30000;

function bars(rssi) {
  if (typeof rssi !== 'number') return '';
  return rssi >= -55 ? '▂▄▆█' : rssi >= -65 ? '▂▄▆_' : rssi >= -75 ? '▂▄__' : '▂___';
}

// A 169.254 address is AutoIP. The station is joined, and DHCP has not
// given it a lease. `addressing` is null when there is nothing to report.
export function wifiFacts(st) {
  const ip = st?.ip && st.ip !== '0.0.0.0' ? st.ip : '';
  const ll = ip.startsWith('169.254.');
  const sta = st?.mode === 'sta' || st?.mode === 'apsta';
  const leased = sta && ip && !ll;
  return {
    state: leased ? `joined ${st.ssid || ''}`.trim()
      : sta && ll ? `joined ${st.ssid || ''}, no DHCP lease`.trim()
      : st?.ap ? 'hotspot only'
      : (st?.mode || 'idle'),
    address: leased || ll ? ip : null,
    addressing: leased ? 'DHCP lease' : ll ? 'link-local, still asking for a lease' : null,
  };
}

export function wifiCoexSupported(st) {
  return typeof st?.coex === 'string' && st.coex.length > 0;
}

// Compute LAN Web UI handoff URLs once Wi-Fi has a leased IP or mDNS hostname. Pure; tested.
export function lanUiTargets(st, sysInfo = null, loc = typeof location !== 'undefined' ? location : null) {
  const fact = wifiFacts(st);
  const ip = fact.address && !fact.address.startsWith('169.254.') ? fact.address : '';
  const hostRaw = String(sysInfo?.hostname || '').trim().replace(/\.local\.?$/i, '');
  const mdns = hostRaw ? `${hostRaw}.local` : '';
  if (!ip && !mdns) return null;
  const isLite = sysInfo?.assets === 0;
  const ipUrl = ip ? `http://${ip}/` : null;
  const mdnsUrl = mdns ? `http://${mdns}/` : null;
  const originBase = loc ? `${loc.origin}${loc.pathname}` : '/';
  const targetHost = ip || mdns;
  const liteUrl = `${originBase}?host=${encodeURIComponent(targetHost)}`;
  const primaryUrl = isLite ? liteUrl : (mdnsUrl || ipUrl);
  const label = isLite
    ? `Switch to LAN WS (${targetHost})`
    : `Open ${mdns || ip} ↗`;
  return { ip, mdns, ipUrl, mdnsUrl, liteUrl, primaryUrl, label, isLite };
}

export class WifiSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-wifi', 15000, {
      topics: ['wifi.state', 'wifi.scan_done'],
      interest: ['net'],
    });
    this.seen = new Map();
    this.saved = [];
    const d = makeSection(this.id, 'WiFi', `
      <div class="kv-list w-status"></div>
      <div class="row w-lan-handoff" hidden></div>
      <div class="err w-error" hidden></div>
      <hr>
      <div class="row"><label for="w-mode">Mode</label>
        <select id="w-mode">
          <option value="auto">Auto (join known, else hotspot)</option>
          <option value="sta">Station only</option>
          <option value="ap">Hotspot only</option>
          <option value="both">Station and hotspot</option>
          <option value="off">Off</option>
        </select></div>
      <div class="w-coex" hidden>
      <div class="row"><label for="w-coex">Bluetooth during join</label>
        <select id="w-coex">
          <option value="window">Pause Bluetooth links</option>
          <option value="live">Keep Bluetooth links up</option>
        </select></div>
      <div class="dim">How WiFi rejoins while Bluetooth devices are connected. Pause:
        the links drop for the join (up to 30 s) and then reconnect. Keep up: the join
        runs alongside them; only a Bluetooth scan makes it wait. Saved on the device.</div>
      </div>
      <hr>
      <div class="row"><strong>Networks in range</strong><span class="spacer"></span><button type="button" class="pane-btn w-scan">Scan</button></div>
      <div class="kv-list w-aps"></div>
      <form class="row w-join">
        <input class="w-ssid" type="text" placeholder="SSID" spellcheck="false" autocomplete="off">
        <input class="w-psk" type="password" placeholder="password" autocomplete="off">
        <button type="submit" class="pane-btn">Join</button>
      </form>
      <div class="dim w-note"></div>
      <hr>
      <div class="row"><strong>Saved networks</strong></div>
      <div class="kv-list w-saved"></div>
      <hr>
      <div class="row"><strong>Fallback hotspot</strong></div>
      <form class="row w-ap">
        <input class="w-ap-ssid" type="text" placeholder="hotspot SSID" spellcheck="false" autocomplete="off">
        <input class="w-ap-psk" type="text" placeholder="hotspot password" spellcheck="false" autocomplete="off">
        <button type="submit" class="pane-btn">Save</button>
      </form>`);
    const q = (s) => d.querySelector(s);
    Object.assign(this, {
      _status: q('.w-status'), _lanBox: q('.w-lan-handoff'), _error: q('.w-error'), _mode: q('#w-mode'), _coex: q('#w-coex'),
      _coexBlock: q('.w-coex'), _aps: q('.w-aps'),
      _saved: q('.w-saved'), _note: q('.w-note'), _ssid: q('.w-ssid'), _psk: q('.w-psk'),
      _apSsid: q('.w-ap-ssid'), _apPsk: q('.w-ap-psk'),
    });
    this._mode.addEventListener('change', () => this._call('wifi.mode', { mode: this._mode.value }, `mode ${this._mode.value}`));
    this._coex.addEventListener('change', () => this._call('wifi.mode', { coex: this._coex.value },
      this._coex.value === 'live' ? 'joins keep Bluetooth links up' : 'joins pause Bluetooth links'));
    q('.w-scan').addEventListener('click', () => this._scan());
    q('.w-join').addEventListener('submit', (e) => { e.preventDefault(); this._join(this._ssid.value.trim(), this._psk.value); });
    q('.w-ap').addEventListener('submit', (e) => {
      e.preventDefault();
      this._call('wifi.ap', { ssid: this._apSsid.value, psk: this._apPsk.value }, 'hotspot saved');
    });
  }

  // The coexistence choice is only supported by firmwares that report st.coex
  // in wifi.status (CYW43439 Pico builds). Start hidden until poll() confirms it.
  onDevice() {
    this._coexBlock.hidden = true;
  }

  async _scan() {
    try {
      const r = await this.ws.call('wifi.scan', {});
      const started = r && (r.started || r.scanning);
      setNote(this._note, started ? 'scanning…' : 'scan did not start', !started);
    } catch (e) {
      setNote(this._note, `wifi.scan: ${e.message}`, true);
    }
    this.soon();
  }

  async _call(op, params, note) {
    try {
      await this.ws.call(op, params);
      setNote(this._note, note);
    } catch (e) {
      setNote(this._note, `${op}: ${e.message}`, true);
    }
    this.soon();
  }

  _join(ssid, psk) {
    if (!ssid) { setNote(this._note, 'enter an SSID', true); return; }
    // "Joining", not "joined": the device answers before the radio has done
    // anything; the status poll says how it went.
    this._call('wifi.connect', psk ? { ssid, psk } : { ssid }, `asked to join ${ssid}…`);
  }

  async poll() {
    const [st, res, nets] = await Promise.all([
      this.ws.call('wifi.status'),
      this.ws.call('wifi.scan_results').catch(() => ({ aps: [] })),
      this.ws.call('wifi.networks').catch(() => ({ networks: [] })),
    ]);
    const fact = wifiFacts(st);
    kvRows(this._status, [
      ['State', fact.state],
      ['Address', fact.address],
      ['Addressing', fact.addressing],
      ['Mode', `${st.mode}${st.want && st.want !== st.mode ? ` (want ${st.want})` : ''}`],
      ['Radio', st.driver ? 'up' : 'down'],
      ['Hotspot', st.ap ? `up · ${st.ap_ip} · ${st.ap_clients ?? 0} client(s)` : 'down'],
      ['Last join', st.last_join_ms ? `${(st.last_join_ms / 1000).toFixed(1)} s with ${st.last_join_links ?? 0} Bluetooth link(s) up` : null],
    ]);
    this._error.hidden = !st.error;
    this._error.textContent = st.error ? `last error: ${st.error}` : '';
    this._renderLanHandoff(st);
    this.app?.updateLanLink?.(st);
    if (document.activeElement !== this._mode && st.want) this._mode.value = st.want;
    const hasCoex = wifiCoexSupported(st);
    this._coexBlock.hidden = !hasCoex;
    if (hasCoex && document.activeElement !== this._coex) this._coex.value = st.coex;
    if (document.activeElement !== this._apSsid) this._apSsid.value = st.ap_ssid || '';
    if (document.activeElement !== this._apPsk) this._apPsk.value = st.ap_psk || '';

    const now = Date.now();
    for (const ap of res.aps || []) this.seen.set(ap.ssid, { ...ap, seen: now });
    for (const [k, ap] of this.seen) if (now - ap.seen > AP_TTL_MS) this.seen.delete(k);
    this.saved = nets.networks || [];
    // The device says whether it knows a network (`known`); a name match
    // against the saved list is only the fallback for a reply without it.
    const isSaved = (ssid) => this.seen.get(ssid)?.known ?? this.saved.some((n) => n.ssid === ssid);

    const aps = [...this.seen.values()].sort((a, b) => (b.rssi ?? -99) - (a.rssi ?? -99));
    this._aps.replaceChildren(...aps.flatMap((ap) => {
      const k = document.createElement('div');
      k.className = 'k';
      k.textContent = `${bars(ap.rssi)} ${ap.ssid}`;
      const v = document.createElement('div');
      v.className = 'v';
      // scan_results names them chan/auth; print only what the reply has.
      const meta = [`${ap.rssi} dBm`, ap.chan != null ? `ch ${ap.chan}` : null, ap.auth && ap.auth !== 'unknown' ? ap.auth : null,
        isSaved(ap.ssid) ? 'saved' : null].filter(Boolean).join(' · ');
      v.append(`${meta} `,
        button(isSaved(ap.ssid) ? 'Join' : 'Use', () => {
          this._ssid.value = ap.ssid;
          if (isSaved(ap.ssid)) this._join(ap.ssid);
          else this._psk.focus();
        }));
      return [k, v];
    }));
    if (!aps.length) this._aps.textContent = st.scanning ? 'scanning…' : 'nothing heard yet — press Scan';
    this.every = st.scanning ? 4000 : 15000;

    this._saved.replaceChildren(...this.saved.flatMap((n) => {
      const k = document.createElement('div');
      k.className = 'k';
      k.textContent = n.ssid;
      const v = document.createElement('div');
      v.className = 'v';
      v.append(button('Join', () => this._join(n.ssid)), ' ',
        button('Forget', () => this._call('wifi.forget', { ssid: n.ssid }, `forgot ${n.ssid}`)));
      return [k, v];
    }));
    if (!this.saved.length) this._saved.textContent = 'no stored networks';
  }

  _renderLanHandoff(st) {
    const show = this.app?.ws?.transport === 'ble' || this.app?.hostedMode;
    const t = show ? lanUiTargets(st, this.app?.sysInfo) : null;
    if (!t) {
      this._lanBox.hidden = true;
      this._lanBox.replaceChildren();
      return;
    }
    this._lanBox.hidden = false;
    const nodes = [];
    if (t.isLite) {
      nodes.push(button(`Switch to LAN WebSocket (${t.ip || t.mdns})`, () => {
        this.app?.connectHost?.(t.ip || t.mdns);
      }));
      if (t.ipUrl) {
        const a = document.createElement('a');
        a.href = t.liteUrl;
        a.target = '_blank';
        a.rel = 'noopener';
        a.className = 'host-btn';
        a.textContent = 'Open in new tab ↗';
        nodes.push(a);
      }
    } else {
      if (t.mdnsUrl) {
        const a = document.createElement('a');
        a.href = t.mdnsUrl;
        a.target = '_blank';
        a.rel = 'noopener';
        a.className = 'host-btn lan-link';
        a.textContent = `Open ${t.mdns} ↗`;
        nodes.push(a);
      }
      if (t.ipUrl) {
        const a = document.createElement('a');
        a.href = t.ipUrl;
        a.target = '_blank';
        a.rel = 'noopener';
        a.className = 'host-btn lan-link';
        a.textContent = `Open ${t.ip} ↗`;
        nodes.push(a);
      }
    }
    this._lanBox.replaceChildren(...nodes);
  }
}
