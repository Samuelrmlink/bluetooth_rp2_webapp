// Panes a PEX module registers while it runs.
//
// extensions.js loads every js/ext/<name>/index.js at startup. A PEX pane
// is different: it exists only after the module calls pex_ui_register, and
// it goes away on ui.removed (stop, unload, or fault). The file lives at
// js/pexui/<name>/index.js and exports register(app). register() adds a
// window under the same id the module registered.
//
// An old firmware has no ui.list. That reply is unknown_op, and this stays
// quiet: no pane, no error in the console.

import { apiUrl } from './fs.js';
import { importBoardModule, clearBoardModuleCache } from './board_import.js';
import { FILE_RAW } from './xfer/link.js';
import { writeChunks } from './xfer/wsfile.js';

export const SHELL_API = 1;

const ID_RE = /^[A-Za-z0-9_-]{1,31}$/;

function parseVersion(v) {
  if (v == null) return null;
  const s = String(v).trim().replace(/^v/i, '');
  const m = /^(\d+)(?:\.(\d+))?(?:\.(\d+))?/.exec(s);
  if (!m) return null;
  return [Number(m[1]), Number(m[2] ?? 0), Number(m[3] ?? 0)];
}

export function compareVersions(a, b) {
  const pa = parseVersion(a);
  const pb = parseVersion(b);
  if (!pa || !pb) return 0;
  for (let i = 0; i < 3; i++) {
    if (pa[i] !== pb[i]) return pa[i] > pb[i] ? 1 : -1;
  }
  return 0;
}

// Push a PEX UI module or asset directly over WebSocket via chunked base64 fs.write,
// then trigger ui.reload (ignoring unknown_op if the board auto-notifies on fs.write).
export async function pushUiFileOverWs(ws, path, text, { chunkBytes = FILE_RAW, reason = 'ws_update', signal, onProgress } = {}) {
  const call = typeof ws === 'function' ? ws : (op, params) => ws.call(op, params);
  const cleanPath = String(path || '').replace(/^\/+/, '');
  if (!cleanPath || cleanPath.includes('..')) {
    throw Object.assign(new Error('invalid path'), { code: 'bad_request' });
  }
  const bytes = text instanceof Uint8Array
    ? text
    : (text instanceof ArrayBuffer
      ? new Uint8Array(text)
      : new TextEncoder().encode(String(text ?? '')));
  const raw = Math.max(1, Number(chunkBytes) || FILE_RAW);
  const wr = await writeChunks(call, cleanPath, bytes, { raw, signal, onProgress });
  if (!wr.ok) {
    throw Object.assign(new Error(wr.error || 'write failed'), {
      code: wr.code,
      aborted: !!wr.aborted,
    });
  }
  let reload = null;
  try {
    reload = await call('ui.reload', { path: cleanPath, reason });
  } catch (e) {
    if (e?.code !== 'unknown_op' && e?.code !== 'unsupported') throw e;
  }
  return { ok: true, path: cleanPath, bytes: bytes.length, reload };
}

// One absolute URL for a registered entry. An entry is a device path
// (js/pexui/<name>/index.js). An absolute URL is left alone, so a second
// pass does not ask for http://host/http://host/js/pexui/...
export function uiModuleUrl(entry) {
  const s = String(entry || '');
  if (/^[a-z][a-z0-9+.-]*:/i.test(s)) return s;
  const path = '/' + s.replace(/^\/+/, '');
  return new URL(apiUrl(path), location.href).href;
}

function loadUrl(entry, rev, cacheScope = '', app = null) {
  // The page never sets this. Unit tests do, so the default importer can
  // be checked without a device.
  const hook = globalThis.__btgwUiImport;
  if (typeof hook === 'function') {
    const u = uiModuleUrl(entry);
    return hook(rev ? `${u}${u.includes('?') ? '&' : '?'}v=${encodeURIComponent(String(rev))}` : u);
  }
  const opts = {};
  if (rev) opts.rev = rev;
  if (cacheScope) opts.cacheScope = cacheScope;
  if (app) {
    opts.app = app;
    if (app.hostedMode) opts.hostedMode = true;
    if (app._bleWsFs) opts.fallbackFs = app._bleWsFs;
  }
  return importBoardModule(entry, opts);
}

function entryDir(entry) {
  const s = String(entry || '').replace(/^\/+/, '');
  const slash = s.lastIndexOf('/');
  return slash > 0 ? s.slice(0, slash) : s;
}

function entryFolderName(entry) {
  const m = /^\/?js\/pexui\/([A-Za-z0-9_-]+)\//.exec(String(entry || ''));
  return m ? m[1] : '';
}

const DEFAULT_RETRY_DELAYS_MS = [1500, 4000, 10000, 25000];

function isTransientImportError(err, apiTooOld) {
  if (apiTooOld || !err) return false;
  const code = String(err.code || '').toLowerCase();
  const status = Number(err.status) || 0;
  const msg = String(err.message || err || '');
  if (code === 'not_found' || code === 'enoent' || status === 404) return false;
  if (/exports no register|404\b|not[\s_-]*found|no such file|enoent/i.test(msg)) return false;
  if (err.name === 'SyntaxError' || err.name === 'ReferenceError') return false;
  if (err.offline || code === 'busy' || code === 'peer_fwd_busy' || code === 'timeout') return true;
  if (status >= 500 || status === 429) return true;
  if (/telemetry has the link|timed out|timeout|busy|load failed|failed to fetch|network|could not fetch|disconnected/i.test(msg)) {
    return true;
  }
  return false;
}

export function startUiHost(app, {
  call,
  on,
  importModule,
  cacheScope = '',
  autoSync = true,
  clearOnClose = false,
  maxConcurrent = 1,
  retryDelaysMs = DEFAULT_RETRY_DELAYS_MS,
} = {}) {
  const ws = app.ws;
  const doCall = call || ((op, params) => ws.call(op, params));
  const doOn = on || ((topic, fn) => ws.on(topic, fn));
  // importModule, when a test or peer session supplies one, receives (entry, rev).
  // The default loads via board_import (native HTTP on board, or board-fallback
  // blob: loader over BLE / hosted mode).
  const doImport = importModule || ((entry, rev) => loadUrl(entry, rev, cacheScope, app));
  const loaded = new Map();   // id -> entry that register() finished for
  const mods = new Map();     // id -> imported module namespace
  const unregs = new Map();   // id -> optional unregister(app) hook
  const gen = new Map();      // id -> token, so a remove during import wins
  const inflight = new Map(); // id -> { entry, token, done }
  const retries = new Map();  // id -> { timer, attempt, row }
  const offs = [];
  let disposed = false;
  let synced = false;

  // Bounded FIFO queue so multi-pane ui.list syncs (e.g. 6 PEX UIs on Fruit Jam)
  // don't stampede the MCU WebSocket / TCP send-buffer reserve all at once.
  const limit = Math.max(1, Number(maxConcurrent) || 1);
  let activeImports = 0;
  const importQueue = [];
  function runQueued(fn) {
    return new Promise((resolve, reject) => {
      const start = () => {
        activeImports++;
        let p;
        try {
          p = Promise.resolve(fn());
        } catch (err) {
          p = Promise.reject(err);
        }
        p.then(resolve, reject).finally(() => {
          activeImports--;
          const next = importQueue.shift();
          if (next) next();
        });
      };
      if (activeImports < limit) start();
      else importQueue.push(start);
    });
  }

  function clearRetry(id) {
    const r = retries.get(id);
    if (!r) return;
    clearTimeout(r.timer);
    retries.delete(id);
  }

  function clearAllRetries() {
    for (const r of retries.values()) clearTimeout(r.timer);
    retries.clear();
  }

  function bump(id) {
    const n = (gen.get(id) || 0) + 1;
    gen.set(id, n);
    return n;
  }

  function snapshotState(id) {
    const mod = mods.get(id);
    try {
      if (typeof mod?.saveState === 'function') return mod.saveState(app);
      const win = app.window?.(id);
      if (typeof win?.saveState === 'function') return win.saveState();
    } catch (e) {
      app.log?.('!', `pex ui ${id} saveState: ${e?.message || e}`);
    }
    return undefined;
  }

  function restoreState(id, mod, state) {
    if (state === undefined) return;
    try {
      if (typeof mod?.restoreState === 'function') { mod.restoreState(app, state); return; }
      const win = app.window?.(id);
      if (typeof win?.restoreState === 'function') win.restoreState(state);
    } catch (e) {
      app.log?.('!', `pex ui ${id} restoreState: ${e?.message || e}`);
    }
  }

  function drop(id) {
    const fn = unregs.get(id);
    unregs.delete(id);
    mods.delete(id);
    if (typeof fn === 'function') {
      try { fn(app); } catch (e) { app.log?.('!', `pex ui ${id} unregister: ${e?.message || e}`); }
    }
    app.removeWindow(id);
  }

  function add(row, { force = false, rev = null, attempt = 0 } = {}) {
    if (!row || !ID_RE.test(row.id) || typeof row.entry !== 'string' || !row.entry) return;
    if (!force && loaded.get(row.id) === row.entry) return;
    const pending = inflight.get(row.id);
    if (!force && pending && pending.entry === row.entry) return pending.done;
    clearRetry(row.id);
    const token = bump(row.id);
    const savedState = (force && loaded.has(row.id)) ? snapshotState(row.id) : undefined;
    if (loaded.has(row.id)) drop(row.id);
    loaded.delete(row.id);
    if (force) clearBoardModuleCache(entryDir(row.entry), cacheScope);
    app.deviceHost?.onPexUiAdded?.(row.id);
    const done = (async () => {
      let apiTooOld = false;
      let reqApi = 0;
      try {
        const mod = await runQueued(async () => {
          if (disposed || gen.get(row.id) !== token) return null;
          return doImport(row.entry, rev);
        });
        if (!mod || disposed || gen.get(row.id) !== token) return;
        reqApi = Number(mod.MIN_SHELL_API);
        apiTooOld = Number.isFinite(reqApi) && reqApi > SHELL_API;
        if (apiTooOld) {
          app.log?.('!', `pex ui ${row.id} requires shell API v${reqApi}, this page is v${SHELL_API}`);
        }
        if (typeof mod.register !== 'function') throw new Error('index.js exports no register(app)');
        await mod.register(app, savedState);
        if (typeof mod.unregister === 'function') unregs.set(row.id, mod.unregister);
        mods.set(row.id, mod);
        if (disposed || gen.get(row.id) !== token) {
          drop(row.id);
          return;
        }
        loaded.set(row.id, row.entry);
        app.deviceHost?.onPexUiAdded?.(row.id);
        if (savedState !== undefined) restoreState(row.id, mod, savedState);
      } catch (e) {
        if (disposed || gen.get(row.id) !== token) return;
        loaded.delete(row.id);
        drop(row.id);
        const delays = Array.isArray(retryDelaysMs) ? retryDelaysMs : [];
        const canRetry = attempt < delays.length && isTransientImportError(e, apiTooOld);
        if (canRetry) {
          const delay = Math.max(0, Number(delays[attempt]) || 0);
          app.log?.('!', `pex ui ${row.id}: ${e?.message || e} (retrying in ${delay}ms)`);
          const timer = setTimeout(() => {
            retries.delete(row.id);
            if (disposed || gen.get(row.id) !== token || loaded.get(row.id) === row.entry) return;
            add(row, { force: false, rev, attempt: attempt + 1 });
          }, delay);
          timer.unref?.();
          retries.set(row.id, { timer, attempt: attempt + 1, row });
        } else {
          const hint = apiTooOld
            ? ` (requires shell API v${reqApi}, this page is v${SHELL_API} — open the board's newer web UI)`
            : '';
          app.log?.('!', `pex ui ${row.id}: ${e?.message || e}${hint}`);
        }
      } finally {
        if (inflight.get(row.id)?.token === token) inflight.delete(row.id);
      }
    })();
    inflight.set(row.id, { entry: row.entry, token, done });
    return done;
  }

  function remove(id) {
    if (!id) return;
    clearRetry(id);
    bump(id);
    const entry = loaded.get(id);
    loaded.delete(id);
    if (entry) clearBoardModuleCache(entryDir(entry), cacheScope);
    drop(id);
  }

  async function reload({ id = '', path = '', rev = null } = {}) {
    const stamp = rev || Date.now();
    const targetFolder = id || entryFolderName(path);
    const targets = [];
    for (const [paneId, entry] of [...loaded.entries()]) {
      if (!targetFolder || paneId === targetFolder || entryFolderName(entry) === targetFolder) {
        targets.push({ id: paneId, entry });
      }
    }
    const reloaded = [];
    for (const row of targets) {
      await add(row, { force: true, rev: stamp });
      if (loaded.has(row.id)) reloaded.push(row.id);
    }
    if (reloaded.length) {
      app.log?.('app', `pex ui reloaded: ${reloaded.join(', ')}`);
    }
    return reloaded;
  }

  async function sync(list) {
    if (disposed) return;
    if (list === undefined) {
      try {
        list = await doCall('ui.list');
      } catch (e) {
        if (!disposed) {
          synced = true;
          app.deviceHost?.onPexUiSynced?.();
        }
        if (e?.code === 'unknown_op' || e?.code === 'unsupported') return;
        app.log?.('!', `pex ui: ${e?.message || e}`);
        return;
      }
      if (disposed) return;
    }
    const rows = Array.isArray(list?.ui) ? list.ui : [];
    const ids = new Set();
    for (const row of rows) {
      if (row?.id) ids.add(row.id);
    }
    for (const id of [...loaded.keys()]) {
      if (!ids.has(id)) remove(id);
    }
    const pending = rows.map((row) => add(row));
    synced = true;
    app.deviceHost?.onPexUiSynced?.();
    await Promise.allSettled(pending);
  }

  function clearAll() {
    synced = false;
    clearAllRetries();
    for (const id of [...inflight.keys()]) bump(id);
    inflight.clear();
    for (const id of [...loaded.keys()]) remove(id);
  }

  function sub(topic, fn) {
    const off = doOn(topic, fn);
    if (typeof off === 'function') offs.push(off);
  }

  sub('ui.added', (d) => (!disposed ? add(d) : undefined));
  sub('ui.removed', (d) => { if (!disposed && d && d.id) remove(d.id); });
  sub('_close', () => {
    if (disposed) return;
    if (clearOnClose) {
      clearAll();
      return;
    }
    // Preserve loaded PEX UIs (e.g. Meter Graph + tsgraph) in memory across
    // transient disconnects such as mobile tab backgrounding; only abort
    // in-flight fetches so reconnect reconciles cleanly via sync().
    synced = false;
    clearAllRetries();
    for (const id of [...inflight.keys()]) bump(id);
    inflight.clear();
  });
  if (autoSync) {
    sub('_open', () => sync());
  }

  function has(id) {
    return !!id && (loaded.has(id) || inflight.has(id));
  }

  function updateUiFile(path, text, opts) {
    return pushUiFileOverWs(doCall, path, text, opts);
  }

  function dispose() {
    if (disposed) return;
    disposed = true;
    for (const off of offs) {
      try { off(); } catch {}
    }
    offs.length = 0;
    clearAll();
  }

  return { loaded, has, get synced() { return synced; }, sync, reload, updateUiFile, clearAll, dispose };
}
