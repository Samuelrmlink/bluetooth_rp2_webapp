// KM003C Lightweight PEX Window — zero external imports.
export const MIN_SHELL_API = 1, UI_VERSION = '1.0.0', WIN_ID = 'usb_meter_km003c';
const SID = 'um-km003c-st';
const DEF_CH = ['vbus', 'ibus', 'dp', 'dm', 'cc1', 'cc2'].map((id) => ({ id, scale: 1e-6 }));
const PD_K = ['msg', 'attach', 'detach', 'hard_reset', 'cable_reset', 'error', 'usb'];
const PD_C = ',GoodCRC,GotoMin,Accept,Reject,Ping,PS_RDY,Get_Src_Cap,Get_Snk_Cap,DR_Swap,PR_Swap,VCONN_Swap,Wait,Soft_Reset,,,Not_Supported,,Get_Status,,Get_PPS_Status'.split(',');
const PD_D = ',Source_Cap,Request,BIST,Sink_Cap,Battery_Status,Alert,,,EPR_Request,EPR_Mode,Source_Info,Revision,,,VDM'.split(',');
const PD_E = { 1: 'Src_Cap_Ext', 2: 'Status', 12: 'PPS_Status', 16: 'Ext_Ctrl', 17: 'EPR_Src_Cap' };
const QC_P = { qc2: [5, 9, 12, 20], qc3: [5, 9, 12], fcp: [5, 9, 12], afc: [5, 9, 12], scp: [5, 9, 10] };

let styleUsers = 0;
function acquireStyle() {
  if (++styleUsers > 1) return;
  const d = globalThis.document;
  if (!d || d.getElementById(SID)) return;
  const s = d.createElement('style');
  s.id = SID;
  s.textContent =
    '.k3{display:flex;flex-direction:column;height:100%;font-size:12px;background:var(--bg);color:var(--fg)}' +
    '.k3 header,.k3 nav,.k3 .r{display:flex;flex-wrap:wrap;align-items:center;gap:5px}' +
    '.k3 header,.k3 nav{padding:4px 6px;border-bottom:1px solid var(--border);background:var(--bg2,transparent)}' +
    '.k3 nav .on{border-color:#4fd07f;font-weight:600}.k3 main{flex:1;overflow:auto;padding:6px}' +
    '.k3 .p,.k3 .nt:empty{display:none}.k3 .p.on,.k3 section,.k3 .cd{display:grid;gap:5px}' +
    '.k3 .cds{display:grid;grid-template-columns:repeat(auto-fit,minmax(84px,1fr));gap:5px}' +
    '.k3 .cd,.k3 section,.k3 .bd{border:1px solid var(--border);border-radius:5px;padding:4px 6px;background:var(--bg2,transparent)}' +
    '.k3 .v{font:700 15px monospace}.k3 .sp{flex:1}.k3 .dm{font-size:10.5px;color:var(--dim)}.k3 .m,.k3 .bd{font-family:monospace}' +
    '.k3 .nt{padding:3px 6px;font-size:11px;border-bottom:1px solid var(--border)}.k3 .ok,.k3 .pri,.k3 .sf{color:#4fd07f}.k3 .er,.k3 .dn{color:#e06c75}.k3 .wn{color:#e5c07b}' +
    '.k3 .cw{height:150px;border:1px solid var(--border);border-radius:5px}.k3 canvas{width:100%;height:100%;display:block}' +
    '.k3 button,.k3 select,.k3 input{font:inherit;background:var(--bg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:2px 6px;cursor:pointer}' +
    '.k3 .pri,.k3 .sf{border-color:#4fd07f}.k3 .sf{font-weight:600}.k3 .dn{border-color:#e06c75}.k3 input[type=number]{width:50px}' +
    '.k3 .tw{max-height:200px;overflow:auto;border:1px solid var(--border)}.k3 table{width:100%;border-collapse:collapse;font:11px monospace}.k3 th,.k3 td{padding:2px 4px;border-bottom:1px solid var(--border);text-align:left}';
  d.head.appendChild(s);
}
const releaseStyle = () => { if (--styleUsers <= 0) { styleUsers = 0; globalThis.document?.getElementById(SID)?.remove(); } };
const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const normCh = (r) => r?.length ? r.map((c, i) => ({ id: String(c.id || `ch${i}`), scale: (+c.scale_num || 1) / (+c.scale_den || 1e6) })) : DEF_CH;

export function isKm003cMeter(m) {
  if (!m || typeof m !== 'object') return false;
  const d = String(m.driver ?? m.driver_name ?? '').toLowerCase();
  return d ? d === 'km003c' : (/km003c/i.test(String(m.model || '')) || (+m.vid === 0x5fc9 && +m.pid === 0x0063));
}
export function detectTransport(app) {
  const r = String(app?.ws?.transport || '').toLowerCase();
  return (r === 'ble' || r === 'serial') ? r : (app?.peerName || app?.ws?._node || r === 'peer_fwd' || r === 'peer') ? 'peer_fwd' : 'ws';
}
export function formatEngineering(v, u = '', dec = 3) {
  const n = Number(v), a = Math.abs(n);
  if (v == null || v === '' || !Number.isFinite(n)) return '—';
  if (u === 'A' && a > 0 && a < 1) return `${(n * 1e3).toFixed(Math.max(1, dec - 2))} mA`;
  if (u === 'W' && a > 0 && a < 1) return `${(n * 1e3).toFixed(1)} mW`;
  if (u === 'Wh' && a < 1) return `${(n * 1e3).toFixed(2)} mWh`;
  if (u === 'mAh' && a >= 1e3) return `${(n / 1e3).toFixed(3)} Ah`;
  if (u === 'B') return a >= 1048576 ? `${(n / 1048576).toFixed(2)} MB` : a >= 1024 ? `${(n / 1024).toFixed(1)} KB` : `${Math.round(n)} B`;
  return u ? `${n.toFixed(u === 'mAh' ? 1 : dec)} ${u}` : n.toFixed(dec);
}
export function decodeSampleBatch(msg, chs) {
  if (!msg || typeof msg !== 'object') return [];
  const nCh = Math.max(1, +(msg.n_ch ?? chs?.length ?? 6)), out = [], eN = +msg.energy_nwh || 0, cN = +msg.charge_nah || 0;
  const b64 = String(msg.b64 ?? msg.data_b64 ?? '').replace(/\s+/g, '');
  if (b64) {
    const b = typeof atob === 'function' ? Uint8Array.from(atob(b64), (c) => c.charCodeAt(0)) : new Uint8Array(Buffer.from(b64, 'base64'));
    const dv = new DataView(b.buffer, b.byteOffset, b.byteLength), v2 = +msg.fmt === 2, h = v2 ? 2 : 12;
    const st = Math.max(h + nCh * 4, +msg.stride || 0), s0 = (+msg.seq0 || 0) >>> 0;
    for (let i = 0, t = +msg.t0_us || 0, n = (b.length / st) | 0; i < n; i++) {
      const o = i * st, values = new Int32Array(nCh);
      const tUs = v2 ? (t += dv.getUint16(o, true)) : (dv.getUint32(o, true) + dv.getUint32(o + 4, true) * 4294967296);
      for (let c = 0; c < nCh; c++) values[c] = dv.getInt32(o + h + c * 4, true);
      out.push({ tUs, seq: v2 ? ((s0 + i) >>> 0) : dv.getUint32(o + 8, true), values, energyNwh: eN, chargeNah: cN });
    }
    return out;
  }
  for (const [i, r] of (msg.samples ?? msg.rows ?? []).entries()) {
    const values = new Int32Array(nCh), a = Array.isArray(r) ? r.slice(1) : r?.values;
    if (Array.isArray(a)) for (let c = 0; c < nCh; c++) values[c] = a[c] | 0;
    out.push({ tUs: +(Array.isArray(r) ? r[0] : (r?.ts_us ?? r?.t_us ?? r?.tUs)) || 0, seq: +(r?.seq ?? i) >>> 0, values, energyNwh: +(r?.energy_nwh ?? eN) || 0, chargeNah: +(r?.charge_nah ?? cN) || 0 });
  }
  return out;
}
export function decodePdPacket(raw) {
  if (!raw || typeof raw !== 'object') return null;
  const kind = typeof raw.kind === 'number' ? (PD_K[raw.kind] || 'event') : String(raw.kind || 'msg').toLowerCase();
  const hex = String(raw.data_hex ?? raw.hex ?? '').trim().toLowerCase(), cc = (+(raw.cc_pin ?? raw.cc) || 0) & 3, sn = (+raw.sop || 0) >>> 0;
  const res = { tUs: +(raw.ts_us ?? raw.t_us) || 0, devMs: +(raw.meter_ms ?? raw.dev_ms) || 0, kind, cc: cc ? `CC${cc}` : '—', dir: raw.tx ? 'TX' : 'RX', role: '—', msg: kind.toUpperCase(), summary: hex };
  if (kind !== 'msg' || hex.length < 4 || hex.length % 2) return res;
  const b = Uint8Array.from({ length: hex.length / 2 }, (_, i) => parseInt(hex.slice(i * 2, i * 2 + 2), 16) || 0);
  const h = b[0] | (b[1] << 8), tp = h & 31, ndo = (h >> 12) & 7, ext = (h >> 15) & 1;
  res.role = (sn === 0xc0 || sn === 0xa0 || (sn >= 1 && sn <= 4)) ? ((h >> 8) & 1 ? 'Cable' : 'Port') : `${(h >> 8) & 1 ? 'SRC' : 'SNK'}/${(h >> 5) & 1 ? 'DFP' : 'UFP'}`;
  res.msg = ext ? (PD_E[tp] || `Ext_${tp}`) : ndo ? (PD_D[tp] || `Data_${tp}`) : (PD_C[tp] || `Ctrl_${tp}`);
  if (ext || !ndo || b.length < 2 + ndo * 4) return { ...res, summary: ext ? `ext ${b.length - 2}B` : ndo ? 'short' : '' };
  const u = (i) => (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)) >>> 0;
  if (tp === 1 || tp === 4) res.summary = Array.from({ length: ndo }, (_, i) => { const v = u(2 + i * 4), k = v >>> 30; return !k ? `${(((v >> 10) & 0x3ff) * 0.05).toFixed(1)}V/${((v & 0x3ff) * 0.01).toFixed(2)}A` : k === 3 && !((v >> 28) & 3) ? `PPS ${(((v >> 8) & 255) * 0.1).toFixed(1)}-${(((v >> 17) & 255) * 0.1).toFixed(1)}V/${((v & 127) * 0.05).toFixed(1)}A` : `PDO${i + 1}`; }).join(', ');
  else if (tp === 2) { const r = u(2); res.summary = `PDO #${(r >>> 28) & 15}, ${(((r >> 10) & 0x3ff) * 0.01).toFixed(2)}A/${((r & 0x3ff) * 0.01).toFixed(2)}A`; }
  else res.summary = tp === 15 ? `SVID ${((u(2) >>> 16) & 0xffff).toString(16).padStart(4, '0')}` : `${ndo} DO`;
  return res;
}

const bt = (a, t, c = '', k = '') => `<button data-act=${a}${c ? ` class=${c}` : ''}${k ? ` data-k=${k}` : ''}>${t}</button>`;
const ni = (l, k, v, mn, mx, st = 1) => `<label>${l}<input type=number data-k=${k} value=${v} min=${mn} max=${mx} step=${st}></label>`;

function createWindow(el, app, sv) {
  const ws = app.ws, bus = app.bus, offs = [], host = { vbus_ctrl: false, vbus_on: false }, sd = { state: 'none' };
  let meters = new Map(), pdRows = [], dead = false, vis = false, sub = false, tmr = null, raf = 0, eNwh = 0, cNah = 0;
  let tab = ['live', 'pd', 'ctrl'].includes(sv?.tab) ? sv.tab : 'live', serial = typeof sv?.serial === 'string' ? sv.serial : '', paused = !!sv?.paused;
  let winSec = [30, 60, 300].includes(+sv?.winSec) ? +sv.winSec : 60, samples = Array.isArray(sv?.samples) ? sv.samples.slice(-240) : [], pt = samples.at(-1) || null;

  const $ = (k) => el.querySelector(`[data-k="${k}"]`), tx = (k, v) => { const e = $(k); if (e) e.textContent = v; };
  const note = (m, k = '') => { const e = $('nt'); if (e) { e.textContent = m || ''; e.className = k ? `nt ${k}` : 'nt'; } };
  const act = () => { const m = (serial && meters.get(serial)) || meters.values().next().value || null; if (m) serial = m.serial; return m; };
  const hit = (ev) => { const m = act(); return !!(m && ev && ((ev.serial && String(ev.serial) === m.serial) || (ev.dev_id != null && +ev.dev_id === +m.dev_id))); };
  const hv = (m) => typeof globalThis.confirm !== 'function' || globalThis.confirm(`HIGH VOLTAGE WARNING: ${m}\nDisconnect 5V-only loads first.`);
  const call = async (op, p, ok = '') => { try { const r = await ws.call(op, p); if (r?.error) throw new Error(r.message || r.error); if (ok) note(ok, 'ok'); return r; } catch (e) { note(`${op}: ${e?.message || e}`, 'er'); return null; } };
  const ctrl = (cmd, ex = {}, ok = '') => { const m = act(); return m ? call('usb_meter.control', { serial: m.serial, dev_id: m.dev_id, cmd, ...ex }, ok) : (note('No KM003C.', 'er'), null); };

  el.innerHTML =
    `<div class=k3><header><b data-k=pt>Waiting…</b><select data-k=ms hidden></select><span class="dm m" data-k=sn></span><span class=sp></span>${bt('ref', 'Refresh')}${bt('adv', 'Advanced Graph ↗', 'pri')}</header>` +
    `<nav><button data-tab=live>Live</button><button data-tab=pd>USB-PD (<span data-k=pc>0</span>)</button><button data-tab=ctrl>Controls / Trigger</button></nav>` +
    `<div class=nt data-k=nt></div><main><div class=p data-pane=live><div class=cds>${[['VBUS', 'vbus', '#f59e0b'], ['IBUS', 'ibus', '#38bdf8'], ['Power', 'power', '#4fd07f'], ['Energy', 'energy', ''], ['Charge', 'charge', '']].map(([l, k, c]) => `<div class=cd><span class=dm>${l}</span><span class=v${c ? ` style=color:${c}` : ''} data-k=${k}>—</span></div>`).join('')}</div>` +
    `<div class=r>${[['D+', 'dp'], ['D-', 'dm'], ['CC1', 'cc1'], ['CC2', 'cc2']].map(([l, k]) => `<span class=bd>${l} <b data-k=${k}>—</b></span>`).join('')}<span class=sp></span><span class="dm m" data-k=ri></span></div>` +
    `<section><div class=r><label>Rate <select data-k=rs><option value=2>2</option><option value=10>10</option><option value=50>50</option><option value=1000>1000</option></select></label>${bt('st', 'Stop', '', 'sb')}${bt('rw', 'Reset Wh/mAh')}<span class=sp></span><button data-act=vb data-k=vb hidden>VBUS</button>${bt('sd', '● SD Log', '', 'sd')}</div><div class="dm m" data-k=ss>SD: idle</div></section>` +
    `<section><div class=r><span class=dm><b style=color:#f59e0b>VBUS</b> <b style=color:#38bdf8>IBUS</b> <b style=color:#4fd07f>W</b></span><span class=sp></span><select data-k=ws><option value=30>30s</option><option value=60>60s</option><option value=300>5m</option></select>${bt('ps', 'Pause', '', 'pb')}${bt('cc', 'Clear')}</div><div class=cw><canvas data-k=cv></canvas></div></section></div>` +
    `<div class=p data-pane=pd><section><div class=r><label><input type=checkbox data-k=pd> PD Sniffer</label><span class=sp></span><span class=dm data-k=pm>0</span>${bt('cp', 'Clear')}</div><div class=tw><table><thead><tr><th>Time</th><th>CC</th><th>Role</th><th>Msg</th><th>Summary</th></tr></thead><tbody data-k=pb2></tbody></table></div></section></div>` +
    `<div class=p data-pane=ctrl><div class=wn>⚠ Disconnect 5V-only loads before triggering high voltage.</div>` +
    `<section><div class=r><b>PD Fixed / PPS</b><span class=sp></span>${bt('rel', 'Release Trigger (Safe 5V)', 'sf')}</div><div class=r>${[5, 9, 12, 15, 20].map((v, i) => `<button data-pdv=${v * 1e3} data-pdo=${i + 1}>${v}V</button>`).join('')}${bt('pq', 'Query Caps')}</div><div class=r>${ni('PDO#', 'pi', 1, 1, 11)}${ni('mV', 'pv', 5000, 3300, 48000, 20)}${ni('mA', 'pa', 3000, 100, 5000, 50)}${bt('pr', 'Trigger…', 'wn')}</div></section>` +
    `<section><b>QC Trigger</b><div class=r><select data-k=qp>${Object.keys(QC_P).map((id) => `<option value=${id}>${id.toUpperCase()}</option>`).join('')}</select><span class=r data-k=qb></span>${bt('qa', 'Auto…', 'wn')}</div></section>` +
    `<section><b>Device Info</b><div class="dm m" data-k=di>No KM003C.</div><div class=r>${bt('ur', 'USB Reset')}${bt('rb', 'Reboot…', 'dn')}</div></section></div></main></div>`;

  const renderQc = () => { const b = $('qb'); if (b) b.innerHTML = (QC_P[$('qp')?.value] || QC_P.qc2).map((v) => `<button data-qcv=${v * 1e3}>${v}V</button>`).join(''); };
  const setTab = (t) => { tab = ['live', 'pd', 'ctrl'].includes(t) ? t : 'live'; el.querySelectorAll('[data-tab]').forEach((b) => b.classList.toggle('on', b.dataset.tab === tab)); el.querySelectorAll('[data-pane]').forEach((p) => p.classList.toggle('on', p.dataset.pane === tab)); if (tab === 'live') sched(); };
  const renderPd = () => { tx('pc', String(pdRows.length)); tx('pm', `${pdRows.length} ev`); const b = $('pb2'); if (b) b.innerHTML = pdRows.slice(-120).reverse().map((r) => `<tr><td>${esc((r.devMs ? r.devMs / 1e3 : r.tUs / 1e6).toFixed(3))}s</td><td>${esc(r.cc)} ${esc(r.dir)}</td><td>${esc(r.role)}</td><td>${esc(r.msg)}</td><td>${esc(r.summary)}</td></tr>`).join(''); };
  const syncRead = () => {
    tx('vbus', pt ? formatEngineering(pt.v, 'V', 4) : '—'); tx('ibus', pt ? formatEngineering(pt.i, 'A', 4) : '—');
    tx('power', pt ? formatEngineering(pt.p, 'W', 3) : '—'); tx('energy', formatEngineering(eNwh / 1e9, 'Wh', 3)); tx('charge', formatEngineering(cNah / 1e6, 'mAh', 1));
    for (const k of ['dp', 'dm', 'cc1', 'cc2']) tx(k, pt?.[k] != null ? `${pt[k].toFixed(3)}V` : '—');
  };
  const draw = () => {
    const cv = $('cv'), c = cv?.getContext?.('2d'); if (!c) return;
    const dpr = Math.max(1, +globalThis.devicePixelRatio || 1), w = Math.max(200, cv.clientWidth | 0 || 360), h = Math.max(110, cv.clientHeight | 0 || 150);
    if (cv.width !== w * dpr || cv.height !== h * dpr) { cv.width = w * dpr; cv.height = h * dpr; }
    c.setTransform(dpr, 0, 0, dpr, 0, 0); c.clearRect(0, 0, w, h);
    const L = 34, R = 34, T = 10, B = 15, pw = w - L - R, ph = h - T - B;
    c.strokeStyle = 'rgba(148,163,184,.18)'; c.lineWidth = 1;
    for (let g = 0; g <= 4; g++) { const y = T + ph * g / 4; c.beginPath(); c.moveTo(L, y); c.lineTo(w - R, y); c.stroke(); }
    if (samples.length < 2) return;
    const t1 = samples.at(-1).t, t0 = t1 - winSec, vp = samples.filter((p) => p.t >= t0); if (vp.length < 2) return;
    const sp = (k, fl) => { let lo = 1e9, hi = -1e9; for (const p of vp) { if (p[k] < lo) lo = p[k]; if (p[k] > hi) hi = p[k]; } const d = Math.max(fl, (hi - lo) * 0.15); return [Math.max(0, lo - d), hi + d]; };
    const [v0, v1] = sp('v', 0.5), [i0, i1] = sp('i', 0.1), [w0, w1] = sp('p', 0.5);
    for (const [k, lo, hi, col] of [['p', w0, w1, '#4fd07f'], ['i', i0, i1, '#38bdf8'], ['v', v0, v1, '#f59e0b']]) {
      c.strokeStyle = col; c.lineWidth = 1.5; c.beginPath();
      vp.forEach((p, i) => { const x = L + (p.t - t0) / winSec * pw, y = T + ph - (p[k] - lo) / Math.max(1e-6, hi - lo) * ph; i ? c.lineTo(x, y) : c.moveTo(x, y); });
      c.stroke();
    }
    c.font = '10px monospace'; c.fillStyle = '#f59e0b'; c.fillText(`${v1.toFixed(1)}V`, 2, T + 9); c.fillText(`${v0.toFixed(1)}V`, 2, T + ph);
    c.fillStyle = '#38bdf8'; c.fillText(`${i1.toFixed(2)}A`, w - R + 2, T + 9); c.fillText(`${i0.toFixed(2)}A`, w - R + 2, T + ph);
    c.fillStyle = '#94a3b8'; c.fillText(`-${winSec}s`, L, h - 3); c.fillText('now', w - R - 20, h - 3);
  };
  const sched = () => { if (!raf && !dead) { if (typeof globalThis.requestAnimationFrame === 'function') raf = globalThis.requestAnimationFrame(() => { raf = 0; draw(); }); else draw(); } };
  const ingest = (tUs, vals, chs, push = true) => {
    const g = (id, idx) => { const i = chs.findIndex((c) => c.id === id), ci = i >= 0 ? i : idx; return ci >= 0 && ci < vals.length ? vals[ci] * (chs[ci]?.scale ?? 1e-6) : null; };
    const v = g('vbus', 0) ?? 0, i = g('ibus', 1) ?? 0;
    pt = { t: tUs / 1e6, v, i, p: v * i, dp: g('dp', 2), dm: g('dm', 3), cc1: g('cc1', 4), cc2: g('cc2', 5) };
    if (push && !paused) { samples.push(pt); if (samples.length > 3600) samples.splice(0, samples.length - 3600); }
  };
  const sync = () => {
    const m = act(), sel = $('ms'), ks = [...meters.keys()];
    if (sel) { sel.hidden = ks.length <= 1; if (ks.length > 1) { sel.innerHTML = ks.map((k) => `<option value="${esc(k)}">${esc(meters.get(k).model || 'KM003C')} · ${esc(k)}</option>`).join(''); sel.value = serial; } }
    tx('pt', !m ? 'Waiting…' : m.is_bootloader ? 'Bootloader' : `${m.model || 'KM003C'} ${m.streaming ? '● Live' : '○ Idle'}`);
    tx('sn', m ? m.serial : ''); tx('sb', m?.streaming ? 'Stop' : 'Start');
    const rs = $('rs'); if (rs && m) { const rt = m.rates?.length ? m.rates : [2, 10, 50, 1000]; rs.innerHTML = rt.map((r) => `<option value=${r}>${r} SPS</option>`).join(''); rs.value = String(m.sps || rt[1] || rt[0]); }
    if ($('pd') && m) $('pd').checked = !!m.pd_on;
    const vb = $('vb'); if (vb) { vb.hidden = !host.vbus_ctrl; vb.textContent = `VBUS: ${host.vbus_on ? 'ON' : 'OFF'}`; vb.className = host.vbus_on ? 'pri' : 'wn'; }
    const rec = m?.rec_state === 'recording', sb = $('sd'); if (sb) { sb.textContent = rec ? '■ Stop SD' : '● SD Log'; sb.className = rec ? 'dn' : ''; }
    tx('ss', m?.log_session_id ? `SD (${sd.state || 'ok'}): ${m.rec_state} · ${m.log_session_id} · ${m.log_samples || 0} pts · ${formatEngineering(m.log_bytes || 0, 'B')}` : `SD (${sd.state || 'none'}): ${m?.rec_state || 'idle'}`);
    tx('ri', m ? `${m.sps || 0} SPS · ${detectTransport(app)}` : '');
    tx('di', m ? `${m.model || 'KM003C'} · SN ${m.serial} · FW ${m.fw_ver || '—'} · HW ${m.hw_ver || '—'} · Handle ${m.usb_handle ?? '—'}` : 'No KM003C.');
    syncRead(); sched();
  };
  const refresh = async () => {
    if (dead || !ws?.call) return;
    try {
      const st = await ws.call('usb_meter.status', {}); if (dead || !st || typeof st !== 'object') return;
      Object.assign(host, st.host); Object.assign(sd, st.sd);
      meters = new Map((st.meters || []).filter(isKm003cMeter).map((r) => { const s = String(r.serial || `km003c_${r.dev_id ?? 0}`); return [s, { ...r, serial: s, _ch: normCh(r.channels) }]; }));
      const m = act();
      if (m) { eNwh = +(m.energy_nwh ?? eNwh) || 0; cNah = +(m.charge_nah ?? cNah) || 0; if (Array.isArray(m.latest?.values)) ingest(+m.latest.ts_us || Date.now() * 1e3, m.latest.values, m._ch, false); }
      sync();
    } catch (e) { if (!dead) note(`Status: ${e?.message || e}`, 'er'); }
  };
  const tok = {};
  const renew = () => {
    if (dead || !ws?.call) return;
    sub = true;
    (ws.__umSubs ||= new Set()).add(tok);
    const tr = detectTransport(app), m = act();
    ws.call('usb_meter.subscribe', { serial: m?.serial || '*', max_sps: tr === 'ble' ? 5 : (tr === 'peer_fwd' || tr === 'serial') ? 10 : Math.min(50, +m?.sps || 50), batch_hz: tr === 'ble' ? 2 : (tr === 'peer_fwd' || tr === 'serial') ? 8 : 15, pd: true, ttl_ms: 30000 })?.catch?.(() => {});
  };
  const release = () => {
    if (tmr) { clearInterval(tmr); tmr = null; }
    if (sub) {
      sub = false;
      ws?.__umSubs?.delete(tok);
      if (!ws?.__umSubs?.size) ws?.call?.('usb_meter.subscribe', { ttl_ms: 0 })?.catch?.(() => {});
    }
  };
  const trigPd = (pdoIdx, mv, ma) => hv(`Request PD PDO #${pdoIdx} (${(mv / 1e3).toFixed(2)}V / ${(ma / 1e3).toFixed(2)}A)?`) && ctrl('pdtest', { action: 'request', pdo_idx: pdoIdx, mv, ma }, `PD ${(mv / 1e3).toFixed(2)}V`);
  const trigQc = (proto, mv) => (mv <= 5200 || hv(`Trigger ${proto.toUpperCase()} ${(mv / 1e3).toFixed(2)}V?`)) && ctrl('qctest', { action: 'select', op: 'SELECT', proto, mv, value: mv }, `${proto.toUpperCase()} ${(mv / 1e3).toFixed(2)}V`);

  const acts = {
    adv: () => app?.show?.('usb_meter_adv'), ref: refresh,
    ps: () => { paused = !paused; tx('pb', paused ? 'Resume' : 'Pause'); draw(); }, cc: () => { samples = []; draw(); }, cp: () => { pdRows = []; renderPd(); },
    st: async () => { const m = act(); if (!m) return note('No KM003C.', 'er'); const cmd = m.streaming ? 'stop' : 'start'; if (await ctrl(cmd, cmd === 'start' ? { sps: +$('rs')?.value || m.sps || 10 } : {}, `Stream ${cmd}`)) { m.streaming = cmd === 'start'; sync(); } },
    rw: () => ctrl('energy_reset', {}, 'Counters reset.'),
    vb: async () => { const n = !host.vbus_on, r = await call('usb_meter.vbus', { on: n }); if (r) { host.vbus_on = r.vbus_on != null ? !!r.vbus_on : n; note(`VBUS ${host.vbus_on ? 'ON' : 'OFF'}`, 'ok'); sync(); } },
    sd: async () => { const m = act(); if (!m) return note('No KM003C.', 'er'); const a = m.rec_state === 'recording' ? 'stop' : 'start', r = await call('usb_meter.log_control', { serial: m.serial, dev_id: m.dev_id, action: a }); if (r) { m.rec_state = r.rec_state || (a === 'start' ? 'recording' : 'stopped'); m.log_session_id = r.session_id || m.log_session_id; if (r.samples != null) m.log_samples = r.samples; if (r.bytes_written != null) m.log_bytes = r.bytes_written; note(`SD ${m.rec_state}`, 'ok'); sync(); } },
    rel: async () => { await ctrl('pdtest', { action: 'mode', op: 'MODE', mode: 'idle' }); await ctrl('qctest', { action: 'exit', op: 'EXIT' }, 'Released (5V)'); },
    pq: () => ctrl('pdtest', { action: 'query', op: 'QUERY' }, 'Queried caps'),
    pr: () => trigPd(+$('pi')?.value || 1, +$('pv')?.value || 5000, +$('pa')?.value || 3000),
    qa: () => hv('Run QC Auto-Detect?') && ctrl('qctest', { action: 'auto', op: 'AUTO' }, 'QC Auto'),
    ur: () => { const m = act(); if (m) call('usb_meter.reset', { serial: m.serial, handle: m.usb_handle || 0 }, 'USB reset.'); },
    rb: () => (typeof globalThis.confirm !== 'function' || globalThis.confirm('Reboot KM003C?')) && ctrl('reboot', {}, 'Reboot sent.'),
  };
  el.addEventListener('click', (e) => { const d = (e.target?.closest?.('button') || e.target)?.dataset; if (!d) return; if (d.tab) setTab(d.tab); else if (d.pdv) trigPd(+d.pdo || 1, +d.pdv, 3000); else if (d.qcv) trigQc($('qp')?.value || 'qc2', +d.qcv); else acts[d.act]?.(); });
  el.addEventListener('change', async (e) => {
    const t = e.target, k = t?.dataset?.k;
    if (k === 'ms') { serial = t.value; samples = []; pdRows = []; sync(); if (vis) renew(); }
    else if (k === 'rs') { const sps = +t.value; if (sps && await ctrl('rate', { sps }, `Rate ${sps}`)) { const m = act(); if (m) m.sps = sps; sync(); if (vis) renew(); } }
    else if (k === 'ws') { winSec = +t.value || 60; draw(); }
    else if (k === 'pd') ctrl('pd', { enable: t.checked ? 1 : 0 }, `PD ${t.checked ? 'on' : 'off'}`);
    else if (k === 'qp') renderQc();
  });
  const onSamp = (ev) => {
    if (dead || !hit(ev)) return;
    const m = act(), rows = decodeSampleBatch(ev, m._ch); if (!rows.length) return;
    if (ev.energy_nwh != null) eNwh = +ev.energy_nwh || 0;
    if (ev.charge_nah != null) cNah = +ev.charge_nah || 0;
    for (const r of rows) ingest(r.tUs, r.values, m._ch, true);
    syncRead(); sched();
  };
  for (const [ev, fn] of Object.entries({
    'usb_meter.adc': onSamp, 'usb_meter.samples': onSamp, 'usb_meter.roster': refresh, 'usb_meter.attached': refresh, 'usb_meter.detached': refresh,
    'usb_meter.readout': (ev) => { if (dead || !hit(ev)) return; const m = act(); if (ev.streaming != null) m.streaming = !!ev.streaming; if (ev.sps != null) m.sps = +ev.sps || m.sps; if (ev.pd_on != null) m.pd_on = !!ev.pd_on; if (ev.energy_nwh != null) eNwh = +ev.energy_nwh || 0; if (ev.charge_nah != null) cNah = +ev.charge_nah || 0; if (Array.isArray(ev.values)) ingest(+ev.ts_us || Date.now() * 1e3, ev.values, m._ch, !sub); syncRead(); },
    'usb_meter.pd': (ev) => { if (dead || !hit(ev)) return; for (const r of Array.isArray(ev.events) ? ev.events : [ev]) { const d = decodePdPacket(r); if (d) pdRows.push(d); } if (pdRows.length > 250) pdRows.splice(0, pdRows.length - 250); renderPd(); },
    'usb_meter.warn': (e) => e?.message && note(e.message, 'er'), 'usb_meter.ctrl_result': (e) => e?.message && note(e.message, e.ok === false ? 'er' : 'ok'),
    _open: () => { refresh(); if (vis) renew(); },
  })) { const off = ws?.on?.(ev, fn) || bus?.on?.(ev, fn); if (typeof off === 'function') offs.push(off); }

  if ($('ws')) $('ws').value = String(winSec);
  renderQc(); tx('pb', paused ? 'Resume' : 'Pause'); setTab(tab); refresh();
  return {
    onShow() { if (dead) return; vis = true; refresh(); renew(); if (!tmr) tmr = setInterval(() => { if (!dead && vis) renew(); }, 15000); sched(); },
    onHide() { vis = false; release(); }, onResize: sched,
    saveState: () => ({ tab, serial, paused, winSec, samples: samples.slice(-240) }),
    restoreState(st) {
      if (!st || typeof st !== 'object') return;
      if (typeof st.tab === 'string') setTab(st.tab);
      if (typeof st.serial === 'string') serial = st.serial;
      if (typeof st.paused === 'boolean') { paused = st.paused; tx('pb', paused ? 'Resume' : 'Pause'); }
      if ([30, 60, 300].includes(+st.winSec)) { winSec = +st.winSec; if ($('ws')) $('ws').value = String(winSec); }
      if (Array.isArray(st.samples)) { samples = st.samples.slice(-240); pt = samples.at(-1) || pt; }
      sync();
    },
    dispose() { dead = true; vis = false; if (raf && typeof globalThis.cancelAnimationFrame === 'function') globalThis.cancelAnimationFrame(raf); raf = 0; release(); for (const off of offs) { try { off(); } catch {} } offs.length = 0; },
  };
}

const instances = new WeakMap();
export function register(app, savedState) {
  if (!app) throw new Error('usb_meter_km003c register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'KM003C', short: 'KM003C', group: 'USB Meters' }, (el) => { const w = createWindow(el, app, box.saved); box.win = w; box.saved = null; return w; });
  return box;
}
export function unregister(app) { const b = instances.get(app); if (!b) return; instances.delete(app); try { b.win?.dispose?.(); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); } }
export function saveState(app) { const b = instances.get(app); return b ? (b.win ? b.win.saveState() : b.saved) : undefined; }
export function restoreState(app, st) { const b = instances.get(app); if (b) { if (b.win) b.win.restoreState(st); else b.saved = st; } }
