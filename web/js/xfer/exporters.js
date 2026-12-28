/* Streaming multi-format exporter & disk sink for board file downloads.
 *
 * Sinks:
 *  - File System Access API (window.showSaveFilePicker -> FileSystemWritableFileStream)
 *    when available in the browser.
 *  - Automatic 64 KiB chunked Blob parts + <a download> fallback otherwise.
 *
 * Formats:
 *  - raw: exact original bytes
 *  - gzip: native CompressionStream('gzip') streaming compression
 *  - csv: streaming JSON array / NDJSON / text / binary hex-dump CSV exporter
 *  - ndjson: streaming newline-delimited JSON records
 *  - json: structured JSON bundle { path, exportedAt, bytes, data }
 *  - tsgraph: offline tsgraph-compatible capture JSON bundle
 */

import { b64encode } from './link.js';
import { TransferPacer, createAbortError } from './pacer.js';
import { downloadFileChunks } from './downloader.js';

const BLOB_BLOCK_BYTES = 65536;
const textEncoder = new TextEncoder();

export const EXPORT_FORMATS = Object.freeze({
  raw: Object.freeze({
    id: 'raw',
    label: 'Original (Raw)',
    ext: '',
    mime: 'application/octet-stream',
  }),
  gzip: Object.freeze({
    id: 'gzip',
    label: 'Gzip (.gz)',
    ext: '.gz',
    mime: 'application/gzip',
  }),
  csv: Object.freeze({
    id: 'csv',
    label: 'CSV (.csv)',
    ext: '.csv',
    mime: 'text/csv;charset=utf-8',
  }),
  ndjson: Object.freeze({
    id: 'ndjson',
    label: 'NDJSON (.ndjson)',
    ext: '.ndjson',
    mime: 'application/x-ndjson',
  }),
  json: Object.freeze({
    id: 'json',
    label: 'JSON Bundle (.json)',
    ext: '.json',
    mime: 'application/json',
  }),
  tsgraph: Object.freeze({
    id: 'tsgraph',
    label: 'Offline Graph (.tsgraph.json)',
    ext: '.tsgraph.json',
    mime: 'application/json',
  }),
});

const customDecoders = [];

// Allow external modules (e.g. .lmlg USB meter log decoder) to register
// streaming decoders for csv/ndjson/tsgraph exports.
export function registerFormatDecoder(predicate, decoder) {
  customDecoders.push({ predicate, decoder });
}

export function suggestedFilename(path, format = 'raw') {
  const base = String(path || 'download.bin').split('/').filter(Boolean).pop() || 'download.bin';
  if (format === 'raw') return base;
  if (format === 'gzip') return base.endsWith('.gz') ? base : `${base}.gz`;
  const stem = base.replace(/\.(gz|json|ndjson|csv|txt|bin|log)$/i, '') || base;
  const spec = EXPORT_FORMATS[format];
  return spec ? `${stem}${spec.ext}` : base;
}

export function createMemorySink(mime = 'application/octet-stream') {
  const parts = [];
  let totalBytes = 0;
  let closed = false;
  return {
    kind: 'memory',
    async write(chunk) {
      const u8 = chunk instanceof Uint8Array ? chunk : textEncoder.encode(String(chunk));
      if (!u8.length) return;
      parts.push(new Uint8Array(u8));
      totalBytes += u8.length;
    },
    async close() {
      if (closed) return null;
      closed = true;
      const bytes = new Uint8Array(totalBytes);
      let off = 0;
      for (const p of parts) {
        bytes.set(p, off);
        off += p.length;
      }
      return { bytes, blob: new Blob([bytes], { type: mime }), outputBytes: totalBytes };
    },
    async abort() {
      parts.length = 0;
      totalBytes = 0;
      closed = true;
    },
  };
}

function createBlobDownloadSink(filename, mime) {
  const parts = [];
  let block = new Uint8Array(BLOB_BLOCK_BYTES);
  let blockUsed = 0;
  let totalBytes = 0;
  let closed = false;

  const flushBlock = () => {
    if (blockUsed > 0) {
      parts.push(block.subarray(0, blockUsed).slice());
      block = new Uint8Array(BLOB_BLOCK_BYTES);
      blockUsed = 0;
    }
  };

  return {
    kind: 'blob',
    async write(chunk) {
      const u8 = chunk instanceof Uint8Array ? chunk : textEncoder.encode(String(chunk));
      let pos = 0;
      while (pos < u8.length) {
        const space = BLOB_BLOCK_BYTES - blockUsed;
        const take = Math.min(space, u8.length - pos);
        block.set(u8.subarray(pos, pos + take), blockUsed);
        blockUsed += take;
        pos += take;
        totalBytes += take;
        if (blockUsed >= BLOB_BLOCK_BYTES) flushBlock();
      }
    },
    async close() {
      if (closed) return null;
      closed = true;
      flushBlock();
      const blob = new Blob(parts, { type: mime || 'application/octet-stream' });
      parts.length = 0;
      if (typeof document !== 'undefined' && typeof URL?.createObjectURL === 'function') {
        const a = document.createElement('a');
        const url = URL.createObjectURL(blob);
        a.href = url;
        a.download = filename;
        a.click();
        setTimeout(() => { try { URL.revokeObjectURL(url); } catch { /* ignore */ } }, 1000);
      }
      return { blob, filename, outputBytes: totalBytes };
    },
    async abort() {
      parts.length = 0;
      blockUsed = 0;
      totalBytes = 0;
      closed = true;
    },
  };
}

export async function openSaveSink(filename, mime = 'application/octet-stream', { preferPicker = true } = {}) {
  if (preferPicker && typeof window !== 'undefined' && typeof window.showSaveFilePicker === 'function') {
    try {
      const dot = filename.lastIndexOf('.');
      const ext = dot > 0 ? filename.slice(dot) : '';
      const pickerOpts = { suggestedName: filename };
      if (ext && mime) {
        pickerOpts.types = [{ description: filename, accept: { [mime.split(';')[0]]: [ext] } }];
      }
      const handle = await window.showSaveFilePicker(pickerOpts);
      const writable = await handle.createWritable();
      let totalBytes = 0;
      let closed = false;
      return {
        kind: 'fsa',
        async write(chunk) {
          const u8 = chunk instanceof Uint8Array ? chunk : textEncoder.encode(String(chunk));
          if (!u8.length) return;
          await writable.write(u8);
          totalBytes += u8.length;
        },
        async close() {
          if (closed) return null;
          closed = true;
          await writable.close();
          return { filename: handle.name || filename, outputBytes: totalBytes };
        },
        async abort() {
          if (closed) return;
          closed = true;
          try { await writable.abort(); } catch { /* ignore */ }
        },
      };
    } catch (e) {
      if (e?.name === 'AbortError') throw createAbortError('save cancelled');
      // SecurityError / cross-origin iframe / unsupported option -> fall back to Blob sink.
    }
  }
  return createBlobDownloadSink(filename, mime);
}

function concatUint8(parts, total) {
  const out = new Uint8Array(total);
  let off = 0;
  for (const p of parts) {
    out.set(p, off);
    off += p.length;
  }
  return out;
}

function isLikelyText(bytes) {
  const sample = bytes.subarray(0, Math.min(bytes.length, 4096));
  if (!sample.length) return true;
  let bad = 0;
  for (let i = 0; i < sample.length; i++) {
    const b = sample[i];
    if (b === 0) return false;
    if (b < 9 || (b > 13 && b < 32)) bad++;
  }
  return bad / sample.length < 0.05;
}

function csvCell(v) {
  if (v === null || v === undefined) return '';
  const s = typeof v === 'object' ? JSON.stringify(v) : String(v);
  return /[",\r\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
}

function parseCsvLine(line) {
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
    } else if (ch === ',') {
      out.push(cur);
      cur = '';
    } else {
      cur += ch;
    }
  }
  out.push(cur);
  return out;
}

function parseCsvTable(text) {
  const lines = text.split(/\r?\n/).filter((l) => l.trim().length > 0);
  if (lines.length < 2) return null;
  const headers = parseCsvLine(lines[0]).map((h) => h.trim());
  if (headers.length < 2 || headers.some((h) => !h)) return null;
  const rows = [];
  for (let i = 1; i < lines.length; i++) {
    const vals = parseCsvLine(lines[i]);
    const row = {};
    for (let j = 0; j < headers.length; j++) {
      const raw = vals[j] ?? '';
      const num = raw !== '' ? Number(raw) : NaN;
      row[headers[j]] = Number.isFinite(num) && raw.trim() !== '' ? num : raw;
    }
    rows.push(row);
  }
  return { headers, rows };
}

function tryParseJson(text) {
  try {
    return { ok: true, value: JSON.parse(text) };
  } catch {
    return { ok: false, value: null };
  }
}

function tryParseNdjson(text) {
  const lines = text.split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  if (!lines.length) return null;
  const rows = [];
  for (const line of lines) {
    if (!line.startsWith('{') && !line.startsWith('[')) return null;
    try {
      rows.push(JSON.parse(line));
    } catch {
      return null;
    }
  }
  return rows;
}

function objectsToCsvText(rows) {
  const cols = [];
  const seen = new Set();
  for (const r of rows) {
    if (r && typeof r === 'object' && !Array.isArray(r)) {
      for (const k of Object.keys(r)) {
        if (!seen.has(k)) {
          seen.add(k);
          cols.push(k);
        }
      }
    }
  }
  if (!cols.length) {
    return `index,value\n${rows.map((v, i) => `${i},${csvCell(v)}`).join('\n')}\n`;
  }
  const lines = [cols.map(csvCell).join(',')];
  for (const r of rows) {
    if (r && typeof r === 'object' && !Array.isArray(r)) {
      lines.push(cols.map((c) => csvCell(r[c])).join(','));
    } else {
      lines.push(csvCell(r));
    }
  }
  return `${lines.join('\n')}\n`;
}

function binaryToHexCsvLines(bytes, startOffset) {
  let out = '';
  for (let i = 0; i < bytes.length; i += 16) {
    const slice = bytes.subarray(i, Math.min(i + 16, bytes.length));
    let hex = '';
    let ascii = '';
    for (let j = 0; j < slice.length; j++) {
      const b = slice[j];
      hex += (j ? ' ' : '') + b.toString(16).padStart(2, '0');
      ascii += (b >= 32 && b < 127) ? String.fromCharCode(b) : '.';
    }
    out += `${startOffset + i},${csvCell(hex)},${csvCell(ascii)}\n`;
  }
  return out;
}

function buildTsGraphBundle(bytes, path) {
  const exportedAt = new Date().toISOString();
  const base = {
    format: 'tsgraph-capture',
    version: 1,
    path,
    exportedAt,
    sourceBytes: bytes.length,
    series: [],
  };
  if (!isLikelyText(bytes)) {
    return { ...base, note: 'Binary source; no tabular time-series columns detected.' };
  }
  const text = new TextDecoder().decode(bytes).trim();
  if (!text) return base;

  const TIME_KEYS = new Set(['t', 'time', 'ts', 'timestamp', 'ms', 'sec', 'seconds', 'elapsed', 'elapsed_ms', 'time_s', 'time_ms']);

  // 1. JSON (object with series or array of row objects)
  const jp = tryParseJson(text);
  if (jp.ok) {
    const val = jp.value;
    if (val && typeof val === 'object' && !Array.isArray(val) && Array.isArray(val.series)) {
      return { ...base, ...val, format: 'tsgraph-capture', version: 1, path, exportedAt, sourceBytes: bytes.length };
    }
    if (Array.isArray(val) && val.length && typeof val[0] === 'object' && val[0] !== null) {
      return rowsToTsGraph(base, val, TIME_KEYS);
    }
  }

  // 2. NDJSON
  const nd = tryParseNdjson(text);
  if (nd && nd.length && typeof nd[0] === 'object' && nd[0] !== null) {
    return rowsToTsGraph(base, nd, TIME_KEYS);
  }

  // 3. CSV
  const csv = parseCsvTable(text);
  if (csv && csv.rows.length) {
    return rowsToTsGraph(base, csv.rows, TIME_KEYS, csv.headers);
  }

  return { ...base, note: 'Source did not contain structured time-series columns.' };
}

function rowsToTsGraph(base, rows, timeKeys, orderedCols = null) {
  const keys = orderedCols ? [...orderedCols] : [];
  const seen = new Set(keys);
  for (const r of rows) {
    if (!r || typeof r !== 'object') continue;
    for (const k of Object.keys(r)) {
      if (!seen.has(k)) { seen.add(k); keys.push(k); }
    }
  }
  const timeKey = keys.find((k) => timeKeys.has(k.toLowerCase())) || null;
  const times = rows.map((r, i) => {
    if (timeKey && typeof r?.[timeKey] === 'number' && Number.isFinite(r[timeKey])) return r[timeKey];
    if (timeKey && r?.[timeKey] != null && Number.isFinite(Number(r[timeKey]))) return Number(r[timeKey]);
    return i;
  });
  const series = [];
  for (const k of keys) {
    if (k === timeKey) continue;
    const t = [];
    const v = [];
    for (let i = 0; i < rows.length; i++) {
      const raw = rows[i]?.[k];
      const num = typeof raw === 'number' ? raw : (raw !== '' && raw != null ? Number(raw) : NaN);
      if (Number.isFinite(num)) {
        t.push(times[i]);
        v.push(num);
      }
    }
    if (v.length) {
      series.push({ name: k, unit: '', t, v });
    }
  }
  return {
    ...base,
    timeKey: timeKey || 'index',
    columns: keys,
    rowCount: rows.length,
    series,
  };
}

export async function encodeToSink(format, chunkIter, sink, { path = '', signal } = {}) {
  if (!(format in EXPORT_FORMATS)) {
    throw new Error(`Unsupported export format: ${format}`);
  }
  let sourceBytes = 0;
  let via = 'WS';

  // Custom decoder hook (e.g. .lmlg binary logs)
  for (const entry of customDecoders) {
    const match = typeof entry.predicate === 'function'
      ? entry.predicate(path, format)
      : path.toLowerCase().endsWith(String(entry.predicate).toLowerCase());
    if (match) {
      const res = await entry.decoder({ format, chunkIter, sink, path, signal });
      if (res) return res;
    }
  }

  if (format === 'raw') {
    for await (const step of chunkIter) {
      if (signal?.aborted) throw createAbortError();
      via = step.via || via;
      sourceBytes += step.chunk.length;
      await sink.write(step.chunk);
    }
    return { sourceBytes, via };
  }

  if (format === 'gzip') {
    if (typeof CompressionStream !== 'function') {
      throw new Error('Gzip export requires browser CompressionStream support');
    }
    const cs = new CompressionStream('gzip');
    const writer = cs.writable.getWriter();
    const reader = cs.readable.getReader();

    const pumpOut = (async () => {
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        if (value?.length) await sink.write(value);
      }
    })();

    try {
      for await (const step of chunkIter) {
        if (signal?.aborted) throw createAbortError();
        via = step.via || via;
        sourceBytes += step.chunk.length;
        await writer.write(step.chunk);
      }
      await writer.close();
      await pumpOut;
    } catch (e) {
      try { await writer.abort(e); } catch { /* ignore */ }
      try { await reader.cancel(e); } catch { /* ignore */ }
      await pumpOut.catch(() => {});
      throw e;
    }
    return { sourceBytes, via };
  }

  // Structured/text conversions (csv, ndjson, json, tsgraph)
  const parts = [];
  for await (const step of chunkIter) {
    if (signal?.aborted) throw createAbortError();
    via = step.via || via;
    sourceBytes += step.chunk.length;
    parts.push(step.chunk);
  }
  const all = concatUint8(parts, sourceBytes);
  parts.length = 0;

  if (format === 'csv') {
    if (!isLikelyText(all)) {
      await sink.write(textEncoder.encode('offset,hex,ascii\n'));
      for (let off = 0; off < all.length; off += 4096) {
        const block = all.subarray(off, Math.min(off + 4096, all.length));
        await sink.write(textEncoder.encode(binaryToHexCsvLines(block, off)));
      }
      return { sourceBytes, via };
    }
    const text = new TextDecoder().decode(all);
    if (/\.csv$/i.test(path) || parseCsvTable(text)) {
      await sink.write(all);
      return { sourceBytes, via };
    }
    const jp = tryParseJson(text.trim());
    if (jp.ok && Array.isArray(jp.value)) {
      await sink.write(textEncoder.encode(objectsToCsvText(jp.value)));
      return { sourceBytes, via };
    }
    const nd = tryParseNdjson(text);
    if (nd) {
      await sink.write(textEncoder.encode(objectsToCsvText(nd)));
      return { sourceBytes, via };
    }
    // Plain text fallback: line,text
    const lines = text.split(/\r?\n/);
    await sink.write(textEncoder.encode('line,text\n'));
    for (let i = 0; i < lines.length; i++) {
      await sink.write(textEncoder.encode(`${i + 1},${csvCell(lines[i])}\n`));
    }
    return { sourceBytes, via };
  }

  if (format === 'ndjson') {
    if (!isLikelyText(all)) {
      for (let off = 0; off < all.length; off += 64) {
        const slice = all.subarray(off, Math.min(off + 64, all.length));
        const hex = Array.from(slice, (b) => b.toString(16).padStart(2, '0')).join('');
        await sink.write(textEncoder.encode(`${JSON.stringify({ offset: off, hex })}\n`));
      }
      return { sourceBytes, via };
    }
    const text = new TextDecoder().decode(all);
    const trimmed = text.trim();
    const jp = tryParseJson(trimmed);
    if (jp.ok) {
      const items = Array.isArray(jp.value) ? jp.value : [jp.value];
      for (const item of items) {
        await sink.write(textEncoder.encode(`${JSON.stringify(item)}\n`));
      }
      return { sourceBytes, via };
    }
    const nd = tryParseNdjson(text);
    if (nd) {
      for (const item of nd) {
        await sink.write(textEncoder.encode(`${JSON.stringify(item)}\n`));
      }
      return { sourceBytes, via };
    }
    const csv = parseCsvTable(text);
    if (csv) {
      for (const row of csv.rows) {
        await sink.write(textEncoder.encode(`${JSON.stringify(row)}\n`));
      }
      return { sourceBytes, via };
    }
    const lines = text.split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      await sink.write(textEncoder.encode(`${JSON.stringify({ line: i + 1, text: lines[i] })}\n`));
    }
    return { sourceBytes, via };
  }

  if (format === 'json') {
    const exportedAt = new Date().toISOString();
    let payload;
    if (!isLikelyText(all)) {
      payload = { path, exportedAt, bytes: sourceBytes, encoding: 'base64', data: b64encode(all) };
    } else {
      const text = new TextDecoder().decode(all);
      const jp = tryParseJson(text.trim());
      if (jp.ok) {
        payload = { path, exportedAt, bytes: sourceBytes, data: jp.value };
      } else {
        const csv = parseCsvTable(text);
        payload = { path, exportedAt, bytes: sourceBytes, data: csv ? csv.rows : text };
      }
    }
    await sink.write(textEncoder.encode(`${JSON.stringify(payload, null, 2)}\n`));
    return { sourceBytes, via };
  }

  if (format === 'tsgraph') {
    const bundle = buildTsGraphBundle(all, path);
    await sink.write(textEncoder.encode(`${JSON.stringify(bundle, null, 2)}\n`));
    return { sourceBytes, via };
  }

  throw new Error(`Unsupported export format: ${format}`);
}

export async function exportBoardFile({
  path,
  peer = '',
  app = null,
  ws = null,
  call = null,
  format = 'raw',
  paceMode = 'auto',
  preferHttpBulk,
  onProgress,
  onController,
  signal,
  pacer = null,
  sink = null,
  preferPicker = true,
  apiUrlFn,
  fetchFn,
} = {}) {
  if (!(format in EXPORT_FORMATS)) {
    return { ok: false, error: `Unsupported export format: ${format}` };
  }
  const spec = EXPORT_FORMATS[format];
  const filename = suggestedFilename(path, format);
  const ctrl = new AbortController();
  const onOuterAbort = () => ctrl.abort();
  if (signal) {
    if (signal.aborted) ctrl.abort();
    else signal.addEventListener('abort', onOuterAbort, { once: true });
  }

  const activePacer = pacer || new TransferPacer({ mode: paceMode });
  const targetWs = ws || (peer && app?.ws?.scope ? app.ws.scope(peer) : app?.ws) || null;
  const detachWs = (!pacer && targetWs) ? activePacer.attachWs(targetWs) : null;

  onController?.({
    pacer: activePacer,
    signal: ctrl.signal,
    pause: () => activePacer.pause(),
    resume: () => activePacer.resume(),
    cancel: () => ctrl.abort(),
    setMode: (m) => activePacer.setMode(m),
  });

  let activeSink = sink;
  try {
    if (!activeSink) {
      // Open save picker while still close to the user gesture.
      activeSink = await openSaveSink(filename, spec.mime, { preferPicker });
    }
    const chunkIter = downloadFileChunks({
      path,
      peer,
      app,
      ws: targetWs,
      call,
      pacer: activePacer,
      paceMode,
      preferHttpBulk,
      signal: ctrl.signal,
      onProgress,
      apiUrlFn,
      fetchFn,
    });
    const { sourceBytes, via } = await encodeToSink(format, chunkIter, activeSink, {
      path,
      signal: ctrl.signal,
    });
    const closed = await activeSink.close();
    return {
      ok: true,
      format,
      filename: closed?.filename || filename,
      sourceBytes,
      outputBytes: closed?.outputBytes ?? sourceBytes,
      via,
      path,
      ...(closed?.bytes ? { bytes: closed.bytes } : {}),
      ...(closed?.blob ? { blob: closed.blob } : {}),
    };
  } catch (e) {
    if (activeSink) {
      try { await activeSink.abort?.(); } catch { /* ignore */ }
    }
    if (e?.name === 'AbortError' || e?.aborted || ctrl.signal.aborted) {
      return { ok: false, aborted: true, error: 'aborted', path, format };
    }
    return {
      ok: false,
      error: e?.message || String(e),
      ...(e?.status ? { status: e.status } : {}),
      path,
      format,
    };
  } finally {
    detachWs?.();
    signal?.removeEventListener('abort', onOuterAbort);
  }
}
