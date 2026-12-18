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

const ID_RE = /^[A-Za-z0-9_-]{1,31}$/;

// One absolute URL for a registered entry. An entry is a device path
// (js/pexui/<name>/index.js). An absolute URL is left alone, so a second
// pass does not ask for http://host/http://host/js/pexui/...
export function uiModuleUrl(entry) {
  const s = String(entry || '');
  if (/^[a-z][a-z0-9+.-]*:/i.test(s)) return s;
  const path = '/' + s.replace(/^\/+/, '');
  return new URL(apiUrl(path), location.href).href;
}

function loadUrl(url) {
  // The page never sets this. Unit tests do, so the default importer can
  // be checked without a device.
  const hook = globalThis.__btgwUiImport;
  if (typeof hook === 'function') return hook(url);
  return import(url);
}

export function startUiHost(app, { call, on, importModule } = {}) {
  const ws = app.ws;
  const doCall = call || ((op, params) => ws.call(op, params));
  const doOn = on || ((topic, fn) => ws.on(topic, fn));
  // importModule, when a test supplies one, receives the entry path.
  // The default builds the URL once and imports that.
  const doImport = importModule || ((entry) => loadUrl(uiModuleUrl(entry)));
  const loaded = new Map();   // id -> entry that register() finished for
  const unregs = new Map();   // id -> optional unregister(app) hook
  const gen = new Map();      // id -> token, so a remove during import wins
  const inflight = new Map(); // id -> { entry, token, done }

  function bump(id) {
    const n = (gen.get(id) || 0) + 1;
    gen.set(id, n);
    return n;
  }

  function drop(id) {
    const fn = unregs.get(id);
    unregs.delete(id);
    if (typeof fn === 'function') {
      try { fn(app); } catch (e) { app.log?.('!', `pex ui ${id} unregister: ${e?.message || e}`); }
    }
    app.removeWindow(id);
  }

  function add(row) {
    if (!row || !ID_RE.test(row.id) || typeof row.entry !== 'string' || !row.entry) return;
    if (loaded.get(row.id) === row.entry) return;
    const pending = inflight.get(row.id);
    if (pending && pending.entry === row.entry) return pending.done;
    const token = bump(row.id);
    if (loaded.has(row.id)) drop(row.id);
    loaded.delete(row.id);
    const done = (async () => {
      try {
        const mod = await doImport(row.entry);
        if (gen.get(row.id) !== token) return;
        if (typeof mod.register !== 'function') throw new Error('index.js exports no register(app)');
        await mod.register(app);
        if (typeof mod.unregister === 'function') unregs.set(row.id, mod.unregister);
        if (gen.get(row.id) !== token) {
          drop(row.id);
          return;
        }
        loaded.set(row.id, row.entry);
      } catch (e) {
        if (gen.get(row.id) !== token) return;
        loaded.delete(row.id);
        drop(row.id);
        app.log?.('!', `pex ui ${row.id}: ${e?.message || e}`);
      } finally {
        if (inflight.get(row.id)?.token === token) inflight.delete(row.id);
      }
    })();
    inflight.set(row.id, { entry: row.entry, token, done });
    return done;
  }

  function remove(id) {
    if (!id) return;
    bump(id);
    loaded.delete(id);
    drop(id);
  }

  async function sync(list) {
    const rows = Array.isArray(list?.ui) ? list.ui : [];
    const ids = new Set();
    for (const row of rows) {
      if (!row?.id) continue;
      ids.add(row.id);
      await add(row);
    }
    for (const id of [...loaded.keys()]) {
      if (!ids.has(id)) remove(id);
    }
  }

  doOn('ui.added', (d) => add(d));
  doOn('ui.removed', (d) => { if (d && d.id) remove(d.id); });
  doOn('_open', async () => {
    try {
      await sync(await doCall('ui.list'));
    } catch (e) {
      if (e?.code === 'unknown_op') return;
      app.log?.('!', `pex ui: ${e?.message || e}`);
    }
  });

  return { loaded, sync };
}
