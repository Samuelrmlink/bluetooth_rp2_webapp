// Persistent Export Profiles for USB Meter:
//   1. Graph Export Profiles — persisted on board LFS2 at `cfg/usb_meter_export_profiles.json`
//      via `store.fsReadText` / `store.fsWriteBytes`, with browser `localStorage` fallback cache.
//   2. USB PD Export Profiles — persisted in browser `localStorage` under
//      `btgw.usb_meter.pdExportProfiles`, shared by both PdExportDialog and Graph PD interleave.

import { PD_COLUMNS } from './events-columns.js';
import { TIMESTAMP_FORMATS } from './log/export.js';

export const GRAPH_EXPORT_PROFILES_PATH = 'cfg/usb_meter_export_profiles.json';
export const GRAPH_EXPORT_STORAGE_KEY = 'btgw.usb_meter.graphExportProfiles';
export const PD_EXPORT_STORAGE_KEY = 'btgw.usb_meter.pdExportProfiles';

// Channel indices match `defaultChannels()` in `./protocol.js`:
//   0: vbus, 1: ibus, 2: dp, 3: dm, 4: cc1, 5: cc2, plus energy (Wh).
export const GRAPH_EXPORT_CHANNELS = Object.freeze([
  Object.freeze({ id: 'vbus',   label: 'VBUS',   unit: 'V',  chIdx: 0 }),
  Object.freeze({ id: 'ibus',   label: 'IBUS',   unit: 'A',  chIdx: 1 }),
  Object.freeze({ id: 'dp',     label: 'D+',     unit: 'V',  chIdx: 2 }),
  Object.freeze({ id: 'dm',     label: 'D−',     unit: 'V',  chIdx: 3 }),
  Object.freeze({ id: 'cc1',    label: 'CC1',    unit: 'V',  chIdx: 4 }),
  Object.freeze({ id: 'cc2',    label: 'CC2',    unit: 'V',  chIdx: 5 }),
  Object.freeze({ id: 'energy', label: 'Energy', unit: 'Wh', isEnergy: true }),
]);

const GRAPH_CH_IDS = GRAPH_EXPORT_CHANNELS.map((c) => c.id);
const GRAPH_CH_BY_ID = new Map(GRAPH_EXPORT_CHANNELS.map((c) => [c.id, c]));
const VALID_FORMATS = new Set(['csv', 'tsv', 'json']);
const VALID_TS_FORMATS = new Set(TIMESTAMP_FORMATS.map((f) => f.id));
const VALID_PD_SCOPES = new Set(['all', 'marked']);

function getStorage(storage) {
  if (storage && typeof storage.getItem === 'function' && typeof storage.setItem === 'function') {
    return storage;
  }
  try {
    if (typeof localStorage !== 'undefined') return localStorage;
  } catch {}
  return null;
}

function readStorageJson(storage, key) {
  const s = getStorage(storage);
  if (!s) return null;
  try {
    const raw = s.getItem(key);
    return raw ? JSON.parse(raw) : null;
  } catch {
    return null;
  }
}

function writeStorageJson(storage, key, value) {
  const s = getStorage(storage);
  if (!s) return false;
  try {
    s.setItem(key, JSON.stringify(value));
    return true;
  } catch {
    return false;
  }
}

function partitionOrderedKeys(rawActive, rawUnused, validIds, defaultActive) {
  const validSet = new Set(validIds);
  const seen = new Set();
  const active = [];
  const unused = [];

  if (Array.isArray(rawActive)) {
    for (const id of rawActive) {
      if (typeof id !== 'string' || !validSet.has(id) || seen.has(id)) continue;
      seen.add(id);
      active.push(id);
    }
  } else {
    for (const id of defaultActive) {
      if (!validSet.has(id) || seen.has(id)) continue;
      seen.add(id);
      active.push(id);
    }
  }

  if (Array.isArray(rawUnused)) {
    for (const id of rawUnused) {
      if (typeof id !== 'string' || !validSet.has(id) || seen.has(id)) continue;
      seen.add(id);
      unused.push(id);
    }
  }

  for (const id of validIds) {
    if (!seen.has(id)) {
      seen.add(id);
      unused.push(id);
    }
  }

  return [active, unused];
}

// --- Graph Export Profiles (LFS2 + localStorage cache) ----------------------

export function defaultGraphExportProfile() {
  return {
    format: 'csv',
    tsFormat: 'rel_s',
    interleavePd: false,
    exportChannels: [...GRAPH_CH_IDS],
    unusedChannels: [],
  };
}

export function normalizeGraphExportProfile(raw) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const format = VALID_FORMATS.has(r.format) ? r.format : 'csv';
  const tsFormat = VALID_TS_FORMATS.has(r.tsFormat) ? r.tsFormat : 'rel_s';
  const interleavePd = !!r.interleavePd;
  const [exportChannels, unusedChannels] = partitionOrderedKeys(
    r.exportChannels,
    r.unusedChannels,
    GRAPH_CH_IDS,
    GRAPH_CH_IDS,
  );
  return { format, tsFormat, interleavePd, exportChannels, unusedChannels };
}

export function normalizeGraphExportProfiles(raw) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const rawProfiles = r.profiles && typeof r.profiles === 'object' && !Array.isArray(r.profiles)
    ? r.profiles
    : {};
  const profiles = {};
  for (const [k, v] of Object.entries(rawProfiles)) {
    const name = String(k ?? '').trim();
    if (!name || !v || typeof v !== 'object') continue;
    profiles[name] = normalizeGraphExportProfile(v);
  }
  const names = Object.keys(profiles);
  if (names.length === 0) {
    profiles.Default = defaultGraphExportProfile();
  }
  const finalNames = Object.keys(profiles);
  let active = typeof r.active === 'string' && Object.prototype.hasOwnProperty.call(profiles, r.active)
    ? r.active
    : (Object.prototype.hasOwnProperty.call(profiles, 'Default') ? 'Default' : finalNames[0]);
  return { version: 1, active, profiles };
}

export async function loadGraphExportProfiles(store, storage = null) {
  if (store && typeof store.fsReadText === 'function') {
    try {
      const res = await store.fsReadText(GRAPH_EXPORT_PROFILES_PATH);
      if (res && res.ok && typeof res.text === 'string' && res.text.trim()) {
        const parsed = JSON.parse(res.text);
        const norm = normalizeGraphExportProfiles(parsed);
        writeStorageJson(storage, GRAPH_EXPORT_STORAGE_KEY, norm);
        return norm;
      }
    } catch {}
  }
  const cached = readStorageJson(storage, GRAPH_EXPORT_STORAGE_KEY);
  return normalizeGraphExportProfiles(cached);
}

export async function saveGraphExportProfiles(store, state, storage = null) {
  const norm = normalizeGraphExportProfiles(state);
  const cached = writeStorageJson(storage, GRAPH_EXPORT_STORAGE_KEY, norm);
  if (store && typeof store.fsWriteBytes === 'function') {
    try {
      const payload = JSON.stringify(norm, null, 2);
      const res = await store.fsWriteBytes(GRAPH_EXPORT_PROFILES_PATH, payload);
      if (res && res.ok) {
        return { ok: true, persistedToBoard: true, cached, state: norm };
      }
      return {
        ok: false,
        persistedToBoard: false,
        cached,
        state: norm,
        error: res?.error || 'board write failed',
      };
    } catch (err) {
      return {
        ok: false,
        persistedToBoard: false,
        cached,
        state: norm,
        error: err?.message || String(err),
      };
    }
  }
  return { ok: cached, persistedToBoard: false, cached, state: norm };
}

export function createGraphExportProfile(state, { name, cloneFrom = null } = {}) {
  const norm = normalizeGraphExportProfiles(state);
  const trimmed = String(name ?? '').trim();
  if (!trimmed) {
    return { ok: false, error: 'Profile name is required', state: norm };
  }
  const lower = trimmed.toLowerCase();
  for (const existing of Object.keys(norm.profiles)) {
    if (existing.toLowerCase() === lower) {
      return { ok: false, error: `Profile "${trimmed}" already exists`, state: norm };
    }
  }

  let source = null;
  if (typeof cloneFrom === 'string' && cloneFrom.trim()) {
    const cf = cloneFrom.trim();
    if (Object.prototype.hasOwnProperty.call(norm.profiles, cf)) {
      source = norm.profiles[cf];
    } else {
      const matchKey = Object.keys(norm.profiles).find((k) => k.toLowerCase() === cf.toLowerCase());
      if (matchKey) source = norm.profiles[matchKey];
    }
  }

  const nextProfile = source
    ? normalizeGraphExportProfile(source)
    : defaultGraphExportProfile();

  const nextState = {
    version: 1,
    active: trimmed,
    profiles: {
      ...norm.profiles,
      [trimmed]: nextProfile,
    },
  };
  return { ok: true, state: nextState, name: trimmed };
}

export function deleteGraphExportProfile(state, name) {
  const norm = normalizeGraphExportProfiles(state);
  if (!name || !Object.prototype.hasOwnProperty.call(norm.profiles, name)) {
    return { ok: false, error: 'Profile not found', state: norm };
  }
  const keys = Object.keys(norm.profiles);
  if (keys.length <= 1) {
    return { ok: false, error: 'Cannot delete the last remaining profile', state: norm };
  }
  const nextProfiles = { ...norm.profiles };
  delete nextProfiles[name];
  const remaining = Object.keys(nextProfiles);
  const nextActive = norm.active === name
    ? (Object.prototype.hasOwnProperty.call(nextProfiles, 'Default') ? 'Default' : remaining[0])
    : norm.active;
  return {
    ok: true,
    state: { version: 1, active: nextActive, profiles: nextProfiles },
  };
}

export function getActiveGraphExportProfile(state) {
  const norm = normalizeGraphExportProfiles(state);
  return norm.profiles[norm.active] || defaultGraphExportProfile();
}

export function resolveOrderedGraphChannels(profile, sessionChannels = null) {
  const norm = normalizeGraphExportProfile(profile);
  const sessList = Array.isArray(sessionChannels) ? sessionChannels : [];
  const out = [];
  for (const id of norm.exportChannels) {
    const def = GRAPH_CH_BY_ID.get(id);
    if (!def) continue;
    if (def.isEnergy) {
      out.push({ id: def.id, label: def.label, unit: def.unit, isEnergy: true });
      continue;
    }
    const foundIdx = sessList.findIndex((c) => c && c.id === id);
    const chIdx = foundIdx >= 0 ? foundIdx : def.chIdx;
    const unit = foundIdx >= 0 && sessList[foundIdx]?.unit !== undefined
      ? sessList[foundIdx].unit
      : def.unit;
    out.push({ id: def.id, label: def.label, unit, chIdx });
  }
  return out;
}

// --- USB PD Export Profiles (localStorage) ----------------------------------

function colsMeta(allCols) {
  const cols = Array.isArray(allCols) && allCols.length ? allCols : PD_COLUMNS;
  const keys = [];
  const defaultVis = [];
  const byKey = new Map();
  for (const c of cols) {
    if (!c || !c.key || byKey.has(c.key)) continue;
    byKey.set(c.key, c);
    keys.push(c.key);
    if (c.visible !== false) defaultVis.push(c.key);
  }
  return { cols, keys, defaultVis, byKey };
}

export function defaultPdExportProfile(allCols = PD_COLUMNS) {
  const { keys, defaultVis } = colsMeta(allCols);
  const visSet = new Set(defaultVis);
  return {
    format: 'csv',
    scope: 'all',
    exportFields: [...defaultVis],
    unusedFields: keys.filter((k) => !visSet.has(k)),
  };
}

export function normalizePdExportProfile(raw, allCols = PD_COLUMNS) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const { keys, defaultVis } = colsMeta(allCols);
  const format = VALID_FORMATS.has(r.format) ? r.format : 'csv';
  const scope = VALID_PD_SCOPES.has(r.scope) ? r.scope : 'all';
  const [exportFields, unusedFields] = partitionOrderedKeys(
    r.exportFields,
    r.unusedFields,
    keys,
    defaultVis,
  );
  return { format, scope, exportFields, unusedFields };
}

export function normalizePdExportProfiles(raw, allCols = PD_COLUMNS) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const rawProfiles = r.profiles && typeof r.profiles === 'object' && !Array.isArray(r.profiles)
    ? r.profiles
    : {};
  const profiles = {};
  for (const [k, v] of Object.entries(rawProfiles)) {
    const name = String(k ?? '').trim();
    if (!name || !v || typeof v !== 'object') continue;
    profiles[name] = normalizePdExportProfile(v, allCols);
  }
  if (Object.keys(profiles).length === 0) {
    profiles.Default = defaultPdExportProfile(allCols);
  }
  const finalNames = Object.keys(profiles);
  const active = typeof r.active === 'string' && Object.prototype.hasOwnProperty.call(profiles, r.active)
    ? r.active
    : (Object.prototype.hasOwnProperty.call(profiles, 'Default') ? 'Default' : finalNames[0]);
  return { version: 1, active, profiles };
}

export function loadPdExportProfiles(storage = null, allCols = PD_COLUMNS) {
  const raw = readStorageJson(storage, PD_EXPORT_STORAGE_KEY);
  return normalizePdExportProfiles(raw, allCols);
}

export function savePdExportProfiles(state, storage = null, allCols = PD_COLUMNS) {
  const norm = normalizePdExportProfiles(state, allCols);
  writeStorageJson(storage, PD_EXPORT_STORAGE_KEY, norm);
  return norm;
}

export function createPdExportProfile(state, { name, cloneFrom = null } = {}, allCols = PD_COLUMNS) {
  const norm = normalizePdExportProfiles(state, allCols);
  const trimmed = String(name ?? '').trim();
  if (!trimmed) {
    return { ok: false, error: 'Profile name is required', state: norm };
  }
  const lower = trimmed.toLowerCase();
  for (const existing of Object.keys(norm.profiles)) {
    if (existing.toLowerCase() === lower) {
      return { ok: false, error: `Profile "${trimmed}" already exists`, state: norm };
    }
  }

  let source = null;
  if (typeof cloneFrom === 'string' && cloneFrom.trim()) {
    const cf = cloneFrom.trim();
    if (Object.prototype.hasOwnProperty.call(norm.profiles, cf)) {
      source = norm.profiles[cf];
    } else {
      const matchKey = Object.keys(norm.profiles).find((k) => k.toLowerCase() === cf.toLowerCase());
      if (matchKey) source = norm.profiles[matchKey];
    }
  }

  const nextProfile = source
    ? normalizePdExportProfile(source, allCols)
    : defaultPdExportProfile(allCols);

  const nextState = {
    version: 1,
    active: trimmed,
    profiles: {
      ...norm.profiles,
      [trimmed]: nextProfile,
    },
  };
  return { ok: true, state: nextState, name: trimmed };
}

export function deletePdExportProfile(state, name, allCols = PD_COLUMNS) {
  const norm = normalizePdExportProfiles(state, allCols);
  if (!name || !Object.prototype.hasOwnProperty.call(norm.profiles, name)) {
    return { ok: false, error: 'Profile not found', state: norm };
  }
  if (Object.keys(norm.profiles).length <= 1) {
    return { ok: false, error: 'Cannot delete the last remaining profile', state: norm };
  }
  const nextProfiles = { ...norm.profiles };
  delete nextProfiles[name];
  const remaining = Object.keys(nextProfiles);
  const nextActive = norm.active === name
    ? (Object.prototype.hasOwnProperty.call(nextProfiles, 'Default') ? 'Default' : remaining[0])
    : norm.active;
  return {
    ok: true,
    state: { version: 1, active: nextActive, profiles: nextProfiles },
  };
}

export function getActivePdExportProfile(storageOrState = null, allCols = PD_COLUMNS) {
  const state = (storageOrState && typeof storageOrState === 'object' && storageOrState.profiles && typeof storageOrState.getItem !== 'function')
    ? normalizePdExportProfiles(storageOrState, allCols)
    : loadPdExportProfiles(storageOrState, allCols);
  return state.profiles[state.active] || defaultPdExportProfile(allCols);
}

export function resolvePdExportFields(profile, allCols = PD_COLUMNS) {
  const norm = normalizePdExportProfile(profile, allCols);
  const { byKey } = colsMeta(allCols);
  const out = [];
  for (const key of norm.exportFields) {
    const col = byKey.get(key);
    if (!col) continue;
    out.push({ key: col.key, label: col.label, on: true });
  }
  return out;
}
