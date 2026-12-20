// The web app's features (web/features.json): which this build carries, and
// loading their code after the page is up.
//
// Packed (tools/make_pack.mjs), the loader in index.html provides
// globalThis.btgwPack: the table, the features this device was given, and
// load(id) / import(path), which fetch a feature's pack the first time it is
// needed. Unpacked (the dev tree, or a device given the plain files), every
// feature is here and import() is a plain import of the file.
//
// DOM-free apart from document.baseURI, so it is unit-tested.

function baseUrl() {
  if (typeof document !== 'undefined') return new URL('./', document.baseURI).href;
  return new URL('../', import.meta.url).href;   // node: web/ is js/'s parent
}

// A web-root path ('js/x.js') from a path or an absolute URL under the page.
export function webPath(p) {
  const s = String(p);
  const base = baseUrl();
  if (/^[a-z][a-z0-9+.-]*:/i.test(s)) return s.startsWith(base) ? s.slice(base.length).split(/[?#]/)[0] : null;
  return s.replace(/^\.?\//, '');
}

// The firmware side of `needs`: any listed module or transport.
export function needsMet(needs, info) {
  if (!needs) return true;
  if (!info) return true;               // not heard yet: assume so
  const any = (have, want) => Array.isArray(have) && Array.isArray(want) && want.some((w) => have.includes(w));
  return any(info.modules, needs.modules) || any(info.transports, needs.transports);
}

// Features in dependency order: each after everything it requires.
export function loadOrder(table, ids) {
  const out = [];
  const seen = new Set();
  const visit = (id) => {
    if (seen.has(id) || !table[id]) return;
    seen.add(id);
    for (const r of table[id].requires || []) visit(r);
    out.push(id);
  };
  for (const id of ids) visit(id);
  return out;
}

export class Features {
  // table: features.json's "features". shipped: the ids this device has
  // (null = all). pack: the packed loader, if any.
  constructor({ table = {}, shipped = null, pack = null } = {}) {
    this.table = table;
    this.pack = pack;
    this._shipped = shipped ? new Set(shipped) : null;
    this._loads = new Map();       // id -> Promise of the feature's install()ed state
    this._revs = new Map();        // id -> live-reload rev for unpacked cache-busting
    this.status = new Map();       // id -> { state: 'waiting'|'loading'|'ready'|'failed', got, total, error }
    this._listeners = new Set();
  }

  // The page's table. Packed, the loader has it; unpacked, features.json is
  // fetched (one small request, the dev tree only).
  static async boot() {
    const pack = globalThis.btgwPack;
    if (pack?.features) {
      return new Features({ table: pack.features.table, shipped: pack.features.shipped, pack });
    }
    let table = {};
    try {
      const r = await fetch(new URL('features.json', baseUrl()).href, { cache: 'no-store' });
      if (r.ok) table = (await r.json()).features || {};
    } catch { /* no table: only core's built-ins, and every import still works */ }
    return new Features({ table });
  }

  has(id) {
    if (id === 'core') return true;
    if (!this.table[id] && Object.keys(this.table).length) return false;
    return this._shipped ? this._shipped.has(id) : true;
  }

  // The optional features this build has (core is always here, and is
  // already loaded by the time anything asks).
  ids() { return Object.keys(this.table).filter((id) => id !== 'core' && this.has(id)); }

  // Every { feature, ...def } of one kind ('windows' or 'sections') this
  // build has, in table order.
  defs(kind) {
    const out = [];
    for (const id of ['core', ...this.ids()]) for (const d of this.table[id]?.[kind] || []) out.push({ feature: id, ...d });
    return out;
  }

  // Whether the board in front of us can use a feature (its sys.info).
  usable(id, info) { return this.has(id) && needsMet(this.table[id]?.needs, info); }

  // A module from any feature in this build. A packed feature is fetched
  // first; a feature this build does not have is an error naming it.
  import(path, { rev = null } = {}) {
    const p = webPath(path);
    if (p == null) return import(path);
    if (this.pack?.import) return this.pack.import(p);
    let url = new URL(p, baseUrl()).href;
    const tag = rev || this._revForPath(p);
    if (tag) url += `${url.includes('?') ? '&' : '?'}v=${encodeURIComponent(String(tag))}`;
    return import(url);
  }

  _revForPath(p) {
    for (const [id, rev] of this._revs) {
      const f = this.table[id];
      if (!f) continue;
      if (f.install === p) return rev;
      if ((f.windows || []).some((w) => w.module === p)) return rev;
      if ((f.sections || []).some((s) => s.module === p)) return rev;
      if (id.startsWith('dev-') && p.startsWith('js/devices/' + id.slice(4))) return rev;
    }
    return null;
  }

  // Live-reload one optional feature in place without reloading the page.
  async reload(id, app, rev = null) {
    if (id === 'core' || !this.has(id)) return false;
    const stamp = rev || Date.now();
    this._loads.delete(id);
    this._revs.set(id, stamp);
    const f = this.table[id] || {};
    this._set(id, { state: 'loading', got: 0, total: f.bytes || 0 });
    const p = (async () => {
      try {
        if (this.pack?.reload) {
          await this.pack.reload(id, (got, total) => this._set(id, { state: 'loading', got, total }));
        }
        if (f.install) {
          const m = await this.import(f.install, { rev: stamp });
          await m.reinstall?.(app);
        }
        await app?.featureReloaded?.(id, stamp);
        this._set(id, { state: 'ready', got: f.bytes || 0, total: f.bytes || 0 });
        return true;
      } catch (e) {
        this._set(id, { state: 'failed', error: e.message || String(e) });
        throw e;
      }
    })();
    this._loads.set(id, p);
    p.catch(() => {});
    return p;
  }

  // Loads a feature (and what it requires) and runs its install(app) once.
  load(id, app) {
    if (id === 'core') return Promise.resolve();
    if (!this.has(id)) return Promise.reject(new Error(`the ${id} feature is not in this build`));
    if (this._loads.has(id)) return this._loads.get(id);
    const f = this.table[id] || {};
    const p = (async () => {
      for (const r of f.requires || []) await this.load(r, app);
      this._set(id, { state: 'loading', got: 0, total: f.bytes || 0 });
      try {
        if (this.pack?.load) await this.pack.load(id, (got, total) => this._set(id, { state: 'loading', got, total }));
        if (f.install) {
          const m = await this.import(f.install);
          await m.install?.(app);
        }
        // The app builds the feature's windows and sections before the
        // feature counts as ready, so "ready" means usable.
        await app?.featureLoaded?.(id);
        this._set(id, { state: 'ready', got: f.bytes || 0, total: f.bytes || 0 });
      } catch (e) {
        this._set(id, { state: 'failed', error: e.message || String(e) });
        throw e;
      }
    })();
    this._loads.set(id, p);
    p.catch(() => {});
    return p;
  }

  // Every feature this build has, one at a time (the board answers one
  // request well, not ten): `first` ids lead, the rest follow in table order.
  loadAll(app, first = []) {
    const order = loadOrder(this.table, [...first.filter((id) => id !== 'core' && this.has(id)), ...this.ids()]);
    for (const id of order) if (!this.status.has(id)) this._set(id, { state: 'waiting' });
    return order.reduce((chain, id) => chain.then(() => this.load(id, app).catch(() => {})), Promise.resolve());
  }

  // { done, total, current, failed } across every feature being loaded.
  summary() {
    let done = 0;
    let total = 0;
    let current = null;
    const failed = [];
    for (const [id, s] of this.status) {
      if (id === 'core') continue;
      total++;
      if (s.state === 'ready') done++;
      else if (s.state === 'failed') { done++; failed.push(id); }
      else if (s.state === 'loading' && !current) current = { id, title: this.table[id]?.title || id, frac: s.total ? s.got / s.total : 0 };
    }
    return { done, total, current, failed };
  }

  onChange(fn) { this._listeners.add(fn); return () => this._listeners.delete(fn); }

  _set(id, s) {
    this.status.set(id, s);
    for (const fn of this._listeners) fn(id, s, this);
  }
}
