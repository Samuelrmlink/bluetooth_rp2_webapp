/**
 * Board-fallback module & asset loader for hosted and Web Bluetooth modes.
 *
 * When the BTGW webapp is served from a host webserver (over WS or BLE),
 * core/feature BTGW modules come from the hosted pack/server, while
 * project-specific PEX UIs (js/pexui/<name>/index.js), extensions
 * (js/ext/<name>/index.js), stylesheets, and images that live only on the
 * board are fetched via fs.js (BLE fs_mgmt or board HTTP), rewritten so
 * BTGW core imports resolve to the hosted @btgw/ import map and relative
 * sibling files resolve to blob: URLs, and imported cleanly.
 */
import { apiUrl, getTargetHost, isBleFs, isWsFs, mimeForPath, readBlob, readText } from './fs.js';
import { isGz, isGzipBytes, gunzipBytes } from './gz.js';
import { assetProgress, shortAssetLabel } from './asset_progress.js';
import { readPacedBoardAsset } from './xfer/downloader.js';

const blobCache = new Map();       // [cacheScope:]normalized board path -> blob: URL
const assetBlobCache = new Map();  // [cacheScope:]normalized board path -> blob: URL
const dynImportContexts = new Map(); // opaque token -> { entryPath, cacheScope, opts, loaded }
let dynImportSeq = 0;

function ensureDynImportHelper() {
  if (typeof globalThis.__btgwBoardDynImport !== 'function') {
    globalThis.__btgwBoardDynImport = (token, resolvedPath) => {
      const ctx = dynImportContexts.get(token);
      if (!ctx) {
        return Promise.reject(new Error(`board dynamic import context expired: ${resolvedPath}`));
      }
      if (ctx.loaded.has(resolvedPath)) return ctx.loaded.get(resolvedPath);
      const p = importBoardModule(resolvedPath, ctx.opts).catch((err) => {
        if (ctx.loaded.get(resolvedPath) === p) ctx.loaded.delete(resolvedPath);
        throw err;
      });
      ctx.loaded.set(resolvedPath, p);
      return p;
    };
  }
}

function cacheKey(norm, cacheScope = '') {
  return cacheScope ? `${cacheScope}:${norm}` : norm;
}

export function normalizeRelPath(p) {
  const parts = [];
  for (const seg of String(p || '').replace(/^\/+/, '').split('/')) {
    if (!seg || seg === '.') continue;
    if (seg === '..') {
      if (parts.length) parts.pop();
    } else {
      parts.push(seg);
    }
  }
  return parts.join('/');
}

export function resolveRelPath(fromFile, spec) {
  const base = normalizeRelPath(fromFile);
  const slash = base.lastIndexOf('/');
  const dir = slash >= 0 ? base.slice(0, slash + 1) : '';
  return normalizeRelPath(dir + String(spec || '').split(/[?#]/)[0]);
}

function pageBaseUrl() {
  if (typeof document !== 'undefined' && document.baseURI) return new URL('./', document.baseURI).href;
  if (typeof location !== 'undefined' && location.href) return new URL('./', location.href).href;
  return 'http://localhost/';
}

export function isBoardLocalPath(path) {
  const p = normalizeRelPath(path);
  return p.startsWith('js/pexui/') || p.startsWith('js/ext/') || p.startsWith('js/libs/') || p.startsWith('apps/');
}

export function isSharedLibPath(path) {
  return normalizeRelPath(path).startsWith('js/libs/');
}

function hasHostedMeta() {
  return typeof document !== 'undefined'
    && typeof document.querySelector === 'function'
    && !!document.querySelector('meta[name="btgw-hosted"]');
}

function peerFromScope(cacheScope) {
  const s = String(cacheScope || '');
  return s.startsWith('peer:') ? s.slice(5) : '';
}

function defaultTransportLabel(app, preferHttpBulk) {
  const t = app?.ws?.transport || 'ws';
  if (t === 'ble') return 'BLE';
  if (t === 'serial') return 'Serial';
  const useHttp = typeof preferHttpBulk === 'boolean' ? preferHttpBulk : !!app?.prefs?.preferHttpBulk;
  return useHttp ? 'HTTP Range' : 'WS';
}

async function readResponseBytesWithProgress(res, onProgress, via = 'Host') {
  const cl = Number(res.headers?.get?.('Content-Length') || 0) || 0;
  if (res.body && typeof res.body.getReader === 'function') {
    const reader = res.body.getReader();
    const chunks = [];
    let got = 0;
    try {
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        if (value && value.byteLength) {
          chunks.push(value);
          got += value.byteLength;
          onProgress?.({ got, total: cl > 0 ? Math.max(cl, got) : 0, via });
        }
      }
    } finally {
      try { reader.releaseLock?.(); } catch {}
    }
    const out = new Uint8Array(got);
    let off = 0;
    for (const c of chunks) { out.set(c, off); off += c.byteLength; }
    onProgress?.({ got, total: Math.max(cl, got), via });
    return out;
  }
  const buf = new Uint8Array(await res.arrayBuffer());
  onProgress?.({ got: buf.byteLength, total: Math.max(cl, buf.byteLength), via });
  return buf;
}

/**
 * Fetch a shared browser library (e.g. js/libs/tsgraph.js) directly from the
 * hosting HTTP/HTTPS origin (PC host server) with transparent .gz fallback so
 * BLE NUS / USB Serial sessions do not pull 65 KB+ libraries from the board.
 */
export async function readHostedLocalLibText(path, {
  fetchFn = typeof globalThis.fetch === 'function' ? globalThis.fetch.bind(globalThis) : null,
  baseUrl = pageBaseUrl(),
  onProgress = null,
} = {}) {
  const norm = normalizeRelPath(path);
  if (!isSharedLibPath(norm) || !fetchFn) return { ok: false, status: 404 };
  try {
    let res = await fetchFn(new URL(norm, baseUrl).href, { cache: 'no-cache' });
    if (!res.ok && res.status === 404 && !isGz(norm)) {
      res = await fetchFn(new URL(`${norm}.gz`, baseUrl).href, { cache: 'no-cache' });
    }
    if (!res.ok) return { ok: false, status: res.status };
    let bytes = await readResponseBytesWithProgress(res, onProgress, 'Host');
    if (!isGz(norm) && isGzipBytes(bytes)) {
      bytes = await gunzipBytes(bytes);
    }
    return { ok: true, text: new TextDecoder().decode(bytes), source: 'host', via: 'Host' };
  } catch {
    return { ok: false, status: 0 };
  }
}

function resolveHostedCoreSpec(resolvedPath, pack = globalThis.btgwPack) {
  if (pack?.urls?.[resolvedPath]) return pack.urls[resolvedPath];
  if (pack?.import && !isBoardLocalPath(resolvedPath)) return `@btgw/${resolvedPath}`;
  return new URL(resolvedPath, pageBaseUrl()).href;
}

// Rewrite ES module import/export specifiers using an async resolver(spec, info) -> newSpec | { replace }.
export async function rewriteModuleSpecifiers(source, resolveSpec) {
  // Matches (including minified esbuild output with zero whitespace):
  //   import{a as b}from"spec" / import*as ns from"spec" / import def,{a}from"spec"
  //   import"spec"
  //   export{x}from"spec" / export*from"spec" / export*as ns from"spec"
  //   import("spec")
  const RE = /((?<![.\w$'"])import(?:\s*\{[^'"();]*\}\s*\bfrom\s*|\s*\*\s*as\s+[\w$]+\s+\bfrom\s*|\s+[\w$]+(?:\s*,\s*(?:\{[^'"();]*\}\s*|\*\s*as\s+[\w$]+\s+)|\s+)\bfrom\s*|\s*\(\s*|\s*)|(?<![.\w$'"])export(?:\s*\{[^'"();]*\}|\s*\*(?:\s*as\s+[\w$]+)?)\s*\bfrom\s*)(['"])([^'"]+)\2/g;
  const DYN_PREFIX_RE = /^import\s*\(\s*$/;
  const matches = [];
  let m;
  while ((m = RE.exec(source)) !== null) {
    const dynamic = DYN_PREFIX_RE.test(m[1]);
    let close = '';
    if (dynamic) {
      const cm = /^\s*\)/.exec(source.slice(m.index + m[0].length));
      if (cm) close = cm[0];
    }
    matches.push({
      start: m.index,
      len: m[0].length + close.length,
      prefix: m[1],
      quote: m[2],
      spec: m[3],
      close,
      dynamic,
    });
  }
  if (!matches.length) return source;
  let out = '';
  let cur = 0;
  for (const hit of matches) {
    out += source.slice(cur, hit.start);
    const next = await resolveSpec(hit.spec, { dynamic: hit.dynamic, hasClose: !!hit.close });
    if (next && typeof next === 'object' && typeof next.replace === 'string' && (!hit.dynamic || hit.close)) {
      out += next.replace;
    } else {
      const nextSpec = (next && typeof next === 'object' && typeof next.spec === 'string') ? next.spec : next;
      out += `${hit.prefix}${hit.quote}${nextSpec}${hit.quote}${hit.close}`;
    }
    cur = hit.start + hit.len;
  }
  out += source.slice(cur);
  return out;
}

function withRev(url, rev) {
  if (!rev) return url;
  const sep = url.includes('?') ? '&' : '?';
  return `${url}${sep}v=${encodeURIComponent(String(rev))}`;
}

/**
 * Fetch any binary/image/CSS asset from the board (or hosted pack if present)
 * and return a usable URL (blob: URL when over BLE, dynamic target proxy, or
 * forceBoardFetch).
 */
export async function boardAssetUrl(path, {
  readBlobFn = null,
  app = null,
  peer = '',
  ws = null,
  fallbackFs = null,
  preferHttpBulk = undefined,
  paceMode = 'auto',
  onProgress = null,
  trackProgress = true,
  rev = null,
  cacheScope = '',
  forceBoardFetch = false,
  pack = globalThis.btgwPack,
} = {}) {
  const norm = normalizeRelPath(path);
  const key = cacheKey(norm, cacheScope);
  const skipPack = forceBoardFetch && isBoardLocalPath(norm);
  if (!rev && !skipPack && pack?.urls?.[norm]) return pack.urls[norm];
  if (!rev && assetBlobCache.has(key)) return assetBlobCache.get(key);
  if (rev && assetBlobCache.has(key)) {
    try { URL.revokeObjectURL(assetBlobCache.get(key)); } catch {}
    assetBlobCache.delete(key);
  }

  const resolvedPeer = peer || peerFromScope(cacheScope);
  const canPaceWithApp = !!(app && (typeof app.ws?.call === 'function' || typeof ws?.call === 'function' || preferHttpBulk === true));
  const nonHttpFs = isBleFs() && !isWsFs();
  if (!forceBoardFetch && !nonHttpFs && !getTargetHost() && !(canPaceWithApp && isBoardLocalPath(norm))) {
    return withRev(new URL(apiUrl('/' + norm), pageBaseUrl()).href, rev);
  }

  const initialVia = defaultTransportLabel(app, preferHttpBulk);
  const tracker = trackProgress
    ? assetProgress.begin({ path: norm, peer: resolvedPeer, transport: initialVia })
    : null;
  const emitProg = (st = {}) => {
    const via = st.via || st.transport || initialVia;
    tracker?.update({ got: st.got, total: st.total, bps: st.bps, transport: via });
    onProgress?.({
      path: norm,
      label: shortAssetLabel(norm, resolvedPeer),
      got: st.got || 0,
      total: st.total || 0,
      bps: st.bps || 0,
      via,
    });
  };
  const effectiveReadBlob = typeof readBlobFn === 'function'
    ? readBlobFn
    : (canPaceWithApp
      ? (p, cb) => readPacedBoardAsset(p, {
          app, peer: resolvedPeer, ws, fallbackFs, preferHttpBulk, paceMode, onProgress: cb,
        })
      : (p, cb) => readBlob(p, cb ? { onProgress: cb } : undefined));

  let okDone = false;
  try {
    let r = await effectiveReadBlob(norm, emitProg);
    if (!r.ok && r.status === 404 && !r.gzTried && !isGz(norm)) {
      const gz = await effectiveReadBlob(`${norm}.gz`, emitProg);
      if (gz.ok) r = gz;
    }
    if (!r.ok) throw new Error(r.error || `could not load ${norm}`);
    let blob = r.blob;
    if (!isGz(norm)) {
      const head = new Uint8Array(await blob.slice(0, 2).arrayBuffer());
      if (isGzipBytes(head)) {
        try {
          const plain = await gunzipBytes(new Uint8Array(await blob.arrayBuffer()));
          blob = new Blob([plain], { type: mimeForPath(norm) });
        } catch { /* fall back to raw bytes */ }
      }
    }
    if (norm.endsWith('.css')) {
      const cssText = await blob.text();
      const rewritten = await rewriteCssUrls(cssText, norm, {
        readBlobFn, app, peer: resolvedPeer, ws, fallbackFs, preferHttpBulk, paceMode, onProgress, trackProgress,
        rev, cacheScope, forceBoardFetch, pack,
      });
      blob = new Blob([rewritten], { type: 'text/css' });
    } else if (!blob.type || blob.type === 'application/octet-stream') {
      blob = new Blob([blob], { type: mimeForPath(norm) });
    }
    const u = URL.createObjectURL(blob);
    assetBlobCache.set(key, u);
    okDone = true;
    return u;
  } finally {
    if (okDone) tracker?.done();
    else tracker?.fail();
  }
}

async function rewriteCssUrls(cssText, cssPath, opts = {}) {
  const RE = /url\(\s*(['"]?)([^)'"]+)\1\s*\)/g;
  const hits = [];
  let m;
  while ((m = RE.exec(cssText)) !== null) {
    hits.push({ start: m.index, len: m[0].length, quote: m[1], raw: m[2].trim() });
  }
  if (!hits.length) return cssText;
  let out = '';
  let cur = 0;
  for (const h of hits) {
    out += cssText.slice(cur, h.start);
    if (/^(data:|blob:|https?:|#)/i.test(h.raw)) {
      out += cssText.slice(h.start, h.start + h.len);
    } else {
      const target = resolveRelPath(cssPath, h.raw);
      try {
        const u = await boardAssetUrl(target, opts);
        out += `url("${u}")`;
      } catch {
        out += cssText.slice(h.start, h.start + h.len);
      }
    }
    cur = h.start + h.len;
  }
  out += cssText.slice(cur);
  return out;
}

/**
 * Load a board-resident JS module (and recursively its relative sibling imports)
 * into blob: URLs linked against the hosted BTGW core/features.
 */
export async function loadBoardModuleBlob(entryPath, opts = {}) {
  const {
    readTextFn = null,
    readLocalTextFn = null,
    app = null,
    peer = '',
    ws = null,
    fallbackFs = null,
    preferHttpBulk = undefined,
    paceMode = 'auto',
    onProgress = null,
    trackProgress = true,
    pack = globalThis.btgwPack,
    visiting = new Set(),
    fresh = false,
    rev = null,
    refreshed = new Set(),
    cacheScope = '',
    forceBoardFetch = false,
    hostedMode = false,
    tryHostLibs = true,
    fetchFn = undefined,
    hostBaseUrl = undefined,
  } = opts;
  const norm = normalizeRelPath(entryPath);
  const key = cacheKey(norm, cacheScope);
  const wantFresh = !!(fresh || rev);
  if (!wantFresh && blobCache.has(key)) return blobCache.get(key);
  if (wantFresh && refreshed.has(key) && blobCache.has(key)) return blobCache.get(key);
  if (visiting.has(key)) throw new Error(`cyclic board module import: ${norm}`);
  visiting.add(key);

  const resolvedPeer = peer || peerFromScope(cacheScope);
  const canPaceWithApp = !!(app && (typeof app.ws?.call === 'function' || typeof ws?.call === 'function' || preferHttpBulk === true));

  const effectiveReadText = typeof readTextFn === 'function'
    ? readTextFn
    : (canPaceWithApp
      ? (p, cb) => readPacedBoardAsset(p, {
          app, peer: resolvedPeer, ws, fallbackFs, preferHttpBulk, paceMode, onProgress: cb,
          ...(typeof fetchFn === 'function' ? { fetchFn } : {}),
        })
      : (p, cb) => readText(p, cb ? { onProgress: cb } : undefined));

  const effectiveLocalRead = typeof readLocalTextFn === 'function'
    ? readLocalTextFn
    : ((hostedMode || hasHostedMeta()) && tryHostLibs !== false
      ? (p, cb) => readHostedLocalLibText(p, {
          ...(typeof fetchFn === 'function' ? { fetchFn } : {}),
          ...(hostBaseUrl ? { baseUrl: hostBaseUrl } : {}),
          onProgress: cb,
        })
      : null);

  let dynToken = null;
  const getDynToken = () => {
    if (dynToken) return dynToken;
    ensureDynImportHelper();
    dynToken = `bm${++dynImportSeq}`;
    const savedOpts = {
      ...(typeof readTextFn === 'function' ? { readTextFn } : {}),
      ...(typeof readLocalTextFn === 'function' ? { readLocalTextFn } : {}),
      app,
      peer: resolvedPeer,
      ws,
      fallbackFs,
      preferHttpBulk,
      paceMode,
      onProgress,
      trackProgress,
      pack,
      rev,
      cacheScope,
      forceBoardFetch: true,
      hostedMode,
      tryHostLibs,
      ...(typeof fetchFn === 'function' ? { fetchFn } : {}),
      ...(hostBaseUrl ? { hostBaseUrl } : {}),
    };
    if (typeof opts.importFn === 'function') savedOpts.importFn = opts.importFn;
    dynImportContexts.set(dynToken, {
      entryPath: norm,
      cacheScope,
      opts: savedOpts,
      loaded: new Map(),
    });
    return dynToken;
  };

  const initialVia = defaultTransportLabel(app, preferHttpBulk);
  const tracker = trackProgress
    ? assetProgress.begin({ path: norm, peer: resolvedPeer, transport: initialVia })
    : null;
  const emitProg = (st = {}) => {
    const via = st.via || st.transport || initialVia;
    tracker?.update({ got: st.got, total: st.total, bps: st.bps, transport: via });
    onProgress?.({
      path: norm,
      label: shortAssetLabel(norm, resolvedPeer),
      got: st.got || 0,
      total: st.total || 0,
      bps: st.bps || 0,
      via,
    });
  };

  let fetchedOk = false;
  try {
    if (wantFresh && blobCache.has(key)) {
      try { URL.revokeObjectURL(blobCache.get(key)); } catch {}
      blobCache.delete(key);
    }
    let r = null;
    if (isSharedLibPath(norm) && typeof effectiveLocalRead === 'function') {
      try {
        const loc = await effectiveLocalRead(norm, emitProg);
        if (loc?.ok) r = loc;
      } catch { /* fall back to board/peer readTextFn */ }
    }
    if (!r) {
      r = await effectiveReadText(norm, emitProg);
      if (!r.ok && r.status === 404 && !r.gzTried && !isGz(norm)) {
        const gz = await effectiveReadText(`${norm}.gz`, emitProg);
        if (gz.ok) r = gz;
      }
    }
    if (!r.ok) throw new Error(r.error || `could not fetch ${norm} from board`);

    // Mark this file's download complete before descending into static child imports
    // so the progress bar cleanly advances (e.g., 1/2 -> 2/2) for tsgraph.js.
    fetchedOk = true;
    tracker?.done();

    const rewritten = await rewriteModuleSpecifiers(r.text, async (spec, info = {}) => {
      if (spec.startsWith('@btgw/') || /^[a-z][a-z0-9+.-]*:/i.test(spec)) return spec;
      if (!spec.startsWith('./') && !spec.startsWith('../') && !spec.startsWith('/')) return spec;

      const resolved = spec.startsWith('/')
        ? normalizeRelPath(spec)
        : resolveRelPath(norm, spec);

      // Core / BTGW feature modules come from the hosted page/pack (same singletons!)
      if (!isBoardLocalPath(resolved)) {
        return resolveHostedCoreSpec(resolved, pack);
      }
      // Dynamic import("./...") of a board-local module -> defer until executed!
      if (info.dynamic && info.hasClose) {
        const tok = getDynToken();
        return {
          replace: `globalThis.__btgwBoardDynImport(${JSON.stringify(tok)},${JSON.stringify(resolved)})`,
        };
      }
      // Static sibling board module -> recursively fetch from board & turn into blob: URL
      return loadBoardModuleBlob(resolved, {
        ...(typeof readTextFn === 'function' ? { readTextFn } : {}),
        ...(typeof readLocalTextFn === 'function' ? { readLocalTextFn } : {}),
        app, peer: resolvedPeer, ws, fallbackFs, preferHttpBulk, paceMode, onProgress, trackProgress,
        pack, visiting, fresh: wantFresh, rev, refreshed, cacheScope, forceBoardFetch,
        hostedMode, tryHostLibs,
        ...(typeof fetchFn === 'function' ? { fetchFn } : {}),
        ...(hostBaseUrl ? { hostBaseUrl } : {}),
        ...(typeof opts.importFn === 'function' ? { importFn: opts.importFn } : {}),
      });
    });

    const tag = rev ? `?v=${rev}` : '';
    const srcHost = cacheScope ? `board://${cacheScope}/${norm}` : `board://${norm}`;
    const tail = `\n//# sourceURL=${srcHost}${tag}\n`;
    const url = URL.createObjectURL(new Blob([rewritten + tail], { type: 'text/javascript' }));
    blobCache.set(key, url);
    if (wantFresh) refreshed.add(key);
    return url;
  } catch (e) {
    if (!fetchedOk) tracker?.fail();
    if (dynToken) dynImportContexts.delete(dynToken);
    throw e;
  } finally {
    visiting.delete(key);
  }
}

/**
 * Main entrypoint for uihost.js & extensions.js.
 * - On real app sessions (`opts.app` present) for board-local paths (js/pexui/*,
 *   js/libs/*, js/ext/*), always uses loadBoardModuleBlob() so asset fetches are
 *   paced via TransferPacer, respect app.prefs.preferHttpBulk, and report live
 *   progress to the top toolbar (#feature-progress) across WS, HTTP Range, Serial,
 *   BLE NUS, and LAN peers.
 * - Without `opts.app` on non-hosted pages (standalone unit tests): plain native import(url).
 */
export async function importBoardModule(entry, opts = {}) {
  const { rev = null, forceBoardFetch = false, importFn = (u) => import(u) } = opts;
  const s = String(entry || '');
  if (/^[a-z][a-z0-9+.-]*:/i.test(s)) return importFn(withRev(s, rev));
  const norm = normalizeRelPath(s);

  const pack = opts.pack ?? globalThis.btgwPack;
  const skipPack = forceBoardFetch && isBoardLocalPath(norm);
  if (!rev && !skipPack && pack?.urls?.[norm]) return importFn(pack.urls[norm]);

  const canPaceWithApp = !!(opts.app && (typeof opts.app.ws?.call === 'function' || typeof opts.ws?.call === 'function' || opts.preferHttpBulk === true));
  const nonHttpFs = isBleFs() && !isWsFs();
  const useBoardLoader = forceBoardFetch
    || !!opts.hostedMode
    || nonHttpFs
    || !!getTargetHost()
    || hasHostedMeta()
    || (canPaceWithApp && isBoardLocalPath(norm));

  if (!useBoardLoader) {
    const url = withRev(new URL(apiUrl('/' + norm), pageBaseUrl()).href, rev);
    return importFn(url);
  }

  const blobUrl = await loadBoardModuleBlob(norm, { ...opts, fresh: !!rev, rev });
  return importFn(blobUrl);
}

export function clearBoardModuleCache(prefix = '', cacheScope = '') {
  const p = prefix ? normalizeRelPath(prefix) : '';
  const scope = cacheScope ? String(cacheScope) : '';
  const match = (k) => {
    if (scope) {
      const sp = `${scope}:`;
      if (!k.startsWith(sp)) return false;
      if (!p) return true;
      const rest = k.slice(sp.length);
      return rest === p || rest.startsWith(p + '/');
    }
    if (!p) return true;
    return k === p || k.startsWith(p + '/');
  };
  for (const [k, u] of [...blobCache.entries()]) {
    if (match(k)) {
      try { URL.revokeObjectURL(u); } catch {}
      blobCache.delete(k);
    }
  }
  for (const [k, u] of [...assetBlobCache.entries()]) {
    if (match(k)) {
      try { URL.revokeObjectURL(u); } catch {}
      assetBlobCache.delete(k);
    }
  }
  for (const [tok, ctx] of [...dynImportContexts.entries()]) {
    if (match(cacheKey(ctx.entryPath, ctx.cacheScope))) {
      dynImportContexts.delete(tok);
    }
  }
}
