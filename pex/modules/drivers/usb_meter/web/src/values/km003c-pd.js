// Live USB-PD PDO contract tracker & non-PD fast-charge protocol classifier
// matching KM003C firmware (task_dashboard.c, get_qc_name.c, get_charger_fcp_name.c).

import { parseHex } from '../pd-decode.js';

const VENDOR_NAMES = {
  0x03f0: 'HP',
  0x04e8: 'Samsung',
  0x054c: 'Sony',
  0x057e: 'Nintendo',
  0x05ac: 'Apple',
  0x12d1: 'Huawei',
  0x17ef: 'Lenovo',
  0x18d1: 'Google',
  0x22d9: 'OPPO',
  0x2717: 'Xiaomi',
  0x291a: 'Anker',
  0x2b89: 'UGREEN',
  0x3293: 'Baseus',
  0x413c: 'Dell',
};

const EMPTY_CONTRACT = Object.freeze({
  active: false,
  ccPin: 0,
  rev: 0,
  isEpr: false,
  isSprAvs: false,
  pdoType: '',
  pos: 0,
  volts: NaN,
  amps: NaN,
  watts: 0,
  srcCount: 0,
  svid: 0,
  line1: '[ N/A ]',
  line2: '[ N/A ]',
  line3: '',
});

const ringCache = new WeakMap();

function u16(b, i) {
  return b[i] | (b[i + 1] << 8);
}

function u32(b, i) {
  return (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)) >>> 0;
}

function isSop(sop) {
  const n = (sop >>> 0) & 0xff;
  return n === 0 || n === 0xe0;
}

function eventCcPin(ev) {
  const explicit = Number(ev?.ccPin ?? ev?.cc_pin ?? 0) & 3;
  if (explicit === 1 || explicit === 2) return explicit;
  return ((Number(ev?.ev) || 0) >> 4) & 3;
}

function makeFreshState() {
  return {
    active: false,
    ccPin: 0,
    rev: 0,
    srcPdos: [],
    eprPdos: [],
    eprChunks: null,
    eprMode: false,
    pendingReq: null,
    pendingPrSwap: false,
    contract: null,
    svid: 0,
  };
}

function resetNegotiation(st, keepCc = false) {
  const cc = keepCc ? st.ccPin : 0;
  st.active = false;
  st.ccPin = cc;
  st.rev = 0;
  st.srcPdos = [];
  st.eprPdos = [];
  st.eprChunks = null;
  st.eprMode = false;
  st.pendingReq = null;
  st.pendingPrSwap = false;
  st.contract = null;
  st.svid = 0;
}

function parsePdosFromBytes(buf, byteLen) {
  const out = [];
  const count = Math.floor(Math.min(buf.length, byteLen) / 4);
  for (let i = 0; i < count; i++) out.push(u32(buf, i * 4));
  return out;
}

function feedEvent(st, ev) {
  if (!ev) return;
  const kind = ev.kind;
  const cc = eventCcPin(ev);

  if (kind === 'disconnect') {
    resetNegotiation(st, false);
    return;
  }
  if (kind === 'hard_reset') {
    resetNegotiation(st, true);
    return;
  }
  if (kind === 'connect') {
    resetNegotiation(st, false);
    if (cc === 1 || cc === 2) st.ccPin = cc;
    return;
  }
  if (kind !== 'msg') return;
  if (cc === 1 || cc === 2) st.ccPin = cc;
  if (!isSop(ev.sop)) return;

  const bytes = parseHex(ev.dataHex);
  if (!bytes || bytes.length < 2) return;

  const hdr = u16(bytes, 0);
  const type = hdr & 0x1f;
  const rev = ((hdr >> 6) & 3) + 1;
  const ndo = (hdr >> 12) & 7;
  const extended = (hdr >> 15) & 1;

  if (extended === 1) {
    if (bytes.length < 4) return;
    const extHdr = u16(bytes, 2);
    const dataSize = extHdr & 0x1ff;
    const requestChunk = (extHdr >> 10) & 1;
    const chunkNum = (extHdr >> 11) & 0xf;
    const chunked = (extHdr >> 15) & 1;
    if (requestChunk) return;

    // Extended Type 17: EPR_Source_Capabilities
    if (type === 17 && dataSize >= 4) {
      st.active = true;
      st.rev = Math.max(st.rev, rev, 3);
      st.eprMode = true;
      const payload = bytes.subarray(4);
      if (!chunked || chunkNum === 0) {
        st.eprChunks = {
          size: dataSize,
          buf: new Uint8Array(dataSize),
          got: 0,
        };
      }
      if (st.eprChunks) {
        const off = chunked ? chunkNum * 26 : 0;
        const take = Math.min(payload.length, Math.max(0, st.eprChunks.size - off));
        if (take > 0) {
          st.eprChunks.buf.set(payload.subarray(0, take), off);
          st.eprChunks.got = Math.max(st.eprChunks.got, off + take);
        }
        if (st.eprChunks.got >= st.eprChunks.size || !chunked) {
          st.eprPdos = parsePdosFromBytes(st.eprChunks.buf, st.eprChunks.size);
        }
      }
    }
    return;
  }

  if (bytes.length - 2 !== ndo * 4) return;

  // Control messages (ndo === 0)
  if (ndo === 0) {
    if (type === 10) {
      // PR_Swap
      st.pendingPrSwap = true;
    } else if (type === 3) {
      // Accept
      if (st.pendingPrSwap) {
        st.pendingPrSwap = false;
        st.srcPdos = [];
        st.eprPdos = [];
        st.eprMode = false;
        st.pendingReq = null;
        st.contract = null;
      } else if (st.pendingReq) {
        st.contract = st.pendingReq;
        st.active = true;
        if (st.pendingReq.isEpr) st.eprMode = true;
        st.pendingReq = null;
      }
    } else if (type === 6) {
      // PS_RDY (commit pendingReq if Accept was missed)
      if (st.pendingPrSwap) {
        st.pendingPrSwap = false;
      } else if (st.pendingReq) {
        st.contract = st.pendingReq;
        st.active = true;
        if (st.pendingReq.isEpr) st.eprMode = true;
        st.pendingReq = null;
      }
    } else if (type === 4) {
      // Reject
      st.pendingReq = null;
      st.pendingPrSwap = false;
    } else if (type === 13) {
      // Soft_Reset
      st.pendingReq = null;
      st.pendingPrSwap = false;
    }
    return;
  }

  // Data messages (ndo > 0)
  const dob = [];
  for (let i = 0; i < ndo; i++) dob.push(u32(bytes, 2 + i * 4));

  if (type === 1) {
    // Source_Capabilities (SPR)
    st.active = true;
    st.rev = rev;
    st.srcPdos = dob;
    st.eprPdos = [];
    st.eprChunks = null;
    st.eprMode = false;
  } else if (type === 2) {
    // Request (SPR RDO)
    const rdo = dob[0];
    const pos = (rdo >>> 28) & 0xf;
    st.active = true;
    st.rev = Math.max(st.rev, rev);
    st.pendingReq = { rdo, pos, isEpr: false, eprPdo: 0, rev };
  } else if (type === 9) {
    // EPR_Request: dob[0] = RDO, dob[1] = copy of selected Source PDO
    const rdo = dob[0];
    const pos = (rdo >>> 28) & 0xf;
    st.active = true;
    st.rev = Math.max(st.rev, rev, 3);
    st.pendingReq = {
      rdo,
      pos,
      isEpr: true,
      eprPdo: ndo >= 2 ? dob[1] : 0,
      rev: Math.max(rev, 3),
    };
  } else if (type === 10) {
    // EPR_Mode
    const action = (dob[0] >>> 24) & 0xff;
    if (action === 3) st.eprMode = true;       // Enter Succeeded
    else if (action === 5) st.eprMode = false; // Exit
  } else if (type === 15) {
    // Vendor_Defined (SOP)
    const vdm = dob[0];
    const svid = (vdm >>> 16) & 0xffff;
    const structured = ((vdm >>> 15) & 1) === 1;
    const cmdType = (vdm >> 6) & 3;
    const cmd = vdm & 0x1f;
    if (structured && cmdType === 1) {
      if (cmd === 1 && ndo >= 2) {
        const vid = dob[1] & 0xffff;
        if (vid && vid !== 0xffff) st.svid = vid;
      } else if (cmd === 2 && ndo >= 2) {
        const s0 = (dob[1] >>> 16) & 0xffff;
        const s1 = dob[1] & 0xffff;
        const pick = (s0 && s0 !== 0xff00) ? s0 : ((s1 && s1 !== 0xff00) ? s1 : 0);
        if (pick) st.svid = pick;
      } else if (svid && svid !== 0xff00) {
        st.svid = svid;
      }
    } else if (!structured && svid && svid !== 0xff00) {
      st.svid = svid;
    }
  }
}

function fmtVoltsFixed(mv) {
  return mv % 1000 === 0 ? `${mv / 1000}V` : `${(mv / 1000).toFixed(1)}V`;
}

function formatContractSnapshot(st, vbusV) {
  if (!st.active) return EMPTY_CONTRACT;

  const activePdos = st.eprPdos.length ? st.eprPdos : st.srcPdos;
  let srcCount = 0;
  for (let i = 0; i < activePdos.length; i++) {
    if (activePdos[i] !== 0) srcCount++;
  }
  const rev = st.rev || 3;
  const req = st.contract;

  let pdoType = '';
  let pos = 0;
  let volts = NaN;
  let amps = NaN;
  let watts = 0;
  let isEpr = !!st.eprMode;
  let isSprAvs = false;
  let line2 = '[ N/A ]';

  if (req && req.rdo !== 0) {
    pos = req.pos;
    const rdo = req.rdo;
    let pdo = 0;
    if (req.isEpr && req.eprPdo) {
      pdo = req.eprPdo;
    } else if (pos >= 1 && st.eprPdos.length >= pos && st.eprPdos[pos - 1]) {
      pdo = st.eprPdos[pos - 1];
    } else if (pos >= 1 && st.srcPdos.length >= pos && st.srcPdos[pos - 1]) {
      pdo = st.srcPdos[pos - 1];
    }
    if (req.isEpr || pos > 7) isEpr = true;

    if (pdo !== 0) {
      const kind = pdo >>> 30;
      if (kind === 0) {
        // Fixed Supply PDO
        const mv = ((pdo >>> 10) & 0x3ff) * 50;
        const opMa = ((rdo >>> 10) & 0x3ff) * 10;
        volts = mv / 1000;
        amps = opMa / 1000;
        watts = Math.round(volts * amps);
        if (volts > 20 || watts > 100) isEpr = true;
        pdoType = 'FIX';
        line2 = `Pos:${pos} FIX:${fmtVoltsFixed(mv)}-${amps.toFixed(2)}A`;
      } else if (kind === 3) {
        const apdoType = (pdo >>> 28) & 3;
        if (apdoType === 0) {
          // SPR PPS APDO: RDO voltage in 20 mV, current in 50 mA
          const mv = ((rdo >>> 9) & 0x7ff) * 20;
          const ma = (rdo & 0x7f) * 50;
          volts = mv / 1000;
          amps = ma / 1000;
          watts = Math.round(volts * amps);
          pdoType = 'PPS';
          line2 = `Pos:${pos} PPS:${volts.toFixed(2)}V-${amps.toFixed(2)}A`;
        } else if (apdoType === 1 || apdoType === 2) {
          // EPR AVS (1) or SPR AVS (2): RDO voltage in 25 mV, current in 50 mA
          const mv = ((rdo >>> 9) & 0xfff) * 25;
          const ma = (rdo & 0x7f) * 50;
          volts = mv / 1000;
          amps = ma / 1000;
          watts = Math.round(volts * amps);
          if (apdoType === 1 || req.isEpr || pos > 7 || volts > 20) isEpr = true;
          else isSprAvs = true;
          pdoType = 'AVS';
          line2 = `Pos:${pos} AVS:${volts.toFixed(2)}V-${amps.toFixed(2)}A`;
        } else {
          pdoType = 'UNKNOWN';
          line2 = `Pos:${pos} APDO`;
        }
      } else if (kind === 2) {
        // Variable Supply PDO
        const minV = (((pdo >>> 10) & 0x3ff) * 50) / 1000;
        const maxV = (((pdo >>> 20) & 0x3ff) * 50) / 1000;
        const opMa = ((rdo >>> 10) & 0x3ff) * 10;
        volts = maxV;
        amps = opMa / 1000;
        watts = Math.round(maxV * amps);
        pdoType = 'VAR';
        line2 = `Pos:${pos} VAR:${minV.toFixed(0)}-${maxV.toFixed(0)}V-${amps.toFixed(2)}A`;
      } else if (kind === 1) {
        // Battery Supply PDO
        const minV = (((pdo >>> 10) & 0x3ff) * 50) / 1000;
        const maxV = (((pdo >>> 20) & 0x3ff) * 50) / 1000;
        const opMw = ((rdo >>> 10) & 0x3ff) * 250;
        watts = Math.round(opMw / 1000);
        pdoType = 'BAT';
        line2 = `Pos:${pos} BAT:${minV.toFixed(0)}-${maxV.toFixed(0)}V-${watts}W`;
      }
    } else {
      // Mid-stream Request without seen Source_Capabilities (matches task_dashboard.c by_vbus)
      const lo = rdo & 0x3ff;
      const mid = (rdo >>> 10) & 0x3ff;
      const ppsMv = ((rdo >>> 9) & 0x7ff) * 20;
      const avsMv = ((rdo >>> 9) & 0xfff) * 25;
      const vbMv = Number.isFinite(vbusV) ? Math.abs(vbusV) * 1000 : NaN;
      if (lo === mid) {
        amps = (lo * 10) / 1000;
        pdoType = 'FIX';
        line2 = `Pos:${pos} FIX?[??V-${amps.toFixed(2)}A]`;
      } else if (Number.isFinite(vbMv) && Math.abs(ppsMv - vbMv) <= 1200) {
        volts = ppsMv / 1000;
        amps = ((rdo & 0x7f) * 50) / 1000;
        watts = Math.round(volts * amps);
        pdoType = 'PPS';
        line2 = `Pos:${pos} PPS?:${volts.toFixed(2)}V-${amps.toFixed(2)}A`;
      } else if (Number.isFinite(vbMv) && Math.abs(avsMv - vbMv) <= 1200) {
        volts = avsMv / 1000;
        amps = ((rdo & 0x7f) * 50) / 1000;
        watts = Math.round(volts * amps);
        isSprAvs = !isEpr;
        pdoType = 'AVS';
        line2 = `Pos:${pos} AVS?:${volts.toFixed(2)}V-${amps.toFixed(2)}A`;
      } else {
        amps = (mid * 10) / 1000;
        pdoType = 'UNKNOWN';
        line2 = `Pos:${pos} ?[??V-${amps.toFixed(2)}A]`;
      }
    }
  }

  // Headline formatting matching task_dashboard.c
  let line1;
  if (watts > 0) {
    if (isEpr) line1 = `PD3.1 EPR ${watts}W`;
    else if (isSprAvs) line1 = `PD3.2 ${watts}W`;
    else line1 = `PD${rev}.0 ${watts}W`;
  } else if (isEpr) {
    line1 = `PD${rev}.1 EPR`;
  } else if (isSprAvs) {
    line1 = 'PD3.2';
  } else {
    line1 = `PD${rev}.0`;
  }

  // Source count + SVID line matching task_dashboard.c
  let line3;
  if (srcCount === 0) {
    line3 = 'SRC: [ N/A ]';
  } else if (st.svid) {
    const hex = st.svid.toString(16).padStart(4, '0');
    const brand = VENDOR_NAMES[st.svid];
    line3 = brand ? `SRC:${srcCount} SVID:0x${hex} ${brand}` : `SRC:${srcCount} SVID:0x${hex}`;
  } else {
    line3 = `SRC:${srcCount}`;
  }

  return {
    active: true,
    ccPin: st.ccPin,
    rev,
    isEpr,
    isSprAvs,
    pdoType,
    pos,
    volts,
    amps,
    watts,
    srcCount,
    svid: st.svid,
    line1,
    line2,
    line3,
  };
}

function tailSig(ring) {
  if (!ring || ring.n === 0) return '';
  const p = ring.at(ring.n - 1);
  return `${ring.tUs[p]}|${ring.kind[p]}|${ring.sop[p]}|${ring.ev[p]}|${ring.dataHex[p]}`;
}

// Extracts the live negotiated USB-PD contract from a PdRing (or event array).
// Uses O(1) incremental WeakMap caching for PdRing during 60fps ADC rendering.
export function extractPdContract(pdRing, { vbusV = NaN } = {}) {
  if (!pdRing) return EMPTY_CONTRACT;

  // Support plain array of events (useful in unit tests / offline tools)
  if (Array.isArray(pdRing)) {
    if (pdRing.length === 0) return EMPTY_CONTRACT;
    let start = 0;
    for (let i = pdRing.length - 1; i >= 0; i--) {
      if (pdRing[i]?.kind === 'disconnect') { start = i + 1; break; }
    }
    const st = makeFreshState();
    for (let i = start; i < pdRing.length; i++) feedEvent(st, pdRing[i]);
    return formatContractSnapshot(st, vbusV);
  }

  const n = pdRing.n | 0;
  if (n <= 0) {
    ringCache.delete(pdRing);
    return EMPTY_CONTRACT;
  }

  const head = pdRing.head | 0;
  const sig = tailSig(pdRing);
  let entry = ringCache.get(pdRing);

  if (entry && entry.n === n && entry.head === head && entry.sig === sig) {
    // Only re-format if mid-stream VBUS heuristic is active
    if (entry.needsVbus && Number.isFinite(vbusV)) {
      return formatContractSnapshot(entry.st, vbusV);
    }
    return entry.snapshot;
  }

  let st;
  if (entry && entry.head === head && n > entry.n) {
    // Common live case: ring appended at tail without wrapping
    st = entry.st;
    for (let i = entry.n; i < n; i++) feedEvent(st, pdRing.get(i));
  } else {
    // Cold scan or ring wrapped/merged: scan back to latest disconnect
    let start = 0;
    for (let i = n - 1; i >= 0; i--) {
      if (pdRing.kind[pdRing.at(i)] === 'disconnect') {
        start = i + 1;
        break;
      }
    }
    st = makeFreshState();
    for (let i = start; i < n; i++) feedEvent(st, pdRing.get(i));
  }

  const snapshot = formatContractSnapshot(st, vbusV);
  const needsVbus = !!(st.active && st.contract && st.srcPdos.length === 0 && st.eprPdos.length === 0 && !st.contract.eprPdo);
  ringCache.set(pdRing, { n, head, sig, st, snapshot, needsVbus });
  return snapshot;
}

// Voltage-based non-PD charger protocol classifier ported directly from KM003C
// firmware (src/pd/fc_detect/get_qc_name.c & get_charger_fcp_name.c).
export function classifyFallbackProtocol(vbusV, dpV, dmV) {
  if (!Number.isFinite(vbusV) || !Number.isFinite(dpV) || !Number.isFinite(dmV)) {
    return { line1: '[ N/A ]', line2: '[ N/A ]' };
  }
  const vb = Math.round(Math.abs(vbusV) * 1000);
  const dp = Math.round(Math.max(0, dpV) * 1000);
  const dm = Math.round(Math.max(0, dmV) * 1000);

  return {
    line1: classifyQcName(vb, dp, dm),
    line2: classifyFcpName(vb, dp, dm),
  };
}

function classifyQcName(vb, dp, dm) {
  if (vb < 3300) return '[ N/A ]';
  const dp600 = dp >= 501 && dp <= 699;
  const dm600 = dm >= 501 && dm <= 699;

  if (dm > 2800 && dp600) return 'QC3.0 | QC3+';

  if (vb < 5500) {
    if (dp < 110 && dm < 100) return 'DCP';
    if (dp > 2500 && dm >= 2501 && dm <= 2899) return 'Apple 2.4A';
    if (dm < 100 && dp600) return 'QC2.0 5V';
    if (Math.abs(dp - dm) < 100) return 'DCP';
    return '[ N/A ]';
  }

  if (vb >= 8501 && vb <= 9499) {
    if (dp > 2800 && dm >= 451 && dm <= 1099) return 'QC2.0 9V';
    if (dp >= 1101 && dp <= 1299 && dm >= 1101 && dm <= 1299) return 'Samsung 2.0A';
    if (dm < 100 && dp600) return 'FCP | AFC';
    if (dp600 && dm600) return 'QC2.0 12V Error';
    if (dp > 2800 && dm > 2800) return 'QC2.0 20V Error';
    return '[ N/A ]';
  }

  if (vb >= 11001 && vb <= 12999) {
    if (dp600 && dm600) return 'QC2.0 12V';
    if (dm < 100 && dp600) return 'FCP | AFC';
    return '[ N/A ]';
  }

  if (vb >= 18501 && vb <= 20999 && dp > 2800 && dm > 2800) {
    return 'QC2.0 20V';
  }

  return '[ N/A ]';
}

function classifyFcpName(vb, dp, dm) {
  if (vb < 3300) return '[ N/A ]';
  if (vb > 8500) {
    if (vb < 10000) {
      if (dp >= 1100 && dp < 1700 && dm >= 1100 && dm < 1700) return 'SFCP 9V';
    } else if (vb < 12500) {
      if (dp >= 2100 && dp < 2700 && dm >= 2100 && dm < 2700) return 'SFCP 12V';
    } else if (dp < 700) {
      return 'FCP | SCP';
    }
  }
  if (dm <= 299 && dp >= 501 && dp <= 699) return 'FCP | SCP | AFC';
  return '[ N/A ]';
}
