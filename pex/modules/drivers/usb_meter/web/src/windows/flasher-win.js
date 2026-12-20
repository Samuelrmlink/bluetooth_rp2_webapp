// KM003C DFU Flasher Window (`usb_meter.flasher`).
//
// - Parses official .mencrypt files locally (mencrypt.js)
// - Enforces model & HW 2.1 legacy (0x6FFFE) vs HW 2.4+ ceiling checks
// - Stages ciphertext via fs.js (`write` / `peerFs.write` — works over HTTP, BLE SMP, Serial SMP!)
// - Triggers `usb_meter.control` `dfu_start`, polls `dfu_status`, and offers `dfu_boot_app` recovery.

import { parseMencrypt, checkFirmwareCompat, bootGen, LEGACY_APP_CEILING } from '../mencrypt.js';
import { askConfirm, toast } from '../host-deps.js';

const STAGE_PATH = 'var/km003c_fw.bin';
const kib = (n) => `${(Number(n || 0) / 1024).toFixed(1)} KiB`;

export class UsbMeterFlasherWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._dirty = true;
    this._devId = 0;
    this._fw = null;
    this._fwName = '';
    this._busy = false;
    this._pollTimer = null;

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-f-meter" aria-label="Meter to flash"></select>
          <button type="button" class="pane-btn um-f-pick">Choose .mencrypt…</button>
          <input type="file" class="um-f-file" hidden accept=".mencrypt">
          <button type="button" class="pane-btn um-f-flash" disabled>Flash Firmware…</button>
          <span class="um-spacer"></span>
          <button type="button" class="pane-btn um-f-refresh">Refresh</button>
        </div>
        <div class="um-body">
          <div class="um-warn-box um-f-boot-box" hidden>
            <div class="um-warn-title">⚠ Meter detected in DFU Bootloader mode</div>
            <div class="dim">Choose a .mencrypt to recover firmware, or click "Boot Existing App" if its application flash is intact.</div>
            <div class="um-row">
              <button type="button" class="pane-btn um-f-bootapp">Boot Existing App (0x08)</button>
            </div>
          </div>

          <div class="um-sec">
            <h4>Target Device</h4>
            <dl class="um-dl um-f-dev-dl"><dt>Status</dt><dd class="dim">Select a DFU-capable meter.</dd></dl>
          </div>

          <div class="um-sec">
            <h4>Firmware Image (.mencrypt)</h4>
            <dl class="um-dl um-f-fw-dl"><dt>File</dt><dd class="dim">No .mencrypt file selected.</dd></dl>
            <div class="um-err um-f-compat"></div>
          </div>

          <div class="um-sec">
            <h4>DFU Progress</h4>
            <div class="um-prog"><div class="um-f-bar"></div></div>
            <div class="um-f-state dim">Pick a meter and a .mencrypt file.</div>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._meterSel = q('.um-f-meter');
    this._pickBtn = q('.um-f-pick');
    this._fileIn = q('.um-f-file');
    this._flashBtn = q('.um-f-flash');
    this._bootBox = q('.um-f-boot-box');
    this._bootAppBtn = q('.um-f-bootapp');
    this._devDl = q('.um-f-dev-dl');
    this._fwDl = q('.um-f-fw-dl');
    this._compatEl = q('.um-f-compat');
    this._bar = q('.um-f-bar');
    this._stateEl = q('.um-f-state');

    this._meterSel.addEventListener('change', () => {
      this._devId = Number(this._meterSel.value) || 0;
      this._dirty = true;
    });
    this._pickBtn.addEventListener('click', () => this._fileIn.click());
    this._fileIn.addEventListener('change', () => this._onFile());
    q('.um-f-refresh').addEventListener('click', () => this.store.refreshAll());
    this._flashBtn.addEventListener('click', () => this._startFlash());
    this._bootAppBtn.addEventListener('click', () => this._bootApp());

    this._unsub = store.subscribe(() => { this._dirty = true; });
  }

  _dfuMeters() {
    return [...this.store.meters.values()].filter((m) => m.desc.caps.dfu || m.desc.isBootloader);
  }

  _selectedMeter() {
    const list = this._dfuMeters();
    return list.find((m) => m.devId === this._devId) || list[0] || null;
  }

  async _onFile() {
    const f = this._fileIn.files?.[0];
    this._fileIn.value = '';
    if (!f || this._busy) return;
    try {
      const bytes = new Uint8Array(await f.arrayBuffer());
      this._fw = parseMencrypt(bytes);
      this._fwName = f.name;
      this._stateEl.textContent = `Loaded ${f.name} (v${this._fw.version || '?'}, ${kib(this._fw.size)}).`;
    } catch (e) {
      this._fw = null;
      this._fwName = '';
      this._stateEl.textContent = `Invalid .mencrypt: ${e.message}`;
    }
    this._dirty = true;
  }

  async _startFlash() {
    const m = this._selectedMeter();
    if (!m || !this._fw || this._busy) return;
    const compatErr = checkFirmwareCompat(this._fw, m.desc);
    if (compatErr) { toast(compatErr); return; }

    const ok = await askConfirm(this.app, {
      title: m.desc.isBootloader ? 'Recover Meter Firmware?' : 'Flash Meter Firmware?',
      message: `Stage ${this._fwName} (v${this._fw.version || '?'}, ${kib(this._fw.size)}) to ${STAGE_PATH} and flash ${m.desc.model} ${m.desc.serial || `#${m.devId}`}? Do not unplug the meter during flashing.`,
      ok: m.desc.isBootloader ? 'Recover Firmware' : 'Flash Firmware',
      danger: true,
    });
    if (!ok) return;

    this._busy = true;
    this._bar.style.width = '5%';
    this._stateEl.textContent = `Staging ${this._fwName} to board (${STAGE_PATH})…`;
    this._dirty = true;
    try {
      const cipher = this._fw.trimmedCipher();
      const wr = await this.store.stageFirmwareBytes(STAGE_PATH, cipher);
      if (wr && wr.ok === false) throw new Error(wr.error || 'staging failed');

      this._bar.style.width = '20%';
      this._stateEl.textContent = 'Starting autonomous DFU on board…';
      await this.store.control(m.devId, 'dfu_start', {
        path: STAGE_PATH,
        size: this._fw.size,
        crc: this._fw.crc,
        version: this._fw.version,
        date: this._fw.date,
        model: this._fw.model || 'KM003C',
        recover: !!m.desc.isBootloader,
      });
      this._pollStatus(m.devId);
    } catch (e) {
      this._busy = false;
      this._bar.style.width = '0%';
      this._stateEl.textContent = `DFU failed: ${e.message}`;
      this._dirty = true;
    }
  }

  _pollStatus(devId) {
    clearInterval(this._pollTimer);
    this._pollTimer = setInterval(async () => {
      try {
        const s = await this.store.control(devId, 'dfu_status');
        const pct = Math.max(0, Math.min(100, Number(s?.pct ?? (s?.total ? (s.sent * 100) / s.total : 0))));
        this._bar.style.width = `${pct.toFixed(1)}%`;
        this._stateEl.textContent = `DFU ${s?.state || 'working'} — ${Math.round(pct)}%${s?.sent && s?.total ? ` (${kib(s.sent)} / ${kib(s.total)})` : ''}`;
        if (s?.state === 'done' || s?.result === 1) {
          clearInterval(this._pollTimer);
          this._pollTimer = null;
          this._busy = false;
          this._bar.style.width = '100%';
          this._stateEl.textContent = '✓ DFU complete — meter rebooting into new firmware.';
          toast('KM003C firmware flashed successfully');
          this.store.refreshAll();
          this._dirty = true;
        } else if (s?.state === 'error' || s?.result === 2) {
          clearInterval(this._pollTimer);
          this._pollTimer = null;
          this._busy = false;
          this._stateEl.textContent = `DFU error: ${s?.error || 'failed on board'} (meter remains in bootloader; retry or Boot App).`;
          this._dirty = true;
        }
      } catch {
        // Transient error during meter USB re-enumeration; keep polling
      }
    }, 450);
  }

  async _bootApp() {
    const m = this._selectedMeter();
    if (!m || this._busy) return;
    try {
      await this.store.control(m.devId, 'dfu_boot_app');
      this._stateEl.textContent = 'Sent bootloader cmd 0x08 (Boot App) — waiting for meter to re-enumerate…';
      toast('Sent Boot App recovery command');
      setTimeout(() => this.store.refreshAll(), 1500);
    } catch (e) {
      this._stateEl.textContent = `Boot App failed: ${e.message}`;
    }
  }

  onShow() { this._visible = true; this._dirty = true; }
  onHide() { this._visible = false; }

  render() {
    if (!this._visible || !this._dirty) return;
    this._dirty = false;

    const list = this._dfuMeters();
    const cur = this._selectedMeter();
    if (cur) this._devId = cur.devId;

    this._meterSel.replaceChildren(...(list.length
      ? list.map((m) => {
        const o = document.createElement('option');
        o.value = String(m.devId);
        o.textContent = `${m.desc.model}${m.desc.serial ? ` · ${m.desc.serial}` : ` #${m.devId}`}${m.desc.isBootloader ? ' [BOOTLOADER]' : ''}`;
        return o;
      })
      : [Object.assign(document.createElement('option'), { value: '', textContent: 'No DFU-capable meter' })]));
    if (cur) this._meterSel.value = String(cur.devId);

    this._bootBox.hidden = !cur?.desc.isBootloader;

    if (cur) {
      const gen = bootGen(cur.desc.hwVer);
      const genNote = gen === 'legacy'
        ? `legacy (max ${kib(LEGACY_APP_CEILING)})`
        : (gen === 'current' ? 'current (HW 2.4+)' : 'unknown');
      this._devDl.innerHTML =
        `<dt>Model</dt><dd>${cur.desc.model}</dd>`
        + `<dt>Serial</dt><dd>${cur.desc.serial || '—'}</dd>`
        + `<dt>Mode</dt><dd>${cur.desc.isBootloader ? 'DFU Bootloader' : 'Application'}</dd>`
        + `<dt>Firmware</dt><dd>${cur.desc.fwVer || '—'}</dd>`
        + `<dt>Hardware</dt><dd>${cur.desc.hwVer || '—'} (${genNote})</dd>`;
    } else {
      this._devDl.innerHTML = '<dt>Status</dt><dd class="dim">No DFU-capable meter connected.</dd>';
    }

    if (this._fw) {
      this._fwDl.innerHTML =
        `<dt>File</dt><dd>${this._fwName}</dd>`
        + `<dt>Model</dt><dd>${this._fw.model || '—'}</dd>`
        + `<dt>Version</dt><dd>${this._fw.version || '?'}${this._fw.date ? ` (${this._fw.date})` : ''}</dd>`
        + `<dt>Size / CRC</dt><dd>${kib(this._fw.size)} · 0x${this._fw.crc.toString(16).padStart(8, '0')}</dd>`;
    } else {
      this._fwDl.innerHTML = '<dt>File</dt><dd class="dim">No .mencrypt file selected.</dd>';
    }

    const compat = this._fw && cur ? checkFirmwareCompat(this._fw, cur.desc) : '';
    this._compatEl.textContent = compat;
    this._flashBtn.disabled = !cur || !this._fw || this._busy || !!compat;
    this._flashBtn.textContent = cur?.desc.isBootloader ? 'Recover Firmware…' : 'Flash Firmware…';
  }

  dispose() {
    this._visible = false;
    clearInterval(this._pollTimer);
    this._pollTimer = null;
    this._unsub?.();
  }
}
