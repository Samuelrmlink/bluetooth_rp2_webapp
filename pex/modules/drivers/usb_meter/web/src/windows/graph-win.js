// Shared Adaptive USB Meter Graph Window (`usb_meter.graph`).
//
// - Dynamically adapts subplots, channel toggles, Y-locks, and tooltips to the
//   selected meter's `channels[]` schema (KM003C, KM001, future meters).
// - Seamless Live + Backlog Stitching via usb_meter.log_query on pan-left,
//   zoom-in on throttled transports (BLE/Serial/Peer), and wake from sleep.
// - Visibility & transport-aware subscription leases via onShow/onHide.

import { AdaptiveChartGroup, WINDOW_OPTIONS, ENERGY_CHANNEL_ID, ENERGY_CHANNEL_SPEC } from '../chart.js';
import { WIN_IDS } from '../state.js';

export function formatSpanLabel(spanSeconds) {
  const s = Number(spanSeconds);
  if (!Number.isFinite(s) || s <= 0) return '--';
  if (s < 1) return `${Math.round(s * 1000)}ms`;
  if (s < 60) {
    return Math.abs(s - Math.round(s)) < 0.05 ? `${Math.round(s)}s` : `${s.toFixed(1)}s`;
  }
  if (s < 3600) {
    const m = s / 60;
    return Math.abs(m - Math.round(m)) < 0.05 ? `${Math.round(m)}m` : `${m.toFixed(1)}m`;
  }
  const h = s / 3600;
  return Math.abs(h - Math.round(h)) < 0.05 ? `${Math.round(h)}h` : `${h.toFixed(1)}h`;
}

export function nearestWindowIndex(spanSeconds) {
  const s = Math.max(1e-6, Number(spanSeconds) || WINDOW_OPTIONS[0]);
  const logS = Math.log(s);
  let bestIdx = 0;
  let bestDist = Infinity;
  for (let i = 0; i < WINDOW_OPTIONS.length; i++) {
    const d = Math.abs(logS - Math.log(WINDOW_OPTIONS[i]));
    if (d < bestDist) {
      bestDist = d;
      bestIdx = i;
    }
  }
  return bestIdx;
}

export class UsbMeterGraphWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._windowIdx = 3; // 10s default
    this._syncingSlider = false;
    this._sourceId = '';

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-g-src" aria-label="Meter or capture"></select>
          <button type="button" class="pane-btn um-g-settings-btn" title="Graph channels &amp; axes (Alt+,)">Channels ▾</button>
          <button type="button" class="pane-btn um-g-limits-btn" title="Manual Y-axis min/max limits">Limits ▾</button>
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
            <label title="Fetch raw / 100ms detail when zooming in; untick to stay on coarse rollups (saves BLE/UART bandwidth)"><input type="checkbox" class="um-g-hires-cb"> Stream high-res on zoom</label>
          </div>
        </div>
        <div class="pane-settings um-g-limits" hidden></div>
        <div class="um-plot-area"></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._srcSel = q('.um-g-src');
    this._settingsBtn = q('.um-g-settings-btn');
    this._settingsEl = q('.um-g-settings');
    this._limitsBtn = q('.um-g-limits-btn');
    this._limitsEl = q('.um-g-limits');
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
    this._hiResCb = q('.um-g-hires-cb');
    if (this._hiResCb) this._hiResCb.checked = !!store.highResEnabled;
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
      onWindowChange: (spanSeconds) => this._syncWindowUi(spanSeconds),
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
      if (reason === 'highres') {
        if (this._hiResCb) this._hiResCb.checked = !!this.store.highResEnabled;
        this.chart.dirty = true;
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
    this._limitsBtn.addEventListener('click', () => this.openLimits());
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
      if (this._syncingSlider) return;
      this._windowIdx = parseInt(this._slider.value, 10) || 0;
      const secs = WINDOW_OPTIONS[this._windowIdx];
      const lbl = formatSpanLabel(secs);
      this._winLbl.textContent = lbl;
      this._winVal.textContent = lbl;
      this.chart.setWindowSeconds(secs);
    });
    this._pdCb.addEventListener('change', () => {
      this.chart.setPdVisible(this._pdCb.checked);
      this.store.graphPdVisible = this._pdCb.checked;
      if (this._pdCb.checked) this._triggerViewportLoad({ immediate: true });
    });
    this._pwrCb.addEventListener('change', () => {
      const src = this.store.getSource();
      if (!src) return;
      this.chart.setSchema(src.desc.channels, { includeComputedPower: this._pwrCb.checked, force: true });
      this._rebuildSettingsControls();
    });
    this._hiResCb?.addEventListener('change', () => {
      this.store.setHighResEnabled(this._hiResCb.checked);
      this._triggerViewportLoad({ immediate: true });
    });
  }

  _syncWindowUi(spanSeconds) {
    const lbl = formatSpanLabel(spanSeconds);
    this._winLbl.textContent = lbl;
    this._winVal.textContent = lbl;
    const idx = nearestWindowIndex(spanSeconds);
    this._windowIdx = idx;
    this._syncingSlider = true;
    try {
      this._slider.value = String(idx);
    } finally {
      this._syncingSlider = false;
    }
  }

  openSettings() {
    if (!this.app.popover) return;
    this._rebuildSettingsControls();
    this.app.popover.open(this._settingsBtn, this._settingsEl, WIN_IDS.GRAPH);
  }

  openLimits() {
    if (!this.app.popover) return;
    this._rebuildLimitsControls();
    this.app.popover.open(this._limitsBtn, this._limitsEl, `${WIN_IDS.GRAPH}-limits`);
  }

  _syncLimitsHighlight() {
    this._limitsBtn?.classList?.toggle('on', this.chart.hasCustomLimits());
  }

  _rebuildLimitsControls() {
    const rows = [];
    const errEl = document.createElement('span');
    errEl.className = 'um-lim-err';

    const activeSubs = this.chart.subplots.filter((s) => !s.el.hidden);
    const subs = activeSubs.length ? activeSubs : this.chart.subplots;

    for (const sub of subs) {
      const key = sub.group.key;
      const lim = this.chart.getAxisLimit(key);
      const row = document.createElement('div');
      row.className = 'um-lim-row';

      const lbl = document.createElement('span');
      lbl.className = 'um-lim-lbl';
      lbl.textContent = sub.group.unit ? `${sub.group.title} (${sub.group.unit})` : sub.group.title;

      const minIn = document.createElement('input');
      minIn.type = 'number';
      minIn.step = 'any';
      minIn.placeholder = 'Auto';
      minIn.className = 'um-lim-in um-lim-min';
      minIn.ariaLabel = `${sub.group.title} min`;
      if (lim.mode !== 'auto' && lim.min !== null && Number.isFinite(lim.min)) {
        minIn.value = String(Number(lim.min.toFixed(4)));
      }

      const maxIn = document.createElement('input');
      maxIn.type = 'number';
      maxIn.step = 'any';
      maxIn.placeholder = 'Auto';
      maxIn.className = 'um-lim-in um-lim-max';
      maxIn.ariaLabel = `${sub.group.title} max`;
      if (lim.mode !== 'auto' && lim.max !== null && Number.isFinite(lim.max)) {
        maxIn.value = String(Number(lim.max.toFixed(4)));
      }

      const applyInputs = () => {
        const minStr = minIn.value.trim();
        const maxStr = maxIn.value.trim();
        const hasMin = minStr !== '' && Number.isFinite(Number(minStr));
        const hasMax = maxStr !== '' && Number.isFinite(Number(maxStr));
        const minVal = hasMin ? Number(minStr) : null;
        const maxVal = hasMax ? Number(maxStr) : null;

        if (minVal !== null && maxVal !== null && maxVal <= minVal) {
          minIn.classList.add('is-invalid');
          maxIn.classList.add('is-invalid');
          errEl.textContent = `${sub.group.title}: Max must be > Min`;
          return;
        }
        minIn.classList.remove('is-invalid');
        maxIn.classList.remove('is-invalid');
        errEl.textContent = '';

        if (minVal === null && maxVal === null) {
          this.chart.setAxisLimit(key, { mode: 'auto' });
        } else {
          this.chart.setAxisLimit(key, { mode: 'manual', min: minVal, max: maxVal });
        }
        this._syncLimitsHighlight();
        this._syncLockCheckboxes();
      };

      minIn.addEventListener('input', applyInputs);
      minIn.addEventListener('change', applyInputs);
      maxIn.addEventListener('input', applyInputs);
      maxIn.addEventListener('change', applyInputs);

      const lockBtn = document.createElement('button');
      lockBtn.type = 'button';
      lockBtn.className = 'pane-btn';
      lockBtn.textContent = 'Lock';
      lockBtn.title = 'Lock to current Y-axis bounds';
      lockBtn.addEventListener('click', () => {
        const [curMin, curMax] = sub.yRange || [0, 1];
        const rMin = Number(curMin.toFixed(4));
        const rMax = Number(curMax.toFixed(4));
        minIn.value = String(rMin);
        maxIn.value = String(rMax);
        minIn.classList.remove('is-invalid');
        maxIn.classList.remove('is-invalid');
        errEl.textContent = '';
        this.chart.setAxisLimit(key, { mode: 'manual', min: rMin, max: rMax });
        this._syncLimitsHighlight();
        this._syncLockCheckboxes();
      });

      const autoBtn = document.createElement('button');
      autoBtn.type = 'button';
      autoBtn.className = 'pane-btn';
      autoBtn.textContent = 'Auto';
      autoBtn.title = 'Reset axis to auto-scale';
      autoBtn.addEventListener('click', () => {
        minIn.value = '';
        maxIn.value = '';
        minIn.classList.remove('is-invalid');
        maxIn.classList.remove('is-invalid');
        errEl.textContent = '';
        this.chart.setAxisLimit(key, { mode: 'auto' });
        this._syncLimitsHighlight();
        this._syncLockCheckboxes();
      });

      row.append(lbl, minIn, maxIn, lockBtn, autoBtn);
      rows.push(row);
    }

    const foot = document.createElement('div');
    foot.className = 'um-lim-foot';
    const resetAllBtn = document.createElement('button');
    resetAllBtn.type = 'button';
    resetAllBtn.className = 'pane-btn';
    resetAllBtn.textContent = 'Reset all to Auto';
    resetAllBtn.addEventListener('click', () => {
      this.chart.resetAllAxisLimits();
      this._rebuildLimitsControls();
      this._syncLimitsHighlight();
      this._syncLockCheckboxes();
    });
    foot.append(resetAllBtn, errEl);
    rows.push(foot);

    this._limitsEl.replaceChildren(...rows);
    this._syncLimitsHighlight();
  }

  _syncLockCheckboxes() {
    for (const cb of this._locksEl.querySelectorAll?.('input[data-axis]') || []) {
      cb.checked = this.chart.isAxisLocked(cb.dataset.axis);
    }
  }

  _paintLiveBtn(live) {
    this._liveBtn.setAttribute('aria-pressed', live ? 'true' : 'false');
    this._liveBtn.textContent = live ? 'Live' : 'Paused';
  }

  _rebuildSettingsControls() {
    // Channel checkboxes
    const chLabels = [];
    const seenIds = new Set();
    const makeChip = (ch) => {
      seenIds.add(ch.id);
      const lbl = document.createElement('label');
      lbl.className = 'um-ch-chip';
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.ch = ch.id;
      cb.checked = this.chart.isChannelVisible(ch.id);
      cb.addEventListener('change', () => {
        const wasEnergy = ch.id === ENERGY_CHANNEL_ID;
        this.chart.setChannelVisible(ch.id, cb.checked);
        if (wasEnergy) this._rebuildSettingsControls();
        this._rebuildLimitsControls();
        if (cb.checked) this._triggerViewportLoad({ immediate: false });
      });
      const dot = document.createElement('span');
      dot.className = 'um-ch-dot';
      dot.style.background = ch.color;
      lbl.append(cb, dot, document.createTextNode(ch.chipLabel || ch.label));
      return lbl;
    };

    for (const sub of this.chart.subplots) {
      for (const ch of sub.group.channels) {
        chLabels.push(makeChip(ch));
      }
    }
    if (!seenIds.has(ENERGY_CHANNEL_ID) && this.chart.supportsComputedEnergy()) {
      chLabels.push(makeChip(ENERGY_CHANNEL_SPEC));
    }
    this._chansEl.replaceChildren(...chLabels);

    // Axis Y-lock checkboxes
    const lockLabels = [];
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      const lbl = document.createElement('label');
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.axis = sub.group.key;
      cb.checked = this.chart.isAxisLocked(sub.group.key);
      cb.addEventListener('change', () => {
        this.chart.setAxisLock(sub.group.key, cb.checked);
        this._syncLimitsHighlight();
      });
      lbl.append(cb, document.createTextNode(sub.group.lockLabel));
      lockLabels.push(lbl);
    }
    this._locksEl.replaceChildren(...lockLabels);
    if (this._hiResCb) this._hiResCb.checked = !!this.store.highResEnabled;
    this._syncLimitsHighlight();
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
          const spanS = (cur.meta?.t_end_us > cur.meta?.t_start_us)
            ? (cur.meta.t_end_us - cur.meta.t_start_us) * 1e-6
            : (cur.ring.n > 1 ? (cur.ring.timeAt(cur.ring.n - 1) - cur.ring.timeAt(0)) * 1e-6 : 1);
          this.chart.showWholeRange(spanS);
          this._liveBtn.disabled = true;
          this._resetWhBtn.disabled = true;
        }
        this._paintLiveBtn(this.chart.live);
      }

      // If we reconnected to an ongoing headless SD recording with history predating
      // this browser tab, ask ViewportLoader for ONLY the currently visible viewport
      // up to the exact live seam (Math.max(logTEndUs, lastLiveUs, ringStart)).
      if (cur.kind === 'meter' && this._visible && !cur.initialBackfillDone &&
          cur.desc.logTStartUs > 0 && this.store.isSessionLogged(cur)) {
        const ringStart = cur.ring.n > 0 ? cur.ring.timeAt(0) : 0;
        const tailUs = Math.max(cur.desc.logTEndUs || 0, cur.lastLiveUs || 0, ringStart);
        if (tailUs > cur.desc.logTStartUs && (cur.ring.n < 20 || ringStart > cur.desc.logTStartUs)) {
          cur.initialBackfillDone = true;
          const winUs = Math.max(10, this.chart.windowSeconds || WINDOW_OPTIONS[this._windowIdx] || 10) * 1e6;
          const fromUs = Math.max(cur.desc.logTStartUs, tailUs - winUs);
          const plotPx = this.chart.lastView?.plotPx || this.chart._shownWidth() || 600;
          this.store.requestViewport(cur, fromUs, tailUs, plotPx, {
            chMask: this.chart.visibleChannelMask(),
            immediate: true,
          });
        }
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

  // Strict viewport-driven lazy loader trigger for pan, zoom, window change,
  // resize, and Live-mode zoom-out (ZERO ±25% padding, ZERO off-screen preloading).
  _onViewChange(view) {
    const cur = this.store.getSource();
    if (!cur || (cur.kind !== 'meter' && cur.kind !== 'sd')) return;
    if (!view || !(view.toUs > view.fromUs)) return;
    const plotPx = this.chart.lastView?.plotPx || this.chart._shownWidth() || 600;
    const chMask = this.chart.visibleChannelMask();

    this.store.requestViewport(cur, view.fromUs, view.toUs, plotPx, { chMask });

    // Gate PD backlog strictly on PD markers visible or PD window open, scoped to [a, b]
    if ((this.chart.pdVisible || this.store.isPdWindowOpen()) && cur.desc?.caps?.pd) {
      if (cur.kind === 'meter') {
        const pol = this.store.transportPolicyFor(cur.devId);
        this.store.queryPdBacklog(cur.devId, view.fromUs, view.toUs, {
          maxPages: pol.maxPages,
          supersedeKey: `viewport-pd:${cur.devId}`,
          priority: 1,
        });
      }
    }
  }

  _triggerViewportLoad({ immediate = false } = {}) {
    const cur = this.store.getSource();
    if (!cur || (cur.kind !== 'meter' && cur.kind !== 'sd')) return;
    const lv = this.chart.lastView;
    if (!lv || !(lv.b > lv.a)) return;
    this.store.requestViewport(cur, lv.a, lv.b, lv.plotPx || this.chart._shownWidth() || 600, {
      chMask: this.chart.visibleChannelMask(),
      immediate,
    });
  }

  onShow() {
    this._visible = true;
    this._syncSource();
    this.chart.resize();
    this._triggerViewportLoad({ immediate: true });
  }

  onHide() {
    this._visible = false;
    const cur = this.store.getSource();
    if (cur) this.store.viewportLoader.cancel(cur.id);
    this.store.releaseLease('graph');
  }

  onResize() {
    if (!this._visible) return;
    this.chart.resize();
    this._triggerViewportLoad({ immediate: false });
  }

  render() {
    if (!this._visible) return;
    const cur = this.store.getSource();
    if (!cur) return;

    if (cur.kind === 'meter') {
      const pol = this.store.transportPolicyFor(cur.devId);
      const parts = [cur.backlogNote || (pol.throttled ? `${pol.transport.toUpperCase()} ${pol.maxSps}/${cur.desc.sps} SPS (zoom for full-res)` : `${cur.desc.sps} SPS`)];
      if (!this.store.highResEnabled) parts.push('Coarse only');
      parts.push(`${cur.ring.n} pts`);
      this._statusEl.textContent = parts.filter(Boolean).join(' · ');
    } else if (cur.kind === 'sd') {
      const parts = [cur.backlogNote || 'SD log'];
      if (!this.store.highResEnabled) parts.push('Coarse only');
      if (cur.meta?.samples) parts.push(`${cur.meta.samples} pts`);
      this._statusEl.textContent = parts.filter(Boolean).join(' · ');
    } else {
      this._statusEl.textContent = `${cur.ring.n} samples (${cur.kind})`;
    }

    if (!this.chart.dirty) return;
    this.chart.dirty = false;
    const anchorEnergyNwh = cur.kind === 'meter' ? (Number(cur.desc?.energyNwh) || 0) : 0;
    this.chart.update(cur.ring, cur.captureT0Us, cur.pdRing, cur.usbRing, { anchorEnergyNwh });
    if (this.chart.lastView) {
      const { a, b, plotPx } = this.chart.lastView;
      const vw = this.store.viewWindow;
      if (Math.abs(vw.fromUs - a) > 50_000 || Math.abs(vw.toUs - b) > 50_000) {
        this.store.setViewWindow(a, b, plotPx);
      }
    }
  }

  dispose() {
    this._visible = false;
    const cur = this.store.getSource();
    if (cur) this.store.viewportLoader.cancel(cur.id);
    this.store.releaseLease('graph');
    this._unsub?.();
    this.chart.destroy();
  }
}
