// The device's filesystem, over its HTTP API (src/net/http.c, /api/fs) --
// and, on a build with an SD card, the card as a top-level "sd" folder: any
// path under sd/ goes to /api/sd/files instead (docs/sd.md), with the same
// {ok, ...} answers, so the editor, the tree, search and upload work on
// either without knowing which.
//
// HTTP stays for every backend (LittleFS, the SD card, curl, the dev
// server). A websocket fs.read / fs.write moves the same bytes one small
// chunk at a time and is slower; the editor lists that path separately.
// The editor, the sidebar and upload/download all go through here for HTTP.
//
// Two rules carried over from the km003c app's api.js:
//
//  * The same ?host=/?port= overrides the WS URL honours, so a page served by
//    dev/devserver.py on one origin still reaches a device on another.
//    Same-origin stays relative, which keeps the normal deployment free of
//    any absolute URL whichever address it was reached by.
//  * "Could not reach the device" is a value, not an exception. Every call
//    resolves to {ok:true, ...} or {ok:false, error, status?, offline?}, and
//    the status rides along so "no such file" (404) can be told from "the
//    device said no" without matching on prose.

import { isGz, plainName, isGzipBytes, gunzipBytes } from './gz.js';
import { FILE_RAW, FILE_PEER_READ_RAW, FILE_READ_RAW } from './xfer/link.js';
import { readChunks, writeChunks } from './xfer/wsfile.js';

const params = typeof location !== 'undefined' ? new URLSearchParams(location.search) : new URLSearchParams();
const DEFAULT_HOST = params.get('host') || (typeof location !== 'undefined' ? location.hostname : '') || 'localhost';
const DEFAULT_PORT = params.get('port') || (typeof location !== 'undefined' ? (location.port || (location.protocol === 'https:' ? 443 : 80)) : 80);
const PEER = params.get('peer');
const DEFAULT_SAME_ORIGIN = typeof location === 'undefined' ? true
  : (DEFAULT_HOST === location.hostname && String(DEFAULT_PORT) === String(location.port || (location.protocol === 'https:' ? 443 : 80)));

// Runtime transport overrides (hosted / BLE / Serial modes):
//   - activeBackend: pluggable SMP fs_mgmt backend when connected via BLE or Serial
//   - dynTarget: { host, viaProxy } when connected via WS to a dynamically chosen host
let activeBackend = null;
let dynTarget = null;

export function setFsBackend(backend) {
  activeBackend = backend || null;
  rootSeen = null;
}

export function isBleFs() {
  return !!activeBackend;
}

export function isWsFs() {
  return activeBackend?.transport === 'ws';
}

export function fsTransport() {
  if (!activeBackend) return 'http';
  return activeBackend.transport || 'ble';
}

export function fsSupportsSd() {
  if (!activeBackend) return true;
  return !!activeBackend.supportsSd;
}

export function setTargetHost(hostSpec, { viaProxy = false } = {}) {
  dynTarget = hostSpec ? { host: String(hostSpec), viaProxy: !!viaProxy } : null;
  rootSeen = null;
}

export function getTargetHost() {
  return dynTarget ? { ...dynTarget } : null;
}

const MIME_BY_EXT = {
  js: 'text/javascript', mjs: 'text/javascript', css: 'text/css',
  html: 'text/html', json: 'application/json', svg: 'image/svg+xml',
  png: 'image/png', jpg: 'image/jpeg', jpeg: 'image/jpeg', gif: 'image/gif',
  webp: 'image/webp', ico: 'image/x-icon', wasm: 'application/wasm',
  txt: 'text/plain', lua: 'text/plain', c: 'text/plain', h: 'text/plain',
};

export function mimeForPath(path) {
  const m = /\.([A-Za-z0-9]+)$/.exec(String(path || ''));
  return (m && MIME_BY_EXT[m[1].toLowerCase()]) || 'application/octet-stream';
}

function mapSmpFsErr(e) {
  if (e?.name === 'AbortError') return { ok: false, aborted: true, error: 'aborted' };
  const rc = e?.smpErr?.rc;
  const grp = e?.smpErr?.group;
  const status = (grp === 8 && rc === 3) ? 404
    : (grp === 8 && (rc === 2 || rc === 4)) ? 400
    : (grp === null && rc === 8) ? 501
    : 500;
  return { ok: false, error: e?.message || String(e), status };
}

const cleanRel = (p) => String(p || '').replace(/^\/+/, '').replace(/\/+$/, '');
const isSdPath = (p) => p === SD_ROOT || p.startsWith(SD_ROOT + '/');
const sdRelPath = (p) => (p.length > SD_ROOT.length ? p.slice(SD_ROOT.length + 1) : '');

async function toBytes(data) {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (typeof data === 'string') return new TextEncoder().encode(data);
  if (data && typeof data.arrayBuffer === 'function') return new Uint8Array(await data.arrayBuffer());
  return new Uint8Array(0);
}

function isWsUnknownOp(e) {
  return e?.code === 'unknown_op' || e?.code === 'unsupported'
    || /unknown_op|unknown op/i.test(String(e?.message || ''));
}

function isWsNotFound(e) {
  return e?.code === 'not_found' || e?.code === 'enoent' || e?.status === 404
    || /\bnot[_\s]found\b|\benoent\b/i.test(String(e?.message || ''));
}

function isWsBusy(e) {
  return e?.code === 'busy' || e?.code === 'peer_fwd_busy'
    || /\bbusy\b/i.test(String(e?.message || e?.error || ''));
}

function mapWsFsErr(e) {
  if (e?.name === 'AbortError' || e?.aborted) return { ok: false, aborted: true, error: 'aborted' };
  const code = String(e?.code || '').toLowerCase();
  const msg = e?.message || e?.error || String(e || 'error');
  if (code === 'disconnected' || /not connected/i.test(msg)) {
    return { ok: false, error: msg, code: code || 'disconnected', offline: true };
  }
  const status = (code === 'not_found' || code === 'enoent') ? 404
    : (code === 'bad_request' || code === 'invalid' || code === 'einval') ? 400
    : (code === 'too_large' || code === 'efbig') ? 413
    : (code === 'no_space' || code === 'enospc') ? 507
    : (code === 'exists' || code === 'eexist' || code === 'not_empty' || code === 'enotempty') ? 409
    : (code === 'unknown_op' || code === 'unsupported') ? 501
    : 500;
  return { ok: false, error: msg, ...(code ? { code } : {}), status };
}

export function createWsFsBackend(wsApi, { transport = 'ws', fallback = null } = {}) {
  const via = transport === 'serial' ? 'Serial' : transport === 'ble' ? 'BLE' : 'WS';
  let fallbackBackend = fallback;
  const unsupported = new Set();
  const getFallback = () => (typeof fallbackBackend === 'function' ? fallbackBackend() : fallbackBackend);
  const callWs = (op, params) => wsApi.call(op, params);
  const callWsRetryBusy = async (op, params, maxRetries = 40) => {
    let delay = 25;
    for (let attempt = 0; ; attempt++) {
      try {
        return await callWs(op, params);
      } catch (e) {
        if ((e?.code === 'busy' || /busy/i.test(String(e?.message || ''))) && attempt < maxRetries) {
          await new Promise((r) => setTimeout(r, delay));
          delay = Math.min(120, Math.round(delay * 1.4));
          continue;
        }
        throw e;
      }
    }
  };

  const backend = {
    transport,
    supportsSd: true,
    setFallback(fb) {
      fallbackBackend = fb || null;
    },
    async list(dir = '') {
      const clean = cleanRel(dir);
      const fb = getFallback();
      if (unsupported.has('fs.list') && fb) return fb.list(dir);
      try {
        const sdPath = isSdPath(clean);
        const listRetries = (transport === 'ws' && sdPath && fb) ? 12 : 40;
        const rawEntries = [];
        let offset = 0;
        for (let guard = 0; guard < 1000; guard++) {
          const r = await callWsRetryBusy('fs.list', { path: clean, offset, max: 64 }, listRetries);
          const batch = Array.isArray(r?.entries) ? r.entries : (Array.isArray(r?.files) ? r.files : []);
          for (const entry of batch) {
            if (!entry || !entry.name) continue;
            rawEntries.push({
              name: entry.name,
              dir: !!entry.dir,
              ...(entry.dir ? {} : { size: Number(entry.size) || 0 }),
              ...(entry.alloc != null ? { alloc: Number(entry.alloc) } : {}),
              ...(entry.sd ? { sd: true } : {}),
            });
          }
          if (!r?.more) break;
          const next = Number(r.next_offset);
          if (Number.isFinite(next) && next > offset) {
            offset = next;
          } else if (batch.length > 0) {
            offset += batch.length;
          } else {
            break;
          }
        }
        let files = rawEntries;
        if (!clean && sdOn) {
          files = files.filter((f) => f.name !== SD_ROOT).concat([{ name: SD_ROOT, dir: true, sd: true }]);
        }
        files.sort((a, b) => (b.dir ? 1 : 0) - (a.dir ? 1 : 0) || a.name.localeCompare(b.name));
        return { ok: true, files, block: sdPath ? undefined : 4096, sd: sdPath };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('fs.list');
          const curFb = getFallback();
          if (curFb) return curFb.list(dir);
        }
        if (transport === 'ws' && isSdPath(clean) && isWsBusy(e)) {
          const curFb = getFallback();
          if (curFb) return curFb.list(dir);
        }
        return mapWsFsErr(e);
      }
    },
    async readFileStream(path, { signal, onProgress, raw = false, pacer = null } = {}) {
      const clean = cleanRel(path);
      const fb = getFallback();
      if (unsupported.has('fs.read') && fb) return fb.readFileStream(path, { signal, onProgress, raw });
      const prog = onProgress ? ({ got, total }) => onProgress({ got, total, raw: got }) : undefined;
      let fetchedPath = clean;
      let gzTried = false;
      const isPeerView = !!(wsApi && wsApi._node);
      const isSlow = transport === 'ble' || transport === 'serial';
      const sdPath = isSdPath(clean);
      // Firmware's SD job slot is single-slot: keep SD reads strictly sequential (maxInflight=1)
      // so concurrent offsets do not thrash or stall the SD state machine.
      const maxInflight = (isSlow || sdPath) ? 1 : (isPeerView ? 6 : 12);
      const readRaw = (isSlow || sdPath)
        ? FILE_RAW
        : (isPeerView ? FILE_PEER_READ_RAW : FILE_READ_RAW);
      const busyCap = (transport === 'ws' && sdPath && fb) ? 24 : undefined;
      let r = await readChunks(callWs, clean, { signal, onProgress: prog, raw: readRaw, pacer, maxInflight, ...(busyCap ? { busyCap } : {}) });
      if (!r.ok && r.aborted) return { ok: false, aborted: true, error: 'aborted' };
      if (!r.ok && isWsUnknownOp(r)) {
        unsupported.add('fs.read');
        const curFb = getFallback();
        if (curFb) return curFb.readFileStream(path, { signal, onProgress, raw });
        return mapWsFsErr(r);
      }
      if (!r.ok && transport === 'ws' && sdPath && isWsBusy(r)) {
        const curFb = getFallback();
        if (curFb) return curFb.readFileStream(path, { signal, onProgress, raw });
      }
      if (!r.ok && !raw && !isGz(clean) && isWsNotFound(r)) {
        gzTried = true;
        fetchedPath = `${clean}.gz`;
        const r2 = await readChunks(callWs, fetchedPath, { signal, onProgress: prog, raw: readRaw, pacer, maxInflight });
        if (!r2.ok && r2.aborted) return { ok: false, aborted: true, error: 'aborted' };
        if (r2.ok) r = r2;
      }
      if (!r.ok) {
        const err = mapWsFsErr(r);
        if (gzTried) err.gzTried = true;
        return err;
      }
      let bytes = r.bytes;
      const total = bytes.length;
      let decompressed = false;
      if (!raw && (r.encoding === 'gzip' || (isGz(fetchedPath) && isGzipBytes(bytes)))) {
        try {
          bytes = await gunzipBytes(bytes);
          decompressed = true;
        } catch { /* fall back to raw bytes if corrupt */ }
      }
      return {
        ok: true,
        bytes,
        total,
        size: bytes.length,
        encoding: r.encoding || (decompressed ? 'gzip' : null),
        decompressed,
      };
    },
    async readText(path, opts) {
      const r = await backend.readFileStream(path, opts);
      if (!r.ok) return r;
      return { ok: true, text: new TextDecoder().decode(r.bytes) };
    },
    async readBlob(path, opts) {
      const r = await backend.readFileStream(path, opts);
      if (!r.ok) return r;
      return { ok: true, blob: new Blob([r.bytes], { type: mimeForPath(r.decompressed ? plainName(path) : path) }) };
    },
    async write(path, data, { onProgress, signal } = {}) {
      const clean = cleanRel(path);
      const fb = getFallback();
      if (unsupported.has('fs.write') && fb) return fb.write(path, data, { onProgress, signal });
      const bytes = await toBytes(data);
      const sdPath = isSdPath(clean);
      if (!sdPath && bytes.length > FILE_MAX) {
        return { ok: false, error: `larger than the device's ${FILE_MAX / 1024} KB file limit`, status: 413 };
      }
      if (sdPath && !sdRelPath(clean)) {
        return { ok: false, error: 'that is the card itself', status: 400 };
      }
      const r = await writeChunks(callWs, clean, bytes, { signal, onProgress, raw: FILE_RAW });
      if (!r.ok && r.aborted) return { ok: false, aborted: true, error: 'aborted' };
      if (!r.ok && isWsUnknownOp(r)) {
        unsupported.add('fs.write');
        const curFb = getFallback();
        if (curFb) return curFb.write(path, data, { onProgress, signal });
      }
      if (!r.ok) return mapWsFsErr(r);
      return { ok: true, bytes: bytes.length, size: bytes.length };
    },
    async writeFile(path, data, opts) {
      return backend.write(path, data, opts);
    },
    async writeText(path, text, opts) {
      return backend.write(path, String(text ?? ''), opts);
    },
    async remove(path) {
      const clean = cleanRel(path);
      const fb = getFallback();
      if (unsupported.has('fs.rm') && fb) return fb.remove(path);
      try {
        await callWsRetryBusy('fs.rm', { path: clean });
        return { ok: true, removed: true };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('fs.rm');
          const curFb = getFallback();
          if (curFb) return curFb.remove(path);
        }
        return mapWsFsErr(e);
      }
    },
    async rm(path) {
      return backend.remove(path);
    },
    async mkdir(path) {
      const clean = cleanRel(path);
      const fb = getFallback();
      if (unsupported.has('fs.mkdir') && fb) return fb.mkdir(path);
      try {
        await callWsRetryBusy('fs.mkdir', { path: clean });
        return { ok: true, created: true };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('fs.mkdir');
          const curFb = getFallback();
          if (curFb) return curFb.mkdir(path);
        }
        return mapWsFsErr(e);
      }
    },
    async rename(from, to) {
      const f = cleanRel(from);
      const t = cleanRel(to);
      const fb = getFallback();
      if (unsupported.has('fs.rename') && fb) return fb.rename(from, to);
      if (isSdPath(f) !== isSdPath(t)) {
        return { ok: false, error: 'moving between the SD card and flash is not supported (download, then upload)', status: 400 };
      }
      if (isSdPath(f) && (!sdRelPath(f) || !sdRelPath(t))) {
        return { ok: false, error: 'the card itself cannot be renamed', status: 400 };
      }
      try {
        await callWsRetryBusy('fs.rename', { from: f, to: t });
        return { ok: true, renamed: true };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('fs.rename');
          const curFb = getFallback();
          if (curFb) return curFb.rename(from, to);
        }
        return mapWsFsErr(e);
      }
    },
    async stat(path) {
      try {
        const r = await callWsRetryBusy('fs.stat', { path: cleanRel(path) });
        return { ok: true, ...r };
      } catch (e) {
        return mapWsFsErr(e);
      }
    },
    async info() {
      try {
        const r = await callWsRetryBusy('fs.info', {});
        return { ok: true, ...r };
      } catch (e) {
        return mapWsFsErr(e);
      }
    },
    async usage() {
      return backend.info();
    },
    async installPex(data) {
      if (transport === 'ws') {
        const fb = getFallback();
        if (fb?.installPex) return fb.installPex(data);
        return send('POST', '/api/pex/install', data, 'json');
      }
      return { ok: false, error: `Direct PEX partition install requires HTTP; upload .pex files into pex/ over ${via} instead`, status: 501 };
    },
    async sdStatus() {
      const fb = getFallback();
      if (unsupported.has('sd.status') && fb?.sdStatus) return fb.sdStatus();
      try {
        const r = await callWsRetryBusy('sd.status', {});
        return { ok: true, ...r };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('sd.status');
          const curFb = getFallback();
          if (curFb?.sdStatus) return curFb.sdStatus();
        }
        return mapWsFsErr(e);
      }
    },
    async sdFormat(fs = 'fat32', cluster = 0) {
      const fb = getFallback();
      if (unsupported.has('sd.format') && fb?.sdFormat) return fb.sdFormat(fs, cluster);
      try {
        const r = await callWsRetryBusy('sd.format', { fs, cluster });
        return { ok: true, ...r };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('sd.format');
          const curFb = getFallback();
          if (curFb?.sdFormat) return curFb.sdFormat(fs, cluster);
        }
        return mapWsFsErr(e);
      }
    },
    async sdBench(mb = 10) {
      const fb = getFallback();
      if (unsupported.has('sd.bench') && fb?.sdBench) return fb.sdBench(mb);
      try {
        const r = await callWsRetryBusy('sd.bench', { mb });
        return { ok: true, ...r };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('sd.bench');
          const curFb = getFallback();
          if (curFb?.sdBench) return curFb.sdBench(mb);
        }
        return mapWsFsErr(e);
      }
    },
    async sdSetBus(bus, reboot = false) {
      const fb = getFallback();
      if (unsupported.has('sd.set_bus') && fb?.sdSetBus) return fb.sdSetBus(bus, reboot);
      try {
        const r = await callWsRetryBusy('sd.set_bus', { bus, reboot: !!reboot });
        return { ok: true, ...r };
      } catch (e) {
        if (isWsUnknownOp(e)) {
          unsupported.add('sd.set_bus');
          const curFb = getFallback();
          if (curFb?.sdSetBus) return curFb.sdSetBus(bus, reboot);
        }
        return mapWsFsErr(e);
      }
    },
  };
  return backend;
}

export function createSmpFsBackend(smpClient, { transport = 'ble' } = {}) {
  const via = transport === 'serial' ? 'Serial' : transport === 'ws' ? 'WS' : 'BLE';
  return {
    transport,
    supportsSd: false,
    async list(dir = '') {
      if (isSd(dir)) return { ok: false, error: 'SD card browsing is HTTP-only', status: 501 };
      try {
        const files = await smpClient.fsList(cleanRel(dir));
        return { ok: true, files, block: 4096, sd: false };
      } catch (e) {
        return mapSmpFsErr(e);
      }
    },
    async readFileStream(path, { signal, onProgress, raw = false } = {}) {
      if (isSd(path)) return { ok: false, error: 'SD card reads are HTTP-only', status: 501 };
      let gzTried = false;
      try {
        const clean = cleanRel(path);
        const fetchOne = async (target) => (
          typeof smpClient.fsDownloadWithMeta === 'function'
            ? smpClient.fsDownloadWithMeta(
              target,
              (got, total) => onProgress?.({ got, total, raw: got }),
              signal,
            )
            : {
              bytes: await smpClient.fsDownload(
                target,
                (got, total) => onProgress?.({ got, total, raw: got }),
                signal,
              ),
              encoding: null,
            }
        );
        let dl;
        let fetchedPath = clean;
        try {
          dl = await fetchOne(clean);
        } catch (e) {
          // Match HTTP resolve_static(): transparent <path>.gz fallback when the
          // plain asset is stored gzipped on LittleFS (e.g. js/ext/.../index.js.gz).
          if (!raw && !isGz(clean) && e?.smpErr?.group === 8 && e?.smpErr?.rc === 3) {
            gzTried = true;
            fetchedPath = `${clean}.gz`;
            dl = await fetchOne(fetchedPath);
          } else {
            throw e;
          }
        }
        let bytes = dl.bytes;
        const total = bytes.length;
        let decompressed = false;
        if (!raw && (dl.encoding === 'gzip' || (isGz(fetchedPath) && isGzipBytes(bytes)))) {
          try {
            bytes = await gunzipBytes(bytes);
            decompressed = true;
          } catch { /* fall back to raw bytes if corrupt */ }
        }
        return {
          ok: true,
          bytes,
          total,
          size: bytes.length,
          encoding: dl.encoding || (decompressed ? 'gzip' : null),
          decompressed,
        };
      } catch (e) {
        const err = mapSmpFsErr(e);
        if (gzTried) err.gzTried = true;
        return err;
      }
    },
    async readText(path, opts) {
      const r = await this.readFileStream(path, opts);
      if (!r.ok) return r;
      return { ok: true, text: new TextDecoder().decode(r.bytes) };
    },
    async readBlob(path, opts) {
      const r = await this.readFileStream(path, opts);
      if (!r.ok) return r;
      return { ok: true, blob: new Blob([r.bytes], { type: mimeForPath(r.decompressed ? plainName(path) : path) }) };
    },
    async write(path, data) {
      if (isSd(path)) return { ok: false, error: 'SD card writes are HTTP-only', status: 501 };
      const bytes = await toBytes(data);
      if (bytes.length > FILE_MAX) {
        return { ok: false, error: `larger than the device's ${FILE_MAX / 1024} KB file limit`, status: 413 };
      }
      try {
        await smpClient.fsUpload(cleanRel(path), bytes);
        return { ok: true, bytes: bytes.length };
      } catch (e) {
        return mapSmpFsErr(e);
      }
    },
    async remove(path) {
      if (isSd(path)) return { ok: false, error: 'SD card deletes are HTTP-only', status: 501 };
      try {
        await smpClient.fsDelete(cleanRel(path));
        return { ok: true };
      } catch (e) {
        return mapSmpFsErr(e);
      }
    },
    async mkdir(path) {
      if (isSd(path)) return { ok: false, error: 'SD card mkdir is HTTP-only', status: 501 };
      try {
        await smpClient.fsMkdir(cleanRel(path));
        return { ok: true };
      } catch (e) {
        return mapSmpFsErr(e);
      }
    },
    async rename(from, to) {
      if (isSd(from) || isSd(to)) return { ok: false, error: 'SD card rename is HTTP-only', status: 501 };
      try {
        await smpClient.fsRename(cleanRel(from), cleanRel(to));
        return { ok: true };
      } catch (e) {
        return mapSmpFsErr(e);
      }
    },
    async installPex() {
      return { ok: false, error: `Direct PEX partition install requires HTTP; upload .pex files into pex/ over ${via} instead`, status: 501 };
    },
    async sdStatus() {
      return { ok: false, error: 'SD status requires WebSocket or HTTP', status: 501 };
    },
    async sdFormat() {
      return { ok: false, error: 'SD format requires WebSocket or HTTP', status: 501 };
    },
    async sdBench() {
      return { ok: false, error: 'SD benchmark requires WebSocket or HTTP', status: 501 };
    },
    async sdSetBus() {
      return { ok: false, error: 'SD bus switch requires WebSocket or HTTP', status: 501 };
    },
  };
}

export function createBleFsBackend(bleLink) {
  return createSmpFsBackend(bleLink, { transport: 'ble' });
}

/* ?peer= names a board found by mDNS. Filesystem calls go through this
 * page's /api/peer/<name>/ proxy. Static paths (an extension script) stay
 * on the page that is hosting the UI. */
function withPeer(path) {
  const p = String(path);
  // fetchBody runs apiUrl again on a URL tarUrl and removePostUrl already
  // prefixed, so a second pass must leave /api/peer/ alone.
  if (!PEER || !p.startsWith('/api/') || p.startsWith('/api/peer/')) return path;
  return `/api/peer/${encodeURIComponent(PEER)}${p}`;
}

// The board proxies one websocket and one HTTP request at a time. The editor
// asks for the file tree and for js/ext together, so peer calls take turns
// and a "proxy busy" is tried once more.
let peerTail = Promise.resolve();
function throughPeer(run) {
  if (!PEER) return run();
  const job = peerTail.then(async () => {
    const out = await run();
    if (out && out.error === 'proxy busy') {
      await new Promise((resolve) => setTimeout(resolve, 200));
      return run();
    }
    return out;
  });
  peerTail = job.then(() => {}, () => {});
  return job;
}

export function apiUrl(path) {
  const p = withPeer(path);
  if (dynTarget) {
    const clean = String(p).replace(/^\/+/, '');
    if (dynTarget.viaProxy) return `/api/target/${encodeURIComponent(dynTarget.host)}/${clean}`;
    const proto = typeof location !== 'undefined' && location.protocol === 'https:' ? 'https:' : 'http:';
    return `${proto}//${dynTarget.host}/${clean}`;
  }
  return DEFAULT_SAME_ORIGIN ? p : `${location.protocol}//${DEFAULT_HOST}:${DEFAULT_PORT}${p}`;
}

// The device serves at most 1 MiB per file (FS_FILE_MAX in src/fs/fs.h) and
// refuses a larger PUT with 413. Checked here too, so the editor can say so
// before sending rather than after.
export const FILE_MAX = 1024 * 1024;

// --- the SD card's place in the tree -------------------------------------
// Off until the app has seen "sd" in sys.info's modules (setSd), so a build
// without a card shows no sd folder at all.
export const SD_ROOT = 'sd';
let sdOn = false;
export function setSd(on) {
  if (sdOn !== !!on) rootSeen = null;   // the root lists the card's folder, or not
  sdOn = !!on;
}
export function sdAvailable() { return sdOn; }
export function isSd(path) {
  const p = String(path || '');
  return sdOn && (p === SD_ROOT || p.startsWith(SD_ROOT + '/'));
}
const sdRel = (path) => String(path).slice(SD_ROOT.length + 1);   // 'sd/a/b' -> 'a/b', 'sd' -> ''
// The largest file each side takes: LittleFS's 1 MiB; FAT32's 4 GiB - 1.
export const SD_FILE_MAX = 4 * 1024 * 1024 * 1024 - 1;
export const fileMax = (path) => (isSd(path) ? SD_FILE_MAX : FILE_MAX);

const enc = (path) => String(path).split('/').map(encodeURIComponent).join('/');

// Encode each path segment, never the separators: the device matches on the
// literal path, and an encoded '/' would name a different file.
function fsPath(path) {
  if (isSd(path)) {
    const rel = sdRel(path);
    return rel ? '/api/sd/files/' + enc(rel) : '/api/sd/files';
  }
  return '/api/fs/' + enc(path);
}

async function send(method, url, body, as) {
  return throughPeer(() => sendNow(method, url, body, as));
}

function hostedDisconnected() {
  if (activeBackend || dynTarget || PEER) return false;
  if (typeof document === 'undefined' || typeof document.querySelector !== 'function') return false;
  return !!document.querySelector('meta[name="btgw-hosted"]') && !params.get('host');
}

async function sendNow(method, url, body, as) {
  if (hostedDisconnected()) {
    return { ok: false, error: 'not connected', offline: true };
  }
  let res;
  try {
    res = await fetch(apiUrl(url), { method, cache: 'no-store', body });
  } catch {
    return { ok: false, error: 'unreachable', offline: true };
  }
  if (as === 'text' && res.ok) return { ok: true, text: await res.text() };
  if (as === 'blob' && res.ok) return { ok: true, blob: await res.blob() };
  let data = null;
  try {
    data = await res.json();
  } catch {
    return res.ok ? { ok: true } : { ok: false, error: `HTTP ${res.status}`, status: res.status };
  }
  if (data && data.ok === false) return { ...data, status: res.status };
  if (!res.ok) return { ok: false, error: data?.error || `HTTP ${res.status}`, status: res.status };
  return { ok: true, ...data };
}

// One level, as the device lists it: [{name, dir:true} | {name, size, alloc}],
// alloc being the flash a file takes (fw 1.94+; 0 = inline in its folder).
// Directories first, then files, each alphabetical -- the order a file tree
// is read in.
export function list(dir = '') {
  if (dir) return listNow(dir);
  const p = listNow('');
  rootSeen = { at: Date.now(), p };
  p.then((r) => { if (!r.ok && rootSeen?.p === p) rootSeen = null; });
  return p;
}

// The root listing, shared while it is fresh (recentRoot: the Editor's first
// look at the tree takes it too). As the page starts it would
// otherwise list three folders (the Editor's tree, js/ext/, apps/); on a
// packed device the last two do not exist, and one root listing says so.
const ROOT_FRESH_MS = 3000;
let rootSeen = null;   // { at, p: Promise<list result> }
export function recentRoot() {
  if (rootSeen && Date.now() - rootSeen.at < ROOT_FRESH_MS) return rootSeen.p;
  return list('');
}

// True when a fresh root listing has no folder `path` starts in: the caller
// can skip listing it (as a 404 would have said). False when it may exist
// or the root could not be listed. The card's folders are never ruled out.
export async function absentAtRoot(path) {
  const top = String(path || '').split('/')[0];
  if (!top || isSd(path)) return false;
  const r = await recentRoot();
  if (!r.ok) return false;
  return !r.files.some((f) => f.dir && f.name === top);
}

async function listHttp(dir = '') {
  const sd = isSd(dir);
  const url = sd ? fsPath(dir) : dir ? fsPath(dir) + '/' : '/api/fs/';
  const r = await send('GET', url, undefined, 'json');
  if (!r.ok) return r;
  let files = (r.files || []).slice();
  // The card hangs off the root, in place of any flash folder of that name.
  if (!dir && sdOn) files = files.filter((f) => f.name !== SD_ROOT).concat([{ name: SD_ROOT, dir: true, sd: true }]);
  files.sort((a, b) => (b.dir ? 1 : 0) - (a.dir ? 1 : 0) || a.name.localeCompare(b.name));
  return { ok: true, files, block: sd ? undefined : r.block, sd };
}

async function listNow(dir) {
  if (activeBackend) return activeBackend.list(dir);
  return listHttp(dir);
}

// A file's URL (for a link or a drag out of the page).
export const fileUrl = (path) => apiUrl(fsPath(path));

async function readTextHttp(path) {
  const r = await send('GET', fsPath(path), undefined, 'text');
  if (!r.ok && r.status === 404 && !isGz(path)) {
    const gz = await fetchBody(fsPath(`${path}.gz`));
    if (gz.ok) return { ok: true, text: new TextDecoder().decode(gz.bytes) };
    return { ...r, gzTried: true };
  }
  return r;
}

export async function readText(path, opts) {
  if (activeBackend) return activeBackend.readText(path, opts);
  return readTextHttp(path);
}

async function readBlobHttp(path) {
  const r = await send('GET', fsPath(path), undefined, 'blob');
  if (!r.ok && r.status === 404 && !isGz(path)) {
    const gz = await fetchBody(fsPath(`${path}.gz`));
    if (gz.ok) {
      return { ok: true, blob: new Blob([gz.bytes], { type: mimeForPath(plainName(path)) }) };
    }
    return { ...r, gzTried: true };
  }
  return r;
}

export async function readBlob(path, opts) {
  if (activeBackend) return activeBackend.readBlob(path, opts);
  return readBlobHttp(path);
}

// A body read as it arrives, so a long open or download can say how far it
// has got. `got` is capped at Content-Length when the browser has already
// unpacked a gzip (the length is the stored size, the bytes are the text).
//
// Chunks already sitting in the browser resume as microtasks, so a click
// never runs until the whole body has been pulled. A macrotask at least
// every 32 ms (and once more before the bytes are kept) lets Abort land
// while the job is still running. Yielding on every chunk would add the
// browser's timer clamp to each packet of a large file.
const READ_YIELD_MS = 32;
const yieldToInput = () => new Promise((resolve) => setTimeout(resolve, 0));
const abortedBody = () => ({ ok: false, aborted: true, error: 'aborted' });

export async function fetchBody(url, opts) {
  return throughPeer(() => fetchBodyNow(url, opts));
}

async function fetchBodyNow(url, { method = 'GET', body = undefined, signal, onProgress, raw: keepRaw = false } = {}) {
  let res;
  const target = /^https?:\/\//i.test(url) ? url : apiUrl(url);
  try {
    res = await fetch(target, {
      method,
      cache: 'no-store',
      body,
      signal,
      headers: body != null ? { 'Content-Type': 'text/plain' } : undefined,
    });
  } catch (e) {
    if (e?.name === 'AbortError') return abortedBody();
    return { ok: false, error: 'unreachable', offline: true };
  }
  if (!res.ok) {
    let error = `HTTP ${res.status}`;
    try {
      const j = await res.json();
      if (typeof j?.error === 'string') error = j.error;
      else if (j?.error?.message) error = j.error.message;
    } catch { /* a tar or a file, not JSON */ }
    return { ok: false, error, status: res.status };
  }
  const total = Number(res.headers.get('Content-Length')) || 0;
  const reader = res.body?.getReader?.();
  const chunks = [];
  let raw = 0;
  let yieldedAt = performance.now();
  const report = () => onProgress?.({ got: total && raw > total ? total : raw, total, raw });
  const stop = async () => {
    try { await reader?.cancel(); } catch { /* already closed */ }
    return abortedBody();
  };
  try {
    if (signal?.aborted) return stop();
    if (!reader) {
      const buf = new Uint8Array(await res.arrayBuffer());
      if (signal?.aborted) return abortedBody();
      raw = buf.length;
      chunks.push(buf);
      report();
    } else {
      for (;;) {
        if (signal?.aborted) return stop();
        const step = await reader.read();
        if (signal?.aborted) return stop();
        if (step.done) break;
        chunks.push(step.value);
        raw += step.value.length;
        report();
        if (signal?.aborted) return stop();
        if (performance.now() - yieldedAt >= READ_YIELD_MS) {
          await yieldToInput();
          yieldedAt = performance.now();
          if (signal?.aborted) return stop();
        }
      }
    }
  } catch (e) {
    try { await reader?.cancel(); } catch { /* already closed */ }
    if (e?.name === 'AbortError' || signal?.aborted) return abortedBody();
    return { ok: false, error: e?.message || 'read failed' };
  }
  await yieldToInput();
  if (signal?.aborted) return stop();
  let bytes = new Uint8Array(chunks.reduce((n, c) => n + c.length, 0));
  let o = 0;
  for (const c of chunks) { bytes.set(c, o); o += c.length; }
  await yieldToInput();
  if (signal?.aborted) return abortedBody();
  let decompressed = false;
  const pathPart = String(url || '').split('?')[0];
  if (!keepRaw && isGz(pathPart) && isGzipBytes(bytes)) {
    try {
      bytes = await gunzipBytes(bytes);
      decompressed = true;
    } catch { /* fall back to raw bytes if corrupt */ }
  }
  return { ok: true, bytes, total, size: bytes.length, decompressed };
}

async function readFileStreamHttp(path, opts) {
  const r = await fetchBody(fsPath(path), opts);
  if (!r.ok && r.status === 404 && !opts?.raw && !opts?.signal?.aborted && !isGz(path)) {
    const gz = await fetchBody(fsPath(`${path}.gz`), opts);
    if (gz.ok) return gz;
    return { ...r, gzTried: true };
  }
  return r;
}

export async function readFileStream(path, opts) {
  if (activeBackend) return activeBackend.readFileStream(path, opts);
  return readFileStreamHttp(path, opts);
}

async function readTextStreamHttp(path, opts) {
  const r = await readFileStreamHttp(path, opts);
  if (!r.ok) return r;
  if (opts?.signal?.aborted) return abortedBody();
  await yieldToInput();
  if (opts?.signal?.aborted) return abortedBody();
  return { ...r, text: new TextDecoder().decode(r.bytes) };
}

export async function readTextStream(path, opts) {
  const r = await readFileStream(path, opts);
  if (!r.ok) return r;
  if (opts?.signal?.aborted) return abortedBody();
  // The copy above is synchronous. One more turn so a click that landed
  // during it is applied before the text is accepted.
  await yieldToInput();
  if (opts?.signal?.aborted) return abortedBody();
  return { ...r, text: new TextDecoder().decode(r.bytes) };
}

function writeHttp(path, data) {
  const size = typeof data === 'string' ? new TextEncoder().encode(data).length : (data?.byteLength ?? data?.size ?? 0);
  if (!isSd(path) && size > FILE_MAX) {
    return Promise.resolve({ ok: false, error: `larger than the device's ${FILE_MAX / 1024} KB file limit`, status: 413 });
  }
  if (isSd(path) && !sdRel(path)) return Promise.resolve({ ok: false, error: 'that is the card itself', status: 400 });
  return send('PUT', fsPath(path), data, 'json');
}

export function write(path, data, opts) {
  if (activeBackend) return activeBackend.write(path, data, opts);
  return writeHttp(path, data);
}

const removeHttp = (path) => send('DELETE', fsPath(path), undefined, 'json');
export const remove = (path) => (activeBackend ? activeBackend.remove(path) : removeHttp(path));

// Stream a .pex binary directly into the PEX flash partition without staging on LittleFS.
// Allowed over HTTP when connected via WebSocket (there is no WS op for direct partition flashing).
const installPexHttp = (data) => send('POST', '/api/pex/install', data, 'json');
export const installPex = (data) => (
  activeBackend && activeBackend.transport !== 'ws'
    ? activeBackend.installPex(data)
    : installPexHttp(data)
);

// A folder, parents and all (fw 1.95: PUT with a trailing slash). Files need
// none -- a PUT makes its parents -- so this is for empty folders.
const mkdirHttp = (path) => send('PUT', fsPath(path) + '/', '', 'json');
export const mkdir = (path) => (activeBackend ? activeBackend.mkdir(path) : mkdirHttp(path));

// A folder ('' = everything) as a tar archive, streamed by the device
// (fw 1.95). The editor fetches it so the download can be watched and
// aborted; a drag out of the browser still uses the URL. id= names fs.job
// notes on a newer image. The board has no clock, so the file times are
// the time asked for.
export function tarUrl(folder = '', id = 0) {
  if (activeBackend || isSd(folder)) return null;           // HTTP flash tar only
  const p = folder ? '/api/tar/' + String(folder).split('/').map(encodeURIComponent).join('/') : '/api/tar/';
  const idq = id ? `&id=${id}` : '';
  return apiUrl(`${p}?mtime=${Math.floor(Date.now() / 1000)}${idq}`);
}

// POST /api/tar {"paths":[...],"mtime":N,"id":N}. Older firmware answers 404.
export const tarPostUrl = () => (activeBackend ? null : apiUrl('/api/tar'));
export const removePostUrl = () => (activeBackend ? null : apiUrl('/api/fs/remove'));

// The device takes a JSON body here, as text/plain so a cross-origin dev page
// does not provoke a CORS preflight it would not answer.
function renameHttp(from, to) {
  if (isSd(from) !== isSd(to)) {
    return Promise.resolve({ ok: false, error: 'moving between the SD card and flash is not supported (download, then upload)', status: 400 });
  }
  if (isSd(from)) {
    if (!sdRel(from) || !sdRel(to)) return Promise.resolve({ ok: false, error: 'the card itself cannot be renamed', status: 400 });
    return send('POST', '/api/sd/rename', JSON.stringify({ from: sdRel(from), to: sdRel(to) }), 'json');
  }
  return send('POST', '/api/fs/rename', JSON.stringify({ from, to }), 'json');
}

export function rename(from, to) {
  if (activeBackend) return activeBackend.rename(from, to);
  return renameHttp(from, to);
}

// GET /api/sd: the card's status (docs/sd.md).
const sdStatusHttp = () => send('GET', '/api/sd', undefined, 'json');
const sdFormatHttp = (fs, cluster = 0) => send('POST', '/api/sd/format', JSON.stringify({ fs, cluster }), 'json');
const sdBenchHttp = (mb = 10) => send('POST', '/api/sd/bench', JSON.stringify({ mb }), 'json');
const sdSetBusHttp = (bus, reboot = false) => send('POST', '/api/sd/bus', JSON.stringify({ bus, reboot: !!reboot }), 'json');

export const sdStatus = () => (activeBackend ? activeBackend.sdStatus() : sdStatusHttp());
export const sdFormat = (fs, cluster = 0) => (activeBackend ? activeBackend.sdFormat(fs, cluster) : sdFormatHttp(fs, cluster));
export const sdBench = (mb = 10) => (activeBackend ? activeBackend.sdBench(mb) : sdBenchHttp(mb));
export const sdSetBus = (bus, reboot = false) => (activeBackend ? activeBackend.sdSetBus(bus, reboot) : sdSetBusHttp(bus, reboot));

// Direct HTTP backend used as a fallback by createWsFsBackend() only when
// legacy firmware rejects fs.* / sd.* RPCs with unknown_op.
export function createHttpFsFallback() {
  return {
    transport: 'http',
    supportsSd: true,
    list: listHttp,
    readText: readTextHttp,
    readBlob: readBlobHttp,
    readFileStream: readFileStreamHttp,
    readTextStream: readTextStreamHttp,
    write: writeHttp,
    writeFile: writeHttp,
    writeText: (path, text) => writeHttp(path, String(text ?? '')),
    remove: removeHttp,
    rm: removeHttp,
    mkdir: mkdirHttp,
    rename: renameHttp,
    installPex: installPexHttp,
    sdStatus: sdStatusHttp,
    sdFormat: sdFormatHttp,
    sdBench: sdBenchHttp,
    sdSetBus: sdSetBusHttp,
  };
}
