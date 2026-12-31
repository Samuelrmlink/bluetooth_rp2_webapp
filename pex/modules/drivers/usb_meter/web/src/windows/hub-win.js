// Shared USB Meter Hub, Quick Launcher, KM001 5-ch Recorder, SD Log Manager & File Opener (`usb_meter`).

import { openCaptureFile, describeCapture, exportRingCsv } from '../capture.js';
import { importPdCsv } from '../pd-import.js';
import { downloadText } from '../pd-export.js';
import { PdRing, SampleRing } from '../ring.js';
import { decodeSampleBatch } from '../protocol.js';
import { askConfirm, syncSelectOptions, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';

function fmtBytes(n) {
  const v = Number(n) || 0;
  if (v >= 1048576) return `${(v / 1048576).toFixed(2)} MiB`;
  if (v >= 1024) return `${(v / 1024).toFixed(1)} KiB`;
  return `${v} B`;
}

function sourceLabel(s) {
  if (!s) return '(none)';
  if (s.kind === 'meter') {
    const tag = s.desc.isBootloader ? ' [BOOTLOADER]' : (s.desc.streaming ? ` ${s.desc.sps} SPS` : ' idle');
    return `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}${tag}`;
  }
  return `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`;
}

export class UsbMeterHubWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._dirty = true;
    this._lastReadoutAt = 0;
    this._recGroup = 0;
    this._recState = null;
    this._offlineEntries = [];
    this._offlineLoadedFor = 0;

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-src-pick" aria-label="Selected meter or capture"></select>
          <button type="button" class="pane-btn um-refresh">Refresh</button>
          <label class="um-vbus-wrap" hidden><input type="checkbox" class="um-vbus-sw"> VBUS 5V</label>
          <span class="um-spacer"></span>
          <span class="um-drivers um-row"></span>
          <span class="um-transport dim"></span>
        </div>
        <div class="um-body">
          <div class="um-sec um-summary-sec">
            <div class="um-sec-h">
              <span class="um-sum-title">No meter selected</span>
              <span class="um-sum-vals um-mono"></span>
              <span class="um-spacer"></span>
              <button type="button" class="pane-btn um-open-readout" hidden>Open Readout</button>
              <button type="button" class="pane-btn um-open-graph" hidden>Graph</button>
              <button type="button" class="pane-btn um-open-pd" hidden>USB-PD</button>
              <button type="button" class="pane-btn um-open-trig" hidden>Trigger</button>
              <button type="button" class="pane-btn um-open-dfu" hidden>DFU Flasher</button>
              <button type="button" class="pane-btn um-open-log">Logging…</button>
            </div>
          </div>

          <div class="um-sec um-ctrl-sec">
            <div class="um-sec-h">
              <h4>Connected Meters &amp; Stream Control</h4>
              <span class="um-spacer"></span>
              <button type="button" class="pane-btn um-reset-wh" title="Reset energy counter">Reset Wh</button>
            </div>
            <div class="um-list um-meter-list"></div>
            <div class="um-row um-stream-row">
              <label>Rate <select class="um-rate-sel"></select></label>
              <button type="button" class="pane-btn um-start-btn">Start</button>
              <button type="button" class="pane-btn um-stop-btn">Stop</button>
              <button type="button" class="um-badge um-pd-pill" hidden title="USB-PD sniffer status"></button>
              <button type="button" class="pane-btn um-usbreset-btn" title="USB bus reset (keeps meter running)">Reconnect</button>
              <button type="button" class="pane-btn um-reboot-btn" title="Restart meter firmware">Restart</button>
              <span class="um-ctrl-msg dim"></span>
            </div>
          </div>

          <div class="um-sec um-rec-sec" hidden>
            <div class="um-sec-h">
              <h4>On-Meter 5-Channel Recorder &amp; Counters</h4>
              <span class="um-spacer"></span>
              <button type="button" class="pane-btn um-rec-poll">Read Status</button>
            </div>
            <div class="um-rec-summary dim"></div>
            <table class="um-rec-grid">
              <thead><tr><th>Ch</th><th>Samples</th><th>mAh</th><th>mWh</th><th>State</th></tr></thead>
              <tbody class="um-rec-tbody"></tbody>
            </table>
            <div class="um-row">
              <label>Speed <select class="um-rec-speed"><option value="LOW">Low</option><option value="MEDIUM">Medium</option><option value="HIGH">High</option><option value="EXTREME">Extreme</option></select></label>
              <label>Interval (s) <input type="number" class="um-rec-int" min="0.5" max="72" step="0.5" value="3.6" style="width:62px"></label>
              <label>Start &gt; mA <input type="number" class="um-rec-on" min="0" max="5000" step="10" value="0" style="width:64px"></label>
              <label>Stop &lt; mA <input type="number" class="um-rec-off" min="0" max="5000" step="10" value="0" style="width:64px"></label>
              <label>Stop min <input type="number" class="um-rec-min" min="0" max="600" step="10" value="0" style="width:58px"></label>
              <button type="button" class="pane-btn um-rec-apply">Apply</button>
            </div>
            <div class="um-row">
              <button type="button" class="pane-btn um-rec-start">Start Recording</button>
              <button type="button" class="pane-btn um-rec-stop">Stop Recording</button>
              <button type="button" class="pane-btn um-rec-clear">Erase Channel</button>
              <button type="button" class="pane-btn um-rec-clear-all">Erase All</button>
            </div>
          </div>

          <div class="um-sec um-logs-sec">
            <div class="um-sec-h">
              <h4>SD Log Sessions, On-Meter Flash &amp; Local Captures</h4>
              <span class="um-spacer"></span>
              <button type="button" class="pane-btn um-open-file">Open CSV / .db / .sqlite…</button>
              <input type="file" class="um-file-in" hidden accept=".csv,.db,.sqlite,text/csv,application/vnd.sqlite3,application/x-sqlite3">
              <select class="um-exp-fmt" aria-label="Export format">
                <option value="neutral">Export CSV (Neutral)</option>
                <option value="powerz3">Export POWER-Z (KM003C)</option>
                <option value="powerz1">Export Power-Z (KM001)</option>
              </select>
              <button type="button" class="pane-btn um-export-btn">Export Current</button>
            </div>
            <div class="um-row um-sd-active-row">
              <span class="um-sd-active dim">SD Logger: idle</span>
              <span class="um-spacer"></span>
              <button type="button" class="pane-btn um-sd-rec-start" title="Start or resume SD recording">● Record</button>
              <button type="button" class="pane-btn um-sd-rec-pause" title="Pause SD recording (keeps same session)">Pause</button>
              <button type="button" class="pane-btn um-sd-rec-stop" title="Stop and finalize current SD session">Stop Rec</button>
            </div>
            <div class="um-row um-sd-cfg-row">
              <label><input type="checkbox" class="um-sd-autolog"> Auto-log SD</label>
              <label>Auto-start rate <select class="um-sd-rate">
                <option value="2">2 SPS</option>
                <option value="10" selected>10 SPS</option>
                <option value="50">50 SPS</option>
                <option value="1000">1000 SPS</option>
              </select></label>
              <label>Max (MB) <input type="number" class="um-sd-quota" value="100" min="1" max="32000" style="width:68px"></label>
              <label>Keep free (%) <input type="number" class="um-sd-minfree" value="5" min="1" max="50" style="width:52px"></label>
              <button type="button" class="pane-btn um-sd-cfg-apply">Apply</button>
              <button type="button" class="pane-btn um-sd-scan">Rescan SD</button>
            </div>
            <div class="um-list um-sd-list"></div>
            <div class="um-offline-wrap" hidden>
              <div class="um-row" style="margin-top:4px">
                <span class="dim">On-Meter Flash Recordings</span>
                <button type="button" class="pane-btn um-off-ref">Read Meter Flash</button>
              </div>
              <div class="um-list um-off-list"></div>
            </div>
            <div class="um-file-status dim"></div>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._srcPick = q('.um-src-pick');
    this._vbusWrap = q('.um-vbus-wrap');
    this._vbusSw = q('.um-vbus-sw');
    this._driversEl = q('.um-drivers');
    this._transportEl = q('.um-transport');
    this._sumTitle = q('.um-sum-title');
    this._sumVals = q('.um-sum-vals');
    this._openReadout = q('.um-open-readout');
    this._openLog = q('.um-open-log');
    this._meterList = q('.um-meter-list');
    this._rateSel = q('.um-rate-sel');
    this._startBtn = q('.um-start-btn');
    this._stopBtn = q('.um-stop-btn');
    this._pdPill = q('.um-pd-pill');
    this._usbResetBtn = q('.um-usbreset-btn');
    this._rebootBtn = q('.um-reboot-btn');
    this._ctrlMsg = q('.um-ctrl-msg');
    this._openGraph = q('.um-open-graph');
    this._openPd = q('.um-open-pd');
    this._openTrig = q('.um-open-trig');
    this._openDfu = q('.um-open-dfu');

    this._recSec = q('.um-rec-sec');
    this._recSummary = q('.um-rec-summary');
    this._recTbody = q('.um-rec-tbody');
    this._recSpeed = q('.um-rec-speed');
    this._recInt = q('.um-rec-int');
    this._recOn = q('.um-rec-on');
    this._recOff = q('.um-rec-off');
    this._recMin = q('.um-rec-min');

    this._sdActive = q('.um-sd-active');
    this._sdRecStart = q('.um-sd-rec-start');
    this._sdRecPause = q('.um-sd-rec-pause');
    this._sdRecStop = q('.um-sd-rec-stop');
    this._sdAutoLog = q('.um-sd-autolog');
    this._sdRate = q('.um-sd-rate');
    this._sdQuota = q('.um-sd-quota');
    this._sdMinFree = q('.um-sd-minfree');
    this._sdList = q('.um-sd-list');
    this._offWrap = q('.um-offline-wrap');
    this._offList = q('.um-off-list');
    this._fileIn = q('.um-file-in');
    this._expFmt = q('.um-exp-fmt');
    this._fileStatus = q('.um-file-status');

    this._wireEvents(q);
    this._unsub = store.subscribe((reason) => {
      if (reason === 'samples') {
        this._samplesDirty = true;
      } else {
        this._dirty = true;
        if (this._visible) this._syncLease();
      }
    });
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.HUB, [
      { keys: 'H/J/K/L', label: 'controls & rows' },
      { keys: 'Space / Enter', label: 'select / press' },
      { keys: 'Tab', label: 'step dropdowns' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ]) || null;
  }

  _wireEvents(q) {
    this._srcPick.addEventListener('change', () => {
      this.store.selectSource(this._srcPick.value);
      this._syncLease();
    });
    q('.um-refresh').addEventListener('click', () => this.store.refreshAll());
    this._vbusSw.addEventListener('change', async () => {
      const wantOn = this._vbusSw.checked;
      if (!wantOn) {
        const ok = await askConfirm(this.app, {
          title: 'Disable USB Host VBUS 5V?',
          message: 'Turning off VBUS 5V will cut power to all connected USB meters on the host port.',
          ok: 'Turn off 5V',
          danger: true,
        });
        if (!ok) { this._vbusSw.checked = true; return; }
      }
      try {
        await this.store.setVbus(wantOn);
        toast(wantOn ? 'USB VBUS 5V enabled' : 'USB VBUS 5V disabled');
      } catch (e) {
        this._vbusSw.checked = !wantOn;
        toast(`VBUS error: ${e.message}`);
      }
    });

    q('.um-reset-wh').addEventListener('click', () => this._meterCmd('energy_reset'));
    this._startBtn.addEventListener('click', () => {
      const src = this._activeMeter();
      const selSps = Number(this._rateSel.value);
      const sps = (Number.isFinite(selSps) && selSps > 0) ? selSps : (src?.desc?.sps || 10);
      this._meterCmd('start', { sps });
    });
    this._stopBtn.addEventListener('click', () => this._meterCmd('stop'));
    this._rateSel.addEventListener('change', () => {
      const src = this._activeMeter();
      if (!src || src.desc.isBootloader) return;
      const sps = Number(this._rateSel.value);
      if (!Number.isFinite(sps) || sps <= 0) return;
      this._meterCmd('set_rate', { sps });
    });
    this._pdPill.addEventListener('click', () => {
      const src = this._activeMeter();
      if (!src || src.desc.isBootloader || !src.desc.caps.pd || src.desc.pdOn) return;
      this._meterCmd('pd_enable', { enable: true });
    });
    this._usbResetBtn.addEventListener('click', () => this._meterCmd('usb_reset'));
    this._rebootBtn.addEventListener('click', async () => {
      const ok = await askConfirm(this.app, {
        title: 'Restart Meter Firmware?',
        message: 'This restarts the selected USB meter over USB. Any active recording on the meter will reset.',
        ok: 'Restart',
        danger: true,
      });
      if (ok) this._meterCmd('reboot');
    });

    this._openReadout.addEventListener('click', () => this.app.show?.(WIN_IDS.READOUT));
    this._openGraph.addEventListener('click', () => this.app.show?.(WIN_IDS.GRAPH));
    this._openPd.addEventListener('click', () => this.app.show?.(WIN_IDS.PD));
    this._openTrig.addEventListener('click', () => this.app.show?.(WIN_IDS.TRIGGER));
    this._openDfu.addEventListener('click', () => this.app.show?.(WIN_IDS.FLASHER));
    this._openLog.addEventListener('click', () => this.store.openLogDialog(this.store.getSource()));

    // KM001 5-ch recorder controls
    q('.um-rec-poll').addEventListener('click', () => this._pollRecorder());
    this._recSpeed.addEventListener('change', () => this._recCmd('speed', { speed: this._recSpeed.value }));
    q('.um-rec-apply').addEventListener('click', () => this._recCmd('record_cfg', {
      interval_s: Number(this._recInt.value) || 3.6,
      autorun_ma: Number(this._recOn.value) || 0,
      autostop_ma: Number(this._recOff.value) || 0,
      stoptime_min: Number(this._recMin.value) || 0,
    }));
    q('.um-rec-start').addEventListener('click', () => this._recCmd('record_start', { group: this._recGroup }));
    q('.um-rec-stop').addEventListener('click', () => this._recCmd('record_stop'));
    q('.um-rec-clear').addEventListener('click', async () => {
      const ok = await askConfirm(this.app, {
        title: `Erase Channel ${this._recGroup + 1}?`,
        message: `Erase on-meter recording channel ${this._recGroup + 1} and its mAh/mWh totals? This cannot be undone.`,
        ok: 'Erase channel',
        danger: true,
      });
      if (ok) this._recCmd('record_clear', { group: this._recGroup });
    });
    q('.um-rec-clear-all').addEventListener('click', async () => {
      const ok = await askConfirm(this.app, {
        title: 'Erase All Recorder Channels?',
        message: 'Erase all 5 channels and energy counters on the meter? This cannot be undone.',
        ok: 'Erase all',
        danger: true,
      });
      if (ok) this._recCmd('record_clear_all');
    });

    // SD Log recording start/pause/resume/stop, config & scan
    const doRecAct = async (action) => {
      const m = this._activeMeter();
      if (!m) return;
      try {
        await this.store.logControl(m.devId, action);
        toast(`SD recording: ${action}`);
      } catch (e) { toast(`SD recording failed: ${e.message}`); }
    };
    this._sdRecStart.addEventListener('click', () => {
      const m = this._activeMeter();
      doRecAct(m?.desc.recState === 'paused' ? 'resume' : 'start');
    });
    this._sdRecPause.addEventListener('click', () => doRecAct('pause'));
    this._sdRecStop.addEventListener('click', () => doRecAct('stop'));

    q('.um-sd-cfg-apply').addEventListener('click', async () => {
      try {
        const maxMb = Number(this._sdQuota.value) || 100;
        const minFree = Math.max(1, Math.min(50, Number(this._sdMinFree.value) || 5));
        const defaultSps = Number(this._sdRate.value) || 10;
        await this.store.logConfig({
          auto_log: this._sdAutoLog.checked,
          default_sps: defaultSps,
          quota_mb: maxMb,
          max_mb: maxMb,
          min_free_pct: minFree,
        });
        toast('SD log config updated');
        this.store.refreshAll();
      } catch (e) { toast(`SD config failed: ${e.message}`); }
    });
    q('.um-sd-scan').addEventListener('click', () => this.store.refreshSdLogs(true));
    q('.um-off-ref').addEventListener('click', () => this._pollOfflineFlash());

    q('.um-open-file').addEventListener('click', () => this._fileIn.click());
    this._fileIn.addEventListener('change', () => this._onLocalFile());
    q('.um-export-btn').addEventListener('click', () => this._exportCurrent());
  }

  _activeMeter() {
    const s = this.store.getSource();
    return s && s.kind === 'meter' ? s : null;
  }

  async _meterCmd(cmd, extra = {}) {
    const m = this._activeMeter();
    if (!m) return;
    this._ctrlMsg.textContent = '';
    try {
      await this.store.control(m.devId, cmd, extra);
      this._ctrlMsg.textContent = `✓ ${cmd}`;
      this.store.refreshAll();
    } catch (e) {
      this._ctrlMsg.textContent = `err: ${e.message}`;
    }
  }

  async _recCmd(cmd, extra = {}) {
    const m = this._activeMeter();
    if (!m) return;
    try {
      const r = await this.store.control(m.devId, cmd, extra);
      if (r && typeof r === 'object') this._recState = r;
      toast(`Recorder ${cmd} OK`);
      this._dirty = true;
    } catch (e) {
      toast(`Recorder ${cmd}: ${e.message}`);
    }
  }

  async _pollRecorder() {
    const m = this._activeMeter();
    if (!m) return;
    try {
      const r = await this.store.control(m.devId, 'counters');
      this._recState = r || null;
      this._dirty = true;
    } catch (e) {
      this._recSummary.textContent = `Read failed: ${e.message}`;
    }
  }

  async _pollOfflineFlash() {
    const m = this._activeMeter();
    if (!m) return;
    try {
      const r = await this.store.control(m.devId, 'offline_list');
      this._offlineEntries = Array.isArray(r?.entries) ? r.entries : [];
      this._offlineLoadedFor = m.devId;
      this._dirty = true;
    } catch (e) {
      toast(`Flash list failed: ${e.message}`);
    }
  }

  async _loadOfflineFlashEntry(entry) {
    const m = this._activeMeter();
    if (!m) return;
    this._fileStatus.textContent = `Reading on-meter recording "${entry.name || entry.id}"…`;
    try {
      const r = await this.store.control(m.devId, 'offline_read', { id: entry.id ?? entry.index, offset: 0, count: entry.points || 4000 });
      const batch = decodeSampleBatch(r, m.desc.channels);
      const ring = new SampleRing(m.desc.channels, Math.max(64, batch.length));
      ring.mergeSortedBatch(batch);
      this.store.addOfflineCapture({
        id: `flash:${m.devId}:${entry.id ?? entry.index}`,
        name: `${m.desc.model} Flash #${(entry.id ?? entry.index) + 1}`,
        ring,
        channels: m.desc.channels,
        meta: { model: m.desc.model, name: entry.name || `Recording ${entry.id}` },
      });
      this._fileStatus.textContent = `Loaded ${ring.n} samples from meter flash.`;
      this.app.show?.(WIN_IDS.GRAPH);
    } catch (e) {
      this._fileStatus.textContent = `Flash read failed: ${e.message}`;
    }
  }

  async _onLocalFile() {
    const file = this._fileIn.files?.[0];
    this._fileIn.value = '';
    if (!file) return;
    this._fileStatus.textContent = `Opening ${file.name}…`;
    try {
      const cap = await openCaptureFile(file);
      this.store.addOfflineCapture({
        id: `offline:${file.name}:${Date.now()}`,
        name: cap.meta?.name || file.name,
        ring: cap.ring,
        channels: cap.channels || cap.ring.channels,
        pd: cap.pd,
        meta: cap.meta,
      });
      this._fileStatus.textContent = `Opened ${describeCapture(cap, file.name)}`;
      this.app.show?.(WIN_IDS.GRAPH);
    } catch (e) {
      // Fallback: check if it is a PD events CSV
      if (/\.csv$/i.test(file.name)) {
        try {
          const text = await file.text();
          const imp = importPdCsv(text);
          if (imp.ok && imp.events.length) {
            const pd = new PdRing(Math.max(64, imp.events.length));
            for (const ev of imp.events) pd.push(ev);
            this.store.addOfflineCapture({
              id: `offline-pd:${file.name}:${Date.now()}`,
              name: file.name,
              pd,
              meta: { model: 'PD CSV', name: file.name },
            });
            this._fileStatus.textContent = `Imported ${imp.events.length} PD events from ${file.name}`;
            this.app.show?.(WIN_IDS.PD);
            return;
          }
        } catch {}
      }
      this._fileStatus.textContent = `Open failed: ${e.message}`;
    }
  }

  _exportCurrent() {
    const src = this.store.getSource();
    if (!src || !src.ring || src.ring.n === 0) {
      toast('No samples to export');
      return;
    }
    const fmt = this._expFmt.value || 'neutral';
    const csv = exportRingCsv(src.ring, {
      format: fmt,
      model: src.desc?.model || 'USB-Meter',
      name: src.name || src.desc?.serial || 'capture',
      captureT0Us: src.captureT0Us,
    });
    const base = (src.name || src.desc?.serial || 'meter').replace(/[^A-Za-z0-9_-]/g, '_');
    downloadText(`${base}-${fmt}.csv`, csv, 'text/csv');
    toast(`Exported ${src.ring.n} samples`);
  }

  _syncLease() {
    const m = this._activeMeter();
    if (this._visible && m) {
      this.store.acquireLease('hub', m.devId, { wantPd: false });
    } else {
      this.store.releaseLease('hub');
    }
  }

  onShow() {
    this._visible = true;
    this._dirty = true;
    this.store.refreshAll();
    this._syncLease();
  }

  onHide() {
    this._visible = false;
    this.store.releaseLease('hub');
  }

  onConnect() {
    this.store.refreshAll();
    if (this._visible) this._syncLease();
  }

  render() {
    if (!this._visible) return;
    const now = typeof performance !== 'undefined' ? performance.now() : Date.now();
    if (this._samplesDirty && now - this._lastReadoutAt >= 180) {
      this._samplesDirty = false;
      this._lastReadoutAt = now;
      this._paintSummary(this.store.getSource());
    }
    if (!this._dirty) return;
    this._dirty = false;
    this._paint();
  }

  _paintSummary(cur) {
    if (!cur) {
      this._sumTitle.textContent = 'No meter connected';
      this._sumVals.textContent = '';
      return;
    }
    this._sumTitle.textContent = sourceLabel(cur);
    const ring = cur.ring;
    const idx = ring && ring.n > 0 ? ring.latestPhysIdx() : -1;
    if (idx >= 0 && ring.vbusIdx >= 0 && ring.ibusIdx >= 0) {
      const v = ring.valueAt(ring.vbusIdx, idx);
      const a = ring.valueAt(ring.ibusIdx, idx);
      const w = v * a;
      const wh = ((cur.desc?.energyNwh ?? ring.energyNwh[idx]) || 0) * 1e-9;
      const drops = cur.desc?.liveDrops > 0 ? ` · ${cur.desc.liveDrops} drops` : '';
      this._sumVals.textContent = `${v.toFixed(4)} V · ${a >= 0 ? '+' : ''}${a.toFixed(4)} A · ${w.toFixed(3)} W · ${wh.toFixed(3)} Wh${drops}`;
    } else {
      this._sumVals.textContent = cur.kind === 'meter' && cur.desc.isBootloader ? 'DFU Bootloader mode' : 'Waiting for samples…';
    }
  }

  _paint() {
    const sources = this.store.allSources();
    const cur = this.store.getSource();

    // Source dropdown (preserve open native dropdown across live updates)
    syncSelectOptions(
      this._srcPick,
      sources.length
        ? sources.map((s) => ({ value: s.id, label: sourceLabel(s) }))
        : [{ value: '', label: 'No meters attached' }],
      cur ? cur.id : '',
    );

    // Host VBUS & drivers & transport badge
    this._vbusWrap.hidden = !this.store.host.vbus_ctrl;
    this._vbusSw.checked = !!this.store.host.vbus_on;
    this._driversEl.replaceChildren(...this.store.drivers.map((d) => {
      const sp = document.createElement('span');
      const name = typeof d === 'string' ? d : (d.name || d.module || '?');
      const state = typeof d === 'object' ? (d.state || (d.loaded ? 'loaded' : 'idle')) : 'loaded';
      sp.className = `um-badge${state === 'running' || state === 'loaded' ? ' ok' : ''}`;
      sp.textContent = `${name}`;
      sp.title = `Driver PEX: ${name} (${state})`;
      return sp;
    }));
    const pol = cur?.kind === 'meter' ? this.store.transportPolicyFor(cur.devId) : null;
    this._transportEl.textContent = pol
      ? `${pol.transport.toUpperCase()} · max ${pol.maxSps} SPS`
      : this.store.transport.toUpperCase();

    // Quick-open companion window buttons
    this._openReadout.hidden = !this.store.wantReadoutWindow();
    this._openGraph.hidden = !this.store.wantGraphWindow();
    this._openPd.hidden = !this.store.wantPdWindow();
    this._openTrig.hidden = !this.store.wantTriggerWindow();
    this._openDfu.hidden = !this.store.wantFlasherWindow();

    // Compact active meter summary
    this._paintSummary(cur);

    // Connected meters roster (keyboard focusable + preserves focus across live re-renders)
    const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedMeterId = activeEl && this._meterList.contains?.(activeEl)
      ? (activeEl.dataset?.meterId || activeEl.closest?.('[data-meter-id]')?.dataset?.meterId || '')
      : '';
    const meters = [...this.store.meters.values()];
    if (!meters.length) {
      this._meterList.innerHTML = '<div class="dim" style="padding:6px 8px">No USB meters connected. Plug a supported meter into the USB Host port or open a local CSV/.db/.sqlite file below.</div>';
    } else {
      let restoreMeterRow = null;
      this._meterList.replaceChildren(...meters.map((m) => {
        const row = document.createElement('div');
        const isSel = cur?.id === m.id;
        row.className = `um-item${isSel ? ' sel' : ''}`;
        row.tabIndex = 0;
        row.setAttribute('role', 'option');
        row.setAttribute('aria-selected', isSel ? 'true' : 'false');
        row.dataset.meterId = m.id;
        const badge = m.desc.isBootloader
          ? '<span class="um-badge warn">bootloader</span>'
          : (m.desc.streaming ? `<span class="um-badge ok">${m.desc.sps} SPS</span>` : '<span class="um-badge">idle</span>');
        row.innerHTML =
          `<b>${m.desc.model}</b>`
          + `<span class="um-mono dim">${m.desc.serial || `#${m.devId}`}</span>`
          + `<span class="dim">${m.desc.fwVer ? `fw ${m.desc.fwVer}` : ''}${m.desc.hwVer ? ` hw ${m.desc.hwVer}` : ''}</span>`
          + `<span class="um-spacer"></span>`
          + `${badge}`;
        const selectMeter = () => {
          this.store.selectSource(m.id);
          this._syncLease();
        };
        row.addEventListener('click', selectMeter);
        row.addEventListener('keydown', (e) => {
          if (e.code === 'Space' || e.code === 'Enter' || e.key === ' ' || e.key === 'Enter') {
            e.preventDefault();
            selectMeter();
          }
        });
        if (focusedMeterId && m.id === focusedMeterId) restoreMeterRow = row;
        return row;
      }));
      restoreMeterRow?.focus?.({ preventScroll: true });
    }

    // Stream controls for active meter
    const m = this._activeMeter();
    const hasMeter = !!m && !m.desc.isBootloader;
    this._rateSel.disabled = !hasMeter;
    this._startBtn.disabled = !hasMeter || m.desc.streaming;
    this._stopBtn.disabled = !hasMeter || !m.desc.streaming;
    const showPdPill = hasMeter && !!m.desc.caps.pd;
    this._pdPill.hidden = !showPdPill;
    if (showPdPill) {
      if (m.desc.pdOn) {
        this._pdPill.textContent = 'PD Sniffer: ON';
        this._pdPill.className = 'um-badge ok um-pd-pill';
        this._pdPill.disabled = true;
        this._pdPill.title = 'USB-PD sniffer is active (always on)';
      } else {
        this._pdPill.textContent = 'PD Sniffer: Arming…';
        this._pdPill.className = 'um-badge warn um-pd-pill is-retry';
        this._pdPill.disabled = false;
        this._pdPill.title = 'USB-PD sniffer is arming — click to retry';
      }
    }
    this._usbResetBtn.disabled = !hasMeter;
    this._rebootBtn.hidden = !hasMeter || !m.desc.caps.reboot;
    if (m) {
      const rates = m.desc.rates.length ? m.desc.rates : [2, 10, 50, 1000];
      const rateFocused = typeof document !== 'undefined' && document.activeElement === this._rateSel;
      if (!rateFocused) {
        const curRates = [...this._rateSel.options].map((o) => Number(o.value));
        if (curRates.length !== rates.length || curRates.some((v, i) => v !== rates[i])) {
          this._rateSel.replaceChildren(...rates.map((r) => {
            const o = document.createElement('option');
            o.value = String(r);
            o.textContent = `${r} SPS`;
            return o;
          }));
        }
        const wantRate = String(m.desc.sps || rates[0]);
        if (this._rateSel.value !== wantRate) this._rateSel.value = wantRate;
      }
    }

    // KM001 5-ch recorder section
    const showRec = !!m && (m.desc.caps.record || m.desc.caps.counters || m.desc.caps.reccfg || m.desc.caps.speed);
    this._recSec.hidden = !showRec;
    if (showRec) this._paintRecorder(m);

    // SD Log sessions + open local captures
    this._paintSdLogs();

    // On-meter flash recordings
    const showOff = !!m && !!m.desc.caps.offline;
    this._offWrap.hidden = !showOff;
    if (showOff) this._paintOfflineFlash(m);
  }

  _paintRecorder(m) {
    const st = this._recState;
    this._recSummary.textContent = st
      ? `Active ch: ${(st.active_group ?? 0) + 1} · ${st.recording ? 'RECORDING' : 'idle'} · speed ${st.speed || '?'}`
      : `${m.desc.model} (${m.desc.groups || 5} channels) — click Read Status to fetch counters.`;
    const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedGrp = activeEl && this._recTbody.contains?.(activeEl)
      ? activeEl.dataset?.recGroup
      : undefined;
    let restoreRow = null;
    const groups = Array.isArray(st?.groups) ? st.groups : Array.from({ length: m.desc.groups || 5 }, (_, i) => ({
      group: i, points: 0, mah: 0, mwh: 0, active: false,
    }));
    this._recTbody.replaceChildren(...groups.map((g, idx) => {
      const tr = document.createElement('tr');
      const isSel = idx === this._recGroup;
      if (isSel) tr.className = 'sel';
      tr.tabIndex = 0;
      tr.setAttribute('aria-selected', isSel ? 'true' : 'false');
      tr.dataset.recGroup = String(idx);
      tr.style.cursor = 'pointer';
      tr.innerHTML = `<td>Ch ${idx + 1}</td><td>${g.points ?? 0}</td><td>${Number(g.mah ?? 0).toFixed(2)}</td><td>${Number(g.mwh ?? 0).toFixed(2)}</td><td>${g.recording ? 'REC' : (g.active ? 'active' : '—')}</td>`;
      const pick = () => { this._recGroup = idx; this._dirty = true; };
      tr.addEventListener('click', pick);
      tr.addEventListener('keydown', (e) => {
        if (e.code === 'Space' || e.code === 'Enter' || e.key === ' ' || e.key === 'Enter') {
          e.preventDefault();
          pick();
        }
      });
      if (focusedGrp !== undefined && String(idx) === String(focusedGrp)) restoreRow = tr;
      return tr;
    }));
    restoreRow?.focus?.({ preventScroll: true });
  }

  _paintSdLogs() {
    const sd = this.store.sdInfo;
    const m = this._activeMeter();
    const rs = m?.desc.recState || sd.rec_state || 'stopped';
    const rsLbl = rs === 'recording' ? 'REC' : rs === 'paused' ? 'PAUSED' : 'STOPPED';
    this._sdActive.textContent = `SD (${sd.state || 'none'}) · ${rsLbl} · ${fmtBytes(sd.used_bytes)} used / ${fmtBytes(sd.free_bytes)} free · ${sd.sessions || 0} sessions`;
    const hasMeter = !!m && !m.desc.isBootloader;
    this._sdRecStart.disabled = !hasMeter || rs === 'recording';
    this._sdRecStart.textContent = rs === 'paused' ? '▶ Resume' : '● Record';
    this._sdRecPause.disabled = !hasMeter || rs !== 'recording';
    this._sdRecStop.disabled = !hasMeter || rs === 'stopped';
    this._sdAutoLog.checked = !!sd.auto_log;
    if (document.activeElement !== this._sdRate) {
      const baseRates = m?.desc?.rates?.length ? [...m.desc.rates] : [2, 10, 50, 1000];
      const defSps = Number(sd.default_sps) || 10;
      if (!baseRates.includes(defSps)) baseRates.push(defSps);
      baseRates.sort((a, b) => a - b);
      const curOpts = [...(this._sdRate.options || [])].map((o) => Number(o.value));
      if (curOpts.length !== baseRates.length || curOpts.some((v, i) => v !== baseRates[i])) {
        this._sdRate.replaceChildren(...baseRates.map((r) => {
          const o = document.createElement('option');
          o.value = String(r);
          o.textContent = `${r} SPS`;
          return o;
        }));
      }
      const wantSps = String(defSps);
      if (this._sdRate.value !== wantSps) this._sdRate.value = wantSps;
    }
    if (document.activeElement !== this._sdQuota && (sd.max_mb || sd.quota_mb)) {
      this._sdQuota.value = String(sd.max_mb || sd.quota_mb);
    }
    if (document.activeElement !== this._sdMinFree && sd.min_free_pct !== undefined) {
      this._sdMinFree.value = String(sd.min_free_pct);
    }

    const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
    const focusedSdKey = activeEl && this._sdList.contains?.(activeEl)
      ? (activeEl.dataset?.focusKey || '')
      : '';
    let restoreSdEl = null;

    const rows = [];
    for (const s of this.store.sdLogs.sessions) {
      const div = document.createElement('div');
      div.className = 'um-item';
      const label = `${s.model || s.serial || 'Meter'} · ${s.session_id}`;
      div.innerHTML =
        `<span class="um-badge${s.active ? ' ok' : ''}">${s.active ? 'LIVE' : (s.source || 'sd')}</span>`
        + `<span class="um-mono">${label}</span>`
        + `<span class="dim">${s.samples || 0} pts · ${fmtBytes(s.mlog_bytes)}${s.has_pd ? ' · PD' : ''}</span>`
        + `<span class="um-spacer"></span>`
        + `<button type="button" class="pane-btn um-sd-open">Open</button>`
        + (s.active ? '' : '<button type="button" class="pane-btn um-sd-del">Delete</button>');
      const openBtn = div.querySelector('.um-sd-open');
      if (openBtn) {
        openBtn.dataset.focusKey = `sd-open:${s.serial}:${s.session_id}`;
        if (focusedSdKey && openBtn.dataset.focusKey === focusedSdKey) restoreSdEl = openBtn;
        openBtn.addEventListener('click', async (e) => {
          e.stopPropagation();
          try {
            await this.store.openSdSession(s);
            this.app.show?.(WIN_IDS.GRAPH);
          } catch (err) { toast(`Open SD log failed: ${err.message}`); }
        });
      }
      const delBtn = div.querySelector('.um-sd-del');
      if (delBtn) {
        delBtn.dataset.focusKey = `sd-del:${s.serial}:${s.session_id}`;
        if (focusedSdKey && delBtn.dataset.focusKey === focusedSdKey) restoreSdEl = delBtn;
        delBtn.addEventListener('click', async (e) => {
          e.stopPropagation();
          const ok = await askConfirm(this.app, {
            title: 'Delete SD Log?',
            message: `Delete session "${s.session_id}" (${s.serial}) from the SD card?`,
            ok: 'Delete',
            danger: true,
          });
          if (!ok) return;
          try {
            await this.store.logDelete(s.serial, s.session_id, s.source || 'sd');
            this.store.refreshSdLogs(true);
          } catch (err) { toast(`Delete failed: ${err.message}`); }
        });
      }
      rows.push(div);
    }

    for (const off of this.store.offlineSessions.values()) {
      const div = document.createElement('div');
      div.className = `um-item${this.store.selectedSourceId === off.id ? ' sel' : ''}`;
      div.innerHTML =
        `<span class="um-badge">${off.kind === 'sd' ? 'SD' : 'FILE'}</span>`
        + `<span class="um-mono">${off.name}</span>`
        + `<span class="dim">${off.ring.n} pts${off.pdRing?.n ? ` · ${off.pdRing.n} PD` : ''}</span>`
        + `<span class="um-spacer"></span>`
        + `<button type="button" class="pane-btn um-off-show">View</button>`
        + `<button type="button" class="pane-btn um-off-close">&times;</button>`;
      const showBtn = div.querySelector('.um-off-show');
      if (showBtn) {
        showBtn.dataset.focusKey = `off-show:${off.id}`;
        if (focusedSdKey && showBtn.dataset.focusKey === focusedSdKey) restoreSdEl = showBtn;
        showBtn.addEventListener('click', (e) => {
          e.stopPropagation();
          this.store.selectSource(off.id);
          this.app.show?.(WIN_IDS.GRAPH);
        });
      }
      const closeBtn = div.querySelector('.um-off-close');
      if (closeBtn) {
        closeBtn.dataset.focusKey = `off-close:${off.id}`;
        if (focusedSdKey && closeBtn.dataset.focusKey === focusedSdKey) restoreSdEl = closeBtn;
        closeBtn.addEventListener('click', (e) => {
          e.stopPropagation();
          this.store.removeOfflineSession(off.id);
        });
      }
      rows.push(div);
    }

    if (!rows.length) {
      this._sdList.innerHTML = '<div class="dim" style="padding:6px 8px">No SD log sessions or local captures opened.</div>';
    } else {
      this._sdList.replaceChildren(...rows);
      restoreSdEl?.focus?.({ preventScroll: true });
    }
  }

  _paintOfflineFlash(m) {
    if (this._offlineLoadedFor !== m.devId) {
      this._offList.innerHTML = '<div class="dim" style="padding:5px 8px">Click "Read Meter Flash" to list on-meter recordings.</div>';
      return;
    }
    if (!this._offlineEntries.length) {
      this._offList.innerHTML = '<div class="dim" style="padding:5px 8px">No recordings stored in meter flash.</div>';
      return;
    }
    this._offList.replaceChildren(...this._offlineEntries.map((ent) => {
      const div = document.createElement('div');
      div.className = 'um-item';
      div.innerHTML =
        `<span class="um-mono">${ent.name || `Recording #${(ent.id ?? ent.index) + 1}`}</span>`
        + `<span class="dim">${ent.points || 0} pts</span>`
        + `<span class="um-spacer"></span>`
        + `<button type="button" class="pane-btn um-fl-open">Open in Graph</button>`
        + (m.desc.caps.offdel ? '<button type="button" class="pane-btn um-fl-del">Delete</button>' : '');
      div.querySelector('.um-fl-open').addEventListener('click', () => this._loadOfflineFlashEntry(ent));
      div.querySelector('.um-fl-del')?.addEventListener('click', async () => {
        const ok = await askConfirm(this.app, {
          title: 'Delete On-Meter Recording?',
          message: `Erase "${ent.name || ent.id}" from the meter's internal flash?`,
          ok: 'Delete',
          danger: true,
        });
        if (!ok) return;
        try {
          await this.store.control(m.devId, 'offline_del', { id: ent.id ?? ent.index });
          this._pollOfflineFlash();
        } catch (e) { toast(`Delete failed: ${e.message}`); }
      });
      return div;
    }));
  }

  dispose() {
    this._visible = false;
    this.store.releaseLease('hub');
    this._disposeHints?.();
    this._unsub?.();
  }
}
