/**
 * BTGW Web Installer & Provisioner — Main UI & Pipeline Controller.
 */

import { BOARD_GROUPS, BOARDS, getBoardById, matchReleaseAssets } from './boards.js';
import {
  PicobootFlasher,
  flashUf2ToMassStorage,
  isWebUsbSupported,
  isDirectoryPickerSupported,
} from './picoboot.js';
import {
  EspRomFlasher,
  isWebSerialSupported,
  parseEspPartitionTable,
  patchEspMergedBinWithLfs,
} from './esp_flasher.js';
import {
  validateHostname,
  validateWifiConfig,
  validateWireguardConfig,
  parseWireguardConf,
  buildConfigFiles,
  buildConfigTar,
  buildTbybPolicy,
} from './config.js';
import {
  SerialRpcTransport,
  BleNusRpcTransport,
  HttpWsTransport,
  deployTarArchive,
  isWebBluetoothSupported,
} from './transports.js';
import { fetchReleases, downloadAssetBytes } from './releases.js';
import {
  inspectOtaPackage,
  composeOtaTar,
  OtaRunner,
  normalizeOtaPhase,
  OTA_UI_PHASES,
} from './ota.js';
import { extractAddressRange, patchUf2WithLfs, UF2_FAMILY } from './uf2.js';
import { isLfsWasmAvailable, injectFilesIntoLfs } from './lfs_wasm.js';

const $ = (id) => document.getElementById(id);

function fmtKb(bytes) {
  const n = Number(bytes) || 0;
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

function fmtEta(sec) {
  if (!Number.isFinite(sec) || sec <= 0) return 'ETA —';
  if (sec < 60) return `ETA ${Math.ceil(sec)}s`;
  const m = Math.floor(sec / 60);
  const s = Math.ceil(sec % 60);
  return `ETA ${m}m ${s}s`;
}

function triggerDownload(bytes, filename) {
  const blob = new Blob([bytes], { type: 'application/octet-stream' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 10000);
}

/**
 * Compute the Hosted BTGW Web App URL carrying over current transport / host context.
 */
export function buildHostedAppUrl({ transport = 'serial', host = '192.168.8.1', base = './app/' } = {}) {
  const cleanHost = String(host || '').trim().replace(/^https?:\/\//i, '').replace(/\/.*$/, '');
  if (transport === 'ble') return `${base}?transport=ble`;
  if (transport === 'http' && cleanHost) {
    return `${base}?connect=1&host=${encodeURIComponent(cleanHost)}`;
  }
  return `${base}?transport=serial`;
}

class InstallerApp {
  constructor() {
    this.releases = [];
    this.releaseSource = '';
    this.selectedBoardId = BOARDS[0].id;
    this.selectedReleaseIdx = 0;
    this.installerMode = 'factory'; // 'factory' | 'ota'
    this.transportKind = 'serial';
    this.busy = false;
    this._pauseResolve = null;

    // Local file overrides & custom tar list
    this.localFirmware = null;   // { name, bytes }
    this.localWebTar = null;     // { name, bytes }
    this.localOtaPkg = null;     // { name, bytes, inspected }
    this.customTars = [];        // [{ name, bytes }]
    this.lfsWasmReady = false;
    this.activeOtaRunner = null;

    // Live Wi-Fi network entries
    this.wifiNets = [{ ssid: '', psk: '' }];

    // Active transport/flasher handles for manual Reboot / Continue
    this.activeFlasher = null;
    this.activeTransport = null;

    this._initCapabilities();
    this._initBoardSelect();
    this._initEvents();
    this._renderWifiNets();
    this._onBoardChanged();
    this._refreshConfigPreview();
    this._updateHostedLinks();
    this._loadReleases();
    this._probeLfsWasm();
  }

  async _probeLfsWasm() {
    const badge = $('lfs-wasm-badge');
    const chk = $('chk-factory-inject-lfs');
    try {
      this.lfsWasmReady = await isLfsWasmAvailable();
    } catch {
      this.lfsWasmReady = false;
    }
    if (badge) {
      badge.textContent = this.lfsWasmReady ? 'WASM Ready' : 'WASM Unavailable (Post-boot fallback)';
      badge.className = `badge ${this.lfsWasmReady ? 'ok' : 'warn'}`;
    }
    if (chk && !this.lfsWasmReady) {
      chk.checked = false;
    }
  }

  // ---- Logging & Telemetry ----

  log(level, msg) {
    const box = $('log-box');
    const ts = new Date().toTimeString().slice(0, 8);
    const line = document.createElement('div');
    line.className = `log-line log-${level}`;
    const tsEl = document.createElement('span');
    tsEl.className = 'log-ts';
    tsEl.textContent = `[${ts}]`;
    line.append(tsEl, String(msg));
    box.appendChild(line);
    box.scrollTop = box.scrollHeight;
  }

  setStepState(stepNum, state, subText = null) {
    const el = $(`pipe-${stepNum}`);
    if (!el) return;
    el.classList.remove('active', 'done', 'error');
    if (state) el.classList.add(state);
    if (subText != null) {
      const sub = $(`pipe-${stepNum}-sub`);
      if (sub) sub.textContent = subText;
    }
  }

  setTelemetry({ status = null, pct = 0, doneBytes = 0, totalBytes = 0, bps = 0, etaS = 0, detail = '', tone = '' } = {}) {
    if (status != null) $('tele-status').textContent = status;
    const clamped = Math.max(0, Math.min(100, Number(pct) || 0));
    $('tele-pct').textContent = `${Math.round(clamped)}%`;
    const bar = $('tele-bar');
    bar.style.width = `${clamped.toFixed(1)}%`;
    bar.classList.remove('ok', 'err');
    if (tone) bar.classList.add(tone);
    $('tele-bytes').textContent = `${fmtKb(doneBytes)} / ${fmtKb(totalBytes)}`;
    $('tele-speed').textContent = bps > 0 ? `${(bps / 1024).toFixed(1)} KB/s` : '— KB/s';
    $('tele-eta').textContent = fmtEta(etaS);
    if (detail != null) $('tele-detail').textContent = detail;
  }

  setPhaseBadge(text, cls = '') {
    const el = $('phase-badge');
    el.textContent = text;
    el.className = `badge ${cls}`.trim();
  }

  // ---- Initialization ----

  _initCapabilities() {
    const setCap = (id, ok, label) => {
      const el = $(id);
      el.classList.toggle('ok', ok);
      el.classList.toggle('warn', !ok);
      el.title = ok ? `${label} supported` : `${label} not available in this browser`;
    };
    setCap('cap-usb', isWebUsbSupported(), 'WebUSB');
    setCap('cap-serial', isWebSerialSupported(), 'WebSerial');
    setCap('cap-ble', isWebBluetoothSupported(), 'WebBluetooth');

    if (typeof location !== 'undefined' && location.protocol === 'https:') {
      $('https-mixed-warn').classList.remove('hidden');
    }

    // Default RP2 method if WebUSB is missing
    if (!isWebUsbSupported()) {
      $('rp2-method').value = isDirectoryPickerSupported() ? 'drive' : 'download';
    }
  }

  _initBoardSelect() {
    const sel = $('board-select');
    sel.replaceChildren();
    for (const grp of BOARD_GROUPS) {
      const og = document.createElement('optgroup');
      og.label = grp.label;
      for (const b of BOARDS.filter((x) => x.group === grp.id)) {
        const opt = document.createElement('option');
        opt.value = b.id;
        opt.textContent = b.name;
        og.appendChild(opt);
      }
      sel.appendChild(og);
    }
    sel.value = this.selectedBoardId;
  }

  _initEvents() {
    // Theme toggle
    $('btn-theme').addEventListener('click', () => {
      const root = document.documentElement;
      root.dataset.theme = root.dataset.theme === 'dark' ? 'light' : 'dark';
    });

    // Mode switch (Factory Provision vs Live OTA)
    document.querySelectorAll('.mode-btn[data-mode]').forEach((btn) => {
      btn.addEventListener('click', () => this._setInstallerMode(btn.dataset.mode));
    });

    // Live OTA controls
    $('btn-ota-start')?.addEventListener('click', () => this.runLiveOta());
    $('btn-ota-compose')?.addEventListener('click', () => this._composeConfigOtaTar());
    $('btn-ota-download')?.addEventListener('click', () => {
      if (this.localOtaPkg?.bytes) {
        triggerDownload(this.localOtaPkg.bytes, this.localOtaPkg.name || 'btgw-update.ota.tar');
      }
    });
    $('btn-ota-confirm')?.addEventListener('click', () => {
      this.activeOtaRunner?.confirm().catch((e) => this.log('err', `ota.confirm failed: ${e.message}`));
    });
    $('btn-ota-abort')?.addEventListener('click', () => {
      this.activeOtaRunner?.abort().catch((e) => this.log('err', `ota.abort failed: ${e.message}`));
    });

    // Board & Release selection
    $('board-select').addEventListener('change', (e) => {
      this.selectedBoardId = e.target.value;
      this.localFirmware = null;
      this._onBoardChanged();
    });
    $('release-select').addEventListener('change', (e) => {
      this.selectedReleaseIdx = Number(e.target.value) || 0;
      this._renderAssetSummary();
    });
    $('btn-refresh-releases').addEventListener('click', () => this._loadReleases());
    $('btn-toggle-mirror').addEventListener('click', () => $('mirror-panel').classList.toggle('hidden'));
    $('btn-apply-mirror').addEventListener('click', () => this._loadReleases());
    $('chk-pex-tar').addEventListener('change', () => this._renderAssetSummary());

    // Drag & Drop + File Picker
    const dz = $('dropzone');
    const fp = $('file-picker');
    dz.addEventListener('click', () => fp.click());
    dz.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') fp.click(); });
    dz.addEventListener('dragover', (e) => { e.preventDefault(); dz.classList.add('dragover'); });
    dz.addEventListener('dragleave', () => dz.classList.remove('dragover'));
    dz.addEventListener('drop', (e) => {
      e.preventDefault();
      dz.classList.remove('dragover');
      this._handleLocalFiles(e.dataTransfer.files);
    });
    fp.addEventListener('change', () => {
      this._handleLocalFiles(fp.files);
      fp.value = '';
    });

    // Transport tabs
    document.querySelectorAll('.seg-tab[data-transport]').forEach((btn) => {
      btn.addEventListener('click', () => this._setTransport(btn.dataset.transport));
    });

    // Host presets
    document.querySelectorAll('[data-host-preset]').forEach((btn) => {
      btn.addEventListener('click', () => {
        $('http-host').value = btn.dataset.hostPreset;
        this._updateHostedLinks();
      });
    });
    $('http-host').addEventListener('input', () => this._updateHostedLinks());

    // Config panel tabs
    document.querySelectorAll('.cfg-tab[data-cfg-tab]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const target = btn.dataset.cfgTab;
        document.querySelectorAll('.cfg-tab').forEach((b) => b.classList.toggle('active', b === btn));
        document.querySelectorAll('.cfg-panel').forEach((p) => p.classList.toggle('active', p.id === `cfg-panel-${target}`));
        if (target === 'preview') this._refreshConfigPreview();
      });
    });

    // Hostname live edits
    $('cfg-hostname').addEventListener('input', () => {
      if ($('cfg-hostname').value.trim()) $('cfg-hn-enable').checked = true;
      this._refreshConfigPreview();
    });
    $('cfg-hn-enable').addEventListener('change', () => this._refreshConfigPreview());

    // Wi-Fi live edits
    for (const id of ['cfg-wifi-enable', 'cfg-wifi-mode', 'cfg-wifi-coex', 'cfg-ap-ssid', 'cfg-ap-psk']) {
      $(id).addEventListener('input', () => this._refreshConfigPreview());
      $(id).addEventListener('change', () => this._refreshConfigPreview());
    }
    $('btn-add-wifi').addEventListener('click', () => {
      if (this.wifiNets.length >= 8) return;
      this.wifiNets.push({ ssid: '', psk: '' });
      $('cfg-wifi-enable').checked = true;
      this._renderWifiNets();
      this._refreshConfigPreview();
    });

    // WireGuard live edits + auto-parse on paste!
    const wgInputs = [
      'cfg-wg-enable', 'wg-privkey', 'wg-pubkey', 'wg-psk',
      'wg-address', 'wg-netmask', 'wg-allowed-ip', 'wg-allowed-mask',
      'wg-endpoint', 'wg-endpoint-port', 'wg-listen-port', 'wg-keepalive', 'wg-probe-ip',
    ];
    for (const id of wgInputs) {
      $(id).addEventListener('input', () => this._refreshConfigPreview());
      $(id).addEventListener('change', () => this._refreshConfigPreview());
    }

    $('btn-wg-parse').addEventListener('click', () => this._applyWgConfText($('wg-conf-paste').value));
    $('wg-conf-paste').addEventListener('paste', () => {
      setTimeout(() => this._applyWgConfText($('wg-conf-paste').value), 10);
    });
    $('btn-wg-load-file').addEventListener('click', () => $('wg-file-input').click());
    $('wg-file-input').addEventListener('change', async () => {
      const f = $('wg-file-input').files?.[0];
      if (!f) return;
      const text = await f.text();
      $('wg-conf-paste').value = text;
      this._applyWgConfText(text);
      $('wg-file-input').value = '';
    });

    // Download buttons
    $('btn-download-cfgtar').addEventListener('click', () => {
      const built = buildConfigTar(this._readConfigState());
      if (built.ok && built.tarBytes) triggerDownload(built.tarBytes, 'btgw-config.tar');
    });
    $('btn-download-fw').addEventListener('click', () => this._downloadSelectedFirmware());

    // Action bar
    $('btn-start').addEventListener('click', () => this.runPipeline({ mode: 'all' }));
    $('btn-flash-only').addEventListener('click', () => this.runPipeline({ mode: 'flash' }));
    $('btn-deploy-only').addEventListener('click', () => this.runPipeline({ mode: 'deploy' }));
    $('btn-reboot-only').addEventListener('click', () => this.rebootDeviceNow());
    $('btn-continue').addEventListener('click', () => {
      if (this._pauseResolve) {
        const r = this._pauseResolve;
        this._pauseResolve = null;
        $('btn-continue').classList.add('hidden');
        r();
      }
    });

    // Log controls
    $('btn-clear-log').addEventListener('click', () => { $('log-box').replaceChildren(); });
    $('btn-copy-log').addEventListener('click', () => {
      navigator.clipboard?.writeText($('log-box').innerText || '').catch(() => {});
    });
    $('btn-toggle-log').addEventListener('click', () => {
      const box = $('log-box');
      const hidden = box.classList.toggle('hidden');
      $('btn-toggle-log').textContent = hidden ? 'Expand' : 'Collapse';
    });
  }

  _updateHostedLinks() {
    const url = buildHostedAppUrl({
      transport: this.transportKind,
      host: $('http-host').value,
    });
    for (const id of ['btn-open-hosted-top', 'btn-open-hosted-done', 'btn-open-hosted-card']) {
      const el = $(id);
      if (el) el.href = url;
    }
    const prev = $('hosted-url-preview');
    if (prev) prev.textContent = url;
  }

  _setInstallerMode(mode) {
    this.installerMode = mode === 'ota' ? 'ota' : 'factory';
    document.querySelectorAll('.mode-btn[data-mode]').forEach((b) => {
      const on = b.dataset.mode === this.installerMode;
      b.classList.toggle('active', on);
      b.setAttribute('aria-selected', on ? 'true' : 'false');
    });
    $('factory-pipeline')?.classList.toggle('hidden', this.installerMode !== 'factory');
    $('factory-card')?.classList.toggle('hidden', this.installerMode !== 'factory');
    $('ota-card')?.classList.toggle('hidden', this.installerMode !== 'ota');
    this._renderAssetSummary();
  }

  _renderOtaManifestPreview() {
    const box = $('ota-manifest-preview');
    const dlBtn = $('btn-ota-download');
    if (!box) return;
    if (!this.localOtaPkg) {
      box.innerHTML = '<div class="muted">Drop a <code>.ota.tar</code> or <code>.ota.mcuboot.bin</code> package above, select a release with an OTA package, or click <strong>Compose Config .ota.tar</strong>.</div>';
      if (dlBtn) dlBtn.disabled = true;
      return;
    }
    if (dlBtn) dlBtn.disabled = false;
    const { name, bytes, inspected } = this.localOtaPkg;
    const mf = inspected?.manifest;
    box.replaceChildren();

    const head = document.createElement('div');
    head.className = 'row-between';
    const title = document.createElement('strong');
    title.className = 'mono';
    title.textContent = `${name} (${fmtKb(bytes.length)})`;
    const badges = document.createElement('div');
    badges.className = 'row';
    const fmtBadge = document.createElement('span');
    fmtBadge.className = 'badge accent';
    fmtBadge.textContent = inspected.format === 'mcuboot' ? 'MCUboot Envelope' : 'POSIX ustar .ota.tar';
    const sigBadge = document.createElement('span');
    sigBadge.className = `badge ${inspected.signed ? 'ok' : 'warn'}`;
    sigBadge.textContent = inspected.signed ? 'Signed (manifest.sig)' : 'Unsigned (Dev)';
    const shaBadge = document.createElement('span');
    shaBadge.className = `badge ${inspected.ok ? 'ok' : 'warn'}`;
    shaBadge.textContent = inspected.ok ? 'SHA-256 Verified' : `${inspected.errors.length} Issue(s)`;
    badges.append(fmtBadge, sigBadge, shaBadge);
    head.append(title, badges);
    box.appendChild(head);

    if (mf) {
      const grid = document.createElement('div');
      grid.className = 'ota-meta-grid';
      const addMeta = (k, v) => {
        const d = document.createElement('div');
        d.innerHTML = `<div class="spec-k"></div><div class="spec-v mono"></div>`;
        d.querySelector('.spec-k').textContent = k;
        d.querySelector('.spec-v').textContent = v;
        grid.appendChild(d);
      };
      addMeta('Package ID', mf.pkg_id || '—');
      addMeta('Target', `${mf.target?.board || 'any'} / ${mf.target?.arch || 'any'}`);
      addMeta('TBYB Policy', mf.tbyb ? `${mf.tbyb.mode} (${mf.tbyb.timeout_s}s, ${(mf.tbyb.gates || []).length} gates)` : 'default');
      box.appendChild(grid);

      if (Array.isArray(mf.steps) && mf.steps.length > 0) {
        const list = document.createElement('div');
        list.className = 'ota-step-list';
        for (const st of mf.steps) {
          const row = document.createElement('div');
          row.className = 'ota-step-item';
          const l = document.createElement('span');
          l.textContent = `[${st.phase}] ${st.op} ${st.dst || st.name || st.file || ''}`;
          const r = document.createElement('span');
          r.className = 'muted';
          r.textContent = st.size ? `${st.encoding || 'raw'} · ${fmtKb(st.size)}` : (st.encoding || '');
          row.append(l, r);
          list.appendChild(row);
        }
        box.appendChild(list);
      }
    }

    if (inspected.errors?.length) {
      const errEl = document.createElement('div');
      errEl.className = 'callout err';
      errEl.textContent = inspected.errors.join(' · ');
      box.appendChild(errEl);
    }
  }

  _updateOtaStepper(uiPhase, tone = null) {
    const idx = OTA_UI_PHASES.indexOf(uiPhase);
    document.querySelectorAll('#ota-stepper .ota-phase').forEach((el) => {
      const p = el.dataset.otaPhase;
      const pi = OTA_UI_PHASES.indexOf(p);
      el.classList.remove('active', 'done', 'error');
      if (uiPhase === 'failed' || uiPhase === 'reverted') {
        if (el.dataset.otaPhase === 'done') el.classList.add('error');
      } else if (idx >= 0) {
        if (pi < idx || (uiPhase === 'done' && pi <= idx)) el.classList.add('done');
        else if (pi === idx) el.classList.add(tone === 'error' ? 'error' : 'active');
      }
    });
  }

  async _composeConfigOtaTar() {
    const state = this._readConfigState();
    const cfg = buildConfigFiles(state);
    if (!cfg.ok) {
      this.log('err', `Fix config errors first: ${cfg.errors.join('; ')}`);
      return;
    }
    if (!cfg.files.length) {
      this.log('warn', 'Enable at least one configuration section (Hostname, Wi-Fi, or WireGuard) to compose a config .ota.tar.');
      return;
    }
    const board = this.selectedBoard;
    const tbyb = buildTbybPolicy({
      ...state,
      tbyb: {
        mode: $('ota-tbyb-mode')?.value || 'auto',
        timeout_s: Number($('ota-tbyb-timeout')?.value) || 180,
      },
    });
    const built = await composeOtaTar({
      target: { board: board.id, arch: board.arch, pex_arch: board.pexArch },
      version: '0.0.1-cfg',
      cfgFiles: cfg.files,
      tbyb,
      allowUnsigned: true,
    });
    const inspected = await inspectOtaPackage(built.tarBytes);
    this.localOtaPkg = {
      name: `${built.pkgId}.ota.tar`,
      bytes: built.tarBytes,
      inspected,
    };
    if ($('chk-ota-allow-unsigned')) $('chk-ota-allow-unsigned').checked = true;
    this._renderOtaManifestPreview();
    this.log('ok', `Composed ${this.localOtaPkg.name} (${fmtKb(built.tarBytes.length)}, ${cfg.files.length} config file(s), TBYB=${tbyb.mode})`);
  }

  async runLiveOta() {
    if (this.busy) return;
    this.busy = true;
    $('btn-ota-start').disabled = true;
    $('ota-tbyb-box')?.classList.add('hidden');
    $('ota-verify-detail')?.classList.add('hidden');

    try {
      let pkg = this.localOtaPkg;
      if (!pkg) {
        const m = this._matchedAssets();
        const asset = m.otaTar || m.otaMcuboot;
        if (!asset) {
          throw new Error('No .ota.tar or .ota.mcuboot.bin selected. Drop a package or click "Compose Config .ota.tar".');
        }
        this.log('info', `Downloading ${asset.name}...`);
        const bytes = await downloadAssetBytes(asset, {
          corsPrefix: $('cors-proxy-prefix').value,
          onProgress: (p) => this.setTelemetry({ status: `Downloading ${asset.name}…`, ...p, detail: asset.name }),
        });
        const inspected = await inspectOtaPackage(bytes);
        pkg = { name: asset.name, bytes, inspected };
        this.localOtaPkg = pkg;
        this._renderOtaManifestPreview();
      }

      if (!pkg.inspected?.ok) {
        throw new Error(`Invalid OTA package: ${(pkg.inspected?.errors || ['unknown error']).join('; ')}`);
      }

      const transport = await this._connectTransport();
      this.activeTransport = transport;

      const badge = $('ota-phase-badge');
      const verifyBox = $('ota-verify-detail');
      const tbybBox = $('ota-tbyb-box');
      const gatesBox = $('ota-tbyb-gates');

      const runner = new OtaRunner({
        transport,
        onLog: (l, msg) => this.log(l, msg),
        onProgress: (p) => {
          this._updateOtaStepper(p.uiPhase);
          if (badge) { badge.textContent = p.phase; badge.className = 'badge accent'; }
          if (p.phase === 'verifying' && verifyBox) {
            verifyBox.classList.remove('hidden');
            verifyBox.textContent = `Verifying [${p.index || p.step}/${p.total || p.stepCount}] ${p.stepOp || ''} ${p.file || p.dst || ''} (${Math.round(p.pct)}%)`;
          }
          this.setTelemetry({
            status: `OTA: ${p.phase}`,
            pct: p.pct,
            doneBytes: p.bytesDone,
            totalBytes: p.bytesTotal,
            bps: p.bps,
            etaS: p.etaS,
            detail: p.file || p.detail || p.phase,
          });
        },
        onState: (st) => {
          this._updateOtaStepper(st.uiPhase);
          if (badge) { badge.textContent = st.phase; badge.className = 'badge accent'; }
          if (st.uiPhase === 'trial_boot' && tbybBox) {
            tbybBox.classList.remove('hidden');
            $('ota-tbyb-sub').textContent = `Mode: ${st.tbybMode || 'auto'}${st.tbybRemainingS != null ? ` · Revert timer: ${st.tbybRemainingS}s` : ''}`;
            if (gatesBox) {
              gatesBox.replaceChildren();
              for (const g of st.gates || []) {
                const pill = document.createElement('span');
                pill.className = `gate-pill ${g.state || ''}`;
                pill.textContent = `${g.type}${g.host ? `(${g.host})` : ''}: ${g.state || 'pending'}`;
                gatesBox.appendChild(pill);
              }
            }
          }
        },
        onDone: (d) => {
          this._updateOtaStepper(d.uiPhase);
          if (tbybBox) tbybBox.classList.add('hidden');
          if (badge) {
            badge.textContent = d.ok ? 'Complete' : d.phase;
            badge.className = `badge ${d.ok ? 'ok' : 'warn'}`;
          }
        },
      });
      this.activeOtaRunner = runner;

      const deliveryMode = $('ota-delivery-mode')?.value || 'auto';
      const allowUnsigned = !!$('chk-ota-allow-unsigned')?.checked;
      const result = await runner.run(pkg.bytes, {
        mode: deliveryMode,
        stage: 'auto',
        arm: true,
        reboot: true,
        allowUnsigned,
        waitForCompletion: true,
      });

      if (result.ok) {
        this.setTelemetry({ status: 'Live OTA complete!', pct: 100, detail: result.pkgId, tone: 'ok' });
        this.log('ok', `Live OTA completed: ${result.pkgId}`);
      } else {
        throw new Error(result.done?.error || `OTA ended in phase ${result.done?.phase || 'error'}`);
      }
    } catch (err) {
      this._updateOtaStepper('failed');
      this.log('err', err?.message || String(err));
      if ($('ota-phase-badge')) {
        $('ota-phase-badge').textContent = 'Failed';
        $('ota-phase-badge').className = 'badge warn';
      }
      this.setTelemetry({ status: `OTA Error: ${err?.message || err}`, pct: 100, detail: 'See log below', tone: 'err' });
    } finally {
      this.activeOtaRunner?.stop();
      this.activeOtaRunner = null;
      if (this.activeTransport) {
        try { await this.activeTransport.disconnect(); } catch {}
        this.activeTransport = null;
      }
      this.busy = false;
      $('btn-ota-start').disabled = false;
    }
  }

  _setTransport(kind) {
    this.transportKind = kind;
    document.querySelectorAll('.seg-tab[data-transport]').forEach((b) => {
      const on = b.dataset.transport === kind;
      b.classList.toggle('active', on);
      b.setAttribute('aria-selected', on ? 'true' : 'false');
    });
    $('transport-serial-opts').classList.toggle('hidden', kind !== 'serial');
    $('transport-ble-opts').classList.toggle('hidden', kind !== 'ble');
    $('transport-http-opts').classList.toggle('hidden', kind !== 'http');
    this._updateHostedLinks();
  }

  // ---- Board & Release Management ----

  get selectedBoard() {
    return getBoardById(this.selectedBoardId);
  }

  get selectedRelease() {
    return this.releases[this.selectedReleaseIdx] || null;
  }

  _onBoardChanged() {
    const b = this.selectedBoard;
    $('spec-mcu').textContent = `${b.mcu.toUpperCase()} (${b.flasher === 'picoboot' ? 'PICOBOOT' : 'ESP ROM'})`;
    $('spec-radio').textContent = b.radio;
    $('spec-flash').textContent = `${b.flashMB} MB · ${b.defaultWebTar === 'none' ? 'No Web UI' : b.defaultWebTar === 'esp32c6' ? 'Compact C6 UI' : 'Full Web UI'}`;
    $('board-boot-hint').innerHTML = `<strong>Bootloader Mode:</strong> ${b.bootHint}<div class="muted small" style="margin-top:4px;">${b.notes}</div>`;

    const isRp2 = b.flasher === 'picoboot';
    $('rp2-flash-opts').classList.toggle('hidden', !isRp2);
    $('esp-flash-opts').classList.toggle('hidden', isRp2);
    $('desc-step-flash').textContent = isRp2
      ? 'Flash .uf2 from BOOTSEL mode over WebUSB PICOBOOT (or RPI-RP2 / RP2350 drive)'
      : 'Flash *-merged.bin at 0x0 from ESP32 ROM bootloader over WebSerial';

    // Auto-uncheck Web UI & Config tars for RF co-processor target
    if (b.defaultWebTar === 'none') {
      $('chk-step-webtar').checked = false;
      $('chk-step-cfgtar').checked = false;
    } else {
      $('chk-step-webtar').checked = true;
    }

    $('pipe-1-sub').textContent = b.id;
    this._renderAssetSummary();
  }

  async _loadReleases() {
    const badge = $('release-source-badge');
    badge.textContent = 'Loading…';
    badge.className = 'badge accent';
    const customUrl = $('custom-manifest-url').value.trim();
    try {
      const res = await fetchReleases({ customManifestUrl: customUrl, preferMirror: !customUrl });
      this.releases = res.releases;
      this.releaseSource = res.source;
      this.selectedReleaseIdx = 0;

      const sel = $('release-select');
      sel.replaceChildren();
      this.releases.forEach((r, idx) => {
        const opt = document.createElement('option');
        opt.value = String(idx);
        const date = r.publishedAt ? ` (${r.publishedAt.slice(0, 10)})` : '';
        opt.textContent = `${r.tag}${r.prerelease ? ' [pre]' : ''}${date}`;
        sel.appendChild(opt);
      });

      badge.textContent = res.source === 'mirror'
        ? `Local Mirror (${this.releases.length})`
        : res.source === 'custom'
          ? `Custom Manifest (${this.releases.length})`
          : `GitHub API (${this.releases.length})`;
      badge.className = 'badge ok';
      this.log('ok', `Loaded ${this.releases.length} release(s) from ${res.source} (${res.url})`);
    } catch (e) {
      this.releases = [];
      const sel = $('release-select');
      sel.replaceChildren();
      const opt = document.createElement('option');
      opt.value = '';
      opt.textContent = 'Offline / Drop local files below';
      sel.appendChild(opt);
      badge.textContent = 'Offline / Local Files';
      badge.className = 'badge warn';
      this.log('warn', `Could not fetch release catalog (${e.message}). Drop local .uf2/.bin/.tar files to proceed.`);
    }
    this._renderAssetSummary();
  }

  _matchedAssets() {
    const matched = this.selectedRelease
      ? matchReleaseAssets(this.selectedBoard, this.selectedRelease)
      : { firmware: null, webTar: null, pexTar: null, companionFirmware: null };
    return matched;
  }

  _renderAssetSummary() {
    const box = $('asset-summary');
    box.replaceChildren();
    const m = this._matchedAssets();

    const addRow = (tag, name, size, clearFn = null) => {
      const row = document.createElement('div');
      row.className = 'asset-row';
      const left = document.createElement('div');
      left.className = 'row';
      left.style.minWidth = '0';
      const t = document.createElement('span');
      t.className = 'asset-tag';
      t.textContent = tag;
      const n = document.createElement('span');
      n.className = 'asset-name';
      n.textContent = name || 'Not found in release (drop local file)';
      left.append(t, n);
      const right = document.createElement('div');
      right.className = 'row';
      if (size) {
        const s = document.createElement('span');
        s.className = 'muted mono small';
        s.textContent = fmtKb(size);
        right.appendChild(s);
      }
      if (clearFn) {
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'btn btn-ghost btn-sm';
        btn.textContent = '×';
        btn.title = 'Remove local file';
        btn.addEventListener('click', clearFn);
        right.appendChild(btn);
      }
      row.append(left, right);
      box.appendChild(row);
    };

    if (this.localOtaPkg) {
      addRow('OTA Pkg', this.localOtaPkg.name, this.localOtaPkg.bytes.length, () => {
        this.localOtaPkg = null;
        this._renderAssetSummary();
        this._renderOtaManifestPreview();
      });
    } else if (m.otaTar || m.otaMcuboot) {
      const ota = m.otaTar || m.otaMcuboot;
      addRow('OTA Pkg', ota.name, ota.size);
    }

    if (m.factoryImage && !this.localFirmware) {
      addRow('Factory', m.factoryImage.name, m.factoryImage.size);
    }

    if (this.localFirmware) {
      addRow('Local FW', this.localFirmware.name, this.localFirmware.bytes.length, () => {
        this.localFirmware = null;
        this._renderAssetSummary();
      });
    } else {
      addRow('Firmware', m.firmware?.name, m.firmware?.size);
    }

    if (this.selectedBoard.defaultWebTar !== 'none') {
      if (this.localWebTar) {
        addRow('Local Web', this.localWebTar.name, this.localWebTar.bytes.length, () => {
          this.localWebTar = null;
          this._renderAssetSummary();
        });
      } else {
        addRow('Web UI', m.webTar?.name, m.webTar?.size);
      }
    }

    if ($('chk-pex-tar').checked) {
      addRow('PEX Tar', m.pexTar?.name, m.pexTar?.size);
    }

    const customList = $('custom-tars-list');
    customList.replaceChildren();
    customList.classList.toggle('hidden', this.customTars.length === 0);
    this.customTars.forEach((ct, i) => {
      const row = document.createElement('div');
      row.className = 'asset-row';
      row.innerHTML = `<div class="row" style="min-width:0"><span class="asset-tag">Custom Tar</span><span class="asset-name"></span></div>`;
      row.querySelector('.asset-name').textContent = ct.name;
      const right = document.createElement('div');
      right.className = 'row';
      const sz = document.createElement('span');
      sz.className = 'muted mono small';
      sz.textContent = fmtKb(ct.bytes.length);
      const rm = document.createElement('button');
      rm.type = 'button';
      rm.className = 'btn btn-ghost btn-sm';
      rm.textContent = 'Remove';
      rm.addEventListener('click', () => {
        this.customTars.splice(i, 1);
        this._renderAssetSummary();
      });
      right.append(sz, rm);
      row.appendChild(right);
      customList.appendChild(row);
    });
  }

  async _handleLocalFiles(fileList) {
    for (const file of Array.from(fileList || [])) {
      const bytes = new Uint8Array(await file.arrayBuffer());
      const lower = file.name.toLowerCase();
      if (lower.endsWith('.ota.tar') || lower.endsWith('.ota.mcuboot.bin')) {
        const inspected = await inspectOtaPackage(bytes);
        this.localOtaPkg = { name: file.name, bytes, inspected };
        this._setInstallerMode('ota');
        this._renderOtaManifestPreview();
        this.log(
          inspected.ok ? 'ok' : 'warn',
          `Loaded OTA package ${file.name} (${fmtKb(bytes.length)}, ${inspected.format}, ${inspected.ok ? 'SHA-256 OK' : inspected.errors.join('; ')})`,
        );
      } else if (lower.endsWith('.uf2') || lower.endsWith('.bin')) {
        // Also auto-detect MCUboot-wrapped .ota.tar even if renamed *.bin
        const probe = await inspectOtaPackage(bytes);
        if (probe.format === 'mcuboot' && probe.manifest) {
          this.localOtaPkg = { name: file.name, bytes, inspected: probe };
          this._setInstallerMode('ota');
          this._renderOtaManifestPreview();
          this.log('ok', `Auto-detected MCUboot OTA package ${file.name} (${fmtKb(bytes.length)})`);
        } else {
          this.localFirmware = { name: file.name, bytes };
          this.log('ok', `Loaded local firmware: ${file.name} (${fmtKb(bytes.length)})`);
        }
      } else if (lower.endsWith('.tar') || lower.endsWith('.tar.gz') || lower.endsWith('.tgz')) {
        if (/btgw-web-/i.test(file.name)) {
          this.localWebTar = { name: file.name, bytes };
          this.log('ok', `Loaded local web UI tar: ${file.name} (${fmtKb(bytes.length)})`);
        } else {
          this.customTars.push({ name: file.name, bytes });
          this.log('ok', `Added custom tar archive: ${file.name} (${fmtKb(bytes.length)})`);
        }
      } else {
        this.log('warn', `Ignored unsupported file type: ${file.name}`);
      }
    }
    this._renderAssetSummary();
  }

  // ---- Concurrent Configuration Panel ----

  _renderWifiNets() {
    const cont = $('wifi-nets-container');
    cont.replaceChildren();
    this.wifiNets.forEach((net, idx) => {
      const row = document.createElement('div');
      row.className = 'wifi-net-row';

      const ssid = document.createElement('input');
      ssid.type = 'text';
      ssid.placeholder = `Network #${idx + 1} SSID`;
      ssid.maxLength = 32;
      ssid.value = net.ssid;
      ssid.addEventListener('input', () => {
        net.ssid = ssid.value;
        if (ssid.value.trim()) $('cfg-wifi-enable').checked = true;
        this._refreshConfigPreview();
      });

      const psk = document.createElement('input');
      psk.type = 'password';
      psk.placeholder = 'Password (8-63 chars or empty)';
      psk.maxLength = 63;
      psk.value = net.psk;
      psk.addEventListener('input', () => {
        net.psk = psk.value;
        this._refreshConfigPreview();
      });

      const actions = document.createElement('div');
      actions.className = 'row';
      const showBtn = document.createElement('button');
      showBtn.type = 'button';
      showBtn.className = 'btn btn-ghost btn-sm';
      showBtn.textContent = 'Show';
      showBtn.addEventListener('click', () => {
        const isPw = psk.type === 'password';
        psk.type = isPw ? 'text' : 'password';
        showBtn.textContent = isPw ? 'Hide' : 'Show';
      });
      const delBtn = document.createElement('button');
      delBtn.type = 'button';
      delBtn.className = 'btn btn-ghost btn-sm';
      delBtn.textContent = '×';
      delBtn.title = 'Remove network';
      delBtn.disabled = this.wifiNets.length <= 1;
      delBtn.addEventListener('click', () => {
        this.wifiNets.splice(idx, 1);
        this._renderWifiNets();
        this._refreshConfigPreview();
      });
      actions.append(showBtn, delBtn);

      row.append(ssid, psk, actions);
      cont.appendChild(row);
    });
  }

  _applyWgConfText(text) {
    const parsed = parseWireguardConf(text);
    const f = parsed.fields;
    $('wg-privkey').value = f.private_key;
    $('wg-pubkey').value = f.peer_public_key;
    $('wg-psk').value = f.preshared_key;
    $('wg-address').value = f.address;
    $('wg-netmask').value = f.netmask;
    $('wg-allowed-ip').value = f.allowed_ip;
    $('wg-allowed-mask').value = f.allowed_mask;
    $('wg-endpoint').value = f.endpoint;
    $('wg-endpoint-port').value = String(f.endpoint_port || 51820);
    $('wg-listen-port').value = String(f.listen_port ?? 51820);
    $('wg-keepalive').value = String(f.keepalive ?? 25);
    $('wg-probe-ip').value = f.probe_ip;
    if (f.private_key || f.peer_public_key || f.address) {
      $('cfg-wg-enable').checked = true;
    }

    const note = $('wg-parse-note');
    const parts = [];
    if (f.address) parts.push(`Address ${f.address} (${f.netmask})`);
    if (f.endpoint) parts.push(`Endpoint ${f.endpoint}:${f.endpoint_port}`);
    if (parsed.meta.dns.length) parts.push(`DNS ${parsed.meta.dns.join(', ')} (info only)`);
    if (parsed.meta.mtu) parts.push(`MTU ${parsed.meta.mtu} (info only)`);
    if (parsed.warnings.length) {
      note.innerHTML = `<span style="color:var(--warn)">${parsed.warnings.join(' · ')}</span>`;
    } else if (parts.length) {
      note.innerHTML = `<span style="color:var(--ok)">Parsed: ${parts.join(' · ')}</span>`;
    } else {
      note.textContent = 'No WireGuard [Interface]/[Peer] keys detected.';
    }
    this._refreshConfigPreview();
  }

  _readConfigState() {
    return {
      hostname: {
        enabled: $('cfg-hn-enable').checked,
        name: $('cfg-hostname').value,
      },
      wifi: {
        enabled: $('cfg-wifi-enable').checked,
        config: {
          mode: $('cfg-wifi-mode').value,
          coex: $('cfg-wifi-coex').value,
          ap_ssid: $('cfg-ap-ssid').value,
          ap_psk: $('cfg-ap-psk').value,
          nets: this.wifiNets.map((n) => ({ ssid: n.ssid, psk: n.psk })),
        },
      },
      wireguard: {
        enabled: $('cfg-wg-enable').checked,
        config: {
          private_key: $('wg-privkey').value,
          peer_public_key: $('wg-pubkey').value,
          preshared_key: $('wg-psk').value,
          address: $('wg-address').value,
          netmask: $('wg-netmask').value,
          allowed_ip: $('wg-allowed-ip').value,
          allowed_mask: $('wg-allowed-mask').value,
          endpoint: $('wg-endpoint').value,
          endpoint_port: Number($('wg-endpoint-port').value),
          listen_port: Number($('wg-listen-port').value),
          keepalive: Number($('wg-keepalive').value),
          probe_ip: $('wg-probe-ip').value,
        },
      },
    };
  }

  _refreshConfigPreview() {
    const state = this._readConfigState();

    // Hostname status
    const hnBox = $('cfg-hn-status');
    const hnOn = state.hostname.enabled && state.hostname.name.trim().length > 0;
    $('dot-hostname').classList.toggle('on', hnOn);
    if (state.hostname.name.trim()) {
      const hv = validateHostname(state.hostname.name);
      if (hv.ok) {
        hnBox.className = hv.warning ? 'callout warn' : 'callout ok';
        hnBox.textContent = `Board will announce as ${hv.value}.local${hv.warning ? ` — ${hv.warning}` : ''}`;
      } else {
        hnBox.className = 'callout err';
        hnBox.textContent = hv.error;
      }
    } else {
      hnBox.className = 'callout';
      hnBox.textContent = 'Leave empty or unchecked to keep the board\'s built-in serial hostname.';
    }

    // Wi-Fi status
    const wfBox = $('cfg-wifi-status');
    $('dot-wifi').classList.toggle('on', state.wifi.enabled);
    if (state.wifi.enabled) {
      const wv = validateWifiConfig(state.wifi.config);
      wfBox.classList.remove('hidden');
      if (wv.ok) {
        wfBox.className = 'callout ok';
        wfBox.textContent = `Valid cfg/wifi.json (${wv.value.nets.length} network(s), mode=${wv.value.mode}, ${wv.json.length} B)`;
      } else {
        wfBox.className = 'callout err';
        wfBox.textContent = wv.errors.join(' · ');
      }
    } else {
      wfBox.classList.add('hidden');
    }

    // WireGuard status
    const wgBox = $('cfg-wg-status');
    $('dot-wireguard').classList.toggle('on', state.wireguard.enabled);
    if (state.wireguard.enabled) {
      const wgv = validateWireguardConfig(state.wireguard.config);
      wgBox.classList.remove('hidden');
      if (wgv.ok) {
        wgBox.className = wgv.warnings.length ? 'callout warn' : 'callout ok';
        wgBox.textContent = `Valid cfg/wireguard.json (${wgv.value.address} → ${wgv.value.endpoint}:${wgv.value.endpoint_port})${wgv.warnings.length ? ' · ' + wgv.warnings.join(' · ') : ''}`;
      } else {
        wgBox.className = 'callout err';
        wgBox.textContent = wgv.errors.join(' · ');
      }
    } else {
      wgBox.classList.add('hidden');
    }

    // Tar Preview
    const built = buildConfigTar(state);
    const errBox = $('cfg-preview-errors');
    errBox.classList.toggle('hidden', built.ok);
    if (!built.ok) errBox.textContent = built.errors.join(' · ');

    const fileNames = Object.keys(built.files);
    if (built.ok && built.tarBytes) {
      $('cfg-tar-summary').textContent = `${fileNames.length} file(s) packed (${fmtKb(built.tarBytes.length)} ustar): ${fileNames.join(', ')}`;
      $('btn-download-cfgtar').disabled = false;
      $('cfg-preview-code').textContent = fileNames
        .map((k) => `// ${k}\n${built.files[k]}`)
        .join('\n\n');
    } else {
      $('cfg-tar-summary').textContent = built.ok
        ? 'No configuration files enabled yet.'
        : 'Fix configuration validation errors above.';
      $('btn-download-cfgtar').disabled = true;
      $('cfg-preview-code').textContent = '{}';
    }
  }

  // ---- Asset Resolution ----

  async _resolveFirmwareBytes() {
    if (this.localFirmware) return this.localFirmware;
    const m = this._matchedAssets();
    if (!m.firmware) {
      throw new Error(`No release firmware matched ${this.selectedBoard.name}. Drag and drop a local .uf2 or .bin file.`);
    }
    this.log('info', `Downloading ${m.firmware.name}...`);
    const bytes = await downloadAssetBytes(m.firmware, {
      corsPrefix: $('cors-proxy-prefix').value,
      onProgress: (p) => this.setTelemetry({
        status: `Downloading ${m.firmware.name}…`,
        pct: p.pct,
        doneBytes: p.doneBytes,
        totalBytes: p.totalBytes,
        detail: m.firmware.name,
      }),
    });
    return { name: m.firmware.name, bytes };
  }

  async _downloadSelectedFirmware() {
    try {
      const fw = await this._resolveFirmwareBytes();
      triggerDownload(fw.bytes, fw.name);
      this.log('ok', `Saved ${fw.name} (${fmtKb(fw.bytes.length)})`);
    } catch (e) {
      this.log('err', e.message);
    }
  }

  // ---- Pause / Continue Helper ----

  _waitForContinue(message) {
    this.log('warn', message);
    this.setTelemetry({ status: message, pct: 100, detail: 'Paused — click Continue / Reboot Now' });
    this.setPhaseBadge('Paused', 'warn');
    $('btn-continue').classList.remove('hidden');
    return new Promise((resolve) => {
      this._pauseResolve = resolve;
    });
  }

  // ---- Main Provisioning Pipeline ----

  async runPipeline({ mode = 'all' } = {}) {
    if (this.busy) return;
    this.busy = true;
    $('btn-start').disabled = true;
    $('btn-flash-only').disabled = true;
    $('btn-deploy-only').disabled = true;
    $('complete-banner').classList.add('hidden');

    const doFlash = mode === 'flash' || (mode === 'all' && $('chk-step-flash').checked);
    const doWebTar = mode === 'deploy' || (mode === 'all' && $('chk-step-webtar').checked);
    const doCfgTar = mode === 'deploy' || (mode === 'all' && $('chk-step-cfgtar').checked);
    const autoReboot = $('chk-auto-reboot').checked;

    const board = this.selectedBoard;
    const onProgress = (p) => this.setTelemetry({
      status: `${p.phase ? p.phase[0].toUpperCase() + p.phase.slice(1) : 'Working'}…`,
      ...p,
    });

    try {
      this.setStepState(1, 'done', board.id);
      this.setStepState(2, null, doFlash ? 'Pending' : 'Skipped');
      this.setStepState(3, null, (doWebTar || doCfgTar || this.customTars.length) ? 'Pending' : 'Skipped');
      this.setStepState(4, null, 'Pending');

      // ---- STEP 2: FLASH BOOTLOADER FIRMWARE ----
      if (doFlash) {
        this.setStepState(2, 'active', 'Downloading…');
        this.setPhaseBadge('Flashing', 'accent');
        const fw = await this._resolveFirmwareBytes();
        let fwBytesToFlash = fw.bytes;
        let extraEraseRanges = [];

        // Optional in-browser LittleFS config injection for Factory Images
        if ($('chk-factory-inject-lfs')?.checked && this.lfsWasmReady && board.lfsSize > 0) {
          const cfgBuilt = buildConfigFiles(this._readConfigState());
          if (!cfgBuilt.ok) {
            throw new Error(`Configuration error: ${cfgBuilt.errors.join('; ')}`);
          }
          if (cfgBuilt.files.length > 0) {
            if (board.flasher === 'picoboot') {
              const lfsBase = (0x10000000 + board.lfsOffset) >>> 0;
              const extracted = extractAddressRange(fwBytesToFlash, lfsBase, board.lfsSize);
              const patchedLfs = await injectFilesIntoLfs(extracted.data, cfgBuilt.files, {
                blockSize: 4096,
                formatIfNeeded: extracted.foundBlocks === 0,
              });
              const fam = extracted.familyId || (board.mcu === 'rp2040' ? UF2_FAMILY.RP2040 : UF2_FAMILY.ABSOLUTE);
              fwBytesToFlash = patchUf2WithLfs(fwBytesToFlash, lfsBase, patchedLfs, fam);
              extraEraseRanges = [{ addr: lfsBase, size: board.lfsSize }];
              this.log('ok', `Injected ${cfgBuilt.files.length} config file(s) into Factory UF2 LittleFS @ 0x${lfsBase.toString(16)}`);
            } else {
              const pt = parseEspPartitionTable(fwBytesToFlash);
              if (pt.littlefs) {
                const slice = fwBytesToFlash.subarray(pt.littlefs.offset, pt.littlefs.offset + pt.littlefs.size);
                const lfsIn = new Uint8Array(pt.littlefs.size).fill(0xff);
                lfsIn.set(slice, 0);
                const patchedLfs = await injectFilesIntoLfs(lfsIn, cfgBuilt.files, {
                  blockSize: 4096,
                  formatIfNeeded: slice.every((b) => b === 0xff),
                });
                fwBytesToFlash = patchEspMergedBinWithLfs(fwBytesToFlash, patchedLfs);
                this.log('ok', `Injected ${cfgBuilt.files.length} config file(s) into ESP32 Factory LittleFS @ 0x${pt.littlefs.offset.toString(16)}`);
              }
            }
          }
        }

        if (board.flasher === 'picoboot') {
          const method = $('rp2-method').value;
          if (method === 'download') {
            triggerDownload(fwBytesToFlash, fw.name);
            this.log('ok', `Downloaded ${fw.name}. Copy it onto the mounted RPI-RP2 / RP2350 drive.`);
            this.setStepState(2, 'done', 'Downloaded .uf2');
          } else if (method === 'drive') {
            this.setStepState(2, 'active', 'Writing UF2 drive…');
            await flashUf2ToMassStorage(fwBytesToFlash, fw.name, {
              onLog: (l, m) => this.log(l, m),
              onProgress,
            });
            this.setStepState(2, 'done', 'Copied to drive');
          } else {
            this.setStepState(2, 'active', 'PICOBOOT USB…');
            const pb = new PicobootFlasher({
              onLog: (l, m) => this.log(l, m),
              onProgress,
            });
            this.activeFlasher = pb;
            await pb.connect({ mcuHint: board.mcu });
            await pb.flashUf2(fwBytesToFlash, { reboot: autoReboot, extraEraseRanges });
            if (!autoReboot) {
              await this._waitForContinue('Flash complete. Click "Continue / Reboot Now" to reboot out of PICOBOOT.');
              await pb.rebootNow();
            }
            this.activeFlasher = null;
            this.setStepState(2, 'done', 'PICOBOOT flashed');
          }
        } else {
          this.setStepState(2, 'active', 'ESP32 ROM…');
          const esp = new EspRomFlasher({
            onLog: (l, m) => this.log(l, m),
            onProgress,
          });
          this.activeFlasher = esp;
          await esp.connect({ baudRate: 115200 });
          await esp.flashBinary(fwBytesToFlash, {
            offset: board.flashOffset || 0x0,
            flashSizeMB: board.flashMB || 4,
            compress: $('chk-esp-deflate').checked,
            verifyMd5: $('chk-esp-md5').checked,
            reboot: autoReboot,
            flashBaud: Number($('esp-baud').value) || 460800,
          });
          if (!autoReboot) {
            await this._waitForContinue('ESP32 flash complete. Click "Continue / Reboot Now" to reset the board.');
            await esp.hardReset();
          }
          this.activeFlasher = null;
          this.setStepState(2, 'done', 'ESP32 flashed');
        }
      }

      // ---- STEP 3: DEPLOY STREAMABLE TARS (Web UI + PEX + Custom + LIVE Config Tar) ----
      // Notice we read the Configuration Panel RIGHT HERE, AFTER flashing completes,
      // so any edits made while firmware was flashing are automatically included!
      const tarsToDeploy = [];

      if (doWebTar && board.defaultWebTar !== 'none') {
        if (this.localWebTar) {
          tarsToDeploy.push({ label: this.localWebTar.name, bytes: this.localWebTar.bytes, allowCfg: false });
        } else {
          const m = this._matchedAssets();
          if (m.webTar) {
            this.log('info', `Downloading default web UI tar (${m.webTar.name})...`);
            const bytes = await downloadAssetBytes(m.webTar, {
              corsPrefix: $('cors-proxy-prefix').value,
              onProgress: (p) => this.setTelemetry({ status: `Downloading ${m.webTar.name}…`, ...p, detail: m.webTar.name }),
            });
            tarsToDeploy.push({ label: m.webTar.name, bytes, allowCfg: false });
          } else {
            this.log('warn', 'No matching default web UI tar found in release; skipping web UI tar.');
          }
        }
      }

      if (doWebTar && $('chk-pex-tar').checked) {
        const m = this._matchedAssets();
        if (m.pexTar) {
          this.log('info', `Downloading PEX drivers tar (${m.pexTar.name})...`);
          const bytes = await downloadAssetBytes(m.pexTar, {
            corsPrefix: $('cors-proxy-prefix').value,
            onProgress: (p) => this.setTelemetry({ status: `Downloading ${m.pexTar.name}…`, ...p, detail: m.pexTar.name }),
          });
          tarsToDeploy.push({ label: m.pexTar.name, bytes, allowCfg: false });
        }
      }

      if (mode !== 'flash') {
        for (const ct of this.customTars) {
          tarsToDeploy.push({ label: ct.name, bytes: ct.bytes, allowCfg: false });
        }
      }

      if (doCfgTar) {
        const cfgState = this._readConfigState();
        const built = buildConfigTar(cfgState);
        if (!built.ok) {
          throw new Error(`Configuration error: ${built.errors.join('; ')}`);
        }
        if (built.tarBytes) {
          tarsToDeploy.push({ label: 'btgw-config.tar', bytes: built.tarBytes, allowCfg: true });
        } else {
          this.log('info', 'No configuration sections enabled — skipping config tar.');
        }
      }

      if (tarsToDeploy.length > 0) {
        this.setStepState(3, 'active', `Connecting (${this.transportKind})…`);
        this.setPhaseBadge('Deploying TARs', 'accent');

        if (doFlash) {
          this.log('info', 'Waiting 2.5s for board to boot into BTGW firmware before connecting…');
          await new Promise((r) => setTimeout(r, 2500));
        }

        const transport = await this._connectTransport();
        this.activeTransport = transport;

        for (let i = 0; i < tarsToDeploy.length; i++) {
          const item = tarsToDeploy[i];
          this.setStepState(3, 'active', `[${i + 1}/${tarsToDeploy.length}] ${item.label}`);
          await deployTarArchive(transport, item.bytes, {
            label: item.label,
            allowCfg: item.allowCfg,
            onProgress,
            onLog: (l, m) => this.log(l, m),
          });
        }
        this.setStepState(3, 'done', `${tarsToDeploy.length} archive(s)`);

        // ---- STEP 4: REBOOT ----
        this.setStepState(4, 'active', 'Rebooting…');
        if (!autoReboot) {
          await this._waitForContinue('Deployment complete. Click "Continue / Reboot Now" to send sys.reboot.');
        }
        await transport.reboot();
        this.activeTransport = null;
        this.setStepState(4, 'done', 'Rebooted');
      } else {
        this.setStepState(4, 'done', 'Ready');
      }

      this.setPhaseBadge('Complete', 'ok');
      this.setTelemetry({
        status: 'Provisioning complete!',
        pct: 100,
        detail: 'All selected steps finished',
        tone: 'ok',
      });
      this._updateHostedLinks();
      $('complete-banner').classList.remove('hidden');
      this.log('ok', 'All provisioning steps completed successfully.');
    } catch (err) {
      this.log('err', err?.message || String(err));
      this.setPhaseBadge('Error', 'warn');
      this.setTelemetry({
        status: `Error: ${err?.message || err}`,
        pct: 100,
        detail: 'See log below',
        tone: 'err',
      });
      if ($('pipe-2').classList.contains('active')) this.setStepState(2, 'error', 'Failed');
      if ($('pipe-3').classList.contains('active')) this.setStepState(3, 'error', 'Failed');
      if ($('pipe-4').classList.contains('active')) this.setStepState(4, 'error', 'Failed');
    } finally {
      if (this.activeFlasher) {
        try { await this.activeFlasher.disconnect(); } catch {}
        this.activeFlasher = null;
      }
      if (this.activeTransport) {
        try { await this.activeTransport.disconnect(); } catch {}
        this.activeTransport = null;
      }
      $('btn-continue').classList.add('hidden');
      this.busy = false;
      $('btn-start').disabled = false;
      $('btn-flash-only').disabled = false;
      $('btn-deploy-only').disabled = false;
    }
  }

  async _connectTransport() {
    if (this.transportKind === 'serial') {
      const t = new SerialRpcTransport({ onLog: (l, m) => this.log(l, m) });
      await t.connect({ baudRate: Number($('serial-baud').value) || 115200 });
      try {
        const info = await t.call('sys.info', {}, { retries: 3, timeoutMs: 4000 });
        this.log('ok', `Connected to ${info?.board || 'BTGW'} ${info?.version || ''}`);
      } catch (e) {
        this.log('sys', `sys.info probe note: ${e.message}`);
      }
      return t;
    }
    if (this.transportKind === 'ble') {
      const t = new BleNusRpcTransport({ onLog: (l, m) => this.log(l, m) });
      await t.connect();
      try {
        const info = await t.call('sys.info', {}, { retries: 3, timeoutMs: 5000 });
        this.log('ok', `Connected to ${info?.board || 'BTGW'} ${info?.version || ''}`);
      } catch {}
      return t;
    }
    const host = $('http-host').value.trim() || '192.168.8.1';
    const t = new HttpWsTransport({ host, onLog: (l, m) => this.log(l, m) });
    try {
      await t.probe();
    } catch (e) {
      this.log('warn', `HTTP/WS probe warning (${e.message}) — attempting transfer anyway`);
    }
    return t;
  }

  async rebootDeviceNow() {
    try {
      const t = await this._connectTransport();
      await t.reboot();
      this.log('ok', 'Reboot command sent.');
    } catch (e) {
      this.log('err', `Reboot failed: ${e.message}`);
    }
  }
}

if (typeof document !== 'undefined') {
  window.__btgwInstaller = new InstallerApp();
}
