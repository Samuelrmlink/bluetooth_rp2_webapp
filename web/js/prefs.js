// What the browser remembers between visits: the window arrangement, and a
// handful of UI preferences (vim in the editor, the sidebar). localStorage
// only -- nothing here is device state, and nothing here may break the page:
// a hand-edited, stale or foreign record degrades to the defaults.
//
// Taken from the km003c web app's prefs.js with its history removed. That
// file carries a cookie format, two migrations and a meter's chart settings;
// this app starts at v1 and has none of them. The one migration kept is the
// gateway's own: the old Explorer stored an unversioned {tree, floating}
// under the same key, and that tree format is exactly what Layout.fromJSON
// reads, so an old arrangement carries over (panes that no longer exist are
// dropped by fromJSON, as for any record).

import { Layout, isValidPaneId } from './tiles.js';

const STORE_KEY = 'btgw.layout';
const STORE_VERSION = 1;
const PREFS_KEY = 'btgw.prefs';

// Private windows and storage-blocked browsers throw rather than returning
// null. Every access goes through these, so the page works without storage.
function storageGet(key) {
  try {
    return localStorage.getItem(key);
  } catch {
    return null;
  }
}

function storageSet(key, value) {
  try {
    localStorage.setItem(key, value);
  } catch {
    // Out of quota or blocked: the arrangement is simply not remembered.
  }
}

function readJSON(key) {
  const raw = storageGet(key);
  if (!raw) return null;
  try {
    const rec = JSON.parse(raw);
    return rec && typeof rec === 'object' ? rec : null;
  } catch {
    return null;
  }
}

function sanitizePaneMeta(raw) {
  const out = {};
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) return out;
  for (const [id, v] of Object.entries(raw)) {
    if (!isValidPaneId(id) || !v || typeof v !== 'object') continue;
    const entry = {};
    if (typeof v.title === 'string' && v.title) entry.title = v.title.slice(0, 120);
    if (typeof v.short === 'string' && v.short) entry.short = v.short.slice(0, 80);
    if (typeof v.group === 'string' && v.group) entry.group = v.group.slice(0, 80);
    if (entry.title || entry.short || entry.group) out[id] = entry;
  }
  return out;
}

// Every pane id referenced by a persisted layout state ({ tree, floating }).
export function layoutPaneIds(state) {
  const ids = new Set();
  const walk = (n) => {
    if (Array.isArray(n)) {
      if (n.length === 4) {
        walk(n[2]);
        walk(n[3]);
      }
      return;
    }
    if (typeof n === 'string' && n) ids.add(n);
  };
  if (state && typeof state === 'object') {
    walk(state.tree);
    if (Array.isArray(state.floating)) {
      for (const f of state.floating) {
        if (f && typeof f.p === 'string' && f.p) ids.add(f.p);
      }
    }
  }
  return ids;
}

function humanizeToken(tok) {
  return String(tok || '')
    .split(/[_-]+/)
    .filter(Boolean)
    .map((w) => w.charAt(0).toUpperCase() + w.slice(1))
    .join(' ');
}

// Human-readable title for a pane held in a saved layout before its module,
// extension, device, or peer has registered it.
export function paneTitleFallback(id, metaMap = null) {
  const m = metaMap instanceof Map ? metaMap.get(id) : metaMap?.[id];
  if (m?.title) return m.title;
  if (m?.short) return m.short;
  const s = String(id || '');
  const parts = s.split('@');
  const win = parts[0] || s;
  const segs = win.split(/[.:]/).filter(Boolean);
  const kind = segs[segs.length - 1] || win;
  const label = humanizeToken(kind) || kind;
  if (parts.length >= 3) {
    return `${label} · device ${parts[1]} [${parts.slice(2).join('@')}] (not reporting)`;
  }
  if (parts.length === 2) {
    if (segs.length <= 1) return `${label} [${parts[1]}] (offline)`;
    return `${label} · ${parts[1]} (not reporting)`;
  }
  if (segs.length > 1) return segs.map(humanizeToken).join(' · ');
  return label || s;
}

// Picker group + short label for an unregistered pane held in a saved layout.
export function panePartsFallback(id, metaMap = null) {
  const m = metaMap instanceof Map ? metaMap.get(id) : metaMap?.[id];
  if (m && (m.short || m.title || m.group)) {
    return { short: m.short || m.title || id, group: m.group || '' };
  }
  return { short: paneTitleFallback(id, metaMap), group: '' };
}

/* Returns { layout: Layout, mode, active, meta }. `defaults` supplies the layout
   and mode when nothing usable is stored. Deferred/dynamic pane ids (PEX UI
   modules, extensions, peer/device panes) are preserved so async registration
   after boot restores them straight into their saved tiles and floats. */
export function readLayoutStore(defaults, knownPanes) {
  const rec = readJSON(STORE_KEY);
  // v1, or the old Explorer's unversioned record (no `v`, same tree shape).
  if (rec && (rec.v === STORE_VERSION || rec.v === undefined)
      && (rec.tree === null || typeof rec.tree === 'string' || Array.isArray(rec.tree))) {
    const layout = Layout.fromJSON(
      { tree: rec.tree, floating: rec.floating },
      knownPanes,
      { preserveUnknown: true },
    );
    if (layout.leaves().length) {
      return {
        mode: typeof rec.mode === 'string' ? rec.mode : defaults.mode,
        layout,
        active: Number.isInteger(rec.active) ? rec.active : 0,
        meta: sanitizePaneMeta(rec.meta),
      };
    }
  }
  return { mode: defaults.mode, layout: defaults.layout(), active: 0, meta: {} };
}

/* `state` is LayoutManager.state: { mode, tree, floating, active, meta? }. */
export function writeLayoutStore(state) {
  const rec = {
    v: STORE_VERSION,
    mode: state.mode,
    tree: state.tree,
    floating: state.floating,
    active: state.active,
  };
  const meta = sanitizePaneMeta(state.meta);
  if (Object.keys(meta).length) rec.meta = meta;
  storageSet(STORE_KEY, JSON.stringify(rec));
}

// UI preferences, one small object. Unknown keys are kept, so a newer page
// and an older one sharing a browser do not erase each other's settings.
const PREF_DEFAULTS = {
  vim: true,              // vim keys in the editor
  sidebar: true,          // editor sidebar open
  sidebarWidth: 220,      // px
  preferHttpBulk: false,  // off: reuse existing WS; on: HTTP Range slices for bulk transfers
  opsAutoOpenStart: true,   // open Operations modal when a task starts
  opsAutoOpenFinish: false, // open Operations modal when a task finishes
  opsAutoDismiss: false,    // auto-dismiss Operations modal when it opened automatically
  opsAutoDismissSec: 4,     // seconds after all operations finish before auto-dismissing
};

function touchFirst() {
  try {
    return typeof matchMedia === 'function' && matchMedia('(pointer: coarse)').matches;
  } catch {
    return false;
  }
}

export function readPrefs() {
  const rec = readJSON(PREFS_KEY) || {};
  const out = { ...PREF_DEFAULTS, ...rec };
  // Never chosen: off on a touch-first device, where vim's normal mode would
  // leave an on-screen keyboard with nothing to type into; on everywhere else.
  if (typeof rec.vim !== 'boolean') out.vim = !touchFirst();
  else if (typeof out.vim !== 'boolean') out.vim = PREF_DEFAULTS.vim;
  if (typeof out.sidebar !== 'boolean') out.sidebar = PREF_DEFAULTS.sidebar;
  if (typeof out.preferHttpBulk !== 'boolean') out.preferHttpBulk = PREF_DEFAULTS.preferHttpBulk;
  if (typeof out.opsAutoOpenStart !== 'boolean') out.opsAutoOpenStart = PREF_DEFAULTS.opsAutoOpenStart;
  if (typeof out.opsAutoOpenFinish !== 'boolean') out.opsAutoOpenFinish = PREF_DEFAULTS.opsAutoOpenFinish;
  if (typeof out.opsAutoDismiss !== 'boolean') out.opsAutoDismiss = PREF_DEFAULTS.opsAutoDismiss;
  if (!Number.isFinite(out.opsAutoDismissSec) || out.opsAutoDismissSec < 1 || out.opsAutoDismissSec > 60) {
    out.opsAutoDismissSec = PREF_DEFAULTS.opsAutoDismissSec;
  }
  if (!Number.isFinite(out.sidebarWidth) || out.sidebarWidth < 120 || out.sidebarWidth > 600) {
    out.sidebarWidth = PREF_DEFAULTS.sidebarWidth;
  }
  return out;
}

export function writePrefs(patch) {
  storageSet(PREFS_KEY, JSON.stringify({ ...(readJSON(PREFS_KEY) || {}), ...patch }));
}
