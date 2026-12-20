// Power-Z (ChargerLab) KM003C cloud firmware finder — browser side.
// Pure-JS HMAC-SHA1 Aliyun OSS V1 signer (works over plain HTTP/BLE/Serial
// where crypto.subtle is unavailable) + bundled official fallback list.
// Ported from km003c_rp2_webapp/web/js/flash/cloud.js.

const HOST = 'product-km003c.oss-cn-hangzhou.aliyuncs.com';
const BUCKET = 'product-km003c';
const LS_AK_KEY = 'btgw.km003c.oss.ak';
const LS_SECRET_KEY = 'btgw.km003c.oss.secret';

function getStoredCred(k) {
  try { return (typeof localStorage !== 'undefined' && localStorage.getItem(k)) || ''; } catch { return ''; }
}

export function setCloudCredentials(ak = '', secret = '') {
  try {
    if (typeof localStorage === 'undefined') return;
    if (ak) localStorage.setItem(LS_AK_KEY, String(ak)); else localStorage.removeItem(LS_AK_KEY);
    if (secret) localStorage.setItem(LS_SECRET_KEY, String(secret)); else localStorage.removeItem(LS_SECRET_KEY);
  } catch { /* ignore storage errors */ }
}

const enc = new TextEncoder();

export function sha1(bytes) {
  const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const withOne = b.length + 1;
  const total = (withOne + 8 + 63) & ~63;
  const msg = new Uint8Array(total);
  msg.set(b);
  msg[b.length] = 0x80;
  const dv = new DataView(msg.buffer);
  const bits = b.length * 8;
  dv.setUint32(total - 4, bits >>> 0, false);
  dv.setUint32(total - 8, Math.floor(bits / 0x100000000) >>> 0, false);
  let h0 = 0x67452301;
  let h1 = 0xEFCDAB89;
  let h2 = 0x98BADCFE;
  let h3 = 0x10325476;
  let h4 = 0xC3D2E1F0;
  const w = new Int32Array(80);
  for (let i = 0; i < total; i += 64) {
    for (let j = 0; j < 16; j++) w[j] = dv.getInt32(i + j * 4, false);
    for (let j = 16; j < 80; j++) {
      const n = w[j - 3] ^ w[j - 8] ^ w[j - 14] ^ w[j - 16];
      w[j] = (n << 1) | (n >>> 31);
    }
    let a = h0;
    let b0 = h1;
    let c = h2;
    let d = h3;
    let e = h4;
    for (let j = 0; j < 80; j++) {
      let f;
      let k;
      if (j < 20) { f = (b0 & c) | (~b0 & d); k = 0x5A827999; }
      else if (j < 40) { f = b0 ^ c ^ d; k = 0x6ED9EBA1; }
      else if (j < 60) { f = (b0 & c) | (b0 & d) | (c & d); k = 0x8F1BBCDC; }
      else { f = b0 ^ c ^ d; k = 0xCA62C1D6; }
      const t = (((a << 5) | (a >>> 27)) + f + e + k + w[j]) | 0;
      e = d;
      d = c;
      c = (b0 << 30) | (b0 >>> 2);
      b0 = a;
      a = t;
    }
    h0 = (h0 + a) | 0;
    h1 = (h1 + b0) | 0;
    h2 = (h2 + c) | 0;
    h3 = (h3 + d) | 0;
    h4 = (h4 + e) | 0;
  }
  const out = new Uint8Array(20);
  const odv = new DataView(out.buffer);
  odv.setInt32(0, h0, false);
  odv.setInt32(4, h1, false);
  odv.setInt32(8, h2, false);
  odv.setInt32(12, h3, false);
  odv.setInt32(16, h4, false);
  return out;
}

export function hmacSha1(key, msg) {
  const B = 64;
  const keyBytes = key instanceof Uint8Array ? key : enc.encode(String(key));
  const msgBytes = msg instanceof Uint8Array ? msg : enc.encode(String(msg));
  const k = keyBytes.length > B ? sha1(keyBytes) : keyBytes;
  const kb = new Uint8Array(B);
  kb.set(k);
  const ipad = new Uint8Array(B + msgBytes.length);
  const opad = new Uint8Array(B + 20);
  for (let i = 0; i < B; i++) {
    ipad[i] = kb[i] ^ 0x36;
    opad[i] = kb[i] ^ 0x5c;
  }
  ipad.set(msgBytes, B);
  opad.set(sha1(ipad), B);
  return sha1(opad);
}

function toB64(bytes) {
  if (typeof Buffer !== 'undefined' && typeof btoa !== 'function') {
    return Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString('base64');
  }
  let s = '';
  for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
  return btoa(s);
}

export function signOss(stringToSign, secret = getStoredCred(LS_SECRET_KEY)) {
  if (!secret) return '';
  return toB64(hmacSha1(enc.encode(secret), enc.encode(stringToSign)));
}

const nowExpires = (secs = 600) => Math.floor(Date.now() / 1000) + secs;

export function signedOssUrl(object, subKey = '', subVal = '', expiresSec = 600, creds = null) {
  const ak = creds?.ak ?? getStoredCred(LS_AK_KEY);
  const secret = creds?.secret ?? getStoredCred(LS_SECRET_KEY);
  if (!ak || !secret) {
    const sub = subKey ? `?${subKey}=${encodeURIComponent(subVal)}` : '';
    return `https://${HOST}/${object}${sub}`;
  }
  const exp = nowExpires(expiresSec);
  const resource = `/${BUCKET}/${object}${subKey ? `?${subKey}=${subVal}` : ''}`;
  const sig = signOss(`GET\n\n\n${exp}\n${resource}`, secret);
  const q = `OSSAccessKeyId=${encodeURIComponent(ak)}&Expires=${exp}&Signature=${encodeURIComponent(sig)}`;
  const sub = subKey ? `&${subKey}=${encodeURIComponent(subVal)}` : '';
  return `https://${HOST}/${object}?${q}${sub}`;
}

export const BUNDLED = [
  ['2.0.7', 456896, true,  false],
  ['2.0.6', 456480, false, false],
  ['2.0.5', 456416, false, false],
  ['2.0.3', 454864, false, false],
  ['2.0.2', 454888, false, false],
  ['2.0.1', 454896, false, false],
  ['2.0.0', 455100, false, false],
  ['1.9.9', 453828, false, false],
  ['1.9.7', 452460, false, false],
  ['1.9.5', 451844, false, false],
  ['1.9.3', 451524, false, false],
  ['1.9.2', 450916, false, true],
  ['1.9.0', 450396, false, false],
  ['1.8.9', 448336, false, false],
].map(([version, size, isLatest, isStable]) => ({
  version,
  key: `KM003C_V${version}.mencrypt`,
  size,
  isLatest,
  isStable,
}));

export class Cloud {
  constructor(base = '') {
    this.base = String(base || '').replace(/\/$/, '');
    this.bundled = false;
  }

  async list() {
    try {
      const exp = nowExpires();
      const sig = encodeURIComponent(signOss(`GET\n\n\n${exp}\n/${BUCKET}/expect.xml`));
      const ac = typeof AbortController !== 'undefined' ? new AbortController() : null;
      const to = ac ? setTimeout(() => ac.abort(), 5000) : null;
      let r;
      try {
        r = await fetch(`${this.base}/api/cloud/manifest?exp=${exp}&sig=${sig}`, {
          cache: 'no-store',
          signal: ac?.signal,
        });
      } finally {
        if (to) clearTimeout(to);
      }
      if (r && r.ok) {
        const j = await r.json();
        if (j && j.ok && Array.isArray(j.versions)) {
          this.bundled = false;
          return j.versions.map((it) => ({
            version: it.v,
            key: `KM003C_V${it.v}.mencrypt`,
            size: it.size,
            isLatest: !!it.latest,
            isStable: !!it.stable,
          }));
        }
      }
    } catch {
      /* fall through to bundled official snapshot */
    }
    this.bundled = true;
    return BUNDLED;
  }

  async downloadUrl(key) {
    return signedOssUrl(key, 'response-content-disposition', `attachment;filename=${key}`);
  }

  async download(key) {
    const url = await this.downloadUrl(key);
    const ifr = document.createElement('iframe');
    ifr.style.display = 'none';
    ifr.src = url;
    document.body.appendChild(ifr);
    setTimeout(() => { try { ifr.remove(); } catch {} }, 120000);
    return url;
  }
}

export default Cloud;
