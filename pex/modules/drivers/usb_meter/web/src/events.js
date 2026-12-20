// Merges PD and USB ring buffers into one time-ordered view and labels PD events.

export function mergeEvents(pdRing, usbRing) {
  const merged = [];
  const pLen = pdRing?.n || 0;
  const uLen = usbRing?.n || 0;
  let pi = 0;
  let ui = 0;
  while (pi < pLen || ui < uLen) {
    const pt = pi < pLen ? pdRing.timeAt(pi) : Infinity;
    const ut = ui < uLen ? usbRing.timeAt(ui) : Infinity;
    if (ut < pt) {
      merged.push({ isUsb: true, idx: ui });
      ui++;
    } else {
      merged.push({ isUsb: false, idx: pi });
      pi++;
    }
  }
  return merged;
}

export function pdKindStr(kind) {
  if (kind === 'msg') return 'PD_MSG';
  if (kind === 'usb') return 'USB_EVENT';
  return 'PD_EVENT';
}

const SOP_NAMES = ['SOP', "SOP'", "SOP''", "SOP'_Debug", "SOP''_Debug"];

export function sopName(sop) {
  return SOP_NAMES[sop] ?? String(sop);
}

const RX_ERRORS = [
  'BMC', 'pulse count', 'frequency', 'K-code', 'SOP', 'EOP', 'CRC', 'data count', 'unknown', 'retries',
];

function cc(ev, ccPin) {
  const pin = ccPin || (ev >> 4);
  return pin === 1 || pin === 2 ? ` CC${pin}` : '';
}

export function pdEventLabel(e) {
  switch (e.kind) {
    case 'connect': return `Attach${cc(e.ev, e.ccPin)}`;
    case 'disconnect': return `Detach${cc(e.ev, e.ccPin)}`;
    case 'hard_reset': return e.tx ? 'Send Hard Reset' : 'Receive Hard Reset';
    case 'cable_reset': return e.tx ? 'Send Cable Reset' : 'Receive Cable Reset';
    case 'error': {
      const what = RX_ERRORS[e.ev >> 4] ?? `code ${e.ev >> 4}`;
      return e.tx ? `Send error: ${what}` : `Receive error: ${what}`;
    }
    case 'usb': return e.dataHex || 'USB note';
    case 'event': return `Event 0x${(e.ev ?? 0).toString(16).padStart(2, '0')}`;
    default: return '';
  }
}

export function pdEventClass(e) {
  switch (e.kind) {
    case 'hard_reset':
    case 'cable_reset': return 'pd-reset';
    case 'error': return 'pd-error';
    case 'connect':
    case 'disconnect': return 'pd-attach';
    default: return e.tx ? 'pd-tx' : '';
  }
}
