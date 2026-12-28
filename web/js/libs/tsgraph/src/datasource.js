// Normalized DataSource contract + built-in LiveRingDataSource, OfflineDataSource
// (with CSV parser + client-side multi-tier rollup generation), and BackendLodDataSource.

import { SampleRing } from './ring.js';
import { HistStore } from './log/histstore.js';
import {
  TIERS,
  TIER_BIT,
  TIER_BUCKET_US,
  buildRollupChunkFromRaw,
  chooseTier,
  chunkBytes,
} from './log/planner.js';
import { coverageBands } from './log/bands.js';

function createEmitter() {
  const listeners = new Set();
  return {
    on(cb) {
      if (typeof cb !== 'function') return () => {};
      listeners.add(cb);
      return () => listeners.delete(cb);
    },
    emit(info) {
      for (const cb of [...listeners]) {
        try { cb(info); } catch {}
      }
    },
  };
}

function splitCsvLine(line, delimiter) {
  const out = [];
  let cur = '';
  let inQ = false;
  for (let i = 0; i < line.length; i++) {
    const ch = line[i];
    if (inQ) {
      if (ch === '"' && line[i + 1] === '"') {
        cur += '"';
        i++;
      } else if (ch === '"') {
        inQ = false;
      } else {
        cur += ch;
      }
    } else if (ch === '"') {
      inQ = true;
    } else if (ch === delimiter) {
      out.push(cur.trim());
      cur = '';
    } else {
      cur += ch;
    }
  }
  out.push(cur.trim());
  return out;
}

function inferUnitAndLabel(rawHeader) {
  const h = String(rawHeader || '').trim();
  const paren = /^(.+?)\s*\(([^)]+)\)\s*$/.exec(h);
  if (paren) {
    return { id: paren[1].trim().toLowerCase().replace(/[^a-z0-9]+/g, '_'), label: paren[1].trim(), unit: paren[2].trim() };
  }
  const suffix = /^([a-z0-9_]+?)_(mv|ma|mw|mwh|uv|ua|us|ms|v|a|w|wh|c|k|hz|pct|rpm|bar|psi)$/i.exec(h);
  if (suffix) {
    const rawU = suffix[2];
    const normU = rawU.length <= 2 ? rawU.toUpperCase() : rawU;
    return { id: suffix[1].toLowerCase(), label: suffix[1].toUpperCase(), unit: normU === 'C' ? '°C' : normU };
  }
  const id = h.toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_|_$/g, '') || 'col';
  return { id, label: h || id, unit: '' };
}

function detectTimeScaleUs(headerName) {
  const h = String(headerName || '').trim().toLowerCase();
  if (h.includes('us') || h.includes('micro')) return 1;
  if (h.includes('ms') || h.includes('milli')) return 1000;
  if (h.includes('ns') || h.includes('nano')) return 1e-3;
  return 1e6; // seconds default
}

/**
 * Parses arbitrary CSV text into { tUs: Float64Array, columns: Float32Array[], schema: [{ id, label, unit }], t0Us }.
 */
export function parseCsvDataset(text, { delimiter = null, timeColumn = null } = {}) {
  const lines = String(text || '')
    .replace(/\r\n?/g, '\n')
    .split('\n')
    .map((l) => l.trim())
    .filter((l) => l.length > 0 && !l.startsWith('#'));

  if (lines.length < 2) {
    throw new Error('CSV must contain a header row and at least one data row');
  }

  const headerLine = lines[0];
  const sep = delimiter || (headerLine.includes('\t') ? '\t' : (headerLine.includes(';') && !headerLine.includes(',') ? ';' : ','));
  const headers = splitCsvLine(headerLine, sep);
  if (headers.length < 2) {
    throw new Error('CSV must have at least 2 columns (time + 1 data series)');
  }

  let tColIdx = 0;
  if (timeColumn !== null && timeColumn !== undefined) {
    if (Number.isInteger(timeColumn)) {
      tColIdx = timeColumn;
    } else {
      const idx = headers.findIndex((h) => h.toLowerCase() === String(timeColumn).toLowerCase());
      if (idx >= 0) tColIdx = idx;
    }
  } else {
    const idx = headers.findIndex((h) => /^(t|t_s|t_ms|t_us|time|time_s|ts|ts_us|timestamp|elapsed|seconds|sec)$/i.test(h));
    if (idx >= 0) tColIdx = idx;
  }

  const tScaleUs = detectTimeScaleUs(headers[tColIdx]);
  const valueIndices = [];
  const schema = [];
  const seenIds = new Set();
  for (let c = 0; c < headers.length; c++) {
    if (c === tColIdx) continue;
    const meta = inferUnitAndLabel(headers[c]);
    let id = meta.id;
    let k = 2;
    while (seenIds.has(id)) id = `${meta.id}_${k++}`;
    seenIds.add(id);
    valueIndices.push(c);
    schema.push({ id, label: meta.label, unit: meta.unit, colIdx: valueIndices.length - 1 });
  }

  const maxRows = lines.length - 1;
  const tUs = new Float64Array(maxRows);
  const columns = valueIndices.map(() => new Float32Array(maxRows));
  let n = 0;
  let lastT = -Infinity;

  for (let i = 1; i < lines.length; i++) {
    const cells = splitCsvLine(lines[i], sep);
    if (cells.length <= tColIdx) continue;
    const rawT = cells[tColIdx];
    let tVal = Number(rawT);
    if (!Number.isFinite(tVal)) {
      const parsedDate = Date.parse(rawT);
      if (Number.isFinite(parsedDate)) {
        tVal = parsedDate * 1000; // ms -> us directly
      } else {
        continue;
      }
    } else {
      tVal *= tScaleUs;
    }
    if (tVal < lastT) continue; // keep monotonic order
    lastT = tVal;
    tUs[n] = tVal;
    for (let j = 0; j < valueIndices.length; j++) {
      const cell = cells[valueIndices[j]];
      const v = cell === '' || cell === undefined ? NaN : Number(cell);
      columns[j][n] = Number.isFinite(v) ? v : NaN;
    }
    n++;
  }

  if (n === 0) {
    throw new Error('CSV contained no valid numeric sample rows');
  }

  const tOut = n === maxRows ? tUs : tUs.slice(0, n);
  const colsOut = columns.map((c) => (n === maxRows ? c : c.slice(0, n)));
  return {
    tUs: tOut,
    columns: colsOut,
    schema,
    t0Us: tOut[0],
    n,
  };
}

/**
 * Live streaming data source backed by a generic SampleRing.
 */
export class LiveRingDataSource {
  constructor({
    id = 'live',
    columns = [{ id: 'ch0', scale: 1 }],
    cap = 8192,
    maxCap = 1_728_000,
    ring = null,
    t0Us = 0,
    markers = null,
  } = {}) {
    this.id = id;
    this.kind = 'live';
    this.ring = ring || new SampleRing(columns, cap, maxCap);
    this.t0Us = t0Us;
    this._markers = new Map();
    if (markers && typeof markers === 'object') {
      for (const [k, list] of Object.entries(markers)) {
        this._markers.set(k, Array.isArray(list) ? list : []);
      }
    }
    this._em = createEmitter();
  }

  push(tUs, values, meta = null) {
    if (!this.t0Us && Number.isFinite(tUs)) this.t0Us = tUs;
    this.ring.pushRow(tUs, values, meta);
    this._em.emit({ reason: 'samples' });
  }

  pushBatch(samples) {
    if (!Array.isArray(samples) || !samples.length) return;
    if (!this.t0Us && Number.isFinite(samples[0].tUs)) this.t0Us = samples[0].tUs;
    for (const s of samples) {
      this.ring.pushRow(s.tUs, s.values, s);
    }
    this._em.emit({ reason: 'samples' });
  }

  addMarker(markerId, ev) {
    let list = this._markers.get(markerId);
    if (!list) {
      list = [];
      this._markers.set(markerId, list);
    }
    list.push(ev);
    this._em.emit({ reason: 'markers', markerId });
  }

  clear() {
    this.ring.clear();
    this.t0Us = 0;
    this._em.emit({ reason: 'clear' });
  }

  getLiveRing() { return this.ring; }
  getHistStore() { return null; }
  getT0Us() { return this.t0Us || (this.ring.n ? this.ring.timeAt(0) : 0); }
  getBounds() {
    if (!this.ring.n) return { startUs: this.t0Us, endUs: this.t0Us };
    return { startUs: this.ring.timeAt(0), endUs: this.ring.timeAt(this.ring.n - 1) };
  }
  getMarkers(markerId) { return this._markers.get(markerId) || []; }
  getChunks() { return { chunks: [], fallbackChunks: [], liveIsThrottled: false }; }
  getCoverageBands(aUs, bUs) {
    if (!this.ring.n) return [];
    const startUs = this.ring.timeAt(0);
    return coverageBands({
      a: aUs,
      b: bUs,
      t0Us: this.getT0Us(),
      ringStart: startUs,
      logged: false,
      chunks: [],
    });
  }
  getHoles() { return null; }
  requestViewport() { return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 }); }
  cancelViewport() {}
  onUpdate(cb) { return this._em.on(cb); }
}

/**
 * Purely offline dataset backed by HistStore with automatic client-side
 * multi-tier rollup generation (t100ms, t1s, t10s, t1m) so large offline
 * datasets (100k–1M+ samples) zoom and pan smoothly at 60 fps with zero network.
 */
export class OfflineDataSource {
  constructor({
    id = 'offline',
    tUs,
    columns,
    schema = null,
    t0Us = null,
    markers = null,
    rollupThreshold = 2000,
    tiers = ['t100ms', 't1s', 't10s', 't1m'],
  } = {}) {
    this.id = id;
    this.kind = 'offline';
    const ts = tUs instanceof Float64Array ? tUs : Float64Array.from(tUs || []);
    const n = ts.length;
    const cols = (columns || []).map((c) => (c instanceof Float32Array ? c : Float32Array.from(c)));
    const nCh = cols.length;
    this.schema = schema || cols.map((_, idx) => ({ id: `ch${idx}`, label: `Ch ${idx + 1}`, unit: '', colIdx: idx }));
    this.t0Us = t0Us !== null && t0Us !== undefined ? t0Us : (n ? ts[0] : 0);
    this.startUs = n ? ts[0] : this.t0Us;
    this.endUs = n ? ts[n - 1] : this.t0Us;
    this.n = n;
    this.nCh = nCh;

    this.hist = new HistStore({ namespace: 'offline', session: id, t0Us: this.t0Us });
    this.hist.diskListed = true;
    this.tiersMask = TIER_BIT.raw;

    if (n > 0 && nCh > 0) {
      const rawChunk = {
        tier: 'raw',
        ch: (1 << Math.min(30, nCh)) - 1,
        nCh,
        bucketUs: 0,
        t0Us: this.t0Us,
        n,
        t: ts,
        v: cols,
        from: ts[0],
        to: ts[n - 1] + 1,
      };
      rawChunk.bytes = chunkBytes(rawChunk);
      this.hist.add(rawChunk);

      const spanUs = this.endUs - this.startUs;
      if (n >= rollupThreshold && spanUs > 0) {
        for (const tier of tiers) {
          const bUs = TIER_BUCKET_US[tier];
          if (!bUs || spanUs / bUs < 4) continue;
          const rc = buildRollupChunkFromRaw(ts, cols, tier, this.t0Us);
          if (rc && rc.n > 0 && rc.n < n * 0.75) {
            this.hist.add(rc);
            this.tiersMask |= TIER_BIT[tier] || 0;
          }
        }
      }
    }

    this._markers = new Map();
    if (markers && typeof markers === 'object') {
      for (const [k, list] of Object.entries(markers)) {
        this._markers.set(k, Array.isArray(list) ? list : []);
      }
    }
    this._em = createEmitter();
  }

  static fromArrays(opts) {
    return new OfflineDataSource(opts);
  }

  static fromCsv(text, opts = {}) {
    const parsed = parseCsvDataset(text, opts);
    return new OfflineDataSource({
      id: opts.id || 'csv',
      tUs: parsed.tUs,
      columns: parsed.columns,
      schema: parsed.schema,
      t0Us: parsed.t0Us,
      markers: opts.markers || null,
      rollupThreshold: opts.rollupThreshold,
    });
  }

  static fromJson(obj, opts = {}) {
    if (!obj || typeof obj !== 'object') throw new Error('Invalid JSON dataset');
    if (Array.isArray(obj.tUs) && Array.isArray(obj.columns)) {
      return new OfflineDataSource({ ...obj, ...opts });
    }
    if (Array.isArray(obj.samples) && obj.samples.length > 0) {
      const first = obj.samples[0];
      const keys = Object.keys(first).filter((k) => !/^(t|tUs|t_us|t_s|time|timestamp)$/i.test(k));
      const n = obj.samples.length;
      const tUs = new Float64Array(n);
      const columns = keys.map(() => new Float32Array(n));
      for (let i = 0; i < n; i++) {
        const row = obj.samples[i];
        const t = row.tUs ?? row.t_us ?? ((row.t_s ?? row.t ?? row.time ?? i) * 1e6);
        tUs[i] = Number(t);
        for (let c = 0; c < keys.length; c++) {
          const v = Number(row[keys[c]]);
          columns[c][i] = Number.isFinite(v) ? v : NaN;
        }
      }
      const schema = keys.map((k, idx) => ({ id: k, label: k, unit: '', colIdx: idx }));
      return new OfflineDataSource({ id: opts.id || 'json', tUs, columns, schema, markers: obj.markers || opts.markers });
    }
    throw new Error('JSON dataset must contain { tUs, columns } or { samples: [...] }');
  }

  getLiveRing() { return null; }
  getHistStore() { return this.hist; }
  getT0Us() { return this.t0Us; }
  getBounds() { return { startUs: this.startUs, endUs: this.endUs }; }
  getMarkers(markerId) { return this._markers.get(markerId) || []; }

  chooseTierFor(aUs, bUs, plotPx = 600) {
    return chooseTier(Math.max(1, bUs - aUs), plotPx, this.tiersMask, 1.5);
  }

  getChunks(aUs, bUs, plotPx = 600) {
    const tier = this.chooseTierFor(aUs, bUs, plotPx);
    const chunks = this.hist.query(tier, aUs, bUs);
    if (chunks.length) return { chunks, fallbackChunks: [], liveIsThrottled: false, tier };
    const raw = this.hist.query('raw', aUs, bUs);
    return { chunks: raw, fallbackChunks: [], liveIsThrottled: false, tier: 'raw' };
  }

  getCoverageBands(aUs, bUs) {
    return coverageBands({
      a: aUs,
      b: bUs,
      t0Us: this.startUs,
      tEndUs: this.endUs,
      logged: false,
      chunks: this.hist.query('raw', aUs, bUs),
    });
  }

  getHoles() { return null; }
  requestViewport() { return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 }); }
  cancelViewport() {}
  onUpdate(cb) { return this._em.on(cb); }
}

/**
 * Helper adapter wrapping any custom live + backend-LOD source implementation
 * into the normalized tsgraph DataSource contract.
 */
export class BackendLodDataSource {
  constructor(hooks = {}) {
    this._hooks = hooks;
    this._em = createEmitter();
  }

  notify(info) { this._em.emit(info); }
  getLiveRing() { return this._hooks.getLiveRing?.() ?? null; }
  getHistStore() { return this._hooks.getHistStore?.() ?? null; }
  getT0Us() { return this._hooks.getT0Us?.() ?? 0; }
  getBounds() { return this._hooks.getBounds?.() ?? { startUs: 0, endUs: 0 }; }
  getMarkers(markerId) { return this._hooks.getMarkers?.(markerId) ?? []; }
  getChunks(aUs, bUs, plotPx) { return this._hooks.getChunks?.(aUs, bUs, plotPx) ?? { chunks: [], fallbackChunks: [], liveIsThrottled: false }; }
  getCoverageBands(aUs, bUs, plotPx) { return this._hooks.getCoverageBands?.(aUs, bUs, plotPx) ?? []; }
  getHoles() { return this._hooks.getHoles?.() ?? null; }
  getAnchors() { return this._hooks.getAnchors?.() ?? null; }
  requestViewport(aUs, bUs, opts) { return this._hooks.requestViewport?.(aUs, bUs, opts) ?? Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 }); }
  cancelViewport() { this._hooks.cancelViewport?.(); }
  onUpdate(cb) {
    const offLocal = this._em.on(cb);
    const offExt = typeof this._hooks.onUpdate === 'function' ? this._hooks.onUpdate(cb) : null;
    return () => {
      offLocal();
      offExt?.();
    };
  }
}

export { TIERS, TIER_BIT };
