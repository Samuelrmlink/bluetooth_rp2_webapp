// Turns ordered PD event rows into CSV / TSV / JSON download text.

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
