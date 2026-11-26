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

export function startUiHost(app, { call, on, importModule } = {}) {
  const ws = app.ws;
  const doCall = call || ((op, params) => ws.call(op, params));
  const doOn = on || ((topic, fn) => ws.on(topic, fn));
  const doImport = importModule || ((entry) => {
    const path = '/' + String(entry || '').replace(/^\/+/, '');
    return import(new URL(apiUrl(path), location.href).href);
  });
  const loaded = new Map();   // id -> entry that register() finished for
  const gen = new Map();      // id -> token, so a remove during import wins
  const inflight = new Map(); // id -> { entry, token, done }

  function bump(id) {
    const n = (gen.get(id) || 0) + 1;
    gen.set(id, n);
    return n;
  }

  function add(row) {
    if (!row || !ID_RE.test(row.id) || typeof row.entry !== 'string' || !row.entry) return;
    if (loaded.get(row.id) === row.entry) return;
    const pending = inflight.get(row.id);
    if (pending && pending.entry === row.entry) return pending.done;
    const token = bump(row.id);
    if (loaded.has(row.id)) app.removeWindow(row.id);
    loaded.delete(row.id);
    const path = '/' + row.entry.replace(/^\/+/, '');
    const url = new URL(apiUrl(path), location.href).href;
    const done = (async () => {
      try {
        const mod = await doImport(url);
        if (gen.get(row.id) !== token) return;
        if (typeof mod.register !== 'function') throw new Error('index.js exports no register(app)');
        await mod.register(app);
        if (gen.get(row.id) !== token) {
          app.removeWindow(row.id);
          return;
        }
        loaded.set(row.id, row.entry);
      } catch (e) {
        if (gen.get(row.id) !== token) return;
        loaded.delete(row.id);
        app.removeWindow(row.id);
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
    app.removeWindow(id);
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
