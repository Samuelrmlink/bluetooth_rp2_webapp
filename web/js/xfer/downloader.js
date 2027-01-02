/* Unified streaming board file downloader (LittleFS and SD, local and peer).
 *
 * Transport policy (respects app.prefs.preferHttpBulk):
 *  - preferHttpBulk === false (default) OR BLE/Serial: streams over the
 *    existing WebSocket via paced fs.read (zero extra TCP sockets).
 *  - preferHttpBulk === true on HTTP/LAN: uses short bounded HTTP Range slices
 *    (16–48 KiB) with TransferPacer inter-slice pacing so ESP32 httpd, RP2350
 *    SD slots, and peer_proxy slots are released between every slice.
 *    If older firmware replies 200 OK for a large file (> 64 KiB), immediately
 *    cancels the un-ranged HTTP body and falls back to paced WS fs.read.
 */

import { apiUrl, mimeForPath } from '../fs.js';
import { isGz, isGzipBytes, gunzipBytes, plainName } from '../gz.js';
import { FILE_RAW, FILE_PEER_READ_RAW, FILE_READ_RAW } from './link.js';
import { TransferPacer, createAbortError } from './pacer.js';
import { streamChunks } from './wsfile.js';

const SMALL_UNRANGED_MAX = 65536;
const PROXY_BUSY_RETRIES = 3;
const PROXY_BUSY_WAIT_MS = 150;

const cleanRel = (p) => String(p || '').replace(/^\/+/, '');
const isSdRel = (p) => p === 'sd' || p.startsWith('sd/');
const encodeSegments = (p) => String(p).split('/').filter(Boolean).map(encodeURIComponent).join('/');

const nowMs = () => (typeof performance !== 'undefined' && typeof performance.now === 'function'
  ? performance.now()
  : Date.now());

export function buildDownloadUrl(path, { peer = '', apiUrlFn = apiUrl } = {}) {
  const clean = cleanRel(path);
  let endpoint;
  if (isSdRel(clean)) {
    const rel = clean.length > 2 ? clean.slice(3) : '';
    endpoint = rel ? `/api/sd/files/${encodeSegments(rel)}` : '/api/sd/files';
  } else {
    endpoint = `/api/fs/${encodeSegments(clean)}`;
  }
  const withPeer = peer ? `/api/peer/${encodeURIComponent(peer)}${endpoint}` : endpoint;
  return apiUrlFn ? apiUrlFn(withPeer) : withPeer;
}

export function parseContentRange(header) {
  if (!header) return null;
  const s = String(header).trim();
  const m = /^bytes\s+(\d+)-(\d+)\/(\d+|\*)$/i.exec(s);
  if (m) {
    return {
      start: Number(m[1]),
      end: Number(m[2]),
      total: m[3] === '*' ? null : Number(m[3]),
    };
  }
  const m416 = /^bytes\s+\*\/(\d+)$/i.exec(s);
  if (m416) {
    return { start: null, end: null, total: Number(m416[1]) };
  }
  return null;
}

function makeLinkedAbort(outerSignal) {
  const ctrl = new AbortController();
  const onAbort = () => ctrl.abort();
  if (outerSignal) {
    if (outerSignal.aborted) ctrl.abort();
    else outerSignal.addEventListener('abort', onAbort, { once: true });
  }
  return {
    ctrl,
    cleanup() {
      outerSignal?.removeEventListener('abort', onAbort);
    },
  };
}

function waitAbortable(ms, signal) {
  if (signal?.aborted) return Promise.reject(createAbortError());
  return new Promise((resolve, reject) => {
    let timer = null;
    const onAbort = () => {
      if (timer != null) clearTimeout(timer);
      reject(createAbortError());
    };
    signal?.addEventListener('abort', onAbort, { once: true });
    timer = setTimeout(() => {
      timer = null;
      signal?.removeEventListener('abort', onAbort);
      resolve();
    }, ms);
  });
}

function resolveTransport(opts) {
  const { app = null, ws = null, call = null, peer = '' } = opts;
  const preferHttp = typeof opts.preferHttpBulk === 'boolean'
    ? opts.preferHttpBulk
    : !!app?.prefs?.preferHttpBulk;

  let targetWs = ws || null;
  if (!targetWs && app?.ws) {
    targetWs = (peer && typeof app.ws.scope === 'function') ? app.ws.scope(peer) : app.ws;
  }
  const wsTransport = targetWs?.transport || app?.ws?.transport || 'ws';
  const allowWsFallback = opts.allowWsFallback !== false;
  const wsCall = !allowWsFallback
    ? null
    : (call || (targetWs && typeof targetWs.call === 'function'
      ? (op, params, node) => targetWs.call(op, params, node)
      : null));
  // If we created a NodeView via app.ws.scope(peer), it already attaches node.
  // Only pass `node: peer` when calling a custom `call` or unscoped ws.
  const wsNode = (peer && (call || (targetWs && targetWs._node !== peer))) ? peer : undefined;
  const fetchFn = opts.fetchFn || (typeof fetch === 'function' ? fetch : null);
  const peerHttpBlocked = !!(peer && app?.peerHost?.sessionFor?.(peer)?._httpProxyUnsupported);
  const canUseHttp = !!(
    preferHttp
    && fetchFn
    && wsTransport !== 'ble'
    && wsTransport !== 'serial'
    && !peerHttpBlocked
  );
  return { preferHttp, targetWs, wsTransport, wsCall, wsNode, fetchFn, canUseHttp };
}

export async function* downloadFileChunks(opts = {}) {
  const {
    path,
    peer = '',
    signal,
    onProgress,
    pacer = null,
    paceMode = 'auto',
    apiUrlFn = apiUrl,
    rawChunkBytes = 0,
    startOffset = 0,
  } = opts;

  const clean = cleanRel(path);
  if (!clean) throw new Error('download path is required');

  const {
    targetWs,
    wsTransport,
    wsCall,
    wsNode,
    fetchFn,
    canUseHttp,
  } = resolveTransport(opts);

  const activePacer = pacer || new TransferPacer({ mode: paceMode });
  const attachPacerToWs = (opts._attachWs ?? !pacer) && targetWs;
  const detachWs = attachPacerToWs ? activePacer.attachWs(targetWs) : null;

  let offset = Math.max(0, Number(startOffset) || 0);
  let total = 0;
  let needWsFallback = !canUseHttp;

  const report = (via) => {
    const st = activePacer.stats();
    onProgress?.({
      got: offset,
      total,
      bps: st.bytesPerSec,
      via,
      paused: st.paused,
      mode: st.mode,
    });
  };

  try {
    if (canUseHttp) {
      const url = buildDownloadUrl(clean, { peer, apiUrlFn });
      let busyRetries = 0;

      for (;;) {
        if (signal?.aborted) throw createAbortError();
        await activePacer.beforeSlice(signal);

        const sliceBytes = Math.max(4096, Math.min(65536, activePacer.httpSliceBytes || 32768));
        const reqEnd = total > 0 ? Math.min(offset + sliceBytes - 1, total - 1) : (offset + sliceBytes - 1);
        const linked = makeLinkedAbort(signal);
        const t0 = nowMs();
        let res;
        try {
          res = await fetchFn(url, {
            method: 'GET',
            cache: 'no-store',
            headers: { Range: `bytes=${offset}-${reqEnd}` },
            signal: linked.ctrl.signal,
          });
        } catch (e) {
          linked.cleanup();
          if (signal?.aborted || e?.name === 'AbortError') throw createAbortError();
          if (wsCall) {
            needWsFallback = true;
            break;
          }
          throw Object.assign(new Error(e?.message || 'network error'), { offline: true });
        }

        if (res.status === 503 && busyRetries < PROXY_BUSY_RETRIES) {
          busyRetries++;
          try { await res.body?.cancel?.(); } catch { /* ignore */ }
          linked.ctrl.abort();
          linked.cleanup();
          activePacer.noteRpcLatency(250);
          await waitAbortable(PROXY_BUSY_WAIT_MS * busyRetries, signal);
          continue;
        }
        busyRetries = 0;

        if (res.status === 206) {
          const cr = parseContentRange(res.headers?.get?.('Content-Range'));
          if (cr && cr.total != null) total = cr.total;
          let buf;
          try {
            buf = new Uint8Array(await res.arrayBuffer());
          } catch (e) {
            linked.cleanup();
            if (signal?.aborted || e?.name === 'AbortError') throw createAbortError();
            if (wsCall) { needWsFallback = true; break; }
            throw e;
          }
          linked.cleanup();
          const dtMs = nowMs() - t0;
          const chunkOff = offset;
          offset += buf.length;
          if (!total && buf.length < sliceBytes) total = offset;
          if (buf.length > 0) {
            yield { chunk: buf, offset: chunkOff, total, via: 'HTTP Range' };
          }
          report('HTTP Range');
          if (buf.length === 0 || (total > 0 && offset >= total)) {
            return;
          }
          await activePacer.afterSlice(buf.length, dtMs, signal);
          continue;
        }

        if (res.status === 416) {
          const cr = parseContentRange(res.headers?.get?.('Content-Range'));
          try { await res.body?.cancel?.(); } catch { /* ignore */ }
          linked.cleanup();
          if (cr?.total != null && offset >= cr.total) {
            total = cr.total;
            report('HTTP Range');
            return;
          }
          throw Object.assign(new Error('Range not satisfiable'), { status: 416 });
        }

        if (res.status === 200) {
          const clHeader = res.headers?.get?.('Content-Length');
          const contentLen = clHeader != null && clHeader !== '' ? Number(clHeader) : 0;
          const isSmall = offset === 0 && (
            (contentLen > 0 && contentLen <= SMALL_UNRANGED_MAX)
            || (!clHeader && !res.body)
          );
          if (isSmall || !wsCall) {
            let buf;
            try {
              buf = new Uint8Array(await res.arrayBuffer());
            } catch (e) {
              linked.cleanup();
              if (signal?.aborted || e?.name === 'AbortError') throw createAbortError();
              throw e;
            }
            linked.cleanup();
            const dtMs = nowMs() - t0;
            const slice = offset > 0 ? buf.subarray(offset) : buf;
            const chunkOff = offset;
            total = buf.length;
            offset = buf.length;
            if (slice.length > 0) {
              yield { chunk: slice, offset: chunkOff, total, via: 'HTTP' };
            }
            report('HTTP');
            await activePacer.afterSlice(slice.length, dtMs, signal);
            return;
          }
          // Legacy firmware returned 200 OK for a large (or unknown-length) file:
          // cancel immediately so single-threaded ESP32 httpd is never starved,
          // then fall back cleanly to paced WS fs.read from the current offset.
          try { await res.body?.cancel?.(); } catch { /* ignore */ }
          linked.ctrl.abort();
          linked.cleanup();
          needWsFallback = true;
          break;
        }

        if ((res.status === 405 || res.status === 501 || res.status === 503) && wsCall) {
          try { await res.body?.cancel?.(); } catch { /* ignore */ }
          linked.cleanup();
          needWsFallback = true;
          break;
        }

        let errMsg = `HTTP ${res.status}`;
        try {
          const j = await res.json();
          if (typeof j?.error === 'string') errMsg = j.error;
          else if (j?.error?.message) errMsg = j.error.message;
        } catch { /* non-JSON body */ }
        linked.cleanup();
        throw Object.assign(new Error(errMsg), { status: res.status });
      }
    }

    if (needWsFallback) {
      if (!wsCall) {
        throw Object.assign(new Error('No WebSocket connection available for file download'), { offline: true });
      }
      const via = wsTransport === 'ble' ? 'BLE' : wsTransport === 'serial' ? 'Serial' : 'WS';
      const maxInflight = (wsTransport === 'ble' || wsTransport === 'serial')
        ? 1
        : (peer ? 6 : 12);
      const effRaw = Number(rawChunkBytes) > 0
        ? Number(rawChunkBytes)
        : ((wsTransport === 'ble' || wsTransport === 'serial' || isSdRel(clean))
          ? FILE_RAW
          : (peer ? FILE_PEER_READ_RAW : FILE_READ_RAW));
      for await (const step of streamChunks(wsCall, clean, {
        signal,
        node: wsNode,
        raw: effRaw,
        startOffset: offset,
        pacer: activePacer,
        maxInflight,
        streamKey: targetWs || wsCall,
      })) {
        offset = step.offset + step.chunk.length;
        if (step.total > 0) total = step.total;
        yield { chunk: step.chunk, offset: step.offset, total, via };
        report(via);
      }
    }
  } finally {
    detachWs?.();
  }
}

export function startBoardDownload(opts = {}) {
  const linked = makeLinkedAbort(opts.signal);
  const activePacer = opts.pacer || new TransferPacer({ mode: opts.paceMode || 'auto' });

  const controller = {
    pacer: activePacer,
    signal: linked.ctrl.signal,
    pause() { activePacer.pause(); },
    resume() { activePacer.resume(); },
    cancel() { linked.ctrl.abort(); },
    setMode(mode) { return activePacer.setMode(mode); },
  };

  const promise = (async () => {
    const parts = opts.sink ? null : [];
    let size = 0;
    let total = 0;
    let via = 'WS';
    try {
      for await (const step of downloadFileChunks({
        ...opts,
        pacer: activePacer,
        _attachWs: opts._attachWs ?? !opts.pacer,
        signal: linked.ctrl.signal,
      })) {
        via = step.via;
        if (step.total > 0) total = step.total;
        size += step.chunk.length;
        if (opts.onChunk) await opts.onChunk(step);
        if (opts.sink) await opts.sink.write(step.chunk);
        else parts.push(step.chunk);
      }
      if (opts.sink) await opts.sink.close?.();
      let bytes;
      if (parts) {
        bytes = new Uint8Array(size);
        let o = 0;
        for (const p of parts) {
          bytes.set(p, o);
          o += p.length;
        }
      }
      return {
        ok: true,
        ...(bytes ? { bytes } : {}),
        size,
        total: total || size,
        via,
        path: cleanRel(opts.path),
        stats: activePacer.stats(),
      };
    } catch (e) {
      if (opts.sink) {
        try { await opts.sink.abort?.(); } catch { /* ignore */ }
      }
      if (e?.name === 'AbortError' || e?.aborted || linked.ctrl.signal.aborted) {
        return { ok: false, aborted: true, error: 'aborted', path: cleanRel(opts.path) };
      }
      return {
        ok: false,
        error: e?.message || String(e),
        ...(e?.status ? { status: e.status } : {}),
        ...(e?.code ? { code: e.code } : {}),
        ...(e?.offline ? { offline: true } : {}),
        path: cleanRel(opts.path),
      };
    } finally {
      linked.cleanup();
    }
  })();

  controller.promise = promise;
  return controller;
}

export async function downloadBoardFile(opts = {}) {
  const ctrl = startBoardDownload(opts);
  opts.onController?.(ctrl);
  return ctrl.promise;
}

function isNotFoundResult(r) {
  if (!r || r.ok) return false;
  if (r.status === 404 || r.code === 'not_found' || r.code === 'enoent') return true;
  return /not[\s_-]*found|no such file|enoent|404/i.test(String(r.error || ''));
}

function isUnknownOpResult(r) {
  if (!r || r.ok) return false;
  if (r.code === 'unknown_op' || r.code === 'unsupported' || r.code === 'not_implemented') return true;
  return /unknown[\s_-]*op|not supported/i.test(String(r.error || ''));
}

/**
 * Fetch a board/peer asset (JS module, CSS, image, shared lib) smoothly with
 * TransferPacer non-starvation pacing, strict preferHttpBulk enforcement,
 * transparent `.gz` fallback + gunzip, optional SMP fs_mgmt fallback, and
 * chunk-by-chunk progress callbacks.
 */
export async function readPacedBoardAsset(path, opts = {}) {
  const {
    app = null,
    peer = '',
    ws = null,
    call = null,
    preferHttpBulk = undefined,
    fallbackFs = null,
    paceMode = 'auto',
    onProgress = null,
    signal = null,
    raw = false,
    fetchFn = undefined,
    apiUrlFn = apiUrl,
  } = opts;

  const clean = cleanRel(path);
  if (!clean) return { ok: false, error: 'path is required', status: 400 };

  const dlOne = (p) => downloadBoardFile({
    path: p,
    app,
    peer,
    ws,
    call,
    preferHttpBulk,
    paceMode,
    signal,
    fetchFn,
    apiUrlFn,
    onProgress: onProgress
      ? (st) => onProgress({ ...st, path: p })
      : null,
  });

  let fetchedPath = clean;
  let gzTried = false;
  let r = await dlOne(clean);

  if (!r.ok && r.aborted) return r;

  // Transparent .gz fallback on 404 (matches firmware resolve_static() & fs.js).
  if (!r.ok && !raw && !isGz(clean) && isNotFoundResult(r)) {
    gzTried = true;
    fetchedPath = `${clean}.gz`;
    const r2 = await dlOne(fetchedPath);
    if (r2.ok || r2.aborted) r = r2;
    else if (!isNotFoundResult(r2)) r = r2;
  }

  // Fallback to SMP fs_mgmt backend when firmware lacks WS fs.read (or BLE SMP-only).
  if (!r.ok && !r.aborted && fallbackFs && (isUnknownOpResult(r) || r.offline)) {
    const fb = await fallbackFs.readFileStream?.(clean, {
      signal,
      raw,
      onProgress: onProgress
        ? ({ got, total }) => onProgress({ got, total, bps: 0, via: 'SMP', path: clean })
        : undefined,
    });
    if (fb?.ok) {
      const bytes = fb.bytes instanceof Uint8Array ? fb.bytes : new Uint8Array(fb.bytes || 0);
      return {
        ok: true,
        bytes,
        text: new TextDecoder().decode(bytes),
        blob: new Blob([bytes], { type: mimeForPath(fb.decompressed ? plainName(clean) : clean) }),
        via: 'SMP',
        total: fb.total || bytes.length,
        decompressed: !!fb.decompressed,
      };
    }
    if (fb) return fb;
  }

  if (!r.ok) {
    return gzTried ? { ...r, gzTried: true } : r;
  }

  let bytes = r.bytes instanceof Uint8Array ? r.bytes : new Uint8Array(r.bytes || 0);
  let decompressed = false;
  if (!raw && !isGz(clean) && isGzipBytes(bytes)) {
    try {
      bytes = await gunzipBytes(bytes);
      decompressed = true;
    } catch {
      return { ok: false, error: `corrupt gzip asset: ${fetchedPath}`, status: 502 };
    }
  }

  return {
    ok: true,
    bytes,
    text: new TextDecoder().decode(bytes),
    blob: new Blob([bytes], { type: mimeForPath(decompressed ? plainName(clean) : clean) }),
    via: r.via || 'WS',
    total: r.total || bytes.length,
    decompressed,
  };
}
