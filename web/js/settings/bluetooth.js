// Settings -> Bluetooth: the radio, BLE peripheral and Classic discoverability,
// the bonding policy, how this gateway pairs (its SMP IO capability and MITM
// request), and stored bonds.
import { makeSection, kvRows, button, PolledSection } from './common.js';

export class BluetoothSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-bluetooth', 4000);
    const d = makeSection(this.id, 'Bluetooth', `
      <div class="kv-list bt-status"></div>
      <div class="row"><label for="bt-policy">Bonding</label>
        <select id="bt-policy">
          <option value="never">Never</option>
          <option value="on_demand">When a device asks</option>
          <option value="always">Always</option>
        </select></div>
      <div class="row"><label for="bt-io">Pairing method</label>
        <select id="bt-io">
          <option value="no_input_no_output">No input, no output (Just Works)</option>
          <option value="display_only">Display only</option>
          <option value="display_yes_no">Display, yes/no</option>
          <option value="keyboard_only">Keyboard only</option>
          <option value="keyboard_display">Keyboard and display</option>
        </select></div>
      <div class="row"><label for="bt-mitm">Ask for MITM protection</label>
        <input id="bt-mitm" type="checkbox"></div>
      <div class="dim bt-io-note"></div>
      <div class="row bt-mtu-row"><label for="bt-mtu">Preferred MTU</label>
        <input id="bt-mtu" type="number" min="23" step="1" inputmode="numeric">
        <button type="button" class="pane-btn bt-mtu-save">Save</button></div>
      <div class="dim bt-mtu-note"></div>
      <div class="row bt-scan-idle-row" hidden><label for="bt-scan-idle-win">BLE scan (idle)</label>
        <input id="bt-scan-idle-win" type="number" min="10" max="2000" step="5" inputmode="numeric" style="width:68px" title="Scan window (ms)">
        <span class="dim">/</span>
        <input id="bt-scan-idle-int" type="number" min="30" max="2000" step="10" inputmode="numeric" style="width:74px" title="Scan interval (ms)">
        <span class="dim bt-scan-idle-pct">ms</span></div>
      <div class="row bt-scan-conn-row" hidden><label for="bt-scan-conn-win">BLE scan (connected)</label>
        <input id="bt-scan-conn-win" type="number" min="10" max="2000" step="5" inputmode="numeric" style="width:68px" title="Scan window while connected (ms)">
        <span class="dim">/</span>
        <input id="bt-scan-conn-int" type="number" min="30" max="2000" step="10" inputmode="numeric" style="width:74px" title="Scan interval while connected (ms)">
        <span class="dim bt-scan-conn-pct">ms</span></div>
      <div class="row bt-scan-retry-row" hidden><label for="bt-conn-retries">Connect retries</label>
        <input id="bt-conn-retries" type="number" min="0" max="5" step="1" inputmode="numeric" style="width:60px">
        <button type="button" class="pane-btn bt-scan-save">Save</button></div>
      <div class="dim bt-scan-note" hidden></div>
      <div class="row bt-ble-disc-row" hidden><label for="bt-ble-disc">BLE peripheral discoverable</label>
        <input id="bt-ble-disc" type="checkbox"></div>
      <div class="dim bt-ble-disc-note" hidden></div>
      <div class="row bt-classic-disc-row" hidden><label for="bt-classic-disc">Bluetooth Classic discoverable</label>
        <input id="bt-classic-disc" type="checkbox"></div>
      <div class="dim bt-classic-disc-note" hidden></div>
      <div class="row"><strong>Bonded devices</strong></div>
      <div class="kv-list bt-bonds"></div>`);
    this._status = d.querySelector('.bt-status');
    this._bonds = d.querySelector('.bt-bonds');
    this._bleDiscRow = d.querySelector('.bt-ble-disc-row');
    this._bleDisc = d.querySelector('#bt-ble-disc');
    this._bleDiscNote = d.querySelector('.bt-ble-disc-note');
    this._classicDiscRow = d.querySelector('.bt-classic-disc-row');
    this._classicDisc = d.querySelector('#bt-classic-disc');
    this._classicDiscNote = d.querySelector('.bt-classic-disc-note');
    this._classic = false;
    this._bnep = false;
    this._hasDiscoverableOp = null;
    this._bleSaving = 0;
    this._classicSaving = 0;
    this._bleDisc.addEventListener('change', () => this._setBleDiscoverable());
    this._classicDisc.addEventListener('change', () => this._setClassicDiscoverable());
    this._policy = d.querySelector('#bt-policy');
    // The most a connection asks for; the peer's answer decides what each
    // link actually gets (bt.mtu, fw 1.84+).
    this._mtu = d.querySelector('#bt-mtu');
    this._mtuNote = d.querySelector('.bt-mtu-note');
    this._mtuSave = d.querySelector('.bt-mtu-save');
    this._mtuSave.addEventListener('click', () => this._saveMtu());
    this._mtu.addEventListener('keydown', (e) => { if (e.key === 'Enter') this._saveMtu(); });
    // System-wide BLE scan rate limits & connect retries (bt.scan_rate).
    this._scanIdleRow = d.querySelector('.bt-scan-idle-row');
    this._scanConnRow = d.querySelector('.bt-scan-conn-row');
    this._scanRetryRow = d.querySelector('.bt-scan-retry-row');
    this._scanIdleWin = d.querySelector('#bt-scan-idle-win');
    this._scanIdleInt = d.querySelector('#bt-scan-idle-int');
    this._scanIdlePct = d.querySelector('.bt-scan-idle-pct');
    this._scanConnWin = d.querySelector('#bt-scan-conn-win');
    this._scanConnInt = d.querySelector('#bt-scan-conn-int');
    this._scanConnPct = d.querySelector('.bt-scan-conn-pct');
    this._connRetries = d.querySelector('#bt-conn-retries');
    this._scanSave = d.querySelector('.bt-scan-save');
    this._scanNote = d.querySelector('.bt-scan-note');
    this._scanSave.addEventListener('click', () => this._saveScanRate());
    for (const inp of [this._scanIdleWin, this._scanIdleInt, this._scanConnWin, this._scanConnInt, this._connRetries]) {
      inp.addEventListener('keydown', (e) => { if (e.key === 'Enter') this._saveScanRate(); });
    }
    // What the gateway declares when pairing (bond.io, fw 1.89+). The web UI
    // is its display and keyboard: passkeys and comparisons come up as prompts.
    this._io = d.querySelector('#bt-io');
    this._mitm = d.querySelector('#bt-mitm');
    this._ioNote = d.querySelector('.bt-io-note');
    const saveIo = async () => {
      try {
        await this.ws.call('bond.io', { io_capability: this._io.value, mitm: this._mitm.checked });
      } catch (e) { this.app.log('!', e.message); }
      this.soon();
    };
    this._io.addEventListener('change', saveIo);
    this._mitm.addEventListener('change', saveIo);
    this._policy.addEventListener('change', async () => {
      await this.ws.call('bond.policy', { policy: this._policy.value }).catch((e) => this.app.log('!', e.message));
      this.soon();
    });
  }

  onDevice(info) {
    const t = info?.transports || [];
    this._classic = t.includes('classic') || t.includes('bnep');
    this._bnep = t.includes('bnep');
    this._hasDiscoverableOp = null;
    this._bleDiscRow.hidden = true;
    this._bleDiscNote.hidden = true;
    this._bleDisc.checked = false;
    this._bleDiscNote.textContent = '';
    this._classicDiscRow.hidden = !this._classic;
    this._classicDiscNote.hidden = !this._classic;
    this._classicDisc.checked = false;
    this._classicDiscNote.textContent = this._classic
      ? discoverableView(null, null, { classic: this._classic, bnep: this._bnep }).classicNote
      : '';
  }

  _applyDiscoverable(disc, nap, { forceBle = false, forceClassic = false } = {}) {
    const view = discoverableView(disc, nap, { classic: this._classic, bnep: this._bnep });
    this._bleDiscRow.hidden = !view.showBle;
    this._bleDiscNote.hidden = !view.showBle;
    this._bleDiscNote.textContent = view.bleNote;
    if (view.showBle && view.ble !== null && (forceBle || (document.activeElement !== this._bleDisc && !this._bleSaving))) {
      this._bleDisc.checked = view.ble;
    }
    this._classicDiscRow.hidden = !view.showClassic;
    this._classicDiscNote.hidden = !view.showClassic;
    this._classicDiscNote.textContent = view.classicNote;
    if (view.showClassic && view.classic !== null && (forceClassic || (document.activeElement !== this._classicDisc && !this._classicSaving))) {
      this._classicDisc.checked = view.classic;
    }
    return view;
  }

  async _setBleDiscoverable() {
    const want = this._bleDisc.checked;
    this._bleSaving++;
    try {
      const r = await this.ws.call('bt.discoverable', { ble: want });
      if (r && typeof r === 'object') {
        this._hasDiscoverableOp = true;
        this._applyDiscoverable(r, null, { forceBle: true });
      }
    } catch (e) {
      this.app.log('!', e.message);
      if (this._bleDisc.checked === want) this._bleDisc.checked = !want;
    } finally {
      this._bleSaving--;
    }
    this.soon();
  }

  async _setClassicDiscoverable() {
    const want = this._classicDisc.checked;
    this._classicSaving++;
    try {
      if (this._hasDiscoverableOp !== false) {
        try {
          const r = await this.ws.call('bt.discoverable', { classic: want });
          if (r && typeof r === 'object') {
            this._hasDiscoverableOp = true;
            this._applyDiscoverable(r, null, { forceClassic: true });
          }
        } catch (e) {
          if (isUnknownOp(e)) {
            this._hasDiscoverableOp = false;
            await this.ws.call('classic.nap', { listen: want });
          } else {
            throw e;
          }
        }
      } else {
        await this.ws.call('classic.nap', { listen: want });
      }
      this.app.sections?.find((s) => s.id === 'sect-nap')?.soon?.();
    } catch (e) {
      this.app.log('!', e.message);
      if (this._classicDisc.checked === want) this._classicDisc.checked = !want;
    } finally {
      this._classicSaving--;
    }
    this.soon();
  }

  async _saveMtu() {
    if (this._mtu.readOnly) return;
    const v = Number(this._mtu.value);
    try {
      const r = await this.ws.call('bt.mtu', { max_mtu: v });
      this._mtuSaid = r.reboot_needed
        ? `Saved ${v}. Raising it back to the maximum takes a reboot of the gateway.`
        : `Saved: new connections ask for ${r.max_mtu}; each link gets what its device agrees to. Reconnect a device to use it now.`;
    } catch (e) {
      this._mtuSaid = e.message;
    }
    this._mtuNote.textContent = this._mtuSaid;
    this.soon();
  }

  async _saveScanRate() {
    const params = {
      idle_window_ms: Number(this._scanIdleWin.value),
      idle_interval_ms: Number(this._scanIdleInt.value),
      conn_window_ms: Number(this._scanConnWin.value),
      conn_interval_ms: Number(this._scanConnInt.value),
      connect_retries: Number(this._connRetries.value),
    };
    try {
      const r = await this.ws.call('bt.scan_rate', params);
      this._scanSaid = `Saved: idle ${r.idle_window_ms}/${r.idle_interval_ms} ms (${r.idle_duty_pct}%), connected ${r.conn_window_ms}/${r.conn_interval_ms} ms (${r.conn_duty_pct}%), ${r.connect_retries} retries.`;
    } catch (e) {
      this._scanSaid = e.message;
    }
    this._scanNote.textContent = this._scanSaid;
    this.soon();
  }

  async poll() {
    let discErr = null;
    const [st, bonds, mtu, io, disc, scanRate] = await Promise.all([
      this.ws.call('bt.state').catch(() => ({})),
      this.ws.call('bond.list').catch(() => ({ bonds: [] })),
      this.ws.call('bt.mtu').catch(() => null),
      this.ws.call('bond.io').catch(() => null),
      this.ws.call('bt.discoverable', {}).catch((e) => { discErr = e; return null; }),
      this.ws.call('bt.scan_rate', {}).catch(() => null),
    ]);
    if (disc && typeof disc === 'object') {
      this._hasDiscoverableOp = true;
    } else if (isUnknownOp(discErr)) {
      this._hasDiscoverableOp = false;
    }
    let nap = null;
    if (!disc && this._classic) {
      nap = await this.ws.call('classic.nap', {}).catch(() => null);
    }
    const discView = this._applyDiscoverable(disc, nap);
    if (io) {
      if (document.activeElement !== this._io) this._io.value = io.io_capability;
      if (document.activeElement !== this._mitm) this._mitm.checked = !!io.mitm;
      this._ioNote.textContent = ioNote(io.io_capability, io.mitm);
    } else {
      this._io.disabled = this._mitm.disabled = true;
      this._ioNote.textContent = 'This firmware pairs as No input, no output only (1.89 or later can choose).';
    }
    if (mtu) {
      this._mtu.max = String(mtu.ceiling);
      if (document.activeElement !== this._mtu) this._mtu.value = String(mtu.max_mtu);
      const links = (mtu.links || []).map((l) => `${l.addr.slice(-5)}: ${l.mtu}`).join(', ');
      // fixed: this build's MTU is set at compile time (the ESP images): shown, not editable.
      // ceiling === max_mtu is not that: it is also an RP2 board left at its default.
      const fixed = mtu.fixed === true;
      this._mtu.readOnly = fixed;
      this._mtuSave.hidden = fixed;
      this._mtuNote.textContent = this._mtuSaid || (fixed
        ? `${mtu.max_mtu}, set when this firmware was built. Each connection negotiates up to this${links ? ` — now ${links}` : ''}.`
        : `23–${mtu.ceiling} on this firmware. Each connection negotiates up to this${links ? ` — now ${links}` : ''}.`);
    } else {
      this._mtu.disabled = true;
      this._mtuNote.textContent = 'This firmware cannot set the MTU (1.84 or later can).';
    }
    const scanInputs = [this._scanIdleWin, this._scanIdleInt, this._scanConnWin, this._scanConnInt, this._connRetries];
    if (scanRate && typeof scanRate === 'object') {
      this._scanIdleRow.hidden = false;
      this._scanConnRow.hidden = false;
      this._scanRetryRow.hidden = false;
      this._scanNote.hidden = false;
      if (!scanInputs.includes(document.activeElement)) {
        this._scanIdleWin.value = String(scanRate.idle_window_ms);
        this._scanIdleInt.value = String(scanRate.idle_interval_ms);
        this._scanConnWin.value = String(scanRate.conn_window_ms);
        this._scanConnInt.value = String(scanRate.conn_interval_ms);
        this._connRetries.value = String(scanRate.connect_retries);
      }
      this._scanIdlePct.textContent = `ms (${scanRate.idle_duty_pct}% duty)`;
      this._scanConnPct.textContent = `ms (${scanRate.conn_duty_pct}% duty)`;
      this._scanNote.textContent = this._scanSaid ||
        'Window / Interval (ms). Lower duty cycle leaves more Wi-Fi airtime on the shared 2.4 GHz radio.';
    } else {
      this._scanIdleRow.hidden = true;
      this._scanConnRow.hidden = true;
      this._scanRetryRow.hidden = true;
      this._scanNote.hidden = true;
    }
    const statusRows = [
      ['Radio', st.ready ? 'ready' : 'not ready'],
      ['Address', st.address],
      ['Links', st.max_links != null ? `up to ${st.max_links}` : null],
    ];
    if (discView.showBle) statusRows.push(['BLE peripheral', discView.bleStatus]);
    if (discView.showClassic) statusRows.push(['Classic discoverable', discView.classicStatus]);
    kvRows(this._status, statusRows);
    if (document.activeElement !== this._policy && bonds.policy) this._policy.value = bonds.policy;
    const list = bondEntries(bonds.bonds);
    this._bonds.replaceChildren(...list.flatMap((b) => {
      const k = document.createElement('div');
      k.className = 'k';
      k.textContent = `${b.addr} · ${b.kind}`;
      const v = document.createElement('div');
      v.className = 'v';
      v.append(button('Remove', async () => {
        await this.ws.call('bond.remove', { device: b.addr }).catch((e) => this.app.log('!', e.message));
        this.soon();
      }));
      return [k, v];
    }));
    if (!list.length) this._bonds.textContent = 'none';
  }
}

// Empty LE slots come back as 00:00:00:00:00:00 with addr_type 254. A Classic
// link key is a separate entry and names its transport.
export function bondEntries(bonds) {
  const out = [];
  for (const b of bonds || []) {
    const addr = String((b && (b.addr || b.device)) || '').trim();
    if (!addr || addr.toLowerCase() === '00:00:00:00:00:00') continue;
    if (b.addr_type === 254) continue;
    out.push({ addr, kind: b.transport === 'classic' ? 'Classic' : 'LE' });
  }
  return out;
}

// What a choice means in practice: which questions can come up, and where.
export function ioNote(io, mitm) {
  if (io === 'no_input_no_output' || !io) {
    return 'Every pairing is Just Works: no passkey, no comparison. Enough for most devices; no protection against an eavesdropper during pairing.';
  }
  const can = {
    display_only: 'show a passkey for you to type into the device',
    display_yes_no: 'show a number to compare with the device and accept or reject it',
    keyboard_only: 'ask you for the passkey the device shows',
    keyboard_display: 'ask for, show, or compare a passkey, whichever the device supports',
  }[io];
  return `${mitm ? 'MITM protection is requested, so pairing' : 'Pairing'} can ${can} -- here, as a prompt, or from a Lua script (bt.on_pairing, profiles/pairing.lua).`
    + (mitm ? '' : ' Without MITM it only happens if the device asks for it; otherwise it stays Just Works.');
}

export function isUnknownOp(err) {
  return err?.code === 'unknown_op' || /unknown_op|unknown op/i.test(String(err?.message || ''));
}

// Derive visibility, checkbox state, status label, and helper notes for the
// separate BLE peripheral and Bluetooth Classic discoverable controls.
export function discoverableView(disc, nap, caps = {}) {
  const hasOp = !!(disc && typeof disc === 'object');
  const showBle = hasOp && disc.ble_supported === true;
  const ble = showBle && typeof disc.ble === 'boolean' ? disc.ble : null;
  const bleActive = showBle && typeof disc.ble_active === 'boolean' ? disc.ble_active : null;

  let bleStatus = null;
  let bleNote = '';
  if (showBle) {
    if (ble && bleActive) {
      bleStatus = 'advertising';
      bleNote = 'Advertising as a BLE peripheral: phones and other centrals can discover and connect to this board. When off, scanning and outgoing BLE connections still work normally.';
    } else if (ble && !bleActive) {
      bleStatus = 'enabled (idle)';
      bleNote = 'Enabled (currently idle, e.g. while a central is connected): this board advertises as a BLE peripheral so phones and other centrals can discover and connect to it. When off, scanning and outgoing BLE connections still work normally.';
    } else if (!ble && bleActive) {
      bleStatus = 'active (off)';
      bleNote = 'Off (advertising still active). When enabled, this board advertises as a BLE peripheral so phones and other centrals can discover and connect to it; when off, scanning and outgoing BLE connections still work normally.';
    } else {
      bleStatus = 'off';
      bleNote = 'Off. When enabled, this board advertises as a BLE peripheral so phones and other centrals can discover and connect to it; when off, scanning and outgoing BLE connections still work normally.';
    }
  }

  const showClassic = hasOp ? disc.classic_supported === true : !!caps.classic;
  const classic = !showClassic
    ? null
    : hasOp
      ? (typeof disc.classic === 'boolean' ? disc.classic : null)
      : (nap && typeof nap.listen === 'boolean' ? nap.listen : null);

  let classicStatus = null;
  let classicNote = '';
  if (showClassic) {
    const syncTail = caps.bnep
      ? 'Synced with Phone network.'
      : 'Synced with Phone network when BNEP is enabled.';
    if (classic === true) {
      classicStatus = 'on';
      classicNote = `On. Phones and Classic hosts can discover this board and start a Classic (BR/EDR) link. ${syncTail}`;
    } else if (classic === false) {
      classicStatus = 'off';
      classicNote = `Off. When enabled, phones and Classic hosts can discover this board and start a Classic (BR/EDR) link. ${syncTail}`;
    } else {
      classicNote = `When enabled, phones and Classic hosts can discover this board and start a Classic (BR/EDR) link. ${syncTail}`;
    }
  }

  return {
    hasOp,
    showBle,
    ble,
    bleActive,
    bleStatus,
    bleNote,
    showClassic,
    classic,
    classicStatus,
    classicNote,
  };
}
