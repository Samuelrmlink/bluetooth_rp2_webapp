// SEGGER RTT Viewer / Terminal PEX Window (`js/pexui/swd_rtt/index.js`).
//
// Registered automatically by any `swd_*` PEX module (swd_rp2350, swd_rp2040,
// swd_samd21, swd_efr32mg21, swd_efr32mg24) when built with CONFIG_SWD_RTT=y:
//   pex_ui_register("swd_rtt", "RTT Viewer", "js/pexui/swd_rtt/index.js")
//
// Zero external imports — works identically over LAN WebSocket, Peer-forwarded
// nodes, BLE NUS, Web Serial, and Hosted mode.

const WIN_ID = 'swd_rtt';
const STYLE_ID = 'swd-rtt-viewer-style';
const MAX_LINES = 4000;

const ANSI_COLORS = [
  '#4c566a', '#bf616a', '#a3be8c', '#ebcb8b',
  '#81a1c1', '#b48ead', '#88c0d0', '#e5e9f0',
  '#6c7a96', '#e06c75', '#98c379', '#e5c07b',
  '#61afef', '#c678dd', '#56b6c2', '#ffffff',
];

let styleUsers = 0;

function acquireStyle() {
  styleUsers++;
  if (typeof document === 'undefined' || document.getElementById(STYLE_ID)) return;
  const st = document.createElement('style');
  st.id = STYLE_ID;
  st.textContent = `
.rtt-win { display: flex; flex-direction: column; height: 100%; overflow: hidden; font-size: 12px; background: var(--bg); color: var(--fg); }
.rtt-bar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: var(--bg2, transparent); }
.rtt-sub { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 5px 8px; border-bottom: 1px solid var(--border); font-size: 11.5px; }
.rtt-pins { display: flex; flex-wrap: wrap; align-items: center; gap: 8px; padding: 6px 8px; border-bottom: 1px solid var(--border); background: rgba(128,128,128,0.06); font-size: 11.5px; }
.rtt-pins[hidden] { display: none; }
.rtt-recbar { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 5px 8px; border-bottom: 1px solid var(--border); background: rgba(128,128,128,0.04); font-size: 11.5px; }
.rtt-rec-pill { display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px; border: 1px solid var(--border); font-size: 11px; }
.rtt-rec-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--dim); }
.rtt-rec-pill.rec { border-color: #e06c75; color: #e06c75; }
.rtt-rec-pill.rec .rtt-rec-dot { background: #e06c75; animation: rtt-pulse 1s infinite; }
.rtt-rec-pill.paused { border-color: #e5c07b; color: #e5c07b; }
.rtt-rec-pill.paused .rtt-rec-dot { background: #e5c07b; }
.rtt-drawer { display: flex; flex-direction: column; gap: 6px; padding: 8px; border-bottom: 1px solid var(--border); background: rgba(128,128,128,0.07); font-size: 11.5px; max-height: 240px; overflow: auto; }
.rtt-drawer[hidden] { display: none; }
.rtt-drow { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; }
.rtt-drawer textarea { font: 11px ui-monospace, monospace; background: var(--bg); color: var(--fg); border: 1px solid var(--border); border-radius: 3px; padding: 4px 6px; width: 100%; resize: vertical; }
.rtt-log-list { display: flex; flex-direction: column; gap: 4px; }
.rtt-log-item { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; padding: 3px 6px; border: 1px solid var(--border); border-radius: 3px; background: var(--bg); }
.rtt-log-path { font: 11.5px ui-monospace, monospace; flex: 1 1 auto; min-width: 160px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.rtt-banner { display: flex; align-items: center; gap: 8px; padding: 4px 8px; border-bottom: 1px solid #61afef; background: rgba(97,175,239,0.14); font-size: 11.5px; }
.rtt-banner[hidden] { display: none; }
.rtt-warn-btn { border-color: #e5c07b !important; color: #e5c07b !important; }
.rtt-mono { font: 11px ui-monospace, monospace; }
.rtt-win select, .rtt-win input[type="text"], .rtt-win input[type="number"] {
  font: inherit; background: var(--bg); color: var(--fg);
  border: 1px solid var(--border); border-radius: 3px; padding: 2px 6px;
}
.rtt-win label { display: inline-flex; align-items: center; gap: 4px; color: var(--dim); white-space: nowrap; }
.rtt-pill { display: inline-flex; align-items: center; gap: 5px; padding: 2px 8px; border-radius: 999px; border: 1px solid var(--border); font-size: 11px; font-weight: 500; }
.rtt-dot { width: 7px; height: 7px; border-radius: 50%; background: var(--dim); flex: 0 0 auto; }
.rtt-pill.conn .rtt-dot { background: #e5c07b; }
.rtt-pill.scan .rtt-dot { background: #61afef; animation: rtt-pulse 1s infinite; }
.rtt-pill.att  .rtt-dot { background: #4fd07f; }
.rtt-pill.err  .rtt-dot { background: #e06c75; }
@keyframes rtt-pulse { 0%,100% { opacity: 1; } 50% { opacity: 0.3; } }
.rtt-chans { display: inline-flex; flex-wrap: wrap; gap: 4px; align-items: center; }
.rtt-ch { font: 11px ui-monospace, monospace; padding: 1px 6px; border-radius: 3px; border: 1px solid var(--border); background: transparent; color: var(--dim); cursor: pointer; }
.rtt-ch.on { color: var(--fg); border-color: #61afef; background: rgba(97,175,239,0.16); }
.rtt-stage { position: relative; flex: 1 1 auto; min-height: 80px; display: flex; flex-direction: column; overflow: hidden; }
.rtt-term {
  flex: 1 1 auto; overflow: auto; margin: 0; padding: 8px 10px;
  background: #0b0d11; color: #d8dee9;
  font: 12px/1.42 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  white-space: pre-wrap; word-break: break-word; tab-size: 4;
}
.rtt-term.nowrap { white-space: pre; word-break: normal; }
.rtt-line { min-height: 1.42em; }
.rtt-ts { color: #6c7a96; user-select: none; margin-right: 6px; }
.rtt-ch-tag { color: #88c0d0; user-select: none; margin-right: 6px; font-size: 10.5px; opacity: 0.85; }
.rtt-sys { color: #81a1c1; font-style: italic; }
.rtt-err { color: #e06c75; }
.rtt-jump {
  position: absolute; right: 16px; bottom: 12px;
  padding: 4px 10px; border-radius: 999px; border: 1px solid #61afef;
  background: rgba(17,22,30,0.92); color: #d8dee9; cursor: pointer;
  font-size: 11px; box-shadow: 0 2px 8px rgba(0,0,0,0.4);
}
.rtt-jump[hidden] { display: none; }
.rtt-in { display: flex; flex-wrap: nowrap; align-items: center; gap: 6px; padding: 6px 8px; border-top: 1px solid var(--border); }
.rtt-in .rtt-cmd { flex: 1 1 auto; min-width: 100px; font: 12px ui-monospace, monospace; padding: 4px 8px; }
.rtt-foot { display: flex; flex-wrap: wrap; align-items: center; gap: 10px; padding: 3px 8px; border-top: 1px solid var(--border); font-size: 11px; color: var(--dim); background: var(--bg2, transparent); }
.rtt-spacer { flex: 1 1 auto; }
.rtt-log-item { cursor: pointer; }
.rtt-log-item.sel, .rtt-log-item:focus-within { border-color: var(--green, #4fd07f); background: rgba(79,208,127,0.08); }
body[data-kbd] .rtt-win :focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: 1px; }
.rtt-win [data-nav-editing] { outline: 2px solid var(--accent, #56b4e9) !important; outline-offset: 1px; }
body[data-kbd] .rtt-win .rtt-term:focus-visible,
body[data-kbd] .rtt-win .rtt-log-item:focus-visible,
body[data-kbd] .rtt-win .rtt-ch:focus-visible { outline: 2px solid var(--green, #4fd07f); outline-offset: -2px; }
`;
  document.head.appendChild(st);
}

function releaseStyle() {
  styleUsers = Math.max(0, styleUsers - 1);
  if (styleUsers === 0 && typeof document !== 'undefined') {
    document.getElementById(STYLE_ID)?.remove();
  }
}

/* ---- Pure exported helpers (unit-tested directly in Node) ----------------- */

export function hexToBytes(hex) {
  const s = String(hex || '').replace(/\s+/g, '');
  const len = Math.floor(s.length / 2);
  const out = new Uint8Array(len);
  for (let i = 0; i < len; i++) {
    const v = parseInt(s.slice(i * 2, i * 2 + 2), 16);
    out[i] = Number.isNaN(v) ? 0 : v;
  }
  return out;
}

export function bytesToHex(u8) {
  let out = '';
  for (let i = 0; i < u8.length; i++) out += u8[i].toString(16).padStart(2, '0');
  return out;
}

export function b64ToBytes(b64) {
  if (!b64) return new Uint8Array(0);
  if (typeof atob === 'function') {
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  return new Uint8Array(Buffer.from(b64, 'base64'));
}

function b64UrlToBytes(s) {
  const norm = String(s || '').replace(/-/g, '+').replace(/_/g, '/');
  const pad = norm.length % 4 ? '='.repeat(4 - (norm.length % 4)) : '';
  return b64ToBytes(norm + pad);
}

function writeU32LE(u8, off, val) {
  const v = val >>> 0;
  u8[off] = v & 0xff;
  u8[off + 1] = (v >>> 8) & 0xff;
  u8[off + 2] = (v >>> 16) & 0xff;
  u8[off + 3] = (v >>> 24) & 0xff;
}

function derLen(n) {
  if (n < 0x80) return [n];
  if (n < 0x100) return [0x81, n];
  return [0x82, (n >> 8) & 0xff, n & 0xff];
}

/* Wrap a SEC1 EC PRIVATE KEY (RFC 5915) DER for NIST P-256 into PKCS#8 DER
 * so WebCrypto `crypto.subtle.importKey('pkcs8', ...)` accepts OpenSSL /
 * Simplicity Commander `-----BEGIN EC PRIVATE KEY-----` files directly. */
export function wrapSec1P256ToPkcs8(sec1Der) {
  const algId = [
    0x30, 0x13,
    0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, // id-ecPublicKey
    0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, // prime256v1
  ];
  const octHdr = [0x04, ...derLen(sec1Der.length)];
  const innerLen = 3 + algId.length + octHdr.length + sec1Der.length;
  const seqHdr = [0x30, ...derLen(innerLen), 0x02, 0x01, 0x00];
  const out = new Uint8Array(seqHdr.length + algId.length + octHdr.length + sec1Der.length);
  let o = 0;
  out.set(seqHdr, o); o += seqHdr.length;
  out.set(algId, o); o += algId.length;
  out.set(octHdr, o); o += octHdr.length;
  out.set(sec1Der, o);
  return out;
}

export const EFR32_ACCESS_CERT_MAGIC = 0xE5ECCE01;
export const EFR32_CMD_OPEN_DEBUG = 0xFD010001;
export const EFR32_DEFAULT_UNLOCK_BITS = 0x0000003E;

export function buildEfr32AccessCertBody(serial16, certPub64, authorizations = EFR32_DEFAULT_UNLOCK_BITS, tamperAuth = 0) {
  if (serial16.length !== 16) throw new Error(`serial must be 16 bytes (got ${serial16.length})`);
  if (certPub64.length !== 64) throw new Error(`cert pubkey must be 64 bytes (got ${certPub64.length})`);
  const body = new Uint8Array(92);
  writeU32LE(body, 0, EFR32_ACCESS_CERT_MAGIC);
  writeU32LE(body, 4, authorizations);
  writeU32LE(body, 8, tamperAuth);
  body.set(serial16, 12);
  body.set(certPub64, 28);
  return body;
}

export function buildEfr32ChallengeMsg(challenge16, unlockBits = EFR32_DEFAULT_UNLOCK_BITS, cmdWord = EFR32_CMD_OPEN_DEBUG) {
  if (challenge16.length !== 16) throw new Error(`challenge must be 16 bytes (got ${challenge16.length})`);
  const msg = new Uint8Array(24);
  writeU32LE(msg, 0, cmdWord);
  writeU32LE(msg, 4, unlockBits);
  msg.set(challenge16, 8);
  return msg;
}

export async function importP256PrivateKeyPem(pemText) {
  const subtle = globalThis.crypto?.subtle;
  if (!subtle) throw new Error('WebCrypto crypto.subtle requires HTTPS or localhost');
  const txt = String(pemText || '').trim();
  const m = txt.match(/-----BEGIN (EC )?PRIVATE KEY-----([\s\S]+?)-----END (EC )?PRIVATE KEY-----/);
  if (!m) throw new Error('Expected PEM private key (BEGIN PRIVATE KEY or BEGIN EC PRIVATE KEY)');
  const isSec1 = Boolean(m[1]);
  const rawDer = b64ToBytes(m[2].replace(/\s+/g, ''));
  const pkcs8 = isSec1 ? wrapSec1P256ToPkcs8(rawDer) : rawDer;
  const key = await subtle.importKey(
    'pkcs8',
    pkcs8,
    { name: 'ECDSA', namedCurve: 'P-256' },
    true,
    ['sign'],
  );
  const jwk = await subtle.exportKey('jwk', key);
  const x = b64UrlToBytes(jwk.x);
  const y = b64UrlToBytes(jwk.y);
  if (x.length !== 32 || y.length !== 32) throw new Error('Key is not an uncompressed NIST P-256 key');
  const pub64 = new Uint8Array(64);
  pub64.set(x, 0);
  pub64.set(y, 32);
  return { key, pub64 };
}

export async function buildEfr32UnlockToken({
  serialHex,
  challengeHex,
  commandKeyPem,
  certBytes = null,
  certKeyPem = null,
  unlockBits = EFR32_DEFAULT_UNLOCK_BITS,
  tamperBits = 0,
}) {
  const subtle = globalThis.crypto?.subtle;
  if (!subtle) throw new Error('WebCrypto crypto.subtle requires HTTPS or localhost');
  const serial16 = hexToBytes(serialHex);
  const challenge16 = hexToBytes(challengeHex);
  if (serial16.length !== 16) throw new Error('Need 16-byte SE serial');
  if (challenge16.length !== 16) throw new Error('Need 16-byte SE challenge');

  let cert;
  let chalSigner;
  let cmdPub64 = null;

  if (certBytes) {
    cert = certBytes instanceof Uint8Array ? certBytes : hexToBytes(certBytes);
    if (cert.length !== 156) throw new Error(`Access certificate must be 156 bytes (got ${cert.length})`);
    if (!certKeyPem) throw new Error('Provide certificate private key PEM to sign challenge');
    chalSigner = await importP256PrivateKeyPem(certKeyPem);
  } else {
    if (!commandKeyPem) throw new Error('Provide command private key PEM');
    const cmdSigner = await importP256PrivateKeyPem(commandKeyPem);
    cmdPub64 = cmdSigner.pub64;
    chalSigner = certKeyPem ? await importP256PrivateKeyPem(certKeyPem) : cmdSigner;
    const body = buildEfr32AccessCertBody(serial16, chalSigner.pub64, unlockBits, tamperBits);
    const certSig = new Uint8Array(await subtle.sign({ name: 'ECDSA', hash: 'SHA-256' }, cmdSigner.key, body));
    cert = new Uint8Array(156);
    cert.set(body, 0);
    cert.set(certSig, 92);
  }

  const msg = buildEfr32ChallengeMsg(challenge16, unlockBits);
  const chalSig = new Uint8Array(await subtle.sign({ name: 'ECDSA', hash: 'SHA-256' }, chalSigner.key, msg));
  const token = new Uint8Array(220);
  token.set(cert, 0);
  token.set(chalSig, 156);
  return { token, tokenHex: bytesToHex(token), cert, cmdPub64 };
}

export function parseAddress(raw) {
  const t = String(raw ?? '').trim();
  if (!t) return null;
  if (/^0x[0-9a-f]+$/i.test(t)) return parseInt(t.slice(2), 16) >>> 0;
  if (/^\d+$/.test(t)) return Number(t) >>> 0;
  return NaN;
}

export function applyLineEnding(text, mode) {
  switch (mode) {
    case 'crlf': return `${text}\r\n`;
    case 'lf':   return `${text}\n`;
    case 'cr':   return `${text}\r`;
    default:     return text;
  }
}

export function fmtBytes(n) {
  const v = Number(n) || 0;
  if (v >= 1048576) return `${(v / 1048576).toFixed(2)} MB`;
  if (v >= 1024) return `${(v / 1024).toFixed(1)} KB`;
  return `${v} B`;
}

export function fmtTime(date = new Date()) {
  const hh = String(date.getHours()).padStart(2, '0');
  const mm = String(date.getMinutes()).padStart(2, '0');
  const ss = String(date.getSeconds()).padStart(2, '0');
  const ms = String(date.getMilliseconds()).padStart(3, '0');
  return `${hh}:${mm}:${ss}.${ms}`;
}

export function createAnsiState() {
  return { fg: null, bg: null, bold: false, dim: false, underline: false, tail: '' };
}

export function parseAnsiSgr(input, state = createAnsiState()) {
  const s = (state.tail || '') + String(input || '');
  state.tail = '';
  const segs = [];
  let i = 0;
  let buf = '';

  const flush = () => {
    if (!buf) return;
    segs.push({
      text: buf,
      fg: state.fg,
      bg: state.bg,
      bold: state.bold,
      dim: state.dim,
      underline: state.underline,
    });
    buf = '';
  };

  while (i < s.length) {
    const ch = s.charCodeAt(i);
    if (ch === 0x1b) {
      if (i + 1 >= s.length) {
        state.tail = s.slice(i);
        break;
      }
      if (s[i + 1] === '[') {
        let j = i + 2;
        while (j < s.length && !((s.charCodeAt(j) >= 0x40 && s.charCodeAt(j) <= 0x7e))) j++;
        if (j >= s.length) {
          // Incomplete CSI sequence split across RTT chunks: save for next chunk
          if (s.length - i <= 24) state.tail = s.slice(i);
          break;
        }
        const cmd = s[j];
        const body = s.slice(i + 2, j);
        i = j + 1;
        if (cmd === 'm') {
          flush();
          const codes = body === '' ? [0] : body.split(';').map((x) => (x === '' ? 0 : parseInt(x, 10)));
          for (let k = 0; k < codes.length; k++) {
            const c = codes[k];
            if (Number.isNaN(c) || c === 0) {
              state.fg = null; state.bg = null;
              state.bold = false; state.dim = false; state.underline = false;
            } else if (c === 1) state.bold = true;
            else if (c === 2) state.dim = true;
            else if (c === 4) state.underline = true;
            else if (c === 22) { state.bold = false; state.dim = false; }
            else if (c === 24) state.underline = false;
            else if (c >= 30 && c <= 37) state.fg = ANSI_COLORS[c - 30 + (state.bold ? 8 : 0)];
            else if (c === 39) state.fg = null;
            else if (c >= 40 && c <= 47) state.bg = ANSI_COLORS[c - 40];
            else if (c === 49) state.bg = null;
            else if (c >= 90 && c <= 97) state.fg = ANSI_COLORS[c - 90 + 8];
            else if (c >= 100 && c <= 107) state.bg = ANSI_COLORS[c - 100 + 8];
          }
        }
        continue;
      }
      // Single-char escape sequence
      i += 2;
      continue;
    }
    buf += s[i++];
  }
  flush();
  return segs;
}

export function formatHexDump(bytes, baseOffset = 0) {
  const lines = [];
  for (let off = 0; off < bytes.length; off += 16) {
    const slice = bytes.subarray(off, Math.min(bytes.length, off + 16));
    const addr = ((baseOffset + off) >>> 0).toString(16).padStart(6, '0');
    let hex = '';
    let asc = '';
    for (let k = 0; k < 16; k++) {
      if (k < slice.length) {
        const b = slice[k];
        hex += b.toString(16).padStart(2, '0') + (k === 7 ? '  ' : ' ');
        asc += (b >= 32 && b < 127) ? String.fromCharCode(b) : '.';
      } else {
        hex += (k === 7 ? '    ' : '   ');
      }
    }
    lines.push(`${addr}: ${hex} |${asc}|`);
  }
  return lines;
}

function isEditableTarget(el) {
  if (!el) return false;
  if (el.isContentEditable) return true;
  if (el.tagName === 'TEXTAREA') return true;
  if (el.tagName === 'INPUT') {
    return !['checkbox', 'radio', 'range', 'button', 'submit', 'reset', 'color', 'file'].includes(el.type);
  }
  return false;
}

function focusSafe(el) {
  if (!el || el.disabled || el.hidden || el.closest?.('[hidden]')) return false;
  el.focus?.({ preventScroll: true });
  return typeof document === 'undefined' || document.activeElement === el;
}

/* ---- RTT Viewer Window Class ---------------------------------------------- */

export class RttViewerWindow {
  constructor(el, app, savedState = null) {
    this.el = el;
    this.app = app;
    this.ws = app.ws;
    this.caps = null;
    this.rttStatus = null;

    this._lines = [];         // { ch, ts, segs, plain, kind }
    this._partial = new Map(); // ch -> { ts, segs, plain }
    this._decoders = new Map();
    this._ansi = new Map();
    this._chanRx = new Map(); // ch -> bytes
    this._chanVisible = new Set([0, 1, 2, 3, 4, 5, 6, 7]);
    this._upMeta = [];
    this._downMeta = [];
    this._hist = [];
    this._hix = -1;
    this._rxTotal = 0;
    this._txTotal = 0;
    this._hexOff = 0;
    this._rxWindowBytes = 0;
    this._rxRate = 0;
    this._paused = false;
    this._pausedNew = 0;
    this._stick = true;
    this._ownTop = -1;
    this._dirty = false;
    this._raf = 0;
    this._scanTimer = 0;
    this._rateTimer = 0;
    this._offs = [];
    this._disposed = false;
    this._pinsSeeded = false;
    this.logStatus = null;
    this._seInfo = null;
    this._viewingFile = null; // path when viewing a saved log file
    this._liveSnapshot = null; // saved live buffer while viewing historical log
    this._loadedCertBytes = null;
    this._selectedLogPath = null;
    this._savedLogItems = [];
    this._disposeHints = null;

    this._renderShell();
    this._wireDom();
    this._wireBus();
    this._registerHints();
    if (savedState) this.restoreState(savedState);

    this._rateTimer = setInterval(() => {
      this._rxRate = this._rxWindowBytes;
      this._rxWindowBytes = 0;
      this._updateFooter();
    }, 1000);
  }

  _registerHints() {
    const off = this.app?.ui?.registerHints?.(WIN_ID, () => this._kbdHints());
    if (typeof off === 'function') {
      this._disposeHints = off;
      this._offs.push(off);
    }
  }

  _kbdHints() {
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    if (ae === this._cmd) {
      return [
        { keys: 'Enter', label: 'send' },
        { keys: '↑/↓', label: 'history' },
        { keys: 'Esc', label: 'leave input' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    if (ae === this._filter) {
      return [
        { keys: 'Esc', label: 'leave filter' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    if (ae && this._logsBox && !this._logsBox.hidden && this._logsBox.contains(ae)) {
      return [
        { keys: 'J/K / ↑↓', label: 'logs' },
        { keys: 'Space / Enter', label: 'view log' },
        { keys: 'Del', label: 'delete' },
        { keys: 'Esc', label: 'close logs' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    if (ae && ((this._pinsBox && !this._pinsBox.hidden && this._pinsBox.contains(ae))
        || (this._unlockBox && !this._unlockBox.hidden && this._unlockBox.contains(ae)))) {
      return [
        { keys: 'H/J/K/L', label: 'controls' },
        { keys: 'Space / Enter', label: 'press / toggle' },
        { keys: 'Esc', label: 'close drawer' },
        { keys: 'Alt+HJKL', label: 'focus window' },
      ];
    }
    const hints = [
      { keys: 'H/J/K/L', label: 'controls' },
      { keys: 'i', label: 'RTT input' },
      { keys: '/', label: 'filter' },
      { keys: 'p', label: this._paused ? 'resume' : 'pause' },
      { keys: 'c', label: 'clear' },
      { keys: 'G', label: 'latest' },
    ];
    if (this._viewingFile) hints.push({ keys: 'Esc', label: 'return to live' });
    hints.push({ keys: 'Alt+HJKL', label: 'focus window' });
    return hints;
  }

  _renderShell() {
    this.el.innerHTML = `
      <div class="rtt-win">
        <div class="rtt-bar">
          <span class="rtt-pill"><span class="rtt-dot"></span><span class="rtt-state">Disconnected</span></span>
          <button type="button" class="pane-btn rtt-conn">Connect</button>
          <button type="button" class="pane-btn rtt-disc" disabled>Disconnect</button>
          <button type="button" class="pane-btn rtt-rst" disabled title="Reset target MCU">Reset</button>
          <button type="button" class="pane-btn rtt-halt" disabled title="Halt target CPU">Halt</button>
          <button type="button" class="pane-btn rtt-res" disabled title="Resume target CPU">Resume</button>
          <button type="button" class="pane-btn rtt-pins-btn" aria-expanded="false" title="SWD target module, transport, pins, and clock">Setup ▾</button>
          <button type="button" class="pane-btn rtt-unlock-btn" hidden aria-expanded="false" title="EFR32MG21/MG24 Secure Debug Unlock (DCI)">Unlock ▾</button>
          <span class="rtt-spacer"></span>
          <button type="button" class="pane-btn rtt-boot" disabled title="Reset-halt via SYSRESETREQ (preserves MG21 unlock), arm fast RTT capture, optionally start SD/LFS log, and resume from boot">Boot Capture</button>
          <button type="button" class="pane-btn rtt-start" disabled>Start RTT</button>
          <button type="button" class="pane-btn rtt-stop" disabled>Stop RTT</button>
          <button type="button" class="pane-btn rtt-rescan" disabled title="Re-scan target SRAM for _SEGGER_RTT">Rescan</button>
        </div>
        <div class="rtt-pins" role="region" aria-label="SWD Setup" hidden>
          <label>Target Mod
            <select class="rp-mod">
              <option value="swd_efr32mg21">swd_efr32mg21</option>
              <option value="swd_efr32mg24">swd_efr32mg24</option>
              <option value="swd_rp2350">swd_rp2350</option>
              <option value="swd_rp2040">swd_rp2040</option>
              <option value="swd_samd21">swd_samd21</option>
            </select>
          </label>
          <button type="button" class="pane-btn rp-mod-load" title="Switch active SWD PEX module on the gateway">Switch</button>
          <label>Driver
            <select class="rp-drv">
              <option value="auto">auto</option>
              <option value="spi">spi</option>
              <option value="gpio">gpio</option>
              <option value="pio">pio</option>
            </select>
          </label>
          <label>SWCLK <input class="rp-clk" type="number" min="0" max="47" value="8" style="width:48px"></label>
          <label>SWDIO <input class="rp-dio" type="number" min="0" max="47" value="10" style="width:48px"></label>
          <label title="MISO pin for 3-wire SPI SWD (-1 if 2-wire)">SWDIO_IN <input class="rp-din" type="number" min="-1" max="47" value="9" style="width:48px"></label>
          <label title="-1 if unwired">nRESET <input class="rp-rst" type="number" min="-1" max="47" value="25" style="width:48px"></label>
          <label>kHz <input class="rp-khz" type="number" min="50" max="10000" value="4000" style="width:62px"></label>
          <label><input class="rp-auto" type="checkbox" checked> Auto-start RTT</label>
        </div>
        <div class="rtt-recbar">
          <span class="rtt-rec-pill"><span class="rtt-rec-dot"></span><span class="rr-state">Log: Idle</span></span>
          <label>Vol
            <select class="rr-vol" title="Storage volume for headless backend RTT logging">
              <option value="auto" selected>Auto (SD→LFS)</option>
              <option value="sd">SD card</option>
              <option value="lfs">LittleFS</option>
            </select>
          </label>
          <button type="button" class="pane-btn rr-start" title="Start headless backend recording on the board">● Rec</button>
          <button type="button" class="pane-btn rr-pause" disabled>Pause</button>
          <button type="button" class="pane-btn rr-stop" disabled>Stop</button>
          <label title="Automatically start backend logging before releasing the target on Boot Capture / Unlock + Boot"><input class="rr-bootrec" type="checkbox" checked> Log on Boot Capture</label>
          <span class="rtt-spacer"></span>
          <button type="button" class="pane-btn rr-logs-btn" aria-expanded="false">Saved Logs ▾</button>
        </div>
        <div class="rtt-drawer rtt-unlock-box" role="region" aria-label="EFR32 Secure Debug Unlock" hidden>
          <div class="rtt-drow">
            <strong>EFR32 Secure Debug Unlock (DCI)</strong>
            <span class="ru-summary rtt-mono"></span>
            <span class="rtt-spacer"></span>
            <button type="button" class="pane-btn ru-refresh">Refresh SE</button>
            <button type="button" class="pane-btn ru-erase" title="Destructive mass-erase unlock (only if device erase is enabled)">Device Erase</button>
          </div>
          <div class="rtt-drow ru-webcrypto-row">
            <label>Command Key (.pem) <input type="file" class="ru-keyfile" accept=".pem,.key"></label>
            <label>Access Cert (.bin, optional) <input type="file" class="ru-certfile" accept=".bin"></label>
            <span class="ru-crypto-note" style="color:var(--dim)"></span>
          </div>
          <textarea class="ru-keypem" rows="2" placeholder="Paste ECDSA P-256 Private Key PEM (stays in browser — signed locally via WebCrypto) OR leave empty and paste 220-byte token hex below…"></textarea>
          <div class="rtt-drow">
            <label style="flex:1 1 auto">Token Hex (220B) <input class="ru-token" type="text" style="flex:1 1 auto;min-width:180px" placeholder="Optional pre-signed 440-hex-char AN1190 token (works on plain HTTP too)"></label>
            <button type="button" class="pane-btn ru-unlock">Unlock Debug</button>
            <button type="button" class="pane-btn ru-unlock-boot" title="Unlock MG21 via DCI, reset-halt via SYSRESETREQ, start backend recording (if checked), and capture RTT from boot">Unlock + Boot Capture</button>
          </div>
        </div>
        <div class="rtt-drawer rtt-logs-box" role="region" aria-label="Saved Backend RTT Logs" hidden>
          <div class="rtt-drow">
            <strong>Saved Backend RTT Logs</strong>
            <span class="rl-meta" style="color:var(--dim)"></span>
            <span class="rtt-spacer"></span>
            <button type="button" class="pane-btn rl-refresh">Refresh</button>
          </div>
          <div class="rtt-log-list" role="listbox" aria-label="Saved RTT log files"></div>
        </div>
        <div class="rtt-banner" hidden>
          <span class="rb-text">Viewing saved log</span>
          <span class="rtt-spacer"></span>
          <button type="button" class="pane-btn rb-live">Return to Live</button>
        </div>
        <div class="rtt-sub">
          <label title="Leave blank to auto-scan target SRAM">CB Addr <input class="rt-addr" type="text" placeholder="auto" style="width:92px"></label>
          <label>Poll
            <select class="rt-poll">
              <option value="5">5 ms</option>
              <option value="10">10 ms</option>
              <option value="20" selected>20 ms</option>
              <option value="50">50 ms</option>
            </select>
          </label>
          <label>View
            <select class="rt-view">
              <option value="ansi" selected>ANSI</option>
              <option value="plain">Plain</option>
              <option value="hex">Hex</option>
            </select>
          </label>
          <label><input class="rt-ts" type="checkbox"> Timestamps</label>
          <label><input class="rt-wrap" type="checkbox" checked> Wrap</label>
          <span class="rtt-chans" role="group" aria-label="RTT up channels"></span>
          <span class="rtt-spacer"></span>
          <input class="rt-filter" type="text" placeholder="Filter…" style="width:120px" aria-label="Filter RTT output">
          <button type="button" class="pane-btn rt-pause">Pause</button>
          <button type="button" class="pane-btn rt-clear">Clear</button>
          <button type="button" class="pane-btn rt-copy">Copy</button>
          <button type="button" class="pane-btn rt-save">Save .log</button>
        </div>
        <div class="rtt-stage">
          <div class="rtt-term" tabindex="0" role="log" aria-live="off" aria-label="RTT terminal output"></div>
          <button type="button" class="rtt-jump" hidden>↓ Latest</button>
        </div>
        <form class="rtt-in">
          <select class="ri-ch" aria-label="Down channel"><option value="0">Ch 0</option></select>
          <select class="ri-mode" aria-label="Input mode">
            <option value="text" selected>Text</option>
            <option value="hex">Hex</option>
          </select>
          <select class="ri-eol" aria-label="Line ending">
            <option value="lf" selected>LF</option>
            <option value="crlf">CRLF</option>
            <option value="cr">CR</option>
            <option value="none">None</option>
          </select>
          <input class="rtt-cmd" type="text" spellcheck="false" autocomplete="off" enterkeyhint="send" aria-label="Send to RTT down channel"
                 placeholder="Send to RTT down channel 0 (Enter to send, ↑/↓ history)…">
          <button type="submit" class="pane-btn ri-send">Send</button>
          <button type="button" class="pane-btn ri-ctrlc" title="Send Ctrl-C (0x03)">^C</button>
        </form>
        <div class="rtt-foot">
          <span class="rf-target">Target: —</span>
          <span class="rf-rx">RX: 0 B</span>
          <span class="rf-tx">TX: 0 B</span>
          <span class="rf-lines">Lines: 0</span>
        </div>
      </div>`;
  }

  _q(sel) { return this.el.querySelector(sel); }

  _wireDom() {
    this._win = this._q('.rtt-win');
    this._pill = this._q('.rtt-pill');
    this._stateEl = this._q('.rtt-state');
    this._btnConn = this._q('.rtt-conn');
    this._btnDisc = this._q('.rtt-disc');
    this._btnRst = this._q('.rtt-rst');
    this._btnHalt = this._q('.rtt-halt');
    this._btnRes = this._q('.rtt-res');
    this._btnPins = this._q('.rtt-pins-btn');
    this._btnUnlock = this._q('.rtt-unlock-btn');
    this._btnBoot = this._q('.rtt-boot');
    this._btnStart = this._q('.rtt-start');
    this._btnStop = this._q('.rtt-stop');
    this._btnRescan = this._q('.rtt-rescan');
    this._pinsBox = this._q('.rtt-pins');
    this._modSel = this._q('.rp-mod');
    this._drv = this._q('.rp-drv');
    this._clk = this._q('.rp-clk');
    this._dio = this._q('.rp-dio');
    this._din = this._q('.rp-din');
    this._rstPin = this._q('.rp-rst');
    this._khz = this._q('.rp-khz');
    this._autoRtt = this._q('.rp-auto');

    this._recPill = this._q('.rtt-rec-pill');
    this._recStateEl = this._q('.rr-state');
    this._recVol = this._q('.rr-vol');
    this._btnRecStart = this._q('.rr-start');
    this._btnRecPause = this._q('.rr-pause');
    this._btnRecStop = this._q('.rr-stop');
    this._chkBootRec = this._q('.rr-bootrec');
    this._btnLogs = this._q('.rr-logs-btn');

    this._unlockBox = this._q('.rtt-unlock-box');
    this._ruSummary = this._q('.ru-summary');
    this._ruCryptoNote = this._q('.ru-crypto-note');
    this._ruKeyFile = this._q('.ru-keyfile');
    this._ruCertFile = this._q('.ru-certfile');
    this._ruKeyPem = this._q('.ru-keypem');
    this._ruToken = this._q('.ru-token');
    this._ruErase = this._q('.ru-erase');

    this._logsBox = this._q('.rtt-logs-box');
    this._rlMeta = this._q('.rl-meta');
    this._logListEl = this._q('.rtt-log-list');

    this._banner = this._q('.rtt-banner');
    this._bannerText = this._q('.rb-text');
    this._addr = this._q('.rt-addr');
    this._poll = this._q('.rt-poll');
    this._view = this._q('.rt-view');
    this._ts = this._q('.rt-ts');
    this._wrap = this._q('.rt-wrap');
    this._chansEl = this._q('.rtt-chans');
    this._filter = this._q('.rt-filter');
    this._btnPause = this._q('.rt-pause');
    this._term = this._q('.rtt-term');
    this._jump = this._q('.rtt-jump');
    this._inCh = this._q('.ri-ch');
    this._inMode = this._q('.ri-mode');
    this._inEol = this._q('.ri-eol');
    this._cmd = this._q('.rtt-cmd');
    this._rfTarget = this._q('.rf-target');
    this._rfRx = this._q('.rf-rx');
    this._rfTx = this._q('.rf-tx');
    this._rfLines = this._q('.rf-lines');

    this._btnPins.addEventListener('click', () => {
      this._setDrawerOpen(this._pinsBox, this._btnPins, this._pinsBox.hidden);
    });
    this._q('.rp-mod-load').addEventListener('click', () => this.switchTargetModule(this._modSel.value));
    this._btnUnlock.addEventListener('click', () => {
      const open = this._unlockBox.hidden;
      this._setDrawerOpen(this._unlockBox, this._btnUnlock, open);
      if (open && this.caps?.connected) this.refreshSeStatus();
    });
    this._btnConn.addEventListener('click', () => this.connectTarget());
    this._btnDisc.addEventListener('click', () => this.disconnectTarget());
    this._btnRst.addEventListener('click', () => this.resetTarget());
    this._btnHalt.addEventListener('click', () => this.ctlAction('halt'));
    this._btnRes.addEventListener('click', () => this.ctlAction('resume'));
    this._btnBoot.addEventListener('click', () => this.bootCapture());
    this._btnStart.addEventListener('click', () => this.startRtt());
    this._btnStop.addEventListener('click', () => this.stopRtt());
    this._btnRescan.addEventListener('click', () => this.startRtt(true));

    this._btnRecStart.addEventListener('click', () => this.startBackendLog());
    this._btnRecPause.addEventListener('click', () => this.togglePauseBackendLog());
    this._btnRecStop.addEventListener('click', () => this.stopBackendLog());
    this._btnLogs.addEventListener('click', () => {
      const open = this._logsBox.hidden;
      this._setDrawerOpen(this._logsBox, this._btnLogs, open);
      if (open) this.refreshSavedLogs();
    });
    this._q('.rl-refresh').addEventListener('click', () => this.refreshSavedLogs());
    this._q('.rb-live').addEventListener('click', () => this.returnToLive());

    if (!globalThis.crypto?.subtle) {
      this._ruCryptoNote.textContent = 'Plain HTTP: WebCrypto disabled — paste 220B token hex or use HTTPS / tools/efr32_secure_debug.py';
    } else {
      this._ruCryptoNote.textContent = 'WebCrypto P-256 active (key stays local in browser)';
    }
    this._ruKeyFile.addEventListener('change', async () => {
      const f = this._ruKeyFile.files?.[0];
      if (f) this._ruKeyPem.value = await f.text();
    });
    this._ruCertFile.addEventListener('change', async () => {
      const f = this._ruCertFile.files?.[0];
      this._loadedCertBytes = f ? new Uint8Array(await f.arrayBuffer()) : null;
    });
    this._q('.ru-refresh').addEventListener('click', () => this.refreshSeStatus());
    this._q('.ru-unlock').addEventListener('click', () => this.unlockEfr32(false));
    this._q('.ru-unlock-boot').addEventListener('click', () => this.unlockEfr32(true));
    this._ruErase.addEventListener('click', () => this.eraseEfr32Device());

    this._view.addEventListener('change', () => this._fullRedraw());
    this._ts.addEventListener('change', () => this._fullRedraw());
    this._wrap.addEventListener('change', () => {
      this._term.classList.toggle('nowrap', !this._wrap.checked);
    });
    this._filter.addEventListener('input', () => this._fullRedraw());
    this._btnPause.addEventListener('click', () => this._togglePause());
    this._q('.rt-clear').addEventListener('click', () => this.clear());
    this._q('.rt-copy').addEventListener('click', () => this.copyAll());
    this._q('.rt-save').addEventListener('click', () => this.downloadLog());
    this._jump.addEventListener('click', () => this._jumpLatest());

    this._term.addEventListener('scroll', () => {
      const l = this._term;
      if (Math.abs(l.scrollTop - this._ownTop) < 2) return;
      this._stick = l.scrollTop + l.clientHeight >= l.scrollHeight - 8;
      this._updateJump();
    });
    this._term.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      if (e.key === 'PageUp') {
        e.preventDefault();
        this._term.scrollTop = Math.max(0, this._term.scrollTop - Math.max(120, Math.round(this._term.clientHeight * 0.8)));
      } else if (e.key === 'PageDown') {
        e.preventDefault();
        this._term.scrollTop += Math.max(120, Math.round(this._term.clientHeight * 0.8));
      } else if (e.key === 'Home') {
        e.preventDefault();
        this._term.scrollTop = 0;
      } else if (e.key === 'End') {
        e.preventDefault();
        this._jumpLatest();
      } else if (e.key === 'Enter' && !e.shiftKey) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(this._cmd);
        this.app?.ui?.refreshHints?.();
      }
    });

    this._chansEl.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
      const chips = [...this._chansEl.querySelectorAll('.rtt-ch')];
      const idx = chips.indexOf(e.target);
      if (idx < 0 || !chips.length) return;
      let next = -1;
      if (e.key === 'ArrowRight' || e.key === 'l') next = (idx + 1) % chips.length;
      else if (e.key === 'ArrowLeft' || e.key === 'h') next = (idx - 1 + chips.length) % chips.length;
      else if (e.key === 'Home') next = 0;
      else if (e.key === 'End') next = chips.length - 1;
      if (next >= 0) {
        e.preventDefault();
        e.stopPropagation();
        focusSafe(chips[next]);
      }
    });

    this._logListEl.addEventListener('focusin', (e) => {
      const row = e.target?.closest?.('.rtt-log-item');
      if (row) this._selectLogRow(row);
    });
    this._logListEl.addEventListener('keydown', (e) => {
      if (e.altKey || e.ctrlKey || e.metaKey) return;
      const row = e.target?.closest?.('.rtt-log-item');
      if (!row) return;
      const rows = [...this._logListEl.querySelectorAll('.rtt-log-item')];
      const idx = rows.indexOf(row);
      if (e.target === row) {
        if (e.key === ' ' || e.key === 'Enter') {
          e.preventDefault();
          e.stopPropagation();
          const it = this._savedLogItems.find((x) => x.pexPath === row.dataset.logPath);
          if (it) this.openSavedLog(it);
          return;
        }
        if (e.key === 'Delete' || e.key === 'Backspace') {
          e.preventDefault();
          e.stopPropagation();
          const it = this._savedLogItems.find((x) => x.pexPath === row.dataset.logPath);
          if (it) this.deleteSavedLog(it);
          return;
        }
      }
      if (!e.shiftKey && idx >= 0 && rows.length) {
        let next = -1;
        if (e.key === 'ArrowDown' || e.key === 'j') next = Math.min(rows.length - 1, idx + 1);
        else if (e.key === 'ArrowUp' || e.key === 'k') next = Math.max(0, idx - 1);
        else if (e.key === 'Home') next = 0;
        else if (e.key === 'End') next = rows.length - 1;
        if (next >= 0 && next !== idx) {
          e.preventDefault();
          e.stopPropagation();
          focusSafe(rows[next]);
        }
      }
    });

    this._q('.rtt-in').addEventListener('submit', (e) => { e.preventDefault(); this.sendInput(); });
    this._q('.ri-send').addEventListener('pointerdown', (e) => {
      if (typeof document !== 'undefined' && document.activeElement === this._cmd) e.preventDefault();
    });
    this._q('.ri-ctrlc').addEventListener('click', () => this.sendRawHex('03'));
    this._cmd.addEventListener('keydown', (e) => {
      const editing = this._cmd.hasAttribute?.('data-nav-editing');
      if (editing && e.key === 'ArrowUp' && this._hist.length) {
        e.preventDefault();
        this._hix = Math.min(this._hist.length - 1, this._hix + 1);
        this._cmd.value = this._hist[this._hist.length - 1 - this._hix];
      } else if (editing && e.key === 'ArrowDown') {
        e.preventDefault();
        this._hix = Math.max(-1, this._hix - 1);
        this._cmd.value = this._hix < 0 ? '' : this._hist[this._hist.length - 1 - this._hix];
      } else if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this._cmd.blur();
        focusSafe(this._term);
        this.app?.ui?.refreshHints?.();
      }
    });
    this._filter.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this._filter.blur();
        focusSafe(this._term);
        this.app?.ui?.refreshHints?.();
      }
    });

    this._win.addEventListener('focusin', () => this.app?.ui?.refreshHints?.());
    this._win.addEventListener('keydown', (e) => this._onWindowKey(e));
  }

  _setDrawerOpen(box, btn, open, { restoreFocus = false } = {}) {
    if (!box) return;
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    const wasInside = !!(ae && box.contains(ae));
    box.hidden = !open;
    btn?.setAttribute('aria-expanded', String(!!open));
    if (!open && (restoreFocus || wasInside)) {
      focusSafe(btn);
    }
    this.app?.ui?.refreshHints?.();
  }

  _setDisabledPreserveFocus(btn, disabled, fallbackEl) {
    if (!btn) return;
    const hadFocus = typeof document !== 'undefined' && document.activeElement === btn;
    btn.disabled = !!disabled;
    if (disabled && hadFocus) focusSafe(fallbackEl);
  }

  _togglePause() {
    this._paused = !this._paused;
    this._btnPause.textContent = this._paused ? 'Resume' : 'Pause';
    if (!this._paused) {
      this._pausedNew = 0;
      this._stick = true;
      this._fullRedraw();
    }
    this._updateJump();
    this.app?.ui?.refreshHints?.();
  }

  _jumpLatest() {
    this._paused = false;
    this._pausedNew = 0;
    this._btnPause.textContent = 'Pause';
    this._stick = true;
    this._fullRedraw();
    this._toBottom();
    this.app?.ui?.refreshHints?.();
  }

  _selectLogRow(row) {
    if (!row) return;
    this._selectedLogPath = row.dataset.logPath || null;
    for (const r of this._logListEl.querySelectorAll('.rtt-log-item')) {
      const sel = r === row;
      r.classList.toggle('sel', sel);
      r.setAttribute('aria-selected', String(sel));
    }
  }

  _onWindowKey(e) {
    if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey) return;
    if (isEditableTarget(e.target)) {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        e.target.blur?.();
        if (this._pinsBox && !this._pinsBox.hidden && this._pinsBox.contains(e.target)) {
          focusSafe(this._btnPins);
        } else if (this._unlockBox && !this._unlockBox.hidden && this._unlockBox.contains(e.target)) {
          focusSafe(this._btnUnlock);
        } else {
          focusSafe(this._term);
        }
        this.app?.ui?.refreshHints?.();
      }
      return;
    }

    if (e.key === 'Escape') {
      const drawers = [
        [this._logsBox, this._btnLogs],
        [this._unlockBox, this._btnUnlock],
        [this._pinsBox, this._btnPins],
      ];
      const ae = typeof document !== 'undefined' ? document.activeElement : null;
      const focusedDrawer = drawers.find(([box]) => box && !box.hidden && ae && box.contains(ae));
      const openDrawer = focusedDrawer || drawers.find(([box]) => box && !box.hidden);
      if (openDrawer) {
        e.preventDefault();
        e.stopPropagation();
        this._setDrawerOpen(openDrawer[0], openDrawer[1], false, { restoreFocus: true });
        return;
      }
      if (this._viewingFile) {
        e.preventDefault();
        e.stopPropagation();
        this.returnToLive();
        focusSafe(this._term);
        return;
      }
      return;
    }

    if (e.key === 'i' && !e.shiftKey) {
      e.preventDefault();
      e.stopPropagation();
      focusSafe(this._cmd);
      this._cmd?.setAttribute?.('data-nav-editing', 'edit');
      this.app?.ui?.refreshHints?.();
    } else if (e.key === '/' && !e.shiftKey) {
      e.preventDefault();
      e.stopPropagation();
      focusSafe(this._filter);
      this._filter?.setAttribute?.('data-nav-editing', 'edit');
      this._filter.select?.();
      this.app?.ui?.refreshHints?.();
    } else if (e.key === 'c' && !e.shiftKey) {
      e.preventDefault();
      e.stopPropagation();
      this.clear();
    } else if (e.key === 'p' && !e.shiftKey) {
      e.preventDefault();
      e.stopPropagation();
      this._togglePause();
    } else if (e.key === 'G' || (e.code === 'KeyG' && e.shiftKey)) {
      e.preventDefault();
      e.stopPropagation();
      this._jumpLatest();
    }
  }

  async _confirm({ title = 'Confirm', message = '', ok = 'OK', danger = true } = {}) {
    const prev = typeof document !== 'undefined' ? document.activeElement : null;
    let res = true;
    if (typeof this.app?.ui?.confirm === 'function') {
      res = await this.app.ui.confirm({ title, message, ok, danger });
    } else if (typeof globalThis.confirm === 'function') {
      res = globalThis.confirm(message);
    }
    if (prev && prev.isConnected !== false) focusSafe(prev);
    return !!res;
  }

  _wireBus() {
    if (!this.ws || typeof this.ws.on !== 'function') return;
    const on = (topic, fn) => {
      const off = this.ws.on(topic, fn);
      if (typeof off === 'function') this._offs.push(off);
    };
    on('swd.rtt.attached', (d) => this._onAttached(d));
    on('swd.rtt.up', (d) => this._onUp(d));
    on('swd.rtt.log', (d) => this._applyLogStatus(d));
  }

  onShow() {
    this.refreshStatus();
  }

  onConnect() {
    this.refreshStatus();
  }

  onDisconnect() {
    this._stopScanPoll();
    this._setStatusPill('err', 'Gateway offline');
  }

  async refreshStatus() {
    if (!this.ws?.connected) return;
    try {
      const caps = await this.ws.call('swd.ctl', { action: 'caps' });
      this._applyCaps(caps);
    } catch (e) {
      this._setStatusPill('err', `SWD unavailable: ${e?.message || e}`);
      return;
    }
    try {
      const st = await this.ws.call('swd.rtt', { action: 'status' });
      this._applyRttStatus(st);
    } catch { /* RTT may not be active yet */ }
  }

  _applyCaps(caps) {
    if (!caps) return;
    this.caps = caps;
    if (Array.isArray(caps.drivers) && caps.drivers.length) {
      const prev = this._drv.value;
      const opts = ['auto', ...caps.drivers];
      const existing = [...(this._drv.options || [])].map((o) => o.value);
      const changed = existing.length !== opts.length || existing.some((v, idx) => v !== opts[idx]);
      if (changed) {
        const wasFocused = typeof document !== 'undefined' && document.activeElement === this._drv;
        this._drv.replaceChildren(...opts.map((d) => {
          const o = document.createElement('option');
          o.value = d;
          o.textContent = d;
          return o;
        }));
        if (wasFocused) focusSafe(this._drv);
      }
      if (caps.connected && caps.driver && opts.includes(caps.driver)) {
        this._drv.value = caps.driver;
      } else if (!this._pinsSeeded && caps.drivers.includes('spi')) {
        this._drv.value = 'spi';
      } else if (opts.includes(prev)) {
        this._drv.value = prev;
      }
    }
    if (!this._pinsSeeded && caps.default_pins) {
      const p = caps.default_pins;
      if (p.swclk != null) this._clk.value = String(p.swclk);
      if (p.swdio != null) this._dio.value = String(p.swdio);
      this._din.value = String(p.swdio_in != null ? p.swdio_in : -1);
      this._rstPin.value = String(p.nreset != null ? p.nreset : -1);
      if (caps.arch === 'c5' || caps.arch === 'c6') this._khz.value = '4000';
      this._pinsSeeded = true;
    }
    const conn = !!caps.connected;
    const hasDci = !!(caps.features?.dci || /^efr32/i.test(caps.target || ''));
    if (caps.target) {
      const mname = `swd_${caps.target}`;
      if ([...this._modSel.options].some((o) => o.value === mname)) this._modSel.value = mname;
    }
    this._btnUnlock.hidden = !hasDci;
    this._btnUnlock.classList.toggle('rtt-warn-btn', !!caps.locked);
    this._btnUnlock.textContent = caps.locked ? 'LOCKED · Unlock ▾' : 'Unlock ▾';
    this._setDisabledPreserveFocus(this._btnDisc, !conn, this._btnConn);
    this._setDisabledPreserveFocus(this._btnRst, !conn, this._btnConn);
    this._setDisabledPreserveFocus(this._btnHalt, !conn, this._btnConn);
    this._setDisabledPreserveFocus(this._btnRes, !conn, this._btnConn);
    this._setDisabledPreserveFocus(this._btnBoot, !conn || !!caps.locked, conn ? this._btnUnlock : this._btnConn);
    this._setDisabledPreserveFocus(this._btnStart, !conn || !!caps.locked, conn ? this._btnUnlock : this._btnConn);
    this._setDisabledPreserveFocus(this._btnRescan, !conn || !!caps.locked, conn ? this._btnUnlock : this._btnConn);
    if (!conn) {
      this._setDisabledPreserveFocus(this._btnStop, true, this._btnConn);
      this._setStatusPill('', `Disconnected (${caps.target || 'swd'} · ${caps.arch || '?'})`);
    } else if (caps.locked) {
      this._setStatusPill('err', `Locked · ${caps.target} (open Unlock ▾)`);
    } else if (!this.rttStatus?.active) {
      const khz = caps.khz ? `${(caps.khz / 1000).toFixed(caps.khz % 1000 ? 1 : 0)} MHz` : '';
      this._setStatusPill('conn', `Connected · ${caps.target} · ${(caps.driver || '').toUpperCase()} ${khz}`.trim());
    }
    this._updateFooter();
  }

  _applyLogStatus(lg) {
    if (!lg) return;
    this.logStatus = lg;
    const st = lg.state || 'stopped';
    const isRec = st === 'recording';
    const isPaused = st === 'paused';
    const active = isRec || isPaused;
    this._recPill.className = `rtt-rec-pill${isRec ? ' rec' : isPaused ? ' paused' : ''}`;
    if (active) {
      const sz = fmtBytes(lg.bytes || 0);
      const drops = lg.drops ? ` · ${lg.drops} drop` : '';
      this._recStateEl.textContent = `${isRec ? 'REC' : 'PAUSED'} · ${lg.path || lg.file || lg.vol} · ${sz}${drops}`;
    } else {
      const sdTag = lg.sd_ok ? `SD ready (${fmtBytes(lg.sd_free || 0)} free)` : 'LFS fallback (no SD)';
      const errTag = lg.error ? ` · ${lg.error}` : '';
      this._recStateEl.textContent = `Log: Idle · ${sdTag}${errTag}`;
    }
    this._setDisabledPreserveFocus(this._btnRecStart, active, this._btnRecStop);
    this._setDisabledPreserveFocus(this._btnRecPause, !active, this._btnRecStart);
    this._btnRecPause.textContent = isPaused ? 'Resume' : 'Pause';
    this._setDisabledPreserveFocus(this._btnRecStop, !active, this._btnRecStart);
  }

  _applyRttStatus(st) {
    if (!st) return;
    this.rttStatus = st;
    if (st.log) this._applyLogStatus(st.log);
    const active = !!st.active;
    const attached = !!st.attached;
    this._setDisabledPreserveFocus(this._btnStop, !active, this._btnStart);
    if (Array.isArray(st.up_ch)) this._upMeta = st.up_ch;
    if (Array.isArray(st.down_ch)) this._downMeta = st.down_ch;
    this._renderChannelControls();

    if (attached) {
      this._stopScanPoll();
      const addrHex = '0x' + ((Number(st.cb_addr) >>> 0).toString(16));
      this._setStatusPill('att', `RTT @ ${addrHex} (${st.up} up / ${st.down} down)`);
    } else if (active) {
      const span = Math.max(1, (Number(st.scan_end) || 0) - (Number(st.scan_start) || 0));
      const done = Math.max(0, (Number(st.scan_cur) || 0) - (Number(st.scan_start) || 0));
      const pct = Math.min(100, Math.round((done * 100) / span));
      this._setStatusPill('scan', `Scanning SRAM… ${pct}%`);
      this._startScanPoll();
    } else {
      this._stopScanPoll();
      if (this.caps?.connected) this._applyCaps(this.caps);
    }
    this._updateFooter();
  }

  _startScanPoll() {
    if (this._scanTimer || this._disposed) return;
    this._scanTimer = setInterval(async () => {
      if (!this.ws?.connected || this._disposed) { this._stopScanPoll(); return; }
      try {
        const st = await this.ws.call('swd.rtt', { action: 'status' });
        this._applyRttStatus(st);
      } catch { this._stopScanPoll(); }
    }, 450);
  }

  _stopScanPoll() {
    if (this._scanTimer) {
      clearInterval(this._scanTimer);
      this._scanTimer = 0;
    }
  }

  _setStatusPill(cls, text) {
    this._pill.className = `rtt-pill${cls ? ' ' + cls : ''}`;
    this._stateEl.textContent = text;
  }

  async connectTarget() {
    const params = {
      action: 'connect',
      driver: this._drv.value || 'auto',
      swclk: Number(this._clk.value),
      swdio: Number(this._dio.value),
      khz: Number(this._khz.value) || 4000,
    };
    const din = Number(this._din.value);
    const rst = Number(this._rstPin.value);
    if (Number.isFinite(din) && din >= 0) params.swdio_in = din;
    if (Number.isFinite(rst) && rst >= 0) params.nreset = rst;

    this._setStatusPill('scan', 'Connecting SWD…');
    try {
      const r = await this.ws.call('swd.ctl', params);
      this._applyCaps(r);
      this._sysLine(`Connected to ${r.target} (${r.core || 'target'}, ${(r.driver || '').toUpperCase()} ${r.khz} kHz, RAM ${fmtBytes(r.ram_size)}${r.locked ? ', LOCKED' : ''})`);
      if (r.locked) {
        this._setDrawerOpen(this._unlockBox, this._btnUnlock, true);
        await this.refreshSeStatus();
      } else if (this._autoRtt.checked) {
        await this.startRtt(false);
      }
    } catch (e) {
      this._setStatusPill('err', 'Connect failed');
      this._sysLine(`SWD connect failed: ${e?.message || e}`, true);
    }
  }

  async switchTargetModule(modName) {
    if (!modName || !this.ws?.connected) return;
    this._sysLine(`Switching SWD target module to ${modName}…`);
    try {
      const lst = await this.ws.call('pex.list', {});
      const running = (lst?.modules || []).filter((m) => m.running && /^swd_/.test(m.name) && m.name !== modName);
      for (const m of running) {
        try { await this.ws.call('pex.stop', { name: m.name }); } catch {}
      }
      const target = (lst?.modules || []).find((m) => m.name === modName);
      if (!target || !target.loaded) {
        try { await this.ws.call('pex.load', { name: modName }); } catch {}
      }
      await this.ws.call('pex.start', { name: modName });
      await this.refreshStatus();
      this._sysLine(`Active SWD target module: ${modName}`);
    } catch (e) {
      this._sysLine(`Switch module failed: ${e?.message || e}`, true);
    }
  }

  async bootCapture() {
    const rec = !!this._chkBootRec.checked;
    const params = {
      action: 'boot_capture',
      record: rec,
      vol: this._recVol.value || 'auto',
      ch_mask: 0xFF,
      poll_ms: Math.min(10, Number(this._poll.value) || 5),
      nreset: false, // SYSRESETREQ keeps EFR32MG21 Secure Debug unlocked
      clear_cb: true,
      ws_emit: true,
    };
    const a = parseAddress(this._addr.value);
    if (Number.isNaN(a)) {
      this._sysLine('Invalid CB address (expected 0x... or decimal)', true);
      return;
    }
    if (a !== null) params.addr = `0x${a.toString(16)}`;
    if (this._viewingFile) this.returnToLive();
    try {
      const st = await this.ws.call('swd.rtt', params);
      this._applyRttStatus(st);
      this._sysLine(`Boot capture armed (SYSRESETREQ, ${params.poll_ms} ms poll${rec ? `, recording to ${st.log?.path || params.vol}` : ''})`);
    } catch (e) {
      this._sysLine(`Boot capture failed: ${e?.message || e}`, true);
    }
  }

  async startBackendLog() {
    try {
      const lg = await this.ws.call('swd.rtt', {
        action: 'log_start',
        vol: this._recVol.value || 'auto',
        ch_mask: 0xFF,
      });
      this._applyLogStatus(lg);
      this._sysLine(`Backend logging started -> ${lg.path}`);
    } catch (e) {
      this._sysLine(`Log start failed: ${e?.message || e}`, true);
    }
  }

  async togglePauseBackendLog() {
    const paused = this.logStatus?.state === 'paused';
    try {
      const lg = await this.ws.call('swd.rtt', { action: paused ? 'log_resume' : 'log_pause' });
      this._applyLogStatus(lg);
      this._sysLine(paused ? 'Backend logging resumed' : 'Backend logging paused');
    } catch (e) {
      this._sysLine(`Log pause/resume failed: ${e?.message || e}`, true);
    }
  }

  async stopBackendLog() {
    try {
      const lg = await this.ws.call('swd.rtt', { action: 'log_stop' });
      this._applyLogStatus(lg);
      this._sysLine(`Backend logging stopped (${fmtBytes(lg.bytes || 0)} written to ${lg.path || lg.file || 'log'})`);
      if (!this._logsBox.hidden) await this.refreshSavedLogs();
    } catch (e) {
      this._sysLine(`Log stop failed: ${e?.message || e}`, true);
    }
  }

  async refreshSeStatus() {
    if (!this.caps?.connected) {
      this._ruSummary.textContent = 'Connect SWD first';
      return;
    }
    try {
      const st = await this.ws.call('swd.dci', { action: 'se_status' });
      let serialHex = '';
      let challengeHex = '';
      try { serialHex = (await this.ws.call('swd.dci', { action: 'se_serial' }))?.serial_hex || ''; } catch {}
      try { challengeHex = (await this.ws.call('swd.dci', { action: 'get_challenge' }))?.challenge_hex || ''; } catch {}
      this._seInfo = { ...st, serial_hex: serialHex, challenge_hex: challengeHex };
      this._ruSummary.textContent =
        `SE ${st.se_fw || '?'} · lock=${st.debug_lock_active ? 'ON' : 'off'} · sec_dbg=${st.secure_debug_enabled ? 'on' : 'off'} · erase=${st.device_erase_enabled ? 'on' : 'off'}` +
        (serialHex ? ` · ser=${serialHex.slice(-16)}` : '') +
        (challengeHex ? ` · chal=${challengeHex}` : '');
      this._ruErase.disabled = st.device_erase_enabled === false;
    } catch (e) {
      this._ruSummary.textContent = `DCI error: ${e?.message || e}`;
    }
  }

  async unlockEfr32(thenBootCapture = false) {
    try {
      if (!this.caps?.connected) {
        await this.connectTarget();
        if (!this.caps?.connected) return;
      }
      let tokenHex = this._ruToken.value.replace(/\s+/g, '');
      if (!tokenHex) {
        await this.refreshSeStatus();
        if (!this._seInfo?.serial_hex || !this._seInfo?.challenge_hex) {
          throw new Error('Could not read SE serial/challenge via DCI');
        }
        const pem = this._ruKeyPem.value.trim();
        const built = await buildEfr32UnlockToken({
          serialHex: this._seInfo.serial_hex,
          challengeHex: this._seInfo.challenge_hex,
          commandKeyPem: this._loadedCertBytes ? null : pem,
          certBytes: this._loadedCertBytes,
          certKeyPem: this._loadedCertBytes ? pem : null,
        });
        tokenHex = built.tokenHex;
      }
      this._sysLine('Sending EFR32 DCI OPEN_DEBUG…');
      const res = await this.ws.call('swd.dci', {
        action: 'open_debug',
        unlock_bits: EFR32_DEFAULT_UNLOCK_BITS,
        token_hex: tokenHex,
      });
      await this.refreshStatus();
      this._sysLine(`MG21 unlock result: unlocked=${res.unlocked} (RAM ${fmtBytes(res.ram_size)})`);
      if (res.unlocked) {
        this._setDrawerOpen(this._unlockBox, this._btnUnlock, false, { restoreFocus: true });
        if (thenBootCapture) {
          await this.bootCapture();
        }
      }
    } catch (e) {
      this._sysLine(`Unlock failed: ${e?.message || e}`, true);
    }
  }

  async eraseEfr32Device() {
    const ok = await this._confirm({
      title: 'Mass-erase EFR32 device?',
      message: 'Mass-erase the EFR32 device flash and remove debug lock?',
      ok: 'Erase Device',
      danger: true,
    });
    if (!ok) return;
    try {
      await this.ws.call('swd.dci', { action: 'erase_device', confirm: true });
      this._sysLine('EFR32 device erased & unlocked');
      await this.refreshStatus();
    } catch (e) {
      this._sysLine(`Device erase failed: ${e?.message || e}`, true);
    }
  }

  async _callFs(op, params, maxRetries = 40) {
    let delay = 25;
    for (let attempt = 0; ; attempt++) {
      try {
        return await this.ws.call(op, params);
      } catch (e) {
        if ((e?.code === 'busy' || /busy/i.test(String(e?.message || ''))) && attempt < maxRetries) {
          await new Promise((r) => setTimeout(r, delay));
          delay = Math.min(120, Math.round(delay * 1.4));
          continue;
        }
        throw e;
      }
    }
  }

  async _readFsAll(fsPath) {
    const chunks = [];
    let offset = 0;
    let total = 0;
    for (;;) {
      const r = await this._callFs('fs.read', { path: fsPath, offset, len: 480 });
      const b = b64ToBytes(r?.data || '');
      if (b.length) {
        chunks.push(b);
        total += b.length;
        offset += b.length;
      }
      if (!r || r.eof || b.length === 0) break;
    }
    const out = new Uint8Array(total);
    let pos = 0;
    for (const c of chunks) { out.set(c, pos); pos += c.length; }
    return out;
  }

  async refreshSavedLogs() {
    if (!this.ws?.connected) return;
    const ae = typeof document !== 'undefined' ? document.activeElement : null;
    let focusSnap = null;
    if (ae && this._logListEl.contains(ae)) {
      const row = ae.closest?.('.rtt-log-item');
      const rows = [...this._logListEl.querySelectorAll('.rtt-log-item')];
      focusSnap = {
        path: row?.dataset?.logPath || null,
        act: ae.dataset?.act || null,
        idx: row ? rows.indexOf(row) : -1,
      };
    }
    this._logListEl.textContent = 'Loading…';
    const items = [];
    const dirs = [
      { vol: 'sd', fsDir: 'sd/rtt_logs', pexPrefix: 'sd:/rtt_logs' },
      { vol: 'lfs', fsDir: 'rtt_logs', pexPrefix: 'lfs:/rtt_logs' },
    ];
    for (const d of dirs) {
      try {
        const res = await this._callFs('fs.list', { path: d.fsDir, max: 128 });
        for (const e of (res?.entries || [])) {
          if (e.dir) continue;
          items.push({
            vol: d.vol,
            name: e.name,
            fsPath: `${d.fsDir}/${e.name}`,
            pexPath: `${d.pexPrefix}/${e.name}`,
            size: Number(e.size) || 0,
          });
        }
      } catch { /* directory may not exist yet */ }
    }
    items.sort((a, b) => b.name.localeCompare(a.name));
    this._savedLogItems = items;
    this._rlMeta.textContent = `${items.length} file${items.length === 1 ? '' : 's'}`;
    if (!items.length) {
      this._logListEl.textContent = 'No saved RTT logs yet. Click ● Rec or Boot Capture to record.';
      if (focusSnap) focusSafe(this._q('.rl-refresh'));
      return;
    }
    const rows = items.map((it) => {
      const row = document.createElement('div');
      row.className = 'rtt-log-item';
      row.tabIndex = 0;
      row.setAttribute('role', 'option');
      const isSel = this._selectedLogPath === it.pexPath;
      row.classList.toggle('sel', isSel);
      row.setAttribute('aria-selected', String(isSel));
      row.dataset.logPath = it.pexPath;
      const p = document.createElement('span');
      p.className = 'rtt-log-path';
      p.textContent = `${it.pexPath} (${fmtBytes(it.size)})`;
      const bView = document.createElement('button');
      bView.type = 'button';
      bView.className = 'pane-btn';
      bView.dataset.act = 'view';
      bView.textContent = 'View';
      bView.addEventListener('click', () => this.openSavedLog(it));
      const bDl = document.createElement('button');
      bDl.type = 'button';
      bDl.className = 'pane-btn';
      bDl.dataset.act = 'dl';
      bDl.textContent = 'Download';
      bDl.addEventListener('click', () => this.downloadSavedLog(it));
      const bDel = document.createElement('button');
      bDel.type = 'button';
      bDel.className = 'pane-btn';
      bDel.dataset.act = 'del';
      bDel.textContent = 'Delete';
      bDel.addEventListener('click', () => this.deleteSavedLog(it));
      row.append(p, bView, bDl, bDel);
      return row;
    });
    this._logListEl.replaceChildren(...rows);
    if (focusSnap) {
      const matchRow = (focusSnap.path && rows.find((r) => r.dataset.logPath === focusSnap.path))
        || rows[Math.min(Math.max(focusSnap.idx, 0), rows.length - 1)]
        || rows[0];
      const target = (focusSnap.act && matchRow?.querySelector?.(`[data-act="${focusSnap.act}"]`)) || matchRow;
      if (target) focusSafe(target);
    }
  }

  async openSavedLog(item) {
    try {
      this._sysLine(`Loading ${item.pexPath} (${fmtBytes(item.size)})…`);
      const bytes = await this._readFsAll(item.fsPath);
      if (!this._viewingFile) {
        this._liveSnapshot = {
          lines: this._lines,
          partial: new Map(this._partial),
          hexOff: this._hexOff,
        };
      }
      this._viewingFile = item.pexPath;
      this._bannerText.textContent = `Viewing saved log: ${item.pexPath} (${fmtBytes(bytes.length)})`;
      this._banner.hidden = false;
      this._lines = [];
      this._partial.clear();
      this._hexOff = 0;
      this._ingestBytes(0, bytes, false);
      this._fullRedraw();
      this.app?.ui?.refreshHints?.();
    } catch (e) {
      this._sysLine(`Open saved log failed: ${e?.message || e}`, true);
    }
  }

  returnToLive() {
    if (!this._viewingFile) return;
    this._viewingFile = null;
    this._banner.hidden = true;
    if (this._liveSnapshot) {
      this._lines = this._liveSnapshot.lines;
      this._partial = this._liveSnapshot.partial;
      this._hexOff = this._liveSnapshot.hexOff;
      this._liveSnapshot = null;
    }
    this._stick = true;
    this._fullRedraw();
    this._updateFooter();
    this.app?.ui?.refreshHints?.();
  }

  async downloadSavedLog(item) {
    if (typeof Blob === 'undefined' || typeof URL === 'undefined') return;
    try {
      const bytes = await this._readFsAll(item.fsPath);
      const blob = new Blob([bytes], { type: 'application/octet-stream' });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = item.name;
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    } catch (e) {
      this._sysLine(`Download failed: ${e?.message || e}`, true);
    }
  }

  async deleteSavedLog(item) {
    const ok = await this._confirm({
      title: 'Delete saved log?',
      message: `Delete saved RTT log "${item.pexPath}"?`,
      ok: 'Delete',
      danger: true,
    });
    if (!ok) return;
    try {
      await this.ws.call('swd.rtt', { action: 'log_delete', path: item.pexPath });
      this._sysLine(`Deleted ${item.pexPath}`);
      if (item.vol === 'sd') {
        await new Promise((r) => setTimeout(r, 80));
      }
      await this.refreshSavedLogs();
    } catch (e) {
      this._sysLine(`Delete failed: ${e?.message || e}`, true);
    }
  }

  async disconnectTarget() {
    try {
      await this.ws.call('swd.ctl', { action: 'disconnect' });
      this.rttStatus = null;
      this._stopScanPoll();
      this._sysLine('SWD disconnected');
      await this.refreshStatus();
    } catch (e) {
      this._sysLine(`Disconnect failed: ${e?.message || e}`, true);
    }
  }

  async resetTarget() {
    const rst = Number(this._rstPin.value);
    const useNreset = Number.isFinite(rst) && rst >= 0;
    try {
      await this.ws.call('swd.ctl', { action: 'reset', halt: false, nreset: useNreset });
      this._sysLine(`Target reset (${useNreset ? 'nRESET' : 'SYSRESETREQ'})`);
    } catch (e) {
      this._sysLine(`Reset failed: ${e?.message || e}`, true);
    }
  }

  async ctlAction(action) {
    try {
      const r = await this.ws.call('swd.ctl', { action });
      this._sysLine(`${action}: ${JSON.stringify(r)}`);
    } catch (e) {
      this._sysLine(`${action} failed: ${e?.message || e}`, true);
    }
  }

  async startRtt(rescan = false) {
    const params = {
      action: rescan ? 'rescan' : 'start',
      ch_mask: 0xFF,
      poll_ms: Number(this._poll.value) || 20,
      ws_emit: true,
    };
    if (!rescan) {
      const a = parseAddress(this._addr.value);
      if (Number.isNaN(a)) {
        this._sysLine('Invalid CB address (expected 0x... or decimal)', true);
        return;
      }
      if (a !== null) params.addr = `0x${a.toString(16)}`;
    }
    try {
      const st = await this.ws.call('swd.rtt', params);
      this._applyRttStatus(st);
      if (st.attached) {
        this._sysLine(`RTT attached @ 0x${(Number(st.cb_addr) >>> 0).toString(16)} (${st.up} up / ${st.down} down)`);
      } else {
        this._sysLine(`Scanning target SRAM 0x${(Number(st.scan_start) >>> 0).toString(16)}..0x${(Number(st.scan_end) >>> 0).toString(16)} for SEGGER RTT…`);
      }
    } catch (e) {
      this._setStatusPill('err', 'RTT start failed');
      this._sysLine(`RTT start failed: ${e?.message || e}`, true);
    }
  }

  async stopRtt() {
    try {
      await this.ws.call('swd.rtt', { action: 'stop' });
      this._stopScanPoll();
      this.rttStatus = { ...(this.rttStatus || {}), active: false, attached: false };
      this._applyRttStatus(this.rttStatus);
      this._sysLine('RTT stopped');
    } catch (e) {
      this._sysLine(`RTT stop failed: ${e?.message || e}`, true);
    }
  }

  async sendInput() {
    const raw = this._cmd.value;
    this._cmd.value = '';
    if (raw.trim()) {
      this._hist.push(raw);
      if (this._hist.length > 64) this._hist.shift();
      this._hix = -1;
    }
    const ch = Number(this._inCh.value) || 0;
    if (this._inMode.value === 'hex') {
      const clean = raw.replace(/\s+/g, '');
      if (!clean || (clean.length & 1) || !/^[0-9a-f]+$/i.test(clean)) {
        this._sysLine('Invalid hex bytes to send', true);
        return;
      }
      await this.sendRawHex(clean, ch);
      return;
    }
    const payload = applyLineEnding(raw, this._inEol.value);
    if (!payload) return;
    try {
      const r = await this.ws.call('swd.rtt', { action: 'write', ch, data: payload });
      this._txTotal += Number(r?.written) || payload.length;
      this._updateFooter();
    } catch (e) {
      this._sysLine(`RTT write error: ${e?.message || e}`, true);
    }
  }

  async sendRawHex(hex, ch = Number(this._inCh.value) || 0) {
    try {
      const r = await this.ws.call('swd.rtt', { action: 'write', ch, hex });
      this._txTotal += Number(r?.written) || Math.floor(hex.length / 2);
      this._updateFooter();
    } catch (e) {
      this._sysLine(`RTT write error: ${e?.message || e}`, true);
    }
  }

  _onAttached(d) {
    if (!d) return;
    this._stopScanPoll();
    if (Array.isArray(d.up_ch)) this._upMeta = d.up_ch;
    if (Array.isArray(d.down_ch)) this._downMeta = d.down_ch;
    this.rttStatus = {
      ...(this.rttStatus || {}),
      active: true,
      attached: true,
      cb_addr: d.addr,
      up: d.up,
      down: d.down,
    };
    this._renderChannelControls();
    const addrHex = '0x' + ((Number(d.addr) >>> 0).toString(16));
    this._setStatusPill('att', `RTT @ ${addrHex} (${d.up} up / ${d.down} down)`);
    this._sysLine(`Attached to SEGGER RTT @ ${addrHex} (${d.up} up / ${d.down} down)`);
    this._updateFooter();
  }

  _onUp(d) {
    if (!d) return;
    const ch = Number(d.ch) || 0;
    let bytes;
    if (d.hex) bytes = hexToBytes(d.hex);
    else if (d.b64 && typeof atob === 'function') {
      const bin = atob(d.b64);
      bytes = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    } else return;
    if (!bytes.length) return;

    this._rxTotal += bytes.length;
    this._rxWindowBytes += bytes.length;
    this._chanRx.set(ch, (this._chanRx.get(ch) || 0) + bytes.length);
    if (this._viewingFile) {
      this._updateFooter();
      return;
    }
    this._ingestBytes(ch, bytes, true);
  }

  _ingestBytes(ch, bytes, schedule) {
    if (this._view.value === 'hex') {
      const dumpLines = formatHexDump(bytes, this._hexOff);
      this._hexOff += bytes.length;
      const ts = fmtTime();
      for (const dl of dumpLines) {
        this._pushLine({ ch, ts, segs: [{ text: dl }], plain: dl, kind: 'hex' });
      }
      if (schedule) this._scheduleDraw();
      return;
    }

    let dec = this._decoders.get(ch);
    if (!dec) { dec = new TextDecoder('utf-8', { fatal: false }); this._decoders.set(ch, dec); }
    let ansi = this._ansi.get(ch);
    if (!ansi) { ansi = createAnsiState(); this._ansi.set(ch, ansi); }

    const chunk = dec.decode(bytes, { stream: schedule }).replace(/\r\n/g, '\n').replace(/\r/g, '\n');
    const segs = parseAnsiSgr(chunk, ansi);
    let cur = this._partial.get(ch) || null;
    const nowTs = fmtTime();

    for (const seg of segs) {
      const parts = seg.text.split('\n');
      for (let idx = 0; idx < parts.length; idx++) {
        const piece = parts[idx];
        if (piece) {
          if (!cur) cur = { ch, ts: nowTs, segs: [], plain: '', kind: 'rtt' };
          cur.segs.push({ ...seg, text: piece });
          cur.plain += piece;
        }
        if (idx < parts.length - 1) {
          this._pushLine(cur || { ch, ts: nowTs, segs: [], plain: '', kind: 'rtt' });
          cur = null;
        }
      }
    }
    if (cur) this._partial.set(ch, cur);
    else this._partial.delete(ch);

    if (schedule) this._scheduleDraw();
  }

  _pushLine(entry) {
    this._lines.push(entry);
    if (this._lines.length > MAX_LINES) {
      this._lines.splice(0, this._lines.length - MAX_LINES);
    }
    if (this._paused) this._pausedNew++;
  }

  _sysLine(text, isErr = false) {
    this._pushLine({
      ch: -1,
      ts: fmtTime(),
      segs: [{ text }],
      plain: text,
      kind: isErr ? 'err' : 'sys',
    });
    this._scheduleDraw();
  }

  _renderChannelControls() {
    const nUp = Math.min(Math.max(this._upMeta.length, Number(this.rttStatus?.up) || 0, 1), 8);
    const existingChips = [...this._chansEl.querySelectorAll('.rtt-ch')];
    if (existingChips.length === nUp) {
      for (let i = 0; i < nUp; i++) {
        const meta = this._upMeta[i];
        const label = meta?.name ? `Ch ${i}: ${meta.name}` : `Ch ${i}`;
        const rx = this._chanRx.get(i) || 0;
        const btn = existingChips[i];
        const on = this._chanVisible.has(i);
        btn.classList.toggle('on', on);
        btn.setAttribute('aria-pressed', String(on));
        const nextText = rx ? `${label} (${fmtBytes(rx)})` : label;
        if (btn.textContent !== nextText) btn.textContent = nextText;
      }
    } else {
      const ae = typeof document !== 'undefined' ? document.activeElement : null;
      const focusedCh = ae && this._chansEl.contains(ae) && ae.dataset?.ch != null ? Number(ae.dataset.ch) : null;
      const chips = [];
      for (let i = 0; i < nUp; i++) {
        const meta = this._upMeta[i];
        const label = meta?.name ? `Ch ${i}: ${meta.name}` : `Ch ${i}`;
        const rx = this._chanRx.get(i) || 0;
        const btn = document.createElement('button');
        btn.type = 'button';
        const on = this._chanVisible.has(i);
        btn.className = `rtt-ch${on ? ' on' : ''}`;
        btn.dataset.ch = String(i);
        btn.setAttribute('aria-pressed', String(on));
        btn.textContent = rx ? `${label} (${fmtBytes(rx)})` : label;
        btn.addEventListener('click', () => {
          if (this._chanVisible.has(i)) this._chanVisible.delete(i);
          else this._chanVisible.add(i);
          const nowOn = this._chanVisible.has(i);
          btn.classList.toggle('on', nowOn);
          btn.setAttribute('aria-pressed', String(nowOn));
          this._fullRedraw();
        });
        chips.push(btn);
      }
      this._chansEl.replaceChildren(...chips);
      if (focusedCh != null && chips.length) {
        focusSafe(chips[Math.min(focusedCh, chips.length - 1)]);
      }
    }

    const nDown = Math.min(Math.max(this._downMeta.length, Number(this.rttStatus?.down) || 0, 1), 8);
    const wantDown = [];
    for (let i = 0; i < nDown; i++) {
      const name = this._downMeta[i]?.name;
      wantDown.push([String(i), name ? `Ch ${i}: ${name}` : `Ch ${i}`]);
    }
    const curDown = [...(this._inCh.options || [])];
    const downChanged = curDown.length !== wantDown.length
      || curDown.some((o, i) => o.value !== wantDown[i][0] || o.textContent !== wantDown[i][1]);
    if (downChanged) {
      const prevDown = this._inCh.value;
      const wasFocused = typeof document !== 'undefined' && document.activeElement === this._inCh;
      const opts = wantDown.map(([val, txt]) => {
        const o = document.createElement('option');
        o.value = val;
        o.textContent = txt;
        return o;
      });
      this._inCh.replaceChildren(...opts);
      if (opts.some((o) => o.value === prevDown)) this._inCh.value = prevDown;
      if (wasFocused) focusSafe(this._inCh);
    }
  }

  _scheduleDraw() {
    if (this._dirty || this._disposed) return;
    this._dirty = true;
    const run = () => {
      this._raf = 0;
      this._dirty = false;
      if (this._disposed) return;
      if (!this._paused) this._fullRedraw();
      this._updateFooter();
      this._updateJump();
    };
    if (typeof requestAnimationFrame === 'function') this._raf = requestAnimationFrame(run);
    else run();
  }

  _matchesFilter(entry, needle) {
    if (entry.ch >= 0 && !this._chanVisible.has(entry.ch)) return false;
    if (!needle) return true;
    return entry.plain.toLowerCase().includes(needle);
  }

  _buildLineEl(entry, showTs, multiCh, ansiMode) {
    const div = document.createElement('div');
    div.className = `rtt-line${entry.kind === 'sys' ? ' rtt-sys' : entry.kind === 'err' ? ' rtt-err' : ''}`;
    if (showTs) {
      const ts = document.createElement('span');
      ts.className = 'rtt-ts';
      ts.textContent = entry.ts;
      div.appendChild(ts);
    }
    if (multiCh && entry.ch >= 0) {
      const tag = document.createElement('span');
      tag.className = 'rtt-ch-tag';
      tag.textContent = `[${entry.ch}]`;
      div.appendChild(tag);
    }
    if (!ansiMode || entry.kind !== 'rtt') {
      div.appendChild(document.createTextNode(entry.plain));
      return div;
    }
    for (const seg of entry.segs) {
      if (!seg.fg && !seg.bg && !seg.bold && !seg.dim && !seg.underline) {
        div.appendChild(document.createTextNode(seg.text));
      } else {
        const sp = document.createElement('span');
        if (seg.fg) sp.style.color = seg.fg;
        if (seg.bg) sp.style.backgroundColor = seg.bg;
        if (seg.bold) sp.style.fontWeight = '700';
        if (seg.dim) sp.style.opacity = '0.68';
        if (seg.underline) sp.style.textDecoration = 'underline';
        sp.textContent = seg.text;
        div.appendChild(sp);
      }
    }
    return div;
  }

  _fullRedraw() {
    if (!this._term) return;
    const needle = this._filter.value.trim().toLowerCase();
    const showTs = this._ts.checked;
    const ansiMode = this._view.value === 'ansi';
    const multiCh = (Number(this.rttStatus?.up) || 1) > 1;
    const frag = document.createDocumentFragment();
    for (const entry of this._lines) {
      if (this._matchesFilter(entry, needle)) {
        frag.appendChild(this._buildLineEl(entry, showTs, multiCh, ansiMode));
      }
    }
    for (const partial of this._partial.values()) {
      if (this._matchesFilter(partial, needle)) {
        frag.appendChild(this._buildLineEl(partial, showTs, multiCh, ansiMode));
      }
    }
    this._term.replaceChildren(frag);
    if (this._stick) this._toBottom();
    this._renderChannelControls();
  }

  _toBottom() {
    const l = this._term;
    l.scrollTop = l.scrollHeight;
    this._ownTop = l.scrollTop;
    this._updateJump();
  }

  _updateJump() {
    if (!this._jump) return;
    if (this._paused) {
      this._jump.hidden = false;
      this._jump.textContent = this._pausedNew ? `▶ Resume (+${this._pausedNew})` : '▶ Resume';
    } else if (!this._stick) {
      this._jump.hidden = false;
      this._jump.textContent = '↓ Latest';
    } else {
      this._jump.hidden = true;
    }
  }

  _updateFooter() {
    if (!this._rfTarget) return;
    if (this.caps?.connected) {
      const ram = this.caps.ram_size ? ` · SRAM ${fmtBytes(this.caps.ram_size)}` : '';
      this._rfTarget.textContent = `Target: ${this.caps.target}${this.caps.core ? ` (${this.caps.core})` : ''}${ram}`;
    } else {
      this._rfTarget.textContent = `Target: ${this.caps?.target || '—'} (disconnected)`;
    }
    const rate = this._rxRate ? ` (${fmtBytes(this._rxRate)}/s)` : '';
    this._rfRx.textContent = `RX: ${fmtBytes(this._rxTotal)}${rate}`;
    this._rfTx.textContent = `TX: ${fmtBytes(this._txTotal)}`;
    this._rfLines.textContent = `Lines: ${this._lines.length}`;
  }

  clear() {
    this._lines = [];
    this._partial.clear();
    this._hexOff = 0;
    this._pausedNew = 0;
    this._fullRedraw();
    this._updateFooter();
  }

  _visiblePlainText() {
    const needle = this._filter.value.trim().toLowerCase();
    const showTs = this._ts.checked;
    const out = [];
    for (const e of this._lines) {
      if (!this._matchesFilter(e, needle)) continue;
      out.push(showTs ? `${e.ts} ${e.plain}` : e.plain);
    }
    for (const p of this._partial.values()) {
      if (!this._matchesFilter(p, needle)) continue;
      out.push(showTs ? `${p.ts} ${p.plain}` : p.plain);
    }
    return out.join('\n');
  }

  copyAll() {
    const txt = this._visiblePlainText();
    navigator.clipboard?.writeText?.(txt);
  }

  downloadLog() {
    if (typeof Blob === 'undefined' || typeof URL === 'undefined') return;
    const txt = this._visiblePlainText() + '\n';
    const blob = new Blob([txt], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `rtt-${new Date().toISOString().replace(/[:.]/g, '-')}.log`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  saveState() {
    return {
      lines: this._lines.slice(-500),
      addr: this._addr.value,
      poll: this._poll.value,
      view: this._view.value,
      ts: this._ts.checked,
      wrap: this._wrap.checked,
      autoRtt: this._autoRtt.checked,
      eol: this._inEol.value,
      hist: this._hist.slice(-32),
      chans: [...this._chanVisible],
    };
  }

  restoreState(st) {
    if (!st || typeof st !== 'object') return;
    if (Array.isArray(st.lines)) this._lines = st.lines.slice(-MAX_LINES);
    if (typeof st.addr === 'string') this._addr.value = st.addr;
    if (typeof st.poll === 'string') this._poll.value = st.poll;
    if (typeof st.view === 'string') this._view.value = st.view;
    if (typeof st.ts === 'boolean') this._ts.checked = st.ts;
    if (typeof st.wrap === 'boolean') {
      this._wrap.checked = st.wrap;
      this._term.classList.toggle('nowrap', !st.wrap);
    }
    if (typeof st.autoRtt === 'boolean') this._autoRtt.checked = st.autoRtt;
    if (typeof st.eol === 'string') this._inEol.value = st.eol;
    if (Array.isArray(st.hist)) this._hist = st.hist.slice(-64);
    if (Array.isArray(st.chans)) this._chanVisible = new Set(st.chans);
    this._fullRedraw();
    this._updateFooter();
  }

  dispose() {
    this._disposed = true;
    this._stopScanPoll();
    if (this._rateTimer) { clearInterval(this._rateTimer); this._rateTimer = 0; }
    if (this._raf && typeof cancelAnimationFrame === 'function') {
      cancelAnimationFrame(this._raf);
      this._raf = 0;
    }
    for (const off of this._offs) {
      try { off(); } catch {}
    }
    this._offs = [];
    this._disposeHints = null;
  }
}

/* ---- PEX UI Registration Entrypoints -------------------------------------- */

const instances = new WeakMap();

export function register(app, savedState) {
  if (!app) throw new Error('swd_rtt register(app): app is required');
  if (instances.has(app)) unregister(app);

  acquireStyle();
  const box = { win: null, saved: savedState };
  instances.set(app, box);

  app.addWindow?.(
    WIN_ID,
    { title: 'RTT Viewer', short: 'RTT', group: 'Debug' },
    (el) => {
      const win = new RttViewerWindow(el, app, box.saved);
      box.win = win;
      box.saved = null;
      return win;
    },
  );
  return box;
}

export function unregister(app) {
  const box = instances.get(app);
  if (!box) return;
  instances.delete(app);
  try {
    box.win?.dispose?.();
  } finally {
    app?.ui?.unregisterHints?.(WIN_ID);
    app?.removeWindow?.(WIN_ID);
    releaseStyle();
  }
}

export function saveState(app) {
  return instances.get(app)?.win?.saveState?.();
}

export function restoreState(app, state) {
  const box = instances.get(app);
  if (!box) return;
  if (box.win) box.win.restoreState(state);
  else box.saved = state;
}
