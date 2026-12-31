// Shared Safe Protocol Trigger Window (`usb_meter.trigger`) for PDTEST & QCTEST.
// Every voltage-changing trigger action is gated behind BTGW's askConfirm high-voltage warning!

import { askConfirm, syncSelectOptions, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';

const QC_PROTOCOLS = [
  { id: 'qc2', label: 'QC 2.0', presets: [5000, 9000, 12000, 20000], stepMv: 0 },
  { id: 'qc3', label: 'QC 3.0', presets: [5000, 9000, 12000], stepMv: 200 },
  { id: 'fcp', label: 'Huawei FCP', presets: [5000, 9000, 12000], stepMv: 0 },
  { id: 'afc', label: 'Samsung AFC', presets: [5000, 9000, 12000], stepMv: 0 },
  { id: 'scp', label: 'Huawei SCP', presets: [5000, 9000, 10000], stepMv: 20 },
];

export class UsbMeterTriggerWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._dirty = true;
    this._devId = 0;
    this._pdos = [];
    this._pdStatus = '';
    this._qcStatus = '';

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-t-meter" aria-label="Trigger-capable meter"></select>
          <span class="um-spacer"></span>
          <span class="um-badge warn">High-Voltage Safety Gated</span>
        </div>
        <div class="um-body">
          <div class="um-warn-box">
            <div class="um-warn-title">⚠ Disconnect downstream devices before triggering voltages above 5 V</div>
            <div class="dim">Protocol triggers actively negotiate higher VBUS voltages (9 V – 48 V) on the USB bus. Every voltage request requires confirmation.</div>
          </div>

          <div class="um-sec um-pdtest-sec" hidden>
            <div class="um-sec-h">
              <h4>USB-PD Trigger / Monitor / E-Marker (PDTEST)</h4>
              <span class="um-spacer"></span>
              <span class="um-pdtest-st dim"></span>
            </div>
            <div class="um-row">
              <label>Mode
                <select class="um-pd-mode">
                  <option value="idle">Idle</option>
                  <option value="sniffer">Sniffer (passive)</option>
                  <option value="monitor">Monitor</option>
                  <option value="emarker">E-Marker Read</option>
                </select>
              </label>
              <button type="button" class="pane-btn um-pd-setmode">Set Mode</button>
              <button type="button" class="pane-btn um-pd-query">Query Source Caps</button>
              <button type="button" class="pane-btn um-pd-exit">Safe 5V / Exit</button>
            </div>
            <div class="um-pdo-list"></div>
            <div class="um-row">
              <label>PDO # <input type="number" class="um-pdo-idx" value="1" min="1" max="11" style="width:52px"></label>
              <label>Voltage (mV) <input type="number" class="um-pdo-mv" value="5000" min="3300" max="48000" step="20" style="width:76px"></label>
              <label>Current (mA) <input type="number" class="um-pdo-ma" value="3000" min="100" max="5000" step="50" style="width:72px"></label>
              <button type="button" class="pane-btn um-pdo-req">Request PDO…</button>
            </div>
          </div>

          <div class="um-sec um-qctest-sec" hidden>
            <div class="um-sec-h">
              <h4>Fast-Charge Trigger (QCTEST: QC2 / QC3 / FCP / AFC / SCP)</h4>
              <span class="um-spacer"></span>
              <span class="um-qctest-st dim"></span>
            </div>
            <div class="um-row">
              <label>Protocol <select class="um-qc-proto"></select></label>
              <button type="button" class="pane-btn um-qc-auto">Auto-Detect</button>
              <button type="button" class="pane-btn um-qc-exit">Exit to 5V</button>
            </div>
            <div class="um-row um-qc-presets"></div>
            <div class="um-row um-qc-step-row">
              <button type="button" class="pane-btn um-qc-dn">− Step</button>
              <button type="button" class="pane-btn um-qc-up">+ Step</button>
              <span class="um-qc-step-lbl dim"></span>
            </div>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._meterSel = q('.um-t-meter');
    this._pdSec = q('.um-pdtest-sec');
    this._pdSt = q('.um-pdtest-st');
    this._pdMode = q('.um-pd-mode');
    this._pdoList = q('.um-pdo-list');
    this._pdoIdx = q('.um-pdo-idx');
    this._pdoMv = q('.um-pdo-mv');
    this._pdoMa = q('.um-pdo-ma');
    this._qcSec = q('.um-qctest-sec');
    this._qcSt = q('.um-qctest-st');
    this._qcProto = q('.um-qc-proto');
    this._qcPresets = q('.um-qc-presets');
    this._qcStepRow = q('.um-qc-step-row');
    this._qcStepLbl = q('.um-qc-step-lbl');

    for (const p of QC_PROTOCOLS) {
      const o = document.createElement('option');
      o.value = p.id;
      o.textContent = p.label;
      this._qcProto.appendChild(o);
    }

    this._wireEvents(q);
    this._unsub = store.subscribe((reason) => {
      if (reason === 'samples' || reason === 'view-window' || reason === 'pd') return;
      this._dirty = true;
    });
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.TRIGGER, [
      { keys: 'H/J/K/L', label: 'controls & presets' },
      { keys: 'Space / Enter', label: 'request (confirm)' },
      { keys: 'Tab', label: 'step protocol / mode' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ]) || null;
  }

  _wireEvents(q) {
    this._meterSel.addEventListener('change', () => {
      this._devId = Number(this._meterSel.value) || 0;
      this._dirty = true;
    });
    q('.um-pd-setmode').addEventListener('click', () => this._pdSetMode());
    q('.um-pd-query').addEventListener('click', () => this._pdQuery());
    q('.um-pd-exit').addEventListener('click', () => this._pdSafeExit());
    q('.um-pdo-req').addEventListener('click', () => {
      this._requestPdo(Number(this._pdoIdx.value) || 1, Number(this._pdoMv.value) || 5000, Number(this._pdoMa.value) || 3000);
    });
    this._qcProto.addEventListener('change', () => this._paintQcPresets());
    q('.um-qc-auto').addEventListener('click', () => this._qcAutoDetect());
    q('.um-qc-exit').addEventListener('click', () => this._qcExit());
    q('.um-qc-dn').addEventListener('click', () => this._qcStep(-1));
    q('.um-qc-up').addEventListener('click', () => this._qcStep(1));
  }

  _capableMeters() {
    return [...this.store.meters.values()].filter((m) => m.desc.caps.pdtest || m.desc.caps.qctest);
  }

  _selectedMeter() {
    const list = this._capableMeters();
    return list.find((m) => m.devId === this._devId) || list[0] || null;
  }

  async _confirmVoltage(title, targetText) {
    return askConfirm(this.app, {
      title,
      message: `Confirm high-voltage trigger: ${targetText}. Ensure no 5 V-only device is connected downstream before proceeding.`,
      ok: 'Trigger Voltage',
      danger: true,
    });
  }

  async _pdSetMode() {
    const m = this._selectedMeter();
    if (!m) return;
    const mode = this._pdMode.value;
    if (mode === 'monitor' || mode === 'emarker') {
      const ok = await askConfirm(this.app, {
        title: `Enter PDTEST ${mode} mode?`,
        message: `Switching ${m.desc.model} to PDTEST "${mode}" actively interacts with the CC lines.`,
        ok: `Set ${mode}`,
        danger: true,
      });
      if (!ok) return;
    }
    try {
      const r = await this.store.control(m.devId, 'pdtest', { action: 'mode', mode });
      this._pdStatus = `Mode: ${r?.mode || mode}`;
      this._dirty = true;
    } catch (e) { toast(`PDTEST mode failed: ${e.message}`); }
  }

  async _pdQuery() {
    const m = this._selectedMeter();
    if (!m) return;
    try {
      const r = await this.store.control(m.devId, 'pdtest', { action: 'query' });
      this._pdos = Array.isArray(r?.pdos) ? r.pdos : [];
      this._pdStatus = `Found ${this._pdos.length} PDO(s)`;
      this._dirty = true;
    } catch (e) { toast(`PDTEST query failed: ${e.message}`); }
  }

  async _pdSafeExit() {
    const m = this._selectedMeter();
    if (!m) return;
    try {
      await this.store.control(m.devId, 'pdtest', { action: 'mode', mode: 'idle' });
      this._pdStatus = 'Returned to Idle (5 V safe)';
      this._dirty = true;
      toast('PDTEST returned to Idle');
    } catch (e) { toast(`PDTEST exit failed: ${e.message}`); }
  }

  async _requestPdo(pdoIdx, mv, ma) {
    const m = this._selectedMeter();
    if (!m) return;
    const volts = (mv / 1000).toFixed(2);
    const amps = (ma / 1000).toFixed(2);
    const ok = await this._confirmVoltage(
      `Request USB-PD ${volts} V?`,
      `PDO #${pdoIdx} at ${volts} V / ${amps} A on ${m.desc.model}`,
    );
    if (!ok) return;
    try {
      const r = await this.store.control(m.devId, 'pdtest', { action: 'request', pdo_idx: pdoIdx, mv, ma });
      this._pdStatus = `Requested PDO #${pdoIdx} (${volts} V / ${amps} A)${r?.accepted === false ? ' [rejected]' : ''}`;
      this._dirty = true;
    } catch (e) { toast(`PDO request failed: ${e.message}`); }
  }

  async _qcSelect(proto, mv) {
    const m = this._selectedMeter();
    if (!m) return;
    const volts = (mv / 1000).toFixed(2);
    if (mv > 5200) {
      const ok = await this._confirmVoltage(
        `Trigger ${proto.toUpperCase()} ${volts} V?`,
        `${proto.toUpperCase()} at ${volts} V on ${m.desc.model}`,
      );
      if (!ok) return;
    }
    try {
      await this.store.control(m.devId, 'qctest', { action: 'select', proto, mv });
      this._qcStatus = `${proto.toUpperCase()} → ${volts} V`;
      this._dirty = true;
    } catch (e) { toast(`QCTEST select failed: ${e.message}`); }
  }

  async _qcStep(dir) {
    const m = this._selectedMeter();
    if (!m) return;
    const proto = this._qcProto.value;
    if (dir > 0) {
      const ok = await this._confirmVoltage(
        `Step ${proto.toUpperCase()} Voltage Up?`,
        `Step up ${proto.toUpperCase()} output voltage on ${m.desc.model}`,
      );
      if (!ok) return;
    }
    try {
      const r = await this.store.control(m.devId, 'qctest', { action: 'step', proto, dir });
      this._qcStatus = `${proto.toUpperCase()} step ${dir > 0 ? '+' : '−'}${r?.mv ? ` (${(r.mv / 1000).toFixed(2)} V)` : ''}`;
      this._dirty = true;
    } catch (e) { toast(`QCTEST step failed: ${e.message}`); }
  }

  async _qcAutoDetect() {
    const m = this._selectedMeter();
    if (!m) return;
    const ok = await askConfirm(this.app, {
      title: 'Run Fast-Charge Auto-Detect?',
      message: `Auto-detect probes D+/D- and CC lines on ${m.desc.model} and may briefly raise VBUS voltage. Disconnect sensitive 5 V loads first.`,
      ok: 'Run Auto-Detect',
      danger: true,
    });
    if (!ok) return;
    try {
      const r = await this.store.control(m.devId, 'qctest', { action: 'auto' });
      const found = Array.isArray(r?.protocols) ? r.protocols.join(', ') : JSON.stringify(r);
      this._qcStatus = `Detected: ${found || 'none'}`;
      this._dirty = true;
    } catch (e) { toast(`Auto-detect failed: ${e.message}`); }
  }

  async _qcExit() {
    const m = this._selectedMeter();
    if (!m) return;
    try {
      await this.store.control(m.devId, 'qctest', { action: 'exit' });
      this._qcStatus = 'Exited fast-charge trigger (5 V)';
      this._dirty = true;
    } catch (e) { toast(`QCTEST exit failed: ${e.message}`); }
  }

  _paintQcPresets() {
    const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedMv = activeEl && this._qcPresets.contains?.(activeEl) ? activeEl.dataset?.qcMv : '';
    let restoreBtn = null;
    const spec = QC_PROTOCOLS.find((p) => p.id === this._qcProto.value) || QC_PROTOCOLS[0];
    this._qcPresets.replaceChildren(...spec.presets.map((mv) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'pane-btn';
      b.dataset.qcMv = String(mv);
      b.textContent = `${(mv / 1000).toFixed(0)} V`;
      b.addEventListener('click', () => this._qcSelect(spec.id, mv));
      if (focusedMv && String(mv) === String(focusedMv)) restoreBtn = b;
      return b;
    }));
    restoreBtn?.focus?.({ preventScroll: true });
    this._qcStepRow.hidden = spec.stepMv <= 0;
    this._qcStepLbl.textContent = spec.stepMv > 0 ? `${spec.stepMv} mV / step` : '';
  }

  onShow() { this._visible = true; this._dirty = true; }
  onHide() { this._visible = false; }

  render() {
    if (!this._visible || !this._dirty) return;
    this._dirty = false;
    const list = this._capableMeters();
    const cur = this._selectedMeter();
    if (cur) this._devId = cur.devId;

    syncSelectOptions(
      this._meterSel,
      list.length
        ? list.map((m) => ({
          value: String(m.devId),
          label: `${m.desc.model}${m.desc.serial ? ` · ${m.desc.serial}` : ` #${m.devId}`}`,
        }))
        : [{ value: '', label: 'No trigger-capable meter' }],
      cur ? String(cur.devId) : '',
    );

    this._pdSec.hidden = !cur?.desc.caps.pdtest;
    this._qcSec.hidden = !cur?.desc.caps.qctest;
    this._pdSt.textContent = this._pdStatus;
    this._qcSt.textContent = this._qcStatus;

    const activePdoEl = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedPdoPos = activePdoEl && this._pdoList.contains?.(activePdoEl) ? activePdoEl.dataset?.pdoPos : '';
    let restorePdoBtn = null;
    if (!this._pdos.length) {
      this._pdoList.innerHTML = '<div class="dim">Click "Query Source Caps" to inspect advertised PDOs.</div>';
    } else {
      this._pdoList.replaceChildren(...this._pdos.map((pdo, idx) => {
        const pos = pdo.pos ?? (idx + 1);
        const mv = pdo.max_mv ?? pdo.mv ?? 5000;
        const ma = pdo.max_ma ?? pdo.ma ?? 3000;
        const row = document.createElement('div');
        row.className = 'um-pdo-row';
        row.innerHTML = `<span class="um-badge">PDO ${pos}</span><span>${pdo.label || `${(mv / 1000).toFixed(2)} V / ${(ma / 1000).toFixed(2)} A`}</span><span class="um-spacer"></span><button type="button" class="pane-btn">Request…</button>`;
        const reqBtn = row.querySelector('button');
        reqBtn.dataset.pdoPos = String(pos);
        if (focusedPdoPos && String(pos) === String(focusedPdoPos)) restorePdoBtn = reqBtn;
        reqBtn.addEventListener('click', () => {
          this._pdoIdx.value = String(pos);
          this._pdoMv.value = String(mv);
          this._pdoMa.value = String(ma);
          this._requestPdo(pos, mv, ma);
        });
        return row;
      }));
      restorePdoBtn?.focus?.({ preventScroll: true });
    }

    this._paintQcPresets();
  }

  dispose() {
    this._visible = false;
    this._disposeHints?.();
    this._unsub?.();
  }
}
