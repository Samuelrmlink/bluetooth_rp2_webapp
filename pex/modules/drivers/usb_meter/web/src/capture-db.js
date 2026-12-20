// Reads official ChargerLAB POWER-Z SQLite captures (.db recorder & .sqlite PD/UFCS analyzer).

import { AdcRing, SampleRing, PdRing, PD_CAP } from './ring.js';
import { defaultChannels, METER_AXIS, normalizeChannel } from './protocol.js';
import { openSqlite, SqliteError } from './sqlite.js';

function micro(v) {
  return Number.isFinite(v) ? Math.round(v * 1e6) : 0;
}

function hex(bytes) {
  let s = '';
  for (const b of bytes) s += b.toString(16).padStart(2, '0');
  return s;
}

function elapsedSeconds(text) {
  const m = /^(\d+):(\d\d):(\d\d(?:\.\d+)?)$/.exec(String(text || '').trim());
  if (!m) return null;
  return Number(m[1]) * 3600 + Number(m[2]) * 60 + Number(m[3]);
}

function findRecorderTable(db) {
  const tables = db.tables();
  const names = new Set(tables.map((t) => t.name));
  for (const t of tables) {
    if (names.has(`${t.name}_param`)) return t;
  }
  return (
    tables.find((t) => {
      const cols = new Set(t.columns.map((c) => c.toLowerCase()));
      return cols.has('vbus') && cols.has('ibus') && (cols.has('unix') || cols.has('elapsedtime'));
    }) || null
  );
}

function readRecorder(db, table) {
  const rows = [...db.rows(table.name)];
  if (rows.length === 0) throw new Error(`The table "${table.name}" is empty.`);

  const colsLower = new Set(table.columns.map((c) => c.toLowerCase()));
  const hasTemp = colsLower.has('temp');
  const channels = defaultChannels({ cc: true, dpdm: true, temp: hasTemp });

  const unix = rows.map((r) => Number(r.Unix ?? r.unix));
  const usableUnix = unix.every((u) => Number.isFinite(u)) && unix[unix.length - 1] > unix[0];
  const t0 = usableUnix ? unix[0] : 0;

  const ring = hasTemp ? new SampleRing(channels, rows.length, rows.length) : new AdcRing(rows.length);
  for (let i = 0; i < rows.length; i++) {
    const r = rows[i];
    const elapsed = usableUnix ? unix[i] - t0 : (elapsedSeconds(r.ElapsedTime ?? r.elapsedtime) ?? i);
    const tUs = Math.round(elapsed * 1e6);
    const energyNwh = Number(r.ENERGY ?? r.energy) * 1e9 || 0;
    const chargeNah = Number(r.CHARGE ?? r.charge) * 1e9 || 0;
    const vals = [
      micro(Number(r.VBUS ?? r.vbus)),
      micro(Number(r.IBUS ?? r.ibus)),
      micro(Number(r.DP ?? r.dp)),
      micro(Number(r.DM ?? r.dm)),
      micro(Number(r.CC1 ?? r.cc1)),
      micro(Number(r.CC2 ?? r.cc2)),
    ];
    if (hasTemp) vals.push(Math.round((Number(r.TEMP ?? r.temp) || 0) * 1000));
    ring.pushSample(tUs, i & 0xffff, vals, energyNwh, chargeNah);
  }

  const meta = { model: 'POWER-Z', name: table.name, points: String(rows.length), totals: 'native' };
  const param = db.tables().find((t) => t.name === `${table.name}_param`);
  if (param) {
    const [p] = [...db.rows(param.name)];
    if (p) {
      if (p.name) meta.name = String(p.name);
      if (p.StartTime ?? p.starttime) meta.start = String(p.StartTime ?? p.starttime);
      const rate = p.SamplingRate ?? p.samplingrate;
      if (rate != null && Number(rate) > 0) meta.interval_ms = String(Math.round(Number(rate) * 1000));
    }
  }
  return { ring, channels: ring.channels, meta, points: rows.length, pd: null };
}

function readAnalyzer(db) {
  const tables = new Set(db.tables().map((t) => t.name.toLowerCase()));
  const chartName = tables.has('pd_chart') ? 'pd_chart' : 'ufcs_chart';
  const tableName = tables.has('pd_table') ? 'pd_table' : 'ufcs_table';

  const chartRows = tables.has(chartName) ? [...db.rows(chartName)] : [];
  const ring = new AdcRing(Math.max(1, chartRows.length));
  for (let i = 0; i < chartRows.length; i++) {
    const r = chartRows[i];
    ring.push({
      tUs: Math.round(Number(r.Time ?? r.time) * 1e6),
      seq: i & 0xffff,
      vbusUv: micro(Number(r.VBUS ?? r.vbus)),
      iUa: micro(Number(r.IBUS ?? r.ibus)),
      dpUv: micro(Number(r.DP ?? r.dp ?? 0)),
      dmUv: micro(Number(r.DM ?? r.dm ?? 0)),
      cc1Uv: micro(Number(r.CC1 ?? r.cc1 ?? 0)),
      cc2Uv: micro(Number(r.CC2 ?? r.cc2 ?? 0)),
      energyNwh: 0,
    });
  }

  const msgRows = tables.has(tableName) ? [...db.rows(tableName)] : [];
  const pd = new PdRing(Math.min(PD_CAP, Math.max(1, msgRows.length)));
  for (const r of msgRows) {
    const raw = r.Raw ?? r.raw;
    const bytes = raw instanceof Uint8Array ? raw : new Uint8Array(0);
    pd.push({
      tUs: Math.round(Number(r.Time ?? r.time) * 1e6),
      devMs: 0,
      kind: 'msg',
      sop: 0,
      dataLen: bytes.length,
      dataHex: hex(bytes),
    });
  }

  if (chartRows.length === 0 && msgRows.length === 0) {
    throw new Error('That analyzer file holds no samples and no PD messages.');
  }

  return {
    ring,
    channels: ring.channels,
    meta: {
      model: 'POWER-Z',
      name: tableName === 'ufcs_table' ? 'UFCS analyzer session' : 'PD analyzer session',
      points: String(chartRows.length),
      source: 'analyzer',
    },
    points: chartRows.length,
    pd: msgRows.length ? pd : null,
  };
}

export function parseCaptureDb(bytes) {
  let db;
  try {
    db = openSqlite(bytes);
  } catch (e) {
    throw e instanceof SqliteError ? new Error(`That SQLite file could not be read: ${e.message}.`) : e;
  }

  try {
    const names = new Set(db.tables().map((t) => t.name.toLowerCase()));
    if (names.has('pd_table') || names.has('ufcs_table')) return readAnalyzer(db);

    const table = findRecorderTable(db);
    if (!table) {
      const listed = db.tables().map((t) => t.name).join(', ') || 'none';
      throw new Error(`That database has no recording table recognised (found: ${listed}).`);
    }
    return readRecorder(db, table);
  } catch (e) {
    throw e instanceof SqliteError ? new Error(`That SQLite file could not be read: ${e.message}.`) : e;
  }
}
