// Imports a PD Events CSV back into decoded rows.

import { PD_COLUMNS } from './events-columns.js';
import { parseHex, parseSop, sopName } from './pd-decode.js';

const HEADER_ALIAS = new Map([
  ['t (s)', 't'],
  ['kind', 'kind'],
  ['sop', 'sop'],
  ['dev_ms', 'dev_ms'],
]);

function columnKey(header) {
  const s = String(header ?? '').trim().toLowerCase();
  if (!s) return null;
  if (HEADER_ALIAS.has(s)) return HEADER_ALIAS.get(s);
  for (const c of PD_COLUMNS) {
    if (s === c.key.toLowerCase() || s === c.label.toLowerCase()) return c.key;
  }
  return null;
}

function parseKind(value) {
  const s = String(value ?? '').trim().toLowerCase().replace(/[\s-]+/g, '_');
  if (!s) return { display: '', internal: null };
  if (s === 'pd_msg' || s === 'msg') return { display: 'PD_MSG', internal: 'msg' };
  if (s === 'pd_event' || s === 'event' || s === 'connect' || s === 'disconnect') {
    return { display: 'PD_EVENT', internal: 'event' };
  }
  if (s === 'usb_event' || s === 'usb') return { display: 'USB_EVENT', internal: 'usb' };
  return { display: String(value).trim(), internal: 'event' };
}

function numericText(value) {
  const s = String(value ?? '').trim();
  if (!s) return '';
  return Number.isFinite(Number(s)) ? s : '';
}

function parseData(value) {
  const raw = String(value ?? '').trim();
  if (!raw) return { hex: '', text: '' };
  const compact = raw.replace(/\s+/g, '').replace(/^0x/i, '');
  if (/^[0-9a-f]+$/i.test(compact) && compact.length % 2 === 0 && parseHex(compact)) {
    return { hex: compact.toLowerCase(), text: '' };
  }
  return { hex: '', text: raw };
}

export function parseCsv(text) {
  let src = String(text ?? '');
  if (src.charCodeAt(0) === 0xfeff) src = src.slice(1);
  const rows = [];
  let row = [];
  let cur = '';
  let quoted = false;
  for (let i = 0; i < src.length; i++) {
    const c = src[i];
    if (quoted) {
      if (c === '"') {
        if (src[i + 1] === '"') { cur += '"'; i++; continue; }
        quoted = false;
        continue;
      }
      cur += c;
      continue;
    }
    if (c === '"') { quoted = true; continue; }
    if (c === ',') { row.push(cur); cur = ''; continue; }
    if (c === '\n' || c === '\r') {
      if (c === '\r' && src[i + 1] === '\n') i++;
      row.push(cur);
      rows.push(row);
      row = [];
      cur = '';
      continue;
    }
    cur += c;
  }
  if (cur.length || row.length) {
    row.push(cur);
    rows.push(row);
  }
  return rows;
}

function has(fields, key) {
  return Object.prototype.hasOwnProperty.call(fields, key);
}

function rowEvent(fields) {
  const out = { ...fields };
  let sop = null;
  let sopKnown = false;
  if (has(out, 'sop_n')) {
    if (out.sop_n.trim()) {
      const n = parseSop(out.sop_n);
      if (n == null) out.sop_n = '';
      else { sop = n; sopKnown = true; out.sop_n = String(n); }
    } else out.sop_n = '';
  }
  if (!sopKnown && has(out, 'sop')) {
    if (out.sop.trim()) {
      const n = parseSop(out.sop);
      if (n == null) out.sop = '';
      else { sop = n; sopKnown = true; }
    } else out.sop = '';
  }
  for (const key of ['t', 'dev_ms', 't_us', 'len']) {
    if (has(out, key)) out[key] = numericText(out[key]);
  }

  let dataHex = '';
  if (has(out, 'data')) {
    const parsed = parseData(out.data);
    if (parsed.hex) {
      dataHex = parsed.hex;
      delete out.data;
    } else out.data = parsed.text;
  }

  let kind = 'event';
  if (has(out, 'kind')) {
    const parsed = parseKind(out.kind);
    out.kind = parsed.display;
    if (parsed.internal) kind = parsed.internal;
  } else if (dataHex) {
    kind = 'msg';
  }

  let tUs = 0;
  if (has(out, 't_us') && out.t_us !== '') tUs = Number(out.t_us);
  else if (has(out, 't') && out.t !== '') tUs = Number(out.t) * 1e6;
  const devMs = has(out, 'dev_ms') && out.dev_ms !== '' ? Number(out.dev_ms) : 0;

  return {
    tUs,
    devMs,
    kind,
    sop: sopKnown ? sop : 0,
    sopKnown,
    dataLen: dataHex ? dataHex.length / 2 : 0,
    dataHex,
    fields: out,
  };
}

export function importPdCsv(text) {
  const table = parseCsv(text);
  const header = table[0];
  if (!header || header.every((c) => !String(c).trim())) {
    return { ok: false, error: 'That CSV has no header row.' };
  }
  const cols = [];
  const seen = new Set();
  header.forEach((name, idx) => {
    const key = columnKey(name);
    if (!key || seen.has(key)) return;
    seen.add(key);
    cols.push({ key, idx });
  });
  if (!cols.length) return { ok: false, error: 'That CSV has none of the PD event columns.' };

  const events = [];
  for (let r = 1; r < table.length; r++) {
    const src = table[r];
    if (!src.some((c) => String(c).trim())) continue;
    const fields = {};
    for (const col of cols) fields[col.key] = String(src[col.idx] ?? '').trim();
    events.push(rowEvent(fields));
  }
  return { ok: true, events };
}

export function importedCells(e, dec) {
  const f = e?.fields || {};
  const col = (key) => (has(f, key) ? f[key] : '');
  const decoding = !!(dec && e?.kind === 'msg' && e.dataHex);
  return {
    t: col('t'),
    kind: col('kind'),
    sop: e?.sopKnown ? (decoding ? dec.sop : sopName(e.sop)) : '',
    message: decoding ? dec.message : col('message'),
    summary: decoding ? dec.summary : col('summary'),
    len: decoding ? String(e.dataLen) : col('len'),
    rev: decoding ? dec.rev : col('rev'),
    msgid: decoding ? dec.msgid : col('msgid'),
    prole: decoding && e.sopKnown ? dec.prole : col('prole'),
    drole: decoding && e.sopKnown ? dec.drole : col('drole'),
    extended: decoding ? dec.extended : col('extended'),
    ndo: decoding ? dec.ndo : col('ndo'),
    sop_n: has(f, 'sop_n') ? f.sop_n : (decoding && e.sopKnown ? String(e.sop) : ''),
    dev_ms: col('dev_ms'),
    t_us: col('t_us'),
    data: e?.dataHex || col('data'),
  };
}

export function pdEventList(events) {
  const list = events || [];
  return {
    n: list.length,
    timeAt(i) { return list[i] ? list[i].tUs : Infinity; },
    get(i) { return list[i]; },
  };
}
