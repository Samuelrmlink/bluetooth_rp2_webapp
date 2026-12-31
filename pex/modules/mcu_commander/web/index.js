// MCU Commander PEX UI (loaded on demand by uihost.js via pex_ui_register).
//
// Registers hierarchical tools under the Editor's PEX dropdown, each opening
// in its own virtual tab inside the Editor window:
//   - pex://mcu-flasher   MCU Flasher (.tar / .bin from SD or LittleFS, any backend)
//   - pex://mcu-rtt       RTT Console (bidirectional SEGGER RTT, any SWD backend)
//   - pex://mcu-memory    Memory Inspector (arbitrary 32-bit & block read/write + bitfield)
//   - pex://mcu-io        Target Peripherals (GPIO / SPI / I2C across any target MCU)

const STYLE_ID = 'mcu-commander-style';
const ANSI_RE = /\x1b\[[0-9;?]*[A-Za-z]/g;

const TABS = {
  flasher: 'pex://mcu-flasher',
  rtt:     'pex://mcu-rtt',
  memory:  'pex://mcu-memory',
  io:      'pex://mcu-io',
};

const TAB_META = [
  { key: 'flasher', path: TABS.flasher, label: 'Flasher' },
  { key: 'rtt',     path: TABS.rtt,     label: 'RTT' },
  { key: 'memory',  path: TABS.memory,  label: 'Memory' },
  { key: 'io',      path: TABS.io,      label: 'Peripherals' },
];

let pendingTabFocus = null;

function isEditableTarget(el) {
  if (!el) return false;
  if (el.isContentEditable) return true;
  if (el.tagName === 'TEXTAREA') return true;
  if (el.tagName === 'INPUT') {
    return !['checkbox', 'radio', 'range', 'button', 'submit', 'reset', 'color', 'file'].includes(el.type);
  }
  return false;
}

function focusSafe(el) {
  if (!el || el.disabled || el.hidden || el.closest?.('[hidden]')) return false;
  el.focus?.({ preventScroll: true });
  return typeof document === 'undefined' || document.activeElement === el;
}

async function confirmAction(app, { title = 'Confirm', message = '', ok = 'OK', danger = true } = {}) {
  const prev = typeof document !== 'undefined' ? document.activeElement : null;
  let res = true;
  if (typeof app?.ui?.confirm === 'function') {
    res = await app.ui.confirm({ title, message, ok, danger });
  } else if (typeof globalThis.confirm === 'function') {
    res = globalThis.confirm(message);
  }
  if (prev && prev.isConnected !== false) focusSafe(prev);
  return !!res;
}

const TARGET_REGIONS = {
  rp2040:    [['Flash', '0x10000000'], ['SRAM', '0x20000000'], ['IO_BANK0', '0x40014000'], ['PADS_BANK0', '0x4001C000'], ['SIO', '0xD0000000']],
  rp2350:    [['Flash', '0x10000000'], ['SRAM', '0x20000000'], ['IO_BANK0', '0x40028000'], ['PADS_BANK0', '0x40038000'], ['SIO', '0xD0000000']],
  efr32mg21: [['Flash', '0x00000000'], ['SRAM', '0x20000000'], ['DEVINFO', '0x0FE08000'], ['CMU', '0x40008000'], ['GPIO', '0x4003C000']],
  efr32mg24: [['Flash', '0x08000000'], ['SRAM', '0x20000000'], ['DEVINFO', '0x0FE08000'], ['CMU', '0x40008000'], ['GPIO', '0x4003C000']],
  samd21:    [['Flash', '0x00000000'], ['SRAM', '0x20000000'], ['PORTA', '0x41004400'], ['PORTB', '0x41004480'], ['DSU', '0x41002000']],
};

function ensureStyle() {
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.mcu-pane { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; }
.mcu-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.mcu-bar select, .mcu-bar input { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mcu-caps { display: flex; flex-wrap: wrap; align-items: center; gap: 4px; padding: 4px 8px; border-bottom: 1px solid var(--border); }
.mcu-cap { font-size: 10px; padding: 1px 5px; border: 1px solid var(--border); border-radius: 3px; color: var(--dim); text-transform: uppercase; }
.mcu-cap.on { color: var(--green); border-color: var(--green); }
.mcu-body { flex: 1 1 auto; overflow: auto; padding: 8px; display: flex; flex-direction: column; gap: 8px; }
.mcu-sec { border: 1px solid var(--border); border-radius: 4px; padding: 8px; display: flex; flex-direction: column; gap: 6px; }
.mcu-sec h4 { margin: 0; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; color: var(--dim); }
.mcu-row { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.mcu-row label { display: inline-flex; align-items: center; gap: 4px; color: var(--dim); }
.mcu-row input[type="text"], .mcu-row input[type="number"], .mcu-row select { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px; }
.mcu-log { margin: 0; flex: 1 1 130px; min-height: 110px; overflow: auto; background: #0c0e12; color: #d8dee9; border: 1px solid var(--border); border-radius: 3px; padding: 6px 8px; font: 11.5px/1.4 ui-monospace, monospace; white-space: pre-wrap; word-break: break-word; }
.mcu-files { max-height: 145px; overflow: auto; border: 1px solid var(--border); border-radius: 3px; display: flex; flex-direction: column; }
.mcu-file { text-align: left; background: none; border: 0; border-bottom: 1px solid var(--border); padding: 4px 8px; color: var(--fg); cursor: pointer; font: 11.5px ui-monospace, monospace; display: flex; justify-content: space-between; gap: 8px; }
.mcu-file:hover, .mcu-file.sel { background: rgba(126,182,255,0.14); }
.mcu-prog { height: 6px; background: var(--border); border-radius: 3px; overflow: hidden; }
.mcu-prog > div { height: 100%; width: 0%; background: var(--green); transition: width 0.12s linear; }
.mcu-rtt-out { margin: 0; flex: 1 1 auto; overflow: auto; background: #0b0d11; color: #d8dee9; padding: 8px; font: 12px/1.4 ui-monospace, monospace; white-space: pre-wrap; word-break: break-word; }
.mcu-rtt-in { display: flex; gap: 6px; padding: 6px 8px; border-top: 1px solid var(--border); }
.mcu-rtt-in input { flex: 1 1 auto; font: 12px ui-monospace, monospace; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 4px 8px; }
.mcu-bits { display: grid; grid-template-columns: repeat(16, minmax(22px, 1fr)); gap: 2px; font: 10.5px ui-monospace, monospace; }
.mcu-bit { display: flex; flex-direction: column; align-items: center; padding: 2px 0; border: 1px solid var(--border); border-radius: 2px; background: none; color: var(--dim); cursor: pointer; }
.mcu-bit.on { background: rgba(79,208,127,0.22); border-color: var(--green); color: var(--fg); }
.mcu-bit b { font-size: 11px; }
.mcu-bit span { font-size: 9px; opacity: 0.7; }
.mcu-tabs { display: flex; flex-wrap: wrap; align-items: center; gap: 2px; padding: 4px 8px 0; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.mcu-tab { font: inherit; font-size: 11.5px; padding: 4px 10px; border: 1px solid transparent; border-bottom: 0; border-radius: 4px 4px 0 0; background: transparent; color: var(--dim); cursor: pointer; }
.mcu-tab:hover { color: var(--fg); }
.mcu-tab.active, .mcu-tab[aria-selected="true"] { color: var(--fg); background: var(--bg); border-color: var(--border); font-weight: 600; }
body[data-kbd] .mcu-pane :focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; }
.mcu-pane [data-nav-editing] { outline: 2px solid var(--accent, #56b4e9) !important; outline-offset: 1px; }
body[data-kbd] .mcu-pane .mcu-file:focus-visible,
body[data-kbd] .mcu-pane .mcu-bit:focus-visible,
body[data-kbd] .mcu-pane .mcu-log:focus-visible,
body[data-kbd] .mcu-pane .mcu-rtt-out:focus-visible,
body[data-kbd] .mcu-pane .mcu-tab:focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: -2px; }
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

function parseNum(s) {
  const t = String(s || '').trim();
  if (!t) return NaN;
  return /^0x/i.test(t) ? parseInt(t.slice(2), 16) : Number(t);
}

function hasCap(bk, cap) {
  if (!bk?.caps) return false;
  return Array.isArray(bk.caps) ? bk.caps.includes(cap) : !!bk.caps[cap];
}

function formatHexDump(baseAddr, hexStr) {
  const bytes = hexToBytes(hexStr);
  const lines = [];
  for (let off = 0; off < bytes.length; off += 16) {
    const slice = bytes.subarray(off, Math.min(bytes.length, off + 16));
    const addr = ((baseAddr + off) >>> 0).toString(16).padStart(8, '0');
    const hex = [...slice].map((b) => b.toString(16).padStart(2, '0')).join(' ').padEnd(47, ' ');
    const asc = [...slice].map((b) => (b >= 32 && b < 127 ? String.fromCharCode(b) : '.')).join('');
    lines.push(`0x${addr}:  ${hex}  |${asc}|`);
  }
  return lines.join('\n') || '(empty)';
}

async function listVolumeImages(prefix, apiRoot, out, depth = 0) {
  if (depth > 2) return;
  let r;
  try {
    const res = await fetch(apiRoot, { cache: 'no-store' });
    if (!res.ok) return;
    r = await res.json();
  } catch { return; }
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

/* ---- Shared Backend Selector & Target Connection Header Bar --------------- */
class BackendBar {
  constructor(root, ws, { app = null, activeTab = null, filterCap = null, onLog = () => {}, onChange = () => {} } = {}) {
    this.ws = ws;
    this.app = app;
    this.activeTab = activeTab;
    this.filterCap = filterCap;
    this.onLog = onLog;
    this.onChange = onChange;
    this.backends = [];
    this.media = {};

    const tabsHtml = activeTab ? `<div class="mcu-tabs" role="tablist" aria-label="MCU Commander tools">${
      TAB_META.map((t) => {
        const sel = t.key === activeTab;
        return `<button type="button" class="mcu-tab${sel ? ' active' : ''}" role="tab" aria-selected="${sel}" data-mcu-tab="${t.key}">${t.label}</button>`;
      }).join('')
    }</div>` : '';

    const wrap = document.createElement('div');
    wrap.innerHTML = `${tabsHtml}
      <div class="mcu-bar">
        <select class="mb-sel" aria-label="Target backend PEX module" title="Target backend PEX module"></select>
        <select class="mb-drv" aria-label="SWD transport" title="SWD transport"><option value="pio">PIO SWD</option><option value="gpio">GPIO SWD</option></select>
        <input class="mb-clk" type="number" value="21" style="width:48px" aria-label="SWCLK GPIO" title="SWCLK GPIO">
        <input class="mb-dio" type="number" value="20" style="width:48px" aria-label="SWDIO GPIO" title="SWDIO GPIO">
        <input class="mb-khz" type="number" value="4000" style="width:62px" aria-label="SWD kHz" title="SWD kHz">
        <input class="mb-ble" type="text" placeholder="BLE name or MAC" aria-label="BLE device name or MAC" style="width:130px" hidden>
        <button type="button" class="pane-btn mb-conn">Connect</button>
        <button type="button" class="pane-btn mb-rst">Reset</button>
        <button type="button" class="pane-btn mb-halt">Halt</button>
        <button type="button" class="pane-btn mb-res">Resume</button>
        <button type="button" class="pane-btn mb-disc">Disconnect</button>
        <button type="button" class="pane-btn mb-ref">Refresh</button>
      </div>
      <div class="mcu-caps"></div>`;
    root.appendChild(wrap);
    const q = (s) => wrap.querySelector(s);
    this._tabsEl = q('.mcu-tabs');
    this._sel = q('.mb-sel');
    this._drv = q('.mb-drv');
    this._clk = q('.mb-clk');
    this._dio = q('.mb-dio');
    this._khz = q('.mb-khz');
    this._ble = q('.mb-ble');
    this._caps = q('.mcu-caps');

    if (this._tabsEl) {
      this._tabsEl.addEventListener('click', (e) => {
        const btn = e.target?.closest?.('.mcu-tab');
        const key = btn?.dataset?.mcuTab;
        if (key && TABS[key]) {
          pendingTabFocus = key;
          this.app?.openEditorTab?.(TABS[key]);
        }
      });
      this._tabsEl.addEventListener('keydown', (e) => {
        if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
        const btns = [...this._tabsEl.querySelectorAll('.mcu-tab')];
        const idx = btns.indexOf(e.target);
        if (idx < 0 || !btns.length) return;
        let next = -1;
        if (e.key === 'ArrowRight' || e.key === 'l') next = (idx + 1) % btns.length;
        else if (e.key === 'ArrowLeft' || e.key === 'h') next = (idx - 1 + btns.length) % btns.length;
        else if (e.key === 'Home') next = 0;
        else if (e.key === 'End') next = btns.length - 1;
        else if (e.key === ' ' || e.key === 'Enter') {
          e.preventDefault();
          e.stopPropagation();
          const key = btns[idx].dataset.mcuTab;
          if (key && TABS[key]) {
            pendingTabFocus = key;
            this.app?.openEditorTab?.(TABS[key]);
          }
          return;
        }
        if (next >= 0) {
          e.preventDefault();
          e.stopPropagation();
          const targetBtn = btns[next];
          focusSafe(targetBtn);
          const key = targetBtn.dataset.mcuTab;
          if (key && TABS[key] && key !== this.activeTab) {
            pendingTabFocus = key;
            this.app?.openEditorTab?.(TABS[key]);
          }
        }
      });
    }

    this._sel.addEventListener('change', () => this._sync());
    q('.mb-ref').addEventListener('click', () => this.refresh());
    q('.mb-conn').addEventListener('click', () => this.connect());
    q('.mb-rst').addEventListener('click', () => this.action('reset', { halt: false }));
    q('.mb-halt').addEventListener('click', () => this.action('halt'));
    q('.mb-res').addEventListener('click', () => this.action('resume'));
    q('.mb-disc').addEventListener('click', () => this.action('disconnect'));
  }

  consumePendingTabFocus() {
    if (!this._tabsEl || !this.activeTab || pendingTabFocus !== this.activeTab) return;
    pendingTabFocus = null;
    const btn = this._tabsEl.querySelector(`.mcu-tab[data-mcu-tab="${this.activeTab}"]`);
    focusSafe(btn);
  }

  selected() {
    return this.backends.find((b) => b.module === this._sel.value) || null;
  }

  _sync() {
    const bk = this.selected();
    const isBle = bk?.transport === 'ble';
    this._drv.hidden = isBle;
    this._clk.hidden = isBle;
    this._dio.hidden = isBle;
    this._khz.hidden = isBle;
    this._ble.hidden = !isBle;
    this._caps.replaceChildren();
    if (bk) {
      const all = ['swd', 'tool0', 'flash_tar', 'flash_bin', 'lfs', 'rtt', 'dci', 'ble_ota', 'mem', 'gpio', 'spi', 'i2c', 'riscv'];
      for (const k of all) {
        const s = document.createElement('span');
        s.className = `mcu-cap${hasCap(bk, k) ? ' on' : ''}`;
        s.textContent = k;
        this._caps.appendChild(s);
      }
    }
    this.onChange(bk, this.media);
  }

  async refresh() {
    if (!this.ws.connected) return;
    try {
      const r = await this.ws.call('mcu.backends');
      const all = r.backends || [];
      this.backends = this.filterCap ? all.filter((b) => hasCap(b, this.filterCap)) : all;
      this.media = r.media || {};
      const prev = this._sel.value;
      const wantOpts = this.backends.map((b) => [b.module, `${b.family} (${b.module}: ${b.state})`]);
      const curOpts = [...(this._sel.options || [])];
      const changed = curOpts.length !== wantOpts.length
        || curOpts.some((o, i) => o.value !== wantOpts[i][0] || o.textContent !== wantOpts[i][1]);
      if (changed) {
        const wasFocused = typeof document !== 'undefined' && document.activeElement === this._sel;
        this._sel.replaceChildren(...wantOpts.map(([val, txt]) => {
          const o = document.createElement('option');
          o.value = val;
          o.textContent = txt;
          return o;
        }));
        if (wasFocused) focusSafe(this._sel);
      }
      if (r.active && this.backends.some((b) => b.module === r.active)) this._sel.value = r.active;
      else if (prev && this.backends.some((b) => b.module === prev)) this._sel.value = prev;
      else {
        const inst = this.backends.find((b) => b.state === 'running' || b.state === 'exited' || b.state === 'installed');
        if (inst) this._sel.value = inst.module;
      }
      this._sync();
    } catch (e) { this.onLog(`mcu.backends failed: ${e.message}`); }
  }

  async connect() {
    const bk = this.selected();
    if (!bk) { this.onLog('No backend selected.'); return; }
    try {
      const params = { action: 'connect', backend: bk.module };
      if (bk.transport === 'ble') {
        const v = this._ble.value.trim();
        if (v.includes(':')) params.addr = v;
        else if (v) params.name = v;
      } else if (bk.transport === 'tool0') {
        params.tool0 = Number(this._dio.value);
        params.reset = Number(this._clk.value);
        params.baud = 500000;
        params.vdd_mv = 3300;
      } else {
        params.driver = this._drv.value;
        params.swclk = Number(this._clk.value);
        params.swdio = Number(this._dio.value);
        params.freq_khz = Number(this._khz.value);
      }
      const r = await this.ws.call('mcu.target', params);
      this.onLog(`Connected (${bk.module}): ${JSON.stringify(r)}`);
      await this.refresh();
    } catch (e) { this.onLog(`Connect failed: ${e.message}`); }
  }

  async action(act, extra = {}) {
    try {
      const r = await this.ws.call('mcu.target', { action: act, ...extra });
      this.onLog(`${act}: ${JSON.stringify(r)}`);
      await this.refresh();
    } catch (e) { this.onLog(`${act} failed: ${e.message}`); }
  }
}

/* ---- Tab 1: MCU Flasher (pex://mcu-flasher) ------------------------------- */
class McuFlasherTab {
  constructor(el, ctx) {
    ensureStyle();
    this.app = ctx.app || null;
    this.path = ctx.path || TABS.flasher;
    this.ws = ctx.ws;
    this.bus = ctx.bus;
    this.el = el;
    this._selectedPath = '';
    el.innerHTML = '<div class="mcu-pane"><div class="mf-head"></div><div class="mcu-body">'
      + '<div class="mcu-sec"><h4>Select Image from SD Card or LittleFS (.tar bundle or .bin)</h4>'
      + '<div class="mcu-row"><button type="button" class="pane-btn mf-scan">Scan SD &amp; LittleFS</button><span class="dim mf-media"></span></div>'
      + '<div class="mcu-files mf-files" role="listbox" aria-label="Firmware image files"></div>'
      + '<div class="mcu-row">'
      + '<label>Path <input class="mf-path" type="text" placeholder="sd:/firmware.tar or lfs:/firmware.tar" style="width:280px"></label>'
      + '<label>Addr (.bin) <input class="mf-addr" type="text" placeholder="auto (flash_base)" style="width:120px"></label>'
      + '<label><input class="mf-ver" type="checkbox" checked> Verify</label>'
      + '<label><input class="mf-rst" type="checkbox" checked> Reset</label>'
      + '<label><input class="mf-tst" type="checkbox" checked> Test (BLE)</label>'
      + '<button type="button" class="pane-btn mf-go">Flash Target</button>'
      + '<button type="button" class="pane-btn mf-abort">Abort</button>'
      + '</div>'
      + '<div class="mcu-prog" role="progressbar" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0"><div class="mf-bar"></div></div>'
      + '<pre class="mcu-log mf-log" tabindex="0" role="log" aria-label="Flasher output log">Select a backend and image to flash.</pre>'
      + '</div></div></div>';

    const q = (s) => el.querySelector(s);
    this._pane = q('.mcu-pane');
    this._media = q('.mf-media');
    this._files = q('.mf-files');
    this._path = q('.mf-path');
    this._addr = q('.mf-addr');
    this._prog = q('.mcu-prog');
    this._bar = q('.mf-bar');
    this._log = q('.mf-log');
    this._btnGo = q('.mf-go');
    this.bar = new BackendBar(q('.mf-head'), this.ws, {
      app: this.app,
      activeTab: 'flasher',
      filterCap: 'flash_bin',
      onLog: (m) => this.log(m),
      onChange: (bk, med) => {
        this._media.textContent = `LFS: ${med.lfs_ok ? fmtBytes(med.lfs_free) + ' free' : 'off'} · SD: ${med.sd_state || 'none'}`;
        if (bk?.flash_base != null && bk.transport !== 'ble') {
          this._addr.placeholder = `0x${(bk.flash_base >>> 0).toString(16)}`;
        }
      },
    });
    q('.mf-scan').addEventListener('click', () => this.scanFiles());
    this._btnGo.addEventListener('click', () => this.startFlash());
    q('.mf-abort').addEventListener('click', () => this.abortFlash());

    this._files.addEventListener('focusin', (e) => {
      const btn = e.target?.closest?.('.mcu-file');
      if (btn) this._markFileRow(btn);
    });
    this._files.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      const btns = [...this._files.querySelectorAll('.mcu-file')];
      const idx = btns.indexOf(e.target);
      if (idx < 0 || !btns.length) return;
      let next = -1;
      if (e.key === 'ArrowDown' || e.key === 'j') next = Math.min(btns.length - 1, idx + 1);
      else if (e.key === 'ArrowUp' || e.key === 'k') next = Math.max(0, idx - 1);
      else if (e.key === 'Home') next = 0;
      else if (e.key === 'End') next = btns.length - 1;
      if (next >= 0 && next !== idx) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(btns[next]);
      }
    });

    this._pane.addEventListener('keydown', (e) => {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey) return;
      if (isEditableTarget(e.target)) {
        if (e.key === 'Escape') {
          e.preventDefault();
          e.stopPropagation();
          e.target.blur?.();
          focusSafe(this._files.querySelector('.mcu-file.sel') || this._btnGo);
        }
        return;
      }
      if (e.key === 'r' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this.scanFiles();
      } else if (e.key === 'c' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this._log.textContent = '';
      }
    });

    this._disposeHints = this.app?.ui?.registerHints?.(this.path, () => [
      { keys: 'H/J/K/L', label: 'tabs & controls' },
      { keys: 'Space / Enter', label: 'select / press' },
      { keys: 'r', label: 'scan files' },
      { keys: 'c', label: 'clear log' },
      { keys: 'Esc', label: 'leave input' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ], { inherit: 'editor' }) || null;

    this.bus.on('swd.job.step', (d) => {
      this.log(`step: ${JSON.stringify(d)}`);
      if (d.total > 0) this._setProgress(Math.min(100, Math.round((100 * (d.step || 0)) / d.total)));
    });
    this.bus.on('swd.job.done', (d) => {
      this._setProgress(d.rc === 0 || d.ok ? 100 : 0);
      this.log(`DONE: ${JSON.stringify(d)}`);
    });
    this.bus.on('mcumgr.progress', (d) => {
      this._setProgress(Math.min(100, Number(d.pct) || 0));
    });
    this.bus.on('mcumgr.done', (d) => {
      this._setProgress(d.rc === 0 ? 100 : 0);
      this.log(`BLE OTA DONE: ${JSON.stringify(d)}`);
    });
    this.bus.on('rl78.progress', (d) => {
      const pct = d.total ? Math.min(100, Math.round((Number(d.done) * 100) / Number(d.total))) : 5;
      this._setProgress(pct);
      this.log(`RL78 ${d.stage} seg ${d.seg}/${d.nsegs}: ${d.done}/${d.total} B`);
    });
    this.bus.on('rl78.done', (d) => {
      this._setProgress(d.ok ? 100 : 0);
      this.log(`RL78 DONE: ${JSON.stringify(d)}`);
    });
  }

  context() { return this.path; }

  _setProgress(pct) {
    const v = Math.max(0, Math.min(100, Math.round(Number(pct) || 0)));
    this._bar.style.width = `${v}%`;
    this._prog?.setAttribute('aria-valuenow', String(v));
  }

  _markFileRow(btn) {
    for (const x of this._files.querySelectorAll('.mcu-file')) {
      const sel = x === btn;
      x.classList.toggle('sel', sel);
      x.setAttribute('aria-selected', String(sel));
    }
  }

  onShow() {
    this.bar.consumePendingTabFocus();
    this.bar.refresh();
    this.scanFiles();
    this.app?.ui?.refreshHints?.();
  }

  dispose() {
    this._disposeHints?.();
    this._disposeHints = null;
    this.bus?.dispose?.();
  }

  log(line) {
    this._log.textContent = `${this._log.textContent}\n${line}`.slice(-16000);
    this._log.scrollTop = this._log.scrollHeight;
  }

  async scanFiles() {
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    let focusSnap = null;
    if (ae && this._files.contains(ae)) {
      const btns = [...this._files.querySelectorAll('.mcu-file')];
      focusSnap = { path: ae.dataset?.path || null, idx: btns.indexOf(ae) };
    }
    const found = [];
    await listVolumeImages('sd:/', '/api/sd/files/', found);
    await listVolumeImages('lfs:/', '/api/fs/', found);
    this._files.replaceChildren();
    if (!found.length) {
      this._files.innerHTML = '<div class="dim" style="padding:6px 8px">No .tar or .bin files found on SD or LittleFS.</div>';
      if (focusSnap) focusSafe(this.el.querySelector('.mf-scan'));
      return;
    }
    const curPath = this._selectedPath || this._path.value.trim();
    const btns = [];
    for (const f of found) {
      const b = document.createElement('button');
      b.type = 'button'; b.className = 'mcu-file';
      b.setAttribute('role', 'option');
      b.dataset.path = f.path;
      const sel = curPath === f.path;
      b.classList.toggle('sel', sel);
      b.setAttribute('aria-selected', String(sel));
      b.innerHTML = `<span>${f.path}</span><span class="dim">${fmtBytes(f.size)}</span>`;
      b.addEventListener('click', () => {
        this._selectedPath = f.path;
        this._path.value = f.path;
        this._markFileRow(b);
      });
      this._files.appendChild(b);
      btns.push(b);
    }
    if (focusSnap && btns.length) {
      const target = (focusSnap.path && btns.find((b) => b.dataset.path === focusSnap.path))
        || btns[Math.min(Math.max(focusSnap.idx, 0), btns.length - 1)]
        || btns[0];
      focusSafe(target);
    }
  }

  async startFlash() {
    const path = this._path.value.trim();
    if (!path) { this.log('Select or enter a .tar or .bin path first.'); return; }
    const bk = this.bar.selected();
    const ok = await confirmAction(this.app, {
      title: 'Flash target MCU?',
      message: `Flash "${path}" to ${bk?.module || 'active target'}?`,
      ok: 'Flash Target',
      danger: true,
    });
    if (!ok) return;
    this._setProgress(2);
    const params = {
      action: 'start',
      path,
      verify: this.el.querySelector('.mf-ver').checked,
      reset: this.el.querySelector('.mf-rst').checked,
      test: this.el.querySelector('.mf-tst').checked,
    };
    if (bk) params.backend = bk.module;
    const addr = this._addr.value.trim();
    if (addr) params.addr = addr;
    try {
      const r = await this.ws.call('mcu.flash', params);
      this.log(`Flash started (${bk?.module || 'active'} <- ${path}): ${JSON.stringify(r)}`);
    } catch (e) { this.log(`Flash failed: ${e.message}`); }
  }

  async abortFlash() {
    try { this.log(`Abort: ${JSON.stringify(await this.ws.call('mcu.flash', { action: 'abort' }))}`); }
    catch (e) { this.log(`Abort failed: ${e.message}`); }
  }
}

/* ---- Tab 2: Standardized RTT Console (pex://mcu-rtt) ---------------------- */
class McuRttTab {
  constructor(el, ctx) {
    ensureStyle();
    this.app = ctx.app || null;
    this.path = ctx.path || TABS.rtt;
    this.ws = ctx.ws;
    this.bus = ctx.bus;
    this.el = el;
    this._dec = new TextDecoder('utf-8', { fatal: false });
    this._hist = [];
    this._hix = -1;

    el.innerHTML = `
      <div class="mcu-pane">
        <div class="mr-head"></div>
        <div class="mcu-bar">
          <button type="button" class="pane-btn mr-start">Start RTT</button>
          <button type="button" class="pane-btn mr-stop">Stop</button>
          <button type="button" class="pane-btn mr-clear">Clear</button>
          <button type="button" class="pane-btn mr-copy">Copy</button>
          <label class="dim">ch_mask <input class="mr-mask" type="number" value="3" min="1" max="15" style="width:46px"></label>
          <label class="dim">poll_ms <input class="mr-poll" type="number" value="5" min="1" max="100" style="width:52px"></label>
          <label class="dim">RAM override <input class="mr-ram" type="text" placeholder="auto" style="width:92px"></label>
          <label class="dim">Len <input class="mr-len" type="text" placeholder="auto" style="width:74px"></label>
          <span class="mr-status dim" role="status"></span>
        </div>
        <pre class="mcu-rtt-out" tabindex="0" role="log" aria-label="MCU RTT console output"></pre>
        <form class="mcu-rtt-in">
          <input class="mr-cmd" type="text" aria-label="Send command to RTT channel 0" placeholder="Send command to RTT ch0 (Up/Down for history)">
          <button type="submit" class="pane-btn">Send</button>
        </form>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._pane = q('.mcu-pane');
    this._out = q('.mcu-rtt-out');
    this._st = q('.mr-status');
    this._cmd = q('.mr-cmd');
    this.bar = new BackendBar(q('.mr-head'), this.ws, {
      app: this.app,
      activeTab: 'rtt',
      filterCap: 'rtt',
      onLog: (m) => { this._st.textContent = m; },
      onChange: (bk) => {
        if (bk?.ram_base != null) {
          q('.mr-ram').placeholder = `0x${(bk.ram_base >>> 0).toString(16)}`;
          q('.mr-len').placeholder = `${bk.ram_size}`;
        }
      },
    });
    q('.mr-start').addEventListener('click', () => this.start());
    q('.mr-stop').addEventListener('click', () => this.stop());
    q('.mr-clear').addEventListener('click', () => { this._out.textContent = ''; });
    q('.mr-copy').addEventListener('click', () => navigator.clipboard?.writeText?.(this._out.textContent));
    q('.mcu-rtt-in').addEventListener('submit', (e) => { e.preventDefault(); this.send(); });
    this._cmd.addEventListener('keydown', (e) => {
      const editing = this._cmd.hasAttribute?.('data-nav-editing');
      if (editing && e.key === 'ArrowUp' && this._hist.length) {
        e.preventDefault();
        this._hix = Math.min(this._hist.length - 1, this._hix + 1);
        this._cmd.value = this._hist[this._hist.length - 1 - this._hix];
      } else if (editing && e.key === 'ArrowDown') {
        e.preventDefault();
        this._hix = Math.max(-1, this._hix - 1);
        this._cmd.value = this._hix < 0 ? '' : this._hist[this._hist.length - 1 - this._hix];
      } else if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this._cmd.blur();
        focusSafe(this._out);
      }
    });
    this._out.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      if (e.key === 'PageUp') {
        e.preventDefault();
        this._out.scrollTop = Math.max(0, this._out.scrollTop - Math.max(120, Math.round(this._out.clientHeight * 0.8)));
      } else if (e.key === 'PageDown') {
        e.preventDefault();
        this._out.scrollTop += Math.max(120, Math.round(this._out.clientHeight * 0.8));
      } else if (e.key === 'Home') {
        e.preventDefault();
        this._out.scrollTop = 0;
      } else if (e.key === 'End') {
        e.preventDefault();
        this._out.scrollTop = this._out.scrollHeight;
      } else if (e.key === 'Enter' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(this._cmd);
        this._cmd?.setAttribute?.('data-nav-editing', 'edit');
      }
    });
    this._pane.addEventListener('keydown', (e) => {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey) return;
      if (isEditableTarget(e.target)) {
        if (e.key === 'Escape') {
          e.preventDefault();
          e.stopPropagation();
          e.target.blur?.();
          focusSafe(this._out);
        }
        return;
      }
      if ((e.key === 'i' || e.key === '/') && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(this._cmd);
        this._cmd?.setAttribute?.('data-nav-editing', 'edit');
      } else if (e.key === 'c' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this._out.textContent = '';
      } else if (e.key === 'G' || (e.code === 'KeyG' && e.shiftKey)) {
        e.preventDefault();
        e.stopPropagation();
        this._out.scrollTop = this._out.scrollHeight;
      }
    });

    this._disposeHints = this.app?.ui?.registerHints?.(this.path, () => [
      { keys: 'H/J/K/L', label: 'tabs & controls' },
      { keys: 'i / /', label: 'RTT input' },
      { keys: 'c', label: 'clear' },
      { keys: 'G', label: 'latest' },
      { keys: 'Esc', label: 'leave input' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ], { inherit: 'editor' }) || null;

    this.bus.on('swd.rtt.attached', (d) => {
      this._st.textContent = `attached @ 0x${(Number(d.addr) >>> 0).toString(16)} (${d.up} up / ${d.down} down)`;
    });
    this.bus.on('swd.rtt.up', (d) => {
      if (!d?.hex) return;
      const txt = this._dec.decode(hexToBytes(d.hex), { stream: true }).replace(ANSI_RE, '');
      this._append(txt);
    });
  }

  context() { return this.path; }
  onShow() {
    this.bar.consumePendingTabFocus();
    this.bar.refresh();
    this.app?.ui?.refreshHints?.();
  }
  dispose() {
    this._disposeHints?.();
    this._disposeHints = null;
    this.bus?.dispose?.();
  }

  _append(txt) {
    this._out.textContent = (this._out.textContent + txt).slice(-48000);
    this._out.scrollTop = this._out.scrollHeight;
  }

  async start() {
    const q = (s) => this.el.querySelector(s);
    const params = {
      action: 'start',
      ch_mask: Number(q('.mr-mask').value) || 3,
      poll_ms: Number(q('.mr-poll').value) || 5,
      ws_emit: true,
    };
    const ram = q('.mr-ram').value.trim();
    const len = q('.mr-len').value.trim();
    if (ram) params.scan_start = ram;
    if (len) params.scan_len = Number(len);
    try {
      const r = await this.ws.call('mcu.rtt', params);
      this._st.textContent = r.attached
        ? `attached @ 0x${(r.cb_addr >>> 0).toString(16)}`
        : 'scanning target SRAM for SEGGER RTT…';
    } catch (e) { this._st.textContent = `RTT start failed: ${e.message}`; }
  }

  async stop() {
    try { await this.ws.call('mcu.rtt', { action: 'stop' }); this._st.textContent = 'stopped'; }
    catch (e) { this._st.textContent = `RTT stop failed: ${e.message}`; }
  }

  async send() {
    const line = this._cmd.value;
    this._cmd.value = '';
    if (line.trim()) { this._hist.push(line); this._hix = -1; }
    try { await this.ws.call('mcu.rtt', { action: 'write', ch: 0, data: `${line}\r\n` }); }
    catch (e) { this._append(`\n[RTT write error: ${e.message}]\n`); }
  }
}

/* ---- Tab 3: Arbitrary Address Space Memory Inspector (pex://mcu-memory) --- */
class McuMemoryTab {
  constructor(el, ctx) {
    ensureStyle();
    this.app = ctx.app || null;
    this.path = ctx.path || TABS.memory;
    this.ws = ctx.ws;
    this.el = el;
    this._curVal = 0;

    el.innerHTML = `
      <div class="mcu-pane">
        <div class="mm-head"></div>
        <div class="mcu-body">
          <div class="mcu-sec">
            <h4>Quick Regions</h4>
            <div class="mcu-row mm-regions"></div>
          </div>
          <div class="mcu-sec">
            <h4>32-bit Word Read / Write &amp; Interactive Bitfield</h4>
            <div class="mcu-row">
              <label>Address <input class="mm-addr" type="text" value="0x20000000" style="width:116px"></label>
              <label>Value <input class="mm-val" type="text" value="0x00000000" style="width:116px"></label>
              <button type="button" class="pane-btn mm-rd32">Read32</button>
              <button type="button" class="pane-btn mm-wr32">Write32</button>
              <span class="dim mm-dec"></span>
            </div>
            <div class="mcu-bits mm-bits" role="group" aria-label="32-bit register bitfield"></div>
          </div>
          <div class="mcu-sec" style="flex:1 1 auto">
            <h4>Arbitrary Block Read (Hex + ASCII) &amp; Write</h4>
            <div class="mcu-row">
              <label>Start Addr <input class="mm-baddr" type="text" value="0x20000000" style="width:116px"></label>
              <label>Length <input class="mm-blen" type="number" value="64" min="4" max="256" step="4" style="width:66px"></label>
              <button type="button" class="pane-btn mm-dump">Read Block</button>
              <label>Write Hex <input class="mm-bhex" type="text" placeholder="deadbeef..." style="width:180px"></label>
              <button type="button" class="pane-btn mm-bwr">Write Block</button>
            </div>
            <pre class="mcu-log mm-log" tabindex="0" role="log" aria-label="Memory inspector log">Enter any target address to inspect or modify memory / registers.</pre>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._pane = q('.mcu-pane');
    this._addr = q('.mm-addr');
    this._val = q('.mm-val');
    this._dec = q('.mm-dec');
    this._bits = q('.mm-bits');
    this._baddr = q('.mm-baddr');
    this._blen = q('.mm-blen');
    this._bhex = q('.mm-bhex');
    this._log = q('.mm-log');
    this._regions = q('.mm-regions');

    this.bar = new BackendBar(q('.mm-head'), this.ws, {
      app: this.app,
      activeTab: 'memory',
      filterCap: 'mem',
      onLog: (m) => this.log(m),
      onChange: (bk) => this._renderRegions(bk),
    });
    q('.mm-rd32').addEventListener('click', () => this.read32());
    q('.mm-wr32').addEventListener('click', () => this.write32());
    q('.mm-dump').addEventListener('click', () => this.readBlock());
    q('.mm-bwr').addEventListener('click', () => this.writeBlock());
    this._val.addEventListener('input', () => {
      const v = parseNum(this._val.value);
      if (Number.isFinite(v)) this._renderBits(v >>> 0);
    });
    this._bits.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      const btns = [...this._bits.querySelectorAll('.mcu-bit')];
      const idx = btns.indexOf(e.target);
      if (idx < 0 || !btns.length) return;
      let next = -1;
      if (e.key === 'ArrowRight' || e.key === 'l') next = Math.min(btns.length - 1, idx + 1);
      else if (e.key === 'ArrowLeft' || e.key === 'h') next = Math.max(0, idx - 1);
      else if (e.key === 'ArrowDown' || e.key === 'j') next = idx + 16 < btns.length ? idx + 16 : -1;
      else if (e.key === 'ArrowUp' || e.key === 'k') next = idx - 16 >= 0 ? idx - 16 : -1;
      else if (e.key === 'Home') next = 0;
      else if (e.key === 'End') next = btns.length - 1;
      if (next >= 0 && next !== idx) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(btns[next]);
      }
    });
    this._pane.addEventListener('keydown', (e) => {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey) return;
      if (isEditableTarget(e.target)) {
        if (e.key === 'Escape') {
          e.preventDefault();
          e.stopPropagation();
          e.target.blur?.();
          focusSafe(this._log);
        }
        return;
      }
      if (e.key === 'r' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this.read32();
      } else if (e.key === 'd' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this.readBlock();
      } else if (e.key === 'c' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        this._log.textContent = '';
      }
    });

    this._disposeHints = this.app?.ui?.registerHints?.(this.path, () => [
      { keys: 'H/J/K/L', label: 'tabs, bits & controls' },
      { keys: 'Space', label: 'toggle bit / press' },
      { keys: 'r', label: 'read32' },
      { keys: 'd', label: 'dump block' },
      { keys: 'c', label: 'clear log' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ], { inherit: 'editor' }) || null;

    this._renderBits(0);
  }

  context() { return this.path; }
  onShow() {
    this.bar.consumePendingTabFocus();
    this.bar.refresh();
    this.app?.ui?.refreshHints?.();
  }
  dispose() {
    this._disposeHints?.();
    this._disposeHints = null;
  }

  log(line) {
    this._log.textContent = `${this._log.textContent}\n${line}`.slice(-24000);
    this._log.scrollTop = this._log.scrollHeight;
  }

  _renderRegions(bk) {
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedRegion = ae && this._regions.contains(ae) ? ae.dataset?.region || null : null;
    const list = TARGET_REGIONS[bk?.family] || [['SRAM', '0x20000000'], ['Flash', '0x00000000']];
    const btns = list.map(([label, addr]) => {
      const b = document.createElement('button');
      b.type = 'button'; b.className = 'pane-btn';
      b.dataset.region = label;
      b.textContent = `${label} (${addr})`;
      b.addEventListener('click', () => { this._addr.value = addr; this._baddr.value = addr; });
      return b;
    });
    this._regions.replaceChildren(...btns);
    if (focusedRegion) {
      focusSafe(btns.find((b) => b.dataset.region === focusedRegion) || btns[0]);
    }
  }

  _renderBits(val) {
    this._curVal = val >>> 0;
    this._dec.textContent = `dec ${this._curVal}`;
    const existing = [...this._bits.querySelectorAll('.mcu-bit')];
    if (existing.length === 32) {
      for (let i = 0; i < 32; i++) {
        const bit = 31 - i;
        const on = ((this._curVal >>> bit) & 1) !== 0;
        const b = existing[i];
        b.classList.toggle('on', on);
        b.setAttribute('aria-pressed', String(on));
        b.setAttribute('aria-label', `Bit ${bit}: ${on ? '1' : '0'}`);
        const bold = b.querySelector('b');
        if (bold) bold.textContent = on ? '1' : '0';
      }
      return;
    }
    const kids = [];
    for (let bit = 31; bit >= 0; bit--) {
      const on = ((this._curVal >>> bit) & 1) !== 0;
      const b = document.createElement('button');
      b.type = 'button';
      b.className = `mcu-bit${on ? ' on' : ''}`;
      b.dataset.bit = String(bit);
      b.setAttribute('aria-pressed', String(on));
      b.setAttribute('aria-label', `Bit ${bit}: ${on ? '1' : '0'}`);
      b.title = `Toggle bit ${bit}`;
      b.innerHTML = `<span>${bit}</span><b>${on ? '1' : '0'}</b>`;
      b.addEventListener('click', () => {
        const next = (this._curVal ^ (1 << bit)) >>> 0;
        this._val.value = `0x${next.toString(16).padStart(8, '0')}`;
        this._renderBits(next);
      });
      kids.push(b);
    }
    this._bits.replaceChildren(...kids);
  }

  async read32() {
    const addr = this._addr.value.trim();
    try {
      const r = await this.ws.call('mcu.mem', { action: 'read32', addr });
      const v = (Number(r.val) >>> 0);
      this._val.value = r.hex || `0x${v.toString(16).padStart(8, '0')}`;
      this._renderBits(v);
      this.log(`RD32 ${addr} -> ${this._val.value} (${v})`);
    } catch (e) { this.log(`RD32 error: ${e.message}`); }
  }

  async write32() {
    const addr = this._addr.value.trim();
    const val = this._val.value.trim();
    try {
      const r = await this.ws.call('mcu.mem', { action: 'write32', addr, val });
      this.log(`WR32 ${addr} = ${val} -> ${JSON.stringify(r)}`);
    } catch (e) { this.log(`WR32 error: ${e.message}`); }
  }

  async readBlock() {
    const addrStr = this._baddr.value.trim();
    const base = parseNum(addrStr);
    const len = Number(this._blen.value) || 64;
    try {
      const r = await this.ws.call('mcu.mem', { action: 'read', addr: addrStr, len });
      this.log(`\n--- DUMP ${addrStr} (${len} B) ---\n${formatHexDump(Number.isFinite(base) ? base : 0, r.hex || '')}`);
    } catch (e) { this.log(`Block read error: ${e.message}`); }
  }

  async writeBlock() {
    const addr = this._baddr.value.trim();
    const hex = this._bhex.value.trim().replace(/\s+/g, '');
    if (!hex) { this.log('Enter hex bytes to write.'); return; }
    try {
      const r = await this.ws.call('mcu.mem', { action: 'write', addr, hex });
      this.log(`WRBLK ${addr} (${hex.length / 2} B) -> ${JSON.stringify(r)}`);
    } catch (e) { this.log(`Block write error: ${e.message}`); }
  }
}

/* ---- Tab 4: Target GPIO / SPI / I2C Peripherals (pex://mcu-io) ------------ */
class McuIoTab {
  constructor(el, ctx) {
    ensureStyle();
    this.app = ctx.app || null;
    this.path = ctx.path || TABS.io;
    this.ws = ctx.ws;
    this.el = el;
    el.innerHTML = `
      <div class="mcu-pane">
        <div class="mio-head"></div>
        <div class="mcu-body">
          <div class="mcu-sec">
            <h4>Target GPIO (PA07, GP17, or numeric index — also via gpio.set/get target:"mcu")</h4>
            <div class="mcu-row">
              <label>Pin <input class="g-pin" type="text" value="PA07" style="width:74px"></label>
              <label>Pull <select class="g-pull"><option value="none">none</option><option value="up">up</option><option value="down">down</option></select></label>
              <button type="button" class="pane-btn g-hi">Set High</button>
              <button type="button" class="pane-btn g-lo">Set Low</button>
              <button type="button" class="pane-btn g-rd">Read</button>
              <span class="g-out dim" role="status"></span>
            </div>
          </div>
          <div class="mcu-sec">
            <h4>Target SPI Master (also via spi.xfer target:"mcu")</h4>
            <div class="mcu-row">
              <label>SCK <input class="s-sck" type="text" value="2" style="width:52px"></label>
              <label>MOSI <input class="s-mosi" type="text" value="3" style="width:52px"></label>
              <label>MISO <input class="s-miso" type="text" value="4" style="width:52px"></label>
              <label>CS <input class="s-cs" type="text" value="5" style="width:52px"></label>
              <label>Mode <select class="s-mode"><option value="0">0</option><option value="1">1</option><option value="2">2</option><option value="3">3</option></select></label>
              <label>TX hex <input class="s-tx" type="text" value="9f000000" style="width:120px"></label>
              <button type="button" class="pane-btn s-go">Transfer</button>
            </div>
            <div class="s-out dim" role="status"></div>
          </div>
          <div class="mcu-sec">
            <h4>Target I2C Master (also via i2c.scan / i2c.xfer target:"mcu")</h4>
            <div class="mcu-row">
              <label>SDA <input class="i-sda" type="text" value="4" style="width:52px"></label>
              <label>SCL <input class="i-scl" type="text" value="5" style="width:52px"></label>
              <button type="button" class="pane-btn i-scan">Scan Bus</button>
              <label>Addr <input class="i-addr" type="text" value="0x3c" style="width:60px"></label>
              <label>TX hex <input class="i-tx" type="text" value="00" style="width:90px"></label>
              <label>RX len <input class="i-rx" type="number" value="1" min="0" max="64" style="width:52px"></label>
              <button type="button" class="pane-btn i-go">Transfer</button>
            </div>
            <div class="i-out dim" role="status"></div>
          </div>
        </div>
      </div>`;
    const q = (s) => el.querySelector(s);
    this._pane = q('.mcu-pane');
    this.bar = new BackendBar(q('.mio-head'), this.ws, {
      app: this.app,
      activeTab: 'io',
      filterCap: 'gpio',
      onLog: (m) => { q('.g-out').textContent = m; },
    });
    q('.g-hi').addEventListener('click', () => this._gpio('set', true));
    q('.g-lo').addEventListener('click', () => this._gpio('set', false));
    q('.g-rd').addEventListener('click', () => this._gpio('get'));
    q('.s-go').addEventListener('click', () => this._spi());
    q('.i-scan').addEventListener('click', () => this._i2cScan());
    q('.i-go').addEventListener('click', () => this._i2cXfer());
    this._pane.addEventListener('keydown', (e) => {
      if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey) return;
      if (isEditableTarget(e.target) && e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        e.target.blur?.();
        const secBtn = e.target.closest?.('.mcu-sec')?.querySelector?.('button:not(:disabled)');
        focusSafe(secBtn || q('.g-hi'));
      }
    });
    this._disposeHints = this.app?.ui?.registerHints?.(this.path, () => [
      { keys: 'H/J/K/L', label: 'tabs & controls' },
      { keys: 'Space / Enter', label: 'press / select' },
      { keys: 'Esc', label: 'leave input' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ], { inherit: 'editor' }) || null;
  }

  context() { return this.path; }
  onShow() {
    this.bar.consumePendingTabFocus();
    this.bar.refresh();
    this.app?.ui?.refreshHints?.();
  }
  dispose() {
    this._disposeHints?.();
    this._disposeHints = null;
  }

  async _gpio(op, val) {
    const q = (s) => this.el.querySelector(s);
    try {
      const p = { kind: 'gpio', op, pin: q('.g-pin').value.trim() };
      if (op === 'set') p.value = !!val;
      else p.pull = q('.g-pull').value;
      q('.g-out').textContent = JSON.stringify(await this.ws.call('mcu.io', p));
    } catch (e) { q('.g-out').textContent = `error: ${e.message}`; }
  }

  async _spi() {
    const q = (s) => this.el.querySelector(s);
    try {
      const r = await this.ws.call('mcu.io', {
        kind: 'spi', op: 'xfer',
        sck: q('.s-sck').value.trim(), mosi: q('.s-mosi').value.trim(),
        miso: q('.s-miso').value.trim(), cs: q('.s-cs').value.trim(),
        mode: Number(q('.s-mode').value), value: q('.s-tx').value.trim(),
      });
      q('.s-out').textContent = `RX: ${r.rx} (${r.target})`;
    } catch (e) { q('.s-out').textContent = `error: ${e.message}`; }
  }

  async _i2cScan() {
    const q = (s) => this.el.querySelector(s);
    try {
      const r = await this.ws.call('mcu.io', { kind: 'i2c', op: 'scan', sda: q('.i-sda').value.trim(), scl: q('.i-scl').value.trim() });
      q('.i-out').textContent = `Found (${r.target}): ${(r.found || []).join(', ') || 'none'}`;
    } catch (e) { q('.i-out').textContent = `error: ${e.message}`; }
  }

  async _i2cXfer() {
    const q = (s) => this.el.querySelector(s);
    try {
      const r = await this.ws.call('mcu.io', {
        kind: 'i2c', op: 'xfer',
        sda: q('.i-sda').value.trim(), scl: q('.i-scl').value.trim(),
        addr: q('.i-addr').value.trim(), tx: q('.i-tx').value.trim(), rx_len: Number(q('.i-rx').value) || 0,
      });
      q('.i-out').textContent = `RX: ${r.rx} (${r.target})`;
    } catch (e) { q('.i-out').textContent = `error: ${e.message}`; }
  }
}

/* ---- PEX UI Registration -------------------------------------------------- */
export function register(app) {
  ensureStyle();
  app.registerEditorTab?.(TABS.flasher, { title: 'MCU Flasher', create: (el, ctx) => new McuFlasherTab(el, ctx) });
  app.registerEditorTab?.(TABS.rtt,     { title: 'RTT Console', create: (el, ctx) => new McuRttTab(el, ctx) });
  app.registerEditorTab?.(TABS.memory,  { title: 'Memory Inspector', create: (el, ctx) => new McuMemoryTab(el, ctx) });
  app.registerEditorTab?.(TABS.io,      { title: 'Target Peripherals', create: (el, ctx) => new McuIoTab(el, ctx) });

  app.registerPexMenuItems?.('mcu_commander', [
    {
      sub: 'mcu-tools',
      label: 'MCU Commander',
      open: true,
      items: [
        { act: 'flasher', label: 'MCU Flasher…', icon: 'upload' },
        { act: 'rtt',     label: 'RTT Console…', icon: 'run' },
        { act: 'memory',  label: 'Memory Inspector…' },
        { act: 'io',      label: 'Target GPIO / SPI / I2C…' },
      ],
    },
  ], (act) => {
    if (TABS[act]) app.openEditorTab?.(TABS[act]);
  });
}

export function unregister(app) {
  app.unregisterPexMenuItems?.('mcu_commander');
  for (const path of Object.values(TABS)) {
    app.ui?.unregisterHints?.(path);
    app.unregisterEditorTab?.(path);
  }
}
