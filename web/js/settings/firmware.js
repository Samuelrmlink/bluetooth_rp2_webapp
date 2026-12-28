// Settings -> Firmware: active/inactive slot info, plus unified MCUmgr SMP OTA
// upload/arm/confirm/reset over WebSocket (including peer-forwarded nodes),
// BLE (smp.call over NUS or native GATT SMP), and Web Serial.
import { makeSection, kvRows, setNote, PolledSection } from './common.js';

function hexOf(u8) {
  return u8 ? [...u8].map((b) => b.toString(16).padStart(2, '0')).join('') : '';
}

function fmtSize(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

// Key-value rows for Settings -> Firmware. Pure; tested.
export function firmwareStatusRows(o, s, smpState = null) {
  const b = s?.build && typeof s.build === 'object' ? s.build : {};
  const buildNum = b.number || s?.build_number || null;
  const arch = b.arch || s?.arch || o?.arch || null;
  const cpu = b.cpu || null;
  const archText = arch && cpu ? `${arch} (${cpu})` : (arch || cpu || null);
  const gitText = b.git ? (b.branch ? `${b.git} (${b.branch})` : b.git) : null;

  const activeIm = smpState?.images?.find((im) => im.active) || null;
  const otherIm = smpState?.images?.find((im) => !im.active) || null;
  const versionText = o
    ? `${o.version} (slot ${o.active}${o.arch ? ` · ${o.arch}` : ''})`
    : activeIm
      ? `${activeIm.version || s?.version || s?.firmware || '?'} (slot ${activeIm.slot})`
      : (s?.version || s?.firmware || null);
  const otherText = o?.other_version
    ? `${o.other_version}${o.other_arch ? ` (${o.other_arch})` : ''}`
    : (otherIm ? `${otherIm.version || '—'} (slot ${otherIm.slot})` : null);
  const updateText = o
    ? (o.buy_pending ? 'running on trial — not yet confirmed' : 'confirmed')
    : activeIm
      ? (activeIm.confirmed === false ? 'running on trial — not yet confirmed' : 'confirmed')
      : null;

  const up = s?.uptime_ms != null ? Math.round(s.uptime_ms / 1000) : null;
  return [
    ['Build number', buildNum],
    ['Architecture', archText],
    ['Board', s?.board || null],
    ['Version', versionText],
    ['Other slot', otherText],
    ['Update', updateText],
    ['Git commit', gitText],
    ['Built', b.date || null],
    ['RF co-proc', o?.c6_ok != null ? (o.c6_ok ? 'healthy (Wi-Fi & BLE)' : 'unhealthy / starting') : null],
    ['Uptime', up != null ? `${Math.floor(up / 3600)} h ${Math.floor((up % 3600) / 60)} min` : null],
    ['Web assets', s?.assets === 0 ? 'Lite (none on flash)' : s?.assets === 1 ? 'installed on flash' : null],
    ['Clients', s?.clients],
  ];
}

export class FirmwareSection extends PolledSection {
  constructor(app, settings) {
    super(app, settings, 'sect-firmware', Infinity);
    this._fileBytes = null;
    this._busy = false;
    const d = makeSection(this.id, 'Firmware', `
      <div class="kv-list fw-status"></div>
      <div class="dim fw-hint">Updates are uploaded over MCUmgr/SMP (WebSocket, BLE, Serial, or UDP 1337); see OTA.md.</div>
      <div class="fw-ble-ota" hidden>
        <hr>
        <div class="row"><strong class="fw-ota-title">Firmware Update (MCUmgr SMP)</strong></div>
        <div class="dim fw-delta-info"></div>
        <div class="row">
          <input class="fw-file" type="file" accept=".bin" style="display:none">
          <button type="button" class="pane-btn fw-pick">Choose .bin…</button>
          <button type="button" class="pane-btn fw-upgrade" disabled>Upload &amp; Reboot</button>
          <button type="button" class="pane-btn fw-confirm">Confirm Active</button>
          <button type="button" class="pane-btn fw-reset">OS Reset</button>
        </div>
        <div class="dim fw-file-meta">No firmware image selected (.delta.bin, .mcuboot.bin, or .smp.bin).</div>
        <div class="fw-ota-bar" hidden><div class="fw-ota-fill"></div></div>
        <div class="dim fw-note"></div>
      </div>`);
    const q = (s) => d.querySelector(s);
    this._status = q('.fw-status');
    this._hint = q('.fw-hint');
    this._otaBox = q('.fw-ble-ota');
    this._otaTitle = q('.fw-ota-title');
    this._deltaInfo = q('.fw-delta-info');
    this._fileInput = q('.fw-file');
    this._pickBtn = q('.fw-pick');
    this._upgradeBtn = q('.fw-upgrade');
    this._confirmBtn = q('.fw-confirm');
    this._resetBtn = q('.fw-reset');
    this._fileMeta = q('.fw-file-meta');
    this._bar = q('.fw-ota-bar');
    this._fill = q('.fw-ota-fill');
    this._note = q('.fw-note');

    this._pickBtn.addEventListener('click', () => this._fileInput.click());
    this._fileInput.addEventListener('change', async () => {
      const f = this._fileInput.files?.[0];
      this._fileInput.value = '';
      if (!f) return;
      this._fileBytes = new Uint8Array(await f.arrayBuffer());
      let info = { format: 'Firmware', version: '—', size: this._fileBytes.length };
      try {
        const mod = await this.app.features.import('js/smp.js');
        info = mod.inspectFirmwareBytes(this._fileBytes);
      } catch {}
      this._fileMeta.textContent = `${f.name} · ${info.format} · v${info.version} · ${fmtSize(info.size)}`;
      this._upgradeBtn.disabled = false;
      setNote(this._note, '');
    });
    this._upgradeBtn.addEventListener('click', () => this._runUpgrade());
    this._confirmBtn.addEventListener('click', () => this._confirmActive());
    this._resetBtn.addEventListener('click', () => this._osReset());
  }

  _transportLabel() {
    const peer = this.app?.settingsPeer?.();
    if (peer) return `Peer (${peer})`;
    const t = this.app?.ws?.transport;
    if (t === 'serial') return 'Serial';
    if (t === 'ble') return 'BLE';
    return 'WebSocket';
  }

  async _smpClient(sysInfo = null) {
    if (typeof this.app?.getSmpClient === 'function') {
      return this.app.getSmpClient(this.ws, sysInfo);
    }
    return null;
  }

  async _runUpgrade() {
    const smp = await this._smpClient();
    if (!smp || !this._fileBytes || this._busy) return;
    const via = this._transportLabel();
    this._busy = true;
    this._upgradeBtn.disabled = true;
    this._bar.hidden = false;
    this._fill.style.width = '0%';
    setNote(this._note, `Uploading ${fmtSize(this._fileBytes.length)} over ${via}…`);
    try {
      await smp.otaUpload(this._fileBytes, (done, total, dt) => {
        const pct = total ? (100 * done) / total : 100;
        this._fill.style.width = `${pct.toFixed(1)}%`;
        const kbps = dt > 0 ? (done / dt / 1024).toFixed(1) : '0.0';
        setNote(this._note, `${done}/${total} B (${pct.toFixed(0)}%) · ${kbps} KB/s`);
      });
      const st = await smp.otaStateRead();
      const pending = (st.images || []).find((im) => !im.active && im.hash);
      if (pending) {
        await smp.otaArm(pending.hash);
        setNote(this._note, `Armed slot ${pending.slot} (v${pending.version || '?'}) — resetting board…`);
        await smp.osReset();
      } else {
        setNote(this._note, 'Uploaded — no inactive slot hash returned to arm.', true);
      }
    } catch (e) {
      setNote(this._note, `${via} OTA failed: ${e.message}`, true);
    } finally {
      this._busy = false;
      this._upgradeBtn.disabled = !this._fileBytes;
    }
  }

  async _confirmActive() {
    const smp = await this._smpClient();
    if (!smp) return;
    try {
      await smp.otaConfirm();
      setNote(this._note, 'Active slot confirmed.');
      this.soon();
    } catch (e) {
      setNote(this._note, `Confirm failed: ${e.message}`, true);
    }
  }

  async _osReset() {
    const smp = await this._smpClient();
    if (!smp) return;
    if (!window.confirm('Reset the board now via MCUmgr OS reset?')) return;
    try {
      await smp.osReset();
      setNote(this._note, 'OS reset sent.');
    } catch (e) {
      setNote(this._note, `Reset failed: ${e.message}`, true);
    }
  }

  async poll() {
    const [o, s] = await Promise.all([
      this.ws.call('ota.status').catch(() => null),
      this.ws.call('sys.info').catch(() => null),
    ]);
    const smp = await this._smpClient(s);
    let smpState = null;
    if (!o && smp && !this._busy) {
      smpState = await smp.otaStateRead().catch(() => null);
    }

    kvRows(this._status, firmwareStatusRows(o, s, smpState));

    this._otaBox.hidden = !smp;
    this._hint.hidden = !!smp;
    if (smp) {
      this._otaTitle.textContent = `Firmware Update (MCUmgr SMP · ${this._transportLabel()})`;
      if (!this._busy) {
        const di = await smp.otaDeltaInfo().catch(() => null);
        this._deltaInfo.textContent = di
          ? `Delta v${di.proto} ready · active base ${fmtSize(di.len)} · sha ${hexOf(di.sha).slice(0, 16)}…`
          : 'Legacy firmware (use full .smp.bin).';
      }
    }
  }
}
