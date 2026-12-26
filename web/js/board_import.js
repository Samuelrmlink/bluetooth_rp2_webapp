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
import { apiUrl, getTargetHost, isBleFs, mimeForPath, readBlob, readText } from './fs.js';
import { isGz, isGzipBytes, gunzipBytes } from './gz.js';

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
  return p.startsWith('js/pexui/') || p.startsWith('js/ext/') || p.startsWith('apps/');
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
  const RE = /((?<![.\w$])import(?:\s*\{[^'"();]*\}\s*\bfrom\s*|\s*\*\s*as\s+[\w$]+\s+\bfrom\s*|\s+[\w$]+(?:\s*,\s*(?:\{[^'"();]*\}\s*|\*\s*as\s+[\w$]+\s+)|\s+)\bfrom\s*|\s*\(\s*|\s*)|(?<![.\w$])export(?:\s*\{[^'"();]*\}|\s*\*(?:\s*as\s+[\w$]+)?)\s*\bfrom\s*)(['"])([^'"]+)\2/g;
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
  readBlobFn = readBlob,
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

  if (!forceBoardFetch && !isBleFs() && !getTargetHost()) {
    return withRev(new URL(apiUrl('/' + norm), pageBaseUrl()).href, rev);
  }

  let r = await readBlobFn(norm);
  if (!r.ok && r.status === 404 && !r.gzTried && !isGz(norm)) {
    const gz = await readBlobFn(`${norm}.gz`);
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
      readBlobFn, rev, cacheScope, forceBoardFetch, pack,
    });
    blob = new Blob([rewritten], { type: 'text/css' });
  } else if (!blob.type || blob.type === 'application/octet-stream') {
    blob = new Blob([blob], { type: mimeForPath(norm) });
  }
  const u = URL.createObjectURL(blob);
  assetBlobCache.set(key, u);
  return u;
}

async function rewriteCssUrls(cssText, cssPath, {
  readBlobFn = readBlob,
  rev = null,
  cacheScope = '',
  forceBoardFetch = false,
  pack = globalThis.btgwPack,
} = {}) {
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
        const u = await boardAssetUrl(target, { readBlobFn, rev, cacheScope, forceBoardFetch, pack });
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
    readTextFn = readText,
    pack = globalThis.btgwPack,
    visiting = new Set(),
    fresh = false,
    rev = null,
    refreshed = new Set(),
    cacheScope = '',
    forceBoardFetch = false,
  } = opts;
  const norm = normalizeRelPath(entryPath);
  const key = cacheKey(norm, cacheScope);
  const wantFresh = !!(fresh || rev);
  if (!wantFresh && blobCache.has(key)) return blobCache.get(key);
  if (wantFresh && refreshed.has(key) && blobCache.has(key)) return blobCache.get(key);
  if (visiting.has(key)) throw new Error(`cyclic board module import: ${norm}`);
  visiting.add(key);

  let dynToken = null;
  const getDynToken = () => {
    if (dynToken) return dynToken;
    ensureDynImportHelper();
    dynToken = `bm${++dynImportSeq}`;
    const savedOpts = {
      readTextFn,
      pack,
      rev,
      cacheScope,
      forceBoardFetch: true,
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

  try {
    if (wantFresh && blobCache.has(key)) {
      try { URL.revokeObjectURL(blobCache.get(key)); } catch {}
      blobCache.delete(key);
    }
    let r = await readTextFn(norm);
    if (!r.ok && r.status === 404 && !r.gzTried && !isGz(norm)) {
      const gz = await readTextFn(`${norm}.gz`);
      if (gz.ok) r = gz;
    }
    if (!r.ok) throw new Error(r.error || `could not fetch ${norm} from board`);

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
        readTextFn, pack, visiting, fresh: wantFresh, rev, refreshed, cacheScope, forceBoardFetch,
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
    if (dynToken) dynImportContexts.delete(dynToken);
    throw e;
  } finally {
    visiting.delete(key);
  }
}

/**
 * Main entrypoint for uihost.js & extensions.js.
 * - On standard board-served pages over HTTP: plain native import(url) (unchanged).
 * - On BLE, hosted dynamic-target, or forceBoardFetch (peer boards): hosted pack if
 *   known (except board-local paths when forceBoardFetch is true), else fetch from
 *   the board via readTextFn / fs.js, rewrite imports, and import via blob: URL.
 */
export async function importBoardModule(entry, opts = {}) {
  const { rev = null, forceBoardFetch = false, importFn = (u) => import(u) } = opts;
  const s = String(entry || '');
  if (/^[a-z][a-z0-9+.-]*:/i.test(s)) return importFn(withRev(s, rev));
  const norm = normalizeRelPath(s);

  const pack = opts.pack ?? globalThis.btgwPack;
  const skipPack = forceBoardFetch && isBoardLocalPath(norm);
  if (!rev && !skipPack && pack?.urls?.[norm]) return importFn(pack.urls[norm]);

  const hosted = forceBoardFetch || isBleFs() || !!getTargetHost() ||
    (typeof document !== 'undefined' && typeof document.querySelector === 'function' && !!document.querySelector('meta[name="btgw-hosted"]'));

  if (!hosted) {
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
