// Anker Prime 160W Charger (A2687) Lightweight PEX Window — zero external imports.

export const MIN_SHELL_API = 1;
export const UI_VERSION = '1.0.0';
export const WIN_ID = 'anker_a2687';

const STYLE_ID = 'anker-a2687-pex-style';
const MODE_NAMES = ['AI Mode 2.0', 'Standard', 'Custom'];
const TMR_VALS = [0, 1800, 3600, 7200, 10800];

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  const doc = globalThis.document;
  if (!doc || doc.getElementById(STYLE_ID)) return;
  const st = doc.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `.p6{--b:1px solid var(--border);display:flex;flex-direction:column;height:100%;overflow:hidden;font-size:12px;background:var(--bg);color:var(--fg)}.p6 header,.p6 nav,.p6 .cd,.p6 section,.p6 details{background:var(--bg2,transparent)}.p6 header,.p6 nav{display:flex;flex-wrap:wrap;align-items:center;gap:6px;padding:5px 8px;border-bottom:var(--b)}.p6 nav{padding-bottom:0;gap:4px}.p6 nav button{padding:4px 10px;border:1px solid transparent;border-bottom:0;border-radius:4px 4px 0 0;background:none;color:var(--dim);cursor:pointer}.p6 nav button.on{background:var(--bg);color:var(--fg);border-color:var(--border);font-weight:600}.p6 .pill{display:inline-flex;align-items:center;gap:5px;padding:2px 8px;border-radius:99px;border:var(--b);font-size:11px}.p6 .dot{width:7px;height:7px;border-radius:50%;background:var(--dim)}.p6 .pill.on .dot{background:#4fd07f}.p6 .pill.warn .dot{background:#e5c07b}.p6 .tot{font:600 12px monospace;padding:2px 7px;border-radius:4px;border:var(--b);background:var(--bg)}.p6 .sp{flex:1}.p6 .dim{font-size:10.5px;color:var(--dim)}.p6 .m{font-family:monospace}.p6 .nt{padding:4px 8px;font-size:11px;border-bottom:var(--b)}.p6 .nt:empty{display:none}.p6 .nt.ok{color:#4fd07f}.p6 .nt.err,.p6 .err{color:#e06c75}.p6 main,.p6 .p.on,.p6 .cd,.p6 section{display:flex;flex-direction:column;gap:6px}.p6 main{flex:1;min-height:0;overflow:auto;padding:8px}.p6 .p{display:none}.p6 .cds{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:7px}.p6 .cd,.p6 section,.p6 details{border:var(--b);border-radius:6px;padding:6px 8px}.p6 .cd[data-st="charging"]{border-color:rgba(79,208,127,.55)}.p6 .cd[data-st="off"]{opacity:.75}.p6 .chd{display:flex;align-items:center;gap:5px}.p6 .bd{font-size:10px;padding:1px 5px;border-radius:4px;border:var(--b);color:var(--dim)}.p6 .bd.chg{border-color:rgba(79,208,127,.55);color:#4fd07f}.p6 .bd.cbl{border-color:rgba(97,175,239,.5);color:#7cc4fa}.p6 .w{font:700 18px/1.1 monospace}.p6 h4{margin:0;font-size:11.5px;border-bottom:var(--b);padding-bottom:3px}.p6 .r{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:5px}.p6 .g,.p6 label{display:inline-flex;align-items:center;gap:5px}.p6 label{cursor:pointer}.p6 input[type=checkbox]{accent-color:#4fd07f}.p6 input[type=range]{accent-color:#61afef}.p6 select,.p6 input[type=number]{font:inherit;background:var(--bg);color:var(--fg);border:var(--b);border-radius:4px;padding:3px 6px}.p6 input[type=number]{width:52px}.p6 summary{cursor:pointer;font-size:11px;color:var(--dim)}.p6 table{width:100%;border-collapse:collapse;margin-top:4px;font:11px monospace}.p6 td{padding:2px 4px;border-top:var(--b);word-break:break-all}.p6 td:first-child{color:var(--dim);width:44%}body[data-kbd] .p6 :focus-visible{outline:2px solid var(--green,#4fd07f);outline-offset:1px}.p6 [data-nav-editing]{outline:2px solid var(--accent,#56b4e9)!important;outline-offset:1px}`;
  doc.head.appendChild(st);
}

function releaseStyle() {
  styleUsers = Math.max(0, styleUsers - 1);
  if (styleUsers === 0) globalThis.document?.getElementById(STYLE_ID)?.remove();
}

export function matchesProduct(code) { return String(code || '').toUpperCase() === 'A2687'; }

export function mergeTelemetry(prev, ev) {
  if (!ev || typeof ev !== 'object') return prev ? { ...prev } : {};
  const { delta, full, seq, hb, ...fields } = ev;
  if (delta === true) return hb === true ? (prev ? { ...prev } : {}) : { ...(prev || {}), ...fields };
  return { ...fields };
}

export function customProblem({ c1_w, c2_w, c3_w }) {
  const ws = [c1_w, c2_w, c3_w].map(Number);
  for (const [i, w] of ws.entries()) if (!Number.isInteger(w) || (w !== 0 && (w < 15 || w > 140))) return `C${i + 1} must be 0 or 15–140 W`;
  const total = ws.reduce((a, b) => a + b, 0);
  return total > 160 ? `${total} W exceeds 160 W budget` : null;
}

export function totalOutputWatts(sample) {
  if (!sample || typeof sample !== 'object') return 0;
  return [1, 2, 3].reduce((s, n) => { const v = Number(sample[`c${n}_w`] ?? sample[`c${n}_power`]?.watts ?? 0); return Number.isFinite(v) ? s + v : s; }, 0);
}

export function portState(power, on) {
  if (on === 0 || on === false) return 'off';
  if (!power || typeof power !== 'object') return 'idle';
  return Number(power.watts) > 0.05 || Number(power.ma) > 0 ? 'charging' : power.mv ? 'idle' : 'empty';
}

export function formatTimer(sec) {
  const s = Math.max(0, Math.round(Number(sec) || 0));
  if (!s) return 'Off';
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
  return h ? `${h}h ${String(m).padStart(2, '0')}m` : `${m}m`;
}

export async function sendSet(ws, addr, field, value, sample = null) {
  let f = field, v = value;
  if (f === 'charging_protocol' && Number(v) === 2) {
    const cp = sample?.custom_power || {}, m = Number(sample?.custom_mode_number);
    f = 'custom_mode';
    v = { mode: m >= 1 && m <= 254 ? m : 1, auto_exit: cp.auto_exit ? 1 : 0, c1_w: cp.c1_w ?? 0, c2_w: cp.c2_w ?? 0, c3_w: cp.c3_w ?? 0 };
  }
  const r = await ws.call('anker.set', { device: addr, field: f, value: v });
  if (r && r.error) throw new Error(r.message || r.error);
  return r;
}

const esc = (s) => String(s ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
const norm = (a) => String(a || '').trim().toUpperCase();
const opts = (s) => s.split(',').map((p) => { const [v, t] = p.split(':'); return `<option value="${esc(v)}">${esc(t)}</option>`; }).join('');
const sw = (f, l) => `<div class="r"><span>${l}</span><label><input type="checkbox" data-set="${f}" data-b="1"><span data-k="l_${f}">—</span></label></div>`;
const sel = (f, l, s) => `<div class="r"><span>${l}</span><select data-set="${f}">${opts(s)}</select></div>`;

export class Prime160Window {
  constructor(el, app, saved = null) {
    this.el = el; this.app = app; this.ws = app.ws; this._offs = []; this._disposed = false;
    this._tab = saved?.tab === 'display' ? 'display' : 'ports';
    this._addr = saved?.addr ? norm(saved.addr) : '';
    this._devices = new Map(); this._devKey = ''; this._sample = {}; this._customDirty = false; this._resyncAt = 0;
    this._render(); this._wire(); this._switchTab(this._tab); this._snap();
  }

  $(k) { return this.el.querySelector(`[data-k="${k}"]`); }
  q(s) { return this.el.querySelector(s); }
  t(k, v) { const e = this.$(k); if (e) e.textContent = v; }

  _render() {
    const tmr = opts('0:Off,1800:30 min,3600:1 h,7200:2 h,10800:3 h');
    const cards = [1, 2, 3].map((n) => `<div class="cd" tabindex="0" aria-label="USB-C${n}" data-k="cd${n}" data-st="idle">` +
      `<div class="chd"><strong>USB-C${n}</strong><span class="bd" data-k="st${n}">—</span><span class="sp"></span><span class="bd cbl" data-k="cbl${n}">—</span></div>` +
      `<div class="w" data-k="w${n}">— W</div><div class="dim m" data-k="va${n}">— V · — A</div>` +
      `<div class="r"><label><input type="checkbox" data-pon="${n}"><span data-k="on${n}">—</span></label><span class="dim" data-k="tr${n}">Off</span></div>` +
      `<div class="r"><span class="dim">Timer</span><select data-ptmr="${n}">${tmr}</select></div></div>`).join('');
    const cw = [1, 2, 3].map((n) => `<div class="r"><span>C${n}</span><span class="g"><input type="range" min="0" max="140" step="5" data-cwr="${n}"><input type="number" min="0" max="140" data-cwn="${n}"><span class="dim">W</span></span></div>`).join('');

    this.el.innerHTML =
      `<div class="p6"><header><span class="pill" data-k="pill"><span class="dot"></span><span data-k="pillTxt">Waiting…</span></span>` +
      `<select data-k="devSel" hidden></select><span class="dim" data-k="devAddr"></span><span class="sp"></span>` +
      `<span class="tot" data-k="totW">0.0 W / 160 W</span><button type="button" data-act="snap">Refresh</button></header>` +
      `<nav role="tablist"><button type="button" role="tab" tabindex="0" aria-selected="true" data-tab="ports">Ports &amp; Power</button><button type="button" role="tab" tabindex="0" aria-selected="false" data-tab="display">Display &amp; Settings</button></nav>` +
      `<div class="nt" data-k="note"></div><main><div class="p" role="tabpanel" data-pane="ports"><div class="cds">${cards}</div>` +
      `<section><h4>Power Mode &amp; Allocation</h4>` +
      `<div class="r"><span>Charging Mode</span><select data-k="modeSel">${opts('0:AI Mode 2.0,1:Standard,2:Custom')}</select></div>` +
      `<div class="r" data-k="fixedRow" hidden><span>Fixed Allocation</span><select data-set="fixed_allocation">${opts('c1_priority:C1 port priority,laptop_mode:Dual-laptop')}</select></div>` +
      `<div class="dim" data-k="modeNote"></div></section>` +
      `<section data-k="customBox" hidden><h4>Custom Allocation (0 or 15–140 W, max 160 W)</h4>${cw}` +
      `<div class="r"><span data-k="customTot">Total 0 W / 160 W</span><label><input type="checkbox" data-k="customAuto"> Auto-exit</label></div>` +
      `<div class="r"><span class="dim">Active profile</span><button type="button" data-act="applyCustom">Apply</button></div></section>` +
      `</div><div class="p" role="tabpanel" data-pane="display"><section><h4>Display &amp; Settings</h4>` +
      `<div class="r"><span>Brightness (<strong data-k="blVal">—</strong>)</span><input type="range" min="25" max="100" step="5" data-k="blSlider"></div>` +
      `${sel('screen_off', 'Screen Off', '30s:30 s,1min:1 min,5min:5 min,30min:30 min,12h:12 h')}${sel('direction', 'Rotation', 'up:Up,left:Left,down:Down,right:Right')}` +
      `${sw('gyroscope', 'Auto-Rotate')}${sel('language', 'Language', 'en:English,zh:Chinese,ja:Japanese,de:German')}${sw('screensaver_enabled', 'Screensaver')}` +
      `<div class="r"><span>Error Code</span><strong data-k="errCode">—</strong></div></section>` +
      `<details data-k="rawBox"><summary>Raw Telemetry (<span data-k="rawCnt">0</span>)</summary><table><tbody data-k="rawBody"></tbody></table></details>` +
      `</div></main></div>`;
  }

  _wire() {
    this.el.addEventListener('click', (e) => {
      const d = e.target.dataset;
      if (d?.tab) return this._switchTab(d.tab);
      if (d?.act === 'snap') return this._snap();
      if (d?.act === 'applyCustom') { const v = this._readCustom(); if (!customProblem(v)) { this._customDirty = false; this._write('custom_mode', v); } }
    });
    this.el.addEventListener('input', (e) => {
      const el = e.target, d = el.dataset;
      if (d?.k === 'blSlider') return this.t('blVal', `${el.value}%`);
      if (d?.cwr || d?.cwn) { this.q(d.cwr ? `[data-cwn="${d.cwr}"]` : `[data-cwr="${d.cwn}"]`).value = el.value; this._customDirty = true; this._updateCustom(); }
    });
    this.el.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const t = e.target, c = e.code || e.key || '';
      if (t?.dataset?.tab) {
        const ts = [...this.el.querySelectorAll('[data-tab]')], i = ts.indexOf(t), d = { ArrowRight: 1, KeyL: 1, ArrowLeft: -1, KeyH: -1 }[c];
        const n = d ? (i + d + ts.length) % ts.length : c === 'Home' ? 0 : c === 'End' ? ts.length - 1 : -1;
        if (n >= 0 && ts[n]) { e.preventDefault(); e.stopPropagation(); this._switchTab(ts[n].dataset.tab); ts[n].focus?.({ preventScroll: true }); }
        else if (c === 'Space' || c === 'Enter' || e.key === ' ') { e.preventDefault(); e.stopPropagation(); this._switchTab(t.dataset.tab); }
      } else if (t?.classList?.contains?.('cd') && (c === 'Space' || c === 'Enter' || e.key === ' ')) {
        const cb = t.querySelector?.('input[data-pon]');
        if (cb) { e.preventDefault(); e.stopPropagation(); cb.focus?.({ preventScroll: true }); }
      } else if (c === 'Enter' && t?.dataset?.cwn) {
        const v = this._readCustom();
        if (!customProblem(v)) { e.preventDefault(); this._customDirty = false; this._write('custom_mode', v); }
      }
    });
    const ask = (opts, onOk) => {
      if (typeof this.app?.ui?.confirm === 'function') { this.app.ui.confirm(opts).then((ok) => (ok ? onOk() : this._sync())); return; }
      if (typeof globalThis.confirm === 'function' && !globalThis.confirm(opts.message)) return this._sync();
      onOk();
    };
    this.el.addEventListener('change', (e) => {
      const el = e.target, d = el.dataset;
      if (d?.k === 'devSel') { this._addr = norm(el.value); this._customDirty = false; return this._sync(); }
      if (d?.k === 'blSlider') return this._write('backlight_pct', Number(el.value));
      if (d?.k === 'customAuto') { this._customDirty = true; return; }
      if (d?.k === 'modeSel') {
        const to = Number(el.value);
        if (this._sample.charging_protocol != null && Number(this._sample.charging_protocol) === to) return;
        return ask({ title: 'Switch Charging Mode', message: `Switch mode to ${MODE_NAMES[to] || to}?`, ok: 'Switch' }, () => this._write('charging_protocol', to));
      }
      if (d?.pon) {
        const n = Number(d.pon), v = el.checked ? 1 : 0;
        if (v === 0) return ask({ title: `Turn Off USB-C${n}`, message: `Turn off USB-C${n}?`, ok: 'Turn Off', danger: true }, () => this._write(`c${n}_on`, v));
        return this._write(`c${n}_on`, v);
      }
      if (d?.ptmr) return this._write(`c${d.ptmr}_timer_s`, Number(el.value));
      if (d?.set) return this._write(d.set, d.b ? (el.checked ? 1 : 0) : el.value);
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
    const addr = norm(ev.addr);
    if (!addr) return;
    const prev = this._devices.get(addr);
    if ((!prev && !matchesProduct(ev.product_code)) || (ev.product_code && !matchesProduct(ev.product_code))) return;
    const hadFull = !!prev?.hasFull;
    this._devices.set(addr, { sample: mergeTelemetry(prev?.sample, ev), online: true, hasFull: ev.delta === true ? hadFull : true });
    if (ev.delta === true && !hadFull && Date.now() - this._resyncAt > 2000) { this._resyncAt = Date.now(); this._snap(); }
    if (!this._addr || !this._devices.has(this._addr)) this._addr = addr;
    const selEl = this.$('devSel'), addrs = [...this._devices.keys()], dk = addrs.join(',');
    selEl.hidden = addrs.length <= 1;
    if (addrs.length > 1) {
      if (dk !== this._devKey) { this._devKey = dk; selEl.innerHTML = addrs.map((a) => `<option value="${esc(a)}">Prime 160W · ${esc(a)}</option>`).join(''); }
      if (globalThis.document?.activeElement !== selEl) selEl.value = this._addr;
    }
    if (this._addr === addr) this._sync();
  }

  _switchTab(tab) {
    this._tab = tab === 'display' ? 'display' : 'ports';
    this.el.querySelectorAll('[data-tab]').forEach((b) => { const on = b.dataset.tab === this._tab; b.classList.toggle('on', on); b.setAttribute?.('aria-selected', String(on)); });
    this.el.querySelectorAll('[data-pane]').forEach((p) => p.classList.toggle('on', p.dataset.pane === this._tab));
    this.app?.ui?.refreshHints?.();
  }

  _note(msg, kind = '') { const e = this.$('note'); if (e) { e.textContent = msg || ''; e.className = 'nt' + (kind ? ` ${kind}` : ''); } }

  async _write(field, value) {
    if (!this._addr) return this._note('No Prime 160W connected.', 'err');
    this._note(`Sending ${field}…`);
    try { await sendSet(this.ws, this._addr, field, value, this._sample); this._note(`Sent ${field}`, 'ok'); }
    catch (e) { this._note(`${field}: ${e?.message || e}`, 'err'); this._sync(); }
  }

  _readCustom() {
    const w = (n) => Number(this.q(`[data-cwn="${n}"]`).value), m = Number(this._sample?.custom_mode_number);
    return { mode: m >= 1 && m <= 254 ? m : 1, auto_exit: this.$('customAuto').checked ? 1 : 0, c1_w: w(1), c2_w: w(2), c3_w: w(3) };
  }

  _updateCustom() {
    const v = this._readCustom(), tot = v.c1_w + v.c2_w + v.c3_w, prob = customProblem(v), el = this.$('customTot');
    el.textContent = `Total ${tot} W / 160 W${prob ? ` — ${prob}` : ''}`;
    el.className = prob ? 'err' : '';
    const btn = this.q('[data-act="applyCustom"]'); if (btn) btn.disabled = !!prob;
  }

  _sync() {
    const rec = this._devices.get(this._addr), s = rec?.sample || {}, ae = globalThis.document?.activeElement;
    const busy = (c) => ae === c || c?.hasAttribute?.('data-nav-editing');
    this._sample = s;
    this.$('pill').className = !rec ? 'pill' : rec.online ? 'pill on' : 'pill warn';
    this.t('pillTxt', !rec ? 'Waiting…' : rec.online ? 'Prime 160W Live' : 'Offline');
    this.t('devAddr', this._addr || '');
    this.t('totW', `${totalOutputWatts(s).toFixed(1)} W / 160 W`);
    for (const n of [1, 2, 3]) {
      const pwr = s[`c${n}_power`], ctl = s[`c${n}_control`], on = s[`c${n}_on`] ?? (ctl ? (ctl.on ? 1 : 0) : undefined), st = portState(pwr, on);
      this.$(`cd${n}`).dataset.st = st;
      const se = this.$(`st${n}`); se.textContent = st; se.className = 'bd' + (st === 'charging' ? ' chg' : '');
      this.t(`cbl${n}`, !ctl?.cable ? '—' : ctl.cable === 'none' ? 'no cable' : `${ctl.cable} cable`);
      const w = s[`c${n}_w`] ?? pwr?.watts;
      this.t(`w${n}`, w != null ? `${Number(w).toFixed(1)} W` : '— W');
      this.t(`va${n}`, pwr && (pwr.mv || pwr.ma) ? `${(pwr.mv / 1000).toFixed(2)} V · ${(pwr.ma / 1000).toFixed(2)} A` : '0.00 V · 0.00 A');
      const cb = this.q(`[data-pon="${n}"]`);
      if (on !== undefined) { cb.checked = !!Number(on); this.t(`on${n}`, cb.checked ? 'On' : 'Off'); }
      const rem = s[`c${n}_timer_remain_s`] ?? (ctl?.countdown_active ? ctl.countdown_remain_s : 0);
      this.t(`tr${n}`, rem ? `Off in ${formatTimer(rem)}` : 'Timer Off');
      const tv = s[`c${n}_timer_s`] ?? (ctl?.countdown_active ? ctl.countdown_s : 0), ts = this.q(`[data-ptmr="${n}"]`);
      if (TMR_VALS.includes(Number(tv)) && !busy(ts)) ts.value = String(Number(tv));
    }
    const mode = s.charging_protocol, ms = this.$('modeSel');
    if (mode != null && !busy(ms)) ms.value = String(mode);
    this.$('fixedRow').hidden = Number(mode) !== 1;
    this.$('customBox').hidden = Number(mode) !== 2;
    this.t('modeNote', mode == null ? '' : Number(mode) === 0 ? 'AI shares 160 W dynamically.' : Number(mode) === 1 ? 'Standard uses fixed allocation.' : `Custom profile #${s.custom_mode_number ?? 1}.`);
    if (s.custom_power && typeof s.custom_power === 'object' && !this._customDirty) {
      for (const n of [1, 2, 3]) { const w = s.custom_power[`c${n}_w`]; if (w != null) { const r = this.q(`[data-cwr="${n}"]`), num = this.q(`[data-cwn="${n}"]`); if (!busy(r)) r.value = String(w); if (!busy(num)) num.value = String(w); } }
      this.$('customAuto').checked = !!s.custom_power.auto_exit;
      this._updateCustom();
    }
    if (s.backlight_pct != null) { const bl = this.$('blSlider'); if (!busy(bl)) bl.value = String(s.backlight_pct); this.t('blVal', `${s.backlight_pct}%`); }
    this.el.querySelectorAll('[data-set]').forEach((c) => {
      const f = c.dataset.set;
      if (s[f] === undefined) return;
      if (c.dataset.b) { c.checked = !!Number(s[f]); this.t(`l_${f}`, c.checked ? 'On' : 'Off'); }
      else if (!busy(c)) c.value = String(s[f]);
    });
    const err = s.error_code;
    this.t('errCode', err == null ? '—' : Number(err) === 0 ? '0 (OK)' : `0x${Number(err).toString(16)}`);
    this.t('rawCnt', String(Object.keys(s).length));
    if (this.$('rawBox').open) this._renderRaw();
  }

  _renderRaw() {
    this.$('rawBody').innerHTML = Object.entries(this._sample).sort(([a], [b]) => a.localeCompare(b))
      .map(([k, v]) => `<tr><td>${esc(k)}</td><td>${esc(typeof v === 'object' && v !== null ? JSON.stringify(v) : v)}</td></tr>`).join('');
  }

  saveState() { return { tab: this._tab, addr: this._addr }; }
  restoreState(st) {
    if (!st || typeof st !== 'object') return;
    if (typeof st.tab === 'string') this._switchTab(st.tab);
    if (typeof st.addr === 'string' && st.addr) { this._addr = norm(st.addr); this._customDirty = false; if (this._devices.has(this._addr)) this._sync(); }
  }
  dispose() { this._disposed = true; for (const off of this._offs) { try { off(); } catch {} } this._offs = []; }
}

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('anker_a2687 register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'Prime 160W', short: 'Prime 160W', group: 'Anker' }, (el) => {
    const win = new Prime160Window(el, app, box.saved);
    box.win = win; box.saved = null;
    const off = app.ui?.registerHints?.(WIN_ID, () => [
      { keys: 'H/J/K/L', label: 'ports & controls' }, { keys: '←/→', label: 'tabs' },
      { keys: 'Space', label: win._tab === 'ports' ? 'toggle/open/adjust' : 'adjust/open' },
      { keys: '0-9', label: 'watts' }, { keys: 'Alt+HJKL', label: 'window' },
    ]);
    if (off) win._offs.push(off);
    return win;
  });
  return box;
}

export function unregister(app) {
  const b = instances.get(app);
  if (!b) return;
  instances.delete(app);
  try { b.win?.dispose?.(); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); }
}

export function saveState(app) { const b = instances.get(app); return b ? (b.win ? b.win.saveState() : b.saved) : undefined; }
export function restoreState(app, st) { const b = instances.get(app); if (b) { if (b.win) b.win.restoreState(st); else b.saved = st; } }
