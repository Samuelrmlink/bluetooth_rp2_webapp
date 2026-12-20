// FUSB302B 24-register PHY dump decoder & popover panel.
// Ported from km003c_rp2_webapp/web/js/panels/regs-panel.js.

export const FUSB302_NAMES = Object.freeze({
  0x01: 'DEVICE_ID',
  0x02: 'SWITCHES0',
  0x03: 'SWITCHES1',
  0x04: 'MEASURE',
  0x05: 'SLICE',
  0x06: 'CONTROL0',
  0x07: 'CONTROL1',
  0x08: 'CONTROL2',
  0x09: 'CONTROL3',
  0x0a: 'MASK',
  0x0b: 'POWER',
  0x0c: 'RESET',
  0x0d: 'OCPREG',
  0x0e: 'MASKA',
  0x0f: 'MASKB',
  0x10: 'CONTROL4',
  0x3c: 'STATUS0A',
  0x3d: 'STATUS1A',
  0x3e: 'INTERRUPTA',
  0x3f: 'INTERRUPTB',
  0x40: 'STATUS0',
  0x41: 'STATUS1',
  0x42: 'INTERRUPT',
  0x43: 'FIFO',
});

const FUSB302_BITS = Object.freeze({
  0x02: [[0x01, 'PDWN1'], [0x02, 'PDWN2'], [0x04, 'MEAS_CC1'], [0x08, 'MEAS_CC2'], [0x40, 'PU_EN1'], [0x80, 'PU_EN2']],
  0x0b: [[0x01, 'PWR0'], [0x02, 'PWR1'], [0x04, 'PWR2'], [0x08, 'PWR3']],
  0x41: [[0x08, 'TX_EMPTY'], [0x10, 'TX_FULL'], [0x20, 'RX_EMPTY'], [0x40, 'RX_FULL']],
  0x40: [[0x20, 'VBUSOK'], [0x10, 'ACTIVITY'], [0x08, 'COMP'], [0x04, 'CRC_CHK'], [0x02, 'ALERT'], [0x01, 'WAKE']],
});

export function regAddressAt(i) {
  return i < 16 ? 0x01 + i : 0x3c + (i - 16);
}

export function decodeFusb302Flags(addr, val) {
  const bits = FUSB302_BITS[addr];
  if (!bits) return '';
  return bits.filter(([m]) => (val & m) !== 0).map(([, n]) => n).join(' ');
}

export function parseRegsReply(reply) {
  if (!reply || typeof reply !== 'object') return { chip: '', rows: [] };
  const chip = String(reply.chip || 'FUSB302B');
  let bytes = [];
  if (Array.isArray(reply.regs)) {
    bytes = reply.regs.map((x) => (typeof x === 'object' ? Number(x.val ?? x.value ?? 0) : Number(x)) & 0xff);
  } else if (typeof reply.data_hex === 'string' || typeof reply.data === 'string') {
    const hex = String(reply.data_hex || reply.data).replace(/\s+/g, '');
    for (let i = 0; i + 1 < hex.length; i += 2) {
      bytes.push(parseInt(hex.slice(i, i + 2), 16) & 0xff);
    }
  }
  const rows = bytes.map((val, i) => {
    const addr = (Array.isArray(reply.regs) && typeof reply.regs[i] === 'object' && reply.regs[i].addr !== undefined)
      ? Number(reply.regs[i].addr)
      : regAddressAt(i);
    return {
      addr,
      addrHex: `0x${addr.toString(16).padStart(2, '0').toUpperCase()}`,
      name: FUSB302_NAMES[addr] || '—',
      val,
      valHex: `0x${val.toString(16).padStart(2, '0')}`,
      bin: val.toString(2).padStart(8, '0'),
      flags: decodeFusb302Flags(addr, val),
    };
  });
  return { chip, rows };
}

export class RegsPanel {
  constructor(rootEl, { onRead }) {
    this.el = rootEl;
    this._onRead = onRead;
    rootEl.innerHTML = `
      <div class="um-regs">
        <div class="um-regs-title">FUSB302B PD PHY Registers</div>
        <div class="dim" style="font-size:11px">Read-only snapshot of the meter's PD PHY (24 registers).</div>
        <div class="um-row">
          <button type="button" class="pane-btn um-regs-read">Read Registers</button>
          <span class="um-regs-chip dim"></span>
        </div>
        <div class="um-err um-regs-err"></div>
        <div class="um-regs-list"></div>
      </div>`;
    this._btn = rootEl.querySelector('.um-regs-read');
    this._chip = rootEl.querySelector('.um-regs-chip');
    this._err = rootEl.querySelector('.um-regs-err');
    this._list = rootEl.querySelector('.um-regs-list');
    this._btn.addEventListener('click', () => this.read());
  }

  async read() {
    this._err.textContent = '';
    this._chip.textContent = 'reading…';
    this._btn.disabled = true;
    try {
      const reply = await this._onRead();
      const { chip, rows } = parseRegsReply(reply);
      this._chip.textContent = rows.length ? `${chip} · ${rows.length} regs` : 'no data';
      this._list.replaceChildren(...rows.map((r) => {
        const div = document.createElement('div');
        div.className = 'um-regs-row';
        div.innerHTML = `<span class="dim">${r.addrHex}</span><span>${r.name}</span><span>${r.valHex}</span><span class="dim">${r.bin}</span><span class="dim">${r.flags}</span>`;
        return div;
      }));
    } catch (e) {
      this._chip.textContent = '';
      this._err.textContent = e?.message || 'Read failed';
    } finally {
      this._btn.disabled = false;
    }
  }

  clear() {
    this._chip.textContent = '';
    this._err.textContent = '';
    this._list.replaceChildren();
  }
}
