// Turns ordered PD event rows into CSV / TSV / JSON download text,
// and builds normalized 16-column cell maps matching `events-columns.js`
// for both the PD window export and interleaved Graph+PD exports.

import { decodePd as defaultDecodePd, sopName as defaultSopName } from './pd-decode.js';
import { pdKindStr as defaultPdKindStr, pdEventLabel as defaultPdEventLabel } from './events.js';
import { formatTimestamp } from './log/export.js';

export function buildPdRowCells(ev, {
  index = 0,
  t0Us = 0,
  tsFormat = 'rel_s',
  wallBaseMs = 0,
  decodePd = defaultDecodePd,
  sopName = defaultSopName,
  pdKindStr = defaultPdKindStr,
  pdEventLabel = defaultPdEventLabel,
} = {}) {
  void index;
  if (!ev || typeof ev !== 'object') {
    return {
      t: '', kind: '', sop: '', message: '', summary: '', len: '',
      rev: '', msgid: '', prole: '', drole: '', extended: '', ndo: '',
      sop_n: '', dev_ms: '', t_us: '', data: '',
    };
  }

  const tUs = Number(ev.tUs);
  const hasTUs = Number.isFinite(tUs);
  const tsText = hasTUs ? formatTimestamp(tUs, t0Us, tsFormat, wallBaseMs) : '';

  if (ev.isUsb || (ev.kind === undefined && ev.connect !== undefined)) {
    const sum = ev.connect
      ? `CONNECT BUS=${ev.bus ?? 0} ADDR=${ev.addr ?? 0} MODEL=${ev.model || '-'} SERIAL=${ev.serial || '-'}`
      : 'DISCONNECT';
    return {
      t: tsText,
      kind: 'USB_EVENT',
      sop: '',
      message: ev.connect ? 'Attach' : 'Detach',
      summary: sum,
      len: '',
      rev: '',
      msgid: '',
      prole: '',
      drole: '',
      extended: '',
      ndo: '',
      sop_n: '',
      dev_ms: ev.devMs ? String(ev.devMs) : '',
      t_us: hasTUs ? String(Math.round(tUs)) : '',
      data: sum,
    };
  }

  const isMsg = ev.kind === 'msg';
  const dec = isMsg ? decodePd(ev) : null;
  const evLabel = !isMsg ? pdEventLabel(ev) : '';
  const dataHex = typeof ev.dataHex === 'string' ? ev.dataHex : '';
  const dataLen = ev.dataLen !== undefined && ev.dataLen !== null
    ? Number(ev.dataLen)
    : (dataHex ? Math.floor(dataHex.length / 2) : 0);

  const cells = {
    t: tsText,
    kind: pdKindStr(ev.kind),
    sop: dec ? dec.sop : (isMsg ? sopName(ev.sop) : ''),
    message: dec ? dec.message : evLabel,
    summary: dec ? dec.summary : '',
    len: isMsg ? String(dataLen) : '',
    rev: dec ? dec.rev : '',
    msgid: dec ? dec.msgid : '',
    prole: dec ? dec.prole : '',
    drole: dec ? dec.drole : '',
    extended: dec ? dec.extended : '',
    ndo: dec ? dec.ndo : '',
    sop_n: isMsg && ev.sop !== undefined ? String(ev.sop) : '',
    dev_ms: ev.devMs ? String(ev.devMs) : '',
    t_us: hasTUs ? String(Math.round(tUs)) : '',
    data: dataHex || evLabel,
  };

  if (ev.fields && typeof ev.fields === 'object') {
    for (const [k, v] of Object.entries(ev.fields)) {
      if (!(k in cells)) continue;
      if (k === 't' && hasTUs) continue;
      if (v !== undefined && v !== null && v !== '') {
        cells[k] = String(v);
      }
    }
  }

  return cells;
}

export function pickRows(all, visible, marks, scope) {
  if (scope !== 'marked') return { rows: all, leftOut: 0 };
  const shown = new Set(visible.map((r) => r.id));
  let leftOut = 0;
  for (const id of marks) if (!shown.has(id)) leftOut++;
  return { rows: visible.filter((r) => marks.has(r.id)), leftOut };
}

function escapeCsv(value) {
  const t = String(value ?? '');
  if (/[",\n\r]/.test(t)) return `"${t.replace(/"/g, '""')}"`;
  return t;
}

export function formatExport(rows, fields, format) {
  const cols = fields.filter((f) => f.on !== false);
  if (format === 'json') {
    const data = rows.map((r) => {
      const o = {};
      for (const c of cols) o[c.key] = r.cells[c.key] ?? '';
      return o;
    });
    return JSON.stringify(data, null, 2);
  }
  const sep = format === 'tsv' ? '\t' : ',';
  const cell = format === 'tsv'
    ? (v) => String(v ?? '').replace(/[\t\r\n]/g, ' ')
    : escapeCsv;
  const lines = [cols.map((c) => cell(c.label)).join(sep)];
  for (const r of rows) lines.push(cols.map((c) => cell(r.cells[c.key] ?? '')).join(sep));
  return `${lines.join('\n')}\n`;
}

export function exportFilename(format) {
  const ext = format === 'tsv' ? 'tsv' : format === 'json' ? 'json' : 'csv';
  return `pd-events.${ext}`;
}

export function downloadText(filename, text, type) {
  const blob = new Blob([text], { type: type || 'text/plain' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.hidden = true;
  document.body.appendChild(a);
  a.click();
  a.remove();
  URL.revokeObjectURL(url);
}
