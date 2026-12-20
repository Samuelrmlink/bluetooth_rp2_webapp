// Read-only pure-JS SQLite 3 B-tree reader (ported from km003c_rp2_webapp/web/js/sqlite.js).

const MAGIC = 'SQLite format 3\0';

export class SqliteError extends Error {}

function u8(view, off) { return view.getUint8(off); }
function u16(view, off) { return view.getUint16(off); }
function u32(view, off) { return view.getUint32(off); }

function varint(bytes, off) {
  let v = 0n;
  for (let i = 0; i < 8; i++) {
    const b = bytes[off + i];
    if (b === undefined) throw new SqliteError('truncated file');
    v = (v << 7n) | BigInt(b & 0x7f);
    if ((b & 0x80) === 0) return [v, off + i + 1];
  }
  const b = bytes[off + 8];
  if (b === undefined) throw new SqliteError('truncated file');
  v = (v << 8n) | BigInt(b);
  return [v, off + 9];
}

function readValue(bytes, view, off, serial, textDecoder) {
  if (serial === 0) return [null, off];
  if (serial >= 1 && serial <= 6) {
    const len = [0, 1, 2, 3, 4, 6, 8][serial];
    let v = 0n;
    for (let i = 0; i < len; i++) v = (v << 8n) | BigInt(bytes[off + i]);
    const bits = BigInt(len * 8);
    if (v >= 1n << (bits - 1n)) v -= 1n << bits;
    return [Number(v), off + len];
  }
  if (serial === 7) return [view.getFloat64(off), off + 8];
  if (serial === 8) return [0, off];
  if (serial === 9) return [1, off];
  if (serial >= 12 && serial % 2 === 0) {
    const len = (serial - 12) / 2;
    return [bytes.slice(off, off + len), off + len];
  }
  if (serial >= 13 && serial % 2 === 1) {
    const len = (serial - 13) / 2;
    return [textDecoder.decode(bytes.slice(off, off + len)), off + len];
  }
  throw new SqliteError(`unknown column type ${serial}`);
}

export class SqliteFile {
  constructor(bytes) {
    this.bytes = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    if (this.bytes.length < 100) throw new SqliteError('too short to be a database');
    for (let i = 0; i < MAGIC.length; i++) {
      if (this.bytes[i] !== MAGIC.charCodeAt(i)) throw new SqliteError('not a SQLite database');
    }
    this.view = new DataView(this.bytes.buffer, this.bytes.byteOffset, this.bytes.byteLength);
    const ps = u16(this.view, 16);
    this.pageSize = ps === 1 ? 65536 : ps;
    if (this.pageSize < 512 || (this.pageSize & (this.pageSize - 1)) !== 0) {
      throw new SqliteError(`implausible page size ${this.pageSize}`);
    }
    this.reserved = u8(this.view, 20);
    const enc = u32(this.view, 56);
    if (enc === 2 || enc === 3) throw new SqliteError('UTF-16 databases are not supported');
    this.decoder = new TextDecoder('utf-8');
  }

  _page(n) {
    const off = (n - 1) * this.pageSize;
    if (off + this.pageSize > this.bytes.length) throw new SqliteError(`page ${n} is past the end of the file`);
    return off;
  }

  _walk(root, onRow) {
    const seen = new Set();
    const stack = [root];
    while (stack.length) {
      const pageNo = stack.pop();
      if (seen.has(pageNo)) throw new SqliteError('cycle in the page tree');
      seen.add(pageNo);
      const base = this._page(pageNo);
      const hdr = base + (pageNo === 1 ? 100 : 0);
      const type = this.bytes[hdr];
      const cells = u16(this.view, hdr + 3);
      const cellPtrs = hdr + (type === 2 || type === 5 ? 12 : 8);

      if (type === 5) {
        const kids = [];
        for (let i = 0; i < cells; i++) {
          const cp = base + u16(this.view, cellPtrs + i * 2);
          kids.push(u32(this.view, cp));
        }
        kids.push(u32(this.view, hdr + 8));
        for (let i = kids.length - 1; i >= 0; i--) stack.push(kids[i]);
        continue;
      }
      if (type !== 13) {
        throw new SqliteError(`unsupported page type ${type} — index or WAL databases are not supported`);
      }

      for (let i = 0; i < cells; i++) {
        const cp = base + u16(this.view, cellPtrs + i * 2);
        let off = cp;
        let payloadLen;
        [payloadLen, off] = varint(this.bytes, off);
        [, off] = varint(this.bytes, off);
        const usable = this.pageSize - this.reserved;
        const maxLocal = usable - 35;
        if (Number(payloadLen) > maxLocal) {
          throw new SqliteError('rows larger than one page are not supported');
        }
        onRow(this._record(off, Number(payloadLen)));
      }
    }
  }

  _record(off, len) {
    const end = off + len;
    let p = off;
    let hdrLen;
    [hdrLen, p] = varint(this.bytes, p);
    const typesEnd = off + Number(hdrLen);
    const serials = [];
    while (p < typesEnd) {
      let s;
      [s, p] = varint(this.bytes, p);
      serials.push(Number(s));
    }
    const out = [];
    let v = typesEnd;
    for (const s of serials) {
      let value;
      [value, v] = readValue(this.bytes, this.view, v, s, this.decoder);
      out.push(value);
    }
    if (v > end) throw new SqliteError('record runs past its cell');
    return out;
  }

  tables() {
    if (this._tables) return this._tables;
    const out = [];
    this._walk(1, (row) => {
      if (row[0] !== 'table') return;
      out.push({ name: row[1], root: row[3], sql: row[4] || '', columns: columnsOf(row[4] || '') });
    });
    this._tables = out;
    return out;
  }

  *rows(name) {
    const t = this.tables().find((x) => x.name.toLowerCase() === String(name).toLowerCase());
    if (!t) throw new SqliteError(`no table named ${name}`);
    const rows = [];
    this._walk(t.root, (r) => rows.push(r));
    for (const r of rows) {
      const o = {};
      for (let i = 0; i < t.columns.length; i++) o[t.columns[i]] = r[i];
      for (let i = 0; i < t.columns.length; i++) {
        const lower = t.columns[i].toLowerCase();
        if (lower !== t.columns[i] && !(lower in o)) {
          Object.defineProperty(o, lower, { value: r[i], enumerable: false });
        }
      }
      yield o;
    }
  }
}

function columnsOf(sql) {
  const open = sql.indexOf('(');
  const close = sql.lastIndexOf(')');
  if (open === -1 || close <= open) return [];
  const body = sql.slice(open + 1, close);

  const parts = [];
  let cur = '';
  let depth = 0;
  let quote = null;
  for (const ch of body) {
    if (quote) {
      cur += ch;
      if (ch === quote) quote = null;
      continue;
    }
    if (ch === '"' || ch === "'" || ch === '`') {
      quote = ch;
      cur += ch;
      continue;
    }
    if (ch === '[') {
      quote = ']';
      cur += ch;
      continue;
    }
    if (ch === '(') depth++;
    if (ch === ')') depth--;
    if (ch === ',' && depth === 0) {
      parts.push(cur);
      cur = '';
      continue;
    }
    cur += ch;
  }
  parts.push(cur);

  const CONSTRAINT = /^(primary|unique|check|foreign|constraint)\b/i;
  const out = [];
  for (const raw of parts) {
    const part = raw.trim();
    if (!part || CONSTRAINT.test(part)) continue;
    const q = part[0];
    const closer = q === '[' ? ']' : q === '"' || q === "'" || q === '`' ? q : null;
    if (closer) {
      const end = part.indexOf(closer, 1);
      if (end > 0) {
        out.push(part.slice(1, end));
        continue;
      }
    }
    out.push(part.split(/\s+/)[0]);
  }
  return out;
}

export function openSqlite(bytes) {
  return new SqliteFile(bytes);
}

export function looksLikeSqlite(bytes) {
  if (!bytes || bytes.length < MAGIC.length) return false;
  for (let i = 0; i < MAGIC.length; i++) {
    if (bytes[i] !== MAGIC.charCodeAt(i)) return false;
  }
  return true;
}
