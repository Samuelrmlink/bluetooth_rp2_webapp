// Unified USB Meter ABI normalization, binary base64 batch decoding,
// and transport-aware subscription rate policies.
// Mirrors pex/modules/drivers/usb_meter/meter_abi.h.

export const METER_ABI_VERSION = 1;
export const METER_MAX_CHANNELS = 8;

export const TIER_BITS = Object.freeze({
  raw:    0x01,
  t100ms: 0x02,
  t1s:    0x04,
  t10s:   0x08,
  t1m:    0x10,
});

export const TIER_DEFAULT_BUCKET_US = Object.freeze({
  raw:    0,
  t100ms: 100_000,
  t1s:    1_000_000,
  t10s:   10_000_000,
  t1m:    60_000_000,
});

export const METER_AXIS = Object.freeze({
  VOLT: 0,
  CURR: 1,
  POWER: 2,
  TEMP: 3,
  OTHER: 4,
  ENERGY: 5,
});

export const AXIS_META = Object.freeze({
  [METER_AXIS.VOLT]:   { key: 'volt',   title: 'Voltage',     unit: 'V',  lockLabel: 'Lock V' },
  [METER_AXIS.CURR]:   { key: 'curr',   title: 'Current',     unit: 'A',  lockLabel: 'Lock A' },
  [METER_AXIS.POWER]:  { key: 'power',  title: 'Power',       unit: 'W',  lockLabel: 'Lock W' },
  [METER_AXIS.ENERGY]: { key: 'energy', title: 'Energy',      unit: 'Wh', lockLabel: 'Lock Wh' },
  [METER_AXIS.TEMP]:   { key: 'temp',   title: 'Temperature', unit: '°C', lockLabel: 'Lock °C' },
  [METER_AXIS.OTHER]:  { key: 'other',  title: 'Auxiliary',   unit: '',   lockLabel: 'Lock Aux' },
});

export const METER_CAP = Object.freeze({
  PD:       1 << 0,
  CC:       1 << 1,
  DPDM:     1 << 2,
  TEMP:     1 << 3,
  OFFLINE:  1 << 4,
  OFFDEL:   1 << 5,
  RECORD:   1 << 6,
  RECCFG:   1 << 7,
  SPEED:    1 << 8,
  COUNTERS: 1 << 9,
  REGS:     1 << 10,
  PDTEST:   1 << 11,
  QCTEST:   1 << 12,
  DFU:      1 << 13,
  REBOOT:   1 << 14,
});

export const METER_PD_EV = Object.freeze({
  MSG:        0,
  ATTACH:     1,
  DETACH:     2,
  HARD_RESET: 3,
  CABLE_RST:  4,
  ERROR:      5,
  USB_NOTE:   6,
});

const CAP_NAMES = [
  ['pd', METER_CAP.PD],
  ['cc', METER_CAP.CC],
  ['dpdm', METER_CAP.DPDM],
  ['temp', METER_CAP.TEMP],
  ['offline', METER_CAP.OFFLINE],
  ['offdel', METER_CAP.OFFDEL],
  ['record', METER_CAP.RECORD],
  ['reccfg', METER_CAP.RECCFG],
  ['speed', METER_CAP.SPEED],
  ['counters', METER_CAP.COUNTERS],
  ['regs', METER_CAP.REGS],
  ['pdtest', METER_CAP.PDTEST],
  ['qctest', METER_CAP.QCTEST],
  ['dfu', METER_CAP.DFU],
  ['reboot', METER_CAP.REBOOT],
];

const DEFAULT_COLORS = [
  '#f26647', '#40cce8', '#f2cc38', '#e07ae6',
  '#59d97a', '#8c94fa', '#fb923c', '#38bdf8',
];

export function normalizeCaps(raw) {
  const out = {};
  if (typeof raw === 'number' && Number.isFinite(raw)) {
    const mask = raw >>> 0;
    for (const [k, bit] of CAP_NAMES) out[k] = (mask & bit) !== 0;
    return out;
  }
  if (Array.isArray(raw)) {
    const set = new Set(raw.map((s) => String(s).toLowerCase()));
    for (const [k] of CAP_NAMES) out[k] = set.has(k);
    return out;
  }
  const obj = raw && typeof raw === 'object' ? raw : {};
  for (const [k] of CAP_NAMES) out[k] = !!obj[k];
  return out;
}

export function capsToMask(caps) {
  let mask = 0;
  for (const [k, bit] of CAP_NAMES) {
    if (caps?.[k]) mask |= bit;
  }
  return mask >>> 0;
}

export function colorRgbToHex(rgb, fallback = '#40cce8') {
  if (typeof rgb === 'string' && rgb.trim()) {
    const s = rgb.trim();
    if (s.startsWith('#') || s.startsWith('rgb')) return s;
    const n = parseInt(s.replace(/^0x/i, ''), 16);
    if (Number.isFinite(n)) return `#${(n & 0xffffff).toString(16).padStart(6, '0')}`;
  }
  if (typeof rgb === 'number' && Number.isFinite(rgb) && rgb > 0) {
    return `#${(rgb & 0xffffff).toString(16).padStart(6, '0')}`;
  }
  return fallback;
}

export function defaultChannels(caps = {}) {
  const chs = [
    { id: 'vbus', label: 'VBUS', unit: 'V', axis: METER_AXIS.VOLT, decimals: 4, scale_num: 1, scale_den: 1_000_000, color_rgb: 0xf26647, default_on: 1 },
    { id: 'ibus', label: 'IBUS', unit: 'A', axis: METER_AXIS.CURR, decimals: 4, scale_num: 1, scale_den: 1_000_000, color_rgb: 0x40cce8, default_on: 1 },
  ];
  if (caps.dpdm !== false) {
    chs.push(
      { id: 'dp', label: 'D+', unit: 'V', axis: METER_AXIS.VOLT, decimals: 3, scale_num: 1, scale_den: 1_000_000, color_rgb: 0xf2cc38, default_on: 0 },
      { id: 'dm', label: 'D-', unit: 'V', axis: METER_AXIS.VOLT, decimals: 3, scale_num: 1, scale_den: 1_000_000, color_rgb: 0xe07ae6, default_on: 0 },
    );
  }
  if (caps.cc !== false) {
    chs.push(
      { id: 'cc1', label: 'CC1', unit: 'V', axis: METER_AXIS.VOLT, decimals: 3, scale_num: 1, scale_den: 1_000_000, color_rgb: 0x59d97a, default_on: 1 },
      { id: 'cc2', label: 'CC2', unit: 'V', axis: METER_AXIS.VOLT, decimals: 3, scale_num: 1, scale_den: 1_000_000, color_rgb: 0x8c94fa, default_on: 1 },
    );
  }
  if (caps.temp) {
    chs.push(
      { id: 'temp', label: 'Temp', unit: '°C', axis: METER_AXIS.TEMP, decimals: 1, scale_num: 1, scale_den: 1000, color_rgb: 0xfb923c, default_on: 0 },
    );
  }
  return chs.map(normalizeChannel);
}

export function normalizeChannel(raw, index = 0) {
  const c = raw || {};
  const scaleNum = Number(c.scale_num ?? c.scaleNum ?? 1) || 1;
  const scaleDen = Number(c.scale_den ?? c.scaleDen ?? 1_000_000) || 1_000_000;
  const axisRaw = c.axis;
  let axis = METER_AXIS.OTHER;
  if (typeof axisRaw === 'number' && axisRaw >= 0 && axisRaw <= 5) {
    axis = axisRaw;
  } else if (typeof axisRaw === 'string') {
    const k = axisRaw.toLowerCase();
    if (k.startsWith('v')) axis = METER_AXIS.VOLT;
    else if (k.startsWith('c') || k === 'i') axis = METER_AXIS.CURR;
    else if (k.startsWith('p') || k === 'w') axis = METER_AXIS.POWER;
    else if (k.startsWith('e') || k === 'wh') axis = METER_AXIS.ENERGY;
    else if (k.startsWith('t')) axis = METER_AXIS.TEMP;
  }
  const decimals = Number.isFinite(Number(c.decimals)) ? Math.max(0, Math.min(6, Number(c.decimals))) : 3;
  const id = String(c.id || `ch${index}`).trim();
  const label = String(c.label || id.toUpperCase()).trim();
  const unit = String(c.unit ?? AXIS_META[axis]?.unit ?? '').trim();
  const color = colorRgbToHex(c.color_rgb ?? c.color, DEFAULT_COLORS[index % DEFAULT_COLORS.length]);
  const defaultOn = c.default_on !== undefined ? !!c.default_on : (c.defaultOn !== undefined ? !!c.defaultOn : index < 2);
  return {
    index,
    id,
    label,
    unit,
    axis,
    decimals,
    scaleNum,
    scaleDen,
    scale: scaleNum / scaleDen,
    color,
    defaultOn,
  };
}

export function normalizeMeter(raw) {
  const m = raw || {};
  const caps = normalizeCaps(m.caps);
  const devId = Number(m.dev_id ?? m.devId ?? m.id ?? 0);
  const channels = Array.isArray(m.channels) && m.channels.length
    ? m.channels.slice(0, METER_MAX_CHANNELS).map((c, i) => normalizeChannel(c, i))
    : defaultChannels(caps);
  const rates = Array.isArray(m.rates) && m.rates.length
    ? m.rates.map(Number).filter((r) => Number.isFinite(r) && r > 0)
    : [2, 10, 50, 1000];
  const vMaxMv = Number(m.v_max_mv ?? m.vMaxMv ?? 0);
  const iMaxMa = Number(m.i_max_ma ?? m.iMaxMa ?? 0);
  const pMaxMw = Number(m.p_max_mw ?? m.pMaxMw ?? 0);
  const vMax = vMaxMv > 0 ? vMaxMv / 1000 : (Number(m.vMax) || 50);
  const iMax = iMaxMa > 0 ? iMaxMa / 1000 : (Number(m.iMax) || 6);
  const pMax = pMaxMw > 0 ? pMaxMw / 1000 : (Number(m.pMax) || vMax * iMax);
  const rawTiersMask = Number(m.tiers_mask ?? m.tiersMask ?? m.log_tiers_mask ?? m.logTiersMask ?? 0);
  const tiersMask = (Number.isFinite(rawTiersMask) && rawTiersMask > 0) ? (rawTiersMask & 0x1f) : TIER_BITS.raw;
  return {
    devId,
    usbHandle: Number(m.usb_handle ?? m.usbHandle ?? 0),
    vid: Number(m.vid ?? 0),
    pid: Number(m.pid ?? 0),
    hubAddr: Number(m.hub_addr ?? m.hubAddr ?? 0),
    hubPort: Number(m.hub_port ?? m.hubPort ?? 0),
    isBootloader: !!(m.is_bootloader ?? m.isBootloader ?? (m.mode === 'boot')),
    groups: Number(m.groups ?? 0),
    driverName: String(m.driver_name ?? m.driverName ?? m.driver ?? ''),
    model: String(m.model || 'USB Meter'),
    serial: String(m.serial || ''),
    fwVer: String(m.fw_ver ?? m.fwVer ?? ''),
    hwVer: String(m.hw_ver ?? m.hwVer ?? ''),
    caps,
    capsMask: typeof m.caps === 'number' ? (m.caps >>> 0) : capsToMask(caps),
    vMax,
    iMax,
    pMax,
    rates,
    channels,
    streaming: !!(m.streaming ?? m.active ?? false),
    sps: Number(m.sps ?? m.rate ?? rates[1] ?? rates[0] ?? 10),
    pdOn: !!(m.pd_on ?? m.pdOn ?? caps.pd),
    energyNwh: Number(m.energy_nwh ?? m.energyNwh ?? 0) || 0,
    chargeNah: Number(m.charge_nah ?? m.chargeNah ?? 0) || 0,
    liveDrops: Number(m.live_drops ?? m.liveDrops ?? 0) || 0,
    recState: String(m.rec_state ?? m.recState ?? ''),
    logSessionId: String(m.log_session_id ?? m.logSessionId ?? ''),
    logSamples: Number(m.log_samples ?? m.logSamples ?? 0) || 0,
    logBytes: Number(m.log_bytes ?? m.logBytes ?? 0) || 0,
    logTStartUs: Number(m.log_t_start_us ?? m.logTStartUs ?? 0) || 0,
    logTEndUs: Number(m.log_t_end_us ?? m.logTEndUs ?? 0) || 0,
    tiersMask,
    online: m.online !== false,
  };
}

// --- Transport-aware subscription policy ------------------------------------

export function detectTransport(app) {
  if (!app) return 'ws';
  const raw = String(app.ws?.transport || '').toLowerCase();
  if (raw === 'ble') return 'ble';
  if (raw === 'serial') return 'serial';
  if (app.peerName || app.ws?._node) return 'peer_fwd';
  if (raw === 'peer_fwd' || raw === 'peer') return 'peer_fwd';
  return 'ws';
}

export const TRANSPORT_LIMITS = Object.freeze({
  ws:       { maxSps: 1000, defaultSps: 1000, pushHz: 15, batchMax: 68, fetchOnZoom: false, maxFrame: 3000, targetPts: 260, maxPages: 4, debounceMs: 150, queryDelayMs: 0,   tierBias: 1.5, previewPts: 144, detailPts: 260 },
  peer_fwd: { maxSps: 100,  defaultSps: 50,   pushHz: 10, batchMax: 32, fetchOnZoom: true,  maxFrame: 2048, targetPts: 200, maxPages: 3, debounceMs: 200, queryDelayMs: 25,  tierBias: 2.0, previewPts: 90,  detailPts: 200 },
  serial:   { maxSps: 50,   defaultSps: 20,   pushHz: 10, batchMax: 16, fetchOnZoom: true,  maxFrame: 1200, targetPts: 140, maxPages: 3, debounceMs: 220, queryDelayMs: 40,  tierBias: 2.5, previewPts: 72,  detailPts: 140 },
  ble:      { maxSps: 5,    defaultSps: 5,    pushHz: 2,  batchMax: 8,  fetchOnZoom: true,  maxFrame: 1200, targetPts: 100, maxPages: 2, debounceMs: 250, queryDelayMs: 120, tierBias: 3.5, previewPts: 54,  detailPts: 100 },
});

export function transportSubscribePolicy(transport, requestedSps = 0) {
  const key = transport in TRANSPORT_LIMITS ? transport : 'ws';
  const lim = TRANSPORT_LIMITS[key];
  const req = Number(requestedSps) > 0 ? Number(requestedSps) : lim.defaultSps;
  const maxSps = Math.max(1, Math.min(lim.maxSps, Math.round(req)));
  return {
    transport: key,
    maxSps,
    pushHz: lim.pushHz,
    batchMax: lim.batchMax,
    fetchOnZoom: lim.fetchOnZoom,
    maxFrame: lim.maxFrame,
    targetPts: lim.targetPts,
    maxPages: lim.maxPages,
    debounceMs: lim.debounceMs,
    queryDelayMs: lim.queryDelayMs,
    tierBias: lim.tierBias,
    previewPts: lim.previewPts,
    detailPts: lim.detailPts,
    throttled: Number(requestedSps) > lim.maxSps,
  };
}

// --- Base64 & binary sample batch decoding ----------------------------------

export function decodeBase64Bytes(b64) {
  const s = String(b64 || '').replace(/\s+/g, '');
  if (!s) return new Uint8Array(0);
  if (typeof Buffer !== 'undefined' && typeof atob !== 'function') {
    const buf = Buffer.from(s, 'base64');
    return new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
  }
  const bin = atob(s);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

export function encodeBase64Bytes(bytes) {
  const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  if (typeof Buffer !== 'undefined' && typeof btoa !== 'function') {
    return Buffer.from(b.buffer, b.byteOffset, b.byteLength).toString('base64');
  }
  let bin = '';
  for (let i = 0; i < b.length; i++) bin += String.fromCharCode(b[i]);
  return btoa(bin);
}

// Decodes a live `usb_meter.samples` or backlog `usb_meter.log_query` payload
// into an array of normalized `{ tUs, seq, values: Int32Array, energyNwh?, chargeNah? }`.
export function decodeSampleBatch(msg, channels) {
  if (!msg || typeof msg !== 'object') return [];
  const nCh = Math.max(1, Number(msg.n_ch ?? msg.nCh ?? channels?.length ?? 2));
  const out = [];

  const b64 = msg.b64 ?? msg.data_b64 ?? msg.samples_b64;
  if (typeof b64 === 'string' && b64.length > 0) {
    const bytes = decodeBase64Bytes(b64);
    const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const baseEnergy = Number(msg.energy_nwh ?? msg.energyNwh ?? 0) || 0;
    const baseCharge = Number(msg.charge_nah ?? msg.chargeNah ?? 0) || 0;

    if (Number(msg.fmt) === 2) {
      // v2 compact delta record: uint16 dt_us (2) + int32 values[nCh] (4*nCh)
      const minStride = 2 + nCh * 4;
      const stride = Number(msg.stride) >= minStride ? Number(msg.stride) : minStride;
      const count = Math.floor(bytes.length / stride);
      let tUs = Number(msg.t0_us ?? msg.t0Us ?? 0) || 0;
      const seq0 = Number(msg.seq0 ?? 0) >>> 0;
      for (let i = 0; i < count; i++) {
        const off = i * stride;
        const dtUs = dv.getUint16(off, true);
        tUs += dtUs;
        const seq = (seq0 + i) >>> 0;
        const values = new Int32Array(nCh);
        for (let c = 0; c < nCh; c++) {
          values[c] = dv.getInt32(off + 2 + c * 4, true);
        }
        out.push({ tUs, seq, values, energyNwh: baseEnergy, chargeNah: baseCharge });
      }
      return out;
    }

    // v1 legacy packed record: uint64 ts_us (8) + uint32 seq (4) + int32 values[nCh] (4*nCh)
    const minStride = 12 + nCh * 4;
    const stride = Number(msg.stride) >= minStride ? Number(msg.stride) : minStride;
    const count = Math.floor(bytes.length / stride);
    for (let i = 0; i < count; i++) {
      const off = i * stride;
      const lo = dv.getUint32(off, true);
      const hi = dv.getUint32(off + 4, true);
      const tUs = lo + hi * 4294967296;
      const seq = dv.getUint32(off + 8, true);
      const values = new Int32Array(nCh);
      for (let c = 0; c < nCh; c++) {
        values[c] = dv.getInt32(off + 12 + c * 4, true);
      }
      out.push({ tUs, seq, values, energyNwh: baseEnergy, chargeNah: baseCharge });
    }
    return out;
  }

  const rows = msg.samples ?? msg.rows;
  if (Array.isArray(rows)) {
    for (let i = 0; i < rows.length; i++) {
      const r = rows[i];
      if (Array.isArray(r)) {
        const tUs = Number(r[0]) || 0;
        const values = new Int32Array(nCh);
        for (let c = 0; c < nCh; c++) values[c] = Number(r[c + 1]) | 0;
        out.push({ tUs, seq: i, values, energyNwh: 0, chargeNah: 0 });
      } else if (r && typeof r === 'object') {
        const tUs = Number(r.ts_us ?? r.t_us ?? r.tUs ?? 0) || 0;
        const seq = Number(r.seq ?? i) >>> 0;
        const values = new Int32Array(nCh);
        if (Array.isArray(r.values)) {
          for (let c = 0; c < nCh; c++) values[c] = Number(r.values[c]) | 0;
        } else if (Array.isArray(channels)) {
          for (let c = 0; c < nCh; c++) {
            const id = channels[c]?.id;
            if (id && r[id] !== undefined) {
              values[c] = Math.round(Number(r[id]) / (channels[c].scale || 1e-6));
            }
          }
        }
        const energyNwh = Number(r.energy_nwh ?? r.energyNwh ?? msg.energy_nwh ?? 0) || 0;
        const chargeNah = Number(r.charge_nah ?? r.chargeNah ?? msg.charge_nah ?? 0) || 0;
        out.push({ tUs, seq, values, energyNwh, chargeNah });
      }
    }
  }
  return out;
}

// Encodes samples into the exact binary base64 batch format used by usb_meter.
export function encodeSampleBatch(samples, nCh) {
  const stride = 12 + nCh * 4;
  const bytes = new Uint8Array(samples.length * stride);
  const dv = new DataView(bytes.buffer);
  for (let i = 0; i < samples.length; i++) {
    const s = samples[i];
    const off = i * stride;
    const tUs = Math.max(0, Math.floor(s.tUs));
    const lo = tUs >>> 0;
    const hi = Math.floor(tUs / 4294967296) >>> 0;
    dv.setUint32(off, lo, true);
    dv.setUint32(off + 4, hi, true);
    dv.setUint32(off + 8, (s.seq ?? i) >>> 0, true);
    for (let c = 0; c < nCh; c++) {
      dv.setInt32(off + 12 + c * 4, (s.values?.[c] ?? 0) | 0, true);
    }
  }
  return encodeBase64Bytes(bytes);
}

// Encodes samples into the compact v2 delta batch format (`fmt: 2`).
export function encodeSampleBatchV2(samples, nCh) {
  const stride = 2 + nCh * 4;
  const bytes = new Uint8Array(samples.length * stride);
  const dv = new DataView(bytes.buffer);
  const t0Us = samples.length ? Math.max(0, Math.floor(samples[0].tUs)) : 0;
  const seq0 = samples.length ? ((samples[0].seq ?? 0) >>> 0) : 0;
  let prevT = t0Us;
  for (let i = 0; i < samples.length; i++) {
    const s = samples[i];
    const off = i * stride;
    const t = Math.max(prevT, Math.floor(s.tUs));
    const dt = i === 0 ? 0 : Math.min(0xffff, Math.max(0, t - prevT));
    dv.setUint16(off, dt, true);
    prevT += dt;
    for (let c = 0; c < nCh; c++) {
      dv.setInt32(off + 2 + c * 4, (s.values?.[c] ?? 0) | 0, true);
    }
  }
  return { fmt: 2, t0_us: t0Us, seq0, n_ch: nCh, stride, b64: encodeBase64Bytes(bytes) };
}

// Decodes a `fmt: 4` multi-rate rollup batch response from `usb_meter.log_query`.
// Record layout (little-endian, stride = 3 + 2*n_sel + 4*minmax_ch):
//   [0]                 uint8  d_idx     (0 for record 0; curIdx += d_idx; ts_us = t0_us + curIdx * bucket_us)
//   [1..2]              uint16 count
//   [3..3+2*n_sel-1]    uint16 mean_q[n_sel]  -> raw = q_base[i] + mean_q[i] * q_step[i]
//   [..+4*minmax_ch-1]  uint16 min_q, max_q for c = 0..minmax_ch-1
export function decodeRollupBatch(res, channels) {
  if (!res || typeof res !== 'object' || res.cancelled || Number(res.fmt) !== 4) return null;

  const tier = String(res.tier || 't1s');
  const bucketUs = Number(res.bucket_us ?? res.bucketUs ?? TIER_DEFAULT_BUCKET_US[tier] ?? 1_000_000) || 1_000_000;
  const t0Us = Number(res.t0_us ?? res.t0Us ?? 0) || 0;
  const firstIdx = Number(res.first_idx ?? res.firstIdx ?? 0) || 0;
  const chMaskRaw = Number(res.ch_mask ?? res.chMask ?? 0) >>> 0;

  // Map each packed index i in 0..nSel-1 to its physical channel index via set bits of ch_mask.
  const selChannels = [];
  if (chMaskRaw > 0) {
    for (let c = 0; c < METER_MAX_CHANNELS; c++) {
      if (chMaskRaw & (1 << c)) selChannels.push(c);
    }
  }
  const nSel = selChannels.length > 0
    ? selChannels.length
    : Math.max(1, Number(res.n_ch ?? res.nCh ?? channels?.length ?? 2));
  if (selChannels.length === 0) {
    for (let c = 0; c < nSel; c++) selChannels.push(c);
  }
  const chMask = chMaskRaw > 0 ? chMaskRaw : ((1 << nSel) - 1);
  const minmaxCh = Math.max(0, Math.min(nSel, Number(res.minmax_ch ?? res.minmaxCh ?? (nSel >= 2 ? 2 : nSel))));

  const maxSelCh = selChannels.reduce((m, c) => (c > m ? c : m), 0);
  const nCh = Math.max(channels?.length || 0, maxSelCh + 1, nSel);

  const qBase = Array.isArray(res.q_base) ? res.q_base : [];
  const qStep = Array.isArray(res.q_step) ? res.q_step : [];

  const minStride = 3 + 2 * nSel + 4 * minmaxCh;
  const b64 = res.b64 ?? res.data_b64 ?? '';
  const bytes = (typeof b64 === 'string' && b64.length > 0) ? decodeBase64Bytes(b64) : new Uint8Array(0);
  const rawStride = Number(res.stride);
  const stride = (Number.isFinite(rawStride) && rawStride >= minStride && rawStride <= 64
    && (bytes.length === 0 || (bytes.length % rawStride === 0 && (res.n === undefined || Math.floor(bytes.length / rawStride) >= Number(res.n)))))
    ? rawStride
    : minStride;
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const avail = stride > 0 ? Math.floor(bytes.length / stride) : 0;
  const n = (res.n !== undefined && Number.isFinite(Number(res.n)) && Number(res.n) >= 0)
    ? Math.min(Number(res.n) | 0, avail)
    : avail;

  const t = new Float64Array(n);
  const count = new Uint16Array(n);
  const mean = new Array(nCh).fill(null);
  const min = new Array(nCh).fill(null);
  const max = new Array(nCh).fill(null);

  for (let i = 0; i < nSel; i++) {
    const ch = selChannels[i];
    mean[ch] = new Float32Array(n);
    if (i < minmaxCh) {
      min[ch] = new Float32Array(n);
      max[ch] = new Float32Array(n);
    }
  }

  let curIdx = firstIdx;
  const minmaxBaseOff = 3 + 2 * nSel;
  for (let r = 0; r < n; r++) {
    const off = r * stride;
    const dIdx = dv.getUint8(off);
    if (r > 0) curIdx += dIdx;
    t[r] = t0Us + curIdx * bucketUs;
    count[r] = dv.getUint16(off + 1, true);

    for (let i = 0; i < nSel; i++) {
      const ch = selChannels[i];
      const base = Number(qBase[i] ?? 0);
      const step = Number(qStep[i] ?? 0);
      const scale = channels?.[ch]?.scale ?? 1e-6;
      const meanQ = dv.getUint16(off + 3 + i * 2, true);
      mean[ch][r] = (base + meanQ * step) * scale;
    }

    for (let c = 0; c < minmaxCh; c++) {
      const ch = selChannels[c];
      const base = Number(qBase[c] ?? 0);
      const step = Number(qStep[c] ?? 0);
      const scale = channels?.[ch]?.scale ?? 1e-6;
      const mmOff = off + minmaxBaseOff + c * 4;
      const minQ = dv.getUint16(mmOff, true);
      const maxQ = dv.getUint16(mmOff + 2, true);
      min[ch][r] = (base + minQ * step) * scale;
      max[ch][r] = (base + maxQ * step) * scale;
    }
  }

  const rawFold = Number(res.fold_stride ?? res.foldStride ?? 0);
  let foldStride = (Number.isFinite(rawFold) && rawFold >= 1) ? Math.round(rawFold) : 1;
  if (foldStride === 1 && n >= 2 && bucketUs > 0) {
    // Infer time-folding stride for legacy replies that omitted fold_stride
    let minStep = Infinity;
    for (let r = 1; r < n && r <= 8; r++) {
      const d = t[r] - t[r - 1];
      if (d > 0 && d < minStep) minStep = d;
    }
    if (Number.isFinite(minStep) && minStep >= bucketUs * 1.5) {
      foldStride = Math.max(1, Math.round(minStep / bucketUs));
    }
  }
  const effectiveBucketUs = bucketUs * foldStride;

  const tStartUs = Number(res.t_start_us ?? res.tStartUs ?? 0) || (n ? t[0] : 0);
  const dataEndUs = n ? (t[n - 1] + effectiveBucketUs) : tStartUs;
  const tEndUs = Math.max(Number(res.t_end_us ?? res.tEndUs ?? 0) || 0, dataEndUs);

  return {
    tier,
    bucketUs,
    foldStride,
    effectiveBucketUs,
    t0Us,
    tStartUs,
    tEndUs,
    firstIdx,
    n,
    nCh,
    nSel,
    chMask,
    minmaxCh,
    t,
    count,
    mean,
    min,
    max,
    scaled: true,
  };
}

// Encodes rollup records into the exact `fmt: 4` binary wire format (for tests & tooling).
// Each record: { idx, count, mean: number[] (raw int32 per selected ch), min?: number[], max?: number[] }
export function encodeRollupBatch({
  tier = 't1s',
  bucketUs = TIER_DEFAULT_BUCKET_US[tier] || 1_000_000,
  t0Us = 0,
  chMask = 0x03,
  records = [],
  source = 'sd',
  serial = '',
  sessionId = '',
  tStartUs = 0,
  tEndUs = 0,
  total = records.length,
  cursorNext = 0,
  done = true,
} = {}) {
  const selChannels = [];
  for (let c = 0; c < METER_MAX_CHANNELS; c++) {
    if (chMask & (1 << c)) selChannels.push(c);
  }
  const nSel = Math.max(1, selChannels.length);
  const minmaxCh = nSel >= 2 ? 2 : nSel;
  const stride = 3 + 2 * nSel + 4 * minmaxCh;
  const n = records.length;

  const qBase = new Array(nSel).fill(0);
  const qStep = new Array(nSel).fill(1);
  for (let i = 0; i < nSel; i++) {
    let lo = Infinity;
    let hi = -Infinity;
    for (let r = 0; r < n; r++) {
      const rec = records[r];
      const mv = Number(rec.mean?.[i] ?? 0);
      if (mv < lo) lo = mv;
      if (mv > hi) hi = mv;
      if (i < minmaxCh) {
        const mn = Number(rec.min?.[i] ?? mv);
        const mx = Number(rec.max?.[i] ?? mv);
        if (mn < lo) lo = mn;
        if (mx > hi) hi = mx;
      }
    }
    if (!Number.isFinite(lo)) { lo = 0; hi = 0; }
    qBase[i] = Math.trunc(lo);
    const span = Math.max(0, hi - lo);
    qStep[i] = span === 0 ? 0 : Math.max(1, Math.ceil(span / 65535));
  }

  const firstIdx = n > 0 ? (records[0].idx | 0) : 0;
  const bytes = new Uint8Array(n * stride);
  const dv = new DataView(bytes.buffer);
  let prevIdx = firstIdx;
  const minmaxBaseOff = 3 + 2 * nSel;

  const quant = (val, base, step) => {
    if (step <= 0) return 0;
    return Math.max(0, Math.min(65535, Math.round((val - base) / step)));
  };

  for (let r = 0; r < n; r++) {
    const rec = records[r];
    const off = r * stride;
    const curIdx = rec.idx | 0;
    const dIdx = r === 0 ? 0 : Math.max(0, Math.min(255, curIdx - prevIdx));
    prevIdx = r === 0 ? firstIdx : prevIdx + dIdx;
    dv.setUint8(off, dIdx);
    dv.setUint16(off + 1, Math.max(0, Math.min(65535, rec.count ?? 1)), true);
    for (let i = 0; i < nSel; i++) {
      const mv = Number(rec.mean?.[i] ?? 0);
      dv.setUint16(off + 3 + i * 2, quant(mv, qBase[i], qStep[i]), true);
    }
    for (let c = 0; c < minmaxCh; c++) {
      const mv = Number(rec.mean?.[c] ?? 0);
      const mn = Number(rec.min?.[c] ?? mv);
      const mx = Number(rec.max?.[c] ?? mv);
      const mmOff = off + minmaxBaseOff + c * 4;
      dv.setUint16(mmOff, quant(mn, qBase[c], qStep[c]), true);
      dv.setUint16(mmOff + 2, quant(mx, qBase[c], qStep[c]), true);
    }
  }

  return {
    source,
    serial,
    session_id: sessionId,
    tier,
    bucket_us: bucketUs,
    fmt: 4,
    n_ch: nSel,
    ch_mask: chMask,
    minmax_ch: minmaxCh,
    t0_us: t0Us,
    first_idx: firstIdx,
    t_start_us: tStartUs || (n ? t0Us + firstIdx * bucketUs : 0),
    t_end_us: tEndUs || (n ? t0Us + (records[n - 1].idx + 1) * bucketUs : 0),
    n,
    total,
    stride,
    cursor_next: cursorNext,
    done,
    q_base: qBase,
    q_step: qStep,
    b64: encodeBase64Bytes(bytes),
  };
}

const PD_KIND_FROM_NUM = [
  'msg',         // 0: METER_PD_EV_MSG
  'connect',     // 1: METER_PD_EV_ATTACH
  'disconnect',  // 2: METER_PD_EV_DETACH
  'hard_reset',  // 3: METER_PD_EV_HARD_RESET
  'cable_reset', // 4: METER_PD_EV_CABLE_RST
  'error',       // 5: METER_PD_EV_ERROR
  'usb',         // 6: METER_PD_EV_USB_NOTE
];

export function decodePdEvent(raw) {
  if (!raw || typeof raw !== 'object') return null;
  let kind = 'msg';
  if (typeof raw.kind === 'number') {
    kind = PD_KIND_FROM_NUM[raw.kind] || 'event';
  } else if (typeof raw.kind === 'string') {
    const k = raw.kind.toLowerCase();
    if (k === 'attach' || k === 'connect') kind = 'connect';
    else if (k === 'detach' || k === 'disconnect') kind = 'disconnect';
    else if (k === 'hard_reset') kind = 'hard_reset';
    else if (k === 'cable_reset' || k === 'cable_rst') kind = 'cable_reset';
    else if (k === 'error') kind = 'error';
    else if (k === 'usb' || k === 'usb_note') kind = 'usb';
    else kind = k;
  }
  let dataHex = '';
  if (typeof raw.data_hex === 'string') dataHex = raw.data_hex.trim().toLowerCase();
  else if (typeof raw.dataHex === 'string') dataHex = raw.dataHex.trim().toLowerCase();
  else if (typeof raw.hex === 'string') dataHex = raw.hex.trim().toLowerCase();
  else if (typeof raw.data_b64 === 'string') {
    const b = decodeBase64Bytes(raw.data_b64);
    for (let i = 0; i < b.length; i++) dataHex += b[i].toString(16).padStart(2, '0');
  } else if (typeof raw.data === 'string') {
    dataHex = raw.data.trim().toLowerCase();
  }
  const ccPin = Number(raw.cc_pin ?? raw.ccPin ?? raw.cc ?? 0) & 0x3;
  const ev = raw.ev !== undefined ? Number(raw.ev) & 0xff : (ccPin << 4);
  const dataLen = Number(raw.data_len ?? raw.dataLen ?? (dataHex ? Math.floor(dataHex.length / 2) : 0)) || 0;
  return {
    tUs: Number(raw.ts_us ?? raw.t_us ?? raw.tUs ?? 0) || 0,
    devMs: Number(raw.meter_ms ?? raw.dev_ms ?? raw.devMs ?? 0) || 0,
    kind,
    sop: Number(raw.sop ?? 0) & 0xff,
    ccPin,
    tx: raw.tx ? 1 : 0,
    ev,
    dataLen,
    dataHex,
  };
}
