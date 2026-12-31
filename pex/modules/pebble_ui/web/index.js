// BTGW Pebble UI Manager, Visual JSON UI Builder & Live Watch Simulator PEX Window
// (`js/pexui/pebble_ui/index.js`).
//
// Registered by `pebble_ui.m33.pex` via:
//   pex_ui_register("pebble_ui", "Pebble UI", "js/pexui/pebble_ui/index.js")
//
// Zero external imports — consumes the boot-loaded BTGW UI Framework (`app.ui`)
// so it works identically over LAN WebSocket, WireGuard, Peer proxies, BLE NUS,
// Web Serial, and Hosted blob: loading.

export const MIN_SHELL_API = 1;
export const UI_VERSION = '1.1.0';
export const WIN_ID = 'pebble_ui';
export const LAYOUT_PATH = 'cfg/pui_layout.json';

export const PUI_TOPICS = Object.freeze([
  'pui.patch',
  'pui.tree',
  'pui.modal',
  'pui.toast',
  'pui.vibe',
  'pui.status',
]);

export const FACEPLATES = Object.freeze({
  emery:  Object.freeze({ id: 'emery',  name: 'Emery',  label: 'Emery 200×228 Color',  w: 200, h: 228, round: false, color: true }),
  gabbro: Object.freeze({ id: 'gabbro', name: 'Gabbro', label: 'Gabbro 260×260 Round', w: 260, h: 260, round: true,  color: true }),
  flint:  Object.freeze({ id: 'flint',  name: 'Flint',  label: 'Flint 144×168 B&W',    w: 144, h: 168, round: false, color: false }),
  basalt: Object.freeze({ id: 'basalt', name: 'Basalt', label: 'Basalt 144×168 Color', w: 144, h: 168, round: false, color: true }),
  chalk:  Object.freeze({ id: 'chalk',  name: 'Chalk',  label: 'Chalk 180×180 Round',  w: 180, h: 180, round: true,  color: true }),
});

export const DATA_SOURCE_PRESETS = Object.freeze([
  Object.freeze({
    topic: 'usb_meter.readout',
    label: 'USB Meter Readout',
    fields: Object.freeze([
      Object.freeze({ field: 'values[0]', label: 'VBUS Voltage', unit: 'V', scale: 1, offset: 0, min: 0, max: 28, digits: 2 }),
      Object.freeze({ field: 'values[1]', label: 'IBUS Current', unit: 'A', scale: 1, offset: 0, min: 0, max: 5, digits: 3 }),
      Object.freeze({ field: 'values[2]', label: 'CC1 Voltage', unit: 'V', scale: 1, offset: 0, min: 0, max: 5, digits: 2 }),
      Object.freeze({ field: 'values[3]', label: 'CC2 Voltage', unit: 'V', scale: 1, offset: 0, min: 0, max: 5, digits: 2 }),
      Object.freeze({ field: 'energy_nwh', label: 'Energy (Wh)', unit: 'Wh', scale: 1e-9, offset: 0, min: 0, max: 100, digits: 2 }),
    ]),
  }),
  Object.freeze({
    topic: 'profile.anker.telemetry',
    label: 'Anker SOLIX C1000 Telemetry',
    fields: Object.freeze([
      Object.freeze({ field: 'battery_pct', label: 'Battery SoC %', unit: '%', scale: 1, offset: 0, min: 0, max: 100, digits: 0 }),
      Object.freeze({ field: 'total_input_power_w', label: 'Total Input Power', unit: 'W', scale: 1, offset: 0, min: 0, max: 1800, digits: 0 }),
      Object.freeze({ field: 'total_output_power_w', label: 'Total Output Power', unit: 'W', scale: 1, offset: 0, min: 0, max: 1800, digits: 0 }),
      Object.freeze({ field: 'ac_input_power_w', label: 'AC Input Power', unit: 'W', scale: 1, offset: 0, min: 0, max: 1300, digits: 0 }),
      Object.freeze({ field: 'solar_input_power_w', label: 'Solar Input Power', unit: 'W', scale: 1, offset: 0, min: 0, max: 600, digits: 0 }),
      Object.freeze({ field: 'ac_output_power_w', label: 'AC Output Power', unit: 'W', scale: 1, offset: 0, min: 0, max: 1800, digits: 0 }),
      Object.freeze({ field: 'pd1_output_power_w', label: 'USB-C1 (PD1)', unit: 'W', scale: 1, offset: 0, min: 0, max: 100, digits: 0 }),
      Object.freeze({ field: 'pd2_output_power_w', label: 'USB-C2 (PD2)', unit: 'W', scale: 1, offset: 0, min: 0, max: 30, digits: 0 }),
      Object.freeze({ field: 'car1_output_power_w', label: 'DC / Car Output', unit: 'W', scale: 1, offset: 0, min: 0, max: 120, digits: 0 }),
      Object.freeze({ field: 'ac_charge_power_w', label: 'AC Charge Limit', unit: 'W', scale: 1, offset: 0, min: 100, max: 1300, digits: 0 }),
      Object.freeze({ field: 'bms_temp_major_c', label: 'Battery Temp', unit: '°C', scale: 1, offset: 0, min: -20, max: 70, digits: 0 }),
      Object.freeze({ field: 'remaining_time_h', label: 'Remaining Time', unit: 'h', scale: 1, offset: 0, min: 0, max: 99, digits: 1 }),
    ]),
  }),
  Object.freeze({
    topic: 'profile.pinecil.telemetry',
    label: 'Pinecil Soldering Iron',
    fields: Object.freeze([
      Object.freeze({ field: 'temp_c', label: 'Tip Temp', unit: '°C', scale: 1, offset: 0, min: 0, max: 450, digits: 0 }),
      Object.freeze({ field: 'setpoint_c', label: 'Setpoint Temp', unit: '°C', scale: 1, offset: 0, min: 0, max: 450, digits: 0 }),
    ]),
  }),
  Object.freeze({
    topic: 'tel.sample',
    label: 'Gateway System Telemetry',
    fields: Object.freeze([
      Object.freeze({ field: 'heap_free', label: 'Free Heap (KB)', unit: 'KB', scale: 1 / 1024, offset: 0, min: 0, max: 512, digits: 1 }),
      Object.freeze({ field: 'rssi', label: 'Radio RSSI', unit: 'dBm', scale: 1, offset: 0, min: -100, max: -20, digits: 0 }),
    ]),
  }),
]);

export const ELEMENT_TYPES = Object.freeze([
  'header', 'text', 'bar', 'card', 'graph', 'kv', 'divider', 'footer', 'alert', 'row',
]);

const STYLE_ID = 'btgw-pebble-ui-style';
const PREF_KEY = 'btgw.pebble_ui.v1';
const MAX_YLINES = 8;
const MAX_SERIES = 5;
const MAX_GRAPH_PTS = 96;
const FS_CHUNK_RAW = 512;

const escHtml = (s) => String(s ?? '')
  .replace(/&/g, '&amp;')
  .replace(/</g, '&lt;')
  .replace(/>/g, '&gt;')
  .replace(/"/g, '&quot;');

const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
const hex2 = (n) => clamp(Math.round(n), 0, 255).toString(16).padStart(2, '0');

function fnv1a32(str) {
  let h = 0x811c9dc5;
  const s = String(str ?? '');
  for (let i = 0; i < s.length; i++) {
    h ^= s.charCodeAt(i) & 0xff;
    h = Math.imul(h, 0x01000193) >>> 0;
  }
  return h >>> 0;
}

function b64EncodeBytes(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (typeof Buffer !== 'undefined') return Buffer.from(u8).toString('base64');
  let bin = '';
  for (let i = 0; i < u8.length; i++) bin += String.fromCharCode(u8[i]);
  return btoa(bin);
}

function b64DecodeBytes(b64) {
  if (!b64 || typeof b64 !== 'string') return new Uint8Array(0);
  if (typeof Buffer !== 'undefined') return new Uint8Array(Buffer.from(b64, 'base64'));
  if (typeof atob === 'function') {
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  return new Uint8Array(0);
}

/* ---- 1. Accurate 64-color GColor8 -> CSS & Monochrome Mapper -------------- */

export function gcolor8ToCss(c, color = true) {
  if (c == null || c === '') return color ? '#ffffff' : '#ffffff';
  if (typeof c === 'string') {
    const s = c.trim();
    if (s.startsWith('#') && (s.length === 7 || s.length === 4)) {
      if (color) return s.toLowerCase();
      const full = s.length === 4
        ? `#${s[1]}${s[1]}${s[2]}${s[2]}${s[3]}${s[3]}`
        : s;
      const r = parseInt(full.slice(1, 3), 16) || 0;
      const g = parseInt(full.slice(3, 5), 16) || 0;
      const b = parseInt(full.slice(5, 7), 16) || 0;
      const lum = 0.299 * r + 0.587 * g + 0.114 * b;
      return lum >= 128 ? '#ffffff' : '#000000';
    }
    if (s.startsWith('rgb')) return s;
    const parsed = Number(s);
    if (!Number.isFinite(parsed)) return '#ffffff';
    c = parsed;
  }
  const n = Number(c) & 0xff;
  const r = ((n >> 4) & 3) * 85;
  const g = ((n >> 2) & 3) * 85;
  const b = (n & 3) * 85;
  if (!color) {
    const lum = 0.299 * r + 0.587 * g + 0.114 * b;
    return lum >= 128 ? '#ffffff' : '#000000';
  }
  return `#${hex2(r)}${hex2(g)}${hex2(b)}`;
}

/* ---- 2. Built-in 24x24 Pebble Icons (IDs 1..31) --------------------------- */

function mkIcon(id, name, draw) {
  return Object.freeze({ id, name, w: 24, h: 24, draw });
}

function strokeBox(ctx, x, y, w, h) {
  ctx.strokeRect(Math.round(x) + 0.5, Math.round(y) + 0.5, Math.round(w) - 1, Math.round(h) - 1);
}

const ICON_LIST = [
  mkIcon(1, 'home', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(x + 3, y + 11); ctx.lineTo(x + 12, y + 3); ctx.lineTo(x + 21, y + 11); ctx.stroke();
    strokeBox(ctx, x + 6, y + 11, 12, 10);
    ctx.fillRect(x + 10, y + 15, 4, 5);
  }),
  mkIcon(2, 'battery', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    strokeBox(ctx, x + 2, y + 6, 17, 12);
    ctx.fillRect(x + 19, y + 9, 3, 6);
    ctx.fillRect(x + 5, y + 9, 10, 6);
  }),
  mkIcon(3, 'bolt', (ctx, x, y, fg) => {
    ctx.fillStyle = fg;
    ctx.beginPath();
    ctx.moveTo(x + 13, y + 2); ctx.lineTo(x + 5, y + 13); ctx.lineTo(x + 11, y + 13);
    ctx.lineTo(x + 9, y + 22); ctx.lineTo(x + 19, y + 10); ctx.lineTo(x + 13, y + 10);
    ctx.closePath(); ctx.fill();
  }),
  mkIcon(4, 'plug', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.fillRect(x + 7, y + 3, 2, 5); ctx.fillRect(x + 15, y + 3, 2, 5);
    strokeBox(ctx, x + 5, y + 8, 14, 7);
    ctx.fillRect(x + 11, y + 15, 2, 6);
  }),
  mkIcon(5, 'usb', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(x + 12, y + 4); ctx.lineTo(x + 12, y + 20); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 12, y + 14); ctx.lineTo(x + 6, y + 10); ctx.lineTo(x + 6, y + 7); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 12, y + 12); ctx.lineTo(x + 18, y + 9); ctx.lineTo(x + 18, y + 6); ctx.stroke();
    ctx.fillRect(x + 10, y + 2, 4, 4); ctx.fillRect(x + 10, y + 18, 4, 4);
    ctx.fillRect(x + 4, y + 5, 4, 3); ctx.fillRect(x + 16, y + 4, 4, 3);
  }),
  mkIcon(6, 'bluetooth', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(x + 7, y + 7); ctx.lineTo(x + 17, y + 16); ctx.lineTo(x + 12, y + 21);
    ctx.lineTo(x + 12, y + 3); ctx.lineTo(x + 17, y + 8); ctx.lineTo(x + 7, y + 17);
    ctx.stroke();
  }),
  mkIcon(7, 'wifi', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    for (const r of [10, 6]) {
      ctx.beginPath(); ctx.arc(x + 12, y + 18, r, Math.PI * 1.22, Math.PI * 1.78); ctx.stroke();
    }
    ctx.fillRect(x + 10, y + 17, 4, 4);
  }),
  mkIcon(8, 'thermometer', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    strokeBox(ctx, x + 9, y + 3, 6, 12);
    ctx.beginPath(); ctx.arc(x + 12, y + 17, 4, 0, Math.PI * 2); ctx.fill();
    ctx.fillRect(x + 11, y + 8, 2, 7);
  }),
  mkIcon(9, 'graph', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(x + 3, y + 4); ctx.lineTo(x + 3, y + 20); ctx.lineTo(x + 21, y + 20); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 5, y + 16); ctx.lineTo(x + 10, y + 10); ctx.lineTo(x + 14, y + 13); ctx.lineTo(x + 20, y + 5); ctx.stroke();
  }),
  mkIcon(10, 'gauge', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 14, 9, Math.PI, 0); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 12, y + 14); ctx.lineTo(x + 17, y + 8); ctx.stroke();
    ctx.fillRect(x + 10, y + 13, 4, 4);
  }),
  mkIcon(11, 'sun', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 12, 4, 0, Math.PI * 2); ctx.fill();
    for (let i = 0; i < 8; i++) {
      const a = (i * Math.PI) / 4;
      ctx.beginPath();
      ctx.moveTo(x + 12 + Math.cos(a) * 6, y + 12 + Math.sin(a) * 6);
      ctx.lineTo(x + 12 + Math.cos(a) * 10, y + 12 + Math.sin(a) * 10);
      ctx.stroke();
    }
  }),
  mkIcon(12, 'cloud', (ctx, x, y, fg) => {
    ctx.fillStyle = fg;
    ctx.beginPath();
    ctx.arc(x + 9, y + 13, 5, 0, Math.PI * 2);
    ctx.arc(x + 15, y + 12, 6, 0, Math.PI * 2);
    ctx.fill();
    ctx.fillRect(x + 6, y + 13, 13, 5);
  }),
  mkIcon(13, 'rain', (ctx, x, y, fg) => {
    ctx.fillStyle = fg; ctx.strokeStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(x + 9, y + 9, 4, 0, Math.PI * 2);
    ctx.arc(x + 15, y + 8, 5, 0, Math.PI * 2);
    ctx.fill();
    ctx.fillRect(x + 6, y + 9, 12, 4);
    for (const dx of [7, 12, 17]) {
      ctx.beginPath(); ctx.moveTo(x + dx, y + 15); ctx.lineTo(x + dx - 2, y + 21); ctx.stroke();
    }
  }),
  mkIcon(14, 'bell', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 11, 6, Math.PI, 0); ctx.lineTo(x + 19, y + 17); ctx.lineTo(x + 5, y + 17); ctx.closePath(); ctx.stroke();
    ctx.fillRect(x + 10, y + 18, 4, 3);
  }),
  mkIcon(15, 'warning', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(x + 12, y + 3); ctx.lineTo(x + 21, y + 20); ctx.lineTo(x + 3, y + 20); ctx.closePath(); ctx.stroke();
    ctx.fillRect(x + 11, y + 9, 2, 6); ctx.fillRect(x + 11, y + 16, 2, 2);
  }),
  mkIcon(16, 'gear', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 12, 5, 0, Math.PI * 2); ctx.stroke();
    for (let i = 0; i < 6; i++) {
      const a = (i * Math.PI) / 3;
      ctx.fillRect(x + 11 + Math.round(Math.cos(a) * 8), y + 11 + Math.round(Math.sin(a) * 8), 3, 3);
    }
  }),
  mkIcon(17, 'chip', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    strokeBox(ctx, x + 6, y + 6, 12, 12);
    for (const d of [8, 12, 16]) {
      ctx.fillRect(x + d - 1, y + 2, 2, 4); ctx.fillRect(x + d - 1, y + 18, 2, 4);
      ctx.fillRect(x + 2, y + d - 1, 4, 2); ctx.fillRect(x + 18, y + d - 1, 4, 2);
    }
  }),
  mkIcon(18, 'terminal', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    strokeBox(ctx, x + 2, y + 4, 20, 16);
    ctx.beginPath(); ctx.moveTo(x + 6, y + 9); ctx.lineTo(x + 10, y + 12); ctx.lineTo(x + 6, y + 15); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 12, y + 15); ctx.lineTo(x + 18, y + 15); ctx.stroke();
  }),
  mkIcon(19, 'folder', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(x + 3, y + 6); ctx.lineTo(x + 10, y + 6); ctx.lineTo(x + 12, y + 9);
    ctx.lineTo(x + 21, y + 9); ctx.lineTo(x + 21, y + 19); ctx.lineTo(x + 3, y + 19);
    ctx.closePath(); ctx.stroke();
  }),
  mkIcon(20, 'led', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 10, 6, 0, Math.PI * 2); ctx.stroke();
    ctx.fillRect(x + 9, y + 16, 6, 3); ctx.fillRect(x + 10, y + 20, 4, 2);
  }),
  mkIcon(21, 'lock', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 9, 4, Math.PI, 0); ctx.stroke();
    strokeBox(ctx, x + 5, y + 10, 14, 11);
    ctx.fillRect(x + 11, y + 14, 2, 4);
  }),
  mkIcon(22, 'clock', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x + 12, y + 12, 9, 0, Math.PI * 2); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x + 12, y + 6); ctx.lineTo(x + 12, y + 12); ctx.lineTo(x + 17, y + 14); ctx.stroke();
  }),
  mkIcon(23, 'play', (ctx, x, y, fg) => {
    ctx.fillStyle = fg;
    ctx.beginPath(); ctx.moveTo(x + 7, y + 4); ctx.lineTo(x + 19, y + 12); ctx.lineTo(x + 7, y + 20); ctx.closePath(); ctx.fill();
  }),
  mkIcon(24, 'pause', (ctx, x, y, fg) => {
    ctx.fillStyle = fg;
    ctx.fillRect(x + 6, y + 5, 4, 14); ctx.fillRect(x + 14, y + 5, 4, 14);
  }),
  mkIcon(25, 'stop', (ctx, x, y, fg) => {
    ctx.fillStyle = fg;
    ctx.fillRect(x + 5, y + 5, 14, 14);
  }),
  mkIcon(26, 'check', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2.5;
    ctx.beginPath(); ctx.moveTo(x + 4, y + 13); ctx.lineTo(x + 10, y + 18); ctx.lineTo(x + 20, y + 6); ctx.stroke();
  }),
  mkIcon(27, 'cross', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2.5;
    ctx.beginPath(); ctx.moveTo(x + 5, y + 5); ctx.lineTo(x + 19, y + 19); ctx.moveTo(x + 19, y + 5); ctx.lineTo(x + 5, y + 19); ctx.stroke();
  }),
  mkIcon(28, 'slider', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    for (const [ry, kx] of [[7, 9], [12, 16], [17, 11]]) {
      ctx.beginPath(); ctx.moveTo(x + 3, y + ry); ctx.lineTo(x + 21, y + ry); ctx.stroke();
      ctx.fillRect(x + kx - 2, y + ry - 2, 4, 4);
    }
  }),
  mkIcon(29, 'network', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.moveTo(x + 12, y + 6); ctx.lineTo(x + 6, y + 18); ctx.moveTo(x + 12, y + 6); ctx.lineTo(x + 18, y + 18); ctx.moveTo(x + 6, y + 18); ctx.lineTo(x + 18, y + 18); ctx.stroke();
    ctx.fillRect(x + 10, y + 4, 4, 4); ctx.fillRect(x + 4, y + 16, 4, 4); ctx.fillRect(x + 16, y + 16, 4, 4);
  }),
  mkIcon(30, 'watch', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.fillStyle = fg; ctx.lineWidth = 2;
    ctx.fillRect(x + 9, y + 2, 6, 4); ctx.fillRect(x + 9, y + 18, 6, 4);
    strokeBox(ctx, x + 6, y + 6, 12, 12);
    ctx.fillRect(x + 11, y + 9, 2, 4); ctx.fillRect(x + 11, y + 12, 4, 2);
  }),
  mkIcon(31, 'widget', (ctx, x, y, fg) => {
    ctx.strokeStyle = fg; ctx.lineWidth = 2;
    strokeBox(ctx, x + 3, y + 3, 8, 8);
    strokeBox(ctx, x + 13, y + 3, 8, 8);
    strokeBox(ctx, x + 3, y + 13, 18, 8);
  }),
];

export const BUILTIN_ICONS = Object.freeze(
  Object.fromEntries(ICON_LIST.map((ic) => [ic.id, ic])),
);

/* ---- 3. 24x24 1-Bit Custom Icon Decoder & Renderer ------------------------ */

export function decodeIcon1Bit(b64, w = 24, h = 24) {
  if (!b64 || typeof b64 !== 'string') return new Uint8Array(Math.ceil(w / 8) * h);
  return b64DecodeBytes(b64);
}

export function drawIcon(ctx, iconId, x, y, fg, iconCache = null) {
  const id = Number(iconId) || 0;
  if (id <= 0) return false;
  if (id >= 1 && id <= 31 && BUILTIN_ICONS[id]) {
    ctx.save();
    BUILTIN_ICONS[id].draw(ctx, Math.round(x), Math.round(y), fg);
    ctx.restore();
    return true;
  }
  const entry = (typeof iconCache?.getIcon === 'function' ? iconCache.getIcon(id) : null)
    || iconCache?.icons?.get?.(id)
    || iconCache?.get?.(id)
    || iconCache?.get?.(String(id))
    || null;
  if (!entry) return false;
  const w = Number(entry.w) || 24;
  const h = Number(entry.h_px || entry.h) || 24;
  const bytes = entry.bytes || decodeIcon1Bit(entry.d, w, h);
  const stride = Math.ceil(w / 8);
  ctx.save();
  ctx.fillStyle = fg;
  const ox = Math.round(x);
  const oy = Math.round(y);
  for (let py = 0; py < h; py++) {
    const rowOff = py * stride;
    for (let px = 0; px < w; px++) {
      const byte = bytes[rowOff + (px >> 3)] || 0;
      if (byte & (0x80 >> (px & 7))) {
        ctx.fillRect(ox + px, oy + py, 1, 1);
      }
    }
  }
  ctx.restore();
  return true;
}

/* ---- 4. JSON Layout Compiler & Live Data-Source Binding Engine ------------ */

function parsePathSegments(fieldPath) {
  const s = String(fieldPath || '').trim();
  if (!s) return [];
  const segs = [];
  const re = /[^.[\]]+|\[(\d+)\]/g;
  let m;
  while ((m = re.exec(s)) !== null) {
    if (m[1] !== undefined) segs.push(Number(m[1]));
    else segs.push(m[0]);
  }
  return segs;
}

export function extractBoundValue(payload, bind = {}) {
  if (!payload || typeof payload !== 'object' || !bind || !bind.field) {
    return { found: false, raw: undefined, scaled: null, pct: null, graphY: null, text: '' };
  }
  const segs = parsePathSegments(bind.field);
  if (!segs.length) {
    return { found: false, raw: undefined, scaled: null, pct: null, graphY: null, text: '' };
  }
  let cur = payload;
  for (const seg of segs) {
    if (cur == null || typeof cur !== 'object') {
      return { found: false, raw: undefined, scaled: null, pct: null, graphY: null, text: '' };
    }
    cur = cur[seg];
  }
  if (cur === undefined || cur === null) {
    return { found: false, raw: cur, scaled: null, pct: null, graphY: null, text: '' };
  }

  const unit = bind.unit ? String(bind.unit) : '';
  if (typeof cur === 'number' || (typeof cur === 'string' && cur.trim() !== '' && Number.isFinite(Number(cur)))) {
    const num = Number(cur);
    const scale = bind.scale != null && Number.isFinite(Number(bind.scale)) ? Number(bind.scale) : 1;
    const offset = bind.offset != null && Number.isFinite(Number(bind.offset)) ? Number(bind.offset) : 0;
    const scaled = num * scale + offset;
    const hasRange = bind.min != null && bind.max != null && Number(bind.max) > Number(bind.min);
    const pct = hasRange
      ? clamp(((scaled - Number(bind.min)) / (Number(bind.max) - Number(bind.min))) * 100, 0, 100)
      : clamp(scaled, 0, 100);
    const graphY = clamp(Math.round((pct / 100) * 254), 0, 254);

    let numStr;
    if (bind.digits != null && Number.isFinite(Number(bind.digits))) {
      numStr = scaled.toFixed(clamp(Math.round(Number(bind.digits)), 0, 4));
    } else {
      numStr = Number.isInteger(scaled) ? String(scaled) : String(Number(scaled.toFixed(2)));
    }
    const text = unit ? (unit === '%' || unit.startsWith('°') ? `${numStr}${unit}` : `${numStr} ${unit}`) : numStr;
    return { found: true, raw: cur, scaled, pct, graphY, text };
  }

  const text = unit ? `${String(cur)} ${unit}` : String(cur);
  return { found: true, raw: cur, scaled: null, pct: null, graphY: null, text };
}

function normalizeBind(b) {
  if (!b || typeof b !== 'object' || !b.topic || !b.field) return null;
  const out = {
    topic: String(b.topic).trim(),
    field: String(b.field).trim(),
    scale: b.scale != null && b.scale !== '' ? Number(b.scale) : 1,
    offset: b.offset != null && b.offset !== '' ? Number(b.offset) : 0,
  };
  if (b.unit) out.unit = String(b.unit);
  if (b.min != null && b.min !== '') out.min = Number(b.min);
  if (b.max != null && b.max !== '') out.max = Number(b.max);
  if (b.digits != null && b.digits !== '') out.digits = Number(b.digits);
  return out;
}

function compileElement(raw, path, bindings) {
  if (!raw || typeof raw !== 'object') return null;
  const type = String(raw.type || 'text');
  const id = String(raw.id || `${type}_${bindings.length}`);
  const bind = normalizeBind(raw.bind);
  if (bind && type !== 'graph') {
    bindings.push({ path, elemId: id, elemType: type, bind });
  }

  if (type === 'header') {
    return {
      type: 'header',
      id,
      t: String(raw.title ?? raw.t ?? ''),
      bg: Number(raw.bg ?? 0xc3),
      c: Number(raw.c ?? 0xff),
    };
  }
  if (type === 'text') {
    const out = { type: 'text', id, t: String(raw.text ?? raw.t ?? ''), c: Number(raw.c ?? 0xff) };
    if (raw.sz) out.sz = String(raw.sz);
    if (raw.bold) out.bold = 1;
    if (raw.align) out.align = String(raw.align);
    return out;
  }
  if (type === 'bar') {
    const out = {
      type: 'bar',
      id,
      lbl: String(raw.label ?? raw.lbl ?? ''),
      pct: clamp(Number(raw.pct ?? 0), 0, 100),
      c: Number(raw.c ?? 0xcc),
    };
    if (raw.radial) out.radial = 1;
    if (raw.warn_lo != null && raw.warn_lo !== '') out.warn_lo = Number(raw.warn_lo);
    if (raw.warn_hi != null && raw.warn_hi !== '') out.warn_hi = Number(raw.warn_hi);
    if (raw.h) out.h = Number(raw.h);
    return out;
  }
  if (type === 'card') {
    const out = {
      type: 'card',
      id,
      lbl: String(raw.label ?? raw.lbl ?? ''),
      v: String(raw.value ?? raw.v ?? '—'),
      c: Number(raw.c ?? 0xcf),
    };
    if (Number(raw.cols) === 2 || raw.half) out.cols = 2;
    return out;
  }
  if (type === 'kv') {
    return {
      type: 'kv',
      id,
      k: String(raw.key ?? raw.k ?? raw.label ?? ''),
      v: String(raw.value ?? raw.v ?? ''),
    };
  }
  if (type === 'divider') {
    const out = { type: 'divider', id };
    if (Array.isArray(raw.d) && raw.d.length >= 2) out.d = [Number(raw.d[0]) || 1, Number(raw.d[1]) || 1];
    return out;
  }
  if (type === 'footer') {
    return { type: 'footer', id, t: String(raw.text ?? raw.t ?? '') };
  }
  if (type === 'alert') {
    return {
      type: 'alert',
      id,
      vis: raw.vis ? 1 : 0,
      t: String(raw.text ?? raw.t ?? 'ALERT'),
      bg: Number(raw.bg ?? 0xf0),
      c: Number(raw.c ?? 0xff),
    };
  }
  if (type === 'graph') {
    const series = (Array.isArray(raw.series) ? raw.series : []).slice(0, MAX_SERIES).map((s, si) => {
      const sb = normalizeBind(s?.bind);
      if (sb) bindings.push({ path, elemId: id, elemType: 'graph', seriesIdx: si, bind: sb });
      const cs = {
        st: Number(s?.st ?? 1),
        fill: Number(s?.fill ?? 0),
        c: Number(s?.c ?? 0xcf),
        pts: Array.isArray(s?.pts) ? s.pts.map((n) => clamp(Math.round(Number(n) || 0), 0, 254)) : [],
      };
      if (Array.isArray(s?.d) && s.d.length >= 2) cs.d = [Math.max(1, Number(s.d[0]) || 1), Math.max(1, Number(s.d[1]) || 1)];
      if (s?.ax != null) cs.ax = Number(s.ax);
      return cs;
    });
    const yLines = (Array.isArray(raw.y_lines) ? raw.y_lines : []).slice(0, MAX_YLINES).map((yl, yi) => {
      const cy = {
        id: String(yl?.id || `y${yi}`),
        y: clamp(Math.round(Number(yl?.y ?? 128)), 0, 254),
        st: Number(yl?.st ?? 3),
        c: Number(yl?.c ?? 0xf0),
      };
      if (Array.isArray(yl?.d) && yl.d.length >= 2) cy.d = [Math.max(1, Number(yl.d[0]) || 1), Math.max(1, Number(yl.d[1]) || 1)];
      if (yl?.lbl) cy.lbl = String(yl.lbl);
      if (yl?.ax != null) cy.ax = Number(yl.ax);
      return cy;
    });
    const out = {
      type: 'graph',
      id,
      title: raw.title ? String(raw.title) : '',
      min: Number(raw.min ?? 0),
      max: Number(raw.max ?? 254),
      series,
      y_lines: yLines,
    };
    if (raw.box && typeof raw.box === 'object') {
      if (raw.box.x != null && raw.box.w != null && raw.box.h != null) {
        out.box = {
          x: clamp(Number(raw.box.x), 0, 1000),
          y: clamp(Number(raw.box.y ?? 0), 0, 1000),
          w: clamp(Number(raw.box.w), 50, 1000),
          h: clamp(Number(raw.box.h), 50, 1000),
        };
      } else if (raw.box.h_pct != null) {
        out.box = { h_pct: clamp(Number(raw.box.h_pct), 25, 100) };
      }
    }
    if (Array.isArray(raw.bands)) {
      out.bands = raw.bands.filter((b) => Array.isArray(b) && b.length >= 2).map((b) => [
        clamp(Number(b[0]), 0, 100),
        clamp(Number(b[1]), 0, 100),
        Number(b[2] ?? 2),
        Number(b[3] ?? 0xd5),
      ]);
    }
    return out;
  }
  return null;
}

export function compileLayoutToPui(layoutJson) {
  const src = layoutJson && typeof layoutJson === 'object' ? layoutJson : {};
  const allTopics = new Set();
  const screens = [];
  const widgets = [];

  for (const rawScr of Array.isArray(src.screens) ? src.screens : []) {
    if (!rawScr || typeof rawScr !== 'object') continue;
    const path = String(rawScr.path || '/custom');
    const kind = rawScr.kind === 'menu' ? 'menu' : 'screen';
    const bindings = [];
    let schema;
    if (kind === 'menu') {
      const rows = (Array.isArray(rawScr.rows) ? rawScr.rows : (Array.isArray(rawScr.elements) ? rawScr.elements : [])).map((r, idx) => {
        const rid = String(r?.id || `r${idx}`);
        const rb = normalizeBind(r?.bind);
        if (rb) bindings.push({ path, elemId: rid, elemType: 'row', bind: rb });
        const row = {
          id: rid,
          title: String(r?.title ?? r?.label ?? `Row ${idx + 1}`),
        };
        if (r?.sub) row.sub = String(r.sub);
        if (Number(r?.icon) > 0) row.icon = Number(r.icon);
        if (r?.badge) row.badge = String(r.badge);
        if (r?.badge_col != null) row.badge_col = Number(r.badge_col);
        if (r?.target || r?.path) row.target = String(r.target || r.path);
        return row;
      });
      schema = {
        kind: 'menu',
        title: String(rawScr.title || path),
        bg: Number(rawScr.bg ?? 0xc0),
        fg: Number(rawScr.fg ?? 0xff),
        rows,
      };
    } else {
      const rawEls = Array.isArray(rawScr.elements) ? rawScr.elements : (Array.isArray(rawScr.items) ? rawScr.items : []);
      const items = rawEls.map((el) => compileElement(el, path, bindings)).filter(Boolean);
      schema = {
        kind: 'screen',
        title: String(rawScr.title || path),
        bg: Number(rawScr.bg ?? 0xc0),
        fg: Number(rawScr.fg ?? 0xff),
        items,
      };
    }
    for (const b of bindings) allTopics.add(b.bind.topic);
    const hash = fnv1a32(JSON.stringify(schema));
    screens.push({ path, hash, schema, vals: {}, bindings });
  }

  for (const rawW of Array.isArray(src.widgets) ? src.widgets : []) {
    if (!rawW || typeof rawW !== 'object') continue;
    const mod = String(rawW.mod || 'custom');
    const wid = String(rawW.wid || 'w0');
    const target = String(rawW.target || `/${mod}`);
    const wPath = `w/${mod}/${wid}`;
    const bindings = [];
    const rawEls = Array.isArray(rawW.elements) ? rawW.elements : (Array.isArray(rawW.items) ? rawW.items : []);
    const items = rawEls.map((el) => compileElement(el, wPath, bindings)).filter(Boolean);
    for (const b of bindings) allTopics.add(b.bind.topic);
    const schema = {
      title: String(rawW.title || wid),
      size: String(rawW.size || 'compact'),
      icon: Number(rawW.icon || 0),
      items,
    };
    const hash = fnv1a32(JSON.stringify(schema));
    widgets.push({
      mod,
      wid,
      title: schema.title,
      size: schema.size,
      icon: schema.icon,
      target,
      hash,
      schema,
      vals: {},
      bindings,
    });
  }

  const deck = Array.isArray(src.deck)
    ? src.deck.filter((d) => Array.isArray(d) && d.length >= 2).map(([m, w]) => [String(m), String(w)])
    : widgets.map((w) => [w.mod, w.wid]);

  return {
    version: Number(src.version || 1),
    screens,
    widgets,
    deck,
    topics: [...allTopics].sort(),
  };
}

function makeDefaultLayout() {
  return {
    version: 1,
    name: 'BTGW Pebble Layout',
    deck: [['custom', 'power_bar']],
    screens: [
      {
        path: '/demo',
        kind: 'screen',
        title: 'Power & Weather Demo',
        bg: 0xc0,
        fg: 0xff,
        elements: [
          { id: 'hdr', type: 'header', title: 'BTGW Telemetry', bg: 0xc3, c: 0xff },
          {
            id: 'soc', type: 'bar', label: 'Battery', pct: 82, warn_lo: 20, c: 0xcc, radial: true,
            bind: { topic: 'profile.anker.telemetry', field: 'battery_pct', scale: 1, offset: 0, unit: '%', min: 0, max: 100, digits: 0 },
          },
          {
            id: 'c_out', type: 'card', label: 'Output', value: '48.2W', c: 0xcf, cols: 2,
            bind: { topic: 'profile.anker.telemetry', field: 'total_output_w', scale: 1, offset: 0, unit: 'W', digits: 1 },
          },
          {
            id: 'c_in', type: 'card', label: 'VBUS', value: '20.0V', c: 0xf8, cols: 2,
            bind: { topic: 'usb_meter.readout', field: 'values[0]', scale: 1, offset: 0, unit: 'V', digits: 2 },
          },
          { id: 'al_warn', type: 'alert', vis: 0, text: 'HIGH LOAD', bg: 0xf0, c: 0xff },
          {
            id: 'g_main',
            type: 'graph',
            title: 'Load (W) & Precip',
            box: { h_pct: 48 },
            min: 0,
            max: 254,
            bands: [[20, 45, 2, 0xc3], [70, 90, 3, 0xd5]],
            series: [
              { st: 7, fill: 5, c: 0xc3, pts: [40, 65, 55, 80, 120, 95, 70, 85, 110, 130, 105, 90] },
              {
                st: 2, fill: 1, c: 0xcf, pts: [90, 105, 118, 132, 148, 140, 126, 138, 152, 166, 158, 170],
                bind: { topic: 'profile.anker.telemetry', field: 'total_output_w', scale: 1, offset: 0, min: 0, max: 300 },
              },
              { st: 3, d: [4, 2], c: 0xf8, pts: [60, 64, 72, 78, 86, 82, 79, 88, 92, 95, 90, 96] },
            ],
            y_lines: [
              { id: 'lim', y: 180, st: 3, d: [4, 3], c: 0xf0, lbl: '100W', ax: 1 },
            ],
          },
        ],
      },
    ],
    widgets: [
      {
        mod: 'custom',
        wid: 'power_bar',
        title: 'Power Monitor',
        size: 'bar',
        icon: 3,
        target: '/demo',
        elements: [
          {
            id: 'soc', type: 'bar', label: 'Battery', pct: 82, warn_lo: 20, c: 0xcc,
            bind: { topic: 'profile.anker.telemetry', field: 'battery_pct', min: 0, max: 100, unit: '%' },
          },
        ],
      },
    ],
  };
}

/* ---- 5. Live Differential Patch Engine (`pui.patch`) ---------------------- */

function ensureVals(entry) {
  if (!entry.vals || typeof entry.vals !== 'object') entry.vals = {};
  return entry.vals;
}

function applyYLineOps(existing, ops) {
  const list = Array.isArray(existing) ? existing.map((l) => ({ ...l })) : [];
  const items = Array.isArray(ops) ? ops : [ops];
  for (const op of items) {
    if (!op || typeof op !== 'object') continue;
    const id = op.id ?? op.lbl ?? '';
    const idx = list.findIndex((l) => l.id === id);
    if (op.rm || op.del || op.remove || op.y === null) {
      if (idx >= 0) list.splice(idx, 1);
      continue;
    }
    const next = {
      ...(idx >= 0 ? list[idx] : {}),
      ...op,
      id: id || `y${list.length}`,
      y: clamp(Number(op.y ?? (idx >= 0 ? list[idx].y : 128)), 0, 254),
    };
    if (Array.isArray(op.d) && op.d.length >= 2) {
      next.d = [Math.max(1, Number(op.d[0]) || 1), Math.max(1, Number(op.d[1]) || 1)];
    }
    if (idx >= 0) list[idx] = next;
    else if (list.length < MAX_YLINES) list.push(next);
    else list[MAX_YLINES - 1] = next;
  }
  return list;
}

function findGraphSchema(schema, gid) {
  const items = schema?.items || schema?.widgets || schema?.el || [];
  if (gid) {
    const exact = items.find((it) => it && it.type === 'graph' && it.id === gid);
    if (exact) return exact;
  }
  return items.find((it) => it && it.type === 'graph') || null;
}

function applyGraphOp(vals, schema, gid, op) {
  if (!vals.g || typeof vals.g !== 'object') vals.g = {};
  const gSchema = findGraphSchema(schema, gid);
  const key = gid || gSchema?.id || 'g0';
  let cur = vals.g[key];
  if (!cur || typeof cur !== 'object') {
    const baseSeries = Array.isArray(gSchema?.series)
      ? gSchema.series.map((s) => ({ ...s, pts: Array.isArray(s.pts) ? [...s.pts] : [] }))
      : [];
    cur = {
      series: baseSeries,
      y_lines: Array.isArray(gSchema?.y_lines) ? gSchema.y_lines.map((l) => ({ ...l })) : [],
      bands: Array.isArray(gSchema?.bands) ? gSchema.bands.map((b) => [...b]) : undefined,
      min: gSchema?.min,
      max: gSchema?.max,
    };
    vals.g[key] = cur;
  }
  if (!Array.isArray(cur.series)) cur.series = [];

  const ensureSeries = (si) => {
    const idx = clamp(Number(si) || 0, 0, MAX_SERIES - 1);
    while (cur.series.length <= idx) cur.series.push({ pts: [] });
    if (!Array.isArray(cur.series[idx].pts)) cur.series[idx].pts = [];
    return cur.series[idx];
  };

  if (op.min != null) cur.min = Number(op.min);
  if (op.max != null) cur.max = Number(op.max);
  if (Array.isArray(op.bands)) cur.bands = op.bands.map((b) => [...b]);
  if (op.y_lines || op.y) cur.y_lines = applyYLineOps(cur.y_lines, op.y_lines || op.y);

  const maxPts = clamp(Number(op.max_pts || gSchema?.max_pts || MAX_GRAPH_PTS), 8, 256);

  if (Array.isArray(op.replace)) {
    if (op.s != null && !Array.isArray(op.replace[0])) {
      const ser = ensureSeries(op.s);
      ser.pts = op.replace.map((v) => Number(v));
    } else {
      op.replace.forEach((arr, idx) => {
        if (idx >= MAX_SERIES || !Array.isArray(arr)) return;
        const ser = ensureSeries(idx);
        ser.pts = arr.map((v) => Number(v));
      });
    }
  } else if (Array.isArray(op.series)) {
    op.series.slice(0, MAX_SERIES).forEach((sObj, idx) => {
      const ser = ensureSeries(idx);
      if (Array.isArray(sObj)) ser.pts = sObj.map((v) => Number(v));
      else if (sObj && typeof sObj === 'object') {
        Object.assign(ser, sObj, { pts: Array.isArray(sObj.pts) ? sObj.pts.map((v) => Number(v)) : ser.pts });
      }
    });
  } else if (Array.isArray(op.pts)) {
    const ser = ensureSeries(op.s ?? 0);
    ser.pts = op.pts.map((v) => Number(v));
  }

  const appendSrc = op.append ?? op.add ?? op.push;
  if (appendSrc !== undefined) {
    if (typeof appendSrc === 'number') {
      const ser = ensureSeries(op.s ?? 0);
      ser.pts.push(appendSrc);
      if (ser.pts.length > maxPts) ser.pts.splice(0, ser.pts.length - maxPts);
    } else if (Array.isArray(appendSrc)) {
      if (op.s != null && !Array.isArray(appendSrc[0])) {
        const ser = ensureSeries(op.s);
        for (const v of appendSrc) ser.pts.push(Number(v));
        if (ser.pts.length > maxPts) ser.pts.splice(0, ser.pts.length - maxPts);
      } else if (Array.isArray(appendSrc[0])) {
        appendSrc.forEach((arr, idx) => {
          if (idx >= MAX_SERIES || !Array.isArray(arr)) return;
          const ser = ensureSeries(idx);
          for (const v of arr) ser.pts.push(Number(v));
          if (ser.pts.length > maxPts) ser.pts.splice(0, ser.pts.length - maxPts);
        });
      } else {
        const ser = ensureSeries(op.s ?? 0);
        for (const v of appendSrc) ser.pts.push(Number(v));
        if (ser.pts.length > maxPts) ser.pts.splice(0, ser.pts.length - maxPts);
      }
    } else if (appendSrc && typeof appendSrc === 'object') {
      for (const [si, v] of Object.entries(appendSrc)) {
        const ser = ensureSeries(Number(si));
        const list = Array.isArray(v) ? v : [v];
        for (const n of list) ser.pts.push(Number(n));
        if (ser.pts.length > maxPts) ser.pts.splice(0, ser.pts.length - maxPts);
      }
    }
  }
}

export function applyPuiPatch(entry, patch) {
  if (!entry || !patch || typeof patch !== 'object') return false;
  const vals = ensureVals(entry);
  let changed = false;

  if (patch.t && typeof patch.t === 'object') {
    if (!vals.t || typeof vals.t !== 'object') vals.t = {};
    if (Array.isArray(patch.t)) {
      for (const item of patch.t) {
        if (Array.isArray(item) && item.length >= 2) {
          vals.t[item[0]] = item[1];
          changed = true;
        } else if (item && typeof item === 'object' && item.id) {
          vals.t[item.id] = { ...(typeof vals.t[item.id] === 'object' ? vals.t[item.id] : {}), ...item };
          changed = true;
        }
      }
    } else {
      for (const [id, v] of Object.entries(patch.t)) {
        if (v && typeof v === 'object' && !Array.isArray(v) && typeof vals.t[id] === 'object') {
          vals.t[id] = { ...vals.t[id], ...v };
        } else {
          vals.t[id] = v;
        }
        changed = true;
      }
    }
  }

  if (patch.b && typeof patch.b === 'object') {
    if (!vals.b || typeof vals.b !== 'object') vals.b = {};
    if (Array.isArray(patch.b)) {
      for (const item of patch.b) {
        if (item && typeof item === 'object' && item.id) {
          vals.b[item.id] = { ...(vals.b[item.id] || {}), ...item };
          changed = true;
        }
      }
    } else {
      for (const [id, v] of Object.entries(patch.b)) {
        if (typeof v === 'number') vals.b[id] = { ...(vals.b[id] || {}), pct: v };
        else if (v && typeof v === 'object') vals.b[id] = { ...(vals.b[id] || {}), ...v };
        changed = true;
      }
    }
  }

  if (patch.r && typeof patch.r === 'object') {
    if (!vals.r || typeof vals.r !== 'object') vals.r = {};
    if (Array.isArray(patch.r)) {
      for (const item of patch.r) {
        if (item && typeof item === 'object' && item.id != null) {
          vals.r[String(item.id)] = { ...(vals.r[String(item.id)] || {}), ...item };
          changed = true;
        }
      }
    } else {
      for (const [id, v] of Object.entries(patch.r)) {
        if (v && typeof v === 'object') vals.r[id] = { ...(vals.r[id] || {}), ...v };
        changed = true;
      }
    }
  }

  if (patch.g && typeof patch.g === 'object') {
    const g = patch.g;
    if (g.s != null || g.append !== undefined || g.add !== undefined || g.push !== undefined || g.replace !== undefined || g.pts !== undefined || g.series !== undefined) {
      applyGraphOp(vals, entry.schema, g.id || null, g);
      changed = true;
    } else {
      for (const [gid, op] of Object.entries(g)) {
        if (op && typeof op === 'object') {
          applyGraphOp(vals, entry.schema, gid, op);
          changed = true;
        }
      }
    }
  }

  if (patch.y !== undefined && patch.y !== null) {
    if (!vals.g || typeof vals.g !== 'object') vals.g = {};
    if (Array.isArray(patch.y) || (typeof patch.y === 'object' && ('id' in patch.y || 'y' in patch.y || 'rm' in patch.y || 'del' in patch.y))) {
      const gSchema = findGraphSchema(entry.schema, null);
      const key = gSchema?.id || Object.keys(vals.g)[0] || 'g0';
      applyGraphOp(vals, entry.schema, key, { y_lines: patch.y });
      changed = true;
    } else if (typeof patch.y === 'object') {
      for (const [gid, ops] of Object.entries(patch.y)) {
        applyGraphOp(vals, entry.schema, gid, { y_lines: ops });
        changed = true;
      }
    }
  }

  if (patch.a && typeof patch.a === 'object') {
    if (!vals.a || typeof vals.a !== 'object') vals.a = {};
    if (Array.isArray(patch.a)) {
      for (const item of patch.a) {
        if (item && typeof item === 'object' && item.id) {
          vals.a[item.id] = { ...(vals.a[item.id] || {}), ...item };
          changed = true;
        }
      }
    } else if ('id' in patch.a && ('vis' in patch.a || 't' in patch.a || 'text' in patch.a)) {
      vals.a[patch.a.id] = { ...(vals.a[patch.a.id] || {}), ...patch.a };
      changed = true;
    } else {
      for (const [id, v] of Object.entries(patch.a)) {
        if (typeof v === 'number' || typeof v === 'boolean') {
          vals.a[id] = { ...(vals.a[id] || {}), vis: v ? 1 : 0 };
        } else if (v && typeof v === 'object') {
          vals.a[id] = { ...(vals.a[id] || {}), ...v };
        }
        changed = true;
      }
    }
  }

  return changed;
}

/* ---- 6. Client-Side Schema & Icon Cache (`PuiClientCache`) ---------------- */

export function collectCustomIconHashes(obj, out = new Set()) {
  if (!obj || typeof obj !== 'object') return out;
  if (Array.isArray(obj)) {
    for (const v of obj) collectCustomIconHashes(v, out);
    return out;
  }
  for (const [k, v] of Object.entries(obj)) {
    if ((k === 'icon' || k === 'i' || k === 'icon_hash') && typeof v === 'number' && v >= 256) {
      out.add(v >>> 0);
    } else if (v && typeof v === 'object') {
      collectCustomIconHashes(v, out);
    }
  }
  return out;
}

export class PuiClientCache {
  constructor() {
    this.screens = new Map();
    this.widgets = new Map();
    this.icons = new Map();
    this.deck = [];
    this.schemaHits = 0;
    this.schemaMisses = 0;
    this.iconHits = 0;
    this.iconMisses = 0;
    this.iconFetches = 0;
    this.patchesApplied = 0;
  }

  get schemaHitRate() {
    const t = this.schemaHits + this.schemaMisses;
    return t ? this.schemaHits / t : 1;
  }

  get iconHitRate() {
    const t = this.iconHits + this.iconMisses;
    return t ? this.iconHits / t : 1;
  }

  get hitRate() {
    const hits = this.schemaHits + this.iconHits;
    const total = hits + this.schemaMisses + this.iconMisses;
    return total ? hits / total : 1;
  }

  getIcon(hash) {
    return this.icons.get(Number(hash) >>> 0) || null;
  }

  async ensureIcons(ws, hashes) {
    const uniq = new Set();
    for (const raw of hashes || []) {
      const h = Number(raw) >>> 0;
      if (h >= 256) uniq.add(h);
    }
    const missing = [];
    for (const h of uniq) {
      if (this.icons.has(h)) this.iconHits++;
      else {
        this.iconMisses++;
        missing.push(h);
      }
    }
    if (missing.length > 0 && ws?.call) {
      this.iconFetches++;
      const res = await ws.call('pui.icons', { hashes: missing });
      for (const ic of res?.icons || []) {
        const h = Number(ic.h) >>> 0;
        if (h < 256) continue;
        const w = Number(ic.w) || 24;
        const hPx = Number(ic.h_px || 24) || 24;
        this.icons.set(h, {
          h,
          w,
          h_px: hPx,
          fmt: ic.fmt || '1bit',
          d: ic.d || '',
          bytes: decodeIcon1Bit(ic.d, w, hPx),
        });
      }
    }
    return [...uniq].map((h) => this.icons.get(h)).filter(Boolean);
  }

  async openScreen(ws, path, fp = FACEPLATES.emery) {
    const p = String(path || '/');
    const cached = this.screens.get(p);
    const have = cached?.hash ? (cached.hash >>> 0) : 0;
    const res = await ws.call('pui.open', {
      path: p,
      have,
      w: fp.w,
      h: fp.h,
      round: !!fp.round,
      color: !!fp.color,
    });
    const hit = !!res?.hit && !!cached;
    let entry;
    if (hit) {
      this.schemaHits++;
      entry = {
        path: res.path || p,
        hash: (res.hash ?? cached.hash) >>> 0,
        schema: res.s || cached.schema,
        vals: res.v !== undefined ? res.v : (cached.vals || {}),
      };
    } else {
      this.schemaMisses++;
      entry = {
        path: res?.path || p,
        hash: Number(res?.hash || 0) >>> 0,
        schema: res?.s || cached?.schema || {},
        vals: res?.v || {},
      };
    }
    this.screens.set(entry.path, entry);
    const iconHashes = collectCustomIconHashes(entry.schema);
    collectCustomIconHashes(entry.vals, iconHashes);
    if (iconHashes.size > 0) await this.ensureIcons(ws, iconHashes);
    return { ...entry, hit };
  }

  async openHome(ws, fp = FACEPLATES.emery) {
    const have = [];
    for (const w of this.widgets.values()) {
      have.push([w.mod, w.wid, w.hash >>> 0]);
    }
    const res = await ws.call('pui.home', {
      have,
      w: fp.w,
      h: fp.h,
      round: !!fp.round,
      color: !!fp.color,
    });
    this.deck = Array.isArray(res?.deck) ? res.deck.map(([m, id]) => [String(m), String(id)]) : [];
    const items = [];
    const iconHashes = new Set();
    for (const raw of res?.items || []) {
      const mod = String(raw.mod || '');
      const wid = String(raw.wid || '');
      const key = `${mod}/${wid}`;
      const cached = this.widgets.get(key);
      const hit = !!raw.hit && !!cached;
      let entry;
      if (hit) {
        this.schemaHits++;
        entry = {
          mod,
          wid,
          hash: (raw.hash ?? cached.hash) >>> 0,
          target: raw.target ?? cached.target ?? `/${mod}`,
          schema: raw.s || cached.schema,
          vals: raw.v !== undefined ? raw.v : (cached.vals || {}),
        };
      } else {
        this.schemaMisses++;
        entry = {
          mod,
          wid,
          hash: Number(raw.hash || 0) >>> 0,
          target: raw.target || `/${mod}`,
          schema: raw.s || cached?.schema || {},
          vals: raw.v || {},
        };
      }
      this.widgets.set(key, entry);
      collectCustomIconHashes(entry.schema, iconHashes);
      collectCustomIconHashes(entry.vals, iconHashes);
      items.push({ ...entry, hit });
    }
    if (iconHashes.size > 0) await this.ensureIcons(ws, iconHashes);
    return { deck: this.deck, items };
  }

  applyPatch(patch) {
    if (!patch || typeof patch !== 'object') return { matched: false, paths: [] };
    const p = String(patch.p || '');
    const touched = [];
    const scr = this.screens.get(p);
    if (scr && applyPuiPatch(scr, patch)) touched.push(p);
    for (const [k, w] of this.widgets) {
      if (w.target === p || `/${k}` === p || `w/${k}` === p || k === p) {
        if (applyPuiPatch(w, patch)) touched.push(`widget:${k}`);
      }
    }
    if (touched.length > 0) this.patchesApplied++;
    return { matched: touched.length > 0, paths: touched };
  }

  clear() {
    this.screens.clear();
    this.widgets.clear();
    this.icons.clear();
    this.schemaHits = 0;
    this.schemaMisses = 0;
    this.iconHits = 0;
    this.iconMisses = 0;
    this.iconFetches = 0;
  }

  summary() {
    return {
      screens: this.screens.size,
      widgets: this.widgets.size,
      icons: this.icons.size,
      schemaHits: this.schemaHits,
      schemaMisses: this.schemaMisses,
      iconHits: this.iconHits,
      iconMisses: this.iconMisses,
      iconFetches: this.iconFetches,
      patchesApplied: this.patchesApplied,
      hitPct: Math.round(this.hitRate * 100),
    };
  }
}

/* ---- 7. Pixel-Accurate Pebble Canvas Renderer (`renderPuiScreen`) --------- */

function safeBounds(fp, y, h = 1) {
  if (!fp.round) return { x: 4, w: fp.w - 8 };
  const r = Math.min(fp.w, fp.h) / 2;
  const cy = fp.h / 2;
  const yTop = clamp(y - cy, -r + 2, r - 2);
  const yBot = clamp(y + h - cy, -r + 2, r - 2);
  const dy = Math.max(Math.abs(yTop), Math.abs(yBot));
  const half = Math.sqrt(Math.max(0, r * r - dy * dy));
  const pad = 8;
  const left = Math.ceil(r - half) + pad;
  const right = Math.floor(r + half) - pad;
  return { x: left, w: Math.max(36, right - left) };
}

function roundRectPath(ctx, x, y, w, h, r) {
  const rad = Math.max(0, Math.min(r, w / 2, h / 2));
  ctx.beginPath();
  ctx.moveTo(x + rad, y);
  ctx.lineTo(x + w - rad, y);
  if (rad > 0) ctx.arcTo(x + w, y, x + w, y + rad, rad);
  ctx.lineTo(x + w, y + h - rad);
  if (rad > 0) ctx.arcTo(x + w, y + h, x + w - rad, y + h, rad);
  ctx.lineTo(x + rad, y + h);
  if (rad > 0) ctx.arcTo(x, y + h, x, y + h - rad, rad);
  ctx.lineTo(x, y + rad);
  if (rad > 0) ctx.arcTo(x, y, x + rad, y, rad);
  ctx.closePath();
}

function clipText(ctx, text, maxW) {
  const s = String(text ?? '');
  if (!s) return '';
  if (typeof ctx.measureText !== 'function') return s;
  if (ctx.measureText(s).width <= maxW) return s;
  let lo = 0;
  let hi = s.length;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (ctx.measureText(`${s.slice(0, mid)}…`).width <= maxW) lo = mid;
    else hi = mid - 1;
  }
  return lo > 0 ? `${s.slice(0, lo)}…` : '';
}

function drawDitheredRect(ctx, x0, y0, w, h, fillMode, colorCss, isColor) {
  const mode = Number(fillMode) || 0;
  if (mode === 0 || w <= 0 || h <= 0) return;
  const effMode = (mode === 5 && !isColor) ? 1 : mode;
  ctx.save();
  ctx.fillStyle = colorCss;
  const ix0 = Math.floor(x0);
  const iy0 = Math.floor(y0);
  const ix1 = Math.ceil(x0 + w);
  const iy1 = Math.ceil(y0 + h);
  if (effMode === 5) {
    ctx.globalAlpha = 0.28;
    ctx.fillRect(ix0, iy0, ix1 - ix0, iy1 - iy0);
    ctx.restore();
    return;
  }
  if (effMode === 4) {
    for (let x = ix0; x < ix1; x += 3) ctx.fillRect(x, iy0, 1, iy1 - iy0);
  } else if (effMode === 3) {
    for (let y = iy0; y < iy1; y++) {
      for (let x = ix0; x < ix1; x++) {
        if (((x + y) & 3) === 0) ctx.fillRect(x, y, 1, 1);
      }
    }
  } else {
    for (let y = iy0; y < iy1; y += 2) {
      for (let x = ix0; x < ix1; x += 2) {
        if (effMode === 1) {
          ctx.fillRect(x, y, 1, 1);
          if (x + 1 < ix1 && y + 1 < iy1) ctx.fillRect(x + 1, y + 1, 1, 1);
        } else if (effMode === 2) {
          ctx.fillRect(x, y, 1, 1);
        }
      }
    }
  }
  ctx.restore();
}

function drawDitheredPolygon(ctx, polyPts, rx, ry, rw, rh, fillMode, colorCss, isColor) {
  const mode = Number(fillMode) || 0;
  if (mode === 0 || polyPts.length < 3) return;
  ctx.save();
  ctx.beginPath();
  ctx.moveTo(polyPts[0][0], polyPts[0][1]);
  for (let i = 1; i < polyPts.length; i++) ctx.lineTo(polyPts[i][0], polyPts[i][1]);
  ctx.closePath();
  ctx.clip();
  drawDitheredRect(ctx, rx, ry, rw, rh, mode, colorCss, isColor);
  ctx.restore();
}

function setDashSafe(ctx, arr) {
  if (typeof ctx.setLineDash === 'function') ctx.setLineDash(arr || []);
}

function resolveBarColor(item, val, pct, isColor) {
  const warnLo = val?.warn_lo ?? item?.warn_lo;
  const warnHi = val?.warn_hi ?? item?.warn_hi;
  if (warnLo != null && pct <= Number(warnLo)) return gcolor8ToCss(0xf0, isColor);
  if (warnHi != null && pct >= Number(warnHi)) return gcolor8ToCss(0xf8, isColor);
  return gcolor8ToCss(val?.c ?? item?.c ?? 0xcc, isColor);
}

function drawBarElement(ctx, item, vals, fp, x, y, w, fg) {
  const v = vals?.b?.[item.id] || {};
  const pct = clamp(Number(v.pct ?? v.v ?? item.pct ?? 0), 0, 100);
  const lbl = v.lbl ?? item.lbl ?? item.title ?? '';
  const valTxt = v.text ?? v.sub ?? `${Math.round(pct)}%`;
  const fillCss = resolveBarColor(item, v, pct, fp.color);

  if (fp.round && (item.radial || v.radial)) {
    const cx = fp.w / 2;
    const cy = fp.h / 2;
    const rad = Math.min(fp.w, fp.h) / 2 - 5;
    ctx.save();
    ctx.lineWidth = 6;
    ctx.lineCap = 'round';
    ctx.strokeStyle = fp.color ? '#333333' : fg;
    ctx.beginPath();
    ctx.arc(cx, cy, rad, -Math.PI / 2, Math.PI * 1.5);
    ctx.stroke();
    ctx.strokeStyle = fillCss;
    ctx.beginPath();
    ctx.arc(cx, cy, rad, -Math.PI / 2, -Math.PI / 2 + (Math.PI * 2 * pct) / 100);
    ctx.stroke();
    ctx.restore();
  }

  let curY = y;
  if (lbl || valTxt) {
    ctx.fillStyle = fg;
    ctx.font = 'bold 11px sans-serif';
    ctx.textBaseline = 'top';
    ctx.textAlign = 'left';
    if (lbl) ctx.fillText(clipText(ctx, lbl, w - 38), x, curY);
    ctx.textAlign = 'right';
    ctx.fillText(String(valTxt), x + w, curY);
    ctx.textAlign = 'left';
    curY += 14;
  }

  const barH = Number(item.h) || 14;
  ctx.strokeStyle = fg;
  ctx.lineWidth = 1;
  roundRectPath(ctx, x + 0.5, curY + 0.5, w - 1, barH - 1, 3);
  ctx.stroke();

  const innerW = Math.max(0, w - 4);
  const fillW = Math.round((innerW * pct) / 100);
  if (fillW > 0) {
    ctx.fillStyle = fillCss;
    roundRectPath(ctx, x + 2, curY + 2, fillW, Math.max(2, barH - 4), 2);
    ctx.fill();
  }
  return (curY - y) + barH + 4;
}

function drawGraphElement(ctx, item, vals, fp, x, y, w, availH, fg, bg, graphView = null) {
  const gVal = vals?.g?.[item.id] || {};
  let gx = x;
  let gy = y;
  let gw = w;
  let gh;
  if (item.box && typeof item.box === 'object') {
    if (item.box.x != null && item.box.w != null && item.box.h != null) {
      gx = Math.round((Number(item.box.x) / 1000) * fp.w);
      gy = Math.round((Number(item.box.y ?? 0) / 1000) * fp.h);
      gw = Math.round((Number(item.box.w) / 1000) * fp.w);
      gh = Math.round((Number(item.box.h) / 1000) * fp.h);
      if (fp.round) {
        const sb = safeBounds(fp, gy, gh);
        gx = Math.max(gx, sb.x);
        gw = Math.min(gw, sb.w);
      }
    } else if (item.box.h_pct != null) {
      const pct = clamp(Number(item.box.h_pct), 25, 100);
      gh = Math.max(36, Math.round((availH * pct) / 100));
    }
  }
  if (!gh) gh = Math.max(44, Number(item.h) || Math.round(availH * 0.45));

  const padL = 2;
  const padR = 2;
  const padT = item.title ? 14 : 2;
  const padB = 2;
  const px = gx + padL;
  const py = gy + padT;
  const pw = Math.max(24, gw - padL - padR);
  const ph = Math.max(20, gh - padT - padB);

  if (item.title) {
    ctx.fillStyle = fg;
    ctx.font = 'bold 10px sans-serif';
    ctx.textBaseline = 'top';
    ctx.textAlign = 'left';
    ctx.fillText(clipText(ctx, item.title, gw), gx, gy);
  }

  ctx.strokeStyle = fp.color ? '#555555' : fg;
  ctx.lineWidth = 1;
  ctx.strokeRect(px + 0.5, py + 0.5, pw - 1, ph - 1);

  const bands = gVal.bands ?? item.bands ?? [];
  for (const band of bands) {
    if (!Array.isArray(band) || band.length < 2) continue;
    const x0 = px + (clamp(Number(band[0]), 0, 100) / 100) * pw;
    const x1 = px + (clamp(Number(band[1]), 0, 100) / 100) * pw;
    const fill = band[2] ?? 2;
    const col = gcolor8ToCss(band[3] ?? 0xd5, fp.color);
    drawDitheredRect(ctx, x0, py + 1, Math.max(1, x1 - x0), ph - 2, fill, col, fp.color);
  }

  const gridN = Number(item.grid_y ?? 3);
  if (gridN > 0) {
    ctx.save();
    ctx.strokeStyle = fp.color ? '#555555' : fg;
    ctx.lineWidth = 1;
    setDashSafe(ctx, Array.isArray(item.grid_d) ? item.grid_d : [1, 3]);
    for (let i = 1; i < gridN; i++) {
      const ly = Math.round(py + (ph * i) / gridN) + 0.5;
      ctx.beginPath(); ctx.moveTo(px + 1, ly); ctx.lineTo(px + pw - 1, ly); ctx.stroke();
    }
    setDashSafe(ctx, []);
    ctx.restore();
  }

  const baseSeries = Array.isArray(item.series) ? item.series : [];
  const valSeries = Array.isArray(gVal.series) ? gVal.series : [];
  const count = Math.min(MAX_SERIES, Math.max(baseSeries.length, valSeries.length));
  const yMin = Number(gVal.min ?? item.min ?? 0);
  const yMax = Number(gVal.max ?? item.max ?? 254);
  const ySpan = Math.max(1, yMax - yMin);
  const mapY = (v) => py + ph - 1 - (clamp((Number(v) - yMin) / ySpan, 0, 1) * (ph - 2));

  const zoom = clamp(Number(graphView?.zoom) || 1, 1, 8);
  const pan = graphView?.live === false ? clamp(Number(graphView?.pan) || 0, 0, 1) : 0;
  const soloSeries = graphView?.soloSeries != null ? Number(graphView.soloSeries) : -1;
  const showYLines = graphView?.showYLines !== false;

  for (let si = 0; si < count; si++) {
    if (soloSeries >= 0 && soloSeries !== si) continue;
    const sDef = baseSeries[si] || {};
    const sVal = valSeries[si] || {};
    const rawPts = Array.isArray(sVal.pts) && sVal.pts.length ? sVal.pts : (Array.isArray(sDef.pts) ? sDef.pts : []);
    if (!rawPts.length) continue;
    let pts = rawPts;
    if (zoom > 1 && rawPts.length >= 2) {
      const winLen = Math.max(2, Math.round(rawPts.length / zoom));
      const maxStart = Math.max(0, rawPts.length - winLen);
      const start = Math.round(maxStart * (1 - pan));
      pts = rawPts.slice(start, start + winLen);
    }

    const st = Number(sVal.st ?? sDef.st ?? 1);
    const fillMode = Number(sVal.fill ?? sDef.fill ?? 0);
    const colCss = gcolor8ToCss(sVal.c ?? sDef.c ?? (si === 0 ? 0xcf : si === 1 ? 0xf8 : 0xcc), fp.color);
    const dash = Array.isArray(sVal.d) ? sVal.d : (Array.isArray(sDef.d) ? sDef.d : null);

    const coords = pts.map((v, i) => [
      px + 1 + (pts.length === 1 ? pw / 2 : (i / (pts.length - 1)) * (pw - 2)),
      mapY(v),
    ]);

    if (st === 7) {
      const bw = Math.max(2, Math.floor((pw - 2) / Math.max(1, pts.length)) - 1);
      ctx.fillStyle = colCss;
      for (let i = 0; i < coords.length; i++) {
        const [cx, cy] = coords[i];
        const bh = Math.max(1, (py + ph - 1) - cy);
        if (fillMode > 0 && fillMode < 5) {
          drawDitheredRect(ctx, cx - bw / 2, cy, bw, bh, fillMode, colCss, fp.color);
        } else {
          ctx.fillRect(Math.round(cx - bw / 2), Math.round(cy), bw, Math.round(bh));
        }
      }
      continue;
    }

    if (fillMode > 0 && coords.length >= 2) {
      const poly = [
        [coords[0][0], py + ph - 1],
        ...coords,
        [coords[coords.length - 1][0], py + ph - 1],
      ];
      drawDitheredPolygon(ctx, poly, px + 1, py + 1, pw - 2, ph - 2, fillMode, colCss, fp.color);
    }

    if (st === 1 || st === 2 || st === 3 || st === 4 || st === 6) {
      ctx.save();
      ctx.strokeStyle = colCss;
      ctx.lineWidth = st === 2 ? 2 : 1;
      if (st === 3) setDashSafe(ctx, dash || [4, 3]);
      else if (st === 4) setDashSafe(ctx, dash || [1, 2]);
      else if (dash) setDashSafe(ctx, dash);
      else setDashSafe(ctx, []);
      ctx.beginPath();
      ctx.moveTo(coords[0][0], coords[0][1]);
      for (let i = 1; i < coords.length; i++) ctx.lineTo(coords[i][0], coords[i][1]);
      ctx.stroke();
      setDashSafe(ctx, []);
      ctx.restore();
    }

    if (st === 5 || st === 6) {
      ctx.fillStyle = colCss;
      for (const [cx, cy] of coords) {
        ctx.fillRect(Math.round(cx) - 1, Math.round(cy) - 1, 3, 3);
      }
    }
  }

  const yLines = showYLines
    ? (Array.isArray(gVal.y_lines) ? gVal.y_lines : (Array.isArray(item.y_lines) ? item.y_lines : [])).slice(0, MAX_YLINES)
    : [];
  for (const yl of yLines) {
    if (!yl || yl.y == null) continue;
    const ly = Math.round(py + ph - 1 - (clamp(Number(yl.y), 0, 254) / 254) * (ph - 2)) + 0.5;
    const colCss = gcolor8ToCss(yl.c ?? 0xf0, fp.color);
    const st = Number(yl.st ?? 3);
    ctx.save();
    ctx.strokeStyle = colCss;
    ctx.lineWidth = st === 2 ? 2 : 1;
    if (Array.isArray(yl.d) && yl.d.length >= 2) setDashSafe(ctx, yl.d);
    else if (st === 3) setDashSafe(ctx, [4, 3]);
    else if (st === 4) setDashSafe(ctx, [1, 2]);
    else setDashSafe(ctx, []);
    ctx.beginPath();
    ctx.moveTo(px + 1, ly);
    ctx.lineTo(px + pw - 1, ly);
    ctx.stroke();
    setDashSafe(ctx, []);
    if (yl.lbl) {
      ctx.font = 'bold 9px monospace';
      const txt = String(yl.lbl);
      const tw = typeof ctx.measureText === 'function' ? Math.ceil(ctx.measureText(txt).width) + 4 : txt.length * 6 + 4;
      const lx = Number(yl.ax) === 1 ? px + pw - tw - 2 : px + 2;
      const ty = clamp(ly - 10, py + 1, py + ph - 11);
      ctx.fillStyle = bg;
      ctx.fillRect(lx, ty, tw, 10);
      ctx.fillStyle = colCss;
      ctx.textBaseline = 'top';
      ctx.textAlign = 'left';
      ctx.fillText(txt, lx + 2, ty + 1);
    }
    ctx.restore();
  }

  return (gy - y) + gh + 4;
}

function drawAlertElement(ctx, item, vals, fp, x, y, w) {
  const av = vals?.a?.[item.id] || {};
  const vis = av.vis !== undefined ? av.vis : item.vis;
  if (!(vis === 1 || vis === true)) return 0;
  const text = av.t ?? av.text ?? item.t ?? item.text ?? 'ALERT';
  const bgCss = gcolor8ToCss(av.bg ?? item.bg ?? 0xf0, fp.color);
  const fgCss = gcolor8ToCss(av.c ?? item.c ?? 0xff, fp.color);
  const h = 18;
  ctx.save();
  ctx.fillStyle = bgCss;
  roundRectPath(ctx, x, y, w, h, 4);
  ctx.fill();
  if (!fp.color) {
    ctx.strokeStyle = fgCss;
    ctx.lineWidth = 1;
    ctx.stroke();
  }
  ctx.fillStyle = !fp.color ? (bgCss === '#ffffff' ? '#000000' : '#ffffff') : fgCss;
  ctx.font = 'bold 11px sans-serif';
  ctx.textBaseline = 'middle';
  ctx.textAlign = 'center';
  ctx.fillText(clipText(ctx, `! ${text}`, w - 8), x + w / 2, y + h / 2);
  ctx.restore();
  return h + 4;
}

function renderElementsList(ctx, items, vals, fp, startY, maxH, fg, bg, iconCache, hitboxes, target = null, graphView = null) {
  let y = startY;
  const endY = startY + maxH;
  for (let i = 0; i < items.length && y < endY; i++) {
    const it = items[i];
    if (!it || typeof it !== 'object') continue;
    const sb = safeBounds(fp, y, 24);
    const x = sb.x;
    const w = sb.w;
    const tv = vals?.t?.[it.id];

    if (it.type === 'header') {
      const title = (typeof tv === 'object' ? tv?.v : tv) ?? it.t ?? it.title ?? '';
      const h = 20;
      ctx.save();
      ctx.fillStyle = gcolor8ToCss(it.bg ?? 0xc3, fp.color);
      if (fp.round) {
        roundRectPath(ctx, x, y, w, h, 8);
        ctx.fill();
      } else {
        ctx.fillRect(0, y, fp.w, h);
      }
      ctx.fillStyle = gcolor8ToCss(it.c ?? 0xff, fp.color);
      ctx.font = 'bold 12px sans-serif';
      ctx.textBaseline = 'middle';
      ctx.textAlign = fp.round ? 'center' : 'left';
      ctx.fillText(clipText(ctx, title, w - 8), fp.round ? fp.w / 2 : x + 4, y + h / 2);
      ctx.restore();
      y += h + 4;
    } else if (it.type === 'bar') {
      y += drawBarElement(ctx, it, vals, fp, x, y, w, fg);
    } else if (it.type === 'graph') {
      y += drawGraphElement(ctx, it, vals, fp, x, y, w, Math.max(44, endY - y), fg, bg, graphView);
    } else if (it.type === 'alert') {
      y += drawAlertElement(ctx, it, vals, fp, x, y, w);
    } else if (it.type === 'card') {
      const next = items[i + 1];
      const pair = (it.cols === 2 || it.half || it.w === 50) && next && next.type === 'card' && (next.cols === 2 || next.half || next.w === 50);
      const cardH = 36;
      const drawOne = (card, cx, cw) => {
        const cv = vals?.t?.[card.id];
        const valStr = (typeof cv === 'object' ? (cv?.v ?? cv?.t) : cv) ?? card.v ?? '—';
        const lblStr = (typeof cv === 'object' ? cv?.lbl : null) ?? card.lbl ?? card.t ?? '';
        const accent = gcolor8ToCss((typeof cv === 'object' ? cv?.c : null) ?? card.c ?? 0xcf, fp.color);
        ctx.save();
        ctx.strokeStyle = fp.color ? '#555555' : fg;
        ctx.lineWidth = 1;
        roundRectPath(ctx, cx + 0.5, y + 0.5, cw - 1, cardH - 1, 4);
        ctx.stroke();
        ctx.fillStyle = accent;
        ctx.fillRect(cx + 1, y + 4, 3, cardH - 8);
        ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
        ctx.font = '10px sans-serif';
        ctx.textBaseline = 'top';
        ctx.textAlign = 'left';
        ctx.fillText(clipText(ctx, lblStr, cw - 10), cx + 7, y + 3);
        ctx.fillStyle = fg;
        ctx.font = 'bold 14px monospace';
        ctx.fillText(clipText(ctx, valStr, cw - 10), cx + 7, y + 16);
        ctx.restore();
        hitboxes.push({ x: cx, y, w: cw, h: cardH, kind: 'card', id: card.id, target });
      };
      if (pair) {
        const gap = 4;
        const cw = Math.floor((w - gap) / 2);
        drawOne(it, x, cw);
        drawOne(next, x + cw + gap, w - cw - gap);
        i++;
      } else {
        drawOne(it, x, w);
      }
      y += cardH + 4;
    } else if (it.type === 'kv') {
      const valStr = (typeof tv === 'object' ? tv?.v : tv) ?? it.v ?? '';
      ctx.save();
      ctx.font = '11px sans-serif';
      ctx.textBaseline = 'top';
      ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
      ctx.textAlign = 'left';
      ctx.fillText(clipText(ctx, it.k ?? it.lbl ?? '', w * 0.55), x, y);
      ctx.fillStyle = fg;
      ctx.font = 'bold 11px monospace';
      ctx.textAlign = 'right';
      ctx.fillText(clipText(ctx, valStr, w * 0.45), x + w, y);
      ctx.restore();
      y += 16;
    } else if (it.type === 'text') {
      const txt = (typeof tv === 'object' ? (tv?.v ?? tv?.t) : tv) ?? it.t ?? it.v ?? '';
      const sz = it.sz === 'lg' ? 16 : it.sz === 'sm' ? 10 : 12;
      ctx.save();
      ctx.fillStyle = gcolor8ToCss((typeof tv === 'object' ? tv?.c : null) ?? it.c ?? 0xff, fp.color);
      ctx.font = `${it.bold ? 'bold ' : ''}${sz}px sans-serif`;
      ctx.textBaseline = 'top';
      ctx.textAlign = it.align || (fp.round ? 'center' : 'left');
      const tx = ctx.textAlign === 'center' ? x + w / 2 : ctx.textAlign === 'right' ? x + w : x;
      ctx.fillText(clipText(ctx, txt, w), tx, y);
      ctx.restore();
      y += sz + 5;
    } else if (it.type === 'divider') {
      ctx.save();
      ctx.strokeStyle = fp.color ? '#555555' : fg;
      ctx.lineWidth = 1;
      if (Array.isArray(it.d)) setDashSafe(ctx, it.d);
      ctx.beginPath(); ctx.moveTo(x, y + 2.5); ctx.lineTo(x + w, y + 2.5); ctx.stroke();
      setDashSafe(ctx, []);
      ctx.restore();
      y += 6;
    } else if (it.type === 'footer') {
      const txt = (typeof tv === 'object' ? tv?.v : tv) ?? it.t ?? it.v ?? '';
      const fy = fp.h - (fp.round ? 24 : 16);
      ctx.save();
      ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
      ctx.font = '10px sans-serif';
      ctx.textBaseline = 'top';
      ctx.textAlign = 'center';
      ctx.fillText(clipText(ctx, txt, safeBounds(fp, fy, 12).w), fp.w / 2, fy);
      ctx.restore();
    }
  }
  return y;
}

function renderMenuScreen(ctx, schema, vals, fp, selectedIdx, fg, bg, iconCache, hitboxes) {
  const rows = Array.isArray(schema?.rows) ? schema.rows : [];
  let y = fp.round ? 14 : 0;

  const title = vals?.t?.header ?? schema?.title ?? 'BTGW';
  const hdrH = 20;
  const hsb = safeBounds(fp, y, hdrH);
  ctx.save();
  ctx.fillStyle = gcolor8ToCss(schema?.hdr_bg ?? 0xc3, fp.color);
  if (fp.round) {
    roundRectPath(ctx, hsb.x, y, hsb.w, hdrH, 8);
    ctx.fill();
  } else {
    ctx.fillRect(0, y, fp.w, hdrH);
  }
  ctx.fillStyle = gcolor8ToCss(schema?.hdr_fg ?? 0xff, fp.color);
  ctx.font = 'bold 12px sans-serif';
  ctx.textBaseline = 'middle';
  ctx.textAlign = fp.round ? 'center' : 'left';
  ctx.fillText(clipText(ctx, title, hsb.w - 8), fp.round ? fp.w / 2 : hsb.x + 4, y + hdrH / 2);
  ctx.restore();
  y += hdrH + 4;

  const rowH = fp.w <= 150 ? 34 : 38;
  const visCount = Math.max(1, Math.floor((fp.h - y - (fp.round ? 18 : 4)) / rowH));
  const sel = clamp(Number(selectedIdx) || 0, 0, Math.max(0, rows.length - 1));
  const scroll = rows.length > visCount ? clamp(sel - Math.floor(visCount / 2), 0, rows.length - visCount) : 0;

  for (let i = scroll; i < Math.min(rows.length, scroll + visCount); i++) {
    const raw = rows[i] || {};
    const ov = vals?.r?.[raw.id] || vals?.r?.[String(i)] || {};
    const rTitle = ov.title ?? ov.t ?? raw.title ?? raw.t ?? `Item ${i + 1}`;
    const rSub = ov.sub ?? ov.s ?? raw.sub ?? raw.s ?? '';
    const rBadge = ov.badge ?? ov.bg ?? raw.badge ?? '';
    const rBadgeCol = ov.badge_col ?? ov.bc ?? raw.badge_col ?? 0xcf;
    const rIcon = ov.icon ?? ov.i ?? raw.icon ?? 0;
    const isSel = i === sel;

    const sb = safeBounds(fp, y, rowH);
    const hlBg = gcolor8ToCss(schema?.hl_bg ?? (fp.color ? 0xc3 : 0xff), fp.color);
    const rowFg = isSel ? (fp.color ? '#ffffff' : (hlBg === '#ffffff' ? '#000000' : '#ffffff')) : fg;
    const rowSubFg = isSel ? rowFg : (fp.color ? '#aaaaaa' : fg);

    ctx.save();
    if (isSel) {
      ctx.fillStyle = hlBg;
      if (fp.round) {
        roundRectPath(ctx, sb.x - 2, y, sb.w + 4, rowH - 2, 6);
        ctx.fill();
      } else {
        ctx.fillRect(0, y, fp.w, rowH - 1);
      }
    } else {
      ctx.strokeStyle = fp.color ? '#333333' : fg;
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(sb.x, y + rowH - 0.5); ctx.lineTo(sb.x + sb.w, y + rowH - 0.5); ctx.stroke();
    }

    let tx = sb.x + 2;
    let tw = sb.w - 4;
    if (Number(rIcon) > 0) {
      drawIcon(ctx, rIcon, tx, y + Math.floor((rowH - 24) / 2), rowFg, iconCache);
      tx += 28;
      tw -= 28;
    }

    if (rBadge) {
      ctx.font = 'bold 10px monospace';
      const bText = String(rBadge);
      const bw = Math.min(54, (typeof ctx.measureText === 'function' ? Math.ceil(ctx.measureText(bText).width) : bText.length * 6) + 8);
      const bx = sb.x + sb.w - bw - 2;
      const by = y + Math.floor((rowH - 16) / 2);
      ctx.fillStyle = isSel ? rowFg : gcolor8ToCss(rBadgeCol, fp.color);
      roundRectPath(ctx, bx, by, bw, 16, 4);
      ctx.fill();
      ctx.fillStyle = isSel ? hlBg : (fp.color ? '#000000' : (gcolor8ToCss(rBadgeCol, false) === '#ffffff' ? '#000000' : '#ffffff'));
      ctx.textBaseline = 'middle';
      ctx.textAlign = 'center';
      ctx.fillText(clipText(ctx, bText, bw - 4), bx + bw / 2, by + 8);
      tw -= bw + 6;
    }

    ctx.fillStyle = rowFg;
    ctx.font = 'bold 12px sans-serif';
    ctx.textBaseline = 'top';
    ctx.textAlign = 'left';
    ctx.fillText(clipText(ctx, rTitle, Math.max(20, tw)), tx, y + (rSub ? 4 : 11));
    if (rSub) {
      ctx.fillStyle = rowSubFg;
      ctx.font = '10px sans-serif';
      ctx.fillText(clipText(ctx, rSub, Math.max(20, tw)), tx, y + 19);
    }
    ctx.restore();

    hitboxes.push({
      x: fp.round ? sb.x : 0,
      y,
      w: fp.round ? sb.w : fp.w,
      h: rowH,
      kind: 'row',
      id: raw.id ?? String(i),
      index: i,
      target: raw.target || raw.path || null,
    });
    y += rowH;
  }
}

function renderHomeDeck(ctx, homeItems, fp, selectedIdx, fg, bg, iconCache, hitboxes) {
  const items = Array.isArray(homeItems) ? homeItems : [];
  let y = fp.round ? 14 : 2;
  const hsb = safeBounds(fp, y, 18);

  ctx.save();
  ctx.fillStyle = gcolor8ToCss(0xc3, fp.color);
  if (fp.round) {
    roundRectPath(ctx, hsb.x, y, hsb.w, 18, 7);
    ctx.fill();
  } else {
    ctx.fillRect(0, 0, fp.w, 18);
  }
  ctx.fillStyle = '#ffffff';
  ctx.font = 'bold 11px sans-serif';
  ctx.textBaseline = 'middle';
  ctx.textAlign = fp.round ? 'center' : 'left';
  ctx.fillText(`BTGW Deck (${items.length})`, fp.round ? fp.w / 2 : 6, (fp.round ? y : 0) + 9);
  ctx.restore();
  y = (fp.round ? y : 0) + 22;

  if (!items.length) {
    ctx.fillStyle = fg;
    ctx.font = '11px sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText('No widgets in deck', fp.w / 2, fp.h / 2);
    return;
  }

  const sel = clamp(Number(selectedIdx) || 0, 0, items.length - 1);
  const sizeH = (w) => {
    const sz = w?.schema?.size || w?.size || 'compact';
    if (sz === 'graph') return fp.w <= 150 ? 64 : 76;
    if (sz === 'cards') return 54;
    if (sz === 'bar') return 46;
    return 36;
  };

  let scrollIdx = 0;
  let acc = 0;
  const availH = fp.h - y - (fp.round ? 18 : 4);
  for (let i = sel; i >= 0; i--) {
    const h = sizeH(items[i]) + 4;
    if (acc + h > availH && i < sel) break;
    acc += h;
    scrollIdx = i;
  }

  for (let i = scrollIdx; i < items.length && y < fp.h - (fp.round ? 16 : 4); i++) {
    const w = items[i];
    const wh = sizeH(w);
    const sb = safeBounds(fp, y, wh);
    const isSel = i === sel;
    ctx.save();
    ctx.strokeStyle = isSel ? gcolor8ToCss(0xcf, fp.color) : (fp.color ? '#444444' : fg);
    ctx.lineWidth = isSel ? 2 : 1;
    roundRectPath(ctx, sb.x + 0.5, y + 0.5, sb.w - 1, wh - 1, 5);
    ctx.stroke();
    if (isSel) {
      ctx.fillStyle = gcolor8ToCss(0xcf, fp.color);
      ctx.fillRect(sb.x + 1, y + 4, 3, wh - 8);
    }

    const els = Array.isArray(w?.schema?.items) ? w.schema.items : [];
    if (els.length) {
      renderElementsList(ctx, els, w.vals || {}, fp, y + 4, wh - 6, fg, bg, iconCache, [], w.target);
    } else {
      let tx = sb.x + 7;
      if (Number(w.schema?.icon || w.icon) > 0) {
        drawIcon(ctx, w.schema?.icon || w.icon, tx, y + Math.floor((wh - 24) / 2), fg, iconCache);
        tx += 28;
      }
      ctx.fillStyle = fg;
      ctx.font = 'bold 11px sans-serif';
      ctx.textBaseline = 'top';
      ctx.textAlign = 'left';
      ctx.fillText(clipText(ctx, w.schema?.title || w.wid, sb.w - (tx - sb.x) - 6), tx, y + 5);
      const vTxt = w.vals?.t?.val ?? w.vals?.t?.main ?? w.target ?? '';
      ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
      ctx.font = '10px monospace';
      ctx.fillText(clipText(ctx, vTxt, sb.w - (tx - sb.x) - 6), tx, y + 19);
    }
    ctx.restore();

    hitboxes.push({
      x: sb.x,
      y,
      w: sb.w,
      h: wh,
      kind: 'widget',
      id: `${w.mod}/${w.wid}`,
      index: i,
      target: w.target || `/${w.mod}`,
    });
    y += wh + 4;
  }
}

function renderModalOverlay(ctx, modal, fp, fg, bg, hitboxes) {
  if (!modal || typeof modal !== 'object') return;
  const kind = modal.kind || 'confirm';
  const railW = 26;
  const pad = fp.round ? 16 : 6;
  const bx = pad;
  const by = pad;
  const bw = fp.w - pad * 2;
  const bh = fp.h - pad * 2;

  ctx.save();
  ctx.fillStyle = bg;
  roundRectPath(ctx, bx, by, bw, bh, 8);
  ctx.fill();
  ctx.strokeStyle = fg;
  ctx.lineWidth = 2;
  ctx.stroke();

  const rx = bx + bw - railW;
  ctx.fillStyle = gcolor8ToCss(0xc3, fp.color);
  roundRectPath(ctx, rx, by + 2, railW - 2, bh - 4, 5);
  ctx.fill();

  const railButtons = kind === 'adjust'
    ? [{ sym: '+', act: 'up', y: by + bh * 0.22 }, { sym: '✓', act: 'select', y: by + bh * 0.5 }, { sym: '−', act: 'down', y: by + bh * 0.78 }]
    : [{ sym: '✓', act: 'select', y: by + bh * 0.34 }, { sym: '✕', act: 'back', y: by + bh * 0.68 }];

  ctx.fillStyle = '#ffffff';
  ctx.font = 'bold 14px sans-serif';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  for (const b of railButtons) {
    ctx.fillText(b.sym, rx + (railW - 2) / 2, b.y);
    hitboxes.push({ x: rx, y: b.y - 16, w: railW, h: 32, kind: 'modal_btn', id: b.act });
  }

  const contentW = bw - railW - 14;
  const cx = bx + 8;
  ctx.fillStyle = fg;
  ctx.textAlign = 'left';
  ctx.textBaseline = 'top';
  ctx.font = 'bold 12px sans-serif';
  ctx.fillText(clipText(ctx, modal.title || (kind === 'adjust' ? 'Adjust' : 'Confirm'), contentW), cx, by + 10);

  if (kind === 'adjust') {
    const val = Number(modal.val ?? 0);
    const min = Number(modal.min ?? 0);
    const max = Number(modal.max ?? 100);
    const unit = modal.unit ? ` ${modal.unit}` : '';
    ctx.font = 'bold 22px monospace';
    ctx.fillText(`${val}${unit}`, cx, by + 34);
    const pct = max > min ? clamp(((val - min) / (max - min)) * 100, 0, 100) : 0;
    const ty = by + 68;
    ctx.strokeStyle = fg;
    ctx.lineWidth = 1;
    roundRectPath(ctx, cx + 0.5, ty + 0.5, contentW - 1, 14, 3);
    ctx.stroke();
    ctx.fillStyle = gcolor8ToCss(0xcc, fp.color);
    const fw = Math.round(((contentW - 4) * pct) / 100);
    if (fw > 0) {
      roundRectPath(ctx, cx + 2, ty + 2, fw, 10, 2);
      ctx.fill();
    }
    if (modal.sub) {
      ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
      ctx.font = '10px sans-serif';
      ctx.fillText(clipText(ctx, modal.sub, contentW), cx, ty + 22);
    }
  } else {
    ctx.font = '11px sans-serif';
    const msg = String(modal.msg || modal.text || 'Proceed?');
    const words = msg.split(/\s+/);
    let line = '';
    let ly = by + 32;
    for (const word of words) {
      const test = line ? `${line} ${word}` : word;
      if (typeof ctx.measureText === 'function' && ctx.measureText(test).width > contentW && line) {
        ctx.fillText(line, cx, ly);
        ly += 14;
        line = word;
      } else {
        line = test;
      }
    }
    if (line) ctx.fillText(line, cx, ly);
  }
  ctx.restore();
}

function renderToastOverlay(ctx, toast, fp) {
  if (!toast || !toast.text) return;
  const h = 22;
  const y = fp.h - h - (fp.round ? 22 : 8);
  const sb = safeBounds(fp, y, h);
  ctx.save();
  ctx.fillStyle = gcolor8ToCss(0xff, fp.color);
  roundRectPath(ctx, sb.x, y, sb.w, h, 8);
  ctx.fill();
  ctx.strokeStyle = '#000000';
  ctx.lineWidth = 1.5;
  ctx.stroke();
  ctx.fillStyle = '#000000';
  ctx.font = 'bold 11px sans-serif';
  ctx.textBaseline = 'middle';
  ctx.textAlign = 'center';
  ctx.fillText(clipText(ctx, toast.text, sb.w - 10), sb.x + sb.w / 2, y + h / 2);
  ctx.restore();
}

export function renderPuiScreen(ctx, state = {}, faceplate = FACEPLATES.emery, opts = {}) {
  const fp = typeof faceplate === 'string' ? (FACEPLATES[faceplate] || FACEPLATES.emery) : (faceplate || FACEPLATES.emery);
  const iconCache = opts.iconCache || state.iconCache || null;
  const graphView = opts.graphView || state.graphView || null;
  const hitboxes = [];

  const screen = state.screen || null;
  const schema = screen?.schema || {};
  const vals = screen?.vals || {};
  const bg = gcolor8ToCss(schema.bg ?? 0xc0, fp.color);
  const fg = gcolor8ToCss(schema.fg ?? (bg === '#ffffff' ? 0xc0 : 0xff), fp.color);

  ctx.save();
  if (typeof ctx.clearRect === 'function') ctx.clearRect(0, 0, fp.w, fp.h);

  if (fp.round) {
    ctx.beginPath();
    ctx.arc(fp.w / 2, fp.h / 2, Math.min(fp.w, fp.h) / 2, 0, Math.PI * 2);
    ctx.clip();
  }

  ctx.fillStyle = bg;
  ctx.fillRect(0, 0, fp.w, fp.h);

  const mode = state.mode || (schema.kind === 'menu' ? 'menu' : 'screen');
  if (mode === 'home') {
    renderHomeDeck(ctx, state.homeItems || [], fp, state.selectedIdx || 0, fg, bg, iconCache, hitboxes);
  } else if (schema.kind === 'menu') {
    renderMenuScreen(ctx, schema, vals, fp, state.selectedIdx || 0, fg, bg, iconCache, hitboxes);
  } else if (schema.kind === 'adjust' || schema.kind === 'confirm') {
    renderModalOverlay(ctx, { ...schema, ...(vals.modal || {}) }, fp, fg, bg, hitboxes);
  } else {
    const items = Array.isArray(schema.items) ? schema.items : (Array.isArray(schema.widgets) ? schema.widgets : []);
    const startY = fp.round ? 14 : 4;
    if (items.length) {
      renderElementsList(ctx, items, vals, fp, startY, fp.h - startY - (fp.round ? 16 : 4), fg, bg, iconCache, hitboxes, screen?.path || null, graphView);
    } else {
      ctx.fillStyle = fg;
      ctx.font = 'bold 12px sans-serif';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      ctx.fillText(schema.title || 'Pebble UI Ready', fp.w / 2, fp.h / 2 - 8);
      ctx.font = '10px sans-serif';
      ctx.fillStyle = fp.color ? '#aaaaaa' : fg;
      ctx.fillText(`${fp.name} ${fp.w}×${fp.h}`, fp.w / 2, fp.h / 2 + 10);
    }
  }

  if (state.modal) renderModalOverlay(ctx, state.modal, fp, fg, bg, hitboxes);
  if (state.toast) renderToastOverlay(ctx, state.toast, fp);

  if (fp.round) {
    ctx.strokeStyle = fp.color ? '#333333' : fg;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(fp.w / 2, fp.h / 2, Math.min(fp.w, fp.h) / 2 - 0.5, 0, Math.PI * 2);
    ctx.stroke();
  }

  ctx.restore();
  return { hitboxes, width: fp.w, height: fp.h, round: fp.round, color: fp.color };
}

/* ---- 8. Scoped Window CSS ------------------------------------------------- */

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.pui-win { display: flex; flex-direction: column; height: 100%; overflow: hidden; background: var(--bg); color: var(--fg); font-size: 12px; }
.pui-bar-host { flex: 0 0 auto; }
.pui-status-pill { display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px; border: 1px solid var(--border); font-size: 11px; white-space: nowrap; color: var(--fg); }
.pui-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--dim); flex: 0 0 auto; }
.pui-status-pill.ok .pui-dot { background: #4fd07f; }
.pui-status-pill.warn .pui-dot { background: #e5c07b; }
.pui-body { flex: 1 1 auto; min-height: 0; display: flex; flex-direction: row; overflow: hidden; }
.pui-sim-pane { flex: 0 0 auto; display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 8px; padding: 12px 16px; border-right: 1px solid var(--border); background: var(--bg2, rgba(128,128,128,0.04)); overflow: auto; }
.pui-sim-pane[hidden], .pui-grid-pane[hidden] { display: none; }
.pui-watch-wrap { display: inline-flex; align-items: center; gap: 6px; user-select: none; }
.pui-watch-wrap.vibe { animation: pui-vibe 0.28s linear 2; }
@keyframes pui-vibe { 0%,100% { transform: translateX(0); } 25% { transform: translateX(-3px); } 75% { transform: translateX(3px); } }
.pui-bezel { position: relative; padding: 14px; background: #191d24; border: 3px solid #3c4556; border-radius: 22px; box-shadow: 0 6px 18px rgba(0,0,0,0.45), inset 0 1px 0 rgba(255,255,255,0.08); display: flex; align-items: center; justify-content: center; }
.pui-bezel.round { border-radius: 50%; padding: 16px; }
.pui-canvas { display: block; image-rendering: pixelated; cursor: pointer; background: #000; border-radius: 4px; }
.pui-bezel.round .pui-canvas { border-radius: 50%; }
.pui-hw-col { display: flex; flex-direction: column; justify-content: center; gap: 14px; }
.pui-hw-btn { width: 22px; height: 34px; border-radius: 5px; border: 1px solid #4c566a; background: #262c38; color: #d8dee9; cursor: pointer; font-size: 11px; padding: 0; display: inline-flex; align-items: center; justify-content: center; }
.pui-hw-btn:hover { background: #343d4d; border-color: #61afef; }
.pui-hw-btn:active { transform: translateY(1px); }
.pui-sim-meta { font: 11px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; color: var(--dim); text-align: center; }
.pui-grid-pane { flex: 1 1 auto; min-width: 220px; min-height: 0; display: flex; flex-direction: column; overflow: hidden; }
.pui-grid-wrap { flex: 1 1 auto; min-height: 0; overflow: auto; }
.pui-grid-tbl tr.is-sel td { background: rgba(97,175,239,0.16); }
.pui-grid-tbl tr { cursor: pointer; }
.pui-insp, .pui-builder { display: flex; flex-direction: column; gap: 8px; font-size: 11.5px; min-width: 270px; }
.pui-insp-kv { display: grid; grid-template-columns: repeat(auto-fit, minmax(110px, 1fr)); gap: 6px; }
.pui-insp-card { border: 1px solid var(--border); border-radius: 5px; padding: 5px 7px; background: var(--bg2, transparent); }
.pui-insp-card b { display: block; font: 600 13px ui-monospace, monospace; margin-top: 2px; }
.pui-insp-log { max-height: 150px; overflow: auto; font: 10.5px/1.35 ui-monospace, monospace; border: 1px solid var(--border); border-radius: 4px; padding: 4px 6px; background: #0b0d11; color: #d8dee9; }
.pui-el-list { display: flex; flex-direction: column; gap: 4px; max-height: 220px; overflow: auto; }
.pui-el-row { display: flex; align-items: center; justify-content: space-between; gap: 6px; padding: 4px 6px; border: 1px solid var(--border); border-radius: 4px; cursor: pointer; }
.pui-el-row.is-sel { border-color: #61afef; background: rgba(97,175,239,0.14); }
.pui-el-tag { font: 600 10px ui-monospace, monospace; padding: 1px 4px; border-radius: 3px; border: 1px solid var(--border); color: var(--dim); }
.pui-dlg-form { display: flex; flex-direction: column; gap: 8px; min-width: 280px; }
.pui-dlg-row { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
.pui-dlg-row input, .pui-dlg-row select, .pui-dlg-form textarea { font: inherit; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 4px; padding: 3px 6px; min-width: 140px; }
.pui-dlg-form textarea { font: 11px ui-monospace, monospace; width: 100%; min-height: 200px; resize: vertical; }
.pui-dlg-sec { font-size: 10.5px; text-transform: uppercase; letter-spacing: .04em; color: var(--dim); border-top: 1px solid var(--border); padding-top: 6px; margin-top: 2px; }
.pui-dlg-actions { display: flex; justify-content: flex-end; gap: 6px; margin-top: 4px; }
body[data-kbd] .pui-win :focus-visible,
body[data-kbd] .pui-builder :focus-visible,
body[data-kbd] .pui-insp :focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; }
.pui-win [data-nav-editing],
.pui-builder [data-nav-editing],
.pui-insp [data-nav-editing] { outline: 2px solid var(--accent, #56b4e9) !important; outline-offset: 1px; }
body[data-kbd] .pui-grid-tbl tr[data-row-key]:focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: -2px; background: rgba(79,208,127,0.14); }
body[data-kbd] .pui-el-row:focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; border-color: var(--green, #4fd07f); }
body[data-kbd] .pui-canvas:focus-visible,
.pui-canvas[data-nav-active] { outline: 2px solid var(--green, #4fd07f); outline-offset: 2px; }
@media (max-width: 767px) {
  .pui-body { flex-direction: column; }
  .pui-sim-pane { border-right: none; border-bottom: 1px solid var(--border); padding: 8px; }
}
`;
  document.head.appendChild(st);
}

function releaseStyle() {
  styleUsers = Math.max(0, styleUsers - 1);
  if (styleUsers === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}

/* ---- 9. Main Pebble UI Manager, Builder & Watch Simulator Window ---------- */

export class PebbleUiWindow {
  constructor(el, app, saved = null) {
    acquireStyle();
    this.el = el;
    this.app = app;
    this.ws = app.ws;
    this.ui = app.ui || {};
    this.bus = app.bus?.owner ? app.bus.owner() : null;
    this._offs = [];
    this._boundOffs = [];
    this._disposed = false;
    this._homeGen = 0;

    const prefs = this._loadPrefs();
    this.faceplateId = saved?.faceplate || prefs.faceplate || 'emery';
    if (!FACEPLATES[this.faceplateId]) this.faceplateId = 'emery';
    this.showSim = saved?.showSim ?? prefs.showSim ?? true;
    this.showGrid = saved?.showGrid ?? prefs.showGrid ?? true;

    this.cache = new PuiClientCache();
    this.layout = saved?.layout || makeDefaultLayout();
    this.builderScreenIdx = 0;
    this.builderElemIdx = -1;
    this.servicesCatalog = null;
    this._compiledBindings = [];

    this.mode = saved?.mode || 'home';
    this.currentPath = saved?.path || '/';
    this.navStack = [];
    this.selectedIdx = 0;
    this.homeItems = [];
    this.widgetsCatalog = [];
    this.mounts = [];
    this.selectedGridKey = null;
    this.bleStatus = { ble_registered: false, ble_peer: '', ble_mtu: 0, ble_rx_msgs: 0, ble_tx_msgs: 0 };
    this.modal = null;
    this.toast = null;
    this._toastTimer = 0;
    this._vibeTimer = 0;
    this._hitboxes = [];
    this._eventLog = [];
    this._dialogs = [];
    this.graphView = { zoom: 1, pan: 0, live: true, soloSeries: -1, showYLines: true };

    this._buildDom();
    this._initPanels();
    this._initGrid();
    this._initMenuBar();
    this._wireDom();
    this._wireEvents();
    this._syncLayout();
    this._renderCanvas();
    this._refreshAll();
  }

  get faceplate() {
    return FACEPLATES[this.faceplateId] || FACEPLATES.emery;
  }

  _loadPrefs() {
    try {
      const raw = typeof localStorage !== 'undefined' ? localStorage.getItem(PREF_KEY) : null;
      return raw ? JSON.parse(raw) : {};
    } catch { return {}; }
  }

  _savePrefs() {
    try {
      if (typeof localStorage !== 'undefined') {
        localStorage.setItem(PREF_KEY, JSON.stringify({
          faceplate: this.faceplateId,
          showSim: this.showSim,
          showGrid: this.showGrid,
        }));
      }
    } catch { /* ignore quota */ }
  }

  _buildDom() {
    this.el.innerHTML = `
      <div class="pui-win">
        <div class="pui-bar-host"></div>
        <div class="pui-body">
          <div class="pui-sim-pane">
            <div class="pui-watch-wrap">
              <div class="pui-hw-col">
                <button type="button" class="pui-hw-btn" data-hw="back" title="Back button">←</button>
              </div>
              <div class="pui-bezel">
                <canvas class="pui-canvas" tabindex="0" role="application" aria-label="Pebble Watch Simulator Preview" width="200" height="228"></canvas>
              </div>
              <div class="pui-hw-col">
                <button type="button" class="pui-hw-btn" data-hw="up" title="Up button">▲</button>
                <button type="button" class="pui-hw-btn" data-hw="select" title="Select button">●</button>
                <button type="button" class="pui-hw-btn" data-hw="down" title="Down button">▼</button>
              </div>
            </div>
            <div class="pui-sim-meta"></div>
          </div>
          <div class="pui-grid-pane">
            <div class="table-wrap pui-grid-wrap">
              <table class="grid pui-grid-tbl"><thead></thead><tbody></tbody></table>
            </div>
          </div>
        </div>
      </div>`;
    this._barHost = this.el.querySelector('.pui-bar-host');
    this._simPane = this.el.querySelector('.pui-sim-pane');
    this._gridPane = this.el.querySelector('.pui-grid-pane');
    this._watchWrap = this.el.querySelector('.pui-watch-wrap');
    this._bezel = this.el.querySelector('.pui-bezel');
    this._canvas = this.el.querySelector('.pui-canvas');
    this._simMeta = this.el.querySelector('.pui-sim-meta');
    this._table = this.el.querySelector('.pui-grid-tbl');
    this._tbody = this._table?.querySelector('tbody');

    this._statusPill = document.createElement('span');
    this._statusPill.className = 'pui-status-pill';
    this._statusPill.innerHTML = '<span class="pui-dot"></span><span class="pui-st-txt">BLE: — · Cache 100% · Emery</span>';
  }

  _initPanels() {
    this._inspEl = document.createElement('div');
    this._inspEl.className = 'pui-insp';
    this._inspEl.innerHTML = `
      <div class="pui-insp-kv" data-k="kv"></div>
      <div class="dim">Recent PUI Events &amp; Cache Activity</div>
      <div class="pui-insp-log" data-k="log"></div>`;

    this._builderEl = document.createElement('div');
    this._builderEl.className = 'pui-builder';
    this._builderEl.innerHTML = `
      <label class="pui-dlg-row"><span>Screen</span><select data-k="b-scr"></select></label>
      <div class="dim">Elements (click to select, double-click to edit)</div>
      <div class="pui-el-list" data-k="b-list"></div>`;

    this._builderEl.addEventListener('change', (e) => {
      if (e.target?.getAttribute?.('data-k') === 'b-scr') {
        this.builderScreenIdx = Math.max(0, Number(e.target.value) || 0);
        this.builderElemIdx = -1;
        this._previewBuilderScreen();
        this._renderBuilderPanel();
        this.menuBar?.sync();
      }
    });
    this._builderEl.addEventListener('click', (e) => {
      const row = e.target?.closest?.('[data-el-idx]');
      if (!row) return;
      this.builderElemIdx = Number(row.dataset.elIdx);
      this._renderBuilderPanel();
      this.menuBar?.sync();
    });
    this._builderEl.addEventListener('focusin', (e) => {
      const row = e.target?.closest?.('[data-el-idx]');
      if (!row) return;
      const idx = Number(row.dataset.elIdx);
      if (idx !== this.builderElemIdx) {
        this.builderElemIdx = idx;
        this._syncBuilderSelectionClasses();
        this.menuBar?.sync();
      }
    });
    this._builderEl.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const row = e.target?.closest?.('[data-el-idx]');
      if (!row) return;
      const idx = Number(row.dataset.elIdx);
      if (e.code === 'Space' || e.code === 'Enter' || e.code === 'NumpadEnter' || e.key === ' ' || e.key === 'Enter') {
        e.preventDefault();
        e.stopPropagation();
        this.builderElemIdx = idx;
        this._syncBuilderSelectionClasses();
        this._openElementDialog(this.builderElemIdx);
      } else if (e.code === 'ArrowDown' || e.code === 'ArrowUp' || e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        const rows = [...(this._builderEl.querySelectorAll?.('[data-el-idx]') || [])];
        const pos = rows.indexOf(row);
        const dir = (e.code === 'ArrowDown' || e.key === 'ArrowDown') ? 1 : -1;
        const next = rows[pos + dir];
        if (next) {
          e.preventDefault();
          e.stopPropagation();
          next.focus?.({ preventScroll: true });
        }
      }
    });
    this._builderEl.addEventListener('dblclick', (e) => {
      const row = e.target?.closest?.('[data-el-idx]');
      if (!row) return;
      this.builderElemIdx = Number(row.dataset.elIdx);
      this._openElementDialog(this.builderElemIdx);
    });

    if (typeof this.ui.createAdaptivePanel === 'function') {
      this.inspectorPanel = this.ui.createAdaptivePanel({
        id: 'pui-inspector-panel',
        title: 'Cache & BLE Inspector',
        content: this._inspEl,
        onOpen: () => { this._renderInspector(); this.menuBar?.sync(); },
        onClose: () => { this.menuBar?.sync(); },
      });
      this.builderPanel = this.ui.createAdaptivePanel({
        id: 'pui-builder-panel',
        title: 'UI Builder & Element Editor',
        content: this._builderEl,
        onOpen: () => { this._renderBuilderPanel(); this.menuBar?.sync(); },
        onClose: () => { this.menuBar?.sync(); },
      });
    } else {
      this.inspectorPanel = null;
      this.builderPanel = null;
    }
  }

  _initGrid() {
    const columns = [
      { key: 'type', label: 'Type', width: 82, get: (r) => r.type },
      { key: 'mod', label: 'Module', width: 96, get: (r) => r.mod },
      { key: 'path', label: 'ID / Path', width: 136, get: (r) => r.path },
      { key: 'title', label: 'Title', width: 140, get: (r) => r.title },
      { key: 'meta', label: 'Size / Icon', width: 96, get: (r) => r.meta },
      { key: 'status', label: 'Live Status', width: 120, get: (r) => r.status },
    ];
    this.columns = columns;
    if (typeof this.ui.createGrid === 'function' && this._table) {
      this.grid = this.ui.createGrid(this._table, {
        id: 'pebble_ui_tree',
        columns,
        defaultSort: { key: 'type', dir: 'asc' },
        onChange: () => { this._renderGrid(); this.menuBar?.sync(); },
      });
    } else {
      this.grid = null;
    }
  }

  _initMenuBar() {
    const colItems = this.grid?.columnsMenuItems ? this.grid.columnsMenuItems() : [];
    const viewItems = [
      { act: 'view:sim', label: 'Watch Simulator', check: true, keepOpen: true },
      { act: 'view:grid', label: 'Root Tree & Widget Grid', check: true, keepOpen: true },
      { act: 'view:inspector', label: 'Cache & BLE Inspector', check: true, keepOpen: true },
    ];
    if (this.inspectorPanel) viewItems.push(this.inspectorPanel.widgetItem('pui-inspector-inline'));
    if (colItems.length) viewItems.push('-', { sub: 'cols', label: 'Columns', items: colItems });
    viewItems.push('-', { act: 'custombar', label: 'Customize toolbar…' });

    const builderItems = [
      { act: 'builder:toggle', label: 'Element Editor Panel', check: true, keepOpen: true },
    ];
    if (this.builderPanel) builderItems.push(this.builderPanel.widgetItem('pui-builder-inline'));
    builderItems.push(
      '-',
      { act: 'builder:new-screen', label: 'New Screen…', icon: 'new' },
      { act: 'builder:add-elem', label: 'Add Element…' },
      { act: 'builder:edit-elem', label: 'Edit Selected Element…' },
      { act: 'builder:up', label: 'Move Element Up' },
      { act: 'builder:down', label: 'Move Element Down' },
      { act: 'builder:rm-elem', label: 'Remove Element', danger: true },
      '-',
      { act: 'builder:sources', label: 'Refresh Data Sources (sys.services)' },
      { act: 'builder:json', label: 'Edit Raw Layout JSON…' },
    );

    const menus = [
      {
        id: 'file',
        label: 'File',
        title: 'Save, load, import, export, and push JSON layouts live',
        items: [
          { act: 'file:load', label: 'Load from Board', icon: 'download' },
          { act: 'file:save', label: 'Save to Board', icon: 'save' },
          '-',
          { act: 'file:import', label: 'Import JSON…', icon: 'upload' },
          { act: 'file:export', label: 'Export JSON…', icon: 'download' },
          '-',
          { act: 'file:push', label: 'Push to Watch Live', icon: 'run' },
        ],
      },
      {
        id: 'watch',
        label: 'Watch',
        title: 'Faceplate, watch navigation, cache, and hardware tests',
        items: [
          { group: 'Faceplate' },
          ...Object.values(FACEPLATES).map((fp) => ({
            act: `fp:${fp.id}`,
            label: fp.label,
            radio: 'faceplate',
            value: fp.id,
            keepOpen: true,
          })),
          '-',
          { act: 'watch:home', label: 'Home Deck', icon: 'tabs' },
          { act: 'watch:root', label: 'Root Menu (/)', icon: 'sidebar' },
          { act: 'watch:back', label: 'Back' },
          '-',
          { act: 'watch:clear-cache', label: 'Clear Watch Cache', danger: true },
          { act: 'watch:toast', label: 'Send Test Toast' },
          { act: 'watch:vibe', label: 'Send Test Vibe' },
        ],
      },
      {
        id: 'deck',
        label: 'Deck',
        title: 'Relocatable main-page widget deck',
        items: [
          { act: 'deck:add', label: 'Add Widget…', icon: 'new' },
          { act: 'deck:up', label: 'Move Selected Up' },
          { act: 'deck:down', label: 'Move Selected Down' },
          { act: 'deck:remove', label: 'Remove Selected', danger: true },
          '-',
          { act: 'deck:save', label: 'Save Deck to Board', icon: 'save' },
          { act: 'deck:reload', label: 'Reload Deck' },
        ],
      },
      {
        id: 'builder',
        label: 'Builder',
        title: 'Visual JSON UI Builder & Data-Source Selector',
        items: builderItems,
      },
      {
        id: 'graph',
        label: 'Graph',
        title: 'Live graph overlays and Y-axis reference lines',
        items: [
          { act: 'graph:add-yline', label: 'Add Demo Y-Line…' },
          { act: 'graph:rm-yline', label: 'Remove Y-Line…' },
          '-',
          { act: 'graph:demo-patch', label: 'Push Demo Patch', icon: 'run' },
        ],
      },
      {
        id: 'view',
        label: 'View',
        title: 'Panes, inspector, columns, and toolbar',
        items: viewItems,
      },
    ];

    const opts = {
      id: WIN_ID,
      prefKey: 'pebbleUiBar',
      menus,
      slots: { status: this._statusPill },
      slotMeta: [{ id: 'status', label: 'Pebble status pill', face: 'BLE · Cache · Emery' }],
      defaultLayout: { left: ['m:file', 'm:watch', 'm:deck', 'm:builder', 'm:graph', 'm:view'], center: [], right: ['status'] },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._menuStates(),
      onAction: (act) => this._onMenuAction(act),
    };
    if (typeof this.ui.createMenuBar === 'function') {
      this.menuBar = this.ui.createMenuBar(opts);
      this._barHost?.replaceChildren?.(this.menuBar.el);
      this.menuBar.sync();
    } else {
      this.menuBar = null;
    }
    this._disposeHints = this.ui?.registerHints?.(WIN_ID, () => this._getHints()) || null;
  }

  _activeGraphInfo() {
    if (this.mode !== 'screen') return null;
    const scr = this.cache.screens.get(this.currentPath);
    const gSchema = scr ? findGraphSchema(scr.schema, null) : null;
    if (!gSchema) return null;
    const gVal = scr?.vals?.g?.[gSchema.id] || {};
    const baseLen = Array.isArray(gSchema.series) ? gSchema.series.length : 0;
    const valLen = Array.isArray(gVal.series) ? gVal.series.length : 0;
    const yLines = Array.isArray(gVal.y_lines) ? gVal.y_lines : (Array.isArray(gSchema.y_lines) ? gSchema.y_lines : []);
    return {
      screen: scr,
      gSchema,
      gVal,
      seriesCount: Math.min(MAX_SERIES, Math.max(baseLen, valLen)),
      yLineCount: yLines.length,
    };
  }

  _resetGraphView() {
    this.graphView = { zoom: 1, pan: 0, live: true, soloSeries: -1, showYLines: true };
  }

  zoomGraph(factor) {
    if (!this._activeGraphInfo()) return false;
    const next = clamp(Math.round(this.graphView.zoom * factor * 100) / 100, 1, 8);
    this.graphView.zoom = next;
    if (next <= 1) {
      this.graphView.pan = 0;
      this.graphView.live = true;
    }
    this._renderCanvas();
    this.ui?.refreshHints?.();
    return true;
  }

  panGraph(delta) {
    if (!this._activeGraphInfo()) return false;
    if (delta > 0) {
      this.graphView.live = false;
      this.graphView.pan = clamp(Math.round((this.graphView.pan + delta) * 100) / 100, 0, 1);
    } else {
      this.graphView.pan = clamp(Math.round((this.graphView.pan + delta) * 100) / 100, 0, 1);
      if (this.graphView.pan <= 0) this.graphView.live = true;
    }
    this._renderCanvas();
    this.ui?.refreshHints?.();
    return true;
  }

  toggleGraphLive() {
    if (!this._activeGraphInfo()) return false;
    if (!this.graphView.live || this.graphView.pan > 0) {
      this.graphView.live = true;
      this.graphView.pan = 0;
    } else {
      this.graphView.live = false;
    }
    this._renderCanvas();
    this.ui?.refreshHints?.();
    return true;
  }

  toggleGraphYChannel() {
    const info = this._activeGraphInfo();
    if (!info) return false;
    if (info.seriesCount > 1) {
      const next = this.graphView.soloSeries + 1;
      this.graphView.soloSeries = next >= info.seriesCount ? -1 : next;
    } else {
      this.graphView.showYLines = !this.graphView.showYLines;
    }
    this._renderCanvas();
    this.ui?.refreshHints?.();
    return true;
  }

  _graphYChannelLabel() {
    const info = this._activeGraphInfo();
    if (!info) return 'Y-channels';
    if (info.seriesCount > 1) {
      return this.graphView.soloSeries < 0
        ? 'Y-ch: All'
        : `Y-ch: ${this.graphView.soloSeries + 1}/${info.seriesCount}`;
    }
    return this.graphView.showYLines ? 'Y-lines: on' : 'Y-lines: off';
  }

  _handleGraphKey(e) {
    if (e.altKey || e.ctrlKey || e.metaKey) return false;
    if (!this._activeGraphInfo()) return false;
    const k = e.key || '';
    const c = e.code || '';
    if (k === '+' || k === '=' || c === 'Equal' || c === 'NumpadAdd') return this.zoomGraph(2);
    if (k === '-' || k === '_' || c === 'Minus' || c === 'NumpadSubtract') return this.zoomGraph(0.5);
    if (k === '[' || c === 'BracketLeft') return this.panGraph(0.2);
    if (k === ']' || c === 'BracketRight') return this.panGraph(-0.2);
    if (k === 'f' || k === 'F' || c === 'KeyF') return this.toggleGraphLive();
    if (k === 'y' || k === 'Y' || c === 'KeyY') return this.toggleGraphYChannel();
    return false;
  }

  _isWatchFocused() {
    if (!this._canvas) return false;
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    return ae === this._canvas || !!this._canvas.getAttribute?.('data-nav-active') || this._canvas.hasAttribute?.('data-nav-active');
  }

  _leaveWatchPreview() {
    this._canvas?.removeAttribute?.('data-nav-active');
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    if (ae === this._canvas) this._canvas?.blur?.();
    this.ui?.refreshHints?.();
  }

  _handleWatchKey(e) {
    if (e.altKey || e.ctrlKey || e.metaKey) return false;
    if (this._handleGraphKey(e)) return true;
    const k = e.key || '';
    const c = e.code || '';
    if (k === 'ArrowUp' || c === 'ArrowUp' || c === 'KeyK') {
      this.handleHardwareButton('up');
      return true;
    }
    if (k === 'ArrowDown' || c === 'ArrowDown' || c === 'KeyJ') {
      this.handleHardwareButton('down');
      return true;
    }
    if (k === 'Enter' || c === 'Enter' || c === 'NumpadEnter' || k === ' ' || c === 'Space') {
      this.handleHardwareButton('select');
      return true;
    }
    if (k === 'Backspace' || c === 'Backspace') {
      this.handleHardwareButton('back');
      return true;
    }
    if (k === 'Escape' || c === 'Escape') {
      this._leaveWatchPreview();
      return true;
    }
    return false;
  }

  _getHints() {
    const hasGraph = !!this._activeGraphInfo();
    if (this._isWatchFocused()) {
      if (hasGraph) {
        return [
          { keys: '+ / -', label: 'zoom' },
          { keys: '[ / ]', label: 'pan' },
          { keys: 'f', label: this.graphView.live ? 'pause live' : 'live' },
          { keys: 'y', label: this._graphYChannelLabel() },
          { keys: '↑↓ / Enter / Bksp', label: 'watch nav' },
          { keys: 'Esc', label: 'leave preview' },
          { keys: 'Alt+HJKL', label: 'focus window' },
        ];
      }
      return [
        { keys: '↑ / ↓', label: 'watch up/down' },
        { keys: 'Enter', label: 'select' },
        { keys: 'Bksp', label: 'back' },
        { keys: 'Esc', label: 'leave preview' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    if (hasGraph) {
      return [
        { keys: 'H/J/K/L', label: 'controls & rows' },
        { keys: 'Space / Enter', label: 'select / open' },
        { keys: '+/- [ ] f y', label: 'graph zoom/pan/ch' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    return [
      { keys: 'H/J/K/L', label: 'controls & rows' },
      { keys: 'Space / Enter', label: 'select / open' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ];
  }

  _activeBuilderScreen() {
    const scrs = Array.isArray(this.layout?.screens) ? this.layout.screens : [];
    return scrs[this.builderScreenIdx] || scrs[0] || null;
  }

  _activeBuilderElements() {
    const scr = this._activeBuilderScreen();
    if (!scr) return [];
    if (scr.kind === 'menu') {
      if (!Array.isArray(scr.rows)) scr.rows = [];
      return scr.rows;
    }
    if (!Array.isArray(scr.elements)) scr.elements = [];
    return scr.elements;
  }

  _menuStates() {
    const m = new Map();
    for (const id of Object.keys(FACEPLATES)) {
      m.set(`fp:${id}`, { checked: this.faceplateId === id });
    }
    m.set('watch:back', { disabled: !this.modal && this.navStack.length === 0 && this.mode === 'home' });
    const deckIdx = this._selectedDeckIndex();
    m.set('deck:up', { disabled: deckIdx <= 0 });
    m.set('deck:down', { disabled: deckIdx < 0 || deckIdx >= this.cache.deck.length - 1 });
    m.set('deck:remove', { disabled: deckIdx < 0 });

    const els = this._activeBuilderElements();
    m.set('builder:toggle', { checked: !!this.builderPanel?.isOpen });
    m.set('builder:edit-elem', { disabled: this.builderElemIdx < 0 || this.builderElemIdx >= els.length });
    m.set('builder:up', { disabled: this.builderElemIdx <= 0 });
    m.set('builder:down', { disabled: this.builderElemIdx < 0 || this.builderElemIdx >= els.length - 1 });
    m.set('builder:rm-elem', { disabled: this.builderElemIdx < 0 || this.builderElemIdx >= els.length });

    m.set('view:sim', { checked: !!this.showSim });
    m.set('view:grid', { checked: !!this.showGrid });
    m.set('view:inspector', { checked: !!this.inspectorPanel?.isOpen });
    this.grid?.columnMenuStates?.(m);
    return m;
  }

  async _onMenuAction(act) {
    if (act === 'file:load') { await this.loadLayoutFromBoard(); return; }
    if (act === 'file:save') { await this.saveLayoutToBoard(); return; }
    if (act === 'file:import') { this._openJsonDialog(true); return; }
    if (act === 'file:export') { this._exportLayoutJson(); return; }
    if (act === 'file:push') { await this.pushLayoutLive(); return; }

    if (act === 'builder:toggle') { this.builderPanel?.toggle(); this.menuBar?.sync(); return; }
    if (act === 'builder:new-screen') { this._openNewScreenDialog(); return; }
    if (act === 'builder:add-elem') { this._openElementDialog(-1); return; }
    if (act === 'builder:edit-elem') { if (this.builderElemIdx >= 0) this._openElementDialog(this.builderElemIdx); return; }
    if (act === 'builder:up') { this.moveBuilderElement(this.builderElemIdx, -1); return; }
    if (act === 'builder:down') { this.moveBuilderElement(this.builderElemIdx, 1); return; }
    if (act === 'builder:rm-elem') { this.removeBuilderElement(this.builderElemIdx); return; }
    if (act === 'builder:sources') { await this.refreshDataSources(); return; }
    if (act === 'builder:json') { this._openJsonDialog(false); return; }

    if (act.startsWith('fp:')) {
      const id = act.slice(3);
      if (FACEPLATES[id]) {
        this.faceplateId = id;
        this._savePrefs();
        this._syncLayout();
        this._renderCanvas();
        if (this.mode === 'home') await this.openHome();
        else await this.openScreen(this.currentPath, false);
        this.menuBar?.sync();
      }
      return;
    }
    if (act === 'watch:home') { await this.openHome(); return; }
    if (act === 'watch:root') { await this.openScreen('/', true); return; }
    if (act === 'watch:back') { await this.handleHardwareButton('back'); return; }
    if (act === 'watch:clear-cache') {
      const ok = this.ui.confirm
        ? await this.ui.confirm({ title: 'Clear Watch Cache', message: 'Evict all cached screen schemas and 24×24 icons?', ok: 'Clear Cache', danger: true })
        : true;
      if (ok) {
        this.cache.clear();
        this._log('cache cleared');
        this._updateStatusPill();
        this._renderInspector();
        this._renderGrid();
      }
      return;
    }
    if (act === 'watch:toast') {
      const text = `Hello ${this.faceplate.name}!`;
      this.showToast(text, 2500);
      this._safeCall('pui.toast', { text, ms: 2500 });
      return;
    }
    if (act === 'watch:vibe') {
      this.triggerVibe('double');
      this._safeCall('pui.vibe', { pat: 'double' });
      return;
    }
    if (act === 'deck:add') { this._openAddWidgetDialog(); return; }
    if (act === 'deck:up') { await this.moveDeckItem(this._selectedDeckIndex(), -1); return; }
    if (act === 'deck:down') { await this.moveDeckItem(this._selectedDeckIndex(), 1); return; }
    if (act === 'deck:remove') { await this.removeDeckItem(this._selectedDeckIndex()); return; }
    if (act === 'deck:save') { await this.saveDeck(); return; }
    if (act === 'deck:reload') { await this.openHome(); return; }
    if (act === 'graph:add-yline') { this._openAddYLineDialog(); return; }
    if (act === 'graph:rm-yline') { this._openRemoveYLineDialog(); return; }
    if (act === 'graph:demo-patch') { await this.pushDemoPatch(); return; }
    if (act === 'view:sim') {
      this.showSim = !this.showSim;
      this._savePrefs();
      this._syncLayout();
      this.menuBar?.sync();
      return;
    }
    if (act === 'view:grid') {
      this.showGrid = !this.showGrid;
      this._savePrefs();
      this._syncLayout();
      this.menuBar?.sync();
      return;
    }
    if (act === 'view:inspector') {
      this.inspectorPanel?.toggle();
      this.menuBar?.sync();
      return;
    }
    if (this.grid?.handleColumnAction?.(act)) {
      this.menuBar?.sync();
    }
  }

  _activateGridRow(tr) {
    if (!tr) return;
    this.selectedGridKey = tr.dataset.rowKey;
    const target = tr.dataset.target;
    const scrIdx = (this.layout?.screens || []).findIndex((s) => s.path === target);
    if (scrIdx >= 0) {
      this.builderScreenIdx = scrIdx;
      this._renderBuilderPanel();
    }
    if (target) this.openScreen(target, true);
  }

  _syncGridSelectionClasses() {
    if (!this._tbody) return;
    const rows = this._tbody.querySelectorAll?.('tr[data-row-key]') || this._tbody.children || [];
    for (const tr of rows) {
      const sel = tr.dataset?.rowKey === this.selectedGridKey;
      tr.classList?.toggle?.('is-sel', sel);
      tr.setAttribute?.('aria-selected', String(sel));
    }
  }

  _syncBuilderSelectionClasses() {
    const list = this._builderEl?.querySelector?.('[data-k="b-list"]');
    if (!list) return;
    const rows = list.querySelectorAll?.('[data-el-idx]') || list.children || [];
    for (const row of rows) {
      const sel = Number(row.dataset?.elIdx) === this.builderElemIdx;
      row.classList?.toggle?.('is-sel', sel);
      row.setAttribute?.('aria-selected', String(sel));
    }
  }

  _wireDom() {
    this.el.addEventListener('click', (e) => {
      const hw = e.target?.closest?.('[data-hw]');
      if (hw) {
        this.handleHardwareButton(hw.dataset.hw);
        return;
      }
      const tr = e.target?.closest?.('tr[data-row-key]');
      if (tr) {
        this.selectedGridKey = tr.dataset.rowKey;
        const deckIdx = this._selectedDeckIndex();
        if (this.mode === 'home' && deckIdx >= 0) {
          this.selectedIdx = deckIdx;
          this._renderCanvas();
        }
        this._syncGridSelectionClasses();
        this.menuBar?.sync();
      }
    });

    this.el.addEventListener('focusin', (e) => {
      const tr = e.target?.closest?.('tr[data-row-key]');
      if (tr && tr.dataset.rowKey !== this.selectedGridKey) {
        this.selectedGridKey = tr.dataset.rowKey;
        const deckIdx = this._selectedDeckIndex();
        if (this.mode === 'home' && deckIdx >= 0) {
          this.selectedIdx = deckIdx;
          this._renderCanvas();
        }
        this._syncGridSelectionClasses();
        this.menuBar?.sync();
      }
      this.ui?.refreshHints?.();
    });

    this.el.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const t = e.target;
      const tag = t?.tagName || '';
      if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return;
      const tr = t?.closest?.('tr[data-row-key]');
      if (tr) {
        const k = e.key || '';
        const c = e.code || '';
        if (c === 'Space' || c === 'Enter' || c === 'NumpadEnter' || k === ' ' || k === 'Enter') {
          e.preventDefault();
          e.stopPropagation();
          this._activateGridRow(tr);
          return;
        }
        if (c === 'ArrowDown' || c === 'ArrowUp' || k === 'ArrowDown' || k === 'ArrowUp') {
          const rows = [...(this._tbody?.querySelectorAll?.('tr[data-row-key]') || this._tbody?.children || [])];
          const pos = rows.indexOf(tr);
          const next = rows[pos + ((c === 'ArrowDown' || k === 'ArrowDown') ? 1 : -1)];
          if (next) {
            e.preventDefault();
            e.stopPropagation();
            next.focus?.({ preventScroll: true });
          }
          return;
        }
      }
      if (t !== this._canvas && this._handleGraphKey(e)) {
        e.preventDefault();
        e.stopPropagation();
      }
    });

    this.el.addEventListener('dblclick', (e) => {
      const tr = e.target?.closest?.('tr[data-row-key]');
      if (!tr) return;
      this._activateGridRow(tr);
    });

    this._canvas?.addEventListener('click', (e) => {
      if (!this._canvas) return;
      this._canvas.focus?.({ preventScroll: true });
      const rect = this._canvas.getBoundingClientRect?.() || { left: 0, top: 0, width: this.faceplate.w, height: this.faceplate.h };
      const sx = this.faceplate.w / (rect.width || this.faceplate.w);
      const sy = this.faceplate.h / (rect.height || this.faceplate.h);
      const cx = (e.clientX - rect.left) * sx;
      const cy = (e.clientY - rect.top) * sy;
      this.handleCanvasTap(cx, cy);
    });

    this._canvas?.addEventListener('keydown', (e) => {
      if (this._handleWatchKey(e)) {
        e.preventDefault();
        e.stopPropagation();
      }
    });

    this._canvas?.addEventListener('focus', () => this.ui?.refreshHints?.());
    this._canvas?.addEventListener('blur', () => {
      this._canvas?.removeAttribute?.('data-nav-active');
      this.ui?.refreshHints?.();
    });

    this.app?.keys?.nav?.registerList?.(this._canvas, {
      enter: () => { this.ui?.refreshHints?.(); },
      move: (d) => { this.handleHardwareButton(d > 0 ? 'down' : 'up'); },
      first: () => { this.selectedIdx = 0; this._renderCanvas(); },
      last: () => {
        const len = this.mode === 'home'
          ? this.homeItems.length
          : (this.cache.screens.get(this.currentPath)?.schema?.rows?.length || 1);
        this.selectedIdx = Math.max(0, len - 1);
        this._renderCanvas();
      },
      count: () => 1,
      activate: () => { this.handleHardwareButton('select'); },
      left: () => { this.handleHardwareButton('back'); },
      right: () => { this.handleHardwareButton('select'); },
      key: (e) => this._handleWatchKey(e),
    });
  }

  _wireEvents() {
    const sub = (topic, fn, opts) => {
      if (this.bus) {
        this.bus.on(topic, fn, opts);
      } else {
        const off = this.ws?.on?.(topic, fn, opts);
        if (typeof off === 'function') this._offs.push(off);
      }
    };

    // Non-passive Pipe Protocol v2 subscriptions so firmware auto-subscribes `pebble_ui`
    sub('pui.patch', (ev) => this._onPatch(ev));
    sub('pui.tree', (ev) => this._onTree(ev));
    sub('pui.modal', (ev) => this._onModal(ev));
    sub('pui.toast', (ev) => this._onToast(ev));
    sub('pui.vibe', (ev) => this._onVibe(ev));
    sub('pui.status', (ev) => this._onStatus(ev));

    sub('_open', () => { this._refreshAll(); }, { passive: true });
  }

  _rewireDataBindings(compiled) {
    while (this._boundOffs.length) {
      try { this._boundOffs.pop()(); } catch { /* ignore */ }
    }
    this._compiledBindings = [
      ...(compiled.screens || []).flatMap((s) => s.bindings || []),
      ...(compiled.widgets || []).flatMap((w) => w.bindings || []),
    ];
    for (const topic of compiled.topics || []) {
      const handler = (ev) => this._onBoundTopicEvent(topic, ev);
      const off = this.bus ? this.bus.on(topic, handler) : this.ws?.on?.(topic, handler);
      if (typeof off === 'function') this._boundOffs.push(off);
    }
  }

  _onBoundTopicEvent(topic, payload) {
    if (!payload || typeof payload !== 'object') return;
    const byPath = new Map();
    const getP = (p) => {
      if (!byPath.has(p)) byPath.set(p, { p });
      return byPath.get(p);
    };
    for (const b of this._compiledBindings) {
      if (b.bind.topic !== topic) continue;
      const ex = extractBoundValue(payload, b.bind);
      if (!ex.found) continue;
      const patch = getP(b.path);
      if (b.elemType === 'bar') {
        patch.b = patch.b || {};
        patch.b[b.elemId] = { pct: ex.pct ?? 0, text: ex.text };
      } else if (b.elemType === 'graph') {
        patch.g = patch.g || {};
        patch.g[b.elemId] = { s: b.seriesIdx ?? 0, append: [ex.graphY ?? 0] };
      } else if (b.elemType === 'row') {
        patch.r = patch.r || {};
        patch.r[b.elemId] = { sub: ex.text };
      } else {
        patch.t = patch.t || {};
        patch.t[b.elemId] = ex.text;
      }
    }
    for (const patch of byPath.values()) {
      this._onPatch(patch);
    }
  }

  _onPatch(ev) {
    if (!ev || typeof ev !== 'object') return;
    const res = this.cache.applyPatch(ev);
    const newIcons = collectCustomIconHashes(ev);
    if (newIcons.size > 0) {
      this.cache.ensureIcons(this.ws, newIcons).then(() => {
        if (!this._disposed) this._renderCanvas();
      }).catch(() => {});
    }
    this._log(`patch ${ev.p || ''} (${res.matched ? 'applied' : 'unmatched'})`);
    this._updateStatusPill();
    this._renderCanvas();
    this._renderInspector();
  }

  _onTree(ev) {
    if (Array.isArray(ev?.mounts)) this.mounts = ev.mounts;
    this._log(`tree rev=${ev?.rev ?? '?'}`);
    this._renderGrid();
    if (this.mode === 'screen' && this.currentPath === '/') this.openScreen('/', false);
  }

  _onModal(ev) {
    if (!ev || ev.close) this.modal = null;
    else this.modal = { ...ev };
    this._log(`modal ${this.modal ? this.modal.kind || 'open' : 'closed'}`);
    this._renderCanvas();
    this.menuBar?.sync();
  }

  _onToast(ev) {
    if (ev?.text) this.showToast(ev.text, ev.ms);
  }

  _onVibe(ev) {
    this.triggerVibe(ev?.pat || 'short');
  }

  _onStatus(ev) {
    if (!ev || typeof ev !== 'object') return;
    this.bleStatus = { ...this.bleStatus, ...ev };
    this._log(`status peer=${ev.ble_peer || 'none'} mtu=${ev.ble_mtu || 0}`);
    this._updateStatusPill();
    this._renderInspector();
  }

  async _safeCall(op, params = {}) {
    if (!this.ws?.call) return null;
    try {
      return await this.ws.call(op, params);
    } catch (e) {
      this._log(`${op} err: ${e?.message || e}`);
      return null;
    }
  }

  async refreshDataSources() {
    const res = await this._safeCall('sys.services', {});
    if (res && typeof res === 'object') {
      this.servicesCatalog = res;
      this._log(`services loaded (${Array.isArray(res.pex) ? res.pex.length : 0} PEX mods)`);
    }
    return this.getAvailableDataSources();
  }

  getAvailableDataSources() {
    const byTopic = new Map();
    for (const p of DATA_SOURCE_PRESETS) {
      byTopic.set(p.topic, { topic: p.topic, label: p.label, fields: [...p.fields] });
    }
    const pex = Array.isArray(this.servicesCatalog?.pex) ? this.servicesCatalog.pex : [];
    for (const entry of pex) {
      const mod = entry?.name || entry?.mod || entry?.m || '';
      const evs = Array.isArray(entry?.events) ? entry.events : (Array.isArray(entry?.evs) ? entry.evs : []);
      for (const ev of evs) {
        const t = typeof ev === 'string' ? ev : (ev?.topic || ev?.t || '');
        if (t && !byTopic.has(t)) {
          byTopic.set(t, { topic: t, label: `${mod || 'pex'}: ${t}`, fields: [] });
        }
      }
    }
    return [...byTopic.values()];
  }

  async saveLayoutToBoard(path = LAYOUT_PATH) {
    const json = JSON.stringify(this.layout, null, 2);
    const bytes = new TextEncoder().encode(json);
    if (this.ws?.call) {
      let offset = 0;
      while (offset < bytes.length || offset === 0) {
        const chunk = bytes.subarray(offset, offset + FS_CHUNK_RAW);
        await this.ws.call('fs.write', {
          path,
          offset,
          data: b64EncodeBytes(chunk),
          truncate: offset === 0,
        });
        offset += chunk.length;
        if (bytes.length === 0) break;
      }
      this._log(`saved ${path} (${bytes.length} B)`);
      this.showToast(`Saved ${path}`, 2000);
      return { ok: true, path, bytes: bytes.length };
    }
    return { ok: false, path, error: 'no ws' };
  }

  async loadLayoutFromBoard(path = LAYOUT_PATH) {
    if (!this.ws?.call) return { ok: false, path, error: 'no ws' };
    const chunks = [];
    let offset = 0;
    for (let guard = 0; guard < 256; guard++) {
      const res = await this.ws.call('fs.read', { path, offset, len: FS_CHUNK_RAW });
      const raw = res?.data ? b64DecodeBytes(res.data) : new Uint8Array(0);
      if (raw.length) {
        chunks.push(raw);
        offset += raw.length;
      }
      if (res?.eof || raw.length === 0) break;
    }
    const total = chunks.reduce((s, c) => s + c.length, 0);
    const merged = new Uint8Array(total);
    let pos = 0;
    for (const c of chunks) { merged.set(c, pos); pos += c.length; }
    const text = new TextDecoder().decode(merged);
    const parsed = JSON.parse(text);
    this.layout = parsed;
    this.builderScreenIdx = 0;
    this.builderElemIdx = -1;
    this._previewBuilderScreen();
    this._renderBuilderPanel();
    this._renderGrid();
    this._log(`loaded ${path} (${total} B)`);
    this.showToast(`Loaded ${path}`, 2000);
    return { ok: true, path, layout: parsed };
  }

  async pushLayoutLive() {
    const compiled = compileLayoutToPui(this.layout);
    for (const scr of compiled.screens) {
      this.cache.screens.set(scr.path, { path: scr.path, hash: scr.hash, schema: scr.schema, vals: scr.vals });
      await this._safeCall('pui.screen', { path: scr.path, hash: scr.hash, s: scr.schema, v: scr.vals });
    }
    for (const w of compiled.widgets) {
      const key = `${w.mod}/${w.wid}`;
      this.cache.widgets.set(key, { mod: w.mod, wid: w.wid, hash: w.hash, target: w.target, schema: w.schema, vals: w.vals });
      await this._safeCall('pui.widget', {
        mod: w.mod, wid: w.wid, title: w.title, size: w.size, icon: w.icon, target: w.target,
        hash: w.hash, s: w.schema, v: w.vals,
      });
    }
    if (compiled.deck.length) {
      this.cache.deck = compiled.deck.map((d) => [...d]);
      await this._safeCall('pui.home_set', { deck: compiled.deck });
    }
    const activePath = compiled.screens[this.builderScreenIdx]?.path || compiled.screens[0]?.path || this.currentPath;
    await this._safeCall('pui.replace', {
      path: activePath,
      deck: compiled.deck,
      screens: compiled.screens.map((s) => ({ path: s.path, hash: s.hash, s: s.schema })),
    });

    this._rewireDataBindings(compiled);
    if (activePath && this.cache.screens.has(activePath)) {
      this.mode = 'screen';
      this.currentPath = activePath;
    }
    this._renderCanvas();
    this._renderGrid();
    this._renderInspector();
    this._log(`pushed live (${compiled.screens.length} scr, ${compiled.widgets.length} wid, ${compiled.topics.length} sources)`);
    this.showToast('Pushed Live!', 2200);
    return compiled;
  }

  _previewBuilderScreen() {
    const compiled = compileLayoutToPui(this.layout);
    const scr = compiled.screens[this.builderScreenIdx] || compiled.screens[0];
    if (!scr) return;
    this.cache.screens.set(scr.path, { path: scr.path, hash: scr.hash, schema: scr.schema, vals: scr.vals });
    this.mode = 'screen';
    this.currentPath = scr.path;
    this._rewireDataBindings(compiled);
    this._renderCanvas();
  }

  moveBuilderElement(idx, delta) {
    const els = this._activeBuilderElements();
    const next = idx + delta;
    if (idx < 0 || next < 0 || next >= els.length) return false;
    const [item] = els.splice(idx, 1);
    els.splice(next, 0, item);
    this.builderElemIdx = next;
    this._previewBuilderScreen();
    this._renderBuilderPanel();
    this.menuBar?.sync();
    return true;
  }

  removeBuilderElement(idx) {
    const els = this._activeBuilderElements();
    if (idx < 0 || idx >= els.length) return false;
    els.splice(idx, 1);
    this.builderElemIdx = Math.min(idx, els.length - 1);
    this._previewBuilderScreen();
    this._renderBuilderPanel();
    this.menuBar?.sync();
    return true;
  }

  _renderBuilderPanel() {
    if (!this._builderEl) return;
    const sel = this._builderEl.querySelector('[data-k="b-scr"]');
    const scrs = Array.isArray(this.layout?.screens) ? this.layout.screens : [];
    if (sel) {
      sel.innerHTML = scrs.map((s, i) => `<option value="${i}"${i === this.builderScreenIdx ? ' selected' : ''}>${escHtml(s.path)} — ${escHtml(s.title || s.kind || 'screen')}</option>`).join('');
    }
    const list = this._builderEl.querySelector('[data-k="b-list"]');
    if (list) {
      const ae = typeof document !== 'undefined' ? document.activeElement : null;
      const activeRow = ae && list.contains?.(ae) ? ae.closest?.('[data-el-idx]') : null;
      const focusedIdx = activeRow ? Number(activeRow.dataset?.elIdx) : -1;
      const els = this._activeBuilderElements();
      list.setAttribute?.('role', 'listbox');
      list.innerHTML = els.map((el, i) => {
        const bindTxt = el.bind?.topic ? ` ← ${el.bind.topic}:${el.bind.field}` : '';
        const lbl = el.title || el.label || el.text || el.key || el.id || `#${i}`;
        const sel = i === this.builderElemIdx;
        return `<div class="pui-el-row${sel ? ' is-sel' : ''}" data-el-idx="${i}" tabindex="0" role="option" aria-selected="${sel ? 'true' : 'false'}"><span><b>${escHtml(lbl)}</b><span class="dim">${escHtml(bindTxt)}</span></span><span class="pui-el-tag">${escHtml(el.type || 'row')}</span></div>`;
      }).join('') || '<div class="dim">No elements yet — use Builder → Add Element…</div>';
      if (focusedIdx >= 0 && els.length > 0) {
        const clamped = clamp(focusedIdx, 0, els.length - 1);
        const next = list.querySelector?.(`[data-el-idx="${clamped}"]`);
        next?.focus?.({ preventScroll: true });
      }
    }
  }

  async _refreshAll() {
    const startGen = this._homeGen;
    const [st, wRes] = await Promise.all([
      this._safeCall('pui.status', {}),
      this._safeCall('pui.widgets', {}),
      this.refreshDataSources(),
    ]);
    if (this._disposed) return;
    if (st) this.bleStatus = { ...this.bleStatus, ...st };
    if (Array.isArray(wRes?.widgets)) this.widgetsCatalog = wRes.widgets;
    if (this.mode === 'home') {
      if (this._homeGen === startGen) await this.openHome();
    } else {
      await this.openScreen(this.currentPath, false);
    }
    if (!this.mounts.length) {
      const root = await this._safeCall('pui.open', {
        path: '/',
        have: this.cache.screens.get('/')?.hash || 0,
        w: this.faceplate.w,
        h: this.faceplate.h,
        round: this.faceplate.round,
        color: this.faceplate.color,
      });
      if (Array.isArray(root?.s?.rows)) {
        this.mounts = root.s.rows;
      }
    }
    this._updateStatusPill();
    this._renderGrid();
    this._renderInspector();
    this._renderBuilderPanel();
    this.menuBar?.sync();
  }

  async openHome() {
    const gen = ++this._homeGen;
    this.mode = 'home';
    this.modal = null;
    this._resetGraphView();
    try {
      const res = await this.cache.openHome(this.ws, this.faceplate);
      if (gen !== this._homeGen) return;
      this.homeItems = res.items;
      this.selectedIdx = clamp(this.selectedIdx, 0, Math.max(0, this.homeItems.length - 1));
      this._log(`home loaded (${this.homeItems.length} widgets)`);
    } catch (e) {
      this._log(`home err: ${e?.message || e}`);
    }
    this._updateStatusPill();
    this._renderCanvas();
    this._renderGrid();
    this._renderInspector();
    this.menuBar?.sync();
    this.ui?.refreshHints?.();
  }

  async openScreen(path, pushHistory = true) {
    const p = String(path || '/');
    if (pushHistory) {
      if (this.mode === 'home') this.navStack.push({ mode: 'home' });
      else if (this.currentPath !== p) this.navStack.push({ mode: 'screen', path: this.currentPath });
    }
    const pathChanged = this.mode !== 'screen' || this.currentPath !== p;
    this.mode = 'screen';
    this.currentPath = p;
    this.selectedIdx = 0;
    this.modal = null;
    if (pathChanged) this._resetGraphView();
    try {
      const scr = await this.cache.openScreen(this.ws, p, this.faceplate);
      if (p === '/' && Array.isArray(scr?.schema?.rows)) this.mounts = scr.schema.rows;
      this._log(`open ${p} (${scr.hit ? 'HIT' : 'MISS'} #${scr.hash.toString(16)})`);
    } catch (e) {
      this._log(`open ${p} err: ${e?.message || e}`);
    }
    this._updateStatusPill();
    this._renderCanvas();
    this._renderGrid();
    this._renderInspector();
    this.menuBar?.sync();
    this.ui?.refreshHints?.();
  }

  async handleHardwareButton(btn) {
    if (this.modal) {
      if (btn === 'back') {
        const prev = this.modal;
        this.modal = null;
        this._renderCanvas();
        if (prev.id) this._safeCall('pui.act', { path: this.currentPath, id: prev.id, val: 0 });
        return;
      }
      if (this.modal.kind === 'adjust') {
        const step = Number(this.modal.step || 1);
        const min = Number(this.modal.min ?? 0);
        const max = Number(this.modal.max ?? 100);
        if (btn === 'up') this.modal.val = clamp(Number(this.modal.val ?? 0) + step, min, max);
        else if (btn === 'down') this.modal.val = clamp(Number(this.modal.val ?? 0) - step, min, max);
        else if (btn === 'select') {
          const m = this.modal;
          this.modal = null;
          this._safeCall('pui.act', { path: this.currentPath, id: m.id || 'adjust', val: m.val });
        }
        this._renderCanvas();
        return;
      }
      if (btn === 'select') {
        const m = this.modal;
        this.modal = null;
        this._safeCall('pui.act', { path: this.currentPath, id: m.id || 'confirm', val: 1 });
        this._renderCanvas();
        return;
      }
    }

    if (btn === 'back') {
      if (this.mode === 'screen') this._safeCall('pui.close', { path: this.currentPath });
      const prev = this.navStack.pop();
      if (!prev || prev.mode === 'home') await this.openHome();
      else await this.openScreen(prev.path, false);
      return;
    }

    if (this.mode === 'home') {
      const len = this.homeItems.length;
      if (!len) return;
      if (btn === 'up') this.selectedIdx = (this.selectedIdx - 1 + len) % len;
      else if (btn === 'down') this.selectedIdx = (this.selectedIdx + 1) % len;
      else if (btn === 'select') {
        const item = this.homeItems[this.selectedIdx];
        if (item?.target) await this.openScreen(item.target, true);
        return;
      }
      this._renderCanvas();
      return;
    }

    const scr = this.cache.screens.get(this.currentPath);
    if (scr?.schema?.kind === 'menu') {
      const rows = scr.schema.rows || [];
      if (!rows.length) return;
      if (btn === 'up') this.selectedIdx = (this.selectedIdx - 1 + rows.length) % rows.length;
      else if (btn === 'down') this.selectedIdx = (this.selectedIdx + 1) % rows.length;
      else if (btn === 'select') {
        const row = rows[this.selectedIdx];
        if (row?.target || row?.path) await this.openScreen(row.target || row.path, true);
        else if (row?.id) await this._safeCall('pui.act', { path: this.currentPath, id: row.id });
        return;
      }
      this._renderCanvas();
    } else if (btn === 'select') {
      await this._safeCall('pui.act', { path: this.currentPath, id: 'select' });
    }
  }

  handleCanvasTap(x, y) {
    for (let i = this._hitboxes.length - 1; i >= 0; i--) {
      const hb = this._hitboxes[i];
      if (x >= hb.x && x <= hb.x + hb.w && y >= hb.y && y <= hb.y + hb.h) {
        if (hb.kind === 'modal_btn') {
          this.handleHardwareButton(hb.id);
          return;
        }
        if (hb.kind === 'row' || hb.kind === 'widget') {
          this.selectedIdx = hb.index;
          this._renderCanvas();
          if (hb.target) this.openScreen(hb.target, true);
          else if (hb.id) this._safeCall('pui.act', { path: this.currentPath, id: hb.id });
          return;
        }
        if (hb.kind === 'card' && hb.id) {
          this._safeCall('pui.act', { path: this.currentPath, id: hb.id });
          return;
        }
      }
    }
  }

  _selectedDeckIndex() {
    if (this.selectedGridKey?.startsWith('deck:')) {
      const key = this.selectedGridKey.slice(5);
      return this.cache.deck.findIndex(([m, w]) => `${m}/${w}` === key);
    }
    if (this.mode === 'home' && this.selectedIdx >= 0 && this.selectedIdx < this.cache.deck.length) {
      return this.selectedIdx;
    }
    return -1;
  }

  async moveDeckItem(index, delta) {
    const deck = this.cache.deck.map((p) => [...p]);
    const next = index + delta;
    if (index < 0 || next < 0 || next >= deck.length) return false;
    const [moved] = deck.splice(index, 1);
    deck.splice(next, 0, moved);
    return this.setDeck(deck, next);
  }

  async addDeckItem(mod, wid) {
    const deck = this.cache.deck.map((p) => [...p]);
    if (deck.some(([m, w]) => m === mod && w === wid)) return false;
    deck.push([String(mod), String(wid)]);
    return this.setDeck(deck, deck.length - 1);
  }

  async removeDeckItem(index) {
    const deck = this.cache.deck.map((p) => [...p]);
    if (index < 0 || index >= deck.length) return false;
    deck.splice(index, 1);
    return this.setDeck(deck, Math.max(0, index - 1));
  }

  async setDeck(deck, nextSel = 0) {
    this._homeGen++;
    this.cache.deck = deck.map(([m, w]) => [String(m), String(w)]);
    this.layout.deck = this.cache.deck.map((p) => [...p]);
    const byKey = new Map(this.homeItems.map((it) => [`${it.mod}/${it.wid}`, it]));
    this.homeItems = this.cache.deck.map(([m, w]) => byKey.get(`${m}/${w}`) || this.cache.widgets.get(`${m}/${w}`) || { mod: m, wid: w, target: `/${m}`, schema: { title: w }, vals: {} });
    this.selectedIdx = clamp(nextSel, 0, Math.max(0, this.homeItems.length - 1));
    await this.saveDeck();
    this._renderCanvas();
    this._renderGrid();
    this.menuBar?.sync();
    return true;
  }

  async saveDeck() {
    const res = await this._safeCall('pui.home_set', { deck: this.cache.deck });
    this._log(`deck saved (${this.cache.deck.length} items)`);
    return res;
  }

  _ensureActiveGraphScreen() {
    let scr = this.cache.screens.get(this.currentPath);
    const hasGraph = scr && findGraphSchema(scr.schema, null);
    if (!hasGraph) {
      const compiled = compileLayoutToPui(makeDefaultLayout());
      scr = compiled.screens[0];
      this.cache.screens.set(scr.path, scr);
      this.mode = 'screen';
      this.currentPath = scr.path;
    }
    return scr;
  }

  async pushDemoPatch() {
    const scr = this._ensureActiveGraphScreen();
    const gSchema = findGraphSchema(scr.schema, null);
    const gid = gSchema?.id || 'g_main';
    const sample = 70 + Math.round(Math.random() * 140);
    const pct = 35 + Math.round(Math.random() * 60);
    const patch = {
      p: scr.path,
      t: { c_out: `${(sample * 0.4).toFixed(1)}W` },
      b: { soc: { pct, lbl: 'Battery' } },
      g: { [gid]: { s: 1, append: [sample] } },
      a: { al_warn: { vis: sample > 175 ? 1 : 0, t: `PEAK ${sample}` } },
    };
    this._onPatch(patch);
    await this._safeCall('pui.patch', patch);
  }

  _makeDialog(id, title, bodyEl) {
    if (typeof this.ui.createDialog !== 'function') return null;
    const d = this.ui.createDialog({ id, title, body: bodyEl });
    this._dialogs.push(d);
    return d;
  }

  _exportLayoutJson() {
    const json = JSON.stringify(this.layout, null, 2);
    if (typeof Blob !== 'undefined' && typeof URL !== 'undefined' && typeof URL.createObjectURL === 'function' && typeof document !== 'undefined') {
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([json], { type: 'application/json' }));
      a.download = 'pui_layout.json';
      a.click?.();
      this._log('exported pui_layout.json');
    } else {
      this._openJsonDialog(false);
    }
  }

  _openJsonDialog(isImport) {
    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    body.innerHTML = `
      <div class="dim">${isImport ? 'Paste a PUI JSON layout to import:' : 'Edit full human-readable PUI JSON layout:'}</div>
      <textarea data-k="json">${escHtml(JSON.stringify(this.layout, null, 2))}</textarea>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="apply">Apply Layout</button>
      </div>`;
    const dlg = this._makeDialog('pui-json-dlg', isImport ? 'Import Layout JSON' : 'Edit Layout JSON', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="apply"]')?.addEventListener('click', () => {
      try {
        const parsed = JSON.parse(body.querySelector('[data-k="json"]')?.value || '{}');
        this.layout = parsed;
        this.builderScreenIdx = 0;
        this.builderElemIdx = -1;
        this._previewBuilderScreen();
        this._renderBuilderPanel();
        this._renderGrid();
        this.menuBar?.sync();
        dlg.close();
      } catch (e) {
        this._log(`json error: ${e?.message || e}`);
      }
    });
    dlg.open();
  }

  _openNewScreenDialog() {
    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    body.innerHTML = `
      <label class="pui-dlg-row"><span>Path</span><input type="text" data-k="path" value="/custom_${(this.layout.screens?.length || 0) + 1}"></label>
      <label class="pui-dlg-row"><span>Title</span><input type="text" data-k="title" value="Custom Screen"></label>
      <label class="pui-dlg-row"><span>Kind</span><select data-k="kind"><option value="screen">Elements Screen</option><option value="menu">Menu List</option></select></label>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="ok">Create</button>
      </div>`;
    const dlg = this._makeDialog('pui-new-screen-dlg', 'New Watch Screen', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="ok"]')?.addEventListener('click', () => {
      const path = body.querySelector('[data-k="path"]')?.value.trim() || '/custom';
      const title = body.querySelector('[data-k="title"]')?.value.trim() || 'Custom';
      const kind = body.querySelector('[data-k="kind"]')?.value === 'menu' ? 'menu' : 'screen';
      if (!Array.isArray(this.layout.screens)) this.layout.screens = [];
      this.layout.screens.push(kind === 'menu'
        ? { path, kind, title, bg: 0xc0, fg: 0xff, rows: [] }
        : { path, kind, title, bg: 0xc0, fg: 0xff, elements: [{ id: 'hdr', type: 'header', title, bg: 0xc3, c: 0xff }] });
      this.builderScreenIdx = this.layout.screens.length - 1;
      this.builderElemIdx = 0;
      this._previewBuilderScreen();
      this._renderBuilderPanel();
      this._renderGrid();
      this.menuBar?.sync();
      dlg.close();
    });
    dlg.open();
  }

  _openElementDialog(editIdx = -1) {
    const scr = this._activeBuilderScreen();
    if (!scr) return;
    const isMenu = scr.kind === 'menu';
    const els = this._activeBuilderElements();
    const cur = editIdx >= 0 ? els[editIdx] : null;
    const sources = this.getAvailableDataSources();
    const curBind = cur?.bind || (cur?.type === 'graph' ? cur?.series?.[0]?.bind : null) || {};
    const typeOpts = (isMenu ? ['row'] : ELEMENT_TYPES.filter((t) => t !== 'row'))
      .map((t) => `<option value="${t}"${(cur?.type || (isMenu ? 'row' : 'card')) === t ? ' selected' : ''}>${t}</option>`).join('');
    const topicOpts = ['<option value="">(None / Static)</option>', ...sources.map((s) => `<option value="${escHtml(s.topic)}"${curBind.topic === s.topic ? ' selected' : ''}>${escHtml(s.label)} (${escHtml(s.topic)})</option>`)].join('');
    const iconOpts = ['<option value="0">None</option>', ...ICON_LIST.map((ic) => `<option value="${ic.id}"${Number(cur?.icon) === ic.id ? ' selected' : ''}>#${ic.id} ${ic.name}</option>`)].join('');

    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    body.innerHTML = `
      <label class="pui-dlg-row"><span>Element Type</span><select data-k="type">${typeOpts}</select></label>
      <label class="pui-dlg-row"><span>ID</span><input type="text" data-k="id" value="${escHtml(cur?.id || `el_${els.length + 1}`)}"></label>
      <label class="pui-dlg-row"><span>Label / Title</span><input type="text" data-k="label" value="${escHtml(cur?.title ?? cur?.label ?? cur?.key ?? cur?.text ?? '')}"></label>
      <label class="pui-dlg-row"><span>Static Value / Sub</span><input type="text" data-k="val" value="${escHtml(cur?.value ?? cur?.sub ?? cur?.pct ?? '')}"></label>
      <label class="pui-dlg-row"><span>Color (GColor8)</span><input type="number" data-k="c" min="0" max="255" value="${Number(cur?.c ?? 207)}"></label>
      <label class="pui-dlg-row"><span>Icon (24×24, menu)</span><select data-k="icon">${iconOpts}</select></label>
      <label class="pui-dlg-row"><span>Graph h_pct / Dash</span>
        <span><input type="number" data-k="hpct" min="25" max="100" value="${Number(cur?.box?.h_pct ?? 48)}" style="width:52px"> % · <input type="text" data-k="dash" value="${escHtml(Array.isArray(cur?.series?.[0]?.d) ? cur.series[0].d.join(',') : '4,2')}" style="width:56px"></span>
      </label>
      <div class="pui-dlg-sec">Live Data-Source Binding</div>
      <label class="pui-dlg-row"><span>Topic</span><select data-k="topic">${topicOpts}</select></label>
      <label class="pui-dlg-row"><span>Field Preset</span><select data-k="fpreset"><option value="">Custom path below…</option></select></label>
      <label class="pui-dlg-row"><span>JSON Field Path</span><input type="text" data-k="field" placeholder="e.g. values[0] or battery_pct" value="${escHtml(curBind.field || '')}"></label>
      <label class="pui-dlg-row"><span>Scale / Offset / Unit</span>
        <span><input type="number" step="any" data-k="scale" value="${curBind.scale ?? 1}" style="width:50px"> <input type="number" step="any" data-k="offset" value="${curBind.offset ?? 0}" style="width:46px"> <input type="text" data-k="unit" value="${escHtml(curBind.unit || '')}" placeholder="unit" style="width:48px"></span>
      </label>
      <label class="pui-dlg-row"><span>Min / Max</span>
        <span><input type="number" step="any" data-k="min" value="${curBind.min ?? ''}" placeholder="min" style="width:62px"> <input type="number" step="any" data-k="max" value="${curBind.max ?? ''}" placeholder="max" style="width:62px"></span>
      </label>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="ok">${editIdx >= 0 ? 'Save Element' : 'Add Element'}</button>
      </div>`;

    const q = (k) => body.querySelector(`[data-k="${k}"]`);
    const syncPresets = () => {
      const t = q('topic')?.value || '';
      const src = sources.find((s) => s.topic === t);
      const fpSel = q('fpreset');
      if (!fpSel) return;
      fpSel.innerHTML = ['<option value="">Custom path…</option>', ...(src?.fields || []).map((f) => `<option value="${escHtml(f.field)}">${escHtml(f.label)} (${escHtml(f.field)})</option>`)].join('');
    };
    q('topic')?.addEventListener('change', syncPresets);
    q('fpreset')?.addEventListener('change', () => {
      const t = q('topic')?.value || '';
      const f = q('fpreset')?.value || '';
      const preset = sources.find((s) => s.topic === t)?.fields?.find((x) => x.field === f);
      if (preset) {
        if (q('field')) q('field').value = preset.field;
        if (q('scale')) q('scale').value = String(preset.scale ?? 1);
        if (q('offset')) q('offset').value = String(preset.offset ?? 0);
        if (q('unit')) q('unit').value = preset.unit || '';
        if (q('min')) q('min').value = preset.min != null ? String(preset.min) : '';
        if (q('max')) q('max').value = preset.max != null ? String(preset.max) : '';
      }
    });
    syncPresets();

    const dlg = this._makeDialog('pui-elem-dlg', editIdx >= 0 ? 'Edit UI Element' : 'Add UI Element', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="ok"]')?.addEventListener('click', () => {
      const type = q('type')?.value || 'card';
      const id = q('id')?.value.trim() || `el_${els.length + 1}`;
      const label = q('label')?.value.trim() || id;
      const val = q('val')?.value.trim() || '';
      const c = Number(q('c')?.value || 207);
      const icon = Number(q('icon')?.value || 0);
      const topic = q('topic')?.value.trim() || '';
      const field = q('field')?.value.trim() || '';
      const bind = topic && field ? normalizeBind({
        topic,
        field,
        scale: q('scale')?.value,
        offset: q('offset')?.value,
        unit: q('unit')?.value.trim(),
        min: q('min')?.value,
        max: q('max')?.value,
      }) : null;

      let next;
      if (type === 'row') {
        next = { id, title: label, sub: val, icon, ...(bind ? { bind } : {}) };
      } else if (type === 'bar') {
        next = { id, type: 'bar', label, pct: Number(val) || 50, c, radial: true, ...(bind ? { bind } : {}) };
      } else if (type === 'graph') {
        const dash = String(q('dash')?.value || '4,2').split(',').map((n) => Math.max(1, Number(n) || 1));
        next = {
          id,
          type: 'graph',
          title: label,
          box: { h_pct: clamp(Number(q('hpct')?.value || 48), 25, 100) },
          min: 0,
          max: 254,
          series: [{ st: 2, fill: 1, c, d: dash.length >= 2 ? [dash[0], dash[1]] : [4, 2], pts: cur?.series?.[0]?.pts || [40, 80, 120, 100], ...(bind ? { bind } : {}) }],
          y_lines: cur?.y_lines || [],
        };
      } else if (type === 'header') {
        next = { id, type: 'header', title: label, bg: c, c: 0xff, ...(bind ? { bind } : {}) };
      } else if (type === 'card') {
        next = { id, type: 'card', label, value: val || '—', c, cols: 2, ...(bind ? { bind } : {}) };
      } else if (type === 'kv') {
        next = { id, type: 'kv', key: label, value: val || '—', ...(bind ? { bind } : {}) };
      } else if (type === 'alert') {
        next = { id, type: 'alert', text: label, vis: 1, bg: 0xf0, c: 0xff };
      } else if (type === 'divider') {
        next = { id, type: 'divider' };
      } else if (type === 'footer') {
        next = { id, type: 'footer', text: label };
      } else {
        next = { id, type: 'text', text: label, c, ...(bind ? { bind } : {}) };
      }

      if (editIdx >= 0) els[editIdx] = next;
      else { els.push(next); this.builderElemIdx = els.length - 1; }
      this._previewBuilderScreen();
      this._renderBuilderPanel();
      this.menuBar?.sync();
      dlg.close();
    });
    dlg.open();
  }

  _openAddWidgetDialog() {
    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    const available = this.widgetsCatalog.filter(
      (w) => !this.cache.deck.some(([m, id]) => m === w.mod && id === w.wid),
    );
    const opts = available.length
      ? available.map((w) => `<option value="${escHtml(`${w.mod}/${w.wid}`)}">${escHtml(w.title || w.wid)} (${escHtml(w.mod)} · ${escHtml(w.size || 'compact')})</option>`).join('')
      : '<option value="">No unpinned widgets available</option>';
    body.innerHTML = `
      <label class="pui-dlg-row"><span>Widget</span><select data-k="sel">${opts}</select></label>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="ok" ${available.length ? '' : 'disabled'}>Add to Deck</button>
      </div>`;
    const dlg = this._makeDialog('pui-add-widget-dlg', 'Add Widget to Deck', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="ok"]')?.addEventListener('click', async () => {
      const val = body.querySelector('[data-k="sel"]')?.value || '';
      const [mod, wid] = val.split('/');
      if (mod && wid) await this.addDeckItem(mod, wid);
      dlg.close();
    });
    dlg.open();
  }

  _openAddYLineDialog() {
    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    body.innerHTML = `
      <label class="pui-dlg-row"><span>Line ID</span><input type="text" data-k="id" value="y_${Date.now() % 1000}"></label>
      <label class="pui-dlg-row"><span>Y Position (0..254)</span><input type="number" data-k="y" min="0" max="254" value="160"></label>
      <label class="pui-dlg-row"><span>Label</span><input type="text" data-k="lbl" value="Limit"></label>
      <label class="pui-dlg-row"><span>Color (GColor8)</span>
        <select data-k="c">
          <option value="240">Red (0xF0)</option>
          <option value="248">Amber (0xF8)</option>
          <option value="252">Yellow (0xFC)</option>
          <option value="204">Green (0xCC)</option>
          <option value="207">Cyan (0xCF)</option>
          <option value="243">Magenta (0xF3)</option>
          <option value="255">White (0xFF)</option>
        </select>
      </label>
      <label class="pui-dlg-row"><span>Dash [on_px, gap_px]</span>
        <span><input type="number" data-k="on" min="1" max="24" value="4" style="width:52px"> , <input type="number" data-k="gap" min="1" max="24" value="3" style="width:52px"></span>
      </label>
      <label class="pui-dlg-row"><span>Axis</span>
        <select data-k="ax"><option value="0">Left (0)</option><option value="1" selected>Right (1)</option></select>
      </label>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="ok">Add Y-Line</button>
      </div>`;
    const dlg = this._makeDialog('pui-add-yline-dlg', 'Add Demo Y-Axis Line', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="ok"]')?.addEventListener('click', async () => {
      const scr = this._ensureActiveGraphScreen();
      const gSchema = findGraphSchema(scr.schema, null);
      const gid = gSchema?.id || 'g_main';
      const line = {
        id: body.querySelector('[data-k="id"]')?.value.trim() || 'yl',
        y: clamp(Number(body.querySelector('[data-k="y"]')?.value || 128), 0, 254),
        lbl: body.querySelector('[data-k="lbl"]')?.value.trim() || '',
        c: Number(body.querySelector('[data-k="c"]')?.value || 240),
        st: 3,
        d: [
          Math.max(1, Number(body.querySelector('[data-k="on"]')?.value || 4)),
          Math.max(1, Number(body.querySelector('[data-k="gap"]')?.value || 3)),
        ],
        ax: Number(body.querySelector('[data-k="ax"]')?.value || 0),
      };
      const patch = { p: scr.path, y: { [gid]: [line] } };
      this._onPatch(patch);
      await this._safeCall('pui.patch', patch);
      dlg.close();
    });
    dlg.open();
  }

  _openRemoveYLineDialog() {
    const scr = this.cache.screens.get(this.currentPath);
    const gSchema = scr ? findGraphSchema(scr.schema, null) : null;
    const gid = gSchema?.id || 'g_main';
    const lines = scr?.vals?.g?.[gid]?.y_lines || gSchema?.y_lines || [];
    const body = document.createElement('div');
    body.className = 'pui-dlg-form';
    const opts = lines.length
      ? lines.map((l) => `<option value="${escHtml(l.id)}">${escHtml(l.id)} — ${escHtml(l.lbl || `y=${l.y}`)}</option>`).join('')
      : '<option value="">No active Y-lines on current screen</option>';
    body.innerHTML = `
      <label class="pui-dlg-row"><span>Y-Line</span><select data-k="sel">${opts}</select></label>
      <div class="pui-dlg-actions">
        <button type="button" class="pane-btn" data-act="cancel">Cancel</button>
        <button type="button" class="pane-btn" data-act="ok" ${lines.length ? '' : 'disabled'}>Remove</button>
      </div>`;
    const dlg = this._makeDialog('pui-rm-yline-dlg', 'Remove Y-Axis Line', body);
    if (!dlg) return;
    body.querySelector('[data-act="cancel"]')?.addEventListener('click', () => dlg.close());
    body.querySelector('[data-act="ok"]')?.addEventListener('click', async () => {
      const id = body.querySelector('[data-k="sel"]')?.value;
      if (id && scr) {
        const patch = { p: scr.path, y: { [gid]: [{ id, rm: 1 }] } };
        this._onPatch(patch);
        await this._safeCall('pui.patch', patch);
      }
      dlg.close();
    });
    dlg.open();
  }

  showToast(text, ms = 2500) {
    clearTimeout(this._toastTimer);
    this.toast = { text: String(text || '') };
    this._renderCanvas();
    this._toastTimer = setTimeout(() => {
      this.toast = null;
      if (!this._disposed) this._renderCanvas();
    }, Math.max(500, Number(ms) || 2500));
    this._toastTimer.unref?.();
  }

  triggerVibe(pat = 'short') {
    this._log(`vibe ${pat}`);
    this._watchWrap?.classList?.remove?.('vibe');
    if (this._watchWrap) void this._watchWrap.offsetWidth;
    this._watchWrap?.classList?.add?.('vibe');
    clearTimeout(this._vibeTimer);
    this._vibeTimer = setTimeout(() => {
      this._watchWrap?.classList?.remove?.('vibe');
    }, 650);
    this._vibeTimer.unref?.();
  }

  _log(msg) {
    const ts = new Date().toTimeString().slice(0, 8);
    this._eventLog.unshift(`${ts} ${msg}`);
    if (this._eventLog.length > 40) this._eventLog.length = 40;
  }

  _syncLayout() {
    if (this._simPane) this._simPane.hidden = !this.showSim;
    if (this._gridPane) this._gridPane.hidden = !this.showGrid;
    const fp = this.faceplate;
    if (this._bezel) this._bezel.classList.toggle('round', fp.round);
    if (this._canvas) {
      this._canvas.width = fp.w;
      this._canvas.height = fp.h;
    }
    this._updateStatusPill();
  }

  _updateStatusPill() {
    const st = this.bleStatus || {};
    const bleTxt = st.ble_peer ? `BLE: ${st.ble_peer}` : (st.ble_registered ? 'BLE: Ready' : 'BLE: Idle');
    const sum = this.cache.summary();
    const txt = `${bleTxt} · Cache ${sum.hitPct}% · ${this.faceplate.name}`;
    const span = this._statusPill?.querySelector?.('.pui-st-txt');
    if (span) span.textContent = txt;
    this._statusPill?.classList?.toggle?.('ok', !!st.ble_peer || !!st.ble_registered);
    this._statusPill?.classList?.toggle?.('warn', !st.ble_peer && !st.ble_registered);
  }

  _renderCanvas() {
    if (!this._canvas) return;
    const ctx = this._canvas.getContext?.('2d');
    if (!ctx) return;
    const fp = this.faceplate;
    const screen = this.mode === 'screen' ? this.cache.screens.get(this.currentPath) : null;
    const res = renderPuiScreen(ctx, {
      mode: this.mode,
      screen,
      homeItems: this.homeItems,
      selectedIdx: this.selectedIdx,
      modal: this.modal,
      toast: this.toast,
      iconCache: this.cache.icons,
    }, fp, { graphView: this.graphView });
    this._hitboxes = res.hitboxes;
    if (this._simMeta) {
      const loc = this.mode === 'home' ? 'Home Deck' : `Path: ${this.currentPath}`;
      const gInfo = this._activeGraphInfo();
      const gParts = [];
      if (gInfo) {
        if (this.graphView.zoom > 1) gParts.push(`${this.graphView.zoom}×`);
        if (!this.graphView.live) gParts.push('PAUSED');
        if (this.graphView.soloSeries >= 0) gParts.push(`Ch ${this.graphView.soloSeries + 1}/${gInfo.seriesCount}`);
        else if (!this.graphView.showYLines) gParts.push('Y-lines off');
      }
      const gStr = gParts.length ? ` · ${gParts.join(' · ')}` : '';
      this._simMeta.textContent = `${loc}${gStr} · ${fp.w}×${fp.h} ${fp.round ? 'Round' : 'Rect'} ${fp.color ? '64-Color' : '1-Bit B&W'}`;
    }
  }

  _buildGridRows() {
    const rows = [];
    this.cache.deck.forEach(([mod, wid], idx) => {
      const w = this.cache.widgets.get(`${mod}/${wid}`);
      const cat = this.widgetsCatalog.find((c) => c.mod === mod && c.wid === wid);
      rows.push({
        key: `deck:${mod}/${wid}`,
        type: `Deck #${idx + 1}`,
        mod,
        path: `${mod}/${wid}`,
        title: w?.schema?.title || cat?.title || wid,
        meta: `${cat?.size || w?.schema?.size || 'compact'} · #${cat?.icon || w?.schema?.icon || 0}`,
        status: w ? `Cached #${w.hash.toString(16)}` : 'Pinned',
        target: w?.target || cat?.target || `/${mod}`,
      });
    });
    for (const m of this.mounts) {
      const path = m.path || m.target || `/${m.id}`;
      const cached = this.cache.screens.get(path);
      rows.push({
        key: `mount:${m.id || path}`,
        type: 'Mount',
        mod: m.id || 'sys',
        path,
        title: m.title || m.t || path,
        meta: `icon #${m.icon || 0}`,
        status: m.badge || (cached ? `Cached #${cached.hash.toString(16)}` : 'Ready'),
        target: path,
      });
    }
    for (const s of this.layout?.screens || []) {
      rows.push({
        key: `builder:${s.path}`,
        type: 'Builder',
        mod: s.kind === 'menu' ? 'menu' : 'screen',
        path: s.path,
        title: s.title || s.path,
        meta: `${(s.elements || s.rows || []).length} els`,
        status: this.cache.screens.has(s.path) ? 'Loaded' : 'Draft',
        target: s.path,
      });
    }
    for (const w of this.widgetsCatalog) {
      if (this.cache.deck.some(([m, id]) => m === w.mod && id === w.wid)) continue;
      rows.push({
        key: `widget:${w.mod}/${w.wid}`,
        type: 'Widget',
        mod: w.mod,
        path: `${w.mod}/${w.wid}`,
        title: w.title || w.wid,
        meta: `${w.size || 'compact'} · #${w.icon || 0}`,
        status: 'Available',
        target: w.target || `/${w.mod}`,
      });
    }
    return rows;
  }

  _renderGrid() {
    if (!this._tbody) return;
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedRow = ae && this._tbody.contains?.(ae) ? ae.closest?.('tr[data-row-key]') : null;
    const focusedKey = focusedRow?.dataset?.rowKey || null;
    const rawRows = this._buildGridRows();
    const sorted = this.grid ? this.grid.sort(rawRows) : rawRows;
    const cols = this.grid ? this.grid.visible : this.columns;
    this._tbody.innerHTML = '';
    let restoreTr = null;
    for (const r of sorted) {
      const tr = document.createElement('tr');
      tr.dataset.rowKey = r.key;
      tr.tabIndex = 0;
      const isSel = r.key === this.selectedGridKey;
      tr.setAttribute('aria-selected', String(isSel));
      if (r.target) tr.dataset.target = r.target;
      if (isSel) tr.classList.add('is-sel');
      if (focusedKey && r.key === focusedKey) restoreTr = tr;
      for (const c of cols) {
        const td = document.createElement('td');
        td.textContent = String(c.get(r) ?? '');
        tr.appendChild(td);
      }
      this.grid?.appendSpacer?.(tr);
      this._tbody.appendChild(tr);
    }
    if (focusedKey) {
      const next = restoreTr || this._tbody.querySelector?.('tr[data-row-key].is-sel') || this._tbody.children?.[0];
      next?.focus?.({ preventScroll: true });
    }
  }

  _renderInspector() {
    if (!this._inspEl) return;
    const sum = this.cache.summary();
    const st = this.bleStatus || {};
    const kv = this._inspEl.querySelector('[data-k="kv"]');
    if (kv) {
      kv.innerHTML = [
        ['BLE Peer', st.ble_peer || (st.ble_registered ? 'Advertising' : 'Offline')],
        ['ATT MTU', st.ble_mtu ? `${st.ble_mtu} B` : '—'],
        ['RX / TX', `${st.ble_rx_msgs || 0} / ${st.ble_tx_msgs || 0}`],
        ['Cache Hit', `${sum.hitPct}% (${sum.schemaHits + sum.iconHits}H/${sum.schemaMisses + sum.iconMisses}M)`],
        ['Schemas', `${sum.screens} scr · ${sum.widgets} wid`],
        ['24×24 Icons', `${sum.icons} cached (${sum.iconFetches} req)`],
        ['Patches', `${sum.patchesApplied} applied`],
        ['Bindings', `${this._compiledBindings.length} active`],
      ].map(([k, v]) => `<div class="pui-insp-card"><span class="dim">${escHtml(k)}</span><b>${escHtml(v)}</b></div>`).join('');
    }
    const logEl = this._inspEl.querySelector('[data-k="log"]');
    if (logEl) {
      logEl.innerHTML = this._eventLog.map((l) => `<div>${escHtml(l)}</div>`).join('') || '<div class="dim">No events yet.</div>';
    }
  }

  saveState() {
    return {
      faceplate: this.faceplateId,
      mode: this.mode,
      path: this.currentPath,
      showSim: this.showSim,
      showGrid: this.showGrid,
      layout: this.layout,
    };
  }

  restoreState(s) {
    if (!s || typeof s !== 'object') return;
    if (s.faceplate && FACEPLATES[s.faceplate]) this.faceplateId = s.faceplate;
    if (s.mode === 'home' || s.mode === 'screen') this.mode = s.mode;
    if (typeof s.path === 'string' && s.path) this.currentPath = s.path;
    if (typeof s.showSim === 'boolean') this.showSim = s.showSim;
    if (typeof s.showGrid === 'boolean') this.showGrid = s.showGrid;
    if (s.layout && typeof s.layout === 'object') this.layout = s.layout;
    this._syncLayout();
    this._renderCanvas();
  }

  onShow() {
    this._renderCanvas();
    this._renderGrid();
  }

  onHide() {
    this.menuBar?.close?.();
  }

  dispose() {
    if (this._disposed) return;
    this._disposed = true;
    clearTimeout(this._toastTimer);
    clearTimeout(this._vibeTimer);
    while (this._boundOffs.length) {
      try { this._boundOffs.pop()(); } catch { /* ignore */ }
    }
    this.bus?.dispose?.();
    while (this._offs.length) {
      try { this._offs.pop()(); } catch { /* ignore */ }
    }
    this.app?.keys?.nav?.unregisterList?.(this._canvas);
    this.menuBar?.destroy?.();
    this._disposeHints?.();
    this._disposeHints = null;
    this.inspectorPanel?.destroy?.();
    this.builderPanel?.destroy?.();
    for (const d of this._dialogs) {
      try { d.destroy?.(); this.app?.unregisterDialog?.(d); } catch { /* ignore */ }
    }
    this._dialogs = [];
    releaseStyle();
  }
}

/* ---- 10. PEX UI Lifecycle Entry Points ------------------------------------ */

const instances = new WeakMap();
const pendingState = new WeakMap();

export function register(app, saved = null) {
  if (!app?.addWindow) return;
  if (saved) pendingState.set(app, saved);
  app.addWindow(
    WIN_ID,
    { title: 'Pebble UI', short: 'Pebble UI', group: 'Tools' },
    (el) => {
      const initial = pendingState.get(app) || saved || null;
      pendingState.delete(app);
      const win = new PebbleUiWindow(el, app, initial);
      instances.set(app, win);
      return win;
    },
  );
}

export function unregister(app) {
  instances.delete(app);
  pendingState.delete(app);
  app?.removeWindow?.(WIN_ID);
}

export function saveState(app) {
  const win = instances.get(app);
  if (win) return win.saveState();
  return pendingState.get(app) || null;
}

export function restoreState(app, state) {
  const win = instances.get(app);
  if (win) win.restoreState(state);
  else if (state) pendingState.set(app, state);
}
