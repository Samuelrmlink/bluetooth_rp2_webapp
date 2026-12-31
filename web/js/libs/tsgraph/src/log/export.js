// Generic streaming 64 KiB Blob-part CSV / TSV / JSON exporter for any
// configured series[] as well as ring/HistStore/IDB session exports,
// timestamp formats, custom channel ordering, and chronological PD interleaving.

import { CH_ENERGY, lowerBound } from './planner.js';
import { mergeIntervals, subtractIntervals } from './intervals.js';
import * as defaultIdb from './idb.js';

const PART_CHARS = 1 << 16;

export const TIMESTAMP_FORMATS = Object.freeze([
  Object.freeze({ id: 'utc_ms',  label: 'UTC ms',                                   header: 't_utc_ms' }),
  Object.freeze({ id: 'utc_iso', label: 'UTC timestamp (YYYY-MM-DD hh:mm:ss.xxms)', header: 't_utc' }),
  Object.freeze({ id: 'rel_ms',  label: 'ms since started',                         header: 't_ms' }),
  Object.freeze({ id: 'rel_s',   label: 'sec since started',                        header: 't_s' }),
  Object.freeze({ id: 'rel_hms', label: 'timestamp since started (hh:mm:ss.xxms)',  header: 't_elapsed' }),
]);

const TS_FORMAT_MAP = new Map(TIMESTAMP_FORMATS.map((f) => [f.id, f]));

const DEFAULT_PD_FIELDS = Object.freeze([
  Object.freeze({ key: 'kind', label: 'Event Type' }),
  Object.freeze({ key: 'sop', label: 'Frame Type' }),
  Object.freeze({ key: 'message', label: 'Message' }),
  Object.freeze({ key: 'summary', label: 'Summary' }),
  Object.freeze({ key: 'data', label: 'Data' }),
]);

function pad2(n) {
  return String(n).padStart(2, '0');
}

function pad3(n) {
  return String(n).padStart(3, '0');
}

function pad4(n) {
  return String(n).padStart(4, '0');
}

function fmt(v, d = 6) {
  return Number.isFinite(v) ? v.toFixed(d) : '';
}

function fmtJsonNum(v, d = 6) {
  return Number.isFinite(v) ? Number(v.toFixed(d)) : null;
}

function escapeCsvCell(value) {
  const s = String(value ?? '');
  if (/[",\n\r]/.test(s)) return `"${s.replace(/"/g, '""')}"`;
  return s;
}

function escapeTsvCell(value) {
  return String(value ?? '').replace(/[\t\r\n]/g, ' ');
}

function resolveTsFormat(tsFormat) {
  return TS_FORMAT_MAP.get(tsFormat) || TS_FORMAT_MAP.get('rel_s');
}

export function timestampHeader(tsFormat = 'rel_s') {
  return resolveTsFormat(tsFormat).header;
}

export function formatTimestamp(tUs, t0Us = 0, tsFormat = 'rel_s', wallBaseMs = 0) {
  const t = Number(tUs);
  if (!Number.isFinite(t)) return '';
  const base = Number.isFinite(Number(t0Us)) ? Number(t0Us) : 0;
  const relUs = t - base;
  const fmtSpec = resolveTsFormat(tsFormat).id;

  if (fmtSpec === 'utc_ms') {
    const wb = Number.isFinite(Number(wallBaseMs)) ? Number(wallBaseMs) : 0;
    return String(Math.round(wb + relUs / 1000));
  }
  if (fmtSpec === 'utc_iso') {
    const wb = Number.isFinite(Number(wallBaseMs)) ? Number(wallBaseMs) : 0;
    const ms = Math.round(wb + relUs / 1000);
    const d = new Date(ms);
    if (!Number.isFinite(d.getTime())) return '';
    return `${pad4(d.getUTCFullYear())}-${pad2(d.getUTCMonth() + 1)}-${pad2(d.getUTCDate())} ${pad2(d.getUTCHours())}:${pad2(d.getUTCMinutes())}:${pad2(d.getUTCSeconds())}.${pad3(d.getUTCMilliseconds())}`;
  }
  if (fmtSpec === 'rel_ms') {
    return (relUs / 1000).toFixed(3);
  }
  if (fmtSpec === 'rel_hms') {
    const totalMs = Math.round(relUs / 1000);
    const sign = totalMs < 0 ? '-' : '';
    const absMs = Math.abs(totalMs);
    const ms = absMs % 1000;
    const totalSec = Math.floor(absMs / 1000);
    const sec = totalSec % 60;
    const totalMin = Math.floor(totalSec / 60);
    const min = totalMin % 60;
    const hrs = Math.floor(totalMin / 60);
    return `${sign}${pad2(hrs)}:${pad2(min)}:${pad2(sec)}.${pad3(ms)}`;
  }
  return (relUs * 1e-6).toFixed(6);
}

export function inferWallBaseMs(session, t0Us = 0, nowMs = Date.now()) {
  const now = Number.isFinite(Number(nowMs)) ? Number(nowMs) : Date.now();
  const baseUs = Number.isFinite(Number(t0Us)) ? Number(t0Us) : 0;

  const metaWall = Number(session?.meta?.wall_start_ms);
  if (Number.isFinite(metaWall) && metaWall > 0) return metaWall;

  const directWall = Number(session?.wall_start_ms ?? session?.wallStartMs);
  if (Number.isFinite(directWall) && directWall > 0) return directWall;

  const idCandidates = [
    session?.sessionId,
    session?.logSessionId,
    session?.meta?.session_id,
    session?.desc?.logSessionId,
  ];
  for (const cand of idCandidates) {
    if (typeof cand !== 'string' || !cand) continue;
    const m = /^s(\d{9,11})_/.exec(cand.trim());
    if (m) {
      const sec = Number(m[1]);
      if (Number.isFinite(sec) && sec > 0) return sec * 1000;
    }
  }

  if (session?.kind === 'meter') {
    const lastLive = Number(session.lastLiveUs);
    if (Number.isFinite(lastLive) && lastLive > baseUs) {
      return now - (lastLive - baseUs) / 1000;
    }
    const ring = session.ring;
    if (ring && ring.n > 0 && typeof ring.timeAt === 'function') {
      const ringEnd = Number(ring.timeAt(ring.n - 1));
      if (Number.isFinite(ringEnd) && ringEnd > baseUs) {
        return now - (ringEnd - baseUs) / 1000;
      }
    }
  }

  return now;
}

function channelHeaderName(id, unit, explicitHeader = null) {
  if (explicitHeader) return String(explicitHeader);
  const u = unit ? `_${String(unit).toLowerCase().replace(/[^a-z0-9]/g, '')}` : '';
  return `${id}${u}`;
}

function resolveAdcColumns(channels, chMask, includeEnergy, orderedChannels) {
  const chList = Array.isArray(channels) ? channels : [];
  const cols = [];
  if (Array.isArray(orderedChannels)) {
    for (const raw of orderedChannels) {
      if (!raw || typeof raw !== 'object') continue;
      const isEnergy = !!raw.isEnergy || raw.id === 'energy';
      if (isEnergy) {
        const unit = raw.unit ?? 'Wh';
        cols.push({
          id: raw.id || 'energy',
          chIdx: -1,
          unit,
          isEnergy: true,
          header: channelHeaderName(raw.id || 'energy', unit, raw.header),
        });
        continue;
      }
      let chIdx = Number.isInteger(raw.chIdx) ? raw.chIdx : -1;
      if (chIdx < 0 && raw.id) {
        chIdx = chList.findIndex((c) => c && c.id === raw.id);
      }
      const ch = chIdx >= 0 ? chList[chIdx] : null;
      const id = raw.id || ch?.id || `ch${chIdx}`;
      const unit = raw.unit !== undefined ? raw.unit : (ch?.unit || '');
      cols.push({
        id,
        chIdx,
        unit,
        isEnergy: false,
        header: channelHeaderName(id, unit, raw.header),
      });
    }
    return cols;
  }

  for (let c = 0; c < chList.length; c++) {
    if (!(chMask & (1 << c))) continue;
    const ch = chList[c];
    cols.push({
      id: ch.id,
      chIdx: c,
      unit: ch.unit || '',
      isEnergy: false,
      header: channelHeaderName(ch.id, ch.unit),
    });
  }
  if (includeEnergy) {
    cols.push({
      id: 'energy',
      chIdx: -1,
      unit: 'Wh',
      isEnergy: true,
      header: 'energy_wh',
    });
  }
  return cols;
}

function normalizePdFields(pdFields) {
  if (!Array.isArray(pdFields) || pdFields.length === 0) {
    return DEFAULT_PD_FIELDS.map((f) => ({ key: f.key, label: f.label }));
  }
  const out = [];
  for (const f of pdFields) {
    if (typeof f === 'string' && f) {
      out.push({ key: f, label: f });
    } else if (f && typeof f === 'object' && f.key && f.on !== false) {
      out.push({ key: String(f.key), label: String(f.label || f.key) });
    }
  }
  return out.length ? out : DEFAULT_PD_FIELDS.map((f) => ({ key: f.key, label: f.label }));
}

function defaultFormatPdEvent(ev, { t0Us, tsFormat, wallBaseMs }) {
  if (!ev || typeof ev !== 'object') return {};
  return {
    t: formatTimestamp(ev.tUs, t0Us, tsFormat, wallBaseMs),
    kind: ev.kind ?? '',
    sop: ev.sop !== undefined ? String(ev.sop) : '',
    message: ev.message ?? '',
    summary: ev.summary ?? '',
    len: ev.dataLen !== undefined ? String(ev.dataLen) : '',
    sop_n: ev.sop !== undefined ? String(ev.sop) : '',
    dev_ms: ev.devMs ? String(ev.devMs) : '',
    t_us: Number.isFinite(Number(ev.tUs)) ? String(Math.round(Number(ev.tUs))) : '',
    data: ev.dataHex ?? '',
  };
}

export function csvHeader(channels, chMask, includeEnergy = true) {
  const cols = ['t_s'];
  for (let c = 0; c < channels.length; c++) {
    if (!(chMask & (1 << c))) continue;
    const ch = channels[c];
    const u = ch.unit ? `_${ch.unit.toLowerCase().replace(/[^a-z0-9]/g, '')}` : '';
    cols.push(`${ch.id}${u}`);
  }
  if (includeEnergy) cols.push('energy_wh');
  return `${cols.join(',')}\n`;
}

export function chunkCsv(chunk, from, to, t0Us, channels, chMask, includeEnergy = true) {
  const i0 = lowerBound(chunk.t, chunk.n, from);
  const i1 = lowerBound(chunk.t, chunk.n, to + 1);
  let s = '';
  for (let i = i0; i < i1; i++) {
    const t = chunk.t[i];
    let row = fmt((t - t0Us) * 1e-6, 6);
    for (let c = 0; c < channels.length; c++) {
      if (!(chMask & (1 << c))) continue;
      const col = chunk.v?.[c];
      row += `,${col ? fmt(col[i], 6) : ''}`;
    }
    if (includeEnergy) row += `,${chunk.energy ? fmt(chunk.energy[i] * 1e-9, 9) : ''}`;
    s += `${row}\n`;
  }
  return s;
}

export function ringCsv(ring, from, to, t0Us, channels, chMask, includeEnergy = true) {
  const i0 = ring.lowerBound(from);
  const i1 = ring.lowerBound(to + 1);
  let s = '';
  for (let i = i0; i < i1; i++) {
    const p = ring.at(i);
    const t = ring.tUs[p];
    let row = fmt((t - t0Us) * 1e-6, 6);
    for (let c = 0; c < channels.length; c++) {
      if (!(chMask & (1 << c))) continue;
      row += `,${fmt(ring.valueAt(c, p), 6)}`;
    }
    if (includeEnergy) row += `,${fmt(ring.energyNwh[p] * 1e-9, 9)}`;
    s += `${row}\n`;
  }
  return s;
}

// Generic CSV exporter for any tsgraph series snapshot { xs, ysById, series }.
export function exportCsv({ xs, ysById, series, timeHeader = 't_s' } = {}) {
  const list = Array.isArray(series) ? series : [];
  const headers = [timeHeader, ...list.map((s) => {
    const u = s.unit ? `_${String(s.unit).toLowerCase().replace(/[^a-z0-9]/g, '')}` : '';
    return `${s.id}${u}`;
  })];
  const parts = [`${headers.join(',')}\n`];
  let buf = '';
  const n = xs?.length || 0;
  for (let i = 0; i < n; i++) {
    let row = fmt(xs[i], 6);
    for (const s of list) {
      const arr = ysById?.get ? ysById.get(s.id) : ysById?.[s.id];
      const v = arr ? arr[i] : NaN;
      row += `,${fmt(v, Math.max(4, s.decimals ?? 4))}`;
    }
    buf += `${row}\n`;
    if (buf.length >= PART_CHARS) {
      parts.push(buf);
      buf = '';
    }
  }
  if (buf) parts.push(buf);
  return new Blob(parts, { type: 'text/csv;charset=utf-8' });
}

export async function runExport(o) {
  const {
    session,
    channels,
    from: rawFrom,
    to: rawTo,
    t0Us: rawT0Us = 0,
    chMask = 0,
    includeEnergy = !!(chMask & CH_ENERGY),
    orderedChannels = null,
    format: rawFormat = 'csv',
    tsFormat: rawTsFormat = 'rel_s',
    wallBaseMs: rawWallBaseMs = 0,
    interleavePd = false,
    pdFields: rawPdFields = null,
    formatPdEvent = null,
    current = true,
    fetchRange = null,
    fetchPd = null,
    wantPd = false,
    signal = null,
    onProgress = null,
    idb = session?.hist?.idb || defaultIdb,
  } = o;

  const format = rawFormat === 'tsv' ? 'tsv' : rawFormat === 'json' ? 'json' : 'csv';
  const ext = format;
  const mime = format === 'tsv'
    ? 'text/tab-separated-values;charset=utf-8'
    : format === 'json'
      ? 'application/json;charset=utf-8'
      : 'text/csv;charset=utf-8';

  const tsSpec = resolveTsFormat(rawTsFormat);
  const tsFormat = tsSpec.id;
  const tsHeader = tsSpec.header;
  const isUtc = tsFormat === 'utc_ms' || tsFormat === 'utc_iso';

  const store = current ? session?.hist : null;
  const ring = current ? session?.ring : null;
  const ringStart = ring && ring.n ? ring.timeAt(0) : Infinity;
  const ringEnd = ring && ring.n ? ring.timeAt(ring.n - 1) : -Infinity;

  const from = rawFrom != null ? rawFrom : (ringStart < Infinity ? ringStart : (Number(rawT0Us) || 0));
  const to = rawTo != null ? rawTo : (ringEnd > -Infinity ? ringEnd : from);
  const t0Us = rawT0Us != null ? Number(rawT0Us) : from;
  const wallBaseMs = (Number.isFinite(Number(rawWallBaseMs)) && Number(rawWallBaseMs) > 0)
    ? Number(rawWallBaseMs)
    : (isUtc ? inferWallBaseMs(session, t0Us) : 0);

  const adcCols = resolveAdcColumns(channels, chMask, includeEnergy, orderedChannels);
  const pdCols = interleavePd ? normalizePdFields(rawPdFields) : [];
  const sep = format === 'tsv' ? '\t' : ',';
  const cellEsc = format === 'tsv' ? escapeTsvCell : escapeCsvCell;

  const check = () => {
    if (signal && signal.cancelled) throw new Error('cancelled');
  };

  // Gather PD events upfront when interleaving (or after ADC when separate).
  const collectPdEvents = async () => {
    let evs = [];
    if (current && session?.pdRing?.n) {
      const pd = session.pdRing;
      for (let i = pd.lowerBound(from); i < pd.n && pd.timeAt(i) <= to; i++) {
        evs.push(pd.get(i));
      }
    }
    if (typeof fetchPd === 'function') {
      check();
      const extra = await fetchPd(from, to, signal);
      if (Array.isArray(extra) && extra.length) {
        evs.push(...extra);
      }
    }
    if (evs.length) {
      evs = evs.filter((e) => e && Number.isFinite(Number(e.tUs)) && e.tUs >= from && e.tUs <= to);
      evs.sort((a, b) => a.tUs - b.tUs);
      const seen = new Set();
      evs = evs.filter((e) => {
        const k = `${e.tUs}|${e.kind}|${e.sop || 0}|${e.dataHex || ''}|${e.ev || 0}`;
        if (seen.has(k)) return false;
        seen.add(k);
        return true;
      });
    }
    return evs;
  };

  let pdEvents = [];
  if (interleavePd) {
    pdEvents = await collectPdEvents();
  }

  const parts = [];
  let buf = '';
  let rows = 0;
  let jsonStarted = false;
  const totalSpan = Math.max(1, to - from);
  const progress = { done: 0, total: totalSpan, fetched: 0, cached: 0 };

  const flush = (force) => {
    if (buf.length >= PART_CHARS || (force && buf)) {
      parts.push(buf);
      buf = '';
    }
  };
  const appendRaw = (text) => {
    if (!text) return;
    buf += text;
    flush(false);
  };

  if (format !== 'json') {
    const headerCells = interleavePd
      ? ['type', tsHeader, ...adcCols.map((c) => c.header), ...pdCols.map((f) => f.label)]
      : [tsHeader, ...adcCols.map((c) => c.header)];
    parts.push(`${headerCells.map(cellEsc).join(sep)}\n`);
  }

  const emptyPdSuffix = interleavePd && pdCols.length
    ? sep + new Array(pdCols.length).fill('').join(sep)
    : '';
  const emptyAdcCells = interleavePd ? new Array(adcCols.length).fill('') : [];

  const emitJsonObj = (obj) => {
    if (!jsonStarted) {
      appendRaw(`[\n${JSON.stringify(obj)}`);
      jsonStarted = true;
    } else {
      appendRaw(`,\n${JSON.stringify(obj)}`);
    }
    rows++;
  };

  const emitPdRow = (ev, index) => {
    const tsVal = formatTimestamp(ev.tUs, t0Us, tsFormat, wallBaseMs);
    const pdMap = typeof formatPdEvent === 'function'
      ? (formatPdEvent(ev, { index, t0Us, tsFormat, wallBaseMs }) || {})
      : defaultFormatPdEvent(ev, { t0Us, tsFormat, wallBaseMs });

    if (format === 'json') {
      const obj = { type: 'pd', [tsHeader]: tsVal };
      for (const f of pdCols) obj[f.key] = pdMap[f.key] ?? '';
      emitJsonObj(obj);
      return;
    }
    const rowCells = ['PD', tsVal, ...emptyAdcCells, ...pdCols.map((f) => pdMap[f.key] ?? '')];
    appendRaw(`${rowCells.map(cellEsc).join(sep)}\n`);
    rows++;
  };

  let pdCursor = 0;
  const emitPdBefore = (limitTUs) => {
    if (!interleavePd) return;
    while (pdCursor < pdEvents.length && pdEvents[pdCursor].tUs < limitTUs) {
      emitPdRow(pdEvents[pdCursor], pdCursor);
      pdCursor++;
    }
  };

  const emitAdcSample = (t, readVal, energyNwh) => {
    emitPdBefore(t);
    const tsVal = formatTimestamp(t, t0Us, tsFormat, wallBaseMs);

    if (format === 'json') {
      const obj = interleavePd ? { type: 'adc', [tsHeader]: tsVal } : { [tsHeader]: tsVal };
      for (let k = 0; k < adcCols.length; k++) {
        const col = adcCols[k];
        if (col.isEnergy) {
          obj[col.header] = Number.isFinite(energyNwh) ? fmtJsonNum(energyNwh * 1e-9, 9) : null;
        } else {
          obj[col.header] = fmtJsonNum(readVal(col.chIdx), 6);
        }
      }
      emitJsonObj(obj);
      return;
    }

    let line = interleavePd ? `ADC${sep}${cellEsc(tsVal)}` : cellEsc(tsVal);
    for (let k = 0; k < adcCols.length; k++) {
      const col = adcCols[k];
      if (col.isEnergy) {
        line += `${sep}${Number.isFinite(energyNwh) ? fmt(energyNwh * 1e-9, 9) : ''}`;
      } else {
        line += `${sep}${fmt(readVal(col.chIdx), 6)}`;
      }
    }
    if (emptyPdSuffix) line += emptyPdSuffix;
    appendRaw(`${line}\n`);
    rows++;
  };

  const emitChunkRange = (chunk, lo, hi) => {
    if (!chunk || !chunk.n || lo > hi) return;
    const i0 = lowerBound(chunk.t, chunk.n, lo);
    const i1 = lowerBound(chunk.t, chunk.n, hi + 1);
    for (let i = i0; i < i1; i++) {
      const t = chunk.t[i];
      const eNwh = chunk.energy ? chunk.energy[i] : NaN;
      emitAdcSample(t, (c) => {
        const arr = c >= 0 ? chunk.v?.[c] : null;
        return arr ? arr[i] : NaN;
      }, eNwh);
    }
  };

  const emitRingRange = (r, lo, hi) => {
    if (!r || !r.n || lo > hi) return;
    const i0 = r.lowerBound(lo);
    const i1 = r.lowerBound(hi + 1);
    for (let i = i0; i < i1; i++) {
      const p = r.at(i);
      const t = r.tUs[p];
      const eNwh = r.energyNwh ? r.energyNwh[p] : NaN;
      emitAdcSample(t, (c) => (c >= 0 ? r.valueAt(c, p) : NaN), eNwh);
    }
  };

  const pieces = [];
  const ram = store ? store.query('raw', from, to + 1) : [];
  const serial = session?.desc?.serial || session?.serial || '';
  const sessId = session?.logSessionId || session?.sessionId || '';
  let diskRows = [];
  if (current && serial && sessId && idb?.listSession) {
    try {
      const listed = await idb.listSession(serial, sessId);
      diskRows = (Array.isArray(listed) ? listed : [])
        .filter((r) => r.tier === 'raw' && r.to > from && r.from <= to);
    } catch {
      diskRows = [];
    }
  }

  for (const c of ram) {
    const pFrom = Math.max(from, c.from);
    const pTo = Math.min(to, c.to);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, Math.max(pFrom + 1, c.to)), chunk: c });
  }
  for (const d of diskRows) {
    if (ram.some((c) => c.from === d.from)) continue;
    const pFrom = Math.max(from, d.from);
    const pTo = Math.min(to, d.to);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, Math.max(pFrom + 1, d.to)), disk: d });
  }
  if (ring && ring.n && ringStart <= to && ringEnd >= from) {
    const pFrom = Math.max(from, ringStart);
    const pTo = Math.min(to, ringEnd);
    pieces.push({ from: pFrom, to: pTo, covTo: Math.min(to + 1, pTo + 1), ring: true });
  }

  const have = mergeIntervals(pieces.map((p) => [p.from, p.covTo]));
  if (typeof fetchRange === 'function') {
    for (const m of subtractIntervals(from, to + 1, have)) {
      pieces.push({ from: m[0], to: m[1] - 1, covTo: m[1], fetch: true });
    }
  }
  pieces.sort((p, q) => p.from - q.from);

  for (const p of pieces) {
    check();
    if (p.chunk) {
      emitChunkRange(p.chunk, p.from, Math.min(p.to, ringStart - 1));
      progress.cached++;
    } else if (p.disk) {
      const c = await idb.getChunk(p.disk.key);
      if (c) emitChunkRange(c, p.from, Math.min(p.to, ringStart - 1));
      progress.cached++;
    } else if (p.ring) {
      emitRingRange(ring, p.from, p.to);
    } else if (p.fetch && typeof fetchRange === 'function') {
      const fetchedChunk = await fetchRange(p.from, p.to, signal);
      if (fetchedChunk && fetchedChunk.n) {
        emitChunkRange(fetchedChunk, p.from, p.to);
      }
      progress.fetched++;
    }
    progress.done = Math.min(progress.total, Math.max(progress.done, p.to - from));
    onProgress?.(progress);
  }

  if (interleavePd) {
    while (pdCursor < pdEvents.length) {
      emitPdRow(pdEvents[pdCursor], pdCursor);
      pdCursor++;
    }
  }

  if (format === 'json') {
    appendRaw(jsonStarted ? '\n]\n' : '[]\n');
  }
  flush(true);

  if (!interleavePd && wantPd) {
    pdEvents = await collectPdEvents();
  }

  const blob = new Blob(parts, { type: mime });
  return {
    blob,
    csv: blob,
    rows,
    pdEvents,
    mime,
    ext,
  };
}

export function downloadBlob(filename, blob) {
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.hidden = true;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
