// KM001 Lightweight PEX Window — zero external imports.
export const MIN_SHELL_API = 1, UI_VERSION = '1.0.0', WIN_ID = 'usb_meter_km001';
const SID = 'um-km001-st', SPEEDS = ['Low', 'Medium', 'High', 'Extreme'];
const DEF_CH = [{ id: 'vbus', scale: 1e-6 }, { id: 'ibus', scale: 1e-6 }, { id: 'dp', scale: 1e-3 }, { id: 'dm', scale: 1e-3 }, { id: 'temp', scale: 1e-1 }];

let styleUsers = 0;
function acquireStyle() {
  if (++styleUsers > 1) return;
  const d = globalThis.document;
  if (!d || d.getElementById(SID)) return;
  const s = d.createElement('style');
  s.id = SID;
  s.textContent =
    '.k1{display:flex;flex-direction:column;height:100%;font-size:12px;background:var(--bg);color:var(--fg)}' +
    '.k1 header,.k1 .r{display:flex;flex-wrap:wrap;align-items:center;gap:5px}.k1 header{padding:4px 6px;border-bottom:1px solid var(--border);background:var(--bg2,transparent)}' +
    '.k1 main{flex:1;overflow:auto;padding:6px;display:grid;gap:6px;align-content:start}.k1 .cds{display:grid;grid-template-columns:repeat(auto-fit,minmax(82px,1fr));gap:5px}' +
    '.k1 .cd,.k1 section,.k1 .bd{border:1px solid var(--border);border-radius:5px;padding:4px 6px;background:var(--bg2,transparent)}' +
    '.k1 .cd,.k1 section{display:grid;gap:4px}.k1 .v{font:700 15px monospace}.k1 .sp{flex:1}.k1 .dm{font-size:10.5px;color:var(--dim)}.k1 .m,.k1 .bd{font-family:monospace}' +
    '.k1 .nt{padding:3px 6px;font-size:11px;border-bottom:1px solid var(--border)}.k1 .nt:empty{display:none}.k1 .ok,.k1 .pri{color:#4fd07f}.k1 .er,.k1 .dn{color:#e06c75}.k1 .wn{color:#e5c07b}' +
    '.k1 .cw{height:140px;border:1px solid var(--border);border-radius:5px}.k1 canvas{width:100%;height:100%;display:block}' +
    '.k1 button,.k1 select,.k1 input{font:inherit;background:var(--bg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:2px 6px;cursor:pointer}' +
    '.k1 .pri{border-color:#4fd07f}.k1 .dn{border-color:#e06c75}.k1 input[type=number]{width:46px}' +
    '.k1 table{width:100%;border-collapse:collapse;font:11px monospace}.k1 th,.k1 td{padding:2px 4px;border-bottom:1px solid var(--border);text-align:left}.k1 tr.sel{background:rgba(79,208,127,.14)}';
  d.head.appendChild(s);
}
const releaseStyle = () => { if (--styleUsers <= 0) { styleUsers = 0; globalThis.document?.getElementById(SID)?.remove(); } };
const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const normCh = (r) => r?.length ? r.map((c, i) => ({ id: String(c.id || `ch${i}`), scale: (+c.scale_num || 1) / (+c.scale_den || 1e6) })) : DEF_CH;

export function isKm001Meter(m) {
  if (!m || typeof m !== 'object') return false;
  const d = String(m.driver ?? m.driver_name ?? '').toLowerCase();
  if (d) return d === 'km001';
  const v = +m.vid, p = +m.pid;
  return /km001/i.test(String(m.model || '')) || ((v === 0x0483 || v === 0x0416) && (p === 0x5750 || p === 0x5f50));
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
  const nCh = Math.max(1, +(msg.n_ch ?? chs?.length ?? 5)), out = [], eN = +msg.energy_nwh || 0, cN = +msg.charge_nah || 0;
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

const bt = (a, t, c = '', k = '') => `<button data-act=${a}${c ? ` class=${c}` : ''}${k ? ` data-k=${k}` : ''}>${t}</button>`;
const ni = (l, k, v, mn, mx, st = 1) => `<label>${l}<input type=number data-k=${k} value=${v} min=${mn} max=${mx} step=${st}></label>`;

function createWindow(el, app, sv) {
  const ws = app.ws, bus = app.bus, offs = [], host = { vbus_ctrl: false, vbus_on: false }, sd = { state: 'none' };
  let meters = new Map(), rec = null, dead = false, vis = false, sub = false, tmr = null, raf = 0, eNwh = 0, cNah = 0;
  let serial = typeof sv?.serial === 'string' ? sv.serial : '', paused = !!sv?.paused;
  let winSec = [30, 60, 300].includes(+sv?.winSec) ? +sv.winSec : 60, grp = Math.max(0, Math.min(4, +sv?.recGroup || 0));
  let samples = Array.isArray(sv?.samples) ? sv.samples.slice(-240) : [], pt = samples.at(-1) || null;

  const $ = (k) => el.querySelector(`[data-k="${k}"]`), tx = (k, v) => { const e = $(k); if (e) e.textContent = v; };
  const note = (m, k = '') => { const e = $('nt'); if (e) { e.textContent = m || ''; e.className = k ? `nt ${k}` : 'nt'; } };
  const act = () => { const m = (serial && meters.get(serial)) || meters.values().next().value || null; if (m) serial = m.serial; return m; };
  const hit = (ev) => { const m = act(); return !!(m && ev && ((ev.serial && String(ev.serial) === m.serial) || (ev.dev_id != null && +ev.dev_id === +m.dev_id))); };
  const call = async (op, p, ok = '') => { try { const r = await ws.call(op, p); if (r?.error) throw new Error(r.message || r.error); if (ok) note(ok, 'ok'); return r; } catch (e) { note(`${op}: ${e?.message || e}`, 'er'); return null; } };
  const ctrl = (cmd, ex = {}, ok = '') => { const m = act(); return m ? call('usb_meter.control', { serial: m.serial, dev_id: m.dev_id, cmd, ...ex }, ok) : (note('No KM001.', 'er'), null); };

  el.innerHTML =
    `<div class=k1><header><b data-k=pt>Waiting…</b><select data-k=ms hidden></select><span class="dm m" data-k=sn></span><span class=sp></span>${bt('ref', 'Refresh')}${bt('adv', 'Advanced Graph ↗', 'pri')}</header>` +
    `<div class=nt data-k=nt></div><main><div class=cds>${[['VBUS', 'vbus', '#f59e0b'], ['IBUS', 'ibus', '#38bdf8'], ['Power', 'power', '#4fd07f'], ['Energy', 'energy', ''], ['Charge', 'charge', '']].map(([l, k, c]) => `<div class=cd><span class=dm>${l}</span><span class=v${c ? ` style=color:${c}` : ''} data-k=${k}>—</span></div>`).join('')}</div>` +
    `<div class=r>${[['D+', 'dp'], ['D-', 'dm'], ['Temp', 'temp']].map(([l, k]) => `<span class=bd>${l} <b data-k=${k}>—</b></span>`).join('')}<span class=sp></span><span class="dm m" data-k=ri></span></div>` +
    `<section><div class=r>${bt('st', 'Stop', '', 'sb')}${bt('rw', 'Reset Wh/mAh')}${bt('ur', 'USB Reset')}<span class=sp></span><button data-act=vb data-k=vb hidden>VBUS</button>${bt('sd', '● SD Log', '', 'sd')}</div><div class="dm m" data-k=ss>SD: idle</div></section>` +
    `<section><div class=r><span class=dm><b style=color:#f59e0b>VBUS</b> <b style=color:#38bdf8>IBUS</b> <b style=color:#4fd07f>W</b></span><span class=sp></span><select data-k=ws><option value=30>30s</option><option value=60>60s</option><option value=300>5m</option></select>${bt('ps', 'Pause', '', 'pb')}${bt('cc', 'Clear')}</div><div class=cw><canvas data-k=cv></canvas></div></section>` +
    `<section><div class=r><b>5-Ch Recorder</b><span class=sp></span>${bt('rp', 'Read')}${bt('rf', 'Refresh')}</div><div class="dm m" data-k=rm>Read to fetch counters.</div>` +
    `<table><thead><tr><th>Ch</th><th>Pts</th><th>mAh</th><th>mWh</th><th>State</th></tr></thead><tbody data-k=rb></tbody></table>` +
    `<div class=r>${bt('r1', 'Start', 'pri')}${bt('r0', 'Stop')}${bt('rc', 'Erase…', 'wn')}${bt('ra', 'Erase All…', 'dn')}</div>` +
    `<div class=r><select data-k=sp>${SPEEDS.map((s, i) => `<option value=${i}>${s}</option>`).join('')}</select>${ni('Int', 'ri2', 3.6, 0.5, 72, 0.5)}${ni('On', 'ro', 0, 0, 5000, 10)}${ni('Off', 'rx', 0, 0, 5000, 10)}${ni('Min', 'rm2', 0, 0, 600, 10)}${bt('rg', 'Apply')}</div></section></main></div>`;

  const syncRead = () => {
    tx('vbus', pt ? formatEngineering(pt.v, 'V', 4) : '—'); tx('ibus', pt ? formatEngineering(pt.i, 'A', 4) : '—');
    tx('power', pt ? formatEngineering(pt.p, 'W', 3) : '—'); tx('energy', formatEngineering(eNwh / 1e9, 'Wh', 3)); tx('charge', formatEngineering(cNah / 1e6, 'mAh', 1));
    tx('dp', pt?.dp != null ? `${pt.dp.toFixed(3)}V` : '—'); tx('dm', pt?.dm != null ? `${pt.dm.toFixed(3)}V` : '—'); tx('temp', pt?.temp != null ? `${pt.temp.toFixed(1)} °C` : '—');
  };
  const renderRec = () => {
    const a = rec?.active_group ?? grp;
    if (rec) { tx('rm', `Ch ${a + 1} · ${rec.recording ? 'REC' : 'idle'} · ${SPEEDS[+rec.speed] || rec.speed || '?'} · ${rec.points ?? 0} pts`); if ($('sp') && Number.isFinite(+rec.speed)) $('sp').value = String(+rec.speed); }
    const gs = rec?.groups?.length ? rec.groups : Array.from({ length: 5 }, (_, i) => ({ group: i, points: i === a ? (rec?.points ?? 0) : 0, mah: i === a && rec?.charge_uah != null ? rec.charge_uah / 1e3 : 0, mwh: i === a && rec?.energy_uwh != null ? rec.energy_uwh / 1e3 : 0, active: !!(rec?.recording && i === a) }));
    const b = $('rb'); if (b) b.innerHTML = gs.map((g, i) => { const gr = g.group ?? i; return `<tr data-grp=${gr}${gr === grp ? ' class=sel' : ''}><td>Ch ${gr + 1}</td><td>${g.points ?? 0}</td><td>${(+g.mah || 0).toFixed(1)}</td><td>${(+g.mwh || 0).toFixed(1)}</td><td>${g.active ? 'REC' : gr === grp ? 'sel' : 'idle'}</td></tr>`; }).join('');
  };
  const draw = () => {
    const cv = $('cv'), c = cv?.getContext?.('2d'); if (!c) return;
    const dpr = Math.max(1, +globalThis.devicePixelRatio || 1), w = Math.max(200, cv.clientWidth | 0 || 360), h = Math.max(100, cv.clientHeight | 0 || 140);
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
    pt = { t: tUs / 1e6, v, i, p: v * i, dp: g('dp', 2), dm: g('dm', 3), temp: g('temp', 4) };
    if (push && !paused) { samples.push(pt); if (samples.length > 3600) samples.splice(0, samples.length - 3600); }
  };
  const sync = () => {
    const m = act(), sel = $('ms'), ks = [...meters.keys()];
    if (sel) {
      sel.hidden = ks.length <= 1;
      if (ks.length > 1 && !(typeof document !== 'undefined' && document.activeElement === sel)) {
        const key = ks.map((k) => `${k}\0${meters.get(k).model || 'KM001'}`).join('\n');
        if (sel._sk !== key) { sel._sk = key; sel.innerHTML = ks.map((k) => `<option value="${esc(k)}">${esc(meters.get(k).model || 'KM001')} · ${esc(k)}</option>`).join(''); }
        if (sel.value !== serial) sel.value = serial;
      }
    }
    tx('pt', !m ? 'Waiting…' : m.is_bootloader ? 'Bootloader' : `${m.model || 'KM001'} ${m.streaming ? '● Live' : '○ Idle'}`);
    tx('sn', m ? m.serial : ''); tx('sb', m?.streaming ? 'Stop' : 'Start');
    const vb = $('vb'); if (vb) { vb.hidden = !host.vbus_ctrl; vb.textContent = `VBUS: ${host.vbus_on ? 'ON' : 'OFF'}`; vb.className = host.vbus_on ? 'pri' : 'wn'; }
    const isR = m?.rec_state === 'recording', sb = $('sd'); if (sb) { sb.textContent = isR ? '■ Stop SD' : '● SD Log'; sb.className = isR ? 'dn' : ''; }
    tx('ss', m?.log_session_id ? `SD (${sd.state || 'ok'}): ${m.rec_state} · ${m.log_session_id} · ${m.log_samples || 0} pts · ${formatEngineering(m.log_bytes || 0, 'B')}` : `SD (${sd.state || 'none'}): ${m?.rec_state || 'idle'}`);
    tx('ri', m ? `${m.sps || 10} SPS · ${detectTransport(app)}` : '');
    syncRead(); renderRec(); sched();
  };
  const refresh = async () => {
    if (dead || !ws?.call) return;
    try {
      const st = await ws.call('usb_meter.status', {}); if (dead || !st || typeof st !== 'object') return;
      Object.assign(host, st.host); Object.assign(sd, st.sd);
      meters = new Map((st.meters || []).filter(isKm001Meter).map((r) => { const s = String(r.serial || `km001_${r.dev_id ?? 0}`); return [s, { ...r, serial: s, _ch: normCh(r.channels) }]; }));
      const m = act();
      if (m) { eNwh = +(m.energy_nwh ?? eNwh) || 0; cNah = +(m.charge_nah ?? cNah) || 0; if (Array.isArray(m.latest?.values)) ingest(+m.latest.ts_us || Date.now() * 1e3, m.latest.values, m._ch, false); }
      sync();
    } catch (e) { if (!dead) note(`Status: ${e?.message || e}`, 'er'); }
  };
  const tok = {}, cid = `k1_${Math.random().toString(36).slice(2, 9)}`;
  const renew = () => { if (!dead && ws?.call) { sub = true; (ws.__umSubs ||= new Set()).add(tok); const tr = detectTransport(app), m = act(); ws.call('usb_meter.subscribe', { client_id: cid, serial: m?.serial || '*', max_sps: tr === 'ble' ? 5 : 10, batch_hz: tr === 'ble' ? 2 : 10, pd: false, ttl_ms: 30000 })?.catch?.(() => {}); } };
  const release = () => { if (tmr) { clearInterval(tmr); tmr = null; } if (sub) { sub = false; ws?.__umSubs?.delete(tok); if (!ws?.__umSubs?.size) ws?.call?.('usb_meter.subscribe', { client_id: cid, ttl_ms: 0 })?.catch?.(() => {}); } };
  const clearRec = (all) => (typeof globalThis.confirm !== 'function' || globalThis.confirm(all ? 'Erase all 5 KM001 channels?' : `Erase KM001 Ch ${grp + 1}?`)) && ctrl('record_clear', all ? { all: true } : { group: grp }, all ? 'Erased all.' : `Erased Ch ${grp + 1}.`);

  const acts = {
    adv: () => app?.show?.('usb_meter_adv'), ref: refresh,
    ps: () => { paused = !paused; tx('pb', paused ? 'Resume' : 'Pause'); draw(); }, cc: () => { samples = []; draw(); },
    st: async () => { const m = act(); if (!m) return note('No KM001.', 'er'); const cmd = m.streaming ? 'stop' : 'start'; if (await ctrl(cmd, cmd === 'start' ? { sps: m.sps || 10 } : {}, `Stream ${cmd}`)) { m.streaming = cmd === 'start'; sync(); } },
    rw: () => ctrl('energy_reset', {}, 'Counters reset.'),
    ur: () => { const m = act(); if (m) call('usb_meter.reset', { serial: m.serial, handle: m.usb_handle || 0 }, 'USB reset.'); },
    vb: async () => { const n = !host.vbus_on, r = await call('usb_meter.vbus', { on: n }); if (r) { host.vbus_on = r.vbus_on != null ? !!r.vbus_on : n; note(`VBUS ${host.vbus_on ? 'ON' : 'OFF'}`, 'ok'); sync(); } },
    sd: async () => { const m = act(); if (!m) return note('No KM001.', 'er'); const a = m.rec_state === 'recording' ? 'stop' : 'start', r = await call('usb_meter.log_control', { serial: m.serial, dev_id: m.dev_id, action: a }); if (r) { m.rec_state = r.rec_state || (a === 'start' ? 'recording' : 'stopped'); m.log_session_id = r.session_id || m.log_session_id; if (r.samples != null) m.log_samples = r.samples; if (r.bytes_written != null) m.log_bytes = r.bytes_written; note(`SD ${m.rec_state}`, 'ok'); sync(); } },
    rp: async () => { const r = await ctrl('counters'); if (r) { rec = r; renderRec(); note('Updated.', 'ok'); } },
    rf: () => ctrl('counters_refresh', {}, 'Flash refresh.'),
    r1: () => ctrl('record_start', { group: grp }, `Started Ch ${grp + 1}`), r0: () => ctrl('record_stop', {}, 'Stopped recorder'),
    rc: () => clearRec(false), ra: () => clearRec(true),
    rg: () => ctrl('record_config', { interval_ms: Math.max(100, Math.round((+$('ri2')?.value || 3.6) * 1e3)), autorun_ma: Math.max(0, Math.round(+$('ro')?.value || 0)), autostop_ma: Math.max(0, Math.round(+$('rx')?.value || 0)), stoptime_min: Math.max(0, Math.round(+$('rm2')?.value || 0)), speed: +$('sp')?.value || 0 }, 'Applied.'),
  };
  el.addEventListener('click', (e) => { const tr = e.target?.closest?.('tr[data-grp]'); if (tr) { grp = +tr.dataset.grp || 0; return renderRec(); } acts[(e.target?.closest?.('button') || e.target)?.dataset?.act]?.(); });
  el.addEventListener('change', (e) => { const t = e.target, k = t?.dataset?.k; if (k === 'ms') { serial = t.value; samples = []; rec = null; sync(); if (vis) renew(); } else if (k === 'ws') { winSec = +t.value || 60; draw(); } else if (k === 'sp') ctrl('speed', { speed: +t.value || 0 }, `Speed: ${SPEEDS[+t.value] || t.value}`); });
  const onSamp = (ev) => { if (dead || !hit(ev)) return; const m = act(), rows = decodeSampleBatch(ev, m._ch); if (!rows.length) return; if (ev.energy_nwh != null) eNwh = +ev.energy_nwh || 0; if (ev.charge_nah != null) cNah = +ev.charge_nah || 0; for (const r of rows) ingest(r.tUs, r.values, m._ch, true); syncRead(); sched(); };
  for (const [ev, fn] of Object.entries({
    'usb_meter.adc': onSamp, 'usb_meter.samples': onSamp, 'usb_meter.roster': refresh, 'usb_meter.attached': refresh, 'usb_meter.detached': refresh,
    'usb_meter.readout': (ev) => { if (dead || !hit(ev)) return; const m = act(); if (ev.streaming != null) m.streaming = !!ev.streaming; if (ev.sps != null) m.sps = +ev.sps || m.sps; if (ev.energy_nwh != null) eNwh = +ev.energy_nwh || 0; if (ev.charge_nah != null) cNah = +ev.charge_nah || 0; if (Array.isArray(ev.values)) ingest(+ev.ts_us || Date.now() * 1e3, ev.values, m._ch, !sub); syncRead(); },
    'usb_meter.warn': (e) => e?.message && note(e.message, 'er'), 'usb_meter.ctrl_result': (e) => e?.message && note(e.message, e.ok === false ? 'er' : 'ok'),
    _open: () => { refresh(); if (vis) renew(); },
  })) { const off = ws?.on?.(ev, fn) || bus?.on?.(ev, fn); if (typeof off === 'function') offs.push(off); }

  if ($('ws')) $('ws').value = String(winSec);
  tx('pb', paused ? 'Resume' : 'Pause'); renderRec(); refresh();
  return {
    onShow() { if (dead) return; vis = true; refresh(); renew(); if (!tmr) tmr = setInterval(() => { if (!dead && vis) renew(); }, 15000); sched(); },
    onHide() { vis = false; release(); }, onResize: sched,
    saveState: () => ({ serial, paused, winSec, recGroup: grp, samples: samples.slice(-240) }),
    restoreState(st) {
      if (!st || typeof st !== 'object') return;
      if (typeof st.serial === 'string') serial = st.serial;
      if (typeof st.paused === 'boolean') { paused = st.paused; tx('pb', paused ? 'Resume' : 'Pause'); }
      if ([30, 60, 300].includes(+st.winSec)) { winSec = +st.winSec; if ($('ws')) $('ws').value = String(winSec); }
      if (Number.isFinite(+st.recGroup)) grp = Math.max(0, Math.min(4, +st.recGroup));
      if (Array.isArray(st.samples)) { samples = st.samples.slice(-240); pt = samples.at(-1) || pt; }
      sync();
    },
    dispose() { dead = true; vis = false; if (raf && typeof globalThis.cancelAnimationFrame === 'function') globalThis.cancelAnimationFrame(raf); raf = 0; release(); for (const off of offs) { try { off(); } catch {} } offs.length = 0; },
  };
}

const instances = new WeakMap();
export function register(app, savedState) {
  if (!app) throw new Error('usb_meter_km001 register(app): app is required');
  if (instances.has(app)) unregister(app);
  acquireStyle();
  const box = { win: null, saved: savedState ?? null };
  instances.set(app, box);
  app.addWindow?.(WIN_ID, { title: 'KM001', short: 'KM001', group: 'USB Meters' }, (el) => { const w = createWindow(el, app, box.saved); box.win = w; box.saved = null; return w; });
  return box;
}
export function unregister(app) { const b = instances.get(app); if (!b) return; instances.delete(app); try { b.win?.dispose?.(); } finally { app?.removeWindow?.(WIN_ID); releaseStyle(); } }
export function saveState(app) { const b = instances.get(app); return b ? (b.win ? b.win.saveState() : b.saved) : undefined; }
export function restoreState(app, st) { const b = instances.get(app); if (b) { if (b.win) b.win.restoreState(st); else b.saved = st; } }
