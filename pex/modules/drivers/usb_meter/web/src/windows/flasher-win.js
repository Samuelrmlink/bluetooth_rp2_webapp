// KM003C DFU Flasher Window (`usb_meter.flasher`).
//
// Full parity with km003c_rp2_webapp's FirmwareFlasher pane:
// - Parses official .mencrypt (and optional .bin) images locally (mencrypt.js)
// - Enforces model & HW 2.1 legacy (0x6FFFE) vs HW 2.4+ ceiling checks
// - Persists staged sidecar `var/km003c_fw.meta` via BTGW FS so re-flashing the
//   same (crc, size) skips re-upload, plus `Clear staged` button
// - Auto-attaches 300 ms progress polling on mount/show if board DFU is active
// - Smooth progress bar (`transition: width .3s linear`), best-effort WakeLock,
//   `localStorage` Last flash summary banner, collapsible copyable Flash Log,
//   and official Cloud firmware browser (pure-JS HMAC-SHA1 OSS signer + fallback).

import { parseMencrypt, checkFirmwareCompat, bootGen, LEGACY_APP_CEILING } from '../mencrypt.js';
import { Cloud } from '../flash/cloud.js';
import { fwLabel, buildLabel, cloudFileName } from '../flash/fw-name.js';
import { askConfirm, copyWithToast, syncSelectOptions, toast } from '../host-deps.js';
import { WIN_IDS } from '../state.js';

const STAGE_BIN = 'var/km003c_fw.bin';
const STAGE_META = 'var/km003c_fw.meta';
const LAST_KEY = 'btgw.usb_meter.flashLast';
const POLL_MS = 300;
const ACTIVE_STATES = new Set(['arming', 'erasing', 'writing', 'verifying', 'jumping', 'waiting_boot', 'rebooting', 'running', 'flashing']);

const kib = (n) => `${(Number(n || 0) / 1024).toFixed(1)} KiB`;

function esc(s) {
  return String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
}

function crc32(bytes) {
  let c = 0xffffffff;
  for (let i = 0; i < bytes.length; i++) {
    c ^= bytes[i];
    for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (c & 1 ? 0xedb88320 : 0);
  }
  return (c ^ 0xffffffff) >>> 0;
}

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
    this._stagedMeta = null;
    this._busy = false;
    this._resuming = false;
    this._pollTimer = null;
    this._wakeLock = null;
    this._logLines = [];
    this._logOpen = false;
    this._cloud = new Cloud('');
    this._cloudOpen = false;
    this._cloudBusy = false;

    el.innerHTML = `
      <div class="um-pane um-flasher-pane">
        <div class="um-bar">
          <select class="um-f-meter" aria-label="Meter to flash"></select>
          <button type="button" class="pane-btn um-f-pick">Choose .mencrypt…</button>
          <input type="file" class="um-f-file" hidden accept=".mencrypt,.bin">
          <button type="button" class="pane-btn um-f-flash" disabled>Flash Firmware…</button>
          <span class="um-spacer"></span>
          <button type="button" class="pane-btn um-f-refresh">Refresh</button>
        </div>
        <div class="um-body um-f-drop">
          <div class="um-warn-box um-f-boot-box" hidden>
            <div class="um-warn-title">⚠ Meter detected in DFU Bootloader mode</div>
            <div class="dim">Choose a .mencrypt (or use the staged image) to recover firmware, or click "Boot Existing App" if its application flash is intact.</div>
            <div class="um-row">
              <button type="button" class="pane-btn um-f-bootapp">Boot Existing App (0x08)</button>
            </div>
          </div>

          <div class="um-row um-f-stage-row" hidden>
            <span class="um-f-stage-msg dim"></span>
            <span class="um-spacer"></span>
            <button type="button" class="pane-btn um-f-stage-clear">Clear staged</button>
          </div>

          <div class="um-sec">
            <h4>Target Device</h4>
            <dl class="um-dl um-f-dev-dl"><dt>Status</dt><dd class="dim">Select a DFU-capable meter.</dd></dl>
          </div>

          <div class="um-sec">
            <h4>Firmware Image (.mencrypt / .bin)</h4>
            <dl class="um-dl um-f-fw-dl"><dt>File</dt><dd class="dim">No firmware selected — click Choose or drop a .mencrypt file here.</dd></dl>
            <div class="um-err um-f-compat"></div>
          </div>

          <div class="um-sec">
            <h4>DFU Progress</h4>
            <div class="um-f-prog-label dim" hidden></div>
            <div class="um-prog um-f-prog"><div class="um-f-bar"></div></div>
            <div class="um-f-warn dim" hidden>The board runs DFU autonomously — you can reload or reopen this window to reattach to progress.</div>
            <div class="um-f-state dim" role="status" aria-live="polite">Pick a meter and a firmware file.</div>
            <div class="um-f-last dim" hidden></div>
          </div>

          <div class="um-sec um-f-cloud-sec">
            <div class="um-row">
              <button type="button" class="pane-btn um-f-cloud-btn" aria-expanded="false">☁ Cloud firmware…</button>
              <span class="um-f-cloud-msg dim"></span>
            </div>
            <div class="um-f-cloud-list" hidden></div>
          </div>

          <div class="um-sec um-f-log-sec">
            <div class="um-row">
              <button type="button" class="pane-btn um-f-log-toggle" aria-expanded="false">Flash log</button>
              <button type="button" class="pane-btn um-f-log-copy" hidden>Copy</button>
              <span class="um-f-log-msg dim"></span>
            </div>
            <pre class="um-f-log-pre" tabindex="0" hidden></pre>
          </div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._meterSel = q('.um-f-meter');
    this._pickBtn = q('.um-f-pick');
    this._fileIn = q('.um-f-file');
    this._flashBtn = q('.um-f-flash');
    this._dropEl = q('.um-f-drop');
    this._bootBox = q('.um-f-boot-box');
    this._bootAppBtn = q('.um-f-bootapp');
    this._stageRow = q('.um-f-stage-row');
    this._stageMsg = q('.um-f-stage-msg');
    this._stageClearBtn = q('.um-f-stage-clear');
    this._devDl = q('.um-f-dev-dl');
    this._fwDl = q('.um-f-fw-dl');
    this._compatEl = q('.um-f-compat');
    this._progLabel = q('.um-f-prog-label');
    this._bar = q('.um-f-bar');
    this._warnEl = q('.um-f-warn');
    this._stateEl = q('.um-f-state');
    this._lastEl = q('.um-f-last');
    this._cloudBtn = q('.um-f-cloud-btn');
    this._cloudMsg = q('.um-f-cloud-msg');
    this._cloudList = q('.um-f-cloud-list');
    this._logToggle = q('.um-f-log-toggle');
    this._logCopy = q('.um-f-log-copy');
    this._logMsg = q('.um-f-log-msg');
    this._logPre = q('.um-f-log-pre');

    try {
      const last = localStorage?.getItem?.(LAST_KEY);
      if (last) this._setLast(last, false);
    } catch {}

    this._wireEvents(q);
    this._unsub = store.subscribe((reason) => {
      if (reason === 'samples' || reason === 'view-window' || reason === 'pd') return;
      this._dirty = true;
    });
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.FLASHER, [
      { keys: 'H/J/K/L', label: 'controls' },
      { keys: 'Space / Enter', label: 'press / toggle' },
      { keys: 'Tab', label: 'step target meter' },
      { keys: 'Alt+HJKL', label: 'focus window' },
    ]) || null;
  }

  _wireEvents(q) {
    this._meterSel.addEventListener('change', () => {
      this._devId = Number(this._meterSel.value) || 0;
      this._dirty = true;
    });
    this._pickBtn.addEventListener('click', () => this._fileIn.click());
    this._fileIn.addEventListener('change', () => {
      const f = this._fileIn.files?.[0];
      this._fileIn.value = '';
      if (f) this._loadFile(f);
    });
    q('.um-f-refresh').addEventListener('click', () => {
      this.store.refreshAll();
      this._syncStaged();
      this._checkActiveJob();
    });
    this._flashBtn.addEventListener('click', () => this._startFlash());
    this._bootAppBtn.addEventListener('click', () => this._bootApp());
    this._stageClearBtn.addEventListener('click', () => this._clearStaged());
    this._cloudBtn.addEventListener('click', () => this._toggleCloud());
    this._logToggle.addEventListener('click', () => this._setLogOpen(!this._logOpen));
    this._logCopy.addEventListener('click', () => {
      copyWithToast(this._logPre.textContent || '', 'Flash log copied');
      this._logMsg.textContent = 'Copied.';
      setTimeout(() => { this._logMsg.textContent = ''; }, 2000);
    });

    // Drag & drop .mencrypt/.bin onto flasher body
    this._dropEl.addEventListener('dragover', (e) => {
      e.preventDefault();
      this._dropEl.classList.add('is-drop');
    });
    this._dropEl.addEventListener('dragleave', () => this._dropEl.classList.remove('is-drop'));
    this._dropEl.addEventListener('drop', (e) => {
      e.preventDefault();
      this._dropEl.classList.remove('is-drop');
      const f = e.dataTransfer?.files?.[0];
      if (f) this._loadFile(f);
    });
  }

  // --- Diagnostic Flash Log -------------------------------------------------

  _log(line) {
    const t = new Date();
    const ts = `${String(t.getHours()).padStart(2, '0')}:${String(t.getMinutes()).padStart(2, '0')}:${String(t.getSeconds()).padStart(2, '0')}`;
    this._logLines.push(`[${ts}] ${line}`);
    if (this._logLines.length > 300) this._logLines.splice(0, this._logLines.length - 300);
    this._logPre.textContent = this._logLines.join('\n');
    this._logCopy.hidden = !this._logOpen || this._logLines.length === 0;
  }

  _setLogOpen(open) {
    this._logOpen = !!open;
    this._logPre.hidden = !this._logOpen;
    this._logCopy.hidden = !this._logOpen || this._logLines.length === 0;
    this._logToggle.textContent = this._logOpen ? 'Flash log ✕' : 'Flash log';
    this._logToggle.setAttribute('aria-expanded', this._logOpen ? 'true' : 'false');
  }

  // --- Last flash summary banner (localStorage) -----------------------------

  _setLast(text, persist = true) {
    if (!text) { this._lastEl.hidden = true; return; }
    this._lastEl.textContent = text;
    this._lastEl.hidden = false;
    if (persist) {
      try { localStorage?.setItem?.(LAST_KEY, text); } catch {}
    }
  }

  _recordLast(ok, target, name, version, err = '') {
    const t = new Date();
    const hhmm = `${String(t.getHours()).padStart(2, '0')}:${String(t.getMinutes()).padStart(2, '0')}`;
    const what = fwLabel(name, version) || 'firmware';
    this._setLast(
      ok
        ? `Last flash (${hhmm}): ✓ ${target} ← ${what}`
        : `Last flash (${hhmm}): ✗ ${target} ← ${what} — ${err || 'failed'}`,
      true,
    );
  }

  // --- Wake Lock (best-effort) ----------------------------------------------

  async _acquireWakeLock() {
    try {
      if (typeof navigator !== 'undefined' && navigator.wakeLock?.request) {
        this._wakeLock = await navigator.wakeLock.request('screen');
      }
    } catch {
      this._wakeLock = null;
    }
  }

  _releaseWakeLock() {
    try { this._wakeLock?.release?.(); } catch {}
    this._wakeLock = null;
  }

  // --- Sidecar persistence (`var/km003c_fw.meta`) ---------------------------

  async _readStagedMeta() {
    const r = await this.store.fsReadText(STAGE_META);
    if (!r || !r.ok || !r.text) return null;
    try {
      const j = JSON.parse(r.text);
      return j && typeof j.crc === 'number' && typeof j.size === 'number' ? j : null;
    } catch {
      return null;
    }
  }

  async _writeStagedMeta(fw, name, byteLen) {
    const payload = JSON.stringify({
      version: fw.version || '',
      size: fw.size >>> 0,
      crc: fw.crc >>> 0,
      date: fw.date || '',
      model: fw.model || 'KM003C',
      bytes: byteLen >>> 0,
      name: String(name || '').slice(0, 255),
    });
    return this.store.fsWriteBytes(STAGE_META, payload);
  }

  async _syncStaged() {
    const meta = await this._readStagedMeta().catch(() => null);
    this._stagedMeta = meta;
    if (meta) {
      const lbl = fwLabel(meta.name, meta.version) || 'firmware';
      this._stageMsg.textContent = `Staged on board: ${lbl} (${kib(meta.bytes || meta.size)})`;
      this._stageRow.hidden = false;
      // Adopt staged image when no other local file is picked
      if (!this._fw || this._fw.__staged) {
        this._fw = {
          model: meta.model || 'KM003C',
          version: meta.version || '',
          date: meta.date || '',
          size: meta.size >>> 0,
          crc: meta.crc >>> 0,
          bytes: meta.bytes >>> 0,
          body: new Uint8Array(0),
          changelog: '',
          __staged: true,
          trimmedCipher: () => new Uint8Array(0),
        };
        this._fwName = meta.name || '';
      }
    } else {
      this._stageRow.hidden = true;
      this._stageMsg.textContent = '';
      if (this._fw?.__staged) {
        this._fw = null;
        this._fwName = '';
      }
    }
    this._dirty = true;
  }

  async _clearStaged() {
    if (this._busy) return;
    this._stageClearBtn.disabled = true;
    try {
      await this.store.fsRemove(STAGE_BIN);
      await this.store.fsRemove(STAGE_META);
      this._log('Cleared staged firmware (var/km003c_fw.bin + .meta)');
      if (this._fw?.__staged) {
        this._fw = null;
        this._fwName = '';
      }
      this._stagedMeta = null;
      this._stageRow.hidden = true;
      toast('Cleared staged firmware');
    } catch (e) {
      toast(`Clear failed: ${e.message}`);
    } finally {
      this._stageClearBtn.disabled = false;
      this._dirty = true;
    }
  }

  // --- Cloud Firmware Browser (Aliyun OSS HMAC-SHA1 + Bundled Fallback) -----

  _toggleCloud() {
    this._cloudOpen = !this._cloudOpen;
    this._cloudList.hidden = !this._cloudOpen;
    this._cloudBtn.textContent = this._cloudOpen ? '☁ Cloud firmware ✕' : '☁ Cloud firmware…';
    this._cloudBtn.setAttribute('aria-expanded', this._cloudOpen ? 'true' : 'false');
    if (this._cloudOpen) this._loadCloud();
    else {
      this._cloudList.replaceChildren();
      this._cloudMsg.textContent = '';
    }
  }

  async _loadCloud() {
    if (this._cloudBusy) return;
    this._cloudBusy = true;
    this._cloudMsg.textContent = 'Fetching firmware list…';
    try {
      const items = await this._cloud.list();
      this._cloudMsg.textContent = `${items.length} official versions${this._cloud.bundled ? ' (bundled index)' : ''}`;
      const frag = document.createDocumentFragment();
      for (const it of items) {
        const row = document.createElement('div');
        row.className = 'um-cloud-row';
        const fname = cloudFileName(it.key);
        const tags = [
          it.isLatest ? '<span class="um-badge ok">latest</span>' : '',
          it.isStable ? '<span class="um-badge warn">stable</span>' : '',
        ].join('');
        row.innerHTML =
          `<span class="um-cloud-ver um-mono">v${esc(it.version)}</span>`
          + `<span class="um-cloud-file dim">${esc(fname)}</span>`
          + `<span class="um-cloud-size dim um-mono">${kib(it.size)}</span>`
          + tags
          + `<span class="um-spacer"></span>`
          + `<button type="button" class="pane-btn um-cloud-dl">Download</button>`;
        const dlBtn = row.querySelector('.um-cloud-dl');
        dlBtn.addEventListener('click', async () => {
          dlBtn.disabled = true;
          try {
            await this._cloud.download(it.key);
            this._cloudMsg.textContent = `Downloading ${fname} — then pick it with "Choose .mencrypt…".`;
            this._log(`Started signed OSS download: ${fname}`);
          } catch (e) {
            this._cloudMsg.textContent = `Download failed: ${e.message}`;
          } finally {
            dlBtn.disabled = false;
          }
        });
        frag.appendChild(row);
      }
      this._cloudList.replaceChildren(frag);
    } catch (e) {
      this._cloudMsg.textContent = `Cloud list failed: ${e.message}`;
    } finally {
      this._cloudBusy = false;
    }
  }

  // --- Meter selection & local file parsing ---------------------------------

  _dfuMeters() {
    return [...this.store.meters.values()].filter((m) => m.desc.caps.dfu || m.desc.isBootloader);
  }

  _selectedMeter() {
    const list = this._dfuMeters();
    return list.find((m) => m.devId === this._devId) || list[0] || null;
  }

  async _loadFile(f) {
    if (!f || this._busy) return;
    try {
      const bytes = new Uint8Array(await f.arrayBuffer());
      if (/\.bin$/i.test(f.name)) {
        const c = crc32(bytes);
        this._fw = {
          model: 'KM003C',
          version: '',
          date: '',
          size: bytes.length,
          crc: c,
          body: bytes,
          changelog: '',
          trimmedCipher: () => bytes,
        };
      } else {
        this._fw = parseMencrypt(bytes);
      }
      this._fwName = f.name;
      const lbl = fwLabel(f.name, this._fw.version) || f.name;
      this._log(`Loaded ${lbl} (${kib(this._fw.size)}, CRC 0x${this._fw.crc.toString(16).padStart(8, '0')})`);
      this._stateEl.textContent = `Loaded ${lbl} (${kib(this._fw.size)}).`;
    } catch (e) {
      this._fw = null;
      this._fwName = '';
      this._log(`File parse error (${f.name}): ${e.message}`);
      this._stateEl.textContent = `Invalid firmware file: ${e.message}`;
    }
    this._dirty = true;
  }

  // --- Auto-attach to active board DFU job on mount / reload ----------------

  async _checkActiveJob() {
    if (this._busy || this._resuming) return;
    const m = this._selectedMeter();
    if (!m || !this.store.ws?.connected) return;
    try {
      const s = await this.store.control(m.devId, 'dfu_status');
      const st = String(s?.state || '').toLowerCase();
      const isActive = (s?.active === true || ACTIVE_STATES.has(st)) && s?.result !== 1 && s?.result !== 2;
      if (!isActive) return;
      this._resuming = true;
      this._busy = true;
      this._warnEl.hidden = false;
      this._progLabel.hidden = false;
      this._progLabel.textContent = `Reattaching to active board DFU (${s.version || m.desc.serial || `#${m.devId}`})…`;
      this._log(`Reattached to active board DFU: state=${st} pct=${s.pct ?? 0}%`);
      this._dirty = true;
      await this._acquireWakeLock();
      this._pollStatus(m.devId, m.desc.serial || `#${m.devId}`, this._fwName || s.name || '', s.version || this._fw?.version || '');
    } catch {
      /* no active job or unsupported */
    }
  }

  // --- Flash flow with sidecar skip-upload ----------------------------------

  async _startFlash() {
    const m = this._selectedMeter();
    if (!m || !this._fw || this._busy) return;
    const compatErr = checkFirmwareCompat(this._fw, m.desc);
    if (compatErr) { toast(compatErr); return; }

    const target = m.desc.isBootloader ? 'bootloader meter' : (m.desc.serial || `#${m.devId}`);
    const label = fwLabel(this._fwName, this._fw.version) || 'firmware';
    const ok = await askConfirm(this.app, {
      title: m.desc.isBootloader ? 'Recover Meter Firmware?' : 'Flash Meter Firmware?',
      message: `Flash ${label} (${kib(this._fw.size)}) to ${m.desc.model} ${target}? Do not unplug the meter during flashing.`,
      ok: m.desc.isBootloader ? 'Recover Firmware' : 'Flash Firmware',
      danger: true,
    });
    if (!ok) return;

    this._busy = true;
    this._warnEl.hidden = false;
    this._progLabel.hidden = false;
    this._progLabel.textContent = `Flashing ${label} → ${target}`;
    this._bar.style.width = '4%';
    this._dirty = true;
    await this._acquireWakeLock();

    try {
      const staged = this._stagedMeta || await this._readStagedMeta().catch(() => null);
      const alreadyStaged = !!(
        staged
        && (staged.crc >>> 0) === (this._fw.crc >>> 0)
        && (staged.size >>> 0) === (this._fw.size >>> 0)
      );

      if (alreadyStaged) {
        this._log(`Skipping upload: matching (crc=0x${this._fw.crc.toString(16)}, size=${this._fw.size}) already staged in ${STAGE_BIN}`);
        if (this._fwName && staged.name !== this._fwName) {
          await this._writeStagedMeta(this._fw, this._fwName, staged.bytes || this._fw.size).catch(() => {});
        }
        this._bar.style.width = '18%';
        this._stateEl.textContent = 'Matching image already staged on board — starting DFU…';
      } else {
        if (this._fw.__staged) throw new Error('Staged image body unavailable; choose file again');
        const cipher = this._fw.trimmedCipher();
        this._log(`Staging ${cipher.length} bytes to ${STAGE_BIN}…`);
        this._stateEl.textContent = `Uploading ${this._fwName} (${kib(cipher.length)}) to board…`;
        const wr = await this.store.fsWriteBytes(STAGE_BIN, cipher);
        if (wr && wr.ok === false) throw new Error(wr.error || 'staging upload failed');
        await this._writeStagedMeta(this._fw, this._fwName, cipher.length).catch(() => {});
        this._log(`Staged ${STAGE_BIN} + ${STAGE_META}`);
        await this._syncStaged();
        this._bar.style.width = '20%';
      }

      this._log(`Calling dfu_start (dev=${m.devId}, size=${this._fw.size}, crc=0x${this._fw.crc.toString(16)}, recover=${!!m.desc.isBootloader})`);
      this._stateEl.textContent = 'Starting autonomous DFU on board…';
      await this.store.control(m.devId, 'dfu_start', {
        path: STAGE_BIN,
        size: this._fw.size,
        crc: this._fw.crc,
        version: this._fw.version,
        date: this._fw.date,
        model: this._fw.model || 'KM003C',
        recover: !!m.desc.isBootloader,
      });
      this._pollStatus(m.devId, target, this._fwName, this._fw.version);
    } catch (e) {
      this._busy = false;
      this._warnEl.hidden = true;
      this._progLabel.hidden = true;
      this._bar.style.width = '0%';
      this._stateEl.textContent = `DFU failed: ${e.message}`;
      this._log(`DFU start failed: ${e.message}`);
      this._recordLast(false, target, this._fwName, this._fw?.version, e.message);
      this._setLogOpen(true);
      this._releaseWakeLock();
      this._dirty = true;
    }
  }

  _pollStatus(devId, target, fwName, version) {
    clearInterval(this._pollTimer);
    let lastPhase = '';
    this._pollTimer = setInterval(async () => {
      try {
        const s = await this.store.control(devId, 'dfu_status');
        const state = String(s?.state || 'working');
        const pct = Math.max(0, Math.min(100, Number(
          s?.total > 0 && s?.sent !== undefined
            ? (s.sent * 100) / s.total
            : (s?.pct ?? 0),
        )));
        this._bar.style.width = `${pct.toFixed(1)}%`;
        this._stateEl.textContent = `DFU ${state} — ${Math.round(pct)}%${s?.sent && s?.total ? ` (${kib(s.sent)} / ${kib(s.total)})` : ''}`;
        if (state !== lastPhase) {
          lastPhase = state;
          this._log(`Phase: ${state} (${Math.round(pct)}%)`);
        }

        if (state === 'done' || s?.result === 1) {
          clearInterval(this._pollTimer);
          this._pollTimer = null;
          this._busy = false;
          this._resuming = false;
          this._warnEl.hidden = true;
          this._progLabel.hidden = true;
          this._bar.style.width = '100%';
          this._stateEl.textContent = '✓ DFU complete — meter rebooting into new firmware.';
          this._log('DFU complete ✓');
          this._recordLast(true, target, fwName, version);
          this._releaseWakeLock();
          toast('KM003C firmware flashed successfully');
          this.store.refreshAll();
          this._dirty = true;
        } else if (state === 'error' || s?.result === 2) {
          clearInterval(this._pollTimer);
          this._pollTimer = null;
          this._busy = false;
          this._resuming = false;
          this._warnEl.hidden = true;
          this._progLabel.hidden = true;
          const errMsg = s?.error || 'failed on board';
          this._stateEl.textContent = `DFU error: ${errMsg} (meter stays in bootloader; retry or Boot App).`;
          this._log(`DFU error: ${errMsg}`);
          this._recordLast(false, target, fwName, version, errMsg);
          this._setLogOpen(true);
          this._releaseWakeLock();
          this._dirty = true;
        }
      } catch {
        // Transient error during meter USB re-enumeration; keep polling
      }
    }, POLL_MS);
  }

  async _bootApp() {
    const m = this._selectedMeter();
    if (!m || this._busy) return;
    try {
      await this.store.control(m.devId, 'dfu_boot_app');
      this._log(`Sent bootloader cmd 0x08 (Boot App) to dev ${m.devId}`);
      this._stateEl.textContent = 'Sent bootloader cmd 0x08 (Boot App) — waiting for meter to re-enumerate…';
      toast('Sent Boot App recovery command');
      setTimeout(() => this.store.refreshAll(), 1500);
    } catch (e) {
      this._log(`Boot App failed: ${e.message}`);
      this._stateEl.textContent = `Boot App failed: ${e.message}`;
    }
  }

  onShow() {
    this._visible = true;
    this._dirty = true;
    this._syncStaged();
    this._checkActiveJob();
  }

  onHide() {
    this._visible = false;
  }

  onConnect() {
    if (this._visible) {
      this._syncStaged();
      this._checkActiveJob();
    }
  }

  render() {
    if (!this._visible || !this._dirty) return;
    this._dirty = false;

    const list = this._dfuMeters();
    const cur = this._selectedMeter();
    if (cur) this._devId = cur.devId;

    syncSelectOptions(
      this._meterSel,
      list.length
        ? list.map((m) => ({
          value: String(m.devId),
          label: `${m.desc.model}${m.desc.serial ? ` · ${m.desc.serial}` : ` #${m.devId}`}${m.desc.isBootloader ? ' [BOOTLOADER]' : ''}`,
        }))
        : [{ value: '', label: 'No DFU-capable meter' }],
      cur ? String(cur.devId) : '',
    );

    this._bootBox.hidden = !cur?.desc.isBootloader;

    if (cur) {
      const gen = bootGen(cur.desc.hwVer);
      const genNote = gen === 'legacy'
        ? `legacy (max ${kib(LEGACY_APP_CEILING)})`
        : (gen === 'current' ? 'current (HW 2.4+)' : 'unknown');
      this._devDl.innerHTML =
        `<dt>Model</dt><dd>${esc(cur.desc.model)}</dd>`
        + `<dt>Serial</dt><dd>${esc(cur.desc.serial || '—')}</dd>`
        + `<dt>Mode</dt><dd>${cur.desc.isBootloader ? 'DFU Bootloader' : 'Application'}</dd>`
        + `<dt>Firmware</dt><dd>${esc(cur.desc.fwVer || '—')}</dd>`
        + `<dt>Hardware</dt><dd>${esc(cur.desc.hwVer || '—')} (${genNote})</dd>`;
    } else {
      this._devDl.innerHTML = '<dt>Status</dt><dd class="dim">No DFU-capable meter connected.</dd>';
    }

    if (this._fw) {
      const build = buildLabel(this._fwName);
      this._fwDl.innerHTML =
        `<dt>File</dt><dd>${esc(this._fwName || '(staged on board)')}</dd>`
        + (build ? `<dt>Build</dt><dd>${esc(build.replace(/^build /, ''))}</dd>` : '')
        + (this._fw.__staged ? '<dt>Location</dt><dd>staged on board</dd>' : '')
        + `<dt>Model</dt><dd>${esc(this._fw.model || '—')}</dd>`
        + `<dt>Version</dt><dd>${esc(this._fw.version || '?')}${this._fw.date ? ` (${esc(this._fw.date)})` : ''}</dd>`
        + `<dt>Size / CRC</dt><dd>${kib(this._fw.size)} · 0x${this._fw.crc.toString(16).padStart(8, '0')}</dd>`;
      if (this._fw.changelog) {
        const cl = document.createElement('div');
        cl.className = 'um-f-changelog dim';
        cl.textContent = this._fw.changelog;
        this._fwDl.appendChild(cl);
      }
    } else {
      this._fwDl.innerHTML = '<dt>File</dt><dd class="dim">No firmware selected — click Choose or drop a .mencrypt file here.</dd>';
    }

    const compat = this._fw && cur ? checkFirmwareCompat(this._fw, cur.desc) : '';
    this._compatEl.textContent = compat;
    this._flashBtn.disabled = !cur || !this._fw || this._busy || !!compat;
    this._flashBtn.textContent = cur?.desc.isBootloader ? 'Recover Firmware…' : 'Flash Firmware…';
    this._pickBtn.disabled = this._busy;
    this._stageClearBtn.disabled = this._busy;
  }

  dispose() {
    this._visible = false;
    clearInterval(this._pollTimer);
    this._pollTimer = null;
    this._releaseWakeLock();
    this._disposeHints?.();
    this._unsub?.();
  }
}
