// KM003C Lightweight PEX Window — zero external imports.
export const MIN_SHELL_API = 1, UI_VERSION = '1.1.0', WIN_ID = 'usb_meter_km003c';
const SID = 'um-km003c-st';
const DEF_CH = ['vbus', 'ibus', 'dp', 'dm', 'cc1', 'cc2'].map((id) => ({ id, scale: 1e-6 }));
const PD_K = ['msg', 'attach', 'detach', 'hard_reset', 'cable_reset', 'error', 'usb'];
const PD_C = ',GoodCRC,GotoMin,Accept,Reject,Ping,PS_RDY,Get_Src_Cap,Get_Snk_Cap,DR_Swap,PR_Swap,VCONN_Swap,Wait,Soft_Reset,,,Not_Supported,,Get_Status,,Get_PPS_Status'.split(',');
const PD_D = ',Source_Cap,Request,BIST,Sink_Cap,Battery_Status,Alert,,,EPR_Request,EPR_Mode,Source_Info,Revision,,,VDM'.split(',');
const PD_E = { 1: 'Src_Cap_Ext', 2: 'Status', 12: 'PPS_Status', 16: 'Ext_Ctrl', 17: 'EPR_Src_Cap' };
const PD_RX_ERR = ['BMC', 'pulse count', 'frequency', 'K-code', 'SOP', 'EOP', 'CRC', 'data count', 'unknown', 'retries'];
const VDM_CMD = { 1: 'Discover ID', 2: 'Discover SVIDs', 3: 'Discover Modes', 4: 'Enter Mode', 5: 'Exit Mode', 6: 'Attention' };
const VDM_TYP = ['REQ', 'ACK', 'NAK', 'BUSY'];
const PD_REV = ['1.0', '2.0', '3.0'];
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
    '.k3 .pill{display:inline-flex;align-items:center;gap:4px;padding:1px 6px;border:1px solid var(--border);border-radius:999px;font-size:11px;font-weight:600}' +
    '.k3 .pill.ok{border-color:#4fd07f;background:rgba(79,208,127,.12)}.k3 .pill.er{border-color:#e06c75;background:rgba(224,108,117,.12)}.k3 .pill.wn{border-color:#e5c07b;background:rgba(229,192,123,.12)}' +
    '.k3 .pdo{display:inline-block;padding:1px 5px;border:1px solid var(--border);border-radius:4px;font:10.5px monospace}.k3 .pdo.act{border-color:#4fd07f;color:#4fd07f;background:rgba(79,208,127,.12);font-weight:600}' +
    '.k3 .tw{max-height:220px;overflow:auto;border:1px solid var(--border)}.k3 table{width:max-content;min-width:100%;border-collapse:collapse;table-layout:fixed;font:11px monospace}.k3 th,.k3 td{padding:2px 6px;border-bottom:1px solid var(--border);text-align:left;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}' +
    '.k3 th{position:sticky;top:0;z-index:2;background:var(--bg);padding-right:9px}.k3 .cr{position:absolute;inset:0 0 0 auto;width:9px;cursor:col-resize;touch-action:none}.k3 .cr::after{content:"";position:absolute;inset:20% 3px 20% auto;width:1px;background:var(--border)}.k3 .cr:hover::after,.k3 .cr.on::after{background:#4fd07f;width:2px}' +
    '.k3 tr.pd-att{background:rgba(79,208,127,.12);color:#4fd07f}.k3 tr.pd-det{background:rgba(224,108,117,.12);color:#e06c75}.k3 tr.pd-rst{background:rgba(229,192,123,.12);color:#e5c07b}.k3 tr.pd-err{color:#e06c75}';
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

function normPdKind(k) {
  if (typeof k === 'number') return PD_K[k] || 'event';
  const s = String(k || 'msg').toLowerCase();
  if (s === 'connect' || s === 'attach') return 'attach';
  if (s === 'disconnect' || s === 'detach') return 'detach';
  if (s === 'cable_rst' || s === 'cable_reset') return 'cable_reset';
  if (s === 'usb_note' || s === 'usb') return 'usb';
  return s;
}

function parsePdo(v, idx) {
  const k = v >>> 30;
  if (k === 0) {
    const mv = ((v >> 10) & 0x3ff) * 50, ma = (v & 0x3ff) * 10;
    return { idx, type: 'Fixed', mv, ma, label: `${(mv / 1e3).toFixed(1)}V/${(ma / 1e3).toFixed(2)}A` };
  }
  if (k === 1) {
    const minMv = ((v >> 10) & 0x3ff) * 50, maxMv = ((v >> 20) & 0x3ff) * 50, mw = (v & 0x3ff) * 250;
    return { idx, type: 'Batt', minMv, maxMv, mw, label: `${(minMv / 1e3).toFixed(1)}-${(maxMv / 1e3).toFixed(1)}V/${(mw / 1e3).toFixed(1)}W` };
  }
  if (k === 2) {
    const minMv = ((v >> 10) & 0x3ff) * 50, maxMv = ((v >> 20) & 0x3ff) * 50, ma = (v & 0x3ff) * 10;
    return { idx, type: 'Var', minMv, maxMv, ma, label: `${(minMv / 1e3).toFixed(1)}-${(maxMv / 1e3).toFixed(1)}V/${(ma / 1e3).toFixed(2)}A` };
  }
  if (((v >> 28) & 3) === 0) {
    const minMv = ((v >> 8) & 0xff) * 100, maxMv = ((v >> 17) & 0xff) * 100, ma = (v & 0x7f) * 50;
    return { idx, type: 'PPS', minMv, maxMv, ma, label: `PPS ${(minMv / 1e3).toFixed(1)}-${(maxMv / 1e3).toFixed(1)}V/${(ma / 1e3).toFixed(1)}A` };
  }
  return { idx, type: 'APDO', label: `PDO${idx}` };
}

export function decodePdPacket(raw) {
  if (!raw || typeof raw !== 'object') return null;
  const kind = normPdKind(raw.kind);
  const hex = String(raw.data_hex ?? raw.dataHex ?? raw.hex ?? '').trim().toLowerCase();
  const evByte = raw.ev != null ? (+raw.ev & 0xff) : 0;
  const ccNum = (+(raw.cc_pin ?? raw.ccPin ?? raw.cc) || (evByte >> 4)) & 3;
  const cc = ccNum === 1 || ccNum === 2 ? `CC${ccNum}` : '—';
  const sn = (+raw.sop || 0) >>> 0;
  const tUs = +(raw.ts_us ?? raw.t_us ?? raw.tUs) || 0;
  const devMs = +(raw.meter_ms ?? raw.dev_ms ?? raw.devMs) || 0;
  const tSec = devMs ? devMs / 1e3 : tUs / 1e6;
  const res = { tUs, devMs, tSec, kind, cc, ccNum, dir: raw.tx ? 'TX' : 'RX', role: '—', rev: '', msg: kind.toUpperCase(), summary: hex, pdos: null, req: null };
  if (kind === 'attach') return { ...res, msg: 'Attach', summary: cc !== '—' ? `${cc} attached` : 'USB-C attached' };
  if (kind === 'detach') return { ...res, msg: 'Detach', summary: cc !== '—' ? `${cc} detached` : 'USB-C detached' };
  if (kind === 'hard_reset') return { ...res, msg: 'Hard Reset', summary: raw.tx ? 'Sent Hard Reset' : 'Received Hard Reset' };
  if (kind === 'cable_reset') return { ...res, msg: 'Cable Reset', summary: raw.tx ? 'Sent Cable Reset' : 'Received Cable Reset' };
  if (kind === 'error') { const w = PD_RX_ERR[evByte >> 4] ?? (hex || `code ${evByte >> 4}`); return { ...res, msg: 'PD Error', summary: `${raw.tx ? 'TX' : 'RX'} error: ${w}` }; }
  if (kind === 'usb') return { ...res, msg: 'USB Event', summary: String(raw.data_hex ?? raw.data ?? 'USB note') };
  if (kind !== 'msg' || hex.length < 4 || hex.length % 2) return res;
  const b = Uint8Array.from({ length: hex.length / 2 }, (_, i) => parseInt(hex.slice(i * 2, i * 2 + 2), 16) || 0);
  const h = b[0] | (b[1] << 8), tp = h & 31, ndo = (h >> 12) & 7, ext = (h >> 15) & 1;
  res.rev = PD_REV[(h >> 6) & 3] || '';
  res.role = (sn === 0xc0 || sn === 0xa0 || (sn >= 1 && sn <= 4)) ? ((h >> 8) & 1 ? 'Cable' : 'Port') : `${(h >> 8) & 1 ? 'SRC' : 'SNK'}/${(h >> 5) & 1 ? 'DFP' : 'UFP'}`;
  res.msg = ext ? (PD_E[tp] || `Ext_${tp}`) : ndo ? (PD_D[tp] || `Data_${tp}`) : (PD_C[tp] || `Ctrl_${tp}`);
  if (ext || !ndo || b.length < 2 + ndo * 4) return { ...res, summary: ext ? `ext ${b.length - 2}B` : ndo ? 'short' : '' };
  const u = (i) => (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)) >>> 0;
  if (tp === 1 || tp === 4) {
    res.pdos = Array.from({ length: ndo }, (_, i) => parsePdo(u(2 + i * 4), i + 1));
    res.summary = res.pdos.map((p) => p.label).join(', ');
  } else if (tp === 2) {
    const r = u(2), pdoIdx = (r >>> 28) & 15, opMa = ((r >> 10) & 0x3ff) * 10, maxMa = (r & 0x3ff) * 10;
    const ppsMv = ((r >> 9) & 0x7ff) * 20, ppsMa = (r & 0x7f) * 50;
    res.req = { pdoIdx, opMa, maxMa, ppsMv, ppsMa };
    res.summary = `PDO #${pdoIdx}, ${(opMa / 1e3).toFixed(2)}A/${(maxMa / 1e3).toFixed(2)}A`;
  } else if (tp === 15) {
    const v = u(2), svid = ((v >>> 16) & 0xffff).toString(16).padStart(4, '0');
    res.summary = ((v >>> 15) & 1) ? `SVID ${svid} ${VDM_CMD[v & 31] || `cmd ${v & 31}`} ${VDM_TYP[(v >> 6) & 3]}` : `SVID ${svid}`;
  } else {
    res.summary = `${ndo} DO`;
  }
  return res;
}

export function summarizePdState(rows) {
  const st = {
    attached: null, cc: '', rev: '', attachCount: 0, detachCount: 0, resetCount: 0, msgCount: 0,
    sourceCaps: [], pendingReq: null, contract: null, lastAttach: null, lastDetach: null, lastEvent: null,
  };
  for (const r of Array.isArray(rows) ? rows : []) {
    if (!r) continue;
    if (r.cc && r.cc !== '—') st.cc = r.cc;
    if (r.rev) st.rev = r.rev;
    st.lastEvent = { kind: r.kind, msg: r.msg, cc: r.cc !== '—' ? r.cc : st.cc, tSec: r.tSec || 0 };
    if (r.kind === 'attach') {
      st.attached = true; st.attachCount++; st.lastAttach = { cc: st.cc, tSec: r.tSec || 0 };
      if (st.contract?.state === 'Detached') st.contract = null;
    } else if (r.kind === 'detach') {
      st.attached = false; st.detachCount++; st.lastDetach = { cc: st.cc, tSec: r.tSec || 0 };
      st.sourceCaps = []; st.pendingReq = null;
      st.contract = { pdoIdx: 0, type: '', label: 'Detached', state: 'Detached' };
    } else if (r.kind === 'hard_reset') {
      st.resetCount++; st.pendingReq = null;
      st.contract = { pdoIdx: 0, type: '', label: 'Hard Reset', state: 'Hard Reset' };
    } else if (r.kind === 'msg') {
      st.msgCount++;
      if (st.attached === null) st.attached = true;
      if (r.msg === 'Source_Cap' && Array.isArray(r.pdos)) {
        st.sourceCaps = r.pdos;
      } else if (r.msg === 'Request' && r.req) {
        const cap = st.sourceCaps[r.req.pdoIdx - 1] || null;
        let label;
        if (cap?.type === 'PPS') label = `${(r.req.ppsMv / 1e3).toFixed(2)}V / ${(r.req.ppsMa / 1e3).toFixed(2)}A`;
        else if (cap?.type === 'Fixed') label = `${(cap.mv / 1e3).toFixed(1)}V / ${(r.req.opMa / 1e3).toFixed(2)}A`;
        else label = `PDO #${r.req.pdoIdx} · ${(r.req.opMa / 1e3).toFixed(2)}A`;
        st.pendingReq = { pdoIdx: r.req.pdoIdx, type: cap?.type || '', label, state: 'Requested' };
        if (!st.contract || st.contract.state === 'Detached' || st.contract.state === 'Hard Reset') st.contract = { ...st.pendingReq };
      } else if (r.msg === 'Accept' && st.pendingReq) {
        st.contract = { ...st.pendingReq, state: 'Accepted' };
      } else if (r.msg === 'PS_RDY' && (st.pendingReq || st.contract)) {
        const base = st.pendingReq || st.contract;
        st.contract = { ...base, state: 'PS_RDY' };
      } else if ((r.msg === 'Reject' || r.msg === 'Wait') && st.pendingReq) {
        st.contract = { ...st.pendingReq, state: r.msg };
      }
    }
  }
  return st;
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
    `<div class=k3><header><b data-k=pt>Waiting…</b><select data-k=ms hidden></select><span class="dm m" data-k=sn></span><span class=sp></span>${bt('ref', 'Refresh')}${bt('adv', 'Full Suite ↗', 'pri')}</header>` +
    `<nav><button data-tab=live>Live</button><button data-tab=pd>USB-PD (<span data-k=pc>0</span>)</button><button data-tab=ctrl>Controls / Trigger</button></nav>` +
    `<div class=nt data-k=nt></div><main><div class=p data-pane=live><div class=cds>${[['VBUS', 'vbus', '#f59e0b'], ['IBUS', 'ibus', '#38bdf8'], ['Power', 'power', '#4fd07f'], ['Energy', 'energy', ''], ['Charge', 'charge', '']].map(([l, k, c]) => `<div class=cd><span class=dm>${l}</span><span class=v${c ? ` style=color:${c}` : ''} data-k=${k}>—</span></div>`).join('')}</div>` +
    `<div class=r>${[['D+', 'dp'], ['D-', 'dm'], ['CC1', 'cc1'], ['CC2', 'cc2']].map(([l, k]) => `<span class=bd>${l} <b data-k=${k}>—</b></span>`).join('')}<span class=sp></span><span class="dm m" data-k=ri></span></div>` +
    `<section><div class=r><span class=pill data-k=pdl>PD: Waiting…</span><span class=m data-k=pdsum>No PD contract yet</span><span class=sp></span><span class="dm m" data-k=pdcnt></span><button data-tab=pd>USB-PD ↗</button></div></section>` +
    `<section><div class=r><label>Rate <select data-k=rs><option value=2>2</option><option value=10>10</option><option value=50>50</option><option value=1000>1000</option></select></label>${bt('st', 'Stop', '', 'sb')}${bt('rw', 'Reset Wh/mAh')}<span class=sp></span><button data-act=vb data-k=vb hidden>VBUS</button>${bt('sd', '● SD Log', '', 'sd')}</div><div class="dm m" data-k=ss>SD: idle</div></section>` +
    `<section><div class=r><span class=dm><b style=color:#f59e0b>VBUS</b> <b style=color:#38bdf8>IBUS</b> <b style=color:#4fd07f>W</b></span><span class=sp></span><select data-k=ws><option value=30>30s</option><option value=60>60s</option><option value=300>5m</option></select>${bt('ps', 'Pause', '', 'pb')}${bt('cc', 'Clear')}</div><div class=cw><canvas data-k=cv></canvas></div></section></div>` +
    `<div class=p data-pane=pd>` +
    `<section><div class=r><span class=pill data-k=pdl2>PD: Waiting…</span><b class=m data-k=pdcon>No contract</b><span class=sp></span><span class="dm m" data-k=pds2></span></div><div class=r data-k=pdcap></div></section>` +
    `<section><div class=r><label><input type=checkbox data-k=pd> PD Sniffer</label>${bt('pbkl', 'Backlog')}<span class=sp></span><span class=dm data-k=pm>0</span>${bt('cp', 'Clear')}</div><div class=tw><table data-k=pdt><colgroup><col style=width:62px><col style=width:50px><col style=width:60px><col style=width:108px><col style=width:220px><col></colgroup><thead><tr><th>Time<span class=cr data-ci=0></span></th><th>CC<span class=cr data-ci=1></span></th><th>Role<span class=cr data-ci=2></span></th><th>Msg<span class=cr data-ci=3></span></th><th>Summary<span class=cr data-ci=4></span></th><th></th></tr></thead><tbody data-k=pb2></tbody></table></div></section></div>` +
    `<div class=p data-pane=ctrl><div class=wn>⚠ Disconnect 5V-only loads before triggering high voltage.</div>` +
    `<section><div class=r><b>PD Fixed / PPS</b><span class=sp></span>${bt('rel', 'Release Trigger (Safe 5V)', 'sf')}</div><div class=r>${[5, 9, 12, 15, 20].map((v, i) => `<button data-pdv=${v * 1e3} data-pdo=${i + 1}>${v}V</button>`).join('')}${bt('pq', 'Query Caps')}</div><div class=r>${ni('PDO#', 'pi', 1, 1, 11)}${ni('mV', 'pv', 5000, 3300, 48000, 20)}${ni('mA', 'pa', 3000, 100, 5000, 50)}${bt('pr', 'Trigger…', 'wn')}</div></section>` +
    `<section><b>QC Trigger</b><div class=r><select data-k=qp>${Object.keys(QC_P).map((id) => `<option value=${id}>${id.toUpperCase()}</option>`).join('')}</select><span class=r data-k=qb></span>${bt('qa', 'Auto…', 'wn')}</div></section>` +
    `<section><b>Device Info</b><div class="dm m" data-k=di>No KM003C.</div><div class=r>${bt('ur', 'USB Reset')}${bt('rb', 'Reboot…', 'dn')}</div></section></div></main></div>`;

  const pdW = [62, 50, 60, 108, 220], pdK = 'btgw.k3.pdW', pCols = () => [...(el.querySelectorAll?.('[data-k=pdt] col') || [])].slice(0, 5);
  const saveW = () => { try { localStorage?.setItem(pdK, JSON.stringify(pCols().map((c, i) => parseInt(c.style.width, 10) || pdW[i]))); } catch {} };
  try { const s = JSON.parse(localStorage?.getItem(pdK) || '0'); if (Array.isArray(s)) pCols().forEach((c, i) => { if (+s[i] >= 36) c.style.width = `${Math.min(600, +s[i] | 0)}px`; }); } catch {}
  el.querySelectorAll?.('[data-k=pdt] .cr').forEach((h) => {
    const i = +h.dataset.ci;
    h.addEventListener('dblclick', (e) => { e.preventDefault(); const c = pCols()[i]; if (c) { c.style.width = `${pdW[i]}px`; saveW(); } });
    h.addEventListener('pointerdown', (e) => {
      const c = pCols()[i]; if (e.button > 0 || !c) return;
      e.preventDefault(); h.setPointerCapture?.(e.pointerId); h.classList.add('on');
      const x0 = e.clientX, w0 = parseInt(c.style.width, 10) || pdW[i];
      const mv = (v) => { if (v.pointerId === e.pointerId) c.style.width = `${Math.max(36, Math.min(600, (w0 + v.clientX - x0) | 0))}px`; };
      const up = (v) => { if (v && v.pointerId !== e.pointerId) return; h.classList.remove('on'); h.onpointermove = h.onpointerup = h.onpointercancel = null; saveW(); };
      h.onpointermove = mv; h.onpointerup = h.onpointercancel = up;
    });
  });

  const renderQc = () => { const b = $('qb'); if (b) b.innerHTML = (QC_P[$('qp')?.value] || QC_P.qc2).map((v) => `<button data-qcv=${v * 1e3}>${v}V</button>`).join(''); };
  const setTab = (t) => { tab = ['live', 'pd', 'ctrl'].includes(t) ? t : 'live'; el.querySelectorAll('[data-tab]').forEach((b) => b.classList.toggle('on', b.dataset.tab === tab)); el.querySelectorAll('[data-pane]').forEach((p) => p.classList.toggle('on', p.dataset.pane === tab)); if (tab === 'live') sched(); };
  const rowCls = (k) => (k === 'attach' ? ' class=pd-att' : k === 'detach' ? ' class=pd-det' : (k === 'hard_reset' || k === 'cable_reset') ? ' class=pd-rst' : k === 'error' ? ' class=pd-err' : '');
  const renderPd = () => {
    const m = act(), st = summarizePdState(pdRows);
    const pdOn = m?.pd_on;
    let pillTxt = pdOn === false ? 'PD: Off' : 'PD: Waiting…', pillCls = 'pill';
    if (st.attached === true) {
      pillTxt = st.contract?.state === 'Hard Reset' ? `PD: Hard Reset${st.cc ? ` (${st.cc})` : ''}` : `PD: Attached${st.cc ? ` (${st.cc})` : ''}`;
      pillCls = st.contract?.state === 'Hard Reset' ? 'pill wn' : 'pill ok';
    } else if (st.attached === false) {
      pillTxt = `PD: Detached${st.cc ? ` (${st.cc})` : ''}`;
      pillCls = 'pill er';
    }
    const conTxt = st.contract
      ? (st.contract.pdoIdx ? `${st.contract.label} (PDO #${st.contract.pdoIdx}${st.contract.type ? ` · ${st.contract.type}` : ''} · ${st.contract.state})` : st.contract.label)
      : (st.sourceCaps.length ? `${st.sourceCaps.length} Source PDOs` : (pdOn === false ? 'Enable PD Sniffer to monitor' : 'No PD contract yet'));
    const cntParts = [];
    if (st.attachCount || st.detachCount) cntParts.push(`↑${st.attachCount} ↓${st.detachCount}`);
    if (st.resetCount) cntParts.push(`↻${st.resetCount}`);
    if (st.rev) cntParts.push(`PD ${st.rev}`);
    if (st.msgCount) cntParts.push(`${st.msgCount} msg`);
    const cntTxt = cntParts.join(' · ');
    const evTime = st.lastDetach && (!st.lastAttach || st.lastDetach.tSec >= st.lastAttach.tSec)
      ? `Last detach @ ${st.lastDetach.tSec.toFixed(2)}s`
      : (st.lastAttach ? `Last attach @ ${st.lastAttach.tSec.toFixed(2)}s` : '');
    for (const k of ['pdl', 'pdl2']) { const e = $(k); if (e) { e.textContent = pillTxt; e.className = pillCls; } }
    tx('pdsum', conTxt); tx('pdcon', conTxt); tx('pdcnt', cntTxt);
    tx('pds2', [cntTxt, evTime].filter(Boolean).join(' · '));
    const capEl = $('pdcap');
    if (capEl) {
      const actIdx = (st.contract && st.contract.state !== 'Detached' && st.contract.state !== 'Hard Reset') ? st.contract.pdoIdx : 0;
      capEl.innerHTML = st.sourceCaps.length
        ? st.sourceCaps.map((p) => `<span class="pdo${p.idx === actIdx ? ' act' : ''}">#${p.idx} ${esc(p.label)}</span>`).join('')
        : '<span class=dm>No Source_Capabilities captured yet.</span>';
    }
    tx('pc', String(pdRows.length)); tx('pm', `${pdRows.length} ev`);
    const b = $('pb2');
    if (b) b.innerHTML = pdRows.slice(-120).reverse().map((r) => `<tr${rowCls(r.kind)}><td>${esc(r.tSec.toFixed(3))}s</td><td>${esc(r.cc)} ${esc(r.dir)}</td><td>${esc(r.role)}</td><td>${esc(r.msg)}</td><td>${esc(r.summary)}</td><td></td></tr>`).join('');
  };
  const ingestPdEvents = (list) => {
    let added = 0;
    for (const r of Array.isArray(list) ? list : [list]) {
      const d = decodePdPacket(r);
      if (d) { pdRows.push(d); added++; }
    }
    if (pdRows.length > 250) pdRows.splice(0, pdRows.length - 250);
    if (added) renderPd();
  };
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
  const syncSel = (sel, items, val) => {
    if (!sel || (typeof document !== 'undefined' && document.activeElement === sel)) return;
    const key = items.map(([v, l]) => `${v}\0${l}`).join('\n');
    if (sel._sk !== key) { sel._sk = key; sel.innerHTML = items.map(([v, l]) => `<option value="${esc(v)}">${esc(l)}</option>`).join(''); }
    if (val != null && sel.value !== String(val)) sel.value = String(val);
  };
  const sync = () => {
    const m = act(), sel = $('ms'), ks = [...meters.keys()];
    if (sel) { sel.hidden = ks.length <= 1; if (ks.length > 1) syncSel(sel, ks.map((k) => [k, `${meters.get(k).model || 'KM003C'} · ${k}`]), serial); }
    tx('pt', !m ? 'Waiting…' : m.is_bootloader ? 'Bootloader' : `${m.model || 'KM003C'} ${m.streaming ? '● Live' : '○ Idle'}`);
    tx('sn', m ? m.serial : ''); tx('sb', m?.streaming ? 'Stop' : 'Start');
    const rs = $('rs'); if (rs && m) { const rt = m.rates?.length ? m.rates : [2, 10, 50, 1000]; syncSel(rs, rt.map((r) => [r, `${r} SPS`]), m.sps || rt[1] || rt[0]); }
    if ($('pd') && m) $('pd').checked = !!m.pd_on;
    const vb = $('vb'); if (vb) { vb.hidden = !host.vbus_ctrl; vb.textContent = `VBUS: ${host.vbus_on ? 'ON' : 'OFF'}`; vb.className = host.vbus_on ? 'pri' : 'wn'; }
    const rec = m?.rec_state === 'recording', sb = $('sd'); if (sb) { sb.textContent = rec ? '■ Stop SD' : '● SD Log'; sb.className = rec ? 'dn' : ''; }
    tx('ss', m?.log_session_id ? `SD (${sd.state || 'ok'}): ${m.rec_state} · ${m.log_session_id} · ${m.log_samples || 0} pts · ${formatEngineering(m.log_bytes || 0, 'B')}` : `SD (${sd.state || 'none'}): ${m?.rec_state || 'idle'}`);
    tx('ri', m ? `${m.sps || 0} SPS · ${detectTransport(app)}` : '');
    tx('di', m ? `${m.model || 'KM003C'} · SN ${m.serial} · FW ${m.fw_ver || '—'} · HW ${m.hw_ver || '—'} · Handle ${m.usb_handle ?? '—'}` : 'No KM003C.');
    syncRead(); renderPd(); sched();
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
  const tok = {}, cid = `k3_${Math.random().toString(36).slice(2, 9)}`;
  const renew = () => {
    if (dead || !ws?.call) return;
    sub = true;
    (ws.__umSubs ||= new Set()).add(tok);
    const tr = detectTransport(app), m = act();
    ws.call('usb_meter.subscribe', { client_id: cid, serial: m?.serial || '*', max_sps: tr === 'ble' ? 5 : (tr === 'peer_fwd' || tr === 'serial') ? 10 : Math.min(50, +m?.sps || 50), batch_hz: tr === 'ble' ? 2 : (tr === 'peer_fwd' || tr === 'serial') ? 8 : 15, pd: true, ttl_ms: 30000 })?.catch?.(() => {});
  };
  const release = () => {
    if (tmr) { clearInterval(tmr); tmr = null; }
    if (sub) {
      sub = false;
      ws?.__umSubs?.delete(tok);
      if (!ws?.__umSubs?.size) ws?.call?.('usb_meter.subscribe', { client_id: cid, ttl_ms: 0 })?.catch?.(() => {});
    }
  };
  const trigPd = (pdoIdx, mv, ma) => hv(`Request PD PDO #${pdoIdx} (${(mv / 1e3).toFixed(2)}V / ${(ma / 1e3).toFixed(2)}A)?`) && ctrl('pdtest', { action: 'request', pdo_idx: pdoIdx, mv, ma }, `PD ${(mv / 1e3).toFixed(2)}V`);
  const trigQc = (proto, mv) => (mv <= 5200 || hv(`Trigger ${proto.toUpperCase()} ${(mv / 1e3).toFixed(2)}V?`)) && ctrl('qctest', { action: 'select', op: 'SELECT', proto, mv, value: mv }, `${proto.toUpperCase()} ${(mv / 1e3).toFixed(2)}V`);

  const acts = {
    adv: () => app?.show?.('usb_meter_adv'), ref: refresh,
    ps: () => { paused = !paused; tx('pb', paused ? 'Resume' : 'Pause'); draw(); }, cc: () => { samples = []; draw(); }, cp: () => { pdRows = []; renderPd(); },
    pbkl: async () => {
      const m = act(); if (!m) return note('No KM003C.', 'er');
      const r = await call('usb_meter.pd_query', { serial: m.serial, dev_id: m.dev_id, max_events: 120 });
      if (r && Array.isArray(r.events)) ingestPdEvents(r.events);
    },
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
    else if (k === 'pd') { const en = t.checked ? 1 : 0; if (await ctrl('pd', { enable: en }, `PD ${en ? 'on' : 'off'}`)) { const m = act(); if (m) m.pd_on = !!en; renderPd(); } }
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
    'usb_meter.readout': (ev) => { if (dead || !hit(ev)) return; const m = act(); if (ev.streaming != null) m.streaming = !!ev.streaming; if (ev.sps != null) m.sps = +ev.sps || m.sps; if (ev.pd_on != null) m.pd_on = !!ev.pd_on; if (ev.energy_nwh != null) eNwh = +ev.energy_nwh || 0; if (ev.charge_nah != null) cNah = +ev.charge_nah || 0; if (Array.isArray(ev.values)) ingest(+ev.ts_us || Date.now() * 1e3, ev.values, m._ch, !sub); syncRead(); renderPd(); },
    'usb_meter.pd': (ev) => { if (dead || !hit(ev)) return; ingestPdEvents(Array.isArray(ev.events) ? ev.events : [ev]); },
    'usb_meter.pd_chunk': (ev) => { if (dead || !ev || !Array.isArray(ev.events)) return; ingestPdEvents(ev.events); },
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
