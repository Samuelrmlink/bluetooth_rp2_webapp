/**
 * Self-contained POSIX ustar Archive Encoder/Parser & Gzip Decompressor.
 *
 * Compatible with BTGW's firmware src/fs/fs_untar.c, POST /api/fs/tar, and
 * GNU/BSD/Python tarballs (ustar prefix, GNU 'L' longname, PAX 'x'/'g').
 */

const BLOCK = 512;
const encUtf8 = new TextEncoder();
const decUtf8 = new TextDecoder();

export const TAR_PATH_MAX = 127;
export const TAR_FILE_MAX = 16 * 1024 * 1024;

export function isGzipBytes(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  return u8.length >= 2 && u8[0] === 0x1f && u8[1] === 0x8b;
}

/**
 * If `bytes` is gzip-compressed (e.g., `.tar.gz`), decompress it into raw `.tar`
 * bytes using the browser/Node native `DecompressionStream('gzip')`.
 */
export async function maybeGunzip(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (!isGzipBytes(u8)) return u8;
  if (typeof globalThis.DecompressionStream !== 'function') {
    throw new Error('This browser does not support DecompressionStream("gzip"). Upload an uncompressed .tar file instead.');
  }
  const ds = new globalThis.DecompressionStream('gzip');
  const writer = ds.writable.getWriter();
  writer.write(u8);
  writer.close();
  const chunks = [];
  let total = 0;
  const reader = ds.readable.getReader();
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    total += value.length;
  }
  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) { out.set(c, off); off += c.length; }
  return out;
}

function readStr(b, off, len) {
  const s = b.subarray(off, off + len);
  const z = s.indexOf(0);
  return decUtf8.decode(z < 0 ? s : s.subarray(0, z));
}

function readOctal(b, off, len) {
  if (b[off] & 0x80) {
    let v = b[off] & 0x3f;
    for (let i = 1; i < len; i++) v = v * 256 + b[off + i];
    return v;
  }
  const t = readStr(b, off, len).trim();
  return t ? parseInt(t, 8) : 0;
}

function verifyHeaderChecksum(h) {
  let sum = 0;
  for (let i = 0; i < BLOCK; i++) sum += (i >= 148 && i < 156) ? 32 : h[i];
  return sum === readOctal(h, 148, 8);
}

/**
 * Return true if `bytes` begins with a valid POSIX ustar header ("ustar" at
 * offset 257 and a valid header checksum).
 */
export function isUstarTar(bytes) {
  const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (b.length < BLOCK) return false;
  if (
    b[257] !== 0x75 || // u
    b[258] !== 0x73 || // s
    b[259] !== 0x74 || // t
    b[260] !== 0x61 || // a
    b[261] !== 0x72 || // r
    (b[262] !== 0x00 && b[262] !== 0x20)
  ) {
    return false;
  }
  return verifyHeaderChecksum(b.subarray(0, BLOCK));
}

function parsePax(b) {
  const out = {};
  const s = decUtf8.decode(b);
  let i = 0;
  while (i < s.length) {
    const sp = s.indexOf(' ', i);
    if (sp < 0) break;
    const n = parseInt(s.slice(i, sp), 10);
    if (!(n > 0)) break;
    const rec = s.slice(sp + 1, i + n - 1);
    const eq = rec.indexOf('=');
    if (eq > 0) out[rec.slice(0, eq)] = rec.slice(eq + 1);
    i += n;
  }
  return out;
}

/**
 * Parse a raw (uncompressed) POSIX ustar / GNU / PAX tar archive into entries.
 * Returns { files: [{ path, data }], dirs: [path], skipped: [{ path, why }], totalBytes }.
 */
export function parseTar(bytes, { maxFileBytes = TAR_FILE_MAX } = {}) {
  const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const limitBytes = Number(maxFileBytes) > 0 ? Number(maxFileBytes) : TAR_FILE_MAX;
  const files = [];
  const dirs = [];
  const skipped = [];
  let off = 0;
  let longName = null;
  let local = {};
  let globalMeta = {};
  let sawEnd = false;

  while (off + BLOCK <= b.length) {
    const h = b.subarray(off, off + BLOCK);
    if (h.every((x) => x === 0)) {
      sawEnd = true;
      break;
    }
    if (!verifyHeaderChecksum(h)) {
      if (!files.length && !dirs.length && !skipped.length) {
        throw new Error('Not a valid tar archive (bad header checksum at byte 0)');
      }
      throw new Error(`Corrupt tar archive: bad checksum at byte ${off}`);
    }

    const type = String.fromCharCode(h[156]);
    let size = readOctal(h, 124, 12);
    const isUstar = readStr(h, 257, 6).startsWith('ustar');
    let name = readStr(h, 0, 100);
    const prefix = isUstar ? readStr(h, 345, 155) : '';
    if (prefix) name = `${prefix}/${name}`;

    const dataOff = off + BLOCK;
    const nextOff = dataOff + Math.ceil(size / BLOCK) * BLOCK;

    if (type === 'L' || type === 'K' || type === 'x' || type === 'g') {
      if (dataOff + size > b.length) throw new Error('Truncated tar metadata entry');
      const metaBytes = b.subarray(dataOff, dataOff + size);
      if (type === 'L') longName = readStr(metaBytes, 0, metaBytes.length);
      else if (type === 'x') local = parsePax(metaBytes);
      else if (type === 'g') globalMeta = { ...globalMeta, ...parsePax(metaBytes) };
      off = nextOff;
      continue;
    }

    const meta = { ...globalMeta, ...local };
    if (meta.path) name = meta.path;
    if (longName != null) name = longName;
    if (meta.size != null && /^\d+$/.test(meta.size)) size = Number(meta.size);
    longName = null;
    local = {};

    const realNext = dataOff + Math.ceil(size / BLOCK) * BLOCK;
    const path = name.replace(/^(\.\/)+/, '').replace(/\/+$/, '');
    const isFile = type === '0' || type === '\0' || type === '' || type === '7';
    const isDir = type === '5' || (isFile && name.endsWith('/') && size === 0);

    if (!path || path === '.') {
      // root "." entry
    } else if (path.startsWith('/') || path.split('/').some((seg) => seg === '..' || seg === '')) {
      skipped.push({ path, why: 'unsafe path' });
    } else if (isDir) {
      dirs.push(path);
    } else if (isFile) {
      if (dataOff + size > b.length) throw new Error(`Truncated tar entry: ${path}`);
      if (size > limitBytes) {
        skipped.push({ path, why: `exceeds ${Math.round(limitBytes / (1024 * 1024))} MiB file limit` });
      } else {
        files.push({ path, data: b.slice(dataOff, dataOff + size) });
      }
    } else {
      skipped.push({ path, why: `unsupported entry type '${type}'` });
    }
    off = realNext;
  }

  if (!sawEnd) {
    throw new Error('Incomplete tar archive (missing zero EOF blocks)');
  }

  const totalBytes = files.reduce((s, f) => s + f.data.length, 0);
  return { files, dirs, skipped, totalBytes };
}

function writeOctal(h, off, width, value) {
  let v = value >>> 0;
  h[off + width - 1] = 0;
  for (let i = width - 1; i-- > 0;) {
    h[off + i] = 0x30 + (v & 7);
    v = Math.floor(v / 8);
  }
}

function makeTarHeader(name, isDir, size, mtime) {
  const h = new Uint8Array(BLOCK);
  const raw = encUtf8.encode(name);
  if (raw.length <= 100) {
    h.set(raw, 0);
  } else {
    let cut = -1;
    for (let i = 0; i < raw.length && i <= 155; i++) {
      if (raw[i] === 0x2f && raw.length - i - 1 <= 100 && raw.length - i - 1 > 0) {
        cut = i;
        break;
      }
    }
    if (cut < 0) throw new Error(`Path too long for ustar header: ${name}`);
    h.set(raw.subarray(0, cut), 345);
    h.set(raw.subarray(cut + 1), 0);
  }
  writeOctal(h, 100, 8, isDir ? 0o755 : 0o644);
  writeOctal(h, 108, 8, 0);
  writeOctal(h, 116, 8, 0);
  writeOctal(h, 124, 12, isDir ? 0 : size);
  writeOctal(h, 136, 12, mtime >>> 0);
  h[156] = isDir ? 0x35 : 0x30;
  h.set([0x75, 0x73, 0x74, 0x61, 0x72, 0], 257); // "ustar\0"
  h[263] = 0x30;
  h[264] = 0x30;
  h.set([0x62, 0x74, 0x67, 0x77], 265); // uname "btgw"
  h.set([0x62, 0x74, 0x67, 0x77], 297); // gname "btgw"
  h.fill(0x20, 148, 156);
  let sum = 0;
  for (let i = 0; i < BLOCK; i++) sum += h[i];
  writeOctal(h, 148, 7, sum);
  h[155] = 0x20;
  return h;
}

/**
 * Encode `[{ name, dir?, data?: Uint8Array|string }]` into a POSIX ustar `.tar`.
 */
export function encodeTar(entries, mtime = 0) {
  const parts = [];
  for (const e of entries) {
    const isDir = !!e.dir;
    let name = String(e.name || '').replace(/^\/+/, '');
    if (!name) continue;
    if (isDir && !name.endsWith('/')) name += '/';
    const data = isDir
      ? new Uint8Array(0)
      : (e.data instanceof Uint8Array ? e.data : encUtf8.encode(String(e.data ?? '')));
    parts.push(makeTarHeader(name, isDir, data.length, mtime));
    if (!isDir && data.length > 0) {
      parts.push(data);
      const pad = (BLOCK - (data.length % BLOCK)) % BLOCK;
      if (pad) parts.push(new Uint8Array(pad));
    }
  }
  parts.push(new Uint8Array(BLOCK * 2)); // two 512-byte EOF blocks
  const total = parts.reduce((n, p) => n + p.length, 0);
  const out = new Uint8Array(total);
  let off = 0;
  for (const p of parts) { out.set(p, off); off += p.length; }
  return out;
}
