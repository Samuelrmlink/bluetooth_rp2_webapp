// USB-PD decode for one PD_MSG packet (ported from km003c_rp2_webapp/web/js/pd-decode.js).

const CONTROL = {
  1: 'GoodCRC', 2: 'GotoMin', 3: 'Accept', 4: 'Reject', 5: 'Ping', 6: 'PS_RDY',
  7: 'Get_Source_Cap', 8: 'Get_Sink_Cap', 9: 'DR_Swap', 10: 'PR_Swap', 11: 'VCONN_Swap',
  12: 'Wait', 13: 'Soft_Reset', 14: 'Data_Reset', 15: 'Data_Reset_Complete',
  16: 'Not_Supported', 17: 'Get_Source_Cap_Extended', 18: 'Get_Status', 19: 'FR_Swap',
  20: 'Get_PPS_Status', 21: 'Get_Country_Codes', 22: 'Get_Sink_Cap_Extended',
  23: 'Get_Source_Info', 24: 'Get_Revision',
};

const DATA = {
  1: 'Source_Capabilities', 2: 'Request', 3: 'BIST', 4: 'Sink_Capabilities',
  5: 'Battery_Status', 6: 'Alert', 7: 'Get_Country_Info', 8: 'Enter_USB',
  9: 'EPR_Request', 10: 'EPR_Mode', 11: 'Source_Info', 12: 'Revision',
  15: 'Vendor_Defined',
};

const EXT = {
  1: 'Source_Capabilities_Extended', 2: 'Status', 3: 'Get_Battery_Cap',
  4: 'Get_Battery_Status', 5: 'Battery_Capabilities', 6: 'Get_Manufacturer_Info',
  7: 'Manufacturer_Info', 8: 'Security_Request', 9: 'Security_Response',
  10: 'Firmware_Update_Request', 11: 'Firmware_Update_Response', 12: 'PPS_Status',
  13: 'Country_Info', 14: 'Country_Codes', 15: 'Sink_Capabilities_Extended',
  16: 'Extended_Control', 17: 'EPR_Source_Capabilities', 18: 'EPR_Sink_Capabilities',
  30: 'Vendor_Defined_Extended',
};

const VDM_CMD = {
  1: 'Discover Identity', 2: 'Discover SVIDs', 3: 'Discover Modes',
  4: 'Enter Mode', 5: 'Exit Mode', 6: 'Attention',
};
const VDM_TYPE = ['REQ', 'ACK', 'NAK', 'BUSY'];
const REV = ['1.0', '2.0', '3.0'];

const BLANK = {
  sop: '', message: '', summary: '', rev: '', msgid: '', prole: '', drole: '',
  extended: '', ndo: '', undecoded: false,
};

const SOP_INDEX = ['SOP', "SOP'", "SOP''", "SOP' Debug", "SOP'' Debug", 'Hard Reset', 'Cable Reset'];

export function sopName(sop) {
  const n = sop >>> 0;
  if (n === 0xe0) return 'SOP';
  if (n === 0xc0) return "SOP'";
  if (n === 0xa0) return "SOP''";
  if (n < SOP_INDEX.length) return SOP_INDEX[n];
  return String(n);
}

export function parseSop(value) {
  const named = String(value ?? '').trim()
    .toLowerCase()
    .replace(/[\u2018\u2019\u2032\u02bc]/g, "'")
    .replace(/\s+/g, ' ');
  if (!named) return null;
  if (/^0x[0-9a-f]+$/.test(named)) {
    const n = Number.parseInt(named, 16);
    return Number.isInteger(n) && n >= 0 ? n : null;
  }
  if (/^[0-9]+$/.test(named)) {
    const n = Number(named);
    return Number.isSafeInteger(n) ? n : null;
  }
  const idx = SOP_INDEX.findIndex((label) => label.toLowerCase() === named);
  return idx < 0 ? null : idx;
}

function cableSop(sop) {
  return sop === 0xc0 || sop === 0xa0 || sop === 1 || sop === 2 || sop === 3 || sop === 4 || sop === 6;
}

export function parseHex(hex) {
  const s = String(hex || '').trim();
  if (!s || s === '-') return new Uint8Array(0);
  if (s.length % 2) return null;
  const out = new Uint8Array(s.length / 2);
  for (let i = 0; i < out.length; i++) {
    const b = Number.parseInt(s.slice(i * 2, i * 2 + 2), 16);
    if (!Number.isFinite(b)) return null;
    out[i] = b;
  }
  return out;
}

function u16(b, i) {
  return b[i] | (b[i + 1] << 8);
}

function u32(b, i) {
  return (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)) >>> 0;
}

function volts(mv) {
  return `${(mv / 1000).toFixed(2)} V`;
}

function amps(ma) {
  return `${(ma / 1000).toFixed(2)} A`;
}

function messageName(type, ndo, extended) {
  if (extended === 1) return EXT[type] || `Extended_${type}`;
  if (ndo > 0) return DATA[type] || `Data_${type}`;
  return CONTROL[type] || `Control_${type}`;
}

export function pdoText(v) {
  const kind = v >>> 30;
  if (kind === 0) {
    return `${volts(((v >> 10) & 0x3ff) * 50)} / ${amps((v & 0x3ff) * 10)}`;
  }
  if (kind === 1) {
    const w = ((v & 0x3ff) * 250) / 1000;
    return `${volts(((v >> 10) & 0x3ff) * 50)}–${volts(((v >> 20) & 0x3ff) * 50)}, ${w.toFixed(2)} W`;
  }
  if (kind === 2) {
    return `${volts(((v >> 10) & 0x3ff) * 50)}–${volts(((v >> 20) & 0x3ff) * 50)} / ${amps((v & 0x3ff) * 10)}`;
  }
  if (((v >> 28) & 3) === 0) {
    const maxMv = ((v >> 17) & 0xff) * 100;
    const minMv = ((v >> 8) & 0xff) * 100;
    return `PPS ${volts(minMv)}–${volts(maxMv)} / ${amps((v & 0x7f) * 50)}`;
  }
  return `APDO 0x${v.toString(16)}`;
}

function objects(bytes, ndo) {
  const out = [];
  for (let i = 0; i < ndo; i++) out.push(u32(bytes, 2 + i * 4));
  return out;
}

function requestText(rdo) {
  const pos = (rdo >>> 28) & 0xf;
  const op = ((rdo >> 10) & 0x3ff) * 10;
  const max = (rdo & 0x3ff) * 10;
  return `object ${pos}, ${amps(op)} op, ${amps(max)} max`;
}

function vdmText(vdm) {
  const svid = ((vdm >>> 16) & 0xffff).toString(16).padStart(4, '0');
  if (((vdm >>> 15) & 1) === 0) return `unstructured SVID ${svid}`;
  const cmd = VDM_CMD[vdm & 0x1f] || `cmd ${vdm & 0x1f}`;
  const type = VDM_TYPE[(vdm >> 6) & 3];
  const pos = (vdm >> 8) & 7;
  return `SVID ${svid} ${cmd} ${type}${pos ? ` obj ${pos}` : ''}`;
}

export function decodePd(event) {
  if (!event || event.kind !== 'msg') return { ...BLANK };
  const bytes = parseHex(event.dataHex);
  const sop = sopName(event.sop);
  if (!bytes || bytes.length < 2) {
    return { ...BLANK, sop, message: '', summary: 'undecoded', undecoded: true };
  }
  const hdr = u16(bytes, 0);
  const type = hdr & 0x1f;
  const revBits = (hdr >> 6) & 3;
  const ndo = (hdr >> 12) & 7;
  const extended = (hdr >> 15) & 1;
  const cable = cableSop(event.sop);
  const base = {
    sop,
    message: messageName(type, ndo, extended),
    summary: '',
    rev: REV[revBits] || String(revBits),
    msgid: String((hdr >> 9) & 7),
    prole: cable ? (((hdr >> 8) & 1) ? 'Cable plug' : 'Port') : (((hdr >> 8) & 1) ? 'Source' : 'Sink'),
    drole: cable ? '' : (((hdr >> 5) & 1) ? 'DFP' : 'UFP'),
    extended: extended ? 'yes' : '',
    ndo: String(ndo),
    undecoded: false,
  };
  if (extended) {
    const size = bytes.length >= 4 ? (u16(bytes, 2) & 0x1ff) : Math.max(0, bytes.length - 2);
    return { ...base, summary: `extended, ${size} bytes` };
  }
  if (bytes.length - 2 !== ndo * 4) {
    return { ...base, summary: 'undecoded', undecoded: true };
  }
  if (ndo === 0) return base;
  const dob = objects(bytes, ndo);
  if (type === 1 || type === 4) return { ...base, summary: dob.map(pdoText).join(', ') };
  if (type === 2) return { ...base, summary: requestText(dob[0]) };
  if (type === 15) return { ...base, summary: vdmText(dob[0]) };
  return base;
}
