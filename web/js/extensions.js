// Extra windows that live on the gateway rather than in this app.
//
// Any folder js/ext/<name>/ on the device holding an index.js that exports
// register(app) is loaded at startup; register() adds its window(s) through
// app.addWindow(), and from then on each is an ordinary pane (it tiles, tabs,
// keeps its place in a saved arrangement -- addWindow puts a late arrival
// straight into its saved place).
//
// The manifest is the firmware's own directory listing (GET /api/fs/js/ext),
// so adding or removing a module is an upload, never a change here. Another
// project ships its window by uploading js/ext/<name>/... (as an add-on
// project does). A module sits two folders below js/, so it imports the app's
// shared code as '../../controls/kit.js' and the like.
//
// A module that fails to load or register is reported in the Console and
// skipped; it never stops the app or the other modules.
//
// PEX panes are not loaded from here. A module registers one with
// pex_ui_register, and uihost.js imports js/pexui/<name>/index.js only
// after that registration (or ui.list on connect).

import { list, apiUrl, absentAtRoot } from './fs.js';
import { importBoardModule, clearBoardModuleCache } from './board_import.js';

export const EXT_DIR = 'js/ext';
const NAME = /^[A-Za-z0-9_-]+$/;
const activeExts = new WeakMap(); // app -> [{ name, windows: string[], unregister?: fn, mod?: obj, cacheScope?: string }]
const appScopes = new WeakMap();  // app -> cacheScope string

// The module names in a listing, in load order. Pure, for the unit test.
export function extensionNames(files) {
  return (files || []).filter((f) => f && f.dir && NAME.test(f.name)).map((f) => f.name).sort();
}

function dropRec(app, rec, cacheScope = '') {
  let savedState;
  try {
    if (typeof rec.mod?.saveState === 'function') {
      savedState = rec.mod.saveState(app);
    } else if (rec.windows.length === 1) {
      const w = app?.window?.(rec.windows[0]);
      if (typeof w?.saveState === 'function') savedState = w.saveState();
    }
  } catch (e) {
    app.log?.('!', `extension ${rec.name} saveState: ${e?.message || e}`);
  }
  if (typeof rec.unregister === 'function') {
    try { rec.unregister(app); } catch (e) { app.log?.('!', `extension ${rec.name} unregister: ${e?.message || e}`); }
  }
  for (const id of rec.windows) app.removeWindow?.(id);
  clearBoardModuleCache(`${EXT_DIR}/${rec.name}`, rec.cacheScope || cacheScope || '');
  return savedState;
}

async function mountOne(app, name, { importModule = null, rev = null, savedState = undefined, cacheScope = '' } = {}) {
  const entry = `${EXT_DIR}/${name}/index.js`;
  const before = app?.windows instanceof Map ? new Set(app.windows.keys()) : null;
  let mod;
  if (importModule) {
    if (cacheScope) {
      mod = await importModule(entry, rev);
    } else {
      const base = new URL(apiUrl(`/${entry}`), location.href).href;
      const url = rev ? `${base}${base.includes('?') ? '&' : '?'}v=${encodeURIComponent(String(rev))}` : base;
      mod = await importModule(url, rev);
    }
  } else {
    const opts = {};
    if (rev) opts.rev = rev;
    if (cacheScope) opts.cacheScope = cacheScope;
    if (app) {
      opts.app = app;
      if (app.hostedMode) opts.hostedMode = true;
      if (app._bleWsFs) opts.fallbackFs = app._bleWsFs;
    }
    mod = await importBoardModule(entry, opts);
  }
  if (typeof mod.register !== 'function') throw new Error('index.js exports no register(app)');
  await mod.register(app, savedState);
  const added = [];
  if (before && app?.windows instanceof Map) {
    for (const id of app.windows.keys()) if (!before.has(id)) added.push(id);
  }
  if (savedState !== undefined) {
    try {
      if (typeof mod.restoreState === 'function') mod.restoreState(app, savedState);
      else if (added.length === 1) app.window?.(added[0])?.restoreState?.(savedState);
    } catch (e) {
      app.log?.('!', `extension ${name} restoreState: ${e?.message || e}`);
    }
  }
  return {
    name,
    windows: added,
    unregister: typeof mod.unregister === 'function' ? mod.unregister : null,
    mod,
    cacheScope,
  };
}

export function unloadExtensions(app) {
  const recs = activeExts.get(app);
  const scope = appScopes.get(app) || '';
  activeExts.delete(app);
  appScopes.delete(app);
  if (!recs || !recs.length) return;
  for (const rec of recs) dropRec(app, rec, scope);
}

export async function reloadExtension(app, name = null, { rev = null, importModule = null, cacheScope = '' } = {}) {
  const stamp = rev || Date.now();
  const recs = activeExts.get(app) || [];
  const scope = cacheScope || appScopes.get(app) || '';
  const targets = name
    ? (NAME.test(name) ? [name] : [])
    : recs.map((r) => r.name);
  const reloaded = [];
  for (const target of targets) {
    const idx = recs.findIndex((r) => r.name === target);
    const recScope = (idx >= 0 ? recs[idx].cacheScope : '') || scope;
    const savedState = idx >= 0 ? dropRec(app, recs[idx], recScope) : undefined;
    if (idx >= 0) recs.splice(idx, 1);
    else clearBoardModuleCache(`${EXT_DIR}/${target}`, recScope);
    try {
      const rec = await mountOne(app, target, { importModule, rev: stamp, savedState, cacheScope: recScope });
      recs.push(rec);
      reloaded.push(target);
    } catch (e) {
      app.log?.('!', `extension ${target} reload: ${e?.message || e}`);
    }
  }
  if (recs.length) activeExts.set(app, recs);
  else activeExts.delete(app);
  if (reloaded.length) app.log?.('app', `extensions reloaded: ${reloaded.join(', ')}`);
  return reloaded;
}

export async function loadExtensions(app, { listDir = list, importModule = null, absent = absentAtRoot, cacheScope = '' } = {}) {
  if (cacheScope) appScopes.set(app, cacheScope);
  if (await absent(EXT_DIR)) return [];          // no js/ at all (a packed image): skip the 404
  let r;
  try {
    r = await listDir(EXT_DIR);
  } catch {
    return [];
  }
  if (!r || !r.ok) return [];                    // no js/ext/ (404) or no device: nothing to load
  const loaded = [];
  const recs = activeExts.get(app) || [];
  for (const name of extensionNames(r.files)) {
    if (recs.some((x) => x.name === name)) continue;
    try {
      const rec = await mountOne(app, name, { importModule, cacheScope });
      recs.push(rec);
      loaded.push(name);
    } catch (e) {
      app.log?.('!', `extension ${name}: ${e?.message || e}`);
    }
  }
  if (recs.length) activeExts.set(app, recs);
  if (loaded.length) app.log?.('app', `extensions loaded: ${loaded.join(', ')}`);
  return loaded;
}
