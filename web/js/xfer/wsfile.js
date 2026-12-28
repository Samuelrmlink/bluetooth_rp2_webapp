/* Chunked fs.read / fs.write on the board websocket. One chunk is in flight.
 * `busy` retries the same offset (the link was kept for telemetry). HTTP
 * transfers stay in fs.js. `node`, when set, is the mDNS name of the other
 * board and is the first field the socket's board looks at. Omit it when
 * this socket is already that board. */

import { FILE_RAW, b64encode, b64decode } from './link.js';
import { TransferPacer } from './pacer.js';

const BUSY_CAP = 200;

const yieldTurn = () => new Promise((resolve) => setTimeout(resolve, 0));
const waitMs = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const isBusyCode = (code) => code === 'busy' || code === 'peer_fwd_busy';
const nowMs = () => (typeof performance !== 'undefined' && typeof performance.now === 'function'
  ? performance.now()
  : Date.now());

function concat(parts) {
  const n = parts.reduce((s, p) => s + p.length, 0);
  const out = new Uint8Array(n);
  let o = 0;
  for (const p of parts) {
    out.set(p, o);
    o += p.length;
  }
  return out;
}

async function callOp(call, op, params, node) {
  return node ? call(op, params, node) : call(op, params);
}

function resolvePacer({ pacer, maxBytesPerSec, interChunkMs }) {
  if (pacer) return pacer;
  if ((Number(maxBytesPerSec) || 0) > 0 || (Number(interChunkMs) || 0) > 0) {
    return new TransferPacer({
      mode: 'balanced',
      maxBytesPerSec: Number(maxBytesPerSec) || 0,
      minGapMs: (Number(interChunkMs) || 0) > 0 ? Number(interChunkMs) : 0,
    });
  }
  return null;
}

export async function* streamChunks(call, path, {
  signal,
  onProgress,
  node,
  raw = FILE_RAW,
  busyCap = BUSY_CAP,
  startOffset = 0,
  pacer = null,
  maxBytesPerSec = 0,
  interChunkMs = 0,
} = {}) {
  const activePacer = resolvePacer({ pacer, maxBytesPerSec, interChunkMs });
  let offset = Math.max(0, Number(startOffset) || 0);
  let total = 0;
  let busy = 0;
  let encoding = null;

  for (;;) {
    if (signal?.aborted) {
      const err = new Error('aborted');
      err.name = 'AbortError';
      err.aborted = true;
      throw err;
    }
    if (activePacer) {
      await activePacer.beforeChunk(signal);
    }
    let result;
    const t0 = nowMs();
    try {
      result = await callOp(call, 'fs.read', { path, offset, len: raw }, node);
      busy = 0;
    } catch (e) {
      if (isBusyCode(e?.code)) {
        if (++busy > busyCap) {
          throw Object.assign(new Error(e.message || e.code), { code: e.code });
        }
        activePacer?.noteRpcLatency?.(250);
        if (e.code === 'peer_fwd_busy') {
          await waitMs(40 * Math.min(busy, 5));
        } else {
          await yieldTurn();
        }
        continue;
      }
      throw Object.assign(new Error(e?.message || 'read failed'), { code: e?.code });
    }
    const dtMs = nowMs() - t0;
    if (offset === 0 && typeof result?.encoding === 'string' && result.encoding) {
      encoding = result.encoding;
    }
    const chunk = result?.data ? b64decode(result.data) : new Uint8Array(0);
    const chunkOffset = offset;
    offset += chunk.length;
    total = Number(result?.size ?? offset);
    onProgress?.({ got: offset, total });
    if (chunk.length) {
      yield { chunk, offset: chunkOffset, total, encoding };
    }
    const eof = result?.eof === true || chunk.length === 0;
    if (eof) break;
    if (activePacer) {
      await activePacer.afterChunk(chunk.length, dtMs, signal, { isSlice: false });
    } else {
      await yieldTurn();
    }
  }
}

export async function readChunks(call, path, {
  signal,
  onProgress,
  onChunk,
  node,
  raw = FILE_RAW,
  busyCap = BUSY_CAP,
  startOffset = 0,
  collect = true,
  pacer = null,
  maxBytesPerSec = 0,
  interChunkMs = 0,
} = {}) {
  const activePacer = resolvePacer({ pacer, maxBytesPerSec, interChunkMs });
  let offset = Math.max(0, Number(startOffset) || 0);
  let total = 0;
  let busy = 0;
  let encoding = null;
  const parts = [];
  for (;;) {
    if (signal?.aborted) return { ok: false, aborted: true, bytes: concat(parts), got: offset, encoding };
    if (activePacer) {
      try {
        await activePacer.beforeChunk(signal);
      } catch (e) {
        if (e?.name === 'AbortError' || e?.aborted || signal?.aborted) {
          return { ok: false, aborted: true, bytes: concat(parts), got: offset, encoding };
        }
        return { ok: false, error: e?.message || 'pacer failed', bytes: concat(parts), got: offset, encoding };
      }
    }
    let result;
    const t0 = nowMs();
    try {
      result = await callOp(call, 'fs.read', { path, offset, len: raw }, node);
      busy = 0;
    } catch (e) {
      if (isBusyCode(e?.code)) {
        if (++busy > busyCap) return { ok: false, error: e.message || e.code, code: e.code, bytes: concat(parts), got: offset, encoding };
        activePacer?.noteRpcLatency?.(250);
        if (e.code === 'peer_fwd_busy') {
          await waitMs(40 * Math.min(busy, 5));
        } else {
          await yieldTurn();
        }
        continue;
      }
      return { ok: false, error: e?.message || 'read failed', code: e?.code, bytes: concat(parts), got: offset, encoding };
    }
    const dtMs = nowMs() - t0;
    if (offset === 0 && typeof result?.encoding === 'string' && result.encoding) {
      encoding = result.encoding;
    }
    const chunk = result?.data ? b64decode(result.data) : new Uint8Array(0);
    const chunkOffset = offset;
    if (chunk.length) {
      if (collect) parts.push(chunk);
      if (onChunk) await onChunk(chunk, { offset: chunkOffset, total: Number(result?.size ?? (offset + chunk.length)), encoding });
    }
    offset += chunk.length;
    total = Number(result?.size ?? offset);
    onProgress?.({ got: offset, total });
    const eof = result?.eof === true || chunk.length === 0;
    if (eof) break;
    if (activePacer) {
      try {
        await activePacer.afterChunk(chunk.length, dtMs, signal, { isSlice: false });
      } catch (e) {
        if (e?.name === 'AbortError' || e?.aborted || signal?.aborted) {
          return { ok: false, aborted: true, bytes: concat(parts), got: offset, encoding };
        }
        return { ok: false, error: e?.message || 'pacer failed', bytes: concat(parts), got: offset, encoding };
      }
    } else {
      await yieldTurn();
    }
  }
  return { ok: true, bytes: concat(parts), size: total, got: offset, encoding };
}

export async function writeChunks(call, path, bytes, { signal, onProgress, node, raw = FILE_RAW, busyCap = BUSY_CAP } = {}) {
  const src = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let offset = 0;
  let busy = 0;
  const total = src.length;
  while (offset < total || (offset === 0 && total === 0)) {
    if (signal?.aborted) return { ok: false, aborted: true, got: offset, total };
    const n = Math.min(raw, total - offset);
    const slice = src.subarray(offset, offset + n);
    try {
      await callOp(call, 'fs.write', {
        path,
        offset,
        data: b64encode(slice),
        truncate: offset === 0,
      }, node);
      busy = 0;
    } catch (e) {
      if (isBusyCode(e?.code)) {
        if (++busy > busyCap) return { ok: false, error: e.message || e.code, code: e.code, got: offset, total };
        if (e.code === 'peer_fwd_busy') {
          await waitMs(40 * Math.min(busy, 5));
        } else {
          await yieldTurn();
        }
        continue;
      }
      return { ok: false, error: e?.message || 'write failed', code: e?.code, got: offset, total };
    }
    offset += n;
    onProgress?.({ got: offset, total });
    if (total === 0) break;
    await yieldTurn();
  }
  return { ok: true, got: offset, total };
}
