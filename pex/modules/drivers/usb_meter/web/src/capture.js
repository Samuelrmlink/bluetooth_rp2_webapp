// Local CSV / ChargerLAB SQLite capture parser + client-side CSV exporter.

import { AdcRing, SampleRing } from './ring.js';
import { defaultChannels } from './protocol.js';

export const CAPTURE_HEADER = 't_s,vbus_v,ibus_a,power_w,charge_ah,energy_wh';
const SQLITE_MAGIC = 'SQLite format 3\0';

export class CaptureParseError extends Error {}

function parseMeta(line) {
  const out = {};
  if (!line.startsWith('#')) return out;
  let rest = line.slice(1).trim();
  const nameAt = rest.indexOf('name=');
  if (nameAt !== -1) {
    const after = rest.slice(nameAt + 5);
    const nextKey = after.search(/\s+[A-Za-z_][A-Za-z0-9_]*=/);
    out.name = (nextKey === -1 ? after : after.slice(0, nextKey)).trim();
    rest = rest.slice(0, nameAt) + (nextKey === -1 ? '' : after.slice(nextKey));
  }
  for (const tok of rest.split(/\s+/)) {
    const eq = tok.indexOf('=');
    if (eq > 0) out[tok.slice(0, eq)] = tok.slice(eq + 1);
  }
  return out;
}

function fixed(str, decimals) {
  const s = String(str).trim();
  if (!s) return 0;
  const neg = s[0] === '-';
  const body = neg ? s.slice(1) : s;
  const dot = body.indexOf('.');
  const whole = dot === -1 ? body : body.slice(0, dot);
  let frac = dot === -1 ? '' : body.slice(dot + 1);
  if (frac.length > decimals) frac = frac.slice(0, decimals);
  while (frac.length < decimals) frac += '0';
  const v = Number(whole || '0') * 10 ** decimals + Number(frac || '0');
  return neg ? -v : v;
}

export function parseCapture(text) {
  const lines = String(text).split('\n');
  let i = 0;
  let meta = {};

  while (i < lines.length && lines[i].trim() === '') i++;
  if (i < lines.length && lines[i].startsWith('#')) {
    meta = parseMeta(lines[i]);
    i++;
  }
  while (i < lines.length && lines[i].trim() === '') i++;

  const header = (lines[i] || '').trim().replace(/\r$/, '');
  const headerCols = header.split(',').map((s) => s.trim().toLowerCase());

  // Accept neutral 6-column format OR extended CSV with D+/D-/CC1/CC2/Temp columns
  const isNeutral = header === CAPTURE_HEADER;
  const isExtended = headerCols.includes('t_s') && headerCols.includes('vbus_v') && headerCols.includes('ibus_a');

  if (!isNeutral && !isExtended) {
    if (/^ElapsedTime,Unix,VBUS/.test(header)) {
      throw new CaptureParseError(
        'That is the POWER-Z app\u2019s own CSV. Download with format "CSV" to open it here.',
      );
    }
    if (/^-+KING METER/.test(header) || /^\d\d:\d\d:\d\d,/.test(header)) {
      throw new CaptureParseError(
        'That is the Power-Z app\u2019s own CSV. Download with format "CSV" to open it here.',
      );
    }
    throw new CaptureParseError('Not a capture file \u2014 expected a header of ' + CAPTURE_HEADER);
  }
  i++;

  const rows = [];
  for (; i < lines.length; i++) {
    const line = lines[i].trim();
    if (!line || line.startsWith('#')) continue;
    const f = line.split(',');
    if (f.length < 3) continue;
    rows.push(f);
  }
  if (rows.length === 0) {
    throw new CaptureParseError('The file has a header but no samples.');
  }

  const colIdx = (name) => headerCols.indexOf(name);
  const idxT = colIdx('t_s');
  const idxV = colIdx('vbus_v');
  const idxI = colIdx('ibus_a');
  const idxDp = colIdx('dp_v');
  const idxDm = colIdx('dm_v');
  const idxCc1 = colIdx('cc1_v');
  const idxCc2 = colIdx('cc2_v');
  const idxTemp = colIdx('temp_c');
  const idxChg = colIdx('charge_ah');
  const idxEng = colIdx('energy_wh');

  const hasTemp = idxTemp >= 0;
  const ring = hasTemp
    ? new SampleRing(defaultChannels({ cc: true, dpdm: true, temp: true }), rows.length, rows.length)
    : new AdcRing(rows.length);

  for (let r = 0; r < rows.length; r++) {
    const f = rows[r];
    const tUs = fixed(f[idxT], 3) * 1000;
    const vals = [
      fixed(f[idxV], 6),
      fixed(f[idxI], 6),
      idxDp >= 0 ? fixed(f[idxDp], 6) : 0,
      idxDm >= 0 ? fixed(f[idxDm], 6) : 0,
      idxCc1 >= 0 ? fixed(f[idxCc1], 6) : 0,
      idxCc2 >= 0 ? fixed(f[idxCc2], 6) : 0,
    ];
    if (hasTemp) vals.push(fixed(f[idxTemp], 3));
    const energyNwh = idxEng >= 0 ? fixed(f[idxEng], 6) * 1000 : 0;
    const chargeNah = idxChg >= 0 ? fixed(f[idxChg], 6) * 1000 : 0;
    ring.pushSample(tUs, r & 0xffff, vals, energyNwh, chargeNah);
  }
  return { ring, channels: ring.channels, meta, points: rows.length, pd: null };
}

export async function openCaptureFile(file) {
  const head = new Uint8Array(await file.slice(0, SQLITE_MAGIC.length).arrayBuffer());
  let isDb = head.length === SQLITE_MAGIC.length;
  for (let i = 0; isDb && i < SQLITE_MAGIC.length; i++) {
    if (head[i] !== SQLITE_MAGIC.charCodeAt(i)) isDb = false;
  }
  if (!isDb) return parseCapture(await file.text());
  const { parseCaptureDb } = await import('./sqlite-bundle.js');
  try {
    return parseCaptureDb(new Uint8Array(await file.arrayBuffer()));
  } catch (e) {
    throw e instanceof CaptureParseError ? e : new CaptureParseError(e?.message || String(e));
  }
}

export function describeCapture(cap, fallbackName) {
  const m = cap.meta || {};
  const name = m.name || fallbackName || 'capture';
  const model = m.model ? `${m.model} ` : '';
  const spanS = cap.ring.n > 1
    ? (cap.ring.tUs[cap.ring.at(cap.ring.n - 1)] - cap.ring.tUs[cap.ring.at(0)]) / 1e6
    : 0;
  const mins = Math.round(spanS / 60);
  return `${model}${name} — ${cap.points} samples, ${mins >= 1 ? `${mins} min` : `${Math.round(spanS)} s`}`;
}

function fmtHMS(sec) {
  const s = Math.max(0, Math.floor(sec));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const rem = s % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(rem).padStart(2, '0')}`;
}

// Client-side export of any SampleRing/AdcRing in neutral CSV or vendor dialects.
export function exportRingCsv(ring, { format = 'neutral', model = 'USB-Meter', name = 'capture', captureT0Us = null } = {}) {
  if (!ring || ring.n === 0) return '';
  const t0 = captureT0Us ?? ring.timeAt(0);
  const lines = [];
  const vIdx = ring.vbusIdx >= 0 ? ring.vbusIdx : 0;
  const iIdx = ring.ibusIdx >= 0 ? ring.ibusIdx : 1;
  const dpIdx = ring.channelIndex('dp');
  const dmIdx = ring.channelIndex('dm');
  const cc1Idx = ring.channelIndex('cc1');
  const cc2Idx = ring.channelIndex('cc2');
  const tempIdx = ring.channelIndex('temp');

  if (format === 'powerz3') {
    lines.push('ElapsedTime,Unix,VBUS,IBUS,DP,DM,CC1,CC2,TEMP,CHARGE,ENERGY');
    const unixBase = Math.floor(Date.now() / 1000);
    for (let i = 0; i < ring.n; i++) {
      const p = ring.at(i);
      const dt = (ring.tUs[p] - t0) * 1e-6;
      const v = ring.valueAt(vIdx, p);
      const a = ring.valueAt(iIdx, p);
      const dp = dpIdx >= 0 ? ring.valueAt(dpIdx, p) : 0;
      const dm = dmIdx >= 0 ? ring.valueAt(dmIdx, p) : 0;
      const cc1 = cc1Idx >= 0 ? ring.valueAt(cc1Idx, p) : 0;
      const cc2 = cc2Idx >= 0 ? ring.valueAt(cc2Idx, p) : 0;
      const tmp = tempIdx >= 0 ? ring.valueAt(tempIdx, p) : 0;
      const ah = (ring.chargeNah?.[p] || 0) * 1e-9;
      const wh = (ring.energyNwh?.[p] || 0) * 1e-9;
      lines.push(`${fmtHMS(dt)},${(unixBase + dt).toFixed(3)},${v.toFixed(6)},${a.toFixed(6)},${dp.toFixed(4)},${dm.toFixed(4)},${cc1.toFixed(4)},${cc2.toFixed(4)},${tmp.toFixed(2)},${ah.toFixed(6)},${wh.toFixed(6)}`);
    }
    return `${lines.join('\n')}\n`;
  }

  if (format === 'powerz1') {
    lines.push('Time,VBUS(V),IBUS(A),Power(W)');
    for (let i = 0; i < ring.n; i++) {
      const p = ring.at(i);
      const dt = (ring.tUs[p] - t0) * 1e-6;
      const v = ring.valueAt(vIdx, p);
      const a = ring.valueAt(iIdx, p);
      lines.push(`${fmtHMS(dt)},${v.toFixed(4)},${a.toFixed(4)},${(v * a).toFixed(4)}`);
    }
    return `${lines.join('\n')}\n`;
  }

  // Neutral format (round-trippable by parseCapture)
  lines.push(`# km-offline v1 model=${String(model).replace(/\s+/g, '_')} points=${ring.n} name=${name}`);
  lines.push(CAPTURE_HEADER);
  for (let i = 0; i < ring.n; i++) {
    const p = ring.at(i);
    const dt = (ring.tUs[p] - t0) * 1e-6;
    const v = ring.valueAt(vIdx, p);
    const a = ring.valueAt(iIdx, p);
    const w = v * a;
    const ah = (ring.chargeNah?.[p] || 0) * 1e-9;
    const wh = (ring.energyNwh?.[p] || 0) * 1e-9;
    lines.push(`${dt.toFixed(3)},${v.toFixed(6)},${a.toFixed(6)},${w.toFixed(6)},${ah.toFixed(6)},${wh.toFixed(6)}`);
  }
  return `${lines.join('\n')}\n`;
}
