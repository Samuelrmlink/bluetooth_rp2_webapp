// Settings -> Anker: optional Anker account sign-in, first-class Guest / Local
// P-256 key generation (no account required), manual user_id/target setup, and
// restarting the Anker PEX driver. Writes cfg/anker.json via sys.secret_put.
//
// Security:
//  - Never displays private_key in the DOM.
//  - Never persists email, password, auth_token, or gtoken to disk, flash,
//    localStorage, or sessionStorage.
//  - Clears the password input in a finally block after every sign-in attempt.
//  - Never retries or bypasses CAPTCHA or 2FA/MFA challenges.
import { makeSection, kvRows, setNote, button, PolledSection } from './common.js';
import { readText, createWsFsBackend, getTargetHost } from '../fs.js';
import { copyText } from '../clipboard.js';

const SECTION = 'sect-anker';

// NIST P-256 group order n (secp256r1).
const P256_N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551n;
const HEX64 = /^[0-9a-fA-F]{64}$/;
const UUID_V4 = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i;

const COUNTRIES = [
  ['US', 'US — United States'],
  ['CA', 'CA — Canada'],
  ['GB', 'GB — United Kingdom'],
  ['DE', 'DE — Germany'],
  ['FR', 'FR — France'],
  ['NL', 'NL — Netherlands'],
  ['ES', 'ES — Spain'],
  ['IT', 'IT — Italy'],
  ['CH', 'CH — Switzerland'],
  ['AT', 'AT — Austria'],
  ['SE', 'SE — Sweden'],
  ['PL', 'PL — Poland'],
  ['AU', 'AU — Australia'],
  ['JP', 'JP — Japan'],
];

function bytesToHex(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i++) {
    out += bytes[i].toString(16).padStart(2, '0');
  }
  return out;
}

export function isValidPrivateKeyHex(hex) {
  if (typeof hex !== 'string' || !HEX64.test(hex)) return false;
  const d = BigInt(`0x${hex}`);
  return d >= 1n && d < P256_N;
}

export function generateLocalPrivateKeyHex() {
  const buf = new Uint8Array(32);
  for (;;) {
    crypto.getRandomValues(buf);
    const hex = bytesToHex(buf);
    const d = BigInt(`0x${hex}`);
    if (d >= 1n && d < P256_N) return hex;
  }
}

export function generateGuestUuidV4() {
  if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
    return crypto.randomUUID();
  }
  const b = new Uint8Array(16);
  crypto.getRandomValues(b);
  b[6] = (b[6] & 0x0f) | 0x40;
  b[8] = (b[8] & 0x3f) | 0x80;
  const h = bytesToHex(b);
  return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
}

export function isUuidV4(val) {
  return typeof val === 'string' && UUID_V4.test(val.trim());
}

export function localTzInfo() {
  const tzOffsetSec = -new Date().getTimezoneOffset() * 60;
  if (tzOffsetSec === 0) return { tz: 'UTC0', tz_offset_sec: 0 };
  const neg = -tzOffsetSec;
  const sign = neg >= 0 ? '+' : '-';
  const abs = Math.abs(neg);
  const hours = Math.floor(abs / 3600);
  const mins = Math.floor((abs % 3600) / 60);
  const tz = mins ? `UTC${sign}${hours}:${String(mins).padStart(2, '0')}` : `UTC${sign}${hours}`;
  return { tz, tz_offset_sec: tzOffsetSec };
}

function summarizeUserId(uid) {
  const s = String(uid || '').trim();
  if (!s) return 'not set';
  const short = s.length > 14 ? `${s.slice(0, 8)}…${s.slice(-4)}` : s;
  return isUuidV4(s) ? `guest (${short})` : `set (${short})`;
}

function defaultCliHost() {
  const dyn = getTargetHost();
  if (dyn && dyn.host) return dyn.host.split(':')[0];
  if (typeof location !== 'undefined' && location.hostname) return location.hostname;
  return '<board-ip>';
}

export class AnkerSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, SECTION, Infinity, {
      topics: ['pex.changed'],
    });
    const countryOpts = COUNTRIES.map(([c, label]) => `<option value="${c}">${label}</option>`).join('');
    const d = makeSection(SECTION, 'Anker', `
      <div class="kv-list anker-status"></div>

      <div class="row"><strong>Guest / Local pairing (no account required)</strong></div>
      <div class="dim">Generates a local 32-byte P-256 key directly in this browser and saves <code>cfg/anker.json</code> via <code>sys.secret_put</code>. Works without an Anker cloud account.</div>
      <div class="row anker-guest-actions"></div>

      <div class="row"><strong>Optional Anker cloud sign-in</strong></div>
      <div class="anker-cloud-host" hidden>
        <div class="dim">Sign in once through the local BTGW host to fetch your Anker <code>user_id</code> and bound devices. Email, password, and cloud tokens are never saved.</div>
        <form class="anker-login-form" autocomplete="off">
          <div class="row">
            <label for="anker-country">Country</label>
            <select id="anker-country">${countryOpts}</select>
            <label for="anker-cloud-region">Region</label>
            <select id="anker-cloud-region">
              <option value="">Auto</option>
              <option value="US">US / Global</option>
              <option value="EU">EU</option>
            </select>
          </div>
          <div class="row">
            <label for="anker-email">Email</label>
            <input id="anker-email" type="email" spellcheck="false" autocomplete="off" placeholder="you@example.com">
          </div>
          <div class="row">
            <label for="anker-password">Password</label>
            <input id="anker-password" type="password" autocomplete="off" placeholder="Anker account password">
            <button type="submit" class="pane-btn anker-login-btn">Sign in &amp; discover</button>
          </div>
        </form>
        <div class="dim anker-cloud-note"></div>
        <div class="anker-devices" hidden>
          <div class="row"><strong>Discovered bound devices</strong></div>
          <div class="anker-device-list"></div>
          <div class="row anker-cloud-save-row"></div>
        </div>
      </div>

      <div class="anker-cloud-cli" hidden>
        <div class="dim">Cloud sign-in is only available when this page is served by the local BTGW Host or Android app. From a computer, run:</div>
        <div class="row">
          <code class="anker-cli-cmd"></code>
          <button type="button" class="pane-btn anker-cli-copy">Copy</button>
        </div>
        <div class="dim">Or paste your <code>user_id</code> manually below (or use Guest / Local pairing above).</div>
      </div>

      <div class="row"><strong>Manual config &amp; driver</strong></div>
      <div class="row">
        <label for="anker-user-id">User ID</label>
        <input id="anker-user-id" type="text" spellcheck="false" autocomplete="off" placeholder="Anker user_id or guest UUID (optional)">
      </div>
      <div class="row">
        <label for="anker-region">Region</label>
        <select id="anker-region">
          <option value="US">US</option>
          <option value="EU">EU</option>
        </select>
      </div>
      <div class="row">
        <label for="anker-target">Target</label>
        <input id="anker-target" type="text" spellcheck="false" autocomplete="off" placeholder="Serial or BLE MAC (optional)">
      </div>
      <div class="row">
        <label for="anker-target2">Target 2</label>
        <input id="anker-target2" type="text" spellcheck="false" autocomplete="off" placeholder="Second device (optional)">
      </div>
      <div class="row anker-manual-actions"></div>
      <div class="dim anker-note"></div>
    `);
    d.hidden = true;

    this._status = d.querySelector('.anker-status');
    this._guestActions = d.querySelector('.anker-guest-actions');
    this._cloudHostBox = d.querySelector('.anker-cloud-host');
    this._cloudCliBox = d.querySelector('.anker-cloud-cli');
    this._cliCmd = d.querySelector('.anker-cli-cmd');
    this._cliCopy = d.querySelector('.anker-cli-copy');
    this._loginForm = d.querySelector('.anker-login-form');
    this._country = d.querySelector('#anker-country');
    this._cloudRegion = d.querySelector('#anker-cloud-region');
    this._email = d.querySelector('#anker-email');
    this._pass = d.querySelector('#anker-password');
    this._loginBtn = d.querySelector('.anker-login-btn');
    this._cloudNote = d.querySelector('.anker-cloud-note');
    this._devicesBox = d.querySelector('.anker-devices');
    this._deviceList = d.querySelector('.anker-device-list');
    this._cloudSaveRow = d.querySelector('.anker-cloud-save-row');
    this._userId = d.querySelector('#anker-user-id');
    this._region = d.querySelector('#anker-region');
    this._target = d.querySelector('#anker-target');
    this._target2 = d.querySelector('#anker-target2');
    this._manualActions = d.querySelector('.anker-manual-actions');
    this._note = d.querySelector('.anker-note');

    this._cfg = null;
    this._cfgReadable = false;
    this._hostAvailable = null;
    this._discovered = [];
    this._busyOp = false;

    this._guestBtn = button('Generate guest key & save', () => this._setupGuest(true));
    this._guestNoIdBtn = button('Generate key only (clear user_id)', () => this._setupGuest(false));
    this._guestActions.append(this._guestBtn, this._guestNoIdBtn);

    this._cloudSaveBtn = button('Save signed-in config to board', () => this._saveManual());
    this._cloudSaveRow.append(this._cloudSaveBtn);

    this._saveBtn = button('Save config', () => this._saveManual());
    this._restartBtn = button('Restart Anker driver', () => this._restartDriver());
    this._manualActions.append(this._saveBtn, this._restartBtn);

    this._loginForm.addEventListener('submit', (e) => {
      e.preventDefault();
      this._cloudLogin();
    });
    this._cliCopy.addEventListener('click', async () => {
      const ok = await copyText(this._cliCmd.textContent || '');
      setNote(this._note, ok ? 'Copied CLI command.' : 'Could not copy to clipboard.', !ok);
    });
  }

  onDevice() {
    this._cfg = null;
    this._cfgReadable = false;
    this._discovered = [];
    this._devicesBox.hidden = true;
    this._deviceList.replaceChildren();
    this._pass.value = '';
    setNote(this._cloudNote, '');
    setNote(this._note, '');
    this.soon();
  }

  onModalClose() {
    super.onModalClose();
    this._pass.value = '';
    this._cfg = null;
  }

  dispose() {
    super.dispose();
    this._pass.value = '';
    this._cfg = null;
  }

  async _probeHostAnker() {
    let available = false;
    try {
      const res = await fetch('/api/host/anker/status', { cache: 'no-store' });
      if (res.ok) {
        const data = await res.json().catch(() => null);
        available = !!(data && data.ok === true && data.available === true);
      }
    } catch {
      available = false;
    }
    this._hostAvailable = available;
    this._cloudHostBox.hidden = !available;
    this._cloudCliBox.hidden = available;
    if (!available) {
      const host = defaultCliHost();
      const peer = this.app?.settingsPeer?.();
      const peerArg = peer ? ` --node ${peer}` : '';
      this._cliCmd.textContent = `python3 tools/anker_account.py --push --host ${host}${peerArg}`;
    }
  }

  async _readAnkerCfg() {
    const peer = this.app?.settingsPeer?.();
    let res = null;
    if (peer) {
      try {
        const wsFs = createWsFsBackend(this.ws);
        res = await wsFs.readText('cfg/anker.json');
      } catch {
        res = null;
      }
      if (!res || (!res.ok && res.status === 501)) {
        try {
          const r = await fetch(`/api/peer/${encodeURIComponent(peer)}/api/fs/cfg/anker.json`, { cache: 'no-store' });
          if (r.ok) res = { ok: true, text: await r.text() };
          else res = { ok: false, status: r.status };
        } catch {
          res = { ok: false, status: 0 };
        }
      }
    } else {
      res = await readText('cfg/anker.json');
    }
    if (!res || !res.ok || typeof res.text !== 'string') {
      return { found: false, cfg: null, status: res?.status || 0 };
    }
    try {
      const parsed = JSON.parse(res.text);
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
        return { found: true, cfg: parsed, status: 200 };
      }
    } catch { /* corrupt JSON */ }
    return { found: false, cfg: null, status: 200 };
  }

  async poll() {
    const [, cfgRes, pexInfo] = await Promise.all([
      this._probeHostAnker(),
      this._readAnkerCfg(),
      this.ws.call('pex.info', { name: 'anker' }).catch(() => null),
    ]);

    this._cfg = cfgRes.found ? cfgRes.cfg : null;
    this._cfgReadable = cfgRes.found;
    const cfg = this._cfg || {};
    const hasKey = isValidPrivateKeyHex(cfg.private_key);
    const driverState = pexInfo?.state || 'not loaded';

    kvRows(this._status, [
      ['Private key', hasKey ? 'present (32-byte P-256)' : 'missing'],
      ['User ID', summarizeUserId(cfg.user_id)],
      ['Region', cfg.region || '—'],
      ['Target', cfg.target || 'auto (first Anker)'],
      ['Target 2', cfg.target2 || '—'],
      ['Driver', driverState],
    ]);

    if (cfgRes.found) {
      if (document.activeElement !== this._userId) this._userId.value = cfg.user_id || '';
      if (document.activeElement !== this._region && (cfg.region === 'US' || cfg.region === 'EU')) {
        this._region.value = cfg.region;
      }
      if (document.activeElement !== this._target) this._target.value = cfg.target || '';
      if (document.activeElement !== this._target2) this._target2.value = cfg.target2 || '';
    }
  }

  _buildMergedPayload({ rotateKey = false, overrideUserId = undefined, overrideRegion = undefined } = {}) {
    const base = {};
    if (this._cfg && typeof this._cfg === 'object') {
      for (const [k, v] of Object.entries(this._cfg)) {
        if (k === 'email' || k === 'password' || k === 'auth_token' || k === 'gtoken') continue;
        base[k] = v;
      }
    }
    const needNewKey = rotateKey || !isValidPrivateKeyHex(base.private_key);
    base.private_key = needNewKey ? generateLocalPrivateKeyHex() : base.private_key;

    const uid = overrideUserId !== undefined ? overrideUserId : this._userId.value.trim();
    if (uid) base.user_id = uid;
    else delete base.user_id;

    const reg = overrideRegion || this._region.value || base.region || 'US';
    base.region = reg === 'EU' ? 'EU' : 'US';

    const { tz, tz_offset_sec } = localTzInfo();
    base.tz = tz;
    base.tz_offset_sec = tz_offset_sec;

    const target = this._target.value.trim();
    const target2 = this._target2.value.trim();
    if (target) base.target = target;
    else delete base.target;
    if (target2) base.target2 = target2;
    else delete base.target2;

    return { cfg: base, generatedKey: needNewKey };
  }

  async _putSecret(cfg) {
    const body = JSON.stringify(cfg);
    if (new TextEncoder().encode(body).length >= 1024) {
      throw new Error('cfg/anker.json exceeds the 1023-byte sys.secret_put limit');
    }
    const r = await this.ws.call('sys.secret_put', { name: 'anker', body });
    this._cfg = cfg;
    return r;
  }

  async _setupGuest(withGuestId) {
    if (this._busyOp) return;
    this._busyOp = true;
    setNote(this._note, 'Generating local P-256 key and saving…');
    try {
      const guestId = withGuestId ? generateGuestUuidV4() : '';
      const { cfg } = this._buildMergedPayload({
        rotateKey: true,
        overrideUserId: guestId,
      });
      await this._putSecret(cfg);
      this._userId.value = guestId;
      setNote(
        this._note,
        withGuestId
          ? 'Saved local P-256 key and guest UUIDv4 to cfg/anker.json. Restart the Anker driver to apply.'
          : 'Saved local P-256 key (user_id cleared) to cfg/anker.json. Restart the Anker driver to apply.',
      );
      this.soon();
    } catch (e) {
      setNote(this._note, e?.message || String(e), true);
    } finally {
      this._busyOp = false;
    }
  }

  async _saveManual() {
    if (this._busyOp) return;
    this._busyOp = true;
    setNote(this._note, 'Saving cfg/anker.json…');
    try {
      const { cfg, generatedKey } = this._buildMergedPayload({ rotateKey: false });
      await this._putSecret(cfg);
      setNote(
        this._note,
        generatedKey
          ? 'Saved cfg/anker.json (generated a new local P-256 key). Restart the Anker driver to apply.'
          : 'Saved cfg/anker.json (existing P-256 key preserved). Restart the Anker driver to apply.',
      );
      this.soon();
    } catch (e) {
      setNote(this._note, e?.message || String(e), true);
    } finally {
      this._busyOp = false;
    }
  }

  _drawDevices(devices) {
    this._discovered = Array.isArray(devices) ? devices : [];
    this._deviceList.replaceChildren();
    this._devicesBox.hidden = false;
    if (!this._discovered.length) {
      const empty = document.createElement('div');
      empty.className = 'dim';
      empty.textContent = 'No bound devices were returned for this account (you can still save user_id and set Target manually).';
      this._deviceList.appendChild(empty);
      return;
    }
    for (const dev of this._discovered) {
      const row = document.createElement('div');
      row.className = 'row';
      const label = document.createElement('span');
      const parts = [dev.name || dev.sku || 'Anker device'];
      if (dev.sku && dev.sku !== dev.name) parts.push(dev.sku);
      if (dev.sn) parts.push(`SN ${dev.sn}`);
      if (dev.mac) parts.push(dev.mac);
      label.textContent = parts.join(' · ');
      const pickVal = dev.sn || dev.mac || '';
      row.appendChild(label);
      if (pickVal) {
        row.append(
          button('Use as Target', () => {
            this._target.value = pickVal;
            setNote(this._note, `Selected ${pickVal} as Target. Click Save to write cfg/anker.json.`);
          }),
          button('Use as Target 2', () => {
            this._target2.value = pickVal;
            setNote(this._note, `Selected ${pickVal} as Target 2. Click Save to write cfg/anker.json.`);
          }),
        );
      }
      this._deviceList.appendChild(row);
    }
  }

  async _cloudLogin() {
    if (this._busyOp) return;
    const email = this._email.value.trim();
    const password = this._pass.value;
    if (!email || !password) {
      setNote(this._cloudNote, 'Enter your Anker account email and password, or use Guest / Local pairing above.', true);
      return;
    }
    this._busyOp = true;
    this._loginBtn.disabled = true;
    setNote(this._cloudNote, 'Signing in to Anker cloud…');
    try {
      const { tz_offset_sec } = localTzInfo();
      const body = {
        email,
        password,
        country: this._country.value || 'US',
        region: this._cloudRegion.value || null,
        tz_offset_sec,
        fetch_devices: true,
      };
      const res = await fetch('/api/host/anker/login', {
        method: 'POST',
        cache: 'no-store',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body),
      });
      const data = await res.json().catch(() => null);
      if (!res.ok || !data || data.ok !== true) {
        const msg = data?.message || data?.error || `Sign-in failed (HTTP ${res.status})`;
        setNote(this._cloudNote, msg, true);
        return;
      }
      this._userId.value = data.user_id || '';
      if (data.region === 'US' || data.region === 'EU') {
        this._region.value = data.region;
      }
      this._drawDevices(data.devices || []);
      const warn = data.warning ? ` (${data.warning})` : '';
      setNote(
        this._cloudNote,
        `Signed in (${data.region}). Pick a device below or click Save to write cfg/anker.json.${warn}`,
      );
    } catch {
      setNote(this._cloudNote, 'Could not reach the local BTGW host for Anker sign-in.', true);
    } finally {
      this._pass.value = '';
      this._loginBtn.disabled = false;
      this._busyOp = false;
    }
  }

  async _restartDriver() {
    if (this._busyOp) return;
    this._busyOp = true;
    setNote(this._note, 'Restarting Anker PEX driver…');
    try {
      try {
        await this.ws.call('pex.stop', { name: 'anker' });
      } catch (e) {
        if (e?.code !== 'not_loaded' && e?.code !== 'not_running') {
          // Proceed to load/run if stop only reported it wasn't running.
        }
      }
      let info = null;
      try {
        info = await this.ws.call('pex.info', { name: 'anker' });
      } catch {
        info = null;
      }
      if (!info) {
        await this.ws.call('pex.load', { name: 'anker' });
      }
      await this.ws.call('pex.run', { name: 'anker' });
      setNote(this._note, 'Anker driver restarted.');
      this.soon();
    } catch (e) {
      setNote(this._note, `Restart failed: ${e?.message || String(e)}`, true);
    } finally {
      this._busyOp = false;
    }
  }
}
