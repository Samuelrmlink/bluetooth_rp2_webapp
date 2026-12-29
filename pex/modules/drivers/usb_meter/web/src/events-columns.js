// 16-column layout, sorting & filter rules for the shared USB-PD table.
// Reuses core gridmodel.js sorting rules so USB-PD follows the exact BTGW Data Grid standard.

import { nextSort, sortRows } from '../../../../../../web/js/controls/gridmodel.js';

const STORAGE = 'btgw.usbMeter.pdColumns';

export const PD_COLUMNS = [
  { key: 't',        label: 'Net time',   group: 'When',   type: 'num',  width: 96,  visible: true },
  { key: 'kind',     label: 'Event Type', group: 'Event',  type: 'text', width: 100, visible: true },
  { key: 'sop',      label: 'Frame Type', group: 'Event',  type: 'text', width: 104, visible: true },
  { key: 'message',  label: 'Message',    group: 'Header', type: 'text', width: 164, visible: true },
  { key: 'summary',  label: 'Summary',    group: 'Header', type: 'text', width: 280, visible: true },
  { key: 'len',      label: 'Len',        group: 'Event',  type: 'num',  width: 48,  visible: true },
  { key: 'rev',      label: 'Spec rev',   group: 'Header', type: 'text', width: 72,  visible: false },
  { key: 'msgid',    label: 'Message ID', group: 'Header', type: 'num',  width: 84,  visible: false },
  { key: 'prole',    label: 'Power role', group: 'Header', type: 'text', width: 96,  visible: false },
  { key: 'drole',    label: 'Data role',  group: 'Header', type: 'text', width: 84,  visible: false },
  { key: 'extended', label: 'Extended',   group: 'Header', type: 'text', width: 72,  visible: false },
  { key: 'ndo',      label: 'Objects',    group: 'Header', type: 'num',  width: 64,  visible: false },
  { key: 'sop_n',    label: 'SOP byte',   group: 'Event',  type: 'num',  width: 72,  visible: false },
  { key: 'dev_ms',   label: 'Meter Time', group: 'When',   type: 'num',  width: 96,  visible: false },
  { key: 't_us',     label: 't (µs)',     group: 'When',   type: 'num',  width: 132, visible: false },
  { key: 'data',     label: 'Data',       group: 'Raw',    type: 'text', width: 220, visible: false },
];

export const EMPTY_PD_FILTER = Object.freeze({
  only: false,
  msg: true,
  event: true,
  usb: true,
  sop: '',
  message: '',
  q: '',
});

export function rowMatches(row, filter) {
  if (!filter?.only) return true;
  if (!filter[row.kindClass]) return false;
  const sop = String(filter.sop || '').trim().toLowerCase();
  if (sop) {
    const name = String(row.cells.sop || '').toLowerCase();
    const num = String(row.cells.sop_n || '').toLowerCase();
    if (!name.includes(sop) && num !== sop && `0x${Number(row.cells.sop_n).toString(16)}` !== sop) return false;
  }
  const message = String(filter.message || '').trim().toLowerCase();
  if (message && !String(row.cells.message || '').toLowerCase().includes(message)) return false;
  const q = String(filter.q || '').trim().toLowerCase();
  if (q && !String(row.search || '').toLowerCase().includes(q)) return false;
  return true;
}

const BY_KEY = new Map(PD_COLUMNS.map((c) => [c.key, c]));

export function columnByKey(key) { return BY_KEY.get(key); }

export function defaultColumnState() {
  return {
    order: PD_COLUMNS.map((c) => c.key),
    hidden: PD_COLUMNS.filter((c) => !c.visible).map((c) => c.key),
    widths: {},
    sort: null,
  };
}

function known(keys) {
  const seen = new Set();
  const out = [];
  for (const key of keys || []) {
    if (!BY_KEY.has(key) || seen.has(key)) continue;
    seen.add(key);
    out.push(key);
  }
  for (const c of PD_COLUMNS) if (!seen.has(c.key)) out.push(c.key);
  return out;
}

export function clampWidth(px) {
  return Math.max(44, Math.min(640, Math.round(px)));
}

export function normalizeColumnState(raw) {
  const base = defaultColumnState();
  if (!raw || typeof raw !== 'object') return base;
  const hidden = new Set(Array.isArray(raw.hidden) ? raw.hidden.filter((k) => BY_KEY.has(k)) : base.hidden);
  if (hidden.size >= PD_COLUMNS.length) hidden.delete(PD_COLUMNS[0].key);
  const widths = {};
  if (raw.widths && typeof raw.widths === 'object') {
    for (const [k, v] of Object.entries(raw.widths)) {
      const n = Number(v);
      if (BY_KEY.has(k) && Number.isFinite(n)) widths[k] = clampWidth(n);
    }
  }
  let sort = null;
  if (raw.sort && typeof raw.sort === 'object' && BY_KEY.has(raw.sort.key) && (raw.sort.dir === 'asc' || raw.sort.dir === 'desc')) {
    sort = { key: raw.sort.key, dir: raw.sort.dir };
  }
  return { order: known(raw.order), hidden: [...hidden], widths, sort };
}

export function widthOf(state, key) {
  const c = BY_KEY.get(key);
  return state.widths[key] ?? c?.width ?? 80;
}

export function visibleColumnKeys(state) {
  const hidden = new Set(state.hidden);
  return known(state.order).filter((k) => !hidden.has(k));
}

export function moveVisibleColumn(state, key, delta) {
  const order = known(state.order);
  const visible = order.filter((k) => !state.hidden.includes(k));
  const from = visible.indexOf(key);
  const to = from + delta;
  if (from < 0 || to < 0 || to >= visible.length) return { ...state, order };
  const next = order.slice();
  const a = next.indexOf(visible[from]);
  const b = next.indexOf(visible[to]);
  [next[a], next[b]] = [next[b], next[a]];
  return { ...state, order: next };
}

export function placeColumn(state, key, beforeKey) {
  const order = known(state.order).filter((k) => k !== key);
  const at = beforeKey ? order.indexOf(beforeKey) : -1;
  if (at < 0) order.push(key);
  else order.splice(at, 0, key);
  return { ...state, order };
}

export function setHidden(state, key, hidden) {
  if (!BY_KEY.has(key)) return state;
  const next = new Set(state.hidden);
  if (hidden) next.add(key);
  else next.delete(key);
  if (next.size >= PD_COLUMNS.length) return state;
  return { ...state, hidden: [...next] };
}

export function setColumnWidth(state, key, px) {
  if (!BY_KEY.has(key)) return state;
  return { ...state, widths: { ...state.widths, [key]: clampWidth(px) } };
}

export function sortPdRows(rows, sort) {
  if (!sort || !sort.key || !BY_KEY.has(sort.key) || !Array.isArray(rows) || rows.length <= 1) return rows;
  const col = BY_KEY.get(sort.key);
  const type = col.type || 'text';
  const dir = sort.dir === 'desc' ? -1 : 1;
  const valOf = (r) => {
    if (sort.key === 't' && Number.isFinite(r.tUs)) return r.tUs;
    const raw = r.cells?.[sort.key];
    if (type === 'num') {
      if (raw === '' || raw == null) return null;
      const n = Number(raw);
      return Number.isFinite(n) ? n : null;
    }
    return raw == null ? '' : String(raw);
  };
  return sortRows(rows, { type, get: valOf }, dir);
}

function readStored() {
  try {
    if (typeof localStorage === 'undefined') return null;
    const raw = localStorage.getItem(STORAGE);
    return raw ? JSON.parse(raw) : null;
  } catch { return null; }
}

function writeStored(state) {
  try {
    if (typeof localStorage === 'undefined') return;
    localStorage.setItem(STORAGE, JSON.stringify(state));
  } catch {}
}

export function createColumnStore(initial) {
  const listeners = new Set();
  const store = {
    state: normalizeColumnState(initial ?? readStored()),
    subscribe(fn) { listeners.add(fn); return () => listeners.delete(fn); },
    commit(state) {
      store.state = normalizeColumnState(state);
      writeStored(store.state);
      for (const fn of listeners) fn();
    },
    reset() { store.commit(defaultColumnState()); },
    move(key, delta) { store.commit(moveVisibleColumn(store.state, key, delta)); },
    place(key, beforeKey) { store.commit(placeColumn(store.state, key, beforeKey)); },
    hide(key, hidden) { store.commit(setHidden(store.state, key, hidden)); },
    width(key, px) { store.commit(setColumnWidth(store.state, key, px)); },
    cycleSort(key) { if (BY_KEY.has(key)) store.commit({ ...store.state, sort: nextSort(store.state.sort, key) }); },
    setSort(key, dir) { store.commit({ ...store.state, sort: key && dir ? { key, dir } : null }); },
    visible() { return visibleColumnKeys(store.state).map((k) => BY_KEY.get(k)); },
  };
  return store;
}

export const pdColumns = createColumnStore();
