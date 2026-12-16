// How a characteristic's value is shown and typed, what it permits, and how
// its UUID reads. DOM-free, so all of it is unit-tested (tests/unit/gattfmt.test.js).
//
// Values travel as lowercase hex (the firmware's form, both ways). A format
// is a view of those bytes:
//   hex            "64 00 ff"
//   dec / dec:u8   "100 0 255"   -- each byte in decimal (unsigned)
//   dec:i8         "100 0 -1"    -- each byte in decimal (signed)
//   dec:u16le/be, dec:i16le/be, dec:u32le/be, dec:i32le/be, dec:u64le/be, dec:i64le/be
//   dec:ule / dec:ube -- whole value as one unsigned integer (LE / BE)
//   str            UTF-8 text; \0 null terminators are hidden in display, while
//                  other non-printable bytes appear as \xNN (\n \r \t \\).

import { shortUuid, uuidLabel } from './gattdb.js';

export const FORMATS = [
  ['hex', 'Hex'],
  ['dec', 'Decimal'],
  ['str', 'String'],
];

export const WRITE_FORMATS = [
  ['same', 'Same as view'],
  ['hex', 'Hex'],
  ['text', 'Text (UTF-8)'],
  ['text_nul', 'Text + NUL'],
  ['str', 'Escaped (\\xNN)'],
  ['dec', 'Decimal (bytes)'],
  ['dec:u16le', 'uint16 LE'],
  ['dec:u16be', 'uint16 BE'],
  ['dec:u32le', 'uint32 LE'],
  ['dec:u32be', 'uint32 BE'],
  ['b64', 'Base64'],
];

export const resolveWriteFormat = (writeFmt, viewFmt) =>
  (!writeFmt || writeFmt === 'same') ? viewFmt : writeFmt;

export const DEC_TYPES = [
  ['u8', 'Bytes (uint8)', 1, false, false],
  ['i8', 'Signed bytes (int8)', 1, true, false],
  ['u16', 'uint16', 2, false, true],
  ['i16', 'int16', 2, true, true],
  ['u32', 'uint32', 4, false, true],
  ['i32', 'int32', 4, true, true],
  ['u64', 'uint64', 8, false, true],
  ['i64', 'int64', 8, true, true],
  ['u', 'Whole value (uint)', 0, false, true],
];

export const DEC_ENDIANS = [
  ['le', 'Little-endian'],
  ['be', 'Big-endian'],
];

const DEC_TYPE_MAP = new Map(DEC_TYPES.map((t) => [t[0], { id: t[0], label: t[1], width: t[2], signed: t[3], hasEndian: t[4] }]));

// Parse a stored format string (e.g. 'hex', 'str', 'dec', 'dec:u16le', 'dec:ube')
// into { base: 'hex'|'dec'|'str', decType, endian, hasEndian }.
export function parseFormat(fmt) {
  if (fmt === 'str') return { base: 'str', decType: 'u8', endian: 'le', hasEndian: false };
  if (fmt === 'dec' || fmt === 'dec:u8') return { base: 'dec', decType: 'u8', endian: 'le', hasEndian: false };
  if (typeof fmt === 'string' && fmt.startsWith('dec:')) {
    const rest = fmt.slice(4);
    if (rest === 'i8') return { base: 'dec', decType: 'i8', endian: 'le', hasEndian: false };
    const m = rest.match(/^(u16|i16|u32|i32|u64|i64|u)(le|be)$/);
    if (m) return { base: 'dec', decType: m[1], endian: m[2], hasEndian: true };
    return { base: 'dec', decType: 'u8', endian: 'le', hasEndian: false };
  }
  return { base: 'hex', decType: 'u8', endian: 'le', hasEndian: false };
}

export function buildFormat(base, decType = 'u8', endian = 'le') {
  if (base === 'str') return 'str';
  if (base !== 'dec') return 'hex';
  const info = DEC_TYPE_MAP.get(decType);
  if (!info || info.id === 'u8') return 'dec';
  if (!info.hasEndian) return `dec:${info.id}`;
  const end = endian === 'be' ? 'be' : 'le';
  return `dec:${info.id}${end}`;
}

export function formatPlaceholder(fmt) {
  if (fmt === 'text') return 'UTF-8 text, e.g. hello';
  if (fmt === 'text_nul') return 'UTF-8 text + \\0, e.g. hello';
  if (fmt === 'b64') return 'Base64, e.g. bW9jaw==';
  const f = parseFormat(fmt);
  if (f.base === 'hex') return 'hex, e.g. 01 a0 or 0x01, 0xa0';
  if (f.base === 'str') return 'escaped text (\\xNN, \\0, \\n)';
  const info = DEC_TYPE_MAP.get(f.decType);
  if (!info || info.id === 'u8') return 'bytes, e.g. 1 160';
  if (info.id === 'i8') return 'signed bytes, e.g. -1 127';
  const ord = f.endian === 'be' ? 'BE' : 'LE';
  if (info.id === 'u') return `integer (${ord}), e.g. 1000`;
  return `${info.id} ${ord}, e.g. ${info.signed ? '-50 1000' : '1000'}`;
}

export function formatLabel(fmt) {
  const f = parseFormat(fmt);
  if (f.base === 'hex') return 'Hex';
  if (f.base === 'str') return 'String';
  const info = DEC_TYPE_MAP.get(f.decType);
  if (!info || info.id === 'u8') return 'Decimal (bytes)';
  if (!info.hasEndian) return info.label;
  return `${info.id === 'u' ? 'Whole' : info.id} ${f.endian.toUpperCase()}`;
}

const B64_CHARS = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
function toBase64(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i += 3) {
    const a = bytes[i];
    const b = i + 1 < bytes.length ? bytes[i + 1] : 0;
    const c = i + 2 < bytes.length ? bytes[i + 2] : 0;
    const n = (a << 16) | (b << 8) | c;
    out += B64_CHARS[(n >> 18) & 63] + B64_CHARS[(n >> 12) & 63]
      + (i + 1 < bytes.length ? B64_CHARS[(n >> 6) & 63] : '=')
      + (i + 2 < bytes.length ? B64_CHARS[n & 63] : '=');
  }
  return out;
}

// Copy-to-clipboard options for a GATT characteristic's raw hex value.
export function copyVariants(hex, fmt = 'hex') {
  const b = toBytes(hex);
  const f = parseFormat(fmt);
  const out = [];
  const hexSpaced = [...b].map((x) => x.toString(16).padStart(2, '0')).join(' ');
  const hexCompact = [...b].map((x) => x.toString(16).padStart(2, '0')).join('');
  const hexC = [...b].map((x) => `0x${x.toString(16).padStart(2, '0')}`).join(', ');
  const decBytes = [...b].join(' ');
  const strVal = formatValue(hex, 'str');

  if (f.base !== 'hex') {
    const cur = formatValue(hex, fmt);
    if (cur) out.push({ id: 'current', label: `Current (${formatLabel(fmt)})`, text: cur });
  }
  out.push({ id: 'hex_spaced', label: 'Hex (spaces)', text: hexSpaced });
  out.push({ id: 'hex_compact', label: 'Hex (no spaces)', text: hexCompact });
  if (b.length) out.push({ id: 'hex_c', label: 'Hex (0x, comma)', text: hexC });
  if (!(f.base === 'dec' && f.decType === 'u8') && b.length) {
    out.push({ id: 'dec_bytes', label: 'Decimal (bytes)', text: decBytes });
  }
  if (f.base !== 'str' && strVal) {
    out.push({ id: 'str', label: 'String', text: strVal });
  }
  if (b.length) out.push({ id: 'b64', label: 'Base64', text: toBase64(b) });
  return out;
}

const toBytes = (hex) => {
  const h = String(hex || '').replace(/[^0-9a-f]/gi, '');
  const out = new Uint8Array(h.length >> 1);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(h.substr(i * 2, 2), 16);
  return out;
};
const toHex = (bytes) => [...bytes].map((b) => b.toString(16).padStart(2, '0')).join('');

const ESC_OUT = { 9: '\\t', 10: '\\n', 13: '\\r', 92: '\\\\' };

function decodeBigInt(slice, endian, signed) {
  let v = 0n;
  if (endian === 'be') {
    for (let i = 0; i < slice.length; i++) v = (v << 8n) | BigInt(slice[i]);
  } else {
    for (let i = slice.length - 1; i >= 0; i--) v = (v << 8n) | BigInt(slice[i]);
  }
  if (signed && slice.length > 0) {
    const bits = BigInt(slice.length * 8);
    const signBit = 1n << (bits - 1n);
    if (v >= signBit) v -= (1n << bits);
  }
  return v;
}

function encodeBigInt(val, width, endian, signed) {
  const bits = BigInt(width * 8);
  const min = signed ? -(1n << (bits - 1n)) : 0n;
  const max = signed ? (1n << (bits - 1n)) - 1n : (1n << bits) - 1n;
  if (val < min || val > max) return null;
  let u = val < 0n ? val + (1n << bits) : val;
  const out = new Uint8Array(width);
  if (endian === 'be') {
    for (let i = width - 1; i >= 0; i--) { out[i] = Number(u & 0xffn); u >>= 8n; }
  } else {
    for (let i = 0; i < width; i++) { out[i] = Number(u & 0xffn); u >>= 8n; }
  }
  return out;
}

function formatDec(b, f) {
  if (!b.length) return '';
  const info = DEC_TYPE_MAP.get(f.decType) || DEC_TYPE_MAP.get('u8');
  if (info.id === 'u8') return [...b].join(' ');
  if (info.id === 'i8') return [...b].map((x) => (x >= 128 ? x - 256 : x)).join(' ');
  if (info.width === 0) {
    return decodeBigInt(b, f.endian, false).toString();
  }
  const w = info.width;
  if (b.length < w) {
    const raw = [...b].map((x) => x.toString(16).padStart(2, '0')).join(' ');
    return `(need ${w} B, got ${b.length} B: ${raw})`;
  }
  const vals = [];
  let off = 0;
  for (; off + w <= b.length; off += w) {
    vals.push(decodeBigInt(b.subarray(off, off + w), f.endian, info.signed).toString());
  }
  if (off < b.length) {
    const rem = [...b.subarray(off)].map((x) => x.toString(16).padStart(2, '0')).join(' ');
    vals.push(`(+${b.length - off} B: ${rem})`);
  }
  return vals.join(' ');
}

export function formatValue(hex, fmt) {
  const b = toBytes(hex);
  const f = parseFormat(fmt);
  if (f.base === 'dec') return formatDec(b, f);
  if (f.base === 'str') {
    // Decode strictly so invalid sequences can be shown as the bytes they are.
    // C-string semantics: stop at the first NUL (0x00) and discard trailing bytes
    // in String view (all bytes remain visible in Hex).
    let out = '';
    let i = 0;
    while (i < b.length) {
      const c = b[i];
      if (c === 0) break;
      const need = c >= 0xf0 && c <= 0xf4 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 && c <= 0xdf ? 2 : c < 0x80 ? 1 : 0;
      if (need > 1 && i + need <= b.length) {
        try {
          out += new TextDecoder('utf-8', { fatal: true }).decode(b.subarray(i, i + need));
          i += need;
          continue;
        } catch { /* not valid: fall through to \x */ }
      }
      if (need === 1 && c >= 0x20 && c !== 0x7f && c !== 92) out += String.fromCharCode(c);
      else if (ESC_OUT[c] !== undefined) out += ESC_OUT[c];
      else out += `\\x${c.toString(16).padStart(2, '0')}`;
      i += 1;
    }
    return out;
  }
  return [...b].map((x) => x.toString(16).padStart(2, '0')).join(' ');
}

function fromBase64(text) {
  const s = String(text ?? '').replace(/\s+/g, '').replace(/-/g, '+').replace(/_/g, '/');
  if (!s) return { ok: true, bytes: new Uint8Array(0) };
  if (s.length % 4 === 1 || !/^[A-Za-z0-9+/]*={0,2}$/.test(s)) {
    return { ok: false, error: 'invalid Base64' };
  }
  const pad = s.endsWith('==') ? 2 : s.endsWith('=') ? 1 : 0;
  const clean = s.replace(/=+$/, '');
  const fullLen = s.length + ((4 - (s.length % 4)) % 4);
  const effPad = pad || (fullLen - clean.length);
  const out = [];
  for (let i = 0; i < clean.length; i += 4) {
    const a = B64_CHARS.indexOf(clean[i]);
    const b = i + 1 < clean.length ? B64_CHARS.indexOf(clean[i + 1]) : 0;
    const c = i + 2 < clean.length ? B64_CHARS.indexOf(clean[i + 2]) : 0;
    const d = i + 3 < clean.length ? B64_CHARS.indexOf(clean[i + 3]) : 0;
    if (a < 0 || b < 0 || c < 0 || d < 0) return { ok: false, error: 'invalid Base64' };
    const n = (a << 18) | (b << 12) | (c << 6) | d;
    out.push((n >> 16) & 255);
    if (i + 2 < clean.length) out.push((n >> 8) & 255);
    if (i + 3 < clean.length) out.push(n & 255);
  }
  if (effPad > 2) return { ok: false, error: 'invalid Base64 padding' };
  return { ok: true, bytes: new Uint8Array(out) };
}

// Typed text -> { ok, hex } or { ok: false, error }.
export function parseInput(text, fmt) {
  const t = String(text ?? '');
  if (fmt === 'text' || fmt === 'text_nul') {
    const bytes = new TextEncoder().encode(t);
    const hex = toHex(bytes);
    return { ok: true, hex: fmt === 'text_nul' ? `${hex}00` : hex };
  }
  if (fmt === 'b64') {
    const r = fromBase64(t);
    return r.ok ? { ok: true, hex: toHex(r.bytes) } : r;
  }
  const f = parseFormat(fmt);
  if (f.base === 'dec') {
    const info = DEC_TYPE_MAP.get(f.decType) || DEC_TYPE_MAP.get('u8');
    const parts = t.trim() ? t.trim().split(/[\s,]+/) : [];
    if (!parts.length) return { ok: true, hex: '' };
    if (info.id === 'u8') {
      const out = [];
      for (const p of parts) {
        if (!/^\d+$/.test(p) || Number(p) > 255) return { ok: false, error: `"${p}" is not a byte (0–255)` };
        out.push(Number(p));
      }
      return { ok: true, hex: toHex(out) };
    }
    if (info.width === 0) {
      if (parts.length !== 1) return { ok: false, error: 'enter a single non-negative integer' };
      const p = parts[0];
      if (!/^\d+$/.test(p)) return { ok: false, error: `"${p}" is not an unsigned integer` };
      let v = BigInt(p);
      const bytes = [];
      do { bytes.push(Number(v & 0xffn)); v >>= 8n; } while (v > 0n);
      if (f.endian === 'be') bytes.reverse();
      return { ok: true, hex: toHex(bytes) };
    }
    const re = info.signed ? /^-?\d+$/ : /^\d+$/;
    const out = [];
    for (const p of parts) {
      if (!re.test(p)) return { ok: false, error: `"${p}" is not a valid ${info.id}` };
      const enc = encodeBigInt(BigInt(p), info.width, f.endian, info.signed);
      if (!enc) return { ok: false, error: `"${p}" is out of range for ${info.id}` };
      out.push(...enc);
    }
    return { ok: true, hex: toHex(out) };
  }
  if (f.base === 'str') {
    const out = [];
    const enc = new TextEncoder();
    for (let i = 0; i < t.length; i++) {
      if (t[i] !== '\\') { out.push(...enc.encode(t[i] === undefined ? '' : String.fromCodePoint(t.codePointAt(i)))); if (t.codePointAt(i) > 0xffff) i++; continue; }
      const n = t[i + 1];
      const simple = { 0: 0, n: 10, r: 13, t: 9, '\\': 92 };
      if (n in simple) { out.push(simple[n]); i++; continue; }
      if (n === 'x' && /^[0-9a-f]{2}$/i.test(t.slice(i + 2, i + 4))) { out.push(parseInt(t.slice(i + 2, i + 4), 16)); i += 3; continue; }
      return { ok: false, error: `unknown escape \\${n ?? ''} (use \\xNN, \\0, \\n, \\r, \\t, \\\\)` };
    }
    return { ok: true, hex: toHex(out) };
  }
  const h = t.replace(/0x/gi, '').replace(/[\s:,\-{}\[\];]/g, '');
  if (!/^[0-9a-f]*$/i.test(h)) return { ok: false, error: 'hex digits only' };
  if (h.length % 2) return { ok: false, error: 'an odd number of hex digits' };
  return { ok: true, hex: h.toLowerCase() };
}

export const byteLength = (hex) => String(hex || '').replace(/[^0-9a-f]/gi, '').length >> 1;

// What a characteristic IS when we know it, so its value starts readable:
// strings from Device Information and GAP, a percentage as decimal.
const DEFAULTS = {
  '2a00': 'str', '2a24': 'str', '2a25': 'str', '2a26': 'str', '2a27': 'str', '2a28': 'str', '2a29': 'str',
  '2a19': 'dec',
};
export function defaultFormat(charUuid) {
  return DEFAULTS[shortUuid(charUuid)] || 'hex';
}

// The key a remembered format is stored under.
export const formatKey = (svcUuid, charUuid) => `${shortUuid(svcUuid)}/${shortUuid(charUuid)}`;

// Remember a choice, capped so the browser's store cannot grow without end:
// oldest first out (insertion order), and a re-chosen key moves to the end.
export function rememberFormat(map, key, fmt, cap = 500) {
  const next = { ...(map || {}) };
  delete next[key];
  next[key] = fmt;
  const keys = Object.keys(next);
  for (let i = 0; i < keys.length - cap; i++) delete next[keys[i]];
  return next;
}

const PERM_NAMES = [
  ['read', 'Read'],
  ['write', 'Write'],
  ['write_no_response', 'Write (no response)'],
  ['notify', 'Notify'],
  ['indicate', 'Indicate'],
  ['authenticated_signed_writes', 'Signed write'],
  ['broadcast', 'Broadcast'],
  ['extended', 'Extended properties'],
];
export function permissions(flags = []) {
  const f = new Set(flags);
  return PERM_NAMES.filter(([k]) => f.has(k)).map(([, label]) => label);
}

// Which controls a characteristic gets: only what it permits.
export function actionsFor(flags = []) {
  const f = new Set(flags);
  const write = f.has('write');
  const writeNoResp = f.has('write_no_response');
  return {
    read: f.has('read'),
    notify: f.has('notify'),
    indicate: f.has('indicate'),
    write: write || writeNoResp,
    // The "with response" choice exists only when both kinds are allowed;
    // otherwise the one that is allowed is used.
    chooseResponse: write && writeNoResp,
    response: write,
  };
}

// A 16-bit UUID (or a SIG-base 128-bit one, which is the same thing) always
// shows; a custom 128-bit one shows as its name when known, else full when
// `full` or `fitsFull` is true, otherwise abbreviated.
export function uuidDisplay(uuid, full = false, fitsFull = false) {
  const s = shortUuid(uuid);
  const is128 = s.length > 8;
  const label = uuidLabel(uuid);
  const name = label !== s ? label.slice(s.length).trim() : '';
  if (!is128) return { text: name ? `${s} ${name}` : s, title: s, is128 };
  const short = `${s.slice(0, 8)}…`;
  if (full) return { text: s, title: s, is128, name };
  if (name) return { text: name, title: s, is128, name };
  return { text: fitsFull ? s : short, title: s, is128, name };
}
