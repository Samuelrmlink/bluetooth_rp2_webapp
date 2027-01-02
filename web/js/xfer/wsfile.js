/* Chunked fs.read / fs.write on the board websocket. One chunk is in flight.
 * `busy` retries the same offset (the link was kept for telemetry). HTTP
 * transfers stay in fs.js. `node`, when set, is the mDNS name of the other
 * board and is the first field the socket's board looks at. Omit it when
 * this socket is already that board. */

import { FILE_RAW, b64encode, b64decode } from './link.js';
import { TransferPacer } from './pacer.js';

const BUSY_CAP = 200;
const TIMEOUT_CAP = 4;

// Track active streams per transport `call` function so concurrent pane loads
// (e.g. Editor + Scanner + Meter Graph) don't multiply their inflight windows
// and overflow a small MCU's WebSocket RX ring.
const activeStreamsByCall = new WeakMap();

const yieldTurn = () => new Promise((resolve) => setTimeout(resolve, 0));
const waitMs = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const isBusyCode = (code) => code === 'busy' || code === 'peer_fwd_busy';
const isTimeoutCode = (code) => code === 'timeout';
const busyWaitMs = (code, hits) => (
  code === 'peer_fwd_busy'
    ? 40 * Math.min(hits, 6)
    : Math.min(120, 10 * Math.min(hits, 12))
);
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

function defaultMaxInflight(path, node) {
  const clean = String(path || '').replace(/^\/+/, '');
  // SD worker on firmware is single-slot; keep sequential.
  if (clean === 'sd' || clean.startsWith('sd/')) return 1;
  return node ? 6 : 12;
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
  maxInflight = null,
  streamKey = null,
} = {}) {
  const activePacer = resolvePacer({ pacer, maxBytesPerSec, interChunkMs });
  const startOff = Math.max(0, Number(startOffset) || 0);
  const maxWin = Math.max(1, Number(maxInflight ?? defaultMaxInflight(path, node)) || 1);
  const trackKey = (streamKey && (typeof streamKey === 'object' || typeof streamKey === 'function'))
    ? streamKey
    : (typeof call === 'function' ? call : null);

  if (trackKey) {
    activeStreamsByCall.set(trackKey, (activeStreamsByCall.get(trackKey) || 0) + 1);
  }
  try {

  const checkAbort = () => {
    if (signal?.aborted) {
      const err = new Error('aborted');
      err.name = 'AbortError';
      err.aborted = true;
      throw err;
    }
  };

  // Phase 1: probe first chunk with W=1 to learn total size, encoding, and server chunk size.
  let total = 0;
  let encoding = null;
  let busy = 0;
  let timeouts = 0;
  let firstChunk = null;
  let firstEof = false;
  let firstDtMs = 0;

  for (;;) {
    checkAbort();
    if (activePacer) await activePacer.beforeChunk(signal);
    const t0 = nowMs();
    let result;
    try {
      result = await callOp(call, 'fs.read', { path, offset: startOff, len: raw }, node);
      busy = 0;
    } catch (e) {
      if (isBusyCode(e?.code)) {
        if (++busy > busyCap) {
          throw Object.assign(new Error(e.message || e.code), { code: e.code });
        }
        activePacer?.noteRpcLatency?.(250);
        await waitMs(busyWaitMs(e.code, busy));
        continue;
      }
      if (isTimeoutCode(e?.code) && ++timeouts <= TIMEOUT_CAP) {
        activePacer?.noteRpcLatency?.(500);
        await waitMs(150 * timeouts);
        continue;
      }
      throw Object.assign(new Error(e?.message || 'read failed'), { code: e?.code });
    }
    firstDtMs = nowMs() - t0;
    if (startOff === 0 && typeof result?.encoding === 'string' && result.encoding) {
      encoding = result.encoding;
    }
    firstChunk = result?.data ? b64decode(result.data) : new Uint8Array(0);
    total = Number(result?.size ?? (startOff + firstChunk.length));
    firstEof = result?.eof === true || firstChunk.length === 0;
    break;
  }

  let nextEmit = startOff + firstChunk.length;
  onProgress?.({ got: nextEmit, total });
  if (firstChunk.length) {
    yield { chunk: firstChunk, offset: startOff, total, encoding };
  }
  if (firstEof) return;

  const stepLen = Math.max(1, firstChunk.length);

  // If maxWin === 1 or total is unknown/already satisfied, use simple sequential loop.
  if (maxWin <= 1 || !(total > nextEmit)) {
    if (activePacer) {
      await activePacer.afterChunk(firstChunk.length, firstDtMs, signal, { isSlice: false });
    } else {
      await yieldTurn();
    }
    let offset = nextEmit;
    for (;;) {
      checkAbort();
      if (activePacer) await activePacer.beforeChunk(signal);
      const t0 = nowMs();
      let result;
      try {
        result = await callOp(call, 'fs.read', { path, offset, len: raw }, node);
        busy = 0;
      } catch (e) {
        if (isBusyCode(e?.code)) {
          if (++busy > busyCap) {
            throw Object.assign(new Error(e.message || e.code), { code: e.code });
          }
          activePacer?.noteRpcLatency?.(250);
          await waitMs(busyWaitMs(e.code, busy));
          continue;
        }
        if (isTimeoutCode(e?.code) && ++timeouts <= TIMEOUT_CAP) {
          activePacer?.noteRpcLatency?.(500);
          await waitMs(150 * timeouts);
          continue;
        }
        throw Object.assign(new Error(e?.message || 'read failed'), { code: e?.code });
      }
      const dtMs = nowMs() - t0;
      const chunk = result?.data ? b64decode(result.data) : new Uint8Array(0);
      const chunkOffset = offset;
      offset += chunk.length;
      total = Number(result?.size ?? offset);
      onProgress?.({ got: offset, total });
      if (chunk.length) {
        yield { chunk, offset: chunkOffset, total, encoding };
      }
      if (result?.eof === true || chunk.length === 0) break;
      if (activePacer) {
        await activePacer.afterChunk(chunk.length, dtMs, signal, { isSlice: false });
      } else {
        await yieldTurn();
      }
    }
    return;
  }

  // Phase 2: Adaptive AIMD sliding-window pipelining (in-order delivery, zero extra sockets).
  // Starts gently (W<=2) and adapts ceiling down when the MCU signals `busy` or drops
  // a frame (`timeout`), preventing WS RX ring / TCP send-buffer starvation when
  // multiple panes or live telemetry share the link.
  let cwnd = Math.min(2, maxWin);
  let softMaxWin = maxWin;
  let busyHits = 0;
  let cleanSinceGrow = 0;
  let nextSend = nextEmit;
  let knownEnd = total;
  const retryQueue = [];     // offsets to retry (kept sorted lowest-first)
  const completed = new Map(); // offset -> { chunk, eof, dtMs }
  const inflight = new Map();  // offset -> Promise<{ off, ok, result?, err?, dtMs }>
  let backoffMs = 0;

  const pushRetry = (off) => {
    if (!retryQueue.includes(off)) {
      retryQueue.push(off);
      retryQueue.sort((a, b) => a - b);
    }
  };

  const launch = (off) => {
    const t0 = nowMs();
    const p = callOp(call, 'fs.read', { path, offset: off, len: raw }, node).then(
      (result) => ({ off, ok: true, result, dtMs: nowMs() - t0 }),
      (err) => ({ off, ok: false, err, dtMs: nowMs() - t0 }),
    );
    inflight.set(off, p);
  };

  while (nextEmit < knownEnd) {
    checkAbort();

    if (backoffMs > 0 && inflight.size === 0) {
      const wait = backoffMs;
      backoffMs = 0;
      await waitMs(wait);
      checkAbort();
    }

    if (activePacer?.paused && inflight.size === 0) {
      await activePacer.beforeChunk(signal);
      checkAbort();
    }

    const pacerCap = activePacer ? activePacer.suggestedWindow(softMaxWin) : softMaxWin;
    const concurrentStreams = trackKey ? (activeStreamsByCall.get(trackKey) || 1) : 1;
    const streamCap = concurrentStreams > 1 ? 1 : softMaxWin;
    const effWin = backoffMs > 0 ? 0 : Math.min(cwnd, pacerCap, streamCap);

    // Prevent unbounded out-of-order buffering if head chunk hit busy
    const maxLead = nextEmit + stepLen * Math.max(maxWin * 2, 8);
    while (inflight.size < effWin) {
      let off = null;
      if (retryQueue.length) {
        off = retryQueue.shift();
        if (off >= knownEnd || completed.has(off) || inflight.has(off)) continue;
      } else if (nextSend < knownEnd && nextSend < maxLead) {
        off = nextSend;
        nextSend += stepLen;
        if (completed.has(off) || inflight.has(off)) continue;
      } else {
        break;
      }
      launch(off);
    }

    if (inflight.size === 0) {
      if (retryQueue.length || nextSend < knownEnd) {
        await yieldTurn();
        continue;
      }
      break;
    }

    const done = await Promise.race(inflight.values());
    inflight.delete(done.off);

    if (!done.ok) {
      const e = done.err;
      if (isBusyCode(e?.code)) {
        if (++busy > busyCap) {
          throw Object.assign(new Error(e.message || e.code), { code: e.code });
        }
        busyHits++;
        activePacer?.noteRpcLatency?.(250);
        const prevCwnd = cwnd;
        cwnd = e.code === 'peer_fwd_busy' ? 1 : Math.max(1, Math.floor(cwnd / 2));
        if (busyHits >= 2) softMaxWin = Math.max(1, Math.min(softMaxWin, prevCwnd - 1));
        cleanSinceGrow = 0;
        pushRetry(done.off);
        backoffMs = Math.max(backoffMs, busyWaitMs(e.code, busy));
        continue;
      }
      if (isTimeoutCode(e?.code) && ++timeouts <= TIMEOUT_CAP) {
        activePacer?.noteRpcLatency?.(500);
        cwnd = 1;
        softMaxWin = 1;
        cleanSinceGrow = 0;
        pushRetry(done.off);
        backoffMs = Math.max(backoffMs, 150 * timeouts);
        continue;
      }
      throw Object.assign(new Error(e?.message || 'read failed'), { code: e?.code });
    }

    busy = 0;
    const res = done.result;
    const chunk = res?.data ? b64decode(res.data) : new Uint8Array(0);
    const eof = res?.eof === true || chunk.length === 0;
    if (res?.size != null && Number.isFinite(Number(res.size))) {
      knownEnd = Math.min(knownEnd, Number(res.size));
      total = Number(res.size);
    }
    if (eof) {
      knownEnd = Math.min(knownEnd, done.off + chunk.length);
    }
    completed.set(done.off, { chunk, eof, dtMs: done.dtMs });

    cleanSinceGrow++;
    if (cwnd < softMaxWin && cleanSinceGrow >= Math.max(cwnd, busyHits > 0 ? 4 : 1)) {
      cwnd++;
      cleanSinceGrow = 0;
    }

    // Drain contiguous ready chunks strictly in order
    let emittedBytes = 0;
    let lastDt = done.dtMs;
    while (completed.has(nextEmit)) {
      const item = completed.get(nextEmit);
      completed.delete(nextEmit);
      const off = nextEmit;
      nextEmit += item.chunk.length;
      emittedBytes += item.chunk.length;
      lastDt = item.dtMs;
      onProgress?.({ got: nextEmit, total: knownEnd });
      if (item.chunk.length) {
        yield { chunk: item.chunk, offset: off, total: knownEnd, encoding };
      }
      if (item.eof || item.chunk.length === 0) {
        knownEnd = nextEmit;
        break;
      }
      // If a chunk came back shorter than stepLen before EOF, re-align nextSend
      if (item.chunk.length !== stepLen && nextEmit < knownEnd) {
        nextSend = nextEmit;
        completed.clear();
        retryQueue.length = 0;
        break;
      }
    }

    if (activePacer && emittedBytes > 0) {
      // Account transferred bytes against pacer cap; only sleep when rate ceiling
      // actually has debt (avoiding stop-and-wait stalls when link is below cap).
      const elapsed = cwnd > 1 ? Math.max(1, lastDt / cwnd) : lastDt;
      await activePacer.afterChunk(emittedBytes, elapsed, signal, { isSlice: false });
    }
  }
  } finally {
    if (trackKey) {
      const rem = (activeStreamsByCall.get(trackKey) || 1) - 1;
      if (rem <= 0) activeStreamsByCall.delete(trackKey);
      else activeStreamsByCall.set(trackKey, rem);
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
  maxInflight = null,
} = {}) {
  let got = Math.max(0, Number(startOffset) || 0);
  let total = 0;
  let encoding = null;
  const parts = [];
  try {
    for await (const step of streamChunks(call, path, {
      signal,
      onProgress,
      node,
      raw,
      busyCap,
      startOffset,
      pacer,
      maxBytesPerSec,
      interChunkMs,
      maxInflight,
    })) {
      if (encoding == null && step.encoding) encoding = step.encoding;
      if (collect) parts.push(step.chunk);
      if (onChunk) await onChunk(step.chunk, { offset: step.offset, total: step.total, encoding });
      got = step.offset + step.chunk.length;
      total = step.total;
    }
    return { ok: true, bytes: concat(parts), size: total || got, got, encoding };
  } catch (e) {
    if (e?.name === 'AbortError' || e?.aborted || signal?.aborted) {
      return { ok: false, aborted: true, bytes: concat(parts), got, encoding };
    }
    return { ok: false, error: e?.message || 'read failed', code: e?.code, bytes: concat(parts), got, encoding };
  }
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
