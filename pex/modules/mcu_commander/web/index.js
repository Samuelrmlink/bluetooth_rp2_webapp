// MCU Commander PEX Web UI (loaded on demand by uihost.js when the
// mcu_commander PEX module is enabled via pex_ui_register).
//
// Registers:
//   - Hierarchical "MCU" dropdown menu in the Editor toolbar
//     (MCU Flasher, RTT Session, Target submenu, Peripherals & Memory submenu)
//   - "mcu_commander" workbench window (Backend launcher, .tar/.bin Flasher
//     from SD or LittleFS, Raw Memory Inspector, Target GPIO / SPI / I2C)
//   - "mcu_rtt" standardized bidirectional SEGGER RTT terminal window

const STYLE_ID = 'mcu-commander-style';
const ANSI_RE = /\x1b\[[0-9;?]*[A-Za-z]/g;

function ensureStyle() {
  if (document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.mcu-pane { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; }
.mcu-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.mcu-bar select, .mcu-bar input { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mcu-caps { display: flex; flex-wrap: wrap; gap: 4px; padding: 4px 8px; border-bottom: 1px solid var(--border); }
.mcu-cap { font-size: 10px; padding: 1px 5px; border: 1px solid var(--border); border-radius: 3px; color: var(--dim); text-transform: uppercase; }
.mcu-cap.on { color: var(--green); border-color: var(--green); }
.mcu-tabs { display: flex; gap: 2px; padding: 4px 8px 0; border-bottom: 1px solid var(--border); }
.mcu-tab { background: none; border: 1px solid transparent; border-bottom: 0; padding: 4px 10px; color: var(--dim); cursor: pointer; font: inherit; border-radius: 3px 3px 0 0; }
.mcu-tab[aria-selected="true"] { color: var(--fg); border-color: var(--border); background: var(--bg); }
.mcu-body { flex: 1 1 auto; overflow: auto; padding: 8px; display: flex; flex-direction: column; gap: 10px; }
.mcu-sec { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; }
.mcu-sec h4 { margin: 0; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; color: var(--dim); }
.mcu-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.mcu-row label { display: inline-flex; align-items: center; gap: 4px; color: var(--dim); }
.mcu-row input[type="text"], .mcu-row input[type="number"], .mcu-row select { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mcu-log { margin: 0; flex: 1 1 140px; min-height: 110px; overflow: auto; background: #0c0e12; color: #d8dee9; border: 1px solid var(--border); border-radius: 3px; padding: 6px 8px; font: 11.5px/1.4 ui-monospace, monospace; white-space: pre-wrap; word-break: break-word; }
.mcu-files { max-height: 130px; overflow: auto; border: 1px solid var(--border); border-radius: 3px; display: flex; flex-direction: column; }
.mcu-file { text-align: left; background: none; border: 0; border-bottom: 1px solid var(--border); padding: 4px 8px; color: var(--fg); cursor: pointer; font: 11.5px ui-monospace, monospace; display: flex; justify-content: space-between; gap: 8px; }
.mcu-file:hover, .mcu-file.sel { background: rgba(126,182,255,0.14); }
.mcu-rtt-out { margin: 0; flex: 1 1 auto; overflow: auto; background: #0b0d11; color: #d8dee9; padding: 8px; font: 12px/1.4 ui-monospace, monospace; white-space: pre-wrap; word-break: break-word; }
.mcu-rtt-in { display: flex; gap: 6px; padding: 6px 8px; border-top: 1px solid var(--border); }
.mcu-rtt-in input { flex: 1 1 auto; font: 12px ui-monospace, monospace; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 4px 8px; }
`;
  document.head.appendChild(st);
}

function hexToBytes(hex) {
  const s = String(hex || '').replace(/\s+/g, '');
  const out = new Uint8Array(Math.floor(s.length / 2));
  for (let i = 0; i < out.length; i++) out[i] = parseInt(s.slice(i * 2, i * 2 + 2), 16) || 0;
  return out;
}

function fmtBytes(n) {
  const v = Number(n) || 0;
  if (v >= 1048576) return `${(v / 1048576).toFixed(2)} MiB`;
  if (v >= 1024) return `${(v / 1024).toFixed(1)} KiB`;
  return `${v} B`;
}

async function listVolumeImages(prefix, apiRoot, out, depth = 0) {
  if (depth > 2) return;
  let r;
  try {
    const res = await fetch(apiRoot, { cache: 'no-store' });
    if (!res.ok) return;
    r = await res.json();
  } catch {
    return;
  }
  for (const f of r?.files || []) {
    if (!f?.name) continue;
    if (f.dir) {
      if (depth < 2 && !['js', 'css', 'p', 'cfg', 'var'].includes(f.name)) {
        await listVolumeImages(`${prefix}${f.name}/`, `${apiRoot}${encodeURIComponent(f.name)}/`, out, depth + 1);
      }
    } else if (/\.(tar|bin)$/i.test(f.name)) {
      out.push({ path: `${prefix}${f.name}`, size: Number(f.size) || 0 });
    }
  }
}

/* ---- Standardized MCU Commander / Flasher Window -------------------------- */
class McuCommanderWindow {
  constructor(el, ctx) {
    ensureStyle();
    this.app = ctx.app;
    this.ws = ctx.ws;
    this.bus = ctx.bus;
    this.el = el;
    this.backends = [];
    this.active = null;
    this.tab = 'flash';
    this.files = [];

    el.innerHTML = `
      <div class="mcu-pane">
        <div class="mcu-bar">
          <select class="m-backend" title="Target backend PEX module"></select>
          <select class="m-driver" title="SWD transport driver">
            <option value="pio">PIO SWD</option>
            <option value="gpio">GPIO SWD</option>
          </select>
          <input class="m-swclk" type="number" value="21" style="width:52px" title="SWCLK GPIO">
          <input class="m-swdio" type="number" value="20" style="width:52px" title="SWDIO GPIO">
          <input class="m-khz" type="number" value="4000" style="width:66px" title="SWD clock kHz">
          <input class="m-ble" type="text" placeholder="BLE name or MAC" style="width:130px" hidden>
          <button type="button" class="pane-btn m-connect">Connect</button>
          <button type="button" class="pane-btn m-reset">Reset</button>
          <button type="button" class="pane-btn m-halt">Halt</button>
          <button type="button" class="pane-btn m-resume">Resume</button>
          <button type="button" class="pane-btn m-disc">Disconnect</button>
          <button type="button" class="pane-btn m-rtt-open">RTT Session</button>
          <button type="button" class="pane-btn m-refresh">Refresh</button>
        </div>
        <div class="mcu-caps"></div>
        <div class="mcu-tabs" role="tablist">
          <button type="button" class="mcu-tab" role="tab" data-tab="flash" aria-selected="true">MCU Flasher</button>
          <button type="button" class="mcu-tab" role="tab" data-tab="mem" aria-selected="false">Memory</button>
          <button type="button" class="mcu-tab" role="tab" data-tab="io" aria-selected="false">GPIO / SPI / I2C</button>
        </div>
        <div class="mcu-body">
          <div class="mcu-panel" data-panel="flash">
            <div class="mcu-sec">
              <h4>Flash Bundle (.tar) or Raw Binary (.bin) from SD / LittleFS</h4>
              <div class="mcu-row">
                <button type="button" class="pane-btn m-scan-files">Scan SD &amp; LittleFS</button>
                <span class="dim m-media-note"></span>
              </div>
              <div class="mcu-files"></div>
              <div class="mcu-row">
                <label>Path <input class="m-fpath" type="text" placeholder="sd:/firmware.tar or lfs:/firmware.tar" style="width:280px"></label>
                <label>Addr (.bin) <input class="m-faddr" type="text" placeholder="auto" style="width:100px"></label>
                <label><input class="m-fverify" type="checkbox" checked> Verify</label>
                <label><input class="m-freset" type="checkbox" checked> Reset</label>
                <button type="button" class="pane-btn m-flash-go">Flash Target</button>
                <button type="button" class="pane-btn m-flash-abort">Abort</button>
              </div>
              <pre class="mcu-log m-flash-log">Ready.</pre>
            </div>
          </div>

          <div class="mcu-panel" data-panel="mem" hidden>
            <div class="mcu-sec">
              <h4>Raw Target Memory (32-bit Word &amp; Block Dump)</h4>
              <div class="mcu-row">
                <label>Addr <input class="m-maddr" type="text" value="0x20000000" style="width:110px"></label>
                <label>Val <input class="m-mval" type="text" value="0x00000000" style="width:110px"></label>
                <button type="button" class="pane-btn m-mrd32">Read32</button>
                <button type="button" class="pane-btn m-mwr32">Write32</button>
                <label>Len <input class="m-mlen" type="number" value="64" min="4" max="256" style="width:64px"></label>
                <button type="button" class="pane-btn m-mdump">Dump</button>
              </div>
              <pre class="mcu-log m-mem-log">Ready.</pre>
            </div>
          </div>

          <div class="mcu-panel" data-panel="io" hidden>
            <div class="mcu-sec">
              <h4>Target GPIO (e.g. PA07, GP17, or pin index)</h4>
              <div class="mcu-row">
                <label>Pin <input class="m-gpin" type="text" value="PA07" style="width:74px"></label>
                <label>Pull <select class="m-gpull"><option value="none">none</option><option value="up">up</option><option value="down">down</option></select></label>
                <button type="button" class="pane-btn m-ghi">Set High</button>
                <button type="button" class="pane-btn m-glo">Set Low</button>
                <button type="button" class="pane-btn m-grd">Read</button>
                <span class="m-gout dim"></span>
              </div>
            </div>
            <div class="mcu-sec">
              <h4>Target SPI Master</h4>
              <div class="mcu-row">
                <label>SCK <input class="m-ssck" type="text" value="2" style="width:52px"></label>
                <label>MOSI <input class="m-smosi" type="text" value="3" style="width:52px"></label>
                <label>MISO <input class="m-smiso" type="text" value="4" style="width:52px"></label>
                <label>CS <input class="m-scs" type="text" value="5" style="width:52px"></label>
                <label>Mode <select class="m-smode"><option value="0">0</option><option value="1">1</option><option value="2">2</option><option value="3">3</option></select></label>
                <label>TX hex <input class="m-stx" type="text" value="9f000000" style="width:120px"></label>
                <button type="button" class="pane-btn m-sgo">Transfer</button>
              </div>
              <div class="m-sout dim"></div>
            </div>
            <div class="mcu-sec">
              <h4>Target I2C Master</h4>
              <div class="mcu-row">
                <label>SDA <input class="m-isda" type="text" value="4" style="width:52px"></label>
                <label>SCL <input class="m-iscl" type="text" value="5" style="width:52px"></label>
                <button type="button" class="pane-btn m-iscan">Scan Bus</button>
                <label>Addr <input class="m-iaddr" type="text" value="0x3c" style="width:60px"></label>
                <label>TX hex <input class="m-itx" type="text" value="00" style="width:90px"></label>
                <label>RX len <input class="m-irx" type="number" value="1" min="0" max="64" style="width:52px"></label>
                <button type="button" class="pane-btn m-igo">Transfer</button>
              </div>
              <div class="m-iout dim"></div>
            </div>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._bkSel = q('.m-backend');
    this._drv = q('.m-driver');
    this._swclk = q('.m-swclk');
    this._swdio = q('.m-swdio');
    this._khz = q('.m-khz');
    this._ble = q('.m-ble');
    this._caps = q('.mcu-caps');
    this._filesEl = q('.mcu-files');
    this._mediaNote = q('.m-media-note');
    this._fpath = q('.m-fpath');
    this._faddr = q('.m-faddr');
    this._fverify = q('.m-fverify');
    this._freset = q('.m-freset');
    this._flog = q('.m-flash-log');
    this._mlog = q('.m-mem-log');

    for (const tb of el.querySelectorAll('.mcu-tab')) {
      tb.addEventListener('click', () => this.showTab(tb.dataset.tab));
    }
    this._bkSel.addEventListener('change', () => this._syncTransportFields());
    q('.m-refresh').addEventListener('click', () => this.refresh());
    q('.m-connect').addEventListener('click', () => this.connectSelected());
    q('.m-reset').addEventListener('click', () => this.targetAction('reset', { halt: false }));
    q('.m-halt').addEventListener('click', () => this.targetAction('halt'));
    q('.m-resume').addEventListener('click', () => this.targetAction('resume'));
    q('.m-disc').addEventListener('click', () => this.targetAction('disconnect'));
    q('.m-rtt-open').addEventListener('click', () => this.app.show('mcu_rtt'));
    q('.m-scan-files').addEventListener('click', () => this.scanFiles());
    q('.m-flash-go').addEventListener('click', () => this.startFlash());
    q('.m-flash-abort').addEventListener('click', () => this.abortFlash());

    q('.m-mrd32').addEventListener('click', () => this.memRead32());
    q('.m-mwr32').addEventListener('click', () => this.memWrite32());
    q('.m-mdump').addEventListener('click', () => this.memDump());

    q('.m-ghi').addEventListener('click', () => this.gpioOp('set', true));
    q('.m-glo').addEventListener('click', () => this.gpioOp('set', false));
    q('.m-grd').addEventListener('click', () => this.gpioOp('get'));
    q('.m-sgo').addEventListener('click', () => this.spiXfer());
    q('.m-iscan').addEventListener('click', () => this.i2cScan());
    q('.m-igo').addEventListener('click', () => this.i2cXfer());

    this.bus.on('swd.job.step', (d) => this._logFlash(`step: ${JSON.stringify(d)}`));
    this.bus.on('swd.job.done', (d) => this._logFlash(`DONE: ${JSON.stringify(d)}`));
    this.bus.on('mcumgr.progress', (d) => this._logFlash(`BLE OTA: ${d.off}/${d.total} (${d.pct}%)`));
    this.bus.on('mcumgr.done', (d) => this._logFlash(`BLE OTA DONE: ${JSON.stringify(d)}`));
  }

  onShow() { this.refresh(); this.scanFiles(); }
  onConnect() { this.refresh(); }
  dispose() { this.bus?.dispose?.(); }

  showTab(name) {
    this.tab = name;
    for (const tb of this.el.querySelectorAll('.mcu-tab')) {
      tb.setAttribute('aria-selected', String(tb.dataset.tab === name));
    }
    for (const pn of this.el.querySelectorAll('.mcu-panel')) {
      pn.hidden = pn.dataset.panel !== name;
    }
  }

  _logFlash(line) {
    this._flog.textContent = `${this._flog.textContent}\n${line}`.slice(-12000);
    this._flog.scrollTop = this._flog.scrollHeight;
  }

  _logMem(line) {
    this._mlog.textContent = `${this._mlog.textContent}\n${line}`.slice(-12000);
    this._mlog.scrollTop = this._mlog.scrollHeight;
  }

  _syncTransportFields() {
    const bk = this.backends.find((b) => b.module === this._bkSel.value);
    const isBle = bk?.transport === 'ble';
    this._drv.hidden = isBle;
    this._swclk.hidden = isBle;
    this._swdio.hidden = isBle;
    this._khz.hidden = isBle;
    this._ble.hidden = !isBle;
    this._renderCaps(bk);
  }

  _renderCaps(bk) {
    this._caps.replaceChildren();
    if (!bk?.caps) return;
    const all = ['swd', 'flash_tar', 'flash_bin', 'lfs', 'rtt', 'dci', 'ble_ota', 'mem', 'gpio', 'spi', 'i2c', 'riscv'];
    const has = Array.isArray(bk.caps) ? new Set(bk.caps) : new Set(Object.keys(bk.caps).filter((k) => bk.caps[k]));
    for (const k of all) {
      const s = document.createElement('span');
      s.className = `mcu-cap${has.has(k) ? ' on' : ''}`;
      s.textContent = k;
      this._caps.appendChild(s);
    }
  }

  async refresh() {
    if (!this.ws.connected) return;
    try {
      const r = await this.ws.call('mcu.backends');
      this.backends = r.backends || [];
      this.active = r.active || null;
      const prev = this._bkSel.value;
      this._bkSel.replaceChildren(...this.backends.map((b) => {
        const o = document.createElement('option');
        o.value = b.module;
        o.textContent = `${b.family} (${b.module}: ${b.state})`;
        return o;
      }));
      if (this.active && this.backends.some((b) => b.module === this.active)) {
        this._bkSel.value = this.active;
      } else if (prev && this.backends.some((b) => b.module === prev)) {
        this._bkSel.value = prev;
      }
      const m = r.media || {};
      this._mediaNote.textContent = `LFS: ${m.lfs_ok ? fmtBytes(m.lfs_free) + ' free' : 'off'} · SD: ${m.sd_state || 'none'}`;
      this._syncTransportFields();
    } catch (e) {
      this._logFlash(`mcu.backends failed: ${e.message}`);
    }
  }

  async connectSelected() {
    const mod = this._bkSel.value;
    const bk = this.backends.find((b) => b.module === mod);
    try {
      const params = { action: 'connect', backend: mod };
      if (bk?.transport === 'ble') {
        const v = this._ble.value.trim();
        if (v.includes(':')) params.addr = v;
        else if (v) params.name = v;
      } else {
        params.driver = this._drv.value;
        params.swclk = Number(this._swclk.value);
        params.swdio = Number(this._swdio.value);
        params.freq_khz = Number(this._khz.value);
      }
      const r = await this.ws.call('mcu.target', params);
      this._logFlash(`connected (${mod}): ${JSON.stringify(r)}`);
      await this.refresh();
    } catch (e) {
      this._logFlash(`connect failed: ${e.message}`);
    }
  }

  async targetAction(action, extra = {}) {
    try {
      const r = await this.ws.call('mcu.target', { action, ...extra });
      this._logFlash(`${action}: ${JSON.stringify(r)}`);
      await this.refresh();
    } catch (e) {
      this._logFlash(`${action} failed: ${e.message}`);
    }
  }

  async scanFiles() {
    const found = [];
    await listVolumeImages('sd:/', '/api/sd/files/', found);
    await listVolumeImages('lfs:/', '/api/fs/', found);
    this.files = found;
    this._filesEl.replaceChildren();
    if (!found.length) {
      const d = document.createElement('div');
      d.className = 'dim';
      d.style.padding = '6px 8px';
      d.textContent = 'No .tar or .bin images found on SD or LittleFS (enter a path below).';
      this._filesEl.appendChild(d);
      return;
    }
    for (const f of found) {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'mcu-file';
      b.innerHTML = `<span>${f.path}</span><span class="dim">${fmtBytes(f.size)}</span>`;
      b.addEventListener('click', () => {
        this._fpath.value = f.path;
        for (const x of this._filesEl.querySelectorAll('.mcu-file')) x.classList.toggle('sel', x === b);
      });
      this._filesEl.appendChild(b);
    }
  }

  async startFlash() {
    const path = this._fpath.value.trim();
    if (!path) { this._logFlash('Enter or select a .tar or .bin path first.'); return; }
    const params = {
      action: 'start',
      path,
      verify: this._fverify.checked,
      reset: this._freset.checked,
    };
    const addr = this._faddr.value.trim();
    if (addr) params.addr = addr;
    try {
      const r = await this.ws.call('mcu.flash', params);
      this._logFlash(`flash started (${path}): ${JSON.stringify(r)}`);
    } catch (e) {
      this._logFlash(`flash failed: ${e.message}`);
    }
  }

  async abortFlash() {
    try {
      const r = await this.ws.call('mcu.flash', { action: 'abort' });
      this._logFlash(`abort: ${JSON.stringify(r)}`);
    } catch (e) {
      this._logFlash(`abort failed: ${e.message}`);
    }
  }

  async memRead32() {
    const addr = this.el.querySelector('.m-maddr').value.trim();
    try {
      const r = await this.ws.call('mcu.mem', { action: 'read32', addr });
      this.el.querySelector('.m-mval').value = r.hex || '';
      this._logMem(`RD32 ${addr} -> ${r.hex} (${r.val})`);
    } catch (e) { this._logMem(`RD32 error: ${e.message}`); }
  }

  async memWrite32() {
    const addr = this.el.querySelector('.m-maddr').value.trim();
    const val = this.el.querySelector('.m-mval').value.trim();
    try {
      const r = await this.ws.call('mcu.mem', { action: 'write32', addr, val });
      this._logMem(`WR32 ${addr} = ${val} -> ${JSON.stringify(r)}`);
    } catch (e) { this._logMem(`WR32 error: ${e.message}`); }
  }

  async memDump() {
    const addr = this.el.querySelector('.m-maddr').value.trim();
    const len = Number(this.el.querySelector('.m-mlen').value) || 64;
    try {
      const r = await this.ws.call('mcu.mem', { action: 'read', addr, len });
      this._logMem(`DUMP ${addr} (${len} B): ${r.hex || JSON.stringify(r)}`);
    } catch (e) { this._logMem(`DUMP error: ${e.message}`); }
  }

  async gpioOp(op, value) {
    const pin = this.el.querySelector('.m-gpin').value.trim();
    const pull = this.el.querySelector('.m-gpull').value;
    const out = this.el.querySelector('.m-gout');
    try {
      const params = { kind: 'gpio', op, pin };
      if (op === 'set') params.value = !!value;
      else params.pull = pull;
      const r = await this.ws.call('mcu.io', params);
      out.textContent = JSON.stringify(r);
    } catch (e) { out.textContent = `error: ${e.message}`; }
  }

  async spiXfer() {
    const q = (s) => this.el.querySelector(s).value.trim();
    const out = this.el.querySelector('.m-sout');
    try {
      const r = await this.ws.call('mcu.io', {
        kind: 'spi', op: 'xfer',
        sck: q('.m-ssck'), mosi: q('.m-smosi'), miso: q('.m-smiso'), cs: q('.m-scs'),
        mode: Number(q('.m-smode')), value: q('.m-stx'),
      });
      out.textContent = `RX: ${r.rx} (${r.target})`;
    } catch (e) { out.textContent = `error: ${e.message}`; }
  }

  async i2cScan() {
    const q = (s) => this.el.querySelector(s).value.trim();
    const out = this.el.querySelector('.m-iout');
    try {
      const r = await this.ws.call('mcu.io', { kind: 'i2c', op: 'scan', sda: q('.m-isda'), scl: q('.m-iscl') });
      out.textContent = `Found (${r.target}): ${(r.found || []).join(', ') || 'none'}`;
    } catch (e) { out.textContent = `error: ${e.message}`; }
  }

  async i2cXfer() {
    const q = (s) => this.el.querySelector(s).value.trim();
    const out = this.el.querySelector('.m-iout');
    try {
      const r = await this.ws.call('mcu.io', {
        kind: 'i2c', op: 'xfer',
        sda: q('.m-isda'), scl: q('.m-iscl'), addr: q('.m-iaddr'),
        tx: q('.m-itx'), rx_len: Number(q('.m-irx')) || 0,
      });
      out.textContent = `RX: ${r.rx} (${r.target})`;
    } catch (e) { out.textContent = `error: ${e.message}`; }
  }
}

/* ---- Standardized SEGGER RTT Session Window ------------------------------- */
class McuRttWindow {
  constructor(el, ctx) {
    ensureStyle();
    this.ws = ctx.ws;
    this.bus = ctx.bus;
    this.el = el;
    el.innerHTML = `
      <div class="mcu-pane">
        <div class="mcu-bar">
          <button type="button" class="pane-btn r-start">Start RTT</button>
          <button type="button" class="pane-btn r-stop">Stop</button>
          <button type="button" class="pane-btn r-clear">Clear</button>
          <label class="dim">ch_mask <input class="r-mask" type="number" value="3" min="1" max="15" style="width:46px"></label>
          <label class="dim">poll_ms <input class="r-poll" type="number" value="5" min="1" max="100" style="width:52px"></label>
          <span class="r-status dim"></span>
        </div>
        <pre class="mcu-rtt-out"></pre>
        <form class="mcu-rtt-in">
          <input class="r-cmd" type="text" placeholder="Type RTT command (e.g. kernel version) and press Enter">
          <button type="submit" class="pane-btn">Send</button>
        </form>
      </div>`;
    this._out = el.querySelector('.mcu-rtt-out');
    this._st = el.querySelector('.r-status');
    this._cmd = el.querySelector('.r-cmd');
    this._dec = new TextDecoder('utf-8', { fatal: false });

    el.querySelector('.r-start').addEventListener('click', () => this.start());
    el.querySelector('.r-stop').addEventListener('click', () => this.stop());
    el.querySelector('.r-clear').addEventListener('click', () => { this._out.textContent = ''; });
    el.querySelector('.mcu-rtt-in').addEventListener('submit', (e) => { e.preventDefault(); this.send(); });

    this.bus.on('swd.rtt.attached', (d) => {
      this._st.textContent = `attached @ 0x${(Number(d.addr) >>> 0).toString(16)} (${d.up} up / ${d.down} down)`;
    });
    this.bus.on('swd.rtt.up', (d) => {
      if (!d?.hex) return;
      const txt = this._dec.decode(hexToBytes(d.hex), { stream: true }).replace(ANSI_RE, '');
      this._append(txt);
    });
  }

  dispose() { this.bus?.dispose?.(); }

  _append(text) {
    this._out.textContent = (this._out.textContent + text).slice(-32000);
    this._out.scrollTop = this._out.scrollHeight;
  }

  async start() {
    try {
      const r = await this.ws.call('mcu.rtt', {
        action: 'start',
        ch_mask: Number(this.el.querySelector('.r-mask').value) || 3,
        poll_ms: Number(this.el.querySelector('.r-poll').value) || 5,
        ws_emit: true,
      });
      this._st.textContent = r.attached ? `attached @ 0x${(r.cb_addr >>> 0).toString(16)}` : 'scanning SRAM for SEGGER RTT…';
    } catch (e) {
      this._st.textContent = `RTT start failed: ${e.message}`;
    }
  }

  async stop() {
    try {
      await this.ws.call('mcu.rtt', { action: 'stop' });
      this._st.textContent = 'stopped';
    } catch (e) {
      this._st.textContent = `RTT stop failed: ${e.message}`;
    }
  }

  async send() {
    const line = this._cmd.value;
    this._cmd.value = '';
    try {
      await this.ws.call('mcu.rtt', { action: 'write', ch: 0, data: `${line}\r\n` });
    } catch (e) {
      this._append(`\n[RTT write error: ${e.message}]\n`);
    }
  }
}

/* ---- PEX UI Entry Points -------------------------------------------------- */
export function register(app) {
  ensureStyle();
  app.addWindow('mcu_commander', { title: 'MCU Commander', group: 'Tools', short: 'MCU' }, McuCommanderWindow);
  app.addWindow('mcu_rtt', { title: 'RTT Session', group: 'Tools', short: 'RTT' }, McuRttWindow);

  const openCmd = (tab) => {
    app.show('mcu_commander');
    const win = app.windows?.get?.('mcu_commander')?.win;
    if (tab && win?.showTab) win.showTab(tab);
    return win;
  };

  app.registerEditorMenu?.({
    id: 'mcu',
    label: 'MCU',
    title: 'MCU Commander: Flasher, RTT Session, Target control, Memory & Peripherals',
    items: [
      { act: 'flasher', label: 'MCU Flasher…', icon: 'upload' },
      { act: 'rtt', label: 'RTT Session…', icon: 'run' },
      '-',
      {
        sub: 'target',
        label: 'Target',
        items: [
          { act: 'connect', label: 'Select / Connect Backend…' },
          { act: 'status', label: 'Probe / Capabilities' },
          '-',
          { act: 'reset', label: 'Reset Target' },
          { act: 'halt', label: 'Halt CPU' },
          { act: 'resume', label: 'Resume CPU' },
          { act: 'disconnect', label: 'Disconnect' },
        ],
      },
      {
        sub: 'periph',
        label: 'Peripherals & Memory',
        items: [
          { act: 'mem', label: 'Memory Inspector…' },
          { act: 'io', label: 'Target GPIO / SPI / I2C…' },
        ],
      },
    ],
    onAction(act) {
      switch (act) {
        case 'flasher': openCmd('flash'); break;
        case 'rtt': app.show('mcu_rtt'); break;
        case 'connect': openCmd('flash')?.connectSelected?.(); break;
        case 'status': openCmd('flash')?.targetAction?.('status'); break;
        case 'reset': openCmd('flash')?.targetAction?.('reset', { halt: false }); break;
        case 'halt': openCmd('flash')?.targetAction?.('halt'); break;
        case 'resume': openCmd('flash')?.targetAction?.('resume'); break;
        case 'disconnect': openCmd('flash')?.targetAction?.('disconnect'); break;
        case 'mem': openCmd('mem'); break;
        case 'io': openCmd('io'); break;
        default: break;
      }
    },
  });
}

export function unregister(app) {
  app.unregisterEditorMenu?.('mcu');
  app.removeWindow?.('mcu_rtt');
}
