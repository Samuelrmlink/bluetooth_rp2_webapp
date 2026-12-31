// SOLIX C1000 Family (A1761/A1753/A1770/A1771) Lightweight PEX Window — zero external imports.

export const MIN_SHELL_API = 1;
export const UI_VERSION = '1.0.0';
export const WIN_ID = 'anker_a1761';

const STYLE_ID = 'anker-a1761-pex-style';
const MATCH_CODES = new Set(['A1761', 'A1753', 'A1770', 'A1771']);
const AC_OFF_MSG = 'Switch AC outlet OFF? Everything plugged into it loses power, including this gateway if powered by the C1000.';
const CHG_W = Array.from({ length: 13 }, (_, i) => `${(i + 1) * 100}:${(i + 1) * 100} W`).join(',');

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  const doc = globalThis.document;
  if (!doc || doc.getElementById(STYLE_ID)) return;
  const st = doc.createElement('style'); st.id = STYLE_ID;
  st.textContent =
    '.c1{--b:1px solid var(--border);display:flex;flex-direction:column;height:100%;overflow:hidden;font-size:12px;background:var(--bg);color:var(--fg)}' +
    '.c1 header,.c1 nav,.c1 .hdr,.c1 section,.c1 details{background:var(--bg2,transparent)}' +
    '.c1 header,.c1 nav,.c1 .r{display:flex;flex-wrap:wrap;align-items:center;gap:6px}' +
    '.c1 header,.c1 nav{padding:5px 8px;border-bottom:var(--b)}.c1 .r{justify-content:space-between}' +
    '.c1 nav{padding-bottom:0;gap:4px}.c1 nav button{padding:4px 10px;border:1px solid transparent;border-bottom:0;border-radius:4px 4px 0 0;background:none;color:var(--dim)}' +
    '.c1 nav button.on{background:var(--bg);color:var(--fg);border-color:var(--border);font-weight:600}' +
    '.c1 .pill{display:inline-flex;align-items:center;gap:5px;padding:2px 8px;border-radius:99px;border:var(--b);font-size:11px}' +
    '.c1 .dot{width:7px;height:7px;border-radius:50%;background:var(--dim)}.c1 .pill.on .dot{background:#4fd07f}.c1 .pill.warn .dot{background:#e5c07b}' +
    '.c1 .sp{flex:1}.c1 .dim{font-size:10.5px;color:var(--dim)}' +
    '.c1 .hdr{display:grid;grid-template-columns:repeat(auto-fit,minmax(112px,1fr));gap:6px;padding:7px 8px;border-bottom:var(--b)}' +
    '.c1 .st,.c1 section,.c1 details{border:var(--b);border-radius:6px;padding:6px 8px}' +
    '.c1 .st{background:var(--bg);display:flex;flex-direction:column;gap:2px}.c1 .v{font:600 15px/1.15 monospace}' +
    '.c1 .tr{height:5px;border-radius:3px;background:rgba(128,128,128,.22);overflow:hidden}.c1 .fl{height:100%;background:#4fd07f}.c1 .fl.mid{background:#e5c07b}.c1 .fl.low{background:#e06c75}' +
    '.c1 .nt{padding:4px 8px;font-size:11px;border-bottom:var(--b)}.c1 .nt:empty,.c1 .p{display:none}.c1 .nt.ok{color:#4fd07f}.c1 .nt.err{color:#e06c75}' +
    '.c1 main,.c1 .p.on,.c1 section{display:flex;flex-direction:column;gap:7px}.c1 main{flex:1;min-height:0;overflow:auto;padding:8px}' +
    '.c1 h4{margin:0;font-size:11.5px;border-bottom:var(--b);padding-bottom:3px}.c1 .g,.c1 label{display:inline-flex;flex-wrap:wrap;align-items:center;gap:4px}' +
    '.c1 label,.c1 button,.c1 summary{cursor:pointer}.c1 input[type=checkbox]{accent-color:#4fd07f}' +
    '.c1 select,.c1 input[type=number],.c1 button{font:inherit;background:var(--bg);color:var(--fg);border:var(--b);border-radius:4px;padding:3px 6px}.c1 input[type=number]{width:54px}' +
    '.c1 summary{font-size:11px;color:var(--dim)}.c1 table{width:100%;border-collapse:collapse;margin-top:4px;font:11px monospace}' +
    '.c1 td{padding:2px 4px;border-top:var(--b);word-break:break-all}.c1 td:first-child{color:var(--dim);width:44%}' +
    'body[data-kbd] .c1 :focus-visible{outline:2px solid var(--green,#4fd07f);outline-offset:1px}';
  doc.head.appendChild(st);
}
function releaseStyle() { if ((styleUsers = Math.max(0, styleUsers - 1)) === 0) globalThis.document?.getElementById(STYLE_ID)?.remove(); }

export function matchesProduct(code) { return MATCH_CODES.has(String(code || '').toUpperCase()); }

export function formatTemp(c, s) {
  if (c == null || c === '') return '—';
  const n = Number(c);
  return !Number.isFinite(n) ? String(c) : Number(s?.temp_unit) === 1 ? `${Math.round(n * 9 / 5 + 32)} °F` : `${n} °C`;
}

export function formatTimer(sec) {
  const s = Math.max(0, Math.round(Number(sec) || 0));
  if (!s) return 'Off';
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = s % 60;
  return h ? `${h}h ${String(m).padStart(2, '0')}m` : m ? `${m}m ${String(r).padStart(2, '0')}s` : `${r}s`;
}

export function mergeTelemetry(prev, ev) {
  if (!ev || typeof ev !== 'object') return prev ? { ...prev } : {};
  const { delta, full, seq, hb, ...f } = ev;
  return delta === true ? (hb === true ? (prev ? { ...prev } : {}) : { ...(prev || {}), ...f }) : { ...f };
}

export async function sendSet(ws, device, field, value) {
  const r = await ws.call('anker.set', { device, field, value });
  if (r && r.error) throw new Error(r.message || r.error);
  return r;
}

const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const norm = (a) => String(a || '').trim().toUpperCase();
const sw = (f, l) => `<div class="r"><span>${l}</span><label><input type="checkbox" data-set="${f}" data-b="1"><span data-k="l_${f}">—</span></label></div>`;
const sel = (f, l, s) => `<div class="r"><span>${l}</span><select data-set="${f}">${s.split(',').map((p) => { const [v, t] = p.split(':'); return `<option value="${esc(v)}">${esc(t)}</option>`; }).join('')}</select></div>`;
const stCard = (l, k, extra) => `<div class="st"><span class="dim">${l}</span><span class="v" data-k="${k}">—</span>${extra}</div>`;
const TMRS = [['ac_countdown_s', 'acTmr'], ['car_countdown_s', 'dcTmr']];
const TIMER_STEPS = [[-900, '−15 m'], [900, '+15 m'], [3600, '+1 h'], [0, 'Cancel']];
const TIMER_MAX = 86400;
const tmr = (f, l, kv, ki) => `<div class="r"><span>${l} (<strong data-k="${kv}">Off</strong>)</span><span class="g">${TIMER_STEPS.map(([d, lb]) => `<button type="button" data-tf="${f}" data-tstep="${d}">${lb}</button>`).join('')}<input type="number" min="1" max="1440" placeholder="min" data-k="${ki}"><button type="button" data-ts="${f}" data-ti="${ki}">Set</button></span></div>`;

export class SolixC1000Window {
  constructor(el, app, saved = null) {
    this.el = el; this.app = app; this.ws = app.ws; this._offs = []; this._disposed = false;
    this._tab = saved?.tab === 'settings' ? 'settings' : 'power';
    this._addr = saved?.addr ? norm(saved.addr) : '';
    this._devices = new Map(); this._devKey = ''; this._sample = {}; this._tmr = {}; this._resyncAt = 0;
    this._tickId = setInterval(() => this._tickTimers(), 1000);
    this._tickId.unref?.();
    this._render(); this._wire(); this._switchTab(this._tab); this._snap();
  }

  $(k) { return this.el.querySelector(`[data-k="${k}"]`); }
  t(k, v) { const e = this.$(k); if (e) e.textContent = v; }

  _render() {
    this.el.innerHTML =
      `<div class="c1"><header><span class="pill" data-k="pill"><span class="dot"></span><span data-k="pillTxt">Waiting…</span></span>` +
      `<select data-k="devSel" hidden></select><span class="dim" data-k="devAddr"></span><span class="sp"></span><button type="button" data-act="snap">Refresh</button></header>` +
      `<div class="hdr">${stCard('Battery', 'soc', '<div class="tr"><div class="fl" data-k="socBar" style="width:0%"></div></div>')}` +
      `${stCard('Remaining', 'rem', '<span class="dim" data-k="temp">Temp —</span>')}` +
      `${stCard('Total Output', 'outW', '<span class="dim" data-k="outSub">AC —</span>')}` +
      `${stCard('Total Input', 'inW', '<span class="dim" data-k="inSub">AC — · Solar —</span>')}</div>` +
      `<nav role="tablist"><button type="button" role="tab" tabindex="0" aria-selected="true" data-tab="power">Outputs &amp; Charging</button><button type="button" role="tab" tabindex="0" aria-selected="false" data-tab="settings">Settings</button></nav>` +
      `<div class="nt" data-k="note"></div><main><div class="p" role="tabpanel" data-pane="power">` +
      `<section><h4>Outputs &amp; Display</h4>${sw('ac_output_enabled', 'AC Output')}${sw('car_output_enabled', 'Car Output')}${sw('screen_enabled', 'Display')}${sel('ambient_light', 'Ambient Light', '0:Off,1:Low,2:Mid,3:High,4:SOS')}</section>` +
      `<section><h4>AC Charging</h4>${sel('ac_charge_power_w', 'AC Charge Limit', CHG_W)}${sw('ultra_fast_charging', 'Ultra-Fast Charging')}</section>` +
      `<section><h4>Shutoff Timers</h4>${tmr('ac_countdown_s', 'AC Timer', 'acTmr', 'acIn')}${tmr('car_countdown_s', 'DC Timer', 'dcTmr', 'dcIn')}</section>` +
      `</div><div class="p" role="tabpanel" data-pane="settings">` +
      `<section><h4>Timeouts &amp; Display</h4>${sel('device_timeout_min', 'Device Auto-Off', '0:Never,30:30 min,60:1 h,120:2 h,240:4 h,360:6 h,720:12 h,1440:24 h')}${sel('screen_timeout_s', 'Screen Auto-Off', '20:20 s,30:30 s,60:1 min,300:5 min,1800:30 min')}${sel('lcd_brightness', 'Screen Brightness', '1:Low,2:Mid,3:High')}${sel('temp_unit', 'Temp Unit', '0:°C,1:°F')}</section>` +
      `<section><h4>Power Behavior</h4>${sw('car_power_saving', 'Car Power Saving')}${sw('smart_ac_output', 'Smart AC Output')}${sw('output_port_memory', 'Output Port Memory')}</section>` +
      `</div><details data-k="rawBox"><summary>Raw Telemetry (<span data-k="rawCnt">0</span>)</summary><table><tbody data-k="rawBody"></tbody></table></details></main></div>`;
  }

  _wire() {
    const setTmr = (f, raw) => { const m = Number(raw); return !Number.isFinite(m) || m < 1 || m > 1440 ? this._note('Enter 1–1440 min.', 'err') : this._write(f, Math.round(m * 60)); };
    this.el.addEventListener('click', (e) => {
      const d = e.target.dataset;
      if (d?.tab) return this._switchTab(d.tab);
      if (d?.act === 'snap') return this._snap();
      if (d?.ts) return setTmr(d.ts, this.$(d.ti)?.value);
      if (d?.tf && d?.tstep != null) { const s = Number(d.tstep); return this._write(d.tf, s ? Math.max(0, Math.min(TIMER_MAX, this._liveTimer(d.tf) + s)) : 0); }
      if (d?.tc) return this._write(d.tc, 0);
    });
    this.el.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const t = e.target, c = e.code || e.key || '';
      if (t?.dataset?.tab) {
        const ts = [...this.el.querySelectorAll('[data-tab]')], i = ts.indexOf(t), d = { ArrowRight: 1, KeyL: 1, ArrowLeft: -1, KeyH: -1 }[c];
        const n = d ? (i + d + ts.length) % ts.length : c === 'Home' ? 0 : c === 'End' ? ts.length - 1 : -1;
        if (n >= 0 && ts[n]) { e.preventDefault(); e.stopPropagation(); this._switchTab(ts[n].dataset.tab); ts[n].focus?.({ preventScroll: true }); }
        else if (c === 'Space' || c === 'Enter' || e.key === ' ') { e.preventDefault(); e.stopPropagation(); this._switchTab(t.dataset.tab); }
      } else if (c === 'Enter' && (t?.dataset?.k === 'acIn' || t?.dataset?.k === 'dcIn')) {
        e.preventDefault(); setTmr(t.dataset.k === 'acIn' ? 'ac_countdown_s' : 'car_countdown_s', t.value);
      }
    });
    this.el.addEventListener('change', (e) => {
      const el = e.target, d = el.dataset;
      if (d?.k === 'devSel') { this._addr = norm(el.value); return this._sync(); }
      if (!d?.set) return;
      const v = d.b ? (el.checked ? 1 : 0) : Number(el.value);
      if (d.set === 'ac_output_enabled' && v === 0) {
        if (typeof this.app?.ui?.confirm === 'function') return void this.app.ui.confirm({ title: 'AC Output Off', message: AC_OFF_MSG, ok: 'Turn Off', danger: true }).then((ok) => (ok ? this._write(d.set, v) : this._sync()));
        if (typeof globalThis.confirm === 'function' && !globalThis.confirm(AC_OFF_MSG)) return this._sync();
      }
      this._write(d.set, v);
    });
    this.$('rawBox')?.addEventListener('toggle', () => { if (this.$('rawBox').open) this._renderRaw(); });
    const sub = (t, fn) => { const off = this.ws?.on?.(t, fn); if (typeof off === 'function') this._offs.push(off); };
    sub('profile.anker.telemetry', (ev) => this._onTelemetry(ev));
    sub('profile.anker.gone', (ev) => { const a = norm(ev?.addr), r = a && this._devices.get(a); if (!this._disposed && r) { r.online = false; if (this._addr === a) this._sync(); } });
    sub('_open', () => this._snap());
  }

  _snap() { if (!this._disposed) this.ws?.call?.('anker.snapshot')?.catch?.(() => {}); }

  _onTelemetry(ev) {
    if (this._disposed || !ev || typeof ev !== 'object') return;
    const addr = norm(ev.addr); if (!addr) return;
    const prev = this._devices.get(addr);
    if ((!prev && !matchesProduct(ev.product_code)) || (ev.product_code && !matchesProduct(ev.product_code))) return;
    const hadFull = !!prev?.hasFull;
    this._devices.set(addr, { sample: mergeTelemetry(prev?.sample, ev), online: true, hasFull: ev.delta === true ? hadFull : true });
    if (ev.delta === true && !hadFull && Date.now() - this._resyncAt > 2000) { this._resyncAt = Date.now(); this._snap(); }
    if (!this._addr || !this._devices.has(this._addr)) this._addr = addr;
    const selEl = this.$('devSel'), addrs = [...this._devices.keys()], dk = addrs.join(',');
    selEl.hidden = addrs.length <= 1;
    if (addrs.length > 1) {
      if (dk !== this._devKey) { this._devKey = dk; selEl.innerHTML = addrs.map((a) => `<option value="${esc(a)}">${esc(this._devices.get(a)?.sample?.product_code || 'A1761')} · ${esc(a)}</option>`).join(''); }
      if (globalThis.document?.activeElement !== selEl) selEl.value = this._addr;
    }
    if (this._addr === addr) this._sync();
  }
  _switchTab(tab) {
    this._tab = tab === 'settings' ? 'settings' : 'power';
    this.el.querySelectorAll('[data-tab]').forEach((b) => { const on = b.dataset.tab === this._tab; b.classList.toggle('on', on); b.setAttribute?.('aria-selected', String(on)); });
    this.el.querySelectorAll('[data-pane]').forEach((p) => p.classList.toggle('on', p.dataset.pane === this._tab));
    this.app?.ui?.refreshHints?.();
  }
  _note(msg, kind = '') { const e = this.$('note'); if (e) { e.textContent = msg || ''; e.className = 'nt' + (kind ? ` ${kind}` : ''); } }
  _liveTimer(f) { const r = this._tmr[f]; return r ? Math.max(0, r.left - Math.floor((Date.now() - r.at) / 1000)) : Math.max(0, Math.round(Number(this._sample?.[f]) || 0)); }
  _tickTimers() { if (!this._disposed) for (const [f, k] of TMRS) if (this._tmr[f]) this.t(k, formatTimer(this._liveTimer(f))); }
  async _write(f, v) {
    if (!this._addr) return this._note('No C1000 connected.', 'err');
    this._note(`Sending ${f}…`);
    try {
      await sendSet(this.ws, this._addr, f, v);
      if (f === 'ac_countdown_s' || f === 'car_countdown_s') { this._tmr[f] = { left: Math.max(0, Math.min(TIMER_MAX, Math.round(Number(v) || 0))), at: Date.now() }; this._tickTimers(); }
      this._note(`Sent ${f} = ${v}`, 'ok');
    } catch (e) { this._note(`${f}: ${e?.message || e}`, 'err'); this._sync(); }
  }

  _sync() {
    const rec = this._devices.get(this._addr), s = rec?.sample || {};
    this._sample = s;
    this.$('pill').className = !rec ? 'pill' : rec.online ? 'pill on' : 'pill warn';
    this.t('pillTxt', !rec ? 'Waiting…' : rec.online ? `${s.product_code || 'C1000'} Live` : 'Offline');
    this.t('devAddr', this._addr || '');
    const soc = s.battery_pct, pct = Math.max(0, Math.min(100, Number(soc) || 0)), bar = this.$('socBar');
    this.t('soc', soc != null ? `${soc}%` : '—');
    bar.style.width = `${pct}%`; bar.className = 'fl' + (pct <= 15 ? ' low' : pct <= 40 ? ' mid' : '');
    this.t('rem', s.remaining_time_h != null ? `${Number(s.remaining_time_h).toFixed(1)} h` : '—');
    this.t('temp', `Temp ${formatTemp(s.bms_temp_major_c, s)}`);
    this.t('outW', s.total_output_power_w != null ? `${s.total_output_power_w} W` : '—');
    this.t('outSub', `AC ${s.ac_output_power_w ?? '—'} W`);
    this.t('inW', s.total_input_power_w != null ? `${s.total_input_power_w} W` : '—');
    this.t('inSub', `AC ${s.ac_input_power_w ?? '—'} W · Solar ${s.solar_input_power_w ?? '—'} W`);
    this.el.querySelectorAll('[data-set]').forEach((c) => { const f = c.dataset.set; if (s[f] === undefined) return; if (c.dataset.b) { c.checked = !!Number(s[f]); this.t(`l_${f}`, c.checked ? 'On' : 'Off'); } else c.value = String(s[f]); });
    const now = Date.now();
    for (const [f, k] of TMRS) { if (s[f] !== undefined) this._tmr[f] = { left: Math.max(0, Math.round(Number(s[f]) || 0)), at: now }; else delete this._tmr[f]; this.t(k, formatTimer(this._liveTimer(f))); }
    this.t('rawCnt', String(Object.keys(s).length));
    if (this.$('rawBox').open) this._renderRaw();
  }

  _renderRaw() { this.$('rawBody').innerHTML = Object.entries(this._sample).sort(([a], [b]) => a.localeCompare(b)).map(([k, v]) => `<tr><td>${esc(k)}</td><td>${esc(typeof v === 'object' && v !== null ? JSON.stringify(v) : v)}</td></tr>`).join(''); }
  saveState() { return { tab: this._tab, addr: this._addr }; }
  restoreState(st) { if (!st || typeof st !== 'object') return; if (typeof st.tab === 'string') this._switchTab(st.tab); if (typeof st.addr === 'string' && st.addr) { this._addr = norm(st.addr); if (this._devices.has(this._addr)) this._sync(); } }
  dispose() { this._disposed = true; clearInterval(this._tickId); this._tickId = 0; for (const off of this._offs) { try { off(); } catch {} } this._offs = []; }
}

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('anker_a1761 register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'SOLIX C1000', short: 'SOLIX C1000', group: 'Anker' }, (el) => {
    const win = new SolixC1000Window(el, app, box.saved);
    box.win = win; box.saved = null;
    const off = app.ui?.registerHints?.(WIN_ID, () => [{ keys: 'H/J/K/L', label: 'controls' }, { keys: '←/→', label: 'tabs' }, { keys: 'Space/Enter', label: win._tab === 'power' ? 'toggle/timer' : 'toggle/select' }, { keys: 'Alt+HJKL', label: 'window' }]);
    if (off) win._offs.push(off);
    return win;
  });
  return box;
}

export function unregister(app) { const b = instances.get(app); if (!b) return; instances.delete(app); try { b.win?.dispose?.(); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); } }
export function saveState(app) { const b = instances.get(app); return b ? (b.win ? b.win.saveState() : b.saved) : undefined; }
export function restoreState(app, st) { const b = instances.get(app); if (b) { if (b.win) b.win.restoreState(st); else b.saved = st; } }
