// Generic streaming 64 KiB Blob-part CSV exporter for any configured series[]
// as well as legacy ring/HistStore/IDB session exports.

import { CH_ENERGY, lowerBound } from './planner.js';
import { mergeIntervals, subtractIntervals } from './intervals.js';
import * as defaultIdb from './idb.js';

const PART_CHARS = 1 << 16;

function fmt(v, d = 6) {
  return Number.isFinite(v) ? v.toFixed(d) : '';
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
    from,
    to,
    t0Us,
    chMask,
    includeEnergy = !!(chMask & CH_ENERGY),
    current = true,
    fetchRange = null,
    fetchPd = null,
    wantPd = false,
    signal = null,
    onProgress = null,
    idb = session?.hist?.idb || defaultIdb,
  } = o;

  const parts = [csvHeader(channels, chMask, includeEnergy)];
  let buf = '';
  let rows = 0;
  const totalSpan = Math.max(1, to - from);
  const progress = { done: 0, total: totalSpan, fetched: 0, cached: 0 };

  const flush = (force) => {
    if (buf.length >= PART_CHARS || (force && buf)) {
      parts.push(buf);
      buf = '';
    }
  };
  const emit = (text) => {
    if (!text) return;
    buf += text;
    for (let i = 0; i < text.length; i++) if (text.charCodeAt(i) === 10) rows++;
    flush(false);
  };
  const check = () => {
    if (signal && signal.cancelled) throw new Error('cancelled');
  };

  const store = current ? session?.hist : null;
  const ring = current ? session?.ring : null;
  const ringStart = ring && ring.n ? ring.timeAt(0) : Infinity;

  const pieces = [];
  const ram = store ? store.query('raw', from, to + 1) : [];
  const serial = session?.desc?.serial || session?.serial || '';
  const sessId = session?.logSessionId || session?.sessionId || '';
  const diskRows = (serial && sessId && idb?.listSession)
    ? (await idb.listSession(serial, sessId)).filter((r) => r.tier === 'raw' && r.to > from && r.from <= to)
    : [];

  for (const c of ram) pieces.push({ from: Math.max(from, c.from), to: Math.min(to, c.to), chunk: c });
  for (const d of diskRows) {
    if (ram.some((c) => c.from === d.from)) continue;
    pieces.push({ from: Math.max(from, d.from), to: Math.min(to, d.to), disk: d });
  }
  if (ring && ring.n && ringStart <= to) {
    pieces.push({ from: Math.max(from, ringStart), to: Math.min(to, ring.timeAt(ring.n - 1)), ring: true });
  }

  const have = mergeIntervals(pieces.map((p) => [p.from, p.to]));
  if (typeof fetchRange === 'function') {
    for (const m of subtractIntervals(from, to + 1, have)) {
      pieces.push({ from: m[0], to: m[1] - 1, fetch: true });
    }
  }
  pieces.sort((p, q) => p.from - q.from);

  for (const p of pieces) {
    check();
    if (p.chunk) {
      emit(chunkCsv(p.chunk, p.from, Math.min(p.to, ringStart - 1), t0Us, channels, chMask, includeEnergy));
      progress.cached++;
    } else if (p.disk) {
      const c = await idb.getChunk(p.disk.key);
      if (c) emit(chunkCsv(c, p.from, Math.min(p.to, ringStart - 1), t0Us, channels, chMask, includeEnergy));
      progress.cached++;
    } else if (p.ring) {
      emit(ringCsv(ring, p.from, p.to, t0Us, channels, chMask, includeEnergy));
    } else if (p.fetch && typeof fetchRange === 'function') {
      const fetchedChunk = await fetchRange(p.from, p.to, signal);
      if (fetchedChunk && fetchedChunk.n) {
        emit(chunkCsv(fetchedChunk, p.from, p.to, t0Us, channels, chMask, includeEnergy));
      }
      progress.fetched++;
    }
    progress.done = Math.min(progress.total, Math.max(progress.done, p.to - from));
    onProgress?.(progress);
  }
  flush(true);

  let pdEvents = [];
  if (wantPd) {
    if (current && session?.pdRing?.n) {
      const pd = session.pdRing;
      for (let i = pd.lowerBound(from); i < pd.n && pd.timeAt(i) <= to; i++) {
        pdEvents.push(pd.get(i));
      }
    }
    if (typeof fetchPd === 'function') {
      const extra = await fetchPd(from, to, signal);
      if (Array.isArray(extra) && extra.length) {
        pdEvents.push(...extra);
        pdEvents.sort((a, b) => a.tUs - b.tUs);
        const seen = new Set();
        pdEvents = pdEvents.filter((e) => {
          const k = `${e.tUs}|${e.kind}|${e.dataHex}|${e.ev}`;
          if (seen.has(k)) return false;
          seen.add(k);
          return true;
        });
      }
    }
  }

  return {
    csv: new Blob(parts, { type: 'text/csv;charset=utf-8' }),
    rows,
    pdEvents,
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
