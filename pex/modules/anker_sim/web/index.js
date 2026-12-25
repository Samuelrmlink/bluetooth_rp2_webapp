// Anker Solix C1000 Simulator & Active MITM PEX Window (`js/pexui/anker_sim/index.js`).
//
// Registered automatically by optional `anker_sim.m33.pex` when running:
//   pex_ui_register("anker_sim", "Anker Sim / MITM", "js/pexui/anker_sim/index.js")
//
// Zero external imports — works over LAN WebSocket, WireGuard, Peer-forwarding,
// BLE NUS, Web Serial, and Hosted mode.

const WIN_ID = 'anker_sim';
const STYLE_ID = 'anker-sim-mitm-style';
const MAX_FRAMES = 1000;

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.asim-win { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; background: var(--bg); color: var(--fg); }
.asim-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.asim-sub { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 5px 8px; border-bottom: 1px solid var(--border); font-size: 11.5px; }
.asim-win select, .asim-win input[type="text"], .asim-win input[type="number"] {
  font: inherit; background: var(--bg); color: var(--fg);
  border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.asim-win label { display: inline-flex; align-items: center; gap: 4px; color: var(--dim); white-space: nowrap; }
.asim-pill { display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px; border: 1px solid var(--border); font-size: 11px; font-weight: 500; }
.asim-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--dim); }
.asim-pill.on .asim-dot { background: #4fd07f; }
.asim-pill.mitm .asim-dot { background: #61afef; }
.asim-pill.err .asim-dot { background: #e06c75; }
.asim-tabs { display: flex; gap: 4px; padding: 4px 8px 0; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.asim-tab { padding: 4px 10px; border: 1px solid transparent; border-bottom: none; border-radius: 4px 4px 0 0; background: transparent; color: var(--dim); cursor: pointer; font-size: 11.5px; }
.asim-tab.on { background: var(--bg); color: var(--fg); border-color: var(--border); font-weight: 600; }
.asim-pane { flex: 1 1 auto; min-height: 0; overflow: auto; display: none; padding: 6px 8px; }
.asim-pane.on { display: flex; flex-direction: column; gap: 6px; }
.asim-log { flex: 1 1 auto; min-height: 0; overflow: auto; font: 11.5px/1.4 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; background: #0b0d11; color: #d8dee9; border: 1px solid var(--border); border-radius: 4px; padding: 4px; }
.asim-row { padding: 4px 6px; border-bottom: 1px solid rgba(255,255,255,0.06); }
.asim-row.unk { background: rgba(229,192,123,0.10); border-left: 3px solid #e5c07b; }
.asim-row.mark { background: rgba(97,175,239,0.16); border-left: 3px solid #61afef; color: #9ecbff; font-weight: 600; }
.asim-row-hd { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.asim-dir { padding: 0 5px; border-radius: 3px; font-weight: 700; font-size: 10.5px; }
.asim-dir.p2d { background: rgba(97,175,239,0.22); color: #7cc4fa; }
.asim-dir.d2p { background: rgba(152,195,121,0.22); color: #a3be8c; }
.asim-dir.inj_d, .asim-dir.inj_p { background: rgba(198,120,221,0.25); color: #d8a6f0; }
.asim-op { font-weight: 700; color: #eceff4; }
.asim-op.unk { color: #e5c07b; }
.asim-badge { font-size: 10px; padding: 0 4px; border-radius: 3px; border: 1px solid rgba(255,255,255,0.16); color: #a0aec0; }
.asim-badge.unk { border-color: #e5c07b; color: #e5c07b; }
.asim-badge.mark { border-color: #61afef; color: #7cc4fa; }
.asim-tlvs { display: flex; flex-wrap: wrap; gap: 4px; margin-top: 3px; }
.asim-tlv { font-size: 10.5px; padding: 1px 5px; border-radius: 3px; background: rgba(255,255,255,0.06); color: #cbd5e1; }
.asim-tlv.unk { background: rgba(229,192,123,0.18); color: #f6d58b; border: 1px solid rgba(229,192,123,0.45); }
.asim-hex { font-size: 10.5px; color: #7c8aa5; margin-top: 2px; word-break: break-all; }
.asim-tbl { width: 100%; border-collapse: collapse; font: 11.5px ui-monospace, monospace; }
.asim-tbl th, .asim-tbl td { text-align: left; padding: 4px 6px; border-bottom: 1px solid var(--border); vertical-align: top; }
.asim-tbl tr.unk td { background: rgba(229,192,123,0.10); }
.asim-grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(185px, 1fr)); gap: 8px; }
.asim-card { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; background: var(--bg2, transparent); }
.asim-foot { display: flex; flex-wrap: wrap; align-items: center; gap: 10px; padding: 3px 8px; border-top: 1px solid var(--border); font-size: 11px; color: var(--dim); background: var(--bg2, transparent); }
.asim-spacer { flex: 1 1 auto; }
`;
  document.head.appendChild(st);
}

function releaseStyle() {
  styleUsers = Math.max(0, styleUsers - 1);
  if (styleUsers === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}

export function escHtml(s) {
  return String(s ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function formatTlvSummary(t) {
  const tag = t.tag || `0x${Number(t.tag_n || 0).toString(16).padStart(2, '0')}`;
  const name = t.name ? ` ${t.name}` : '';
  let val = '';
  if (t.val !== undefined) val = `=${t.val}`;
  else if (t.str !== undefined) val = `="${t.str}"`;
  else if (t.hex) val = `=${t.hex.length > 24 ? `${t.hex.slice(0, 24)}…` : t.hex}`;
  return `${tag}${name}${val}`;
}

export function framesToJsonl(frames) {
  return (frames || []).map((f) => JSON.stringify(f)).join('\n') + (frames?.length ? '\n' : '');
}

class AnkerSimWindow {
  constructor(el, app, saved = null) {
    this.el = el;
    this.app = app;
    this.ws = app.ws;
    this._offs = [];
    this._frames = [];
    this._status = null;
    this._catalog = [];
    this._profiles = [];
    this._activeTab = saved?.tab || 'frames';
    this._stick = true;
    this._disposed = false;

    this._render();
    this._wireDom();
    this._wireBus();
    if (saved) this.restoreState(saved);
    this.refreshAll();
  }

  _render() {
    this.el.innerHTML = `
      <div class="asim-win">
        <div class="asim-bar">
          <span class="asim-pill" data-k="pill"><span class="asim-dot"></span><span data-k="pillText">Idle</span></span>
          <label>Product
            <select data-k="profile" style="max-width:190px">
              <option value="A1761">A1761 (B105) SOLIX C1000</option>
              <option value="A1790P">A1790P (B112) SOLIX F3800+</option>
              <option value="A1790">A1790 (B106) SOLIX F3800</option>
              <option value="GENERIC">GENERIC (Custom PT)</option>
            </select>
          </label>
          <label>PT <input type="text" data-k="ptHex" placeholder="B112" maxlength="4" style="width:48px"></label>
          <label>Mode
            <select data-k="mode">
              <option value="sim">Simulator (Standalone)</option>
              <option value="mitm">Active MITM Proxy</option>
              <option value="passthrough">Raw Passthrough</option>
            </select>
          </label>
          <label>Target MAC
            <input type="text" data-k="target" placeholder="auto or AA:BB:..." style="width:132px">
          </label>
          <button data-k="scanBtn">Scan Anker</button>
          <select data-k="scanSel" style="max-width:170px;display:none"></select>
          <button data-k="startBtn">Start</button>
          <button data-k="stopBtn">Stop</button>
          <label><input type="checkbox" data-k="autoAck" checked> Auto-ACK unk</label>
          <label><input type="checkbox" data-k="autoProf" checked> Auto-profile</label>
          <span class="asim-spacer"></span>
          <button data-k="clearBtn">Clear</button>
          <button data-k="exportBtn">Export JSONL</button>
        </div>

        <div class="asim-sub">
          <label>Mark <input type="text" data-k="markIn" placeholder="e.g. tap_ups_mode" style="width:170px"></label>
          <button data-k="markBtn">Set Mark</button>
          <label>SD JSONL <input type="text" data-k="sdPath" placeholder="sd:/anker_mitm.jsonl" style="width:165px"></label>
          <button data-k="applyCfgBtn">Apply Config</button>
          <span class="asim-spacer"></span>
          <span data-k="linkInfo" style="color:var(--dim)"></span>
        </div>

        <div class="asim-tabs">
          <button class="asim-tab on" data-tab="frames">Live Frames</button>
          <button class="asim-tab" data-tab="catalog">Opcode Catalog</button>
          <button class="asim-tab" data-tab="sim">Simulator State</button>
          <button class="asim-tab" data-tab="inject">Inject</button>
        </div>

        <div class="asim-pane on" data-pane="frames">
          <div style="display:flex;flex-wrap:wrap;gap:8px;align-items:center">
            <label><input type="checkbox" data-k="unkOnly"> Unknown opcodes/tags only</label>
            <label>Dir
              <select data-k="dirFilt">
                <option value="all">All</option>
                <option value="p2d">Phone → Dev</option>
                <option value="d2p">Dev → Phone</option>
                <option value="inj">Injected</option>
              </select>
            </label>
            <label>Filter <input type="text" data-k="opFilt" placeholder="0x004a or tag..." style="width:130px"></label>
            <label><input type="checkbox" data-k="showHex"> Show plaintext hex</label>
            <span class="asim-spacer"></span>
            <button data-k="pullFramesBtn">Sync Ring</button>
          </div>
          <div class="asim-log" data-k="log"></div>
        </div>

        <div class="asim-pane" data-pane="catalog">
          <div style="display:flex;gap:8px;align-items:center">
            <button data-k="refreshCatBtn">Refresh Catalog</button>
            <span data-k="catSummary" style="color:var(--dim)"></span>
          </div>
          <div style="overflow:auto;flex:1 1 auto">
            <table class="asim-tbl">
              <thead>
                <tr><th>Dir</th><th>FT</th><th>Opcode</th><th>Name</th><th>Hits</th><th>Tags Seen</th><th>Unknown Tags</th><th>Sample PT</th></tr>
              </thead>
              <tbody data-k="catBody"></tbody>
            </table>
          </div>
        </div>

        <div class="asim-pane" data-pane="sim">
          <div class="asim-grid">
            <div class="asim-card">
              <strong>Battery &amp; Thermal</strong>
              <label>Battery % <input type="number" data-st="battery_pct" min="0" max="100" value="78" style="width:64px"></label>
              <label>BMS Temp °C <input type="number" data-st="bms_temp_c" min="-20" max="80" value="27" style="width:64px"></label>
              <label>AC Charge Limit W <input type="number" data-st="ac_charge_power_w" min="100" max="1300" step="50" value="600" style="width:72px"></label>
            </div>
            <div class="asim-card">
              <strong>Power Flows (W)</strong>
              <label>AC In W <input type="number" data-st="ac_input_w" min="0" max="1800" value="0" style="width:72px"></label>
              <label>Solar In W <input type="number" data-st="solar_input_w" min="0" max="600" value="85" style="width:72px"></label>
              <label>AC Out W <input type="number" data-st="ac_output_w" min="0" max="2400" value="120" style="width:72px"></label>
              <label>USB-C PD1 W <input type="number" data-st="pd1_w" min="0" max="100" value="30" style="width:72px"></label>
            </div>
            <div class="asim-card">
              <strong>Outputs &amp; UI</strong>
              <label><input type="checkbox" data-stb="ac_output_enabled" checked> AC Output Enabled</label>
              <label><input type="checkbox" data-stb="car_output_enabled"> Car 12V Enabled</label>
              <label><input type="checkbox" data-stb="screen_enabled" checked> Screen Enabled</label>
              <label>Ambient Light
                <select data-st="ambient_light">
                  <option value="0">Off (0)</option>
                  <option value="1">Low (1)</option>
                  <option value="2">Med (2)</option>
                  <option value="3">High/SOS (3)</option>
                </select>
              </label>
            </div>
          </div>
          <div style="display:flex;gap:8px;align-items:center">
            <button data-k="applySimBtn">Apply &amp; Push 0x0840</button>
            <span data-k="simMsg" style="color:var(--dim)"></span>
          </div>
        </div>

        <div class="asim-pane" data-pane="inject">
          <div class="asim-card" style="max-width:560px">
            <strong>Inject Arbitrary Anker FF09 Frame</strong>
            <div style="display:flex;flex-wrap:wrap;gap:8px">
              <label>Target
                <select data-k="injTarget">
                  <option value="dev">Real C1000 (dev)</option>
                  <option value="phone">Phone (notify)</option>
                </select>
              </label>
              <label>FT (hex) <input type="text" data-k="injFt" value="0x0f" style="width:64px"></label>
              <label>Opcode (hex) <input type="text" data-k="injOp" value="0x0040" style="width:84px"></label>
              <label><input type="checkbox" data-k="injEnc" checked> Encrypt</label>
            </div>
            <label style="flex-direction:column;align-items:stretch">
              Plaintext Body Hex (e.g. a10121 for 0x0040 poll)
              <input type="text" data-k="injHex" value="a10121">
            </label>
            <div style="display:flex;gap:8px;align-items:center">
              <button data-k="injSendBtn">Send Frame</button>
              <span data-k="injMsg" style="color:var(--dim)"></span>
            </div>
          </div>
        </div>

        <div class="asim-foot">
          <span data-k="footStats">Frames: 0 | Unknown: 0 | Catalog: 0</span>
          <span class="asim-spacer"></span>
          <span data-k="footErr" style="color:#e06c75"></span>
        </div>
      </div>
    `;
    this.$ = (k) => this.el.querySelector(`[data-k="${k}"]`);
  }

  _wireDom() {
    this.el.querySelectorAll('.asim-tab').forEach((btn) => {
      btn.addEventListener('click', () => this._selectTab(btn.dataset.tab));
    });

    this.$('startBtn').addEventListener('click', () => this._start());
    this.$('stopBtn').addEventListener('click', () => this._call('anker_sim.stop', {}));
    this.$('applyCfgBtn').addEventListener('click', () => this._applyConfig());
    this.$('clearBtn').addEventListener('click', async () => {
      await this._call('anker_sim.clear', {});
      this._frames = [];
      this._catalog = [];
      this._renderFrames();
      this._renderCatalog();
    });
    this.$('exportBtn').addEventListener('click', () => this._exportJsonl());
    this.$('scanBtn').addEventListener('click', () => this._scan());
    this.$('profile').addEventListener('change', () => {
      const code = this.$('profile').value;
      const pr = this._profiles.find((p) => p.code === code);
      if (pr && pr.product_type) this.$('ptHex').value = pr.product_type;
    });
    this.$('scanSel').addEventListener('change', (e) => {
      if (e.target.value) this.$('target').value = e.target.value;
    });
    this.$('markBtn').addEventListener('click', () => this._sendMark());
    this.$('markIn').addEventListener('keydown', (e) => { if (e.key === 'Enter') this._sendMark(); });
    this.$('unkOnly').addEventListener('change', () => this._renderFrames());
    this.$('dirFilt').addEventListener('change', () => this._renderFrames());
    this.$('opFilt').addEventListener('input', () => this._renderFrames());
    this.$('showHex').addEventListener('change', () => this._renderFrames());
    this.$('pullFramesBtn').addEventListener('click', () => this._pullFrames());
    this.$('refreshCatBtn').addEventListener('click', () => this._refreshCatalog());
    this.$('applySimBtn').addEventListener('click', () => this._applySimState());
    this.$('injSendBtn').addEventListener('click', () => this._sendInject());

    const log = this.$('log');
    log.addEventListener('scroll', () => {
      this._stick = (log.scrollHeight - log.scrollTop - log.clientHeight) < 32;
    });
  }

  _wireBus() {
    if (!this.ws || typeof this.ws.on !== 'function') return;
    const on = (t, fn) => {
      const off = this.ws.on(t, fn);
      if (typeof off === 'function') this._offs.push(off);
    };
    on('anker_sim.frame', (d) => this._pushFrame(d));
    on('anker_sim.mark', (d) => this._pushFrame({ ...d, is_mark: true, mark: d.label || d.mark || '' }));
    on('anker_sim.state', (d) => this._applyStatus(d));
  }

  _selectTab(name) {
    this._activeTab = name;
    this.el.querySelectorAll('.asim-tab').forEach((b) => b.classList.toggle('on', b.dataset.tab === name));
    this.el.querySelectorAll('.asim-pane').forEach((p) => p.classList.toggle('on', p.dataset.pane === name));
    if (name === 'catalog') this._refreshCatalog();
  }

  async _call(op, params) {
    this.$('footErr').textContent = '';
    if (!this.ws?.connected) {
      this.$('footErr').textContent = 'Gateway disconnected';
      return null;
    }
    try {
      const r = await this.ws.call(op, params);
      if (op === 'anker_sim.status' || op === 'anker_sim.start' || op === 'anker_sim.stop' ||
          op === 'anker_sim.config' || op === 'anker_sim.set_state') {
        this._applyStatus(r);
      }
      return r;
    } catch (e) {
      this.$('footErr').textContent = e?.message || String(e);
      return null;
    }
  }

  async refreshAll() {
    await this._loadProfiles();
    await this._call('anker_sim.status', {});
    await this._pullFrames();
    await this._refreshCatalog();
  }

  async _loadProfiles() {
    const r = await this._call('anker_sim.profiles', {});
    if (r && Array.isArray(r.profiles) && r.profiles.length) {
      this._profiles = r.profiles;
      const sel = this.$('profile');
      const prev = sel.value;
      sel.innerHTML = r.profiles.map((p) =>
        `<option value="${escHtml(p.code)}">${escHtml(p.code)} (${escHtml(p.product_type)}) ${escHtml(p.default_adv_name)}${p.fam_gcm ? ' [GCM]' : ''}</option>`
      ).join('');
      if (prev && r.profiles.some((p) => p.code === prev)) sel.value = prev;
    }
  }

  async _applyConfig() {
    const cfg = {
      profile: this.$('profile').value,
      mode: this.$('mode').value,
      target_addr: this.$('target').value.trim(),
      auto_ack: this.$('autoAck').checked,
      auto_profile: this.$('autoProf').checked,
      sd_log_path: this.$('sdPath').value.trim(),
    };
    const pt = this.$('ptHex').value.trim();
    if (/^[0-9a-fA-F]{4}$/.test(pt)) cfg.product_type = pt.toUpperCase();
    return this._call('anker_sim.config', cfg);
  }

  async _start() {
    await this._applyConfig();
    await this._call('anker_sim.start', {});
  }

  async _scan() {
    const r = await this._call('anker_sim.scan', { duration_ms: 8000 });
    const sel = this.$('scanSel');
    if (!r || !Array.isArray(r.devices) || !r.devices.length) {
      sel.style.display = 'none';
      this.$('footErr').textContent = 'Scanning… click Scan C1000 again in 3s to list devices';
      return;
    }
    sel.innerHTML = '<option value="">Select scanned Anker…</option>' +
      r.devices.map((d) => `<option value="${escHtml(d.addr)}">${escHtml(d.name || d.product_type)} (${escHtml(d.product_type)}) ${escHtml(d.addr)} ${d.rssi}dBm</option>`).join('');
    sel.style.display = '';
  }

  async _sendMark() {
    const label = this.$('markIn').value.trim();
    await this._call('anker_sim.mark', { label });
  }

  async _pullFrames() {
    const r = await this._call('anker_sim.frames', { since_seq: 0, limit: 100 });
    if (r && Array.isArray(r.frames)) {
      this._frames = r.frames.slice(-MAX_FRAMES);
      this._renderFrames();
    }
  }

  async _refreshCatalog() {
    const r = await this._call('anker_sim.catalog', {});
    if (r && Array.isArray(r.entries)) {
      this._catalog = r.entries;
      this.$('catSummary').textContent = `${r.count} unique entries (${r.unknown_ops} unknown opcodes)`;
      this._renderCatalog();
    }
  }

  async _applySimState() {
    const p = { push: true };
    this.el.querySelectorAll('[data-st]').forEach((el) => { p[el.dataset.st] = Number(el.value) || 0; });
    this.el.querySelectorAll('[data-stb]').forEach((el) => { p[el.dataset.stb] = !!el.checked; });
    const r = await this._call('anker_sim.set_state', p);
    if (r) this.$('simMsg').textContent = 'Updated & pushed 0x0840';
  }

  async _sendInject() {
    const parseNum = (s) => /^0x/i.test(s.trim()) ? parseInt(s.trim().slice(2), 16) : parseInt(s.trim(), 10);
    const params = {
      target: this.$('injTarget').value,
      ft: parseNum(this.$('injFt').value) || 0x0f,
      op: parseNum(this.$('injOp').value) || 0,
      encrypt: this.$('injEnc').checked,
      body_hex: this.$('injHex').value.replace(/\s+/g, ''),
    };
    const r = await this._call('anker_sim.inject', params);
    if (r) this.$('injMsg').textContent = `Queued ${r.wire_len}B -> ${r.target}`;
  }

  _applyStatus(st) {
    if (!st || typeof st !== 'object') return;
    this._status = st;
    const pill = this.$('pill');
    pill.classList.remove('on', 'mitm', 'err');
    if (st.active) {
      pill.classList.add(st.mode === 'mitm' ? 'mitm' : 'on');
      this.$('pillText').textContent = `${(st.mode || '').toUpperCase()} ACTIVE`;
    } else {
      this.$('pillText').textContent = 'Idle';
    }
    if (st.mode) this.$('mode').value = st.mode;
    if (st.profile && document.activeElement !== this.$('profile')) {
      this.$('profile').value = st.profile;
    }
    if (st.product_type && document.activeElement !== this.$('ptHex')) {
      this.$('ptHex').value = st.product_type;
    }
    if (typeof st.auto_profile === 'boolean') this.$('autoProf').checked = st.auto_profile;
    if (typeof st.target_addr === 'string' && document.activeElement !== this.$('target')) {
      this.$('target').value = st.target_addr;
    }
    if (typeof st.sd_log_path === 'string' && document.activeElement !== this.$('sdPath')) {
      this.$('sdPath').value = st.sd_log_path;
    }
    if (st.sim_state) {
      this.$('autoAck').checked = !!st.sim_state.auto_ack;
      this.el.querySelectorAll('[data-st]').forEach((el) => {
        if (document.activeElement !== el && st.sim_state[el.dataset.st] !== undefined) {
          el.value = st.sim_state[el.dataset.st];
        }
      });
      this.el.querySelectorAll('[data-stb]').forEach((el) => {
        if (st.sim_state[el.dataset.stb] !== undefined) el.checked = !!st.sim_state[el.dataset.stb];
      });
    }
    const ph = st.phone_connected ? `Phone:${st.phone_cipher}(mtu ${st.phone_mtu})` : 'Phone:none';
    const dv = st.mode === 'sim' ? 'Dev:sim' : (st.dev_ready ? `Dev:${st.dev_cipher}(mtu ${st.dev_mtu})` : 'Dev:wait');
    this.$('linkInfo').textContent = `[${st.arch || '?'}] ${st.profile || '?'}(${st.product_type || '?'}) | ${ph} | ${dv} | MAC:${st.adv_mac || '?'}`;
    this.$('footStats').textContent =
      `Frames: ${st.frames_total || 0} | Unknown: ${st.frames_unknown || 0} | Catalog: ${st.catalog_count || 0} (${st.catalog_unknown || 0} unk) | Ring: ${st.ring_count || 0}/${st.ring_cap || 0}${st.ring_psram ? ' PSRAM' : ' SRAM'}`;
  }

  _pushFrame(f) {
    if (!f) return;
    this._frames.push(f);
    if (this._frames.length > MAX_FRAMES) this._frames.splice(0, this._frames.length - MAX_FRAMES);
    this._renderFrames();
  }

  _renderFrames() {
    const log = this.$('log');
    if (!log) return;
    const unkOnly = this.$('unkOnly').checked;
    const dirFilt = this.$('dirFilt').value;
    const opFilt = this.$('opFilt').value.trim().toLowerCase();
    const showHex = this.$('showHex').checked;

    const rows = [];
    for (const f of this._frames) {
      if (f.is_mark) {
        rows.push(`<div class="asim-row mark">#${f.seq || 0} [${f.ts_ms || 0}ms] MARK: ${escHtml(f.mark || f.label || '(cleared)')}</div>`);
        continue;
      }
      const isUnk = !f.known || (f.unknown_tags || 0) > 0;
      if (unkOnly && !isUnk) continue;
      if (dirFilt === 'p2d' && f.dir !== 'p2d') continue;
      if (dirFilt === 'd2p' && f.dir !== 'd2p') continue;
      if (dirFilt === 'inj' && !String(f.dir || '').startsWith('inj')) continue;
      if (opFilt) {
        const hay = `${f.op_hex || ''} ${f.op_name || ''} ${f.mark || ''} ${JSON.stringify(f.tlvs || [])}`.toLowerCase();
        if (!hay.includes(opFilt)) continue;
      }

      const tlvsHtml = Array.isArray(f.tlvs) && f.tlvs.length
        ? `<div class="asim-tlvs">${f.tlvs.map((t) => `<span class="asim-tlv ${t.known ? '' : 'unk'}">${escHtml(formatTlvSummary(t))}</span>`).join('')}</div>`
        : '';
      const hexHtml = (showHex || !Array.isArray(f.tlvs) || !f.tlvs.length) && f.pt_hex
        ? `<div class="asim-hex">pt(${f.pt_hex.length / 2}B): ${escHtml(f.pt_hex)}</div>`
        : '';

      rows.push(`
        <div class="asim-row ${isUnk ? 'unk' : ''}">
          <div class="asim-row-hd">
            <span style="color:#6c7a96">#${f.seq || 0} ${f.ts_ms || 0}ms</span>
            <span class="asim-dir ${escHtml(f.dir)}">${escHtml((f.dir || '?').toUpperCase())}</span>
            <span class="asim-op ${f.known ? '' : 'unk'}">FT:0x${Number(f.ft || 0).toString(16).padStart(2, '0')} ${escHtml(f.op_hex || '')} ${escHtml(f.op_name || '')}</span>
            <span class="asim-badge">${escHtml(f.cipher || 'plain')}</span>
            ${f.status !== undefined ? `<span class="asim-badge">st=${f.status}</span>` : ''}
            ${!f.known ? '<span class="asim-badge unk">NEW OP</span>' : ''}
            ${(f.unknown_tags || 0) > 0 ? `<span class="asim-badge unk">${f.unknown_tags} unk tag</span>` : ''}
            ${f.mark ? `<span class="asim-badge mark">${escHtml(f.mark)}</span>` : ''}
          </div>
          ${tlvsHtml}
          ${hexHtml}
        </div>
      `);
    }
    log.innerHTML = rows.join('') || '<div style="padding:10px;color:#6c7a96">No frames captured yet. Start simulator or MITM and connect Anker app.</div>';
    if (this._stick) log.scrollTop = log.scrollHeight;
  }

  _renderCatalog() {
    const tbody = this.$('catBody');
    if (!tbody) return;
    tbody.innerHTML = this._catalog.map((e) => {
      const isUnk = !e.known || (e.unknown_tags && e.unknown_tags.length > 0);
      return `
        <tr class="${isUnk ? 'unk' : ''}">
          <td>${escHtml(e.dir)}</td>
          <td>0x${Number(e.ft || 0).toString(16).padStart(2, '0')}</td>
          <td><b>${escHtml(e.op_hex)}</b></td>
          <td>${escHtml(e.op_name)}${e.known ? '' : ' <b>[NEW]</b>'}</td>
          <td>${e.count}</td>
          <td>${escHtml((e.tags || []).join(', '))}</td>
          <td style="color:#e5c07b">${escHtml((e.unknown_tags || []).join(', '))}</td>
          <td style="word-break:break-all;max-width:220px">${escHtml(e.sample_hex || '')}</td>
        </tr>
      `;
    }).join('') || '<tr><td colspan="8" style="color:var(--dim)">Catalog empty</td></tr>';
  }

  _exportJsonl() {
    const text = framesToJsonl(this._frames);
    const blob = new Blob([text], { type: 'application/x-ndjson' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `anker_mitm_${Date.now()}.jsonl`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  onShow() { this.refreshAll(); }
  onConnect() { this.refreshAll(); }

  saveState() {
    return {
      tab: this._activeTab,
      unkOnly: this.$('unkOnly')?.checked,
      showHex: this.$('showHex')?.checked,
    };
  }

  restoreState(st) {
    if (!st || typeof st !== 'object') return;
    if (st.tab) this._selectTab(st.tab);
    if (typeof st.unkOnly === 'boolean' && this.$('unkOnly')) this.$('unkOnly').checked = st.unkOnly;
    if (typeof st.showHex === 'boolean' && this.$('showHex')) this.$('showHex').checked = st.showHex;
  }

  dispose() {
    this._disposed = true;
    for (const off of this._offs) { try { off(); } catch {} }
    this._offs = [];
  }
}

/* ---- PEX UI Registration Entrypoints ---- */

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('anker_sim register(app): app is required');
  if (instances.has(app)) unregister(app);

  acquireStyle();
  const box = { win: null, saved: savedState };
  instances.set(app, box);

  app.addWindow?.(
    WIN_ID,
    { title: 'Anker Sim / MITM', short: 'AnkerMITM', group: 'Debug' },
    (el) => {
      const win = new AnkerSimWindow(el, app, box.saved);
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
