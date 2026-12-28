// Shared Adaptive USB Meter Graph Window (`usb_meter.graph`).
//
// - Dynamically adapts subplots, channel toggles, Y-locks, and tooltips to the
//   selected meter's `channels[]` schema (KM003C, KM001, future meters).
// - Seamless Live + Backlog Stitching via usb_meter.log_query on pan-left,
//   zoom-in on throttled transports (BLE/Serial/Peer), and wake from sleep.
// - Visibility & transport-aware subscription leases via onShow/onHide.

import { AdaptiveChartGroup, WINDOW_OPTIONS, ENERGY_CHANNEL_ID, ENERGY_CHANNEL_SPEC } from '../chart.js';
import { syncSelectOptions } from '../host-deps.js';
import { WIN_IDS } from '../state.js';
import { TIERS } from '../log/planner.js';
import { chooseViewportTier, sourceTiersMask } from '../log/viewport-loader.js';
import { formatSpanLabel, nearestWindowIndex } from '../../../../../../../web/js/libs/tsgraph/src/config.js';

export { formatSpanLabel, nearestWindowIndex };

const TIER_LABELS = Object.freeze({
  raw:    'Raw',
  t100ms: '100ms (10 Hz)',
  t1s:    '1s (1 Hz)',
  t10s:   '10s',
  t1m:    '1m',
});

const LAYOUT_PREF_KEY = 'usb-meter.graph.layout';

function loadGraphLayoutPref() {
  const def = { combineVI: true, separateYAxes: false, powerOwnPlot: false };
  try {
    if (typeof localStorage === 'undefined') return def;
    const raw = JSON.parse(localStorage.getItem(LAYOUT_PREF_KEY) || 'null');
    if (!raw || typeof raw !== 'object') return def;
    return {
      combineVI: raw.combineVI !== undefined ? !!raw.combineVI : true,
      separateYAxes: !!raw.separateYAxes,
      powerOwnPlot: !!raw.powerOwnPlot,
    };
  } catch {
    return def;
  }
}

function saveGraphLayoutPref(pref) {
  try {
    if (typeof localStorage !== 'undefined') {
      localStorage.setItem(LAYOUT_PREF_KEY, JSON.stringify({
        combineVI: !!pref.combineVI,
        separateYAxes: !!pref.separateYAxes,
        powerOwnPlot: !!pref.powerOwnPlot,
      }));
    }
  } catch {}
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
    this._lastStatusText = '';
    this._continueTimer = null;
    this._continueRetries = 0;
    this._viewportReqGen = 0;
    this._lastHealMs = 0;
    this._healAttempts = 0;
    this._healSig = '';
    this._layoutPref = loadGraphLayoutPref();

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-g-src" aria-label="Meter or capture"></select>
          <select class="um-g-rate" aria-label="Sample rate" title="Meter sample rate" hidden></select>
          <button type="button" class="pane-btn um-g-settings-btn" title="Graph channels, axes &amp; resolution tiers (Alt+,)">Channels ▾</button>
          <button type="button" class="pane-btn um-g-limits-btn" title="Manual Y-axis min/max limits">Limits ▾</button>
          <button type="button" class="pane-btn um-g-split-btn" aria-pressed="false" title="Split Voltage and Current into separate lock-step stacked plots with draggable divider">Split V/I</button>
          <button type="button" class="pane-btn um-g-axes-btn" aria-pressed="false" title="Show an independent color-coded left Y-axis and scale for each metric on the combined plot">Left Axes</button>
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
          <div class="um-row um-g-tiers"></div>
          <div class="um-row um-g-layout-row">
            <label><input type="checkbox" class="um-g-split-cb"> Split V &amp; I graphs</label>
            <label class="um-g-axes-lbl"><input type="checkbox" class="um-g-axes-cb"> Independent left Y-axes</label>
            <label class="um-g-pwr-own-lbl" hidden><input type="checkbox" class="um-g-pwr-own-cb"> Power on own graph</label>
          </div>
          <div class="um-row">
            <label><input type="checkbox" class="um-g-pd-cb"> Show PD markers</label>
            <label><input type="checkbox" class="um-g-pwr-cb"> Computed Power (W)</label>
            <label title="Fetch raw / 100ms detail when zooming in; untick to stay on coarse rollups (saves BLE/UART bandwidth)"><input type="checkbox" class="um-g-hires-cb"> Stream high-res on zoom</label>
          </div>
        </div>
        <div class="pane-settings um-g-limits" hidden></div>
        <div class="tsg-inspect-bar" hidden></div>
        <div class="um-plot-area tsg-plot-area"></div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._srcSel = q('.um-g-src');
    this._rateSel = q('.um-g-rate');
    this._settingsBtn = q('.um-g-settings-btn');
    this._settingsEl = q('.um-g-settings');
    this._limitsBtn = q('.um-g-limits-btn');
    this._limitsEl = q('.um-g-limits');
    this._splitBtn = q('.um-g-split-btn');
    this._axesBtn = q('.um-g-axes-btn');
    this._splitCb = q('.um-g-split-cb');
    this._axesCb = q('.um-g-axes-cb');
    this._axesLbl = q('.um-g-axes-lbl');
    this._pwrOwnCb = q('.um-g-pwr-own-cb');
    this._pwrOwnLbl = q('.um-g-pwr-own-lbl');
    this._chansEl = q('.um-g-chans');
    this._locksEl = q('.um-g-locks');
    this._tiersEl = q('.um-g-tiers');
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
    this._inspectBar = q('.tsg-inspect-bar');
    this._plotArea = q('.um-plot-area');

    this.chart = new AdaptiveChartGroup(this._plotArea, {
      inspectBarEl: this._inspectBar,
      combineVI: this._layoutPref.combineVI,
      separateYAxes: this._layoutPref.separateYAxes,
      powerOwnPlot: this._layoutPref.powerOwnPlot,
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
    this._paintLayoutControls();

    this.chart.histProvider = (a, b, plotPx) => this.store.histChunksForSession(this.store.getSource(), a, b, plotPx);
    this.chart.bandsProvider = (a, b, plotPx) => this.store.bandsForSession(this.store.getSource(), a, b, plotPx);
    this.chart.holesProvider = () => this.store.getSource()?.ringHoles || null;

    this._wireControls();
    this._unsub = store.subscribe((reason) => {
      if (reason === 'view-window') return; // avoid redraw feedback loop from our own setViewWindow()
      if (reason === 'event-selection') {
        this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);
        return;
      }
      if (reason === 'highres') {
        if (this._hiResCb) this._hiResCb.checked = !!this.store.highResEnabled;
        this._rebuildTierControls();
        this.chart.dirty = true;
        return;
      }
      if (reason === 'samples' && !this.chart.live) {
        // When paused viewing old history, ignore out-of-view live samples to avoid 10 Hz redraw churn
        const cur = this.store.getSource();
        const lv = this.chart.lastView;
        if (cur?.kind === 'meter' && lv && lv.b > lv.a && cur.ring?.n > 2 && cur.lastLiveUs > lv.b) {
          return;
        }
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
    this._rateSel?.addEventListener('change', async () => {
      const src = this.store.getSource();
      if (!src || src.kind !== 'meter' || src.desc.isBootloader) return;
      const sps = Number(this._rateSel.value);
      if (!Number.isFinite(sps) || sps <= 0) return;
      try {
        await this.store.control(src.devId, 'set_rate', { sps });
        this.store.refreshAll();
      } catch {}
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
    this._slider.addEventListener('change', () => {
      if (this._syncingSlider) return;
      this._triggerViewportLoad({ immediate: true });
    });
    this._pdCb.addEventListener('change', () => {
      this.chart.setPdVisible(this._pdCb.checked);
      this.store.graphPdVisible = this._pdCb.checked;
      if (this._pdCb.checked) this._triggerViewportLoad({ immediate: true });
    });
    this._pwrCb.addEventListener('change', () => {
      const src = this.store.getSource();
      if (!src) return;
      this.chart.setSchema(src.desc.channels, {
        includeComputedPower: this._pwrCb.checked,
        combineVI: this._layoutPref.combineVI,
        separateYAxes: this._layoutPref.separateYAxes,
        powerOwnPlot: this._layoutPref.powerOwnPlot,
        force: true,
      });
      this._paintLayoutControls();
      this._rebuildSettingsControls();
      this._rebuildLimitsControls();
    });
    const applyLayoutChange = (patch) => {
      Object.assign(this._layoutPref, patch);
      saveGraphLayoutPref(this._layoutPref);
      this.chart.combineVI = this._layoutPref.combineVI;
      this.chart.separateYAxes = this._layoutPref.separateYAxes;
      this.chart.powerOwnPlot = this._layoutPref.powerOwnPlot;
      const src = this.store.getSource();
      if (src) {
        this.chart.setSchema(src.desc.channels, {
          includeComputedPower: this._pwrCb.checked,
          combineVI: this._layoutPref.combineVI,
          separateYAxes: this._layoutPref.separateYAxes,
          powerOwnPlot: this._layoutPref.powerOwnPlot,
          force: true,
        });
      }
      this._paintLayoutControls();
      this._rebuildSettingsControls();
      this._rebuildLimitsControls();
      this.chart.dirty = true;
    };
    this._splitBtn?.addEventListener('click', () => applyLayoutChange({ combineVI: !this._layoutPref.combineVI }));
    this._axesBtn?.addEventListener('click', () => applyLayoutChange({ separateYAxes: !this._layoutPref.separateYAxes }));
    this._splitCb?.addEventListener('change', () => applyLayoutChange({ combineVI: !this._splitCb.checked }));
    this._axesCb?.addEventListener('change', () => applyLayoutChange({ separateYAxes: !!this._axesCb.checked }));
    this._pwrOwnCb?.addEventListener('change', () => applyLayoutChange({ powerOwnPlot: !!this._pwrOwnCb.checked }));
    this._hiResCb?.addEventListener('change', () => {
      this.store.setHighResEnabled(this._hiResCb.checked);
      this._triggerViewportLoad({ immediate: true });
    });
  }

  _paintLayoutControls() {
    const split = !this._layoutPref.combineVI;
    const sep = !!this._layoutPref.separateYAxes;
    const pwrOn = !!(this._pwrCb?.checked || this.chart?.includeComputedPower);
    if (this._splitBtn) {
      this._splitBtn.setAttribute('aria-pressed', split ? 'true' : 'false');
      this._splitBtn.classList?.toggle('on', split);
      this._splitBtn.textContent = split ? 'Combine V/I' : 'Split V/I';
    }
    if (this._axesBtn) {
      this._axesBtn.hidden = split;
      this._axesBtn.setAttribute('aria-pressed', sep ? 'true' : 'false');
      this._axesBtn.classList?.toggle('on', sep);
    }
    if (this._splitCb) this._splitCb.checked = split;
    if (this._axesCb) this._axesCb.checked = sep;
    if (this._axesLbl) this._axesLbl.hidden = split;
    if (this._pwrOwnCb) this._pwrOwnCb.checked = !!this._layoutPref.powerOwnPlot;
    if (this._pwrOwnLbl) this._pwrOwnLbl.hidden = split || !pwrOn;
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
      const mergedByKey = new Map((sub.group?.mergedGroups || []).map((g) => [g.key, g]));
      for (const ax of sub.axes) {
        const key = ax.limitKey;
        const mg = sub.axes.length > 1 ? mergedByKey.get(ax.spec.id) : null;
        const title = mg ? mg.title : sub.group.title;
        const unit = mg ? mg.unit : (ax.spec.unit || sub.group.unit);
        const lim = this.chart.getAxisLimit(key);
        const row = document.createElement('div');
        row.className = 'um-lim-row';

        const lbl = document.createElement('span');
        lbl.className = 'um-lim-lbl';
        lbl.textContent = unit ? `${title} (${unit})` : title;
        if (ax.spec.color) lbl.style.color = ax.spec.color;

        const minIn = document.createElement('input');
        minIn.type = 'number';
        minIn.step = 'any';
        minIn.placeholder = 'Auto';
        minIn.className = 'um-lim-in um-lim-min';
        minIn.ariaLabel = `${title} min`;
        if (lim.mode !== 'auto' && lim.min !== null && Number.isFinite(lim.min)) {
          minIn.value = String(Number(lim.min.toFixed(4)));
        }

        const maxIn = document.createElement('input');
        maxIn.type = 'number';
        maxIn.step = 'any';
        maxIn.placeholder = 'Auto';
        maxIn.className = 'um-lim-in um-lim-max';
        maxIn.ariaLabel = `${title} max`;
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
            errEl.textContent = `${title}: Max must be > Min`;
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
          const [curMin, curMax] = ax.yRange || sub.yRange || [0, 1];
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

    // Axis Y-lock checkboxes (per axis so multi-left-axis combined mode has independent locks)
    const lockLabels = [];
    for (const sub of this.chart.subplots) {
      if (sub.el.hidden) continue;
      for (const ax of sub.axes) {
        const lbl = document.createElement('label');
        const cb = document.createElement('input');
        cb.type = 'checkbox';
        cb.dataset.axis = ax.limitKey;
        cb.checked = this.chart.isAxisLocked(ax.limitKey);
        cb.addEventListener('change', () => {
          this.chart.setAxisLock(ax.limitKey, cb.checked);
          this._syncLimitsHighlight();
        });
        lbl.append(cb, document.createTextNode(ax.spec.lockLabel || sub.group.lockLabel));
        lockLabels.push(lbl);
      }
    }
    this._locksEl.replaceChildren(...lockLabels);
    this._paintLayoutControls();
    this._rebuildTierControls();
    if (this._hiResCb) this._hiResCb.checked = !!this.store.highResEnabled;
    this._syncLimitsHighlight();
  }

  _rebuildTierControls() {
    if (!this._tiersEl) return;
    const cur = this.store.getSource();
    const availMask = cur ? sourceTiersMask(cur) : 0x1f;
    const sps = cur?.kind === 'meter' ? (cur.desc?.sps || 0) : 0;
    const availTiers = TIERS.filter((_, i) => (availMask & (1 << i)) !== 0);
    if (availTiers.length <= 1) {
      this._tiersEl.hidden = true;
      this._tiersEl.replaceChildren();
      return;
    }
    this._tiersEl.hidden = false;
    const title = document.createElement('span');
    title.className = 'dim';
    title.textContent = 'History rates:';
    const nodes = [title];
    const enabledCount = availTiers.filter((t) => this.store.isTierEnabled(t)).length;
    for (const tier of availTiers) {
      const lbl = document.createElement('label');
      lbl.className = 'um-ch-chip';
      const cb = document.createElement('input');
      cb.type = 'checkbox';
      cb.dataset.tier = tier;
      const checked = this.store.isTierEnabled(tier);
      cb.checked = checked;
      // Prevent unchecking the very last enabled tier
      cb.disabled = checked && enabledCount <= 1;
      cb.addEventListener('change', () => {
        this.store.setTierEnabled(tier, cb.checked);
        this._rebuildTierControls();
        this._triggerViewportLoad({ immediate: true });
      });
      const text = tier === 'raw' && sps > 0 ? `Raw (${sps} SPS)` : (TIER_LABELS[tier] || tier);
      lbl.append(cb, document.createTextNode(text));
      nodes.push(lbl);
    }
    this._tiersEl.replaceChildren(...nodes);
  }

  _paintRateSel(cur) {
    if (!this._rateSel) return;
    const usable = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);
    this._rateSel.hidden = !usable;
    if (!usable) return;
    const rates = cur.desc.rates?.length ? cur.desc.rates : [2, 10, 50, 1000];
    const rateFocused = typeof document !== 'undefined' && document.activeElement === this._rateSel;
    if (!rateFocused) {
      const curRates = [...(this._rateSel.options || [])].map((o) => Number(o.value));
      if (curRates.length !== rates.length || curRates.some((v, i) => v !== rates[i])) {
        this._rateSel.replaceChildren(...rates.map((r) => {
          const o = document.createElement('option');
          o.value = String(r);
          o.textContent = `${r} SPS`;
          return o;
        }));
      }
      const wantRate = String(cur.desc.sps || rates[0]);
      if (this._rateSel.value !== wantRate) this._rateSel.value = wantRate;
    }
  }

  _syncSource() {
    const sources = this.store.allSources();
    const cur = this.store.getSource();

    syncSelectOptions(
      this._srcSel,
      sources.map((s) => ({
        value: s.id,
        label: s.kind === 'meter'
          ? `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`
          : `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`,
      })),
      cur ? cur.id : undefined,
    );

    const prevSourceId = this._sourceId;
    const changed = cur?.id !== prevSourceId;
    this._sourceId = cur?.id || '';

    if (changed && prevSourceId) {
      this._viewportReqGen++;
      this._cancelContinue();
      this.store.viewportLoader.cancel(prevSourceId);
      if (prevSourceId.startsWith('meter:')) {
        this.store._cancelQueriesByKey?.(`viewport-pd:${prevSourceId.slice(6)}`, { cancelActive: true });
      }
    }

    if (cur) {
      const rebuilt = this.chart.setSchema(cur.desc.channels, {
        includeComputedPower: this._pwrCb.checked,
        combineVI: this._layoutPref.combineVI,
        separateYAxes: this._layoutPref.separateYAxes,
        powerOwnPlot: this._layoutPref.powerOwnPlot,
      });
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
          const winUs = Math.max(0.05, this.chart.windowSeconds || WINDOW_OPTIONS[this._windowIdx] || 10) * 1e6;
          const fromUs = Math.max(cur.desc.logTStartUs, tailUs - winUs);
          const plotPx = this.chart.lastView?.plotPx || this.chart._shownWidth() || 600;
          this._requestViewportWithContinue(cur, fromUs, tailUs, plotPx, {
            chMask: this.chart.visibleChannelMask(),
            immediate: true,
          });
        }
      }
    }

    this._paintRateSel(cur);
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

  _cancelContinue() {
    if (this._continueTimer) {
      clearTimeout(this._continueTimer);
      this._continueTimer = null;
    }
  }

  _targetTierForView(source, a, b, plotPx) {
    if (!source || !(b > a)) return 'raw';
    const pol = this.store.transportPolicyForSource(source);
    const mask = this.store.effectiveTiersMask(source);
    return chooseViewportTier(source, Math.max(1, b - a), plotPx || 600, mask, pol);
  }

  _requestViewportWithContinue(cur, a, b, plotPx, opts = {}) {
    const reqGen = ++this._viewportReqGen;
    this._cancelContinue();
    if (!opts._isRetry) this._continueRetries = 0;
    if (b > a) {
      const vw = this.store.viewWindow;
      if (Math.abs(vw.fromUs - a) > 10_000 || Math.abs(vw.toUs - b) > 10_000 || this.store._lastPlotPx !== plotPx) {
        this.store.setViewWindow(a, b, plotPx);
      }
    }
    const p = this.store.requestViewport(cur, a, b, plotPx, opts);
    if (p && typeof p.then === 'function') {
      p.then((res) => {
        if (reqGen !== this._viewportReqGen) return;
        if (!this._visible || !res || res.cancelled || !(res.remaining > 0)) return;
        const nowSrc = this.store.getSource();
        if (!nowSrc || nowSrc.id !== cur.id) return;
        const pol = this.store.transportPolicyForSource(nowSrc);
        if (pol.transport === 'ble' || pol.transport === 'serial') return;
        const lv = this.chart.lastView;
        if (!lv || !(lv.b > lv.a)) return;
        const curPx = lv.plotPx || this.chart._shownWidth() || 600;
        if (this._targetTierForView(nowSrc, lv.a, lv.b, curPx) !== res.tier) return;
        if (!(lv.a < b && lv.b > a)) return;
        let delayMs;
        if (res.fetched > 0) {
          this._continueRetries = 0;
          delayMs = pol.transport === 'ws' ? 50 : 60;
        } else {
          if (this._continueRetries >= 3) return;
          this._continueRetries++;
          delayMs = 600 * this._continueRetries;
        }
        this._cancelContinue();
        this._continueTimer = setTimeout(() => {
          this._continueTimer = null;
          if (!this._visible || reqGen !== this._viewportReqGen) return;
          const s2 = this.store.getSource();
          const lv2 = this.chart.lastView;
          if (!s2 || s2.id !== cur.id || !lv2 || !(lv2.b > lv2.a)) return;
          const px2 = lv2.plotPx || this.chart._shownWidth() || 600;
          if (this._targetTierForView(s2, lv2.a, lv2.b, px2) !== res.tier) return;
          this._requestViewportWithContinue(s2, lv2.a, lv2.b, px2, {
            chMask: this.chart.visibleChannelMask(),
            immediate: true,
            _isRetry: res.fetched === 0,
          });
        }, delayMs);
        this._continueTimer.unref?.();
      }).catch(() => {});
    }
    return p;
  }

  // Strict viewport-driven lazy loader trigger for pan, zoom, window change,
  // resize, and Live-mode zoom-out (ZERO ±25% padding, ZERO off-screen preloading).
  _onViewChange(view) {
    const cur = this.store.getSource();
    if (!cur || (cur.kind !== 'meter' && cur.kind !== 'sd')) return;
    if (!view || !(view.toUs > view.fromUs)) return;
    const plotPx = this.chart.lastView?.plotPx || this.chart._shownWidth() || 600;
    const chMask = this.chart.visibleChannelMask();

    this._requestViewportWithContinue(cur, view.fromUs, view.toUs, plotPx, { chMask });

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
    this._requestViewportWithContinue(cur, lv.a, lv.b, lv.plotPx || this.chart._shownWidth() || 600, {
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
    this._viewportReqGen++;
    this._cancelContinue();
    const cur = this.store.getSource();
    if (cur) {
      this.store.viewportLoader.cancel(cur.id);
      if (cur.kind === 'meter') {
        this.store._cancelQueriesByKey?.(`viewport-pd:${cur.devId}`, { cancelActive: true });
      }
    }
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

    let statusText = '';
    if (cur.kind === 'meter') {
      const pol = this.store.transportPolicyFor(cur.devId);
      const parts = [cur.backlogNote || (pol.throttled ? `${pol.transport.toUpperCase()} ${pol.maxSps}/${cur.desc.sps} SPS (zoom for full-res)` : `${cur.desc.sps} SPS`)];
      if (!this.store.highResEnabled) parts.push('Coarse only');
      parts.push(`${cur.ring.n} pts`);
      statusText = parts.filter(Boolean).join(' · ');
    } else if (cur.kind === 'sd') {
      const parts = [cur.backlogNote || 'SD log'];
      if (!this.store.highResEnabled) parts.push('Coarse only');
      if (cur.meta?.samples) parts.push(`${cur.meta.samples} pts`);
      statusText = parts.filter(Boolean).join(' · ');
    } else {
      statusText = `${cur.ring.n} samples (${cur.kind})`;
    }
    if (statusText !== this._lastStatusText) {
      this._lastStatusText = statusText;
      this._statusEl.textContent = statusText;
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
      // Cancel any active fetch that became irrelevant (wrong LOD tier or panned off-viewport)
      if (cur.kind === 'meter' || cur.kind === 'sd') {
        const effPx = plotPx || this.chart._shownWidth() || 600;
        const targetTier = this._targetTierForView(cur, a, b, effPx);
        this.store.viewportLoader.cancelIfIrrelevant(cur.id, a, b, targetTier);

        // Self-heal any stranded visible 'loading' gap (e.g., after Live scroll,
        // Android tab resume, or a cancelled/transiently failed fetch).
        if (this.store.ws?.connected) {
          const loadingBands = (this.chart._bands || []).filter((band) => band.kind === 'loading');
          if (loadingBands.length > 0 && !this.store.viewportLoader.getActiveFetch(cur.id) && !this._continueTimer) {
            const sig = `${cur.id}:${targetTier}:${loadingBands.map((x) => `${Math.round(x.from / 1e5)}-${Math.round(x.to / 1e5)}`).join(',')}`;
            if (sig !== this._healSig) {
              this._healSig = sig;
              this._healAttempts = 0;
            }
            const now = Date.now();
            const cooldown = 800 * Math.pow(2, Math.min(2, this._healAttempts));
            if (this._healAttempts < 4 && (now - this._lastHealMs) >= cooldown) {
              this._lastHealMs = now;
              this._healAttempts++;
              this._requestViewportWithContinue(cur, a, b, effPx, {
                chMask: this.chart.visibleChannelMask(),
                immediate: true,
              });
              if (cur.kind === 'meter' && targetTier === 'raw' && (cur.ringHoles || []).some((h) => h[0] < b && h[1] > a)) {
                this.store.pumpBackfill(cur.devId);
              }
            }
          } else if (loadingBands.length === 0) {
            this._healSig = '';
            this._healAttempts = 0;
          }
        }
      }
    }
  }

  dispose() {
    this._visible = false;
    this._viewportReqGen++;
    this._cancelContinue();
    const cur = this.store.getSource();
    if (cur) {
      this.store.viewportLoader.cancel(cur.id);
      if (cur.kind === 'meter') {
        this.store._cancelQueriesByKey?.(`viewport-pd:${cur.devId}`, { cancelActive: true });
      }
    }
    this.store.releaseLease('graph');
    this._unsub?.();
    this.chart.destroy();
  }
}
