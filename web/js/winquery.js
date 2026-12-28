// Query available windows and their PEX backend module presence/state across
// both the local board and LAN-discovered peer boards — even when the PEX
// module backend is stopped, unloaded, or not installed on that board.
//
// Uses the native firmware `ui.query` RPC when available, and seamlessly falls
// back to `ui.list` + `pex.list` + `pex.installed` + `fs.list('js/pexui')` on
// older firmware images so every live board works immediately.

const ID_RE = /^[A-Za-z0-9_-]{1,31}$/;

// Generate candidate PEX module names for a window id: exact match, underscore
// prefixes longest-to-shortest, and final suffix (matches src/pex/pex_ui_tab.c).
export function inferModuleCandidates(id) {
  const s = String(id || '').trim();
  if (!s || !ID_RE.test(s)) return [];
  const out = [];
  const push = (v) => {
    if (v && v.length < 24 && ID_RE.test(v) && !out.includes(v)) out.push(v);
  };
  push(s);
  for (let i = s.length; i > 0; i--) {
    if (s[i - 1] === '_') push(s.slice(0, i - 1));
  }
  const lastU = s.lastIndexOf('_');
  if (lastU > 0 && lastU + 1 < s.length) push(s.slice(lastU + 1));
  return out;
}

export function splitScopedWindowId(rawId) {
  const s = String(rawId || '').trim();
  if (!s) return { baseId: '', board: 'local' };
  const parts = s.split('@');
  if (parts.length === 1) return { baseId: s, board: 'local' };
  // Legacy device panes can be `anker-pps.controls@MAC` (local) or
  // `anker-pps.controls@MAC@peerName` (peer).
  if (parts.length >= 3) {
    return { baseId: `${parts[0]}@${parts[1]}`, board: parts.slice(2).join('@') };
  }
  // 2 parts: `id@peer` vs `plugin.kind@MAC` (MAC is 12 hex chars or colon-MAC).
  const tail = parts[1];
  if (parts[0].includes('.') && (/^[0-9A-Fa-f]{12}$/.test(tail) || /^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$/.test(tail))) {
    return { baseId: s, board: 'local' };
  }
  return { baseId: parts[0], board: tail || 'local' };
}

function inferCategoryForPexUi(id, moduleName) {
  const s = `${id || ''} ${moduleName || ''}`.toLowerCase();
  if (s.includes('anker') || s.includes('a1761') || s.includes('a2687')) return 'Anker';
  if (s.includes('usb_meter') || s.includes('km003c') || s.includes('km001')) return 'USB Meters';
  if (s.includes('swd')) return 'SWD';
  if (s.includes('pinecil')) return 'Pinecil';
  if (s.includes('ws2812')) return 'WS2812';
  return 'PEX';
}

function normalizeRpcWindow(w, board) {
  const baseId = String(w?.id || '').trim();
  if (!baseId) return null;
  const scopedId = board === 'local' ? baseId : `${baseId}@${board}`;
  const backend = String(w?.backend || (w?.registered ? 'running' : 'missing'));
  const mod = String(w?.module || '');
  const canStart = w?.can_start != null
    ? !!w.can_start
    : ((backend === 'installed' || backend === 'loaded') && !!mod);
  return {
    id: scopedId,
    baseId,
    board,
    title: String(w?.title || baseId),
    entry: String(w?.entry || `js/pexui/${baseId}/index.js`),
    module: mod,
    category: inferCategoryForPexUi(baseId, mod),
    kind: 'pexui',
    registered: !!w?.registered,
    uiPresent: w?.ui_present != null ? !!w.ui_present : true,
    backend,
    canStart,
  };
}

// Fallback synthesis when a board's firmware does not yet implement `ui.query`.
async function fallbackQueryBoard(call, { board = 'local', id = '', module = '' } = {}) {
  const safeCall = async (op, params) => {
    try { return await call(op, params); } catch { return null; }
  };
  const [uiListRes, pexListRes, pexInstRes, fsUiRes] = await Promise.all([
    safeCall('ui.list', {}),
    safeCall('pex.list', {}),
    safeCall('pex.installed', {}),
    safeCall('fs.list', { path: 'js/pexui' }),
  ]);

  const loadedStates = new Map();
  for (const m of pexListRes?.modules || []) {
    if (!m?.name) continue;
    loadedStates.set(m.name, m.state === 'running' ? 'running' : 'loaded');
  }
  const installedSet = new Set();
  for (const m of pexInstRes?.modules || []) {
    if (m?.name) installedSet.add(m.name);
  }
  const probeOne = (modName) => {
    if (!modName) return null;
    if (loadedStates.has(modName)) return loadedStates.get(modName);
    if (installedSet.has(modName)) return 'installed';
    return null;
  };
  const probeModule = (name, isWindowId) => {
    if (!name) return { module: '', backend: 'missing' };
    if (!isWindowId) {
      return { module: name, backend: probeOne(name) || 'missing' };
    }
    const cands = inferModuleCandidates(name);
    for (const c of cands) {
      const st = probeOne(c);
      if (st) return { module: c, backend: st };
    }
    const us = name.indexOf('_');
    if (us > 0) {
      const pref = name.slice(0, us + 1);
      for (const instName of [...loadedStates.keys(), ...installedSet]) {
        if (instName.startsWith(pref)) {
          return { module: instName, backend: probeOne(instName) || 'installed' };
        }
      }
    }
    return { module: cands[cands.length > 1 ? 1 : 0] || '', backend: 'missing' };
  };

  const byId = new Map();
  for (const r of uiListRes?.ui || []) {
    if (!r?.id) continue;
    byId.set(r.id, {
      id: r.id,
      title: r.title || r.id,
      entry: r.entry || `js/pexui/${r.id}/index.js`,
      module: r.module || '',
      registered: true,
      ui_present: true,
    });
  }
  for (const e of fsUiRes?.entries || []) {
    if (!e?.dir || !e?.name || !ID_RE.test(e.name)) continue;
    if (!byId.has(e.name)) {
      byId.set(e.name, {
        id: e.name,
        title: e.name,
        entry: `js/pexui/${e.name}/index.js`,
        module: '',
        registered: false,
        ui_present: true,
      });
    }
  }
  if (id && ID_RE.test(id) && !byId.has(id)) {
    byId.set(id, {
      id,
      title: id,
      entry: `js/pexui/${id}/index.js`,
      module: '',
      registered: false,
      ui_present: false,
    });
  }

  const out = [];
  for (const item of byId.values()) {
    if (id && item.id !== id) continue;
    const probed = item.module
      ? probeModule(item.module, false)
      : probeModule(item.id, true);
    const mod = item.module || probed.module;
    if (module && mod !== module) continue;
    const rec = normalizeRpcWindow({
      ...item,
      module: mod,
      backend: probed.backend,
      can_start: (probed.backend === 'installed' || probed.backend === 'loaded') && !!mod,
    }, board);
    if (rec) out.push(rec);
  }
  return out;
}

// Query a single board (local or peer) via `ui.query` with automatic fallback.
export async function queryBoardWindows(call, { board = 'local', id = '', module = '' } = {}) {
  const params = {};
  if (id) params.id = id;
  if (module) params.module = module;
  try {
    const res = await call('ui.query', params);
    if (res && Array.isArray(res.windows)) {
      return res.windows.map((w) => normalizeRpcWindow(w, board)).filter(Boolean);
    }
  } catch (e) {
    if (e?.code !== 'unknown_op' && e?.code !== 'unsupported' && !/not supported/i.test(String(e?.message || ''))) {
      // If the connection itself failed, fall through to fallback only if transient isn't fatal.
    }
  }
  return fallbackQueryBoard(call, { board, id, module });
}

function getPeerMap(app) {
  const ph = app?.peers || app?._peers;
  if (ph?.peers instanceof Map) return ph.peers;
  return null;
}

function waitWsOpen(ws, ms = 4000) {
  if (!ws || ws.connected) return Promise.resolve();
  if (typeof ws.on !== 'function') return Promise.resolve();
  return new Promise((resolve, reject) => {
    const t = setTimeout(() => { off?.(); reject(new Error('peer connect timeout')); }, ms);
    const off = ws.on('_open', () => { clearTimeout(t); off?.(); resolve(); });
  });
}

// Query all known windows across local board and (optionally) LAN peer boards,
// merging live registered webapp windows with PEX backend query results.
export async function queryAllWindows(app, {
  id = '',
  board = '',
  module = '',
  includePeers = true,
  includeStopped = true,
  includeBuiltin = true,
} = {}) {
  const parsedId = id ? splitScopedWindowId(id) : { baseId: '', board: '' };
  const wantBoard = board || (id && parsedId.board !== 'local' ? parsedId.board : '');
  const wantBaseId = id ? parsedId.baseId : '';

  const results = new Map(); // scopedId -> record
  const boardsQueried = [];

  // 1. Seed from currently registered webapp windows (if requested).
  if (includeBuiltin && app?.windows instanceof Map) {
    for (const [winId, rec] of app.windows) {
      const def = rec?.def || {};
      const winBoard = def.peer || splitScopedWindowId(winId).board || 'local';
      const baseId = winBoard !== 'local' && winId.endsWith(`@${winBoard}`)
        ? winId.slice(0, -(winBoard.length + 1))
        : winId;
      if (wantBoard && winBoard !== wantBoard) continue;
      if (wantBaseId && baseId !== wantBaseId && winId !== id) continue;
      let cat = def.group || 'Tools';
      if (winBoard !== 'local' && cat.endsWith(` [${winBoard}]`)) {
        cat = cat.slice(0, -(winBoard.length + 3)).trim();
      }
      const isDevice = baseId.includes('.') && baseId.includes('@');
      results.set(winId, {
        id: winId,
        baseId,
        board: winBoard,
        title: def.title || def.short || winId,
        entry: '',
        module: '',
        category: cat || 'Other',
        kind: isDevice ? 'device' : 'builtin',
        registered: true,
        uiPresent: true,
        backend: isDevice ? 'running' : 'builtin',
        canStart: false,
      });
    }
  }

  // 2. Query local board PEX windows.
  const mergeList = (list) => {
    for (const w of list) {
      if (!includeStopped && !w.registered && w.backend !== 'running') continue;
      const existing = results.get(w.id);
      if (existing) {
        results.set(w.id, {
          ...existing,
          ...w,
          title: existing.title && existing.title !== existing.baseId ? existing.title : w.title,
          category: existing.category && existing.category !== 'Other' ? existing.category : w.category,
          registered: existing.registered || w.registered,
        });
      } else {
        results.set(w.id, w);
      }
    }
  };

  if ((!wantBoard || wantBoard === 'local') && app?.ws?.connected) {
    boardsQueried.push('local');
    const list = await queryBoardWindows(
      (op, p) => app.ws.call(op, p),
      { board: 'local', id: wantBaseId, module },
    );
    mergeList(list);
  }

  // 3. Query LAN-discovered peer boards sequentially (respecting 2-socket boards).
  const peerMap = includePeers ? getPeerMap(app) : null;
  if (peerMap) {
    for (const [peerName, row] of peerMap) {
      if (wantBoard && peerName !== wantBoard) continue;
      const sess = row?.session;
      if (!sess?.ws) continue;
      const borrowed = sess.held === 0;
      if (borrowed) sess.acquire?.();
      try {
        await waitWsOpen(sess.ws, 4000);
        boardsQueried.push(peerName);
        const list = await queryBoardWindows(
          (op, p) => sess.ws.call(op, p),
          { board: peerName, id: wantBaseId, module },
        );
        mergeList(list);
      } catch {
        // Unreachable peer stays quiet rather than failing the whole query.
      } finally {
        if (borrowed) sess.release?.();
      }
    }
  }

  let windows = [...results.values()];
  if (module) {
    windows = windows.filter((w) => w.module === module);
  }
  if (!includeStopped) {
    windows = windows.filter((w) => w.registered || w.backend === 'running' || w.backend === 'builtin');
  }
  return { windows, boardsQueried };
}

// Start (and load if needed) the PEX backend module for a window on its local
// or LAN peer board, then refresh that board's uiHost so the window appears.
export async function startWindowBackend(app, target, { board = '' } = {}) {
  let rec = (target && typeof target === 'object') ? target : null;
  if (!rec) {
    const rawId = String(target || '').trim();
    if (!rawId) return { ok: false, error: 'invalid_window' };
    const parsed = splitScopedWindowId(rawId);
    const targetBoard = board || parsed.board || 'local';
    const q = await queryAllWindows(app, {
      id: parsed.baseId,
      board: targetBoard,
      includePeers: targetBoard !== 'local',
      includeStopped: true,
      includeBuiltin: false,
    });
    rec = q.windows.find((w) => w.id === rawId || (w.baseId === parsed.baseId && w.board === targetBoard)) || q.windows[0] || null;
    if (!rec) {
      return { ok: false, error: 'not_found', id: rawId, board: targetBoard };
    }
  }

  const targetBoard = board || rec.board || 'local';
  const mod = rec.module || '';
  if (rec.backend === 'running') {
    if (targetBoard === 'local') await app?.pexUi?.sync?.();
    else await getPeerMap(app)?.get(targetBoard)?.session?.uiHost?.sync?.();
    return { ok: true, alreadyRunning: true, board: targetBoard, module: mod, id: rec.id };
  }
  if (!mod || rec.backend === 'missing' || !rec.canStart) {
    // Check if another LAN board has this window's backend available.
    let availableOn = [];
    if (rec.baseId) {
      const other = await queryAllWindows(app, {
        id: rec.baseId,
        includePeers: true,
        includeStopped: true,
        includeBuiltin: false,
      });
      availableOn = other.windows
        .filter((w) => w.board !== targetBoard && w.backend !== 'missing')
        .map((w) => ({ board: w.board, module: w.module, backend: w.backend, id: w.id }));
    }
    return { ok: false, error: 'backend_missing', board: targetBoard, module: mod, id: rec.id, availableOn };
  }

  let ws = app?.ws;
  let uiHost = app?.pexUi;
  let sess = null;
  let borrowed = false;
  if (targetBoard !== 'local') {
    sess = getPeerMap(app)?.get(targetBoard)?.session || null;
    if (!sess?.ws) return { ok: false, error: 'peer_offline', board: targetBoard, module: mod, id: rec.id };
    borrowed = sess.held === 0;
    if (borrowed) sess.acquire?.();
    ws = sess.ws;
    uiHost = sess.uiHost;
  }

  try {
    await waitWsOpen(ws, 4000);
    if (rec.backend === 'installed') {
      await ws.call('pex.load', { name: mod });
    }
    await ws.call('pex.start', { name: mod });
    if (uiHost?.sync) {
      try { await uiHost.sync(); } catch {}
    }
    return { ok: true, started: true, board: targetBoard, module: mod, id: rec.id };
  } catch (e) {
    return {
      ok: false,
      error: e?.code || 'start_failed',
      message: e?.message || String(e),
      board: targetBoard,
      module: mod,
      id: rec.id,
    };
  } finally {
    if (borrowed) sess?.release?.();
  }
}
