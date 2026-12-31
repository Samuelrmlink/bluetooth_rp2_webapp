// Anker Pairing & Device Key Manager PEX Window (`js/pexui/anker_pair/index.js`).
//
// Registered automatically when `anker.m33.pex` is loaded:
//   pex_ui_register("anker_pair", "Anker Pairing", "js/pexui/anker_pair/index.js")
//
// Zero external imports — works over LAN WebSocket, WireGuard, Peer-forwarding,
// BLE NUS, Web Serial, and Hosted mode.
//
// Security:
//  - Private keys are never displayed in plaintext in the DOM; only exported on
//    explicit user Export action.
//  - Anker cloud email, password, and cloud tokens are never persisted anywhere.
//  - Password fields are cleared in a finally block after every sign-in attempt.

const WIN_ID = 'anker_pair';
const STYLE_ID = 'anker-pair-pex-style';

const P256_N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551n;
const HEX64_RE = /^[0-9a-fA-F]{64}$/;
const MAC_RE = /^([0-9a-fA-F]{2}[:-]?){5}[0-9a-fA-F]{2}$/;
const UUID_V4_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i;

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

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.apair-win { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; background: var(--bg); color: var(--fg); }
.apair-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.apair-tabs { display: flex; gap: 4px; padding: 4px 8px 0; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.apair-tab { padding: 4px 10px; border: 1px solid transparent; border-bottom: none; border-radius: 4px 4px 0 0; background: transparent; color: var(--dim); cursor: pointer; font-size: 11.5px; }
.apair-tab.on { background: var(--bg); color: var(--fg); border-color: var(--border); font-weight: 600; }
.apair-pane { flex: 1 1 auto; min-height: 0; overflow: auto; display: none; padding: 8px; flex-direction: column; gap: 10px; }
.apair-pane.on { display: flex; }
.apair-pill { display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px; border: 1px solid var(--border); font-size: 11px; font-weight: 500; }
.apair-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--dim); }
.apair-pill.on .apair-dot { background: #4fd07f; }
.apair-pill.warn .apair-dot { background: #e5c07b; }
.apair-pill.info .apair-dot { background: #61afef; }
.apair-pill.err .apair-dot { background: #e06c75; }
.apair-prompt { margin: 8px 8px 0; padding: 10px 12px; border-radius: 6px; border: 1px solid #61afef; background: rgba(97,175,239,0.14); display: flex; flex-direction: column; gap: 6px; }
.apair-prompt.ok { border-color: #4fd07f; background: rgba(79,208,127,0.14); }
.apair-prompt.err { border-color: #e5c07b; background: rgba(229,192,123,0.14); }
.apair-prompt-hd { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.apair-prompt-timer { font: 700 18px/1 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; color: #7cc4fa; min-width: 48px; }
.apair-prompt-bar { height: 5px; border-radius: 3px; background: rgba(255,255,255,0.12); overflow: hidden; }
.apair-prompt-fill { height: 100%; background: #61afef; transition: width 0.4s linear; }
.apair-sec { display: flex; flex-direction: column; gap: 6px; }
.apair-sec-hd { display: flex; align-items: center; gap: 8px; font-weight: 600; font-size: 12px; color: var(--fg); border-bottom: 1px solid var(--border); padding-bottom: 4px; }
.apair-sec-sub { font-weight: 400; font-size: 11px; color: var(--dim); }
.apair-list { display: flex; flex-direction: column; gap: 6px; }
.apair-card { border: 1px solid var(--border); border-radius: 6px; padding: 8px 10px; background: var(--bg2, transparent); display: flex; flex-direction: column; gap: 6px; }
.apair-card.active { border-color: rgba(79,208,127,0.55); }
.apair-card.pairing { border-color: rgba(97,175,239,0.75); }
.apair-card-top { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.apair-title { font-weight: 600; font-size: 12.5px; }
.apair-mono { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 11px; color: var(--dim); }
.apair-badge { font-size: 10.5px; padding: 1px 6px; border-radius: 4px; border: 1px solid var(--border); color: var(--dim); }
.apair-badge.guest { border-color: rgba(97,175,239,0.5); color: #7cc4fa; }
.apair-badge.cloud { border-color: rgba(152,195,121,0.5); color: #a3be8c; }
.apair-badge.unk { border-color: rgba(229,192,123,0.55); color: #e5c07b; }
.apair-meta { display: flex; flex-wrap: wrap; gap: 10px; font-size: 11px; color: var(--dim); }
.apair-actions { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.apair-toggle { display: inline-flex; align-items: center; gap: 5px; cursor: pointer; user-select: none; font-size: 11.5px; padding: 2px 6px; border: 1px solid var(--border); border-radius: 4px; }
.apair-form { display: grid; grid-template-columns: repeat(auto-fit, minmax(210px, 1fr)); gap: 8px; }
.apair-field { display: flex; flex-direction: column; gap: 3px; }
.apair-field label { font-size: 11px; color: var(--dim); }
.apair-win input[type="text"], .apair-win input[type="password"], .apair-win input[type="email"], .apair-win select, .apair-win textarea {
  font: inherit; background: var(--bg); color: var(--fg);
  border: 1px solid var(--border); border-radius: 4px; padding: 4px 7px;
}
.apair-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.apair-drop { border: 1px dashed var(--border); border-radius: 6px; padding: 8px 10px; display: flex; flex-wrap: wrap; align-items: center; gap: 8px; background: rgba(255,255,255,0.02); }
.apair-note { font-size: 11.5px; color: var(--dim); min-height: 16px; }
.apair-note.err { color: #e06c75; }
.apair-note.ok { color: #4fd07f; }
.apair-code { font: 11px/1.4 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; background: rgba(0,0,0,0.28); border: 1px solid var(--border); border-radius: 4px; padding: 5px 8px; word-break: break-all; }
.apair-spacer { flex: 1 1 auto; }
.apair-empty { font-size: 11.5px; color: var(--dim); padding: 8px 4px; }
.apair-win button.primary { border-color: #61afef; color: #7cc4fa; }
.apair-win button.danger { border-color: rgba(224,108,117,0.5); color: #e06c75; }
body[data-kbd] .apair-win :focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; }
body[data-kbd] .apair-card:focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; border-color: var(--green, #4fd07f); }
.apair-win [data-nav-editing] { outline: 2px solid var(--accent, #56b4e9) !important; outline-offset: 1px; }
`;
  document.head.appendChild(st);
}

function releaseStyle() {
  styleUsers = Math.max(0, styleUsers - 1);
  if (styleUsers === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}

/* ---- Pure Helpers (exported for unit tests) ---- */

export function escHtml(s) {
  return String(s ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function normalizeMac(raw) {
  const s = String(raw || '').trim();
  if (!MAC_RE.test(s)) return '';
  const hex = s.replace(/[:-]/g, '').toUpperCase();
  if (hex.length !== 12) return '';
  return hex.match(/.{2}/g).join(':');
}

export function isValidPrivateKeyHex(hex) {
  if (typeof hex !== 'string' || !HEX64_RE.test(hex.trim())) return false;
  const d = BigInt(`0x${hex.trim()}`);
  return d >= 1n && d < P256_N;
}

export function isUuidV4(val) {
  return typeof val === 'string' && UUID_V4_RE.test(val.trim());
}

export function generateLocalPrivateKeyHex() {
  const buf = new Uint8Array(32);
  for (;;) {
    crypto.getRandomValues(buf);
    let hex = '';
    for (let i = 0; i < 32; i++) hex += buf[i].toString(16).padStart(2, '0');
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
  let h = '';
  for (let i = 0; i < 16; i++) h += b[i].toString(16).padStart(2, '0');
  return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
}

export function buttonHintForDevice(productCode, model) {
  const code = String(productCode || '').toUpperCase();
  const m = String(model || '').toLowerCase();
  if (code === 'A2687' || code === 'A2345' || code === 'A1340' || m.includes('prime') || m.includes('charger')) {
    return 'Wake the display and tap the touch button on the charger (tap twice if the screen is asleep) to confirm pairing.';
  }
  return 'Press the physical IoT / Bluetooth pairing button on the front of the Anker unit to confirm pairing.';
}

export function buildExportFilename(entry) {
  const clean = (v, fb) => String(v || fb).replace(/[^A-Za-z0-9_-]+/g, '').slice(0, 24) || fb;
  const code = clean(entry?.product_code || entry?.model, 'anker');
  const serial = clean(entry?.serial, 'device');
  const mac = clean(entry?.mac, 'mac').toLowerCase();
  return `anker-key-${code}-${serial}-${mac}.json`;
}

// Accepts:
//  - Single exported key bundle (btgw-anker-key-v1)
//  - cfg/anker.json format ({ private_key, user_id, target, ... })
//  - cfg/anker_devices.json format ({ devices: [...] })
//  - anker_account.py JSON output ({ user_id, devices: [{ mac, sn, sku, name }] })
export function parseKeyBundleJson(text) {
  let obj;
  try {
    obj = typeof text === 'string' ? JSON.parse(text) : text;
  } catch {
    throw new Error('Invalid JSON file');
  }
  if (!obj || typeof obj !== 'object') {
    throw new Error('Key file must be a JSON object');
  }
  const out = [];
  const topUser = typeof obj.user_id === 'string' ? obj.user_id.trim() : '';
  const topPriv = typeof obj.private_key === 'string' ? obj.private_key.trim() : '';

  if (Array.isArray(obj.devices) && obj.devices.length > 0) {
    for (const d of obj.devices) {
      if (!d || typeof d !== 'object') continue;
      const mac = normalizeMac(d.mac || d.bt_ble_mac || d.addr || '');
      const uid = String(d.user_id || topUser || '').trim();
      const pk = String(d.private_key || topPriv || '').trim();
      out.push({
        mac,
        product_code: String(d.product_code || d.sku || '').trim(),
        model: String(d.model || d.name || d.device_name || '').trim(),
        product_type: String(d.product_type || '').trim(),
        serial: String(d.serial || d.sn || d.device_sn || '').trim(),
        user_id: uid,
        private_key: pk,
        guest: typeof d.guest === 'boolean' ? d.guest : isUuidV4(uid),
        auto_connect: typeof d.auto_connect === 'boolean' ? d.auto_connect : true,
      });
    }
    return out;
  }

  const mac = normalizeMac(obj.mac || obj.bt_ble_mac || obj.addr || obj.target || '');
  out.push({
    mac,
    product_code: String(obj.product_code || obj.sku || '').trim(),
    model: String(obj.model || obj.name || obj.device_name || '').trim(),
    product_type: String(obj.product_type || '').trim(),
    serial: String(obj.serial || obj.sn || obj.device_sn || '').trim(),
    user_id: topUser,
    private_key: topPriv,
    guest: typeof obj.guest === 'boolean' ? obj.guest : isUuidV4(topUser),
    auto_connect: typeof obj.auto_connect === 'boolean' ? obj.auto_connect : true,
  });
  return out;
}

function shortUid(uid) {
  const s = String(uid || '').trim();
  if (!s) return 'none';
  return s.length > 14 ? `${s.slice(0, 8)}…${s.slice(-4)}` : s;
}

function localTzOffsetSec() {
  return -new Date().getTimezoneOffset() * 60;
}

function downloadJson(filename, obj) {
  const blob = new Blob([JSON.stringify(obj, null, 2) + '\n'], { type: 'application/json' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

/* ---- Window Class ---- */

class AnkerPairWindow {
  constructor(el, app, saved = null) {
    this.el = el;
    this.app = app;
    this.ws = app.ws;
    this._offs = [];
    this._disposed = false;
    this._tab = saved?.tab || 'devices';
    this._data = { running: false, scanning: false, scan_remaining_s: 0, known: [], discovered: [] };
    this._prompt = null; // { addr, model, product_code, timeout_s, remaining_s, status, state: 'wait'|'ok'|'expired' }
    this._promptTimer = null;
    this._scanPoll = null;
    this._cloudAvailable = null;
    this._cloudResult = null; // { user_id, region, devices: [...] }
    this._busy = false;
    this._prefillKey = '';
    this._cloudNearbyKey = '';

    this._render();
    this._wireDom();
    this._wireBus();
    this._switchTab(this._tab);
    const offHints = this.app?.ui?.registerHints?.(WIN_ID, () => this._getHints());
    if (typeof offHints === 'function') this._offs.push(offHints);
    if (saved) this.restoreState(saved);
    this.refresh();
    this._probeCloudHost();
  }

  _getHints() {
    if (this._tab === 'keys') {
      return [
        { keys: 'H/J/K/L', label: 'fields & actions' },
        { keys: '← / →', label: 'tabs' },
        { keys: 'Space / Enter', label: 'press / toggle' },
        { keys: 'Esc', label: 'leave field' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    if (this._tab === 'cloud') {
      return [
        { keys: 'H/J/K/L', label: 'fields & actions' },
        { keys: '← / →', label: 'tabs' },
        { keys: 'Space / Enter', label: 'submit / import' },
        { keys: 'Esc', label: 'leave field' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    return [
      { keys: 'H/J/K/L', label: 'tabs & devices' },
      { keys: '← / →', label: 'switch tabs' },
      { keys: 'Space / Enter', label: 'pair / connect / press' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ];
  }

  async _confirmAction(opts) {
    if (typeof this.app?.ui?.confirm === 'function') return !!(await this.app.ui.confirm(opts));
    if (typeof globalThis.confirm === 'function') return !!globalThis.confirm(opts.message);
    return true;
  }

  $(k) { return this.el.querySelector(`[data-k="${k}"]`); }

  _render() {
    const countryOpts = COUNTRIES.map(([c, l]) => `<option value="${c}">${escHtml(l)}</option>`).join('');
    this.el.innerHTML = `
      <div class="apair-win">
        <div class="apair-bar">
          <span class="apair-pill" data-k="drvPill"><span class="apair-dot"></span><span data-k="drvText">Checking…</span></span>
          <button type="button" data-k="startBtn" hidden>Start Driver</button>
          <button type="button" class="primary" data-k="scanBtn">Scan Nearby (15s)</button>
          <button type="button" data-k="refreshBtn">Refresh</button>
          <span class="apair-spacer"></span>
          <button type="button" data-k="gotoKeysBtn">Upload / Manage Keys</button>
          <button type="button" data-k="gotoCloudBtn">Import from Anker Cloud</button>
        </div>

        <div class="apair-prompt" data-k="promptBox" hidden>
          <div class="apair-prompt-hd">
            <span class="apair-prompt-timer" data-k="promptTimer">30s</span>
            <strong data-k="promptTitle">Press button on device to pair</strong>
            <span class="apair-spacer"></span>
            <button type="button" data-k="promptRetryBtn" class="primary" hidden>Retry</button>
            <button type="button" data-k="promptCancelBtn">Cancel</button>
          </div>
          <div data-k="promptText"></div>
          <div class="apair-prompt-bar" data-k="promptBar"><div class="apair-prompt-fill" data-k="promptFill" style="width:100%"></div></div>
        </div>

        <div class="apair-tabs" role="tablist" aria-label="Anker Pairing Sections">
          <button type="button" class="apair-tab on" role="tab" tabindex="0" aria-selected="true" data-tab="devices">Devices &amp; Pairing</button>
          <button type="button" class="apair-tab" role="tab" tabindex="0" aria-selected="false" data-tab="keys">Keys (Upload / Generate / Export)</button>
          <button type="button" class="apair-tab" role="tab" tabindex="0" aria-selected="false" data-tab="cloud">Anker Cloud Import</button>
        </div>

        <!-- TAB 1: DEVICES -->
        <div class="apair-pane on" role="tabpanel" data-pane="devices">
          <div class="apair-note" data-k="devNote"></div>

          <div class="apair-sec">
            <div class="apair-sec-hd">
              <span>Nearby Unknown / Unconfigured Anker Devices</span>
              <span class="apair-sec-sub" data-k="unkCount"></span>
            </div>
            <div class="apair-list" data-k="unkList"></div>
          </div>

          <div class="apair-sec">
            <div class="apair-sec-hd">
              <span>Known Anker Devices</span>
              <span class="apair-sec-sub" data-k="knownCount"></span>
            </div>
            <div class="apair-list" data-k="knownList"></div>
          </div>
        </div>

        <!-- TAB 2: KEYS -->
        <div class="apair-pane" role="tabpanel" data-pane="keys">
          <div class="apair-drop">
            <strong>Upload Key Bundle (.json)</strong>
            <input type="file" accept=".json,application/json" data-k="keyFile">
            <span class="apair-sec-sub">Supports exported BTGW device keys, cfg/anker.json, or anker_account.py JSON</span>
          </div>

          <div class="apair-row">
            <label>Prefill from device:
              <select data-k="keyPrefill"><option value="">— Select known or nearby device —</option></select>
            </label>
          </div>

          <div class="apair-form">
            <div class="apair-field">
              <label>Product Code (e.g. A2687, A1761)</label>
              <input type="text" data-k="kCode" placeholder="A2687">
            </div>
            <div class="apair-field">
              <label>Product Model</label>
              <input type="text" data-k="kModel" placeholder="Anker Prime 160W Charger">
            </div>
            <div class="apair-field">
              <label>Serial Number</label>
              <input type="text" data-k="kSerial" placeholder="Device serial number">
            </div>
            <div class="apair-field">
              <label>BLE MAC Address *</label>
              <input type="text" data-k="kMac" placeholder="AA:BB:CC:DD:EE:FF">
            </div>
            <div class="apair-field">
              <label>Key Type</label>
              <select data-k="kType">
                <option value="guest">Local Guest (no Anker cloud)</option>
                <option value="cloud">Anker Account / Uploaded Key</option>
              </select>
            </div>
            <div class="apair-field">
              <label>User ID (Guest UUID v4 or Anker Account ID)</label>
              <input type="text" data-k="kUid" placeholder="Leave blank or click Generate">
            </div>
            <div class="apair-field" style="grid-column: 1 / -1;">
              <label>Private Key (64 hex chars, P-256 — leave blank when editing to keep existing key)</label>
              <input type="password" data-k="kPriv" autocomplete="off" placeholder="64-character hex P-256 scalar">
            </div>
          </div>

          <div class="apair-row">
            <label class="apair-toggle"><input type="checkbox" data-k="kAuto" checked> Auto-connect when discovered</label>
            <button type="button" data-k="kGenBtn">Generate New Local Keys</button>
            <span class="apair-spacer"></span>
            <button type="button" data-k="kExportBtn">Export Existing Keys</button>
            <button type="button" class="primary" data-k="kSaveBtn">Save Keys</button>
            <button type="button" class="primary" data-k="kSaveConnBtn">Save &amp; Connect</button>
          </div>

          <div class="apair-note" data-k="keyNote"></div>
        </div>

        <!-- TAB 3: ANKER CLOUD IMPORT -->
        <div class="apair-pane" role="tabpanel" data-pane="cloud">
          <div data-k="cloudHostBox" hidden>
            <div class="apair-sec">
              <div class="apair-sec-hd">
                <span>Sign In to Anker Cloud (Optional)</span>
                <span class="apair-sec-sub">Fetches account user_id &amp; bound devices via local BTGW host. Credentials are never saved.</span>
              </div>
              <form data-k="cloudForm" class="apair-form">
                <div class="apair-field">
                  <label>Anker Email</label>
                  <input type="email" data-k="cEmail" autocomplete="username" placeholder="you@example.com">
                </div>
                <div class="apair-field">
                  <label>Password</label>
                  <input type="password" data-k="cPass" autocomplete="current-password" placeholder="Never stored">
                </div>
                <div class="apair-field">
                  <label>Country</label>
                  <select data-k="cCountry">${countryOpts}</select>
                </div>
                <div class="apair-field">
                  <label>Cloud Region</label>
                  <select data-k="cRegion">
                    <option value="">Auto</option>
                    <option value="US">US</option>
                    <option value="EU">EU</option>
                  </select>
                </div>
                <div class="apair-row" style="grid-column: 1 / -1;">
                  <button type="submit" class="primary" data-k="cLoginBtn">Sign In &amp; Fetch Cloud Keys</button>
                </div>
              </form>
              <div class="apair-note" data-k="cloudNote"></div>
            </div>

            <div class="apair-sec" data-k="cloudResBox" hidden>
              <div class="apair-sec-hd">
                <span>Cloud Account Devices</span>
                <span class="apair-sec-sub" data-k="cloudUidInfo"></span>
                <span class="apair-spacer"></span>
                <button type="button" class="primary" data-k="cImportAllBtn">Import All to Known Devices</button>
              </div>
              <div class="apair-list" data-k="cloudDevList"></div>
              <div class="apair-row" style="margin-top:6px;">
                <label>Apply cloud user_id to nearby BLE device:
                  <select data-k="cNearbySel"><option value="">— Select nearby device —</option></select>
                </label>
                <button type="button" data-k="cApplyNearbyBtn">Save Cloud Key for Selected Device</button>
              </div>
            </div>
          </div>

          <div data-k="cloudCliBox" hidden>
            <div class="apair-sec">
              <div class="apair-sec-hd"><span>Import from Anker Cloud (Standalone Board Mode)</span></div>
              <div class="apair-sec-sub">
                Direct browser sessions to the board do not proxy HTTPS to Anker's cloud. Run the local helper on your computer (or launch the webapp via <code>tools/gw_host.py</code>) to export your cloud keys to JSON, then upload the file in the <strong>Keys</strong> tab:
              </div>
              <div class="apair-code" data-k="cloudCliCmd">python3 tools/anker_account.py --out anker-cloud-keys.json</div>
              <div class="apair-row">
                <button type="button" data-k="cCopyCliBtn">Copy Command</button>
                <button type="button" class="primary" data-k="cGoUploadBtn">Go to Upload Key Bundle (.json)</button>
              </div>
              <div class="apair-note" data-k="cloudCliNote"></div>
            </div>
          </div>
        </div>
      </div>`;
  }

  _wireDom() {
    this.el.querySelectorAll('.apair-tab').forEach((btn) => {
      btn.addEventListener('click', () => this._switchTab(btn.dataset.tab));
    });
    this.el.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const t = e.target;
      const k = e.key || '';
      const c = e.code || '';
      if (t?.dataset?.tab) {
        const tabs = [...this.el.querySelectorAll('.apair-tab')];
        const i = tabs.indexOf(t);
        let next = -1;
        if (k === 'ArrowRight' || c === 'ArrowRight' || c === 'KeyL') next = (i + 1) % tabs.length;
        else if (k === 'ArrowLeft' || c === 'ArrowLeft' || c === 'KeyH') next = (i - 1 + tabs.length) % tabs.length;
        else if (k === 'Home' || c === 'Home') next = 0;
        else if (k === 'End' || c === 'End') next = tabs.length - 1;
        if (next >= 0 && tabs[next]) {
          e.preventDefault();
          e.stopPropagation();
          this._switchTab(tabs[next].dataset.tab);
          tabs[next].focus?.({ preventScroll: true });
          return;
        }
        if (k === ' ' || k === 'Enter' || c === 'Space' || c === 'Enter' || c === 'NumpadEnter') {
          e.preventDefault();
          e.stopPropagation();
          this._switchTab(t.dataset.tab);
          return;
        }
      }
      if (t?.classList?.contains?.('apair-card') && (k === ' ' || k === 'Enter' || c === 'Space' || c === 'Enter' || c === 'NumpadEnter')) {
        const btn = t.querySelector?.('button.primary, button, input[type="checkbox"]');
        if (btn) {
          e.preventDefault();
          e.stopPropagation();
          btn.focus?.({ preventScroll: true });
        }
      }
    });
    this.$('startBtn').addEventListener('click', () => this._startDriver());
    this.$('scanBtn').addEventListener('click', () => this._triggerScan());
    this.$('refreshBtn').addEventListener('click', () => this.refresh());
    this.$('gotoKeysBtn').addEventListener('click', () => this._switchTab('keys'));
    this.$('gotoCloudBtn').addEventListener('click', () => this._switchTab('cloud'));

    this.$('promptCancelBtn').addEventListener('click', () => this._cancelPrompt());
    this.$('promptRetryBtn').addEventListener('click', () => {
      const addr = this._prompt?.addr;
      if (addr) this._connectDevice(addr);
    });

    this.$('keyFile').addEventListener('change', (e) => this._handleKeyFileUpload(e));
    this.$('keyPrefill').addEventListener('change', () => this._applyPrefill());
    this.$('kGenBtn').addEventListener('click', () => this._generateKeysInForm());
    this.$('kExportBtn').addEventListener('click', () => this._exportFromForm());
    this.$('kSaveBtn').addEventListener('click', () => this._saveFromForm(false));
    this.$('kSaveConnBtn').addEventListener('click', () => this._saveFromForm(true));

    this.$('cloudForm').addEventListener('submit', (e) => {
      e.preventDefault();
      this._cloudLogin();
    });
    this.$('cImportAllBtn').addEventListener('click', () => this._importCloudDevices(this._cloudResult?.devices || []));
    this.$('cApplyNearbyBtn').addEventListener('click', () => this._applyCloudToNearby());
    this.$('cCopyCliBtn').addEventListener('click', () => this._copyCliCmd());
    this.$('cGoUploadBtn').addEventListener('click', () => this._switchTab('keys'));
  }

  _wireBus() {
    const sub = (topic, fn) => {
      const off = this.ws?.on?.(topic, fn);
      if (typeof off === 'function') this._offs.push(off);
    };
    sub('profile.anker.devices', () => { if (!this._disposed) this.refresh(); });
    sub('profile.anker.pair_prompt', (ev) => {
      if (this._disposed || !ev) return;
      this._showPromptWait(ev);
      this.refresh();
    });
    sub('profile.anker.pair_done', (ev) => {
      if (this._disposed || !ev) return;
      this._showPromptDone(ev);
      this.refresh();
    });
    sub('pex.changed', () => { if (!this._disposed) this.refresh(); });
  }

  _switchTab(tab) {
    this._tab = tab || 'devices';
    this.el.querySelectorAll('.apair-tab').forEach((b) => {
      const on = b.dataset.tab === this._tab;
      b.classList.toggle('on', on);
      b.setAttribute?.('aria-selected', String(on));
    });
    this.el.querySelectorAll('.apair-pane').forEach((p) => p.classList.toggle('on', p.dataset.pane === this._tab));
    if (this._tab === 'keys') this._populatePrefillSelect();
    if (this._tab === 'cloud') this._populateCloudNearbySelect();
    this.app?.ui?.refreshHints?.();
  }

  _setNote(key, msg, kind = '') {
    const el = this.$(key);
    if (!el) return;
    el.textContent = msg || '';
    el.className = 'apair-note' + (kind ? ` ${kind}` : '');
  }

  async _ensureRunning() {
    if (this._data.running) return true;
    try {
      await this.ws.call('pex.run', { name: 'anker' });
      this._data.running = true;
      return true;
    } catch (e) {
      this._setNote('devNote', `Could not start Anker driver: ${e?.message || e}`, 'err');
      return false;
    }
  }

  async _startDriver() {
    this._setNote('devNote', 'Starting Anker driver…');
    if (await this._ensureRunning()) {
      this._setNote('devNote', 'Anker driver started.', 'ok');
      await this.refresh();
    }
  }

  async _triggerScan() {
    this._setNote('devNote', 'Scanning for nearby Anker devices (15 s)…');
    try {
      await this._ensureRunning();
      await this.ws.call('anker.pair', { action: 'scan', duration_s: 15 });
      this._startScanPolling();
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Scan failed: ${e?.message || e}`, 'err');
    }
  }

  _startScanPolling() {
    this._stopScanPolling();
    this._scanPoll = setInterval(() => {
      if (this._disposed) { this._stopScanPolling(); return; }
      this.refresh();
    }, 2000);
  }

  _stopScanPolling() {
    if (this._scanPoll) { clearInterval(this._scanPoll); this._scanPoll = null; }
  }

  async refresh() {
    if (this._disposed) return;
    try {
      const res = await this.ws.call('anker.pair', { action: 'devices' });
      if (this._disposed || !res) return;
      this._data = {
        running: !!res.running,
        scanning: !!res.scanning,
        scan_remaining_s: Number(res.scan_remaining_s || 0),
        known: Array.isArray(res.known) ? res.known : [],
        discovered: Array.isArray(res.discovered) ? res.discovered : [],
      };
      if (!this._data.scanning) this._stopScanPolling();
      this._renderStatusBar();
      this._syncPromptFromDevices();
      this._renderDevicesTab();
      this._populatePrefillSelect();
      this._populateCloudNearbySelect();
    } catch (e) {
      this._setNote('devNote', e?.message || String(e), 'err');
    }
  }

  _renderStatusBar() {
    const pill = this.$('drvPill');
    const txt = this.$('drvText');
    const startBtn = this.$('startBtn');
    const scanBtn = this.$('scanBtn');
    if (this._data.running) {
      pill.className = this._data.scanning ? 'apair-pill info' : 'apair-pill on';
      txt.textContent = this._data.scanning
        ? `Running · Scanning (${this._data.scan_remaining_s}s)`
        : 'Driver Running';
      startBtn.hidden = true;
    } else {
      pill.className = 'apair-pill warn';
      txt.textContent = 'Driver Stopped';
      startBtn.hidden = false;
    }
    scanBtn.textContent = this._data.scanning
      ? `Scanning (${this._data.scan_remaining_s}s)…`
      : 'Scan Nearby (15s)';
  }

  /* ---- Pairing Button Prompt ---- */

  _clearPromptTimer() {
    if (this._promptTimer) { clearInterval(this._promptTimer); this._promptTimer = null; }
  }

  _syncPromptFromDevices() {
    const waiting = this._data.known.find((d) => d.pair_waiting);
    if (waiting && (!this._prompt || this._prompt.state !== 'wait' || this._prompt.addr !== waiting.mac)) {
      this._showPromptWait({
        addr: waiting.mac,
        model: waiting.model,
        product_code: waiting.product_code,
        timeout_s: waiting.pair_timeout_s || 30,
        remaining_s: waiting.pair_remaining_s,
        status: waiting.pair_status,
      });
    } else if (!waiting && this._prompt && this._prompt.state === 'wait') {
      // Driver stopped waiting without event (e.g. reconnected).
      const match = this._data.known.find((d) => d.mac === this._prompt.addr);
      if (match && match.streaming) {
        this._showPromptDone({ addr: match.mac, model: match.model, product_code: match.product_code, paired: true });
      }
    }
  }

  _showPromptWait(ev) {
    this._clearPromptTimer();
    const timeout_s = Math.max(5, Number(ev.timeout_s) || 30);
    const remaining_s = ev.remaining_s !== undefined ? Math.max(0, Number(ev.remaining_s)) : timeout_s;
    this._prompt = {
      addr: ev.addr || '',
      model: ev.model || '',
      product_code: ev.product_code || '',
      timeout_s,
      remaining_s,
      state: 'wait',
    };
    this._renderPrompt();
    this._promptTimer = setInterval(() => {
      if (!this._prompt || this._prompt.state !== 'wait') { this._clearPromptTimer(); return; }
      this._prompt.remaining_s = Math.max(0, this._prompt.remaining_s - 1);
      this._renderPrompt();
      if (this._prompt.remaining_s <= 0) this._clearPromptTimer();
    }, 1000);
  }

  _showPromptDone(ev) {
    this._clearPromptTimer();
    const paired = !!ev.paired;
    this._prompt = {
      addr: ev.addr || this._prompt?.addr || '',
      model: ev.model || this._prompt?.model || '',
      product_code: ev.product_code || this._prompt?.product_code || '',
      timeout_s: 1,
      remaining_s: 0,
      state: paired ? 'ok' : 'expired',
    };
    this._renderPrompt();
    if (paired) {
      setTimeout(() => {
        if (this._prompt && this._prompt.state === 'ok') {
          this._prompt = null;
          this._renderPrompt();
        }
      }, 6000);
    }
  }

  _renderPrompt() {
    const box = this.$('promptBox');
    if (!this._prompt) { box.hidden = true; return; }
    box.hidden = false;
    const p = this._prompt;
    const label = [p.product_code, p.model].filter(Boolean).join(' ') || p.addr || 'Anker device';
    const retryBtn = this.$('promptRetryBtn');
    const cancelBtn = this.$('promptCancelBtn');
    const bar = this.$('promptBar');
    const fill = this.$('promptFill');

    if (p.state === 'wait') {
      box.className = 'apair-prompt';
      this.$('promptTimer').textContent = `${p.remaining_s}s`;
      this.$('promptTitle').textContent = `Press button on ${label} (${p.addr})`;
      this.$('promptText').textContent = buttonHintForDevice(p.product_code, p.model);
      bar.hidden = false;
      const pct = Math.max(0, Math.min(100, (p.remaining_s / p.timeout_s) * 100));
      fill.style.width = `${pct}%`;
      retryBtn.hidden = true;
      cancelBtn.textContent = 'Cancel Pairing';
    } else if (p.state === 'ok') {
      box.className = 'apair-prompt ok';
      this.$('promptTimer').textContent = 'OK';
      this.$('promptTitle').textContent = `Pairing confirmed for ${label}`;
      this.$('promptText').textContent = `${p.addr} accepted the local key and is now connected.`;
      bar.hidden = true;
      retryBtn.hidden = true;
      cancelBtn.textContent = 'Dismiss';
    } else {
      box.className = 'apair-prompt err';
      this.$('promptTimer').textContent = '0s';
      this.$('promptTitle').textContent = `Pairing window expired for ${label}`;
      this.$('promptText').textContent = `No button confirmation received from ${p.addr}. Click Retry and press the button while the countdown is active.`;
      bar.hidden = true;
      retryBtn.hidden = false;
      cancelBtn.textContent = 'Dismiss';
    }
  }

  async _cancelPrompt() {
    const p = this._prompt;
    this._clearPromptTimer();
    this._prompt = null;
    this._renderPrompt();
    if (p && p.state === 'wait' && p.addr) {
      try { await this.ws.call('anker.pair', { action: 'disconnect', mac: p.addr }); } catch {}
      await this.refresh();
    }
  }

  /* ---- Devices Tab ---- */

  _renderDevicesTab() {
    const unk = this._data.discovered.filter((d) => !d.known);
    const known = this._data.known;
    this.$('unkCount').textContent = `(${unk.length})`;
    this.$('knownCount').textContent = `(${known.length})`;

    const unkList = this.$('unkList');
    const knownList = this.$('knownList');
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    let snap = null;
    if (ae && (unkList?.contains?.(ae) || knownList?.contains?.(ae))) {
      const card = ae.closest?.('[data-card-mac]');
      snap = {
        list: unkList?.contains?.(ae) ? 'unk' : 'known',
        act: ae.dataset?.act || '',
        mac: ae.dataset?.mac || card?.dataset?.cardMac || '',
      };
    }

    if (!unk.length) {
      unkList.innerHTML = `<div class="apair-empty">No unknown or unconfigured Anker devices currently visible. Click <strong>Scan Nearby (15s)</strong> to search.</div>`;
    } else {
      unkList.innerHTML = unk.map((d) => {
        const title = [d.product_code, d.model].filter(Boolean).join(' · ') || `Anker (${d.product_type || 'unknown'})`;
        const serialGuess = d.name && !d.name.startsWith('Anker ') ? d.name : '';
        return `
          <div class="apair-card" tabindex="0" data-card-mac="${escHtml(d.mac)}">
            <div class="apair-card-top">
              <span class="apair-title">${escHtml(title)}</span>
              <span class="apair-badge unk">Unconfigured</span>
              <span class="apair-spacer"></span>
              <span class="apair-mono">${escHtml(d.mac)}</span>
            </div>
            <div class="apair-meta">
              ${d.name ? `<span>BLE Name: <strong>${escHtml(d.name)}</strong></span>` : ''}
              ${d.product_type ? `<span>PT: ${escHtml(d.product_type)}</span>` : ''}
              <span>RSSI: ${escHtml(d.rssi)} dBm</span>
              <span>Cipher: ${d.gcm_hint ? 'GCM-128' : 'CBC-256'}</span>
            </div>
            <div class="apair-actions">
              <button type="button" class="primary" data-act="pair-guest" data-mac="${escHtml(d.mac)}" data-code="${escHtml(d.product_code)}" data-model="${escHtml(d.model)}" data-pt="${escHtml(d.product_type)}" data-serial="${escHtml(serialGuess)}">Pair with Local Guest Keys</button>
              <button type="button" data-act="cfg-unk" data-mac="${escHtml(d.mac)}" data-code="${escHtml(d.product_code)}" data-model="${escHtml(d.model)}" data-pt="${escHtml(d.product_type)}" data-serial="${escHtml(serialGuess)}">Upload / Configure Keys…</button>
            </div>
          </div>`;
      }).join('');
    }

    if (!known.length) {
      knownList.innerHTML = `<div class="apair-empty">No known Anker devices configured yet. Pair a nearby device above, upload keys, or import from Anker Cloud.</div>`;
    } else {
      knownList.innerHTML = known.map((d) => {
        const title = [d.product_code, d.model].filter(Boolean).join(' · ') || 'Anker Device';
        const isActive = d.state && d.state !== 'idle' && d.state !== 'off' && d.state !== 'hunt';
        const pillCls = d.streaming ? 'on' : d.pair_waiting ? 'info' : isActive ? 'warn' : '';
        const stateLabel = d.streaming
          ? `Streaming (${d.cipher || 'ok'})`
          : d.pair_waiting
            ? `Press button (${d.pair_remaining_s ?? d.pair_timeout_s ?? 30}s)`
            : isActive
              ? `Connecting (${d.state})`
              : d.manual_hold ? 'Disconnected (held)' : 'Disconnected';
        const cardCls = d.streaming ? 'apair-card active' : d.pair_waiting ? 'apair-card pairing' : 'apair-card';
        const keyBadge = d.guest
          ? `<span class="apair-badge guest">Local Guest · ${escHtml(shortUid(d.user_id))}</span>`
          : `<span class="apair-badge cloud">Account / Custom · ${escHtml(shortUid(d.user_id))}</span>`;
        return `
          <div class="${cardCls}" tabindex="0" data-card-mac="${escHtml(d.mac)}">
            <div class="apair-card-top">
              <span class="apair-title">${escHtml(title)}</span>
              <span class="apair-pill ${pillCls}"><span class="apair-dot"></span>${escHtml(stateLabel)}</span>
              ${keyBadge}
              <span class="apair-spacer"></span>
              <span class="apair-mono">${escHtml(d.mac)}</span>
            </div>
            <div class="apair-meta">
              <span>Serial: <strong>${escHtml(d.serial || '—')}</strong></span>
              ${d.product_type ? `<span>PT: ${escHtml(d.product_type)}</span>` : ''}
              ${d.seen ? `<span>RSSI: ${escHtml(d.rssi)} dBm</span>` : '<span>Not currently advertising</span>'}
              <span>P-256 Key: ${d.has_priv ? 'stored' : 'fallback'}</span>
            </div>
            <div class="apair-actions">
              <label class="apair-toggle">
                <input type="checkbox" data-act="autoconnect" data-mac="${escHtml(d.mac)}" ${d.auto_connect ? 'checked' : ''}>
                Auto-Connect
              </label>
              ${isActive
                ? `<button type="button" data-act="disconnect" data-mac="${escHtml(d.mac)}">Disconnect</button>`
                : `<button type="button" class="primary" data-act="connect" data-mac="${escHtml(d.mac)}">Connect</button>`}
              <button type="button" data-act="edit-keys" data-mac="${escHtml(d.mac)}">Upload / Edit Keys</button>
              <button type="button" data-act="regen-keys" data-mac="${escHtml(d.mac)}">Generate New Keys</button>
              <button type="button" data-act="export-keys" data-mac="${escHtml(d.mac)}">Export Keys</button>
              <button type="button" class="danger" data-act="delete" data-mac="${escHtml(d.mac)}">Remove</button>
            </div>
          </div>`;
      }).join('');
    }

    this._bindDeviceListActions();
    if (snap && snap.mac) {
      const host = snap.list === 'unk' ? unkList : knownList;
      const escAttr = (v) => String(v).replace(/["\\]/g, '\\$&');
      const m = escAttr(snap.mac);
      let next = null;
      if (snap.act) {
        next = host?.querySelector?.(`[data-act="${escAttr(snap.act)}"][data-mac="${m}"]`);
        if (!next && (snap.act === 'connect' || snap.act === 'disconnect')) {
          const alt = snap.act === 'connect' ? 'disconnect' : 'connect';
          next = host?.querySelector?.(`[data-act="${alt}"][data-mac="${m}"]`);
        }
      }
      next = next || host?.querySelector?.(`[data-card-mac="${m}"]`) || knownList?.querySelector?.('[data-card-mac]') || unkList?.querySelector?.('[data-card-mac]');
      next?.focus?.({ preventScroll: true });
    }
  }

  _bindDeviceListActions() {
    this.el.querySelectorAll('[data-act="pair-guest"]').forEach((btn) => {
      btn.addEventListener('click', () => this._pairUnknownGuest(btn.dataset));
    });
    this.el.querySelectorAll('[data-act="cfg-unk"]').forEach((btn) => {
      btn.addEventListener('click', () => {
        this._fillKeyForm({
          mac: btn.dataset.mac,
          product_code: btn.dataset.code,
          model: btn.dataset.model,
          product_type: btn.dataset.pt,
          serial: btn.dataset.serial,
          guest: true,
          auto_connect: true,
        });
        this._switchTab('keys');
      });
    });
    this.el.querySelectorAll('[data-act="autoconnect"]').forEach((cb) => {
      cb.addEventListener('change', () => this._toggleAutoConnect(cb.dataset.mac, cb.checked));
    });
    this.el.querySelectorAll('[data-act="connect"]').forEach((btn) => {
      btn.addEventListener('click', () => this._connectDevice(btn.dataset.mac));
    });
    this.el.querySelectorAll('[data-act="disconnect"]').forEach((btn) => {
      btn.addEventListener('click', () => this._disconnectDevice(btn.dataset.mac));
    });
    this.el.querySelectorAll('[data-act="edit-keys"]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const d = this._data.known.find((x) => x.mac === btn.dataset.mac);
        if (d) this._fillKeyForm(d);
        this._switchTab('keys');
      });
    });
    this.el.querySelectorAll('[data-act="regen-keys"]').forEach((btn) => {
      btn.addEventListener('click', () => this._regenKeysForKnown(btn.dataset.mac));
    });
    this.el.querySelectorAll('[data-act="export-keys"]').forEach((btn) => {
      btn.addEventListener('click', () => this._exportKeys(btn.dataset.mac));
    });
    this.el.querySelectorAll('[data-act="delete"]').forEach((btn) => {
      btn.addEventListener('click', () => this._deleteKnown(btn.dataset.mac));
    });
  }

  async _pairUnknownGuest(ds) {
    if (!await this._ensureRunning()) return;
    const priv = generateLocalPrivateKeyHex();
    const uid = generateGuestUuidV4();
    this._setNote('devNote', `Pairing ${ds.mac} with fresh local guest keys…`);
    try {
      await this.ws.call('anker.pair', {
        action: 'connect',
        mac: ds.mac,
        product_code: ds.code || '',
        model: ds.model || '',
        product_type: ds.pt || '',
        serial: ds.serial || '',
        user_id: uid,
        private_key: priv,
        guest: true,
        auto_connect: true,
      });
      this._setNote('devNote', `Connecting to ${ds.mac} — watch for the button confirmation prompt.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Pair failed: ${e?.message || e}`, 'err');
    }
  }

  async _connectDevice(mac) {
    if (!await this._ensureRunning()) return;
    this._setNote('devNote', `Connecting to ${mac}…`);
    try {
      await this.ws.call('anker.pair', { action: 'connect', mac });
      this._setNote('devNote', `Connecting to ${mac}…`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Connect failed: ${e?.message || e}`, 'err');
    }
  }

  async _disconnectDevice(mac) {
    this._setNote('devNote', `Disconnecting ${mac}…`);
    try {
      await this.ws.call('anker.pair', { action: 'disconnect', mac });
      this._setNote('devNote', `Disconnected ${mac}.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Disconnect failed: ${e?.message || e}`, 'err');
    }
  }

  async _toggleAutoConnect(mac, enabled) {
    try {
      await this.ws.call('anker.pair', { action: 'autoconnect', mac, auto_connect: !!enabled });
      this._setNote('devNote', `Auto-connect ${enabled ? 'enabled' : 'disabled'} for ${mac}.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Auto-connect update failed: ${e?.message || e}`, 'err');
      await this.refresh();
    }
  }

  async _regenKeysForKnown(mac) {
    const d = this._data.known.find((x) => x.mac === mac);
    const label = d ? `${d.product_code || d.model || mac} (${mac})` : mac;
    if (!await this._confirmAction({
      title: 'Generate New Local Keys',
      message: `Generate brand-new local P-256 key and guest UUID for ${label}? You will need to confirm once on the device button on next connect.`,
      ok: 'Generate',
      danger: true,
    })) {
      return;
    }
    try {
      const priv = generateLocalPrivateKeyHex();
      const uid = generateGuestUuidV4();
      await this.ws.call('anker.pair', {
        action: 'save',
        mac,
        user_id: uid,
        private_key: priv,
        guest: true,
      });
      this._setNote('devNote', `Generated new local guest keys for ${mac}. Click Connect to pair.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Key generation failed: ${e?.message || e}`, 'err');
    }
  }

  async _exportKeys(mac) {
    try {
      const exp = await this.ws.call('anker.pair', { action: 'export', mac });
      if (!exp || !exp.mac) throw new Error('Empty export payload');
      exp.exported_at = new Date().toISOString();
      const fname = buildExportFilename(exp);
      downloadJson(fname, exp);
      this._setNote('devNote', `Exported ${fname}.`, 'ok');
      this._setNote('keyNote', `Exported ${fname}.`, 'ok');
    } catch (e) {
      this._setNote('devNote', `Export failed: ${e?.message || e}`, 'err');
      this._setNote('keyNote', `Export failed: ${e?.message || e}`, 'err');
    }
  }

  async _deleteKnown(mac) {
    if (!await this._confirmAction({
      title: 'Remove Known Device',
      message: `Remove known device ${mac} and delete its stored keys from the board?`,
      ok: 'Remove',
      danger: true,
    })) {
      return;
    }
    try {
      await this.ws.call('anker.pair', { action: 'delete', mac });
      this._setNote('devNote', `Removed ${mac}.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('devNote', `Remove failed: ${e?.message || e}`, 'err');
    }
  }

  /* ---- Keys Tab ---- */

  _populatePrefillSelect() {
    const sel = this.$('keyPrefill');
    if (!sel) return;
    const prev = sel.value;
    const opts = ['<option value="">— Select known or nearby device —</option>'];
    for (const d of this._data.known) {
      const lbl = `[Known] ${d.product_code || d.model || 'Anker'} · ${d.serial || 'no SN'} · ${d.mac}`;
      opts.push(`<option value="k:${escHtml(d.mac)}">${escHtml(lbl)}</option>`);
    }
    for (const d of this._data.discovered) {
      if (d.known) continue;
      const lbl = `[Nearby] ${d.product_code || d.model || 'Anker'} · ${d.name || 'no name'} · ${d.mac}`;
      opts.push(`<option value="u:${escHtml(d.mac)}">${escHtml(lbl)}</option>`);
    }
    const html = opts.join('');
    if (html === this._prefillKey) return;
    this._prefillKey = html;
    sel.innerHTML = html;
    if ([...(sel.options || [])].some((o) => o.value === prev)) sel.value = prev;
  }

  _applyPrefill() {
    const val = this.$('keyPrefill').value;
    if (!val) return;
    const mac = val.slice(2);
    if (val.startsWith('k:')) {
      const d = this._data.known.find((x) => x.mac === mac);
      if (d) this._fillKeyForm(d);
    } else {
      const d = this._data.discovered.find((x) => x.mac === mac);
      if (d) {
        const serialGuess = d.name && !d.name.startsWith('Anker ') ? d.name : '';
        this._fillKeyForm({
          mac: d.mac,
          product_code: d.product_code,
          model: d.model,
          product_type: d.product_type,
          serial: serialGuess,
          guest: true,
          auto_connect: true,
        });
      }
    }
  }

  _fillKeyForm(d) {
    this.$('kCode').value = d.product_code || '';
    this.$('kModel').value = d.model || '';
    this.$('kSerial').value = d.serial || '';
    this.$('kMac').value = d.mac || '';
    this.$('kType').value = d.guest === false ? 'cloud' : 'guest';
    this.$('kUid').value = d.user_id || '';
    this.$('kPriv').value = '';
    this.$('kAuto').checked = d.auto_connect !== false;
    this._formPt = d.product_type || '';
  }

  _generateKeysInForm() {
    this.$('kPriv').value = generateLocalPrivateKeyHex();
    this.$('kUid').value = generateGuestUuidV4();
    this.$('kType').value = 'guest';
    this._setNote('keyNote', 'Generated fresh local P-256 private key and Guest UUID v4 in form. Click Save Keys to store on the board.', 'ok');
  }

  async _handleKeyFileUpload(e) {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    try {
      const text = await file.text();
      const entries = parseKeyBundleJson(text);
      if (!entries.length) throw new Error('No device entries found in JSON file');
      if (entries.length === 1) {
        const d = entries[0];
        this._fillKeyForm(d);
        if (d.private_key) this.$('kPriv').value = d.private_key;
        this._setNote('keyNote', `Loaded key bundle from ${file.name}. Verify Model / Serial / MAC and click Save Keys.`, 'ok');
      } else {
        let imported = 0;
        let skipped = 0;
        for (const d of entries) {
          if (!d.mac) { skipped++; continue; }
          const payload = {
            mac: d.mac,
            product_code: d.product_code,
            model: d.model,
            product_type: d.product_type,
            serial: d.serial,
            user_id: d.user_id,
            guest: d.guest,
            auto_connect: d.auto_connect,
          };
          if (isValidPrivateKeyHex(d.private_key)) payload.private_key = d.private_key;
          await this.ws.call('anker.pair', { action: 'save', ...payload });
          imported++;
        }
        this._setNote('keyNote', `Imported ${imported} device(s) from ${file.name}${skipped ? ` (${skipped} skipped without MAC)` : ''}.`, 'ok');
        await this.refresh();
      }
    } catch (err) {
      this._setNote('keyNote', `Upload failed: ${err?.message || err}`, 'err');
    }
  }

  async _saveFromForm(alsoConnect) {
    const mac = normalizeMac(this.$('kMac').value);
    if (!mac) {
      this._setNote('keyNote', 'Enter a valid BLE MAC address (e.g. AA:BB:CC:DD:EE:FF).', 'err');
      return;
    }
    const priv = this.$('kPriv').value.trim();
    if (priv && !isValidPrivateKeyHex(priv)) {
      this._setNote('keyNote', 'Private key must be a valid 64-character hex secp256r1 scalar.', 'err');
      return;
    }
    const existing = this._data.known.find((x) => x.mac === mac);
    const payload = {
      mac,
      product_code: this.$('kCode').value.trim(),
      model: this.$('kModel').value.trim(),
      product_type: this._formPt || existing?.product_type || '',
      serial: this.$('kSerial').value.trim(),
      user_id: this.$('kUid').value.trim(),
      guest: this.$('kType').value === 'guest',
      auto_connect: this.$('kAuto').checked,
    };
    if (priv) {
      payload.private_key = priv;
    } else if (!existing) {
      payload.private_key = generateLocalPrivateKeyHex();
    }
    if (!payload.user_id && payload.guest) {
      payload.user_id = generateGuestUuidV4();
    }
    try {
      await this.ws.call('anker.pair', { action: 'save', ...payload });
      this.$('kPriv').value = '';
      this.$('kUid').value = payload.user_id;
      this._setNote('keyNote', `Saved keys for ${mac} (${payload.product_code || 'Anker'} ${payload.serial || ''}).`, 'ok');
      if (alsoConnect) {
        this._switchTab('devices');
        await this._connectDevice(mac);
      } else {
        await this.refresh();
      }
    } catch (e) {
      this._setNote('keyNote', `Save failed: ${e?.message || e}`, 'err');
    }
  }

  async _exportFromForm() {
    const mac = normalizeMac(this.$('kMac').value);
    if (!mac) {
      this._setNote('keyNote', 'Select a known device or enter its MAC address to export.', 'err');
      return;
    }
    await this._exportKeys(mac);
  }

  /* ---- Anker Cloud Import Tab ---- */

  async _probeCloudHost() {
    let avail = false;
    try {
      const res = await fetch('/api/host/anker/status', { cache: 'no-store' });
      if (res.ok) {
        const d = await res.json().catch(() => null);
        avail = !!(d && d.ok === true && d.available === true);
      }
    } catch {
      avail = false;
    }
    if (this._disposed) return;
    this._cloudAvailable = avail;
    this.$('cloudHostBox').hidden = !avail;
    this.$('cloudCliBox').hidden = avail;
  }

  async _cloudLogin() {
    if (this._busy) return;
    const email = this.$('cEmail').value.trim();
    const password = this.$('cPass').value;
    if (!email || !password) {
      this._setNote('cloudNote', 'Enter your Anker account email and password.', 'err');
      return;
    }
    this._busy = true;
    this.$('cLoginBtn').disabled = true;
    this._setNote('cloudNote', 'Signing in to Anker cloud…');
    try {
      const res = await fetch('/api/host/anker/login', {
        method: 'POST',
        cache: 'no-store',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          email,
          password,
          country: this.$('cCountry').value || 'US',
          region: this.$('cRegion').value || null,
          tz_offset_sec: localTzOffsetSec(),
          fetch_devices: true,
        }),
      });
      const data = await res.json().catch(() => null);
      if (!res.ok || !data || data.ok !== true) {
        this._setNote('cloudNote', data?.message || data?.error || `Sign-in failed (HTTP ${res.status})`, 'err');
        return;
      }
      this._cloudResult = {
        user_id: data.user_id || '',
        region: data.region || 'US',
        devices: Array.isArray(data.devices) ? data.devices : [],
      };
      this._renderCloudResults();
      const warn = data.warning ? ` (${data.warning})` : '';
      this._setNote('cloudNote', `Signed in (${this._cloudResult.region}). Import any device below to save its cloud key on the board.${warn}`, 'ok');
    } catch {
      this._setNote('cloudNote', 'Could not reach local BTGW host for Anker cloud sign-in.', 'err');
    } finally {
      this.$('cPass').value = '';
      this.$('cLoginBtn').disabled = false;
      this._busy = false;
    }
  }

  _renderCloudResults() {
    const r = this._cloudResult;
    const box = this.$('cloudResBox');
    if (!r) { box.hidden = true; return; }
    box.hidden = false;
    this.$('cloudUidInfo').textContent = `Region: ${r.region} · user_id: ${shortUid(r.user_id)}`;
    const list = this.$('cloudDevList');
    if (!r.devices.length) {
      list.innerHTML = `<div class="apair-empty">No bound devices returned by Anker cloud. Use the nearby device selector below to apply your cloud user_id to any discovered device.</div>`;
    } else {
      list.innerHTML = r.devices.map((d, idx) => {
        const mac = normalizeMac(d.mac || '');
        const title = d.name || d.sku || 'Anker Device';
        return `
          <div class="apair-card" tabindex="0">
            <div class="apair-card-top">
              <span class="apair-title">${escHtml(title)}</span>
              ${d.sku ? `<span class="apair-badge cloud">${escHtml(d.sku)}</span>` : ''}
              <span class="apair-spacer"></span>
              <span class="apair-mono">${escHtml(mac || 'no MAC in cloud reply')}</span>
            </div>
            <div class="apair-meta">
              ${d.sn ? `<span>Serial: <strong>${escHtml(d.sn)}</strong></span>` : ''}
            </div>
            <div class="apair-actions">
              ${mac
                ? `<button type="button" class="primary" data-cimp="${idx}">Import to Known Devices</button>`
                : `<button type="button" data-cfill="${idx}">Fill in Keys Tab (add MAC)</button>`}
            </div>
          </div>`;
      }).join('');
      list.querySelectorAll('[data-cimp]').forEach((b) => {
        b.addEventListener('click', () => this._importCloudDevices([r.devices[Number(b.dataset.cimp)]]));
      });
      list.querySelectorAll('[data-cfill]').forEach((b) => {
        b.addEventListener('click', () => {
          const d = r.devices[Number(b.dataset.cfill)];
          this._fillKeyForm({
            product_code: d.sku || '',
            model: d.name || '',
            serial: d.sn || '',
            mac: normalizeMac(d.mac || ''),
            user_id: r.user_id,
            guest: false,
            auto_connect: true,
          });
          this._switchTab('keys');
        });
      });
    }
    this._populateCloudNearbySelect();
  }

  _populateCloudNearbySelect() {
    const sel = this.$('cNearbySel');
    if (!sel) return;
    const prev = sel.value;
    const opts = ['<option value="">— Select nearby or known device —</option>'];
    const seen = new Set();
    for (const d of this._data.discovered) {
      seen.add(d.mac);
      opts.push(`<option value="${escHtml(d.mac)}">[Nearby] ${escHtml(d.product_code || d.model || 'Anker')} · ${escHtml(d.name || '')} · ${escHtml(d.mac)}</option>`);
    }
    for (const d of this._data.known) {
      if (seen.has(d.mac)) continue;
      opts.push(`<option value="${escHtml(d.mac)}">[Known] ${escHtml(d.product_code || d.model || 'Anker')} · ${escHtml(d.serial || '')} · ${escHtml(d.mac)}</option>`);
    }
    const html = opts.join('');
    if (html === this._cloudNearbyKey) return;
    this._cloudNearbyKey = html;
    sel.innerHTML = html;
    if ([...(sel.options || [])].some((o) => o.value === prev)) sel.value = prev;
  }

  async _importCloudDevices(devs) {
    const r = this._cloudResult;
    if (!r || !r.user_id) return;
    let saved = 0;
    let skipped = 0;
    try {
      for (const d of devs) {
        const mac = normalizeMac(d.mac || '');
        if (!mac) { skipped++; continue; }
        const existing = this._data.known.find((x) => x.mac === mac);
        const payload = {
          mac,
          product_code: d.sku || existing?.product_code || '',
          model: d.name || existing?.model || '',
          serial: d.sn || existing?.serial || '',
          user_id: r.user_id,
          guest: false,
          auto_connect: existing ? existing.auto_connect : true,
        };
        if (!existing || !existing.has_priv) {
          payload.private_key = generateLocalPrivateKeyHex();
        }
        await this.ws.call('anker.pair', { action: 'save', ...payload });
        saved++;
      }
      this._setNote('cloudNote', `Imported ${saved} cloud device(s) to board${skipped ? ` (${skipped} had no MAC — fill in Keys tab)` : ''}.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('cloudNote', `Import failed: ${e?.message || e}`, 'err');
    }
  }

  async _applyCloudToNearby() {
    const r = this._cloudResult;
    const mac = this.$('cNearbySel').value;
    if (!r || !r.user_id || !mac) {
      this._setNote('cloudNote', 'Sign in first and choose a device.', 'err');
      return;
    }
    const disc = this._data.discovered.find((x) => x.mac === mac);
    const known = this._data.known.find((x) => x.mac === mac);
    const serialGuess = disc?.name && !disc.name.startsWith('Anker ') ? disc.name : (known?.serial || '');
    const payload = {
      mac,
      product_code: disc?.product_code || known?.product_code || '',
      model: disc?.model || known?.model || '',
      product_type: disc?.product_type || known?.product_type || '',
      serial: serialGuess,
      user_id: r.user_id,
      guest: false,
      auto_connect: known ? known.auto_connect : true,
    };
    if (!known || !known.has_priv) {
      payload.private_key = generateLocalPrivateKeyHex();
    }
    try {
      await this.ws.call('anker.pair', { action: 'save', ...payload });
      this._setNote('cloudNote', `Saved cloud user_id for ${mac}.`, 'ok');
      await this.refresh();
    } catch (e) {
      this._setNote('cloudNote', `Save failed: ${e?.message || e}`, 'err');
    }
  }

  async _copyCliCmd() {
    const txt = this.$('cloudCliCmd').textContent || '';
    try {
      await navigator.clipboard.writeText(txt);
      this._setNote('cloudCliNote', 'Copied CLI command.', 'ok');
    } catch {
      this._setNote('cloudCliNote', 'Select and copy the command above.');
    }
  }

  saveState() {
    return { tab: this._tab };
  }

  restoreState(st) {
    if (st && typeof st.tab === 'string') this._switchTab(st.tab);
  }

  dispose() {
    this._disposed = true;
    this._clearPromptTimer();
    this._stopScanPolling();
    if (this.$('cPass')) this.$('cPass').value = '';
    if (this.$('kPriv')) this.$('kPriv').value = '';
    for (const off of this._offs) { try { off(); } catch {} }
    this._offs = [];
  }
}

/* ---- PEX UI Registration Entrypoints ---- */

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('anker_pair register(app): app is required');
  if (instances.has(app)) unregister(app);

  acquireStyle();
  const box = { win: null, saved: savedState };
  instances.set(app, box);

  app.addWindow?.(
    WIN_ID,
    { title: 'Anker Pairing', short: 'Anker Pairing', group: 'Anker' },
    (el) => {
      const win = new AnkerPairWindow(el, app, box.saved);
      box.win = win;
      box.saved = null;
      return win;
    },
  );
  return box;
}

export function unregister(app) {
  const box = instances.get(app);
  if (!box) return;
  instances.delete(app);
  try {
    box.win?.dispose?.();
  } finally {
    app?.removeWindow?.(WIN_ID);
    releaseStyle();
  }
}

export function saveState(app) {
  return instances.get(app)?.win?.saveState?.();
}

export function restoreState(app, state) {
  const box = instances.get(app);
  if (!box) return;
  if (box.win) box.win.restoreState(state);
  else box.saved = state;
}
