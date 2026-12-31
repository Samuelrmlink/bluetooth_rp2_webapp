/**
 * Minimal, zero-dependency RFC 8949 CBOR codec for MCUmgr SMP v2 in the browser.
 * Supports unsigned/negative ints, byte strings (Uint8Array), UTF-8 text strings,
 * definite & indefinite arrays and maps, booleans, and null.
 */

const textEnc = new TextEncoder();
const textDec = new TextDecoder();

function pushHead(out, major, val) {
  const mt = (major & 7) << 5;
  if (val < 24) {
    out.push(mt | val);
  } else if (val < 0x100) {
    out.push(mt | 24, val);
  } else if (val < 0x10000) {
    out.push(mt | 25, (val >>> 8) & 0xff, val & 0xff);
  } else if (val < 0x100000000) {
    out.push(mt | 26, (val >>> 24) & 0xff, (val >>> 16) & 0xff, (val >>> 8) & 0xff, val & 0xff);
  } else {
    const hi = Math.floor(val / 0x100000000);
    const lo = val >>> 0;
    out.push(
      mt | 27,
      (hi >>> 24) & 0xff, (hi >>> 16) & 0xff, (hi >>> 8) & 0xff, hi & 0xff,
      (lo >>> 24) & 0xff, (lo >>> 16) & 0xff, (lo >>> 8) & 0xff, lo & 0xff,
    );
  }
}

function encodeInto(out, value) {
  if (value === null || value === undefined) {
    out.push(0xf6);
    return;
  }
  if (typeof value === 'boolean') {
    out.push(value ? 0xf5 : 0xf4);
    return;
  }
  if (typeof value === 'number') {
    if (!Number.isInteger(value)) {
      throw new TypeError('CBOR float encoding not needed for SMP');
    }
    if (value >= 0) {
      pushHead(out, 0, value);
    } else {
      pushHead(out, 1, -1 - value);
    }
    return;
  }
  if (typeof value === 'string') {
    const bytes = textEnc.encode(value);
    pushHead(out, 3, bytes.length);
    for (let i = 0; i < bytes.length; i++) out.push(bytes[i]);
    return;
  }
  if (value instanceof Uint8Array) {
    pushHead(out, 2, value.length);
    for (let i = 0; i < value.length; i++) out.push(value[i]);
    return;
  }
  if (Array.isArray(value)) {
    pushHead(out, 4, value.length);
    for (const item of value) encodeInto(out, item);
    return;
  }
  if (typeof value === 'object') {
    const entries = Object.entries(value).filter(([, v]) => v !== undefined);
    pushHead(out, 5, entries.length);
    for (const [k, v] of entries) {
      encodeInto(out, k);
      encodeInto(out, v);
    }
    return;
  }
  throw new TypeError(`Unsupported CBOR type: ${typeof value}`);
}

export function cborEncode(value) {
  const out = [];
  encodeInto(out, value);
  return new Uint8Array(out);
}

export function cborDecode(buf) {
  const bytes = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
  let off = 0;

  function readUint(ai) {
    if (ai < 24) return ai;
    if (ai === 24) return bytes[off++];
    if (ai === 25) {
      const v = (bytes[off] << 8) | bytes[off + 1];
      off += 2;
      return v;
    }
    if (ai === 26) {
      const v = ((bytes[off] << 24) >>> 0) + ((bytes[off + 1] << 16) | (bytes[off + 2] << 8) | bytes[off + 3]);
      off += 4;
      return v;
    }
    if (ai === 27) {
      const hi = ((bytes[off] << 24) >>> 0) + ((bytes[off + 1] << 16) | (bytes[off + 2] << 8) | bytes[off + 3]);
      const lo = ((bytes[off + 4] << 24) >>> 0) + ((bytes[off + 5] << 16) | (bytes[off + 6] << 8) | bytes[off + 7]);
      off += 8;
      return hi * 0x100000000 + lo;
    }
    throw new Error(`Invalid CBOR additional info ${ai}`);
  }

  function decodeItem() {
    if (off >= bytes.length) throw new Error('Truncated CBOR');
    const ib = bytes[off++];
    const mt = ib >>> 5;
    const ai = ib & 31;

    if (mt === 0) return readUint(ai);
    if (mt === 1) return -1 - readUint(ai);
    if (mt === 2) {
      if (ai === 31) {
        const parts = [];
        let total = 0;
        while (bytes[off] !== 0xff) {
          const chunk = decodeItem();
          parts.push(chunk);
          total += chunk.length;
        }
        off++;
        const merged = new Uint8Array(total);
        let p = 0;
        for (const c of parts) { merged.set(c, p); p += c.length; }
        return merged;
      }
      const len = readUint(ai);
      const slice = bytes.slice(off, off + len);
      off += len;
      return slice;
    }
    if (mt === 3) {
      if (ai === 31) {
        let s = '';
        while (bytes[off] !== 0xff) s += decodeItem();
        off++;
        return s;
      }
      const len = readUint(ai);
      const s = textDec.decode(bytes.subarray(off, off + len));
      off += len;
      return s;
    }
    if (mt === 4) {
      const arr = [];
      if (ai === 31) {
        while (bytes[off] !== 0xff) arr.push(decodeItem());
        off++;
      } else {
        const len = readUint(ai);
        for (let i = 0; i < len; i++) arr.push(decodeItem());
      }
      return arr;
    }
    if (mt === 5) {
      const obj = {};
      if (ai === 31) {
        while (bytes[off] !== 0xff) {
          const k = decodeItem();
          obj[k] = decodeItem();
        }
        off++;
      } else {
        const len = readUint(ai);
        for (let i = 0; i < len; i++) {
          const k = decodeItem();
          obj[k] = decodeItem();
        }
      }
      return obj;
    }
    if (mt === 6) {
      readUint(ai);
      return decodeItem();
    }
    if (mt === 7) {
      if (ai === 20) return false;
      if (ai === 21) return true;
      if (ai === 22 || ai === 23) return null;
      throw new Error(`Unsupported CBOR simple value ${ai}`);
    }
    throw new Error(`Unknown CBOR major type ${mt}`);
  }

  return decodeItem();
}

export function hexOf(bytes) {
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

export function fromHex(str) {
  const clean = str.replace(/[^0-9a-fA-F]/g, '');
  const out = new Uint8Array(clean.length / 2);
  for (let i = 0; i < out.length; i++) {
    out[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
  }
  return out;
}
