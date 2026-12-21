// Shared Adaptive USB Meter Graph Window (`usb_meter.graph`).
//
// - Dynamically adapts subplots, channel toggles, Y-locks, and tooltips to the
//   selected meter's `channels[]` schema (KM003C, KM001, future meters).
// - Seamless Live + Backlog Stitching via usb_meter.log_query on pan-left,
//   zoom-in on throttled transports (BLE/Serial/Peer), and wake from sleep.
// - Visibility & transport-aware subscription leases via onShow/onHide.

import { AdaptiveChartGroup, WINDOW_OPTIONS, WINDOW_LABELS } from '../chart.js';
import { WIN_IDS } from '../state.js';

export class UsbMeterGraphWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._windowIdx = 3; // 10s default
    this._sourceId = '';
    this._backlogTimer = null;
    this._lastBacklogKey = '';

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-g-src" aria-label="Meter or capture"></select>
          <button type="button" class="pane-btn um-g-settings-btn" title="Graph channels &amp; axes (Alt+,)">Channels ▾</button>
          <button type="button" class="live-btn um-live-btn" aria-pressed="true">Live</button>
          <button type="button" class="pane-btn um-g-rec-btn" title="Start / pause SD card recording">● Rec</button>
          <button type="button" class="pane-btn um-g-rec-stop" title="Stop and save current SD session">■</button>
          <button type="button" class="pane-btn um-g-reset-wh" title="Reset meter energy counter">Reset Wh</button>
          <button type="button" class="pane-btn um-g-log-btn" title="Device logging, browser cache &amp; CSV export">Log</button>
          <span class="um-g-win-lbl dim">10s</span>
          <span class="um-spacer"></span>
          <span class="um-g-status dim"></span>
        </div>
        <div class="pane-settings um-g-settings" hidden>
          <div class="um-row um-g-chans"></div>
          <div class="um-row">
            <label>Window <input type="range" class="um-g-slider" min="0" max="${WINDOW_OPTIONS.length - 1}" value="3"></label>
            <span class="um-g-win-val dim">10s</span>
          </div>
          <div class="um-row um-g-locks"></div>
          <div class="um-row">
            <label><input type="checkbox" class="um-g-pd-cb"> Show PD markers</label>
            <label><input type="checkbox" class="um-g-pwr-cb"> Computed Power (W)</label>
          </div>
        </div>
        <div class="um-plot-area"></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._srcSel = q('.um-g-src');
    this._settingsBtn = q('.um-g-settings-btn');
    this._settingsEl = q('.um-g-settings');
    this._chansEl = q('.um-g-chans');
    this._locksEl = q('.um-g-locks');
    this._liveBtn = q('.um-live-btn');
    this._recBtn = q('.um-g-rec-btn');
    this._recStopBtn = q('.um-g-rec-stop');
    this._resetWhBtn = q('.um-g-reset-wh');
    this._logBtn = q('.um-g-log-btn');
    this._slider = q('.um-g-slider');
    this._winLbl = q('.um-g-win-lbl');
    this._winVal = q('.um-g-win-val');
    this._pdCb = q('.um-g-pd-cb');
    this._pwrCb = q('.um-g-pwr-cb');
    this._statusEl = q('.um-g-status');
    this._plotArea = q('.um-plot-area');

    this.chart = new AdaptiveChartGroup(this._plotArea, {
      onEventPick: (pick) => {
        if (!pick) return;
        this.store.setEventSelection(pick.isUsb ? -1 : pick.idx, pick.isUsb ? pick.idx : -1);
        this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);
      },
      onLiveChange: (live) => {
        this._paintLiveBtn(live);
      },
      onViewChange: (view) => this._onViewChange(view),
    });

    this.chart.histProvider = (a, b, plotPx) => this.store.histChunksForSession(this.store.getSource(), a, b, plotPx);
    this.chart.bandsProvider = (a, b, plotPx) => this.store.bandsForSession(this.store.getSource(), a, b, plotPx);
    this.chart.holesProvider = () => this.store.getSource()?.ringHoles || null;

    this._wireControls();
    this._unsub = store.subscribe((reason) => {
      if (reason === 'event-selection') {
        this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);
        return;
      }
      this.chart.dirty = true;
      if (reason === 'selection' || reason === 'meters' || reason === 'list' || reason === 'offline') {
        this._syncSource();
      }
    });
    this._syncSource();
  }

  _wireControls() {
    this._srcSel.addEventListener('change', () => {
      this.store.selectSource(this._srcSel.value);
      this._syncSource();
    });
    this._settingsBtn.addEventListener('click', () => this.openSettings());
    this._liveBtn.addEventListener('click', () => {
      const src = this.store.getSource();
      if (src && src.kind !== 'meter') return;
      this.chart.setLive(!this.chart.live);
      this._paintLiveBtn(this.chart.live);
    });
    this._recBtn.addEventListener('click', () => {
      const src = this.store.getSource();
      if (src?.kind !== 'meter' || src.desc.isBootloader) return;
      const rs = src.desc.recState;
      const act = rs === 'recording' ? 'pause' : (rs === 'paused' ? 'resume' : 'start');
      this.store.logControl(src.devId, act).catch(() => {});
    });
    this._recStopBtn.addEventListener('click', () => {
      const src = this.store.getSource();
      if (src?.kind !== 'meter' || src.desc.isBootloader) return;
      this.store.logControl(src.devId, 'stop').catch(() => {});
    });
    this._resetWhBtn.addEventListener('click', () => {
      const src = this.store.getSource();
      if (src?.kind === 'meter') this.store.control(src.devId, 'energy_reset').catch(() => {});
    });
    this._logBtn.addEventListener('click', () => {
      this.store.openLogDialog(this.store.getSource());
    });
    this._slider.addEventListener('input', () => {
      this._windowIdx = parseInt(this._slider.value, 10) || 0;
      const secs = WINDOW_OPTIONS[this._windowIdx];
      this._winLbl.textContent = WINDOW_LABELS[this._windowIdx];
      this._winVal.textContent = WINDOW_LABELS[this._windowIdx];
      this.chart.setWindowSeconds(secs);
    });
    this._pdCb.addEventListener('change', () => this.chart.setPdVisible(this._pdCb.checked));
    this._pwrCb.addEventListener('change', () => {
      const src = this.store.getSource();
      if (!src) return;
      this.chart.setSchema(src.desc.channels, { includeComputedPower: this._pwrCb.checked, force: true });
      this._rebuildSettingsControls();
    });
  }

  openSettings() {
    if (!this.app.popover) return;
    this.app.popover.open(this._settingsBtn, this._settingsEl, WIN_IDS.GRAPH);
  }

  _paintLiveBtn(live) {
    this._liveBtn.setAttribute('aria-pressed', live ? 'true' : 'false');
    this._liveBtn.textContent = live ? 'Live' : 'Paused';
  }

  _rebuildSettingsControls() {
    // Channel checkboxes
    const chLabels = [];
    for (const sub of this.chart.subplots) {
      for (const ch of sub.group.channels) {
        const lbl = document.createElement('label');
        lbl.className = 'um-ch-chip';
        const cb = document.createElement('input');
        cb.type = 'checkbox';
        cb.checked = this.chart.isChannelVisible(ch.id);
        cb.addEventListener('change', () => this.chart.setChannelVisible(ch.id, cb.checked));
        const dot = document.createElement('span');
        dot.className = 'um-ch-dot';
        dot.style.background = ch.color;
        lbl.append(cb, dot, document.createTextNode(ch.label));
        chLabels.push(lbl);
      }
    }
    this._chansEl.replaceChildren(...chLabels);

    // Axis Y-lock checkboxes
    const lockLabels = [];
    for (const sub of this.chart.subplots) {
      const lbl = document.createElement('label');
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.checked = this.chart.isAxisLocked(sub.group.key);
      cb.addEventListener('change', () => this.chart.setAxisLock(sub.group.key, cb.checked));
      lbl.append(cb, document.createTextNode(sub.group.lockLabel));
      lockLabels.push(lbl);
    }
    this._locksEl.replaceChildren(...lockLabels);
  }

  _syncSource() {
    const sources = this.store.allSources();
    const cur = this.store.getSource();

    this._srcSel.replaceChildren(...sources.map((s) => {
      const o = document.createElement('option');
      o.value = s.id;
      o.textContent = s.kind === 'meter'
        ? `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`
        : `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`;
      return o;
    }));
    if (cur) this._srcSel.value = cur.id;

    const changed = cur?.id !== this._sourceId;
    this._sourceId = cur?.id || '';

    if (cur) {
      const rebuilt = this.chart.setSchema(cur.desc.channels, { includeComputedPower: this._pwrCb.checked });
      if (rebuilt || changed) this._rebuildSettingsControls();
      this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);

      if (changed) {
        if (cur.kind === 'meter') {
          this.chart.setLive(true);
          this._liveBtn.disabled = false;
          this._resetWhBtn.disabled = false;
        } else {
          const spanS = cur.ring.n > 1
            ? (cur.ring.timeAt(cur.ring.n - 1) - cur.ring.timeAt(0)) * 1e-6
            : 1;
          this.chart.showWholeRange(spanS);
          this._liveBtn.disabled = true;
          this._resetWhBtn.disabled = true;
        }
        this._paintLiveBtn(this.chart.live);
      }

      // If we reconnected to an ongoing headless SD recording with history predating
      // this browser tab, pull the visible tail from SD immediately so the graph
      // shows recorded data right away (and panning left loads the rest).
      if (cur.kind === 'meter' && this._visible && !cur.initialBackfillDone &&
          cur.desc.logTStartUs > 0 && cur.desc.logTEndUs > cur.desc.logTStartUs &&
          cur.ring.n < 20 && this.store.isSessionLogged(cur)) {
        cur.initialBackfillDone = true;
        const winUs = Math.max(10, WINDOW_OPTIONS[this._windowIdx] || 10) * 1e6;
        const fromUs = Math.max(cur.desc.logTStartUs, cur.desc.logTEndUs - winUs);
        this.store.queryBacklog(cur.devId, fromUs, cur.desc.logTEndUs, 400);
      }
    }

    this._paintRecBtns(cur);
    this._syncLease();
    this.chart.dirty = true;
  }

  _paintRecBtns(cur) {
    const isMeter = cur?.kind === 'meter' && !cur.desc.isBootloader;
    this._recBtn.hidden = !isMeter;
    this._recStopBtn.hidden = !isMeter;
    if (!isMeter) return;
    const rs = cur.desc.recState || 'stopped';
    if (rs === 'recording') {
      this._recBtn.textContent = '⏸ Pause Rec';
      this._recBtn.title = 'Recording to SD — click to pause';
      this._recStopBtn.disabled = false;
    } else if (rs === 'paused') {
      this._recBtn.textContent = '▶ Resume Rec';
      this._recBtn.title = 'SD recording paused — click to resume';
      this._recStopBtn.disabled = false;
    } else {
      this._recBtn.textContent = '● Record SD';
      this._recBtn.title = 'Start a new SD card recording session';
      this._recStopBtn.disabled = true;
    }
  }

  _syncLease() {
    const cur = this.store.getSource();
    if (this._visible && cur?.kind === 'meter') {
      this.store.acquireLease('graph', cur.devId, { wantPd: this.chart.pdVisible });
    } else {
      this.store.releaseLease('graph');
    }
  }

  // Triggered when user pans left, zooms in, or pauses on BLE/Serial/Peer.
  _onViewChange(view) {
    const cur = this.store.getSource();
    if (!cur || cur.kind !== 'meter' || view.live) return;

    const ring = cur.ring;
    const oldestUs = ring.n > 0 ? ring.timeAt(0) : 0;
    const pol = this.store.transportPolicyFor(cur.devId);

    // Check if panned left of loaded ring OR zoomed into low-density BLE/Serial/Peer slice
    const pannedLeft = oldestUs > 0 && view.fromUs < oldestUs;
    let sparseZoom = false;
    if (pol.fetchOnZoom && ring.n > 1 && view.spanSeconds > 0 && view.spanSeconds < 120) {
      const lo = ring.lowerBound(view.fromUs);
      const hi = ring.lowerBound(view.toUs);
      const ptsInView = Math.max(0, hi - lo);
      const actualSps = ptsInView / view.spanSeconds;
      if (cur.desc.sps > pol.maxSps && actualSps < Math.min(cur.desc.sps * 0.7, 200)) {
        sparseZoom = true;
      }
    }
    if (!pannedLeft && !sparseZoom) return;

    const reqFrom = Math.max(0, view.fromUs - Math.floor(view.spanSeconds * 250_000));
    const reqTo = view.toUs + Math.floor(view.spanSeconds * 250_000);
    const key = `${cur.devId}:${Math.round(reqFrom / 1e5)}:${Math.round(reqTo / 1e5)}`;
    if (key === this._lastBacklogKey) return;

    clearTimeout(this._backlogTimer);
    this._backlogTimer = setTimeout(() => {
      this._lastBacklogKey = key;
      this.store.queryBacklog(cur.devId, reqFrom, reqTo, 1800);
      if (cur.desc.caps.pd) this.store.queryPdBacklog(cur.devId, reqFrom, reqTo, 400);
    }, 180);
  }

  onShow() {
    this._visible = true;
    this._syncSource();
    this.chart.resize();
  }

  onHide() {
    this._visible = false;
    clearTimeout(this._backlogTimer);
    this.store.releaseLease('graph');
  }

  onResize() {
    if (this._visible) this.chart.resize();
  }

  render() {
    if (!this._visible) return;
    const cur = this.store.getSource();
    if (!cur) return;

    if (cur.kind === 'meter') {
      const pol = this.store.transportPolicyFor(cur.devId);
      const parts = [cur.backlogNote || (pol.throttled ? `${pol.transport.toUpperCase()} ${pol.maxSps}/${cur.desc.sps} SPS (zoom for full-res)` : `${cur.desc.sps} SPS`)];
      parts.push(`${cur.ring.n} pts`);
      this._statusEl.textContent = parts.filter(Boolean).join(' · ');
    } else {
      this._statusEl.textContent = `${cur.ring.n} samples (${cur.kind})`;
    }

    if (!this.chart.dirty) return;
    this.chart.dirty = false;
    this.chart.update(cur.ring, cur.captureT0Us, cur.pdRing, cur.usbRing);
    if (this.chart.lastView) {
      const { a, b } = this.chart.lastView;
      const vw = this.store.viewWindow;
      if (Math.abs(vw.fromUs - a) > 50_000 || Math.abs(vw.toUs - b) > 50_000) {
        this.store.setViewWindow(a, b);
      }
    }
    if (cur.kind === 'meter' && cur.ringHoles?.length) {
      this.store.pumpBackfill(cur.devId);
    }
  }

  dispose() {
    this._visible = false;
    clearTimeout(this._backlogTimer);
    this.store.releaseLease('graph');
    this._unsub?.();
    this.chart.destroy();
  }
}
