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
import { attachGraphKeyboard, standardGraphHints } from '../../../../../../../web/js/libs/tsgraph/src/keyboard.js';

export { formatSpanLabel, nearestWindowIndex };

const TIER_LABELS = Object.freeze({
  raw:    'Raw',
  t100ms: '100ms (10 Hz)',
  t1s:    '1s (1 Hz)',
  t10s:   '10s',
  t1m:    '1m',
});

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

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-bar">
          <select class="um-g-src" aria-label="Meter or capture"></select>
          <select class="um-g-rate" aria-label="Sample rate" title="Meter sample rate" hidden></select>
          <button type="button" class="pane-btn um-g-settings-btn" title="Graph channels, axes &amp; resolution tiers (Alt+,)">Channels ▾</button>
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
          <div class="um-row um-g-tiers"></div>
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
    this._mountMenuBar();
    this._kbd = attachGraphKeyboard(this.chart, {
      scopeEl: this.el,
      plotEl: this._plotArea,
      anchorEl: this.menuBar?.el || this._settingsBtn,
      popoverHost: this.app?.popover || null,
      paneId: `${WIN_IDS.GRAPH}-chpicker`,
      canFollowLive: () => this.store.getSource()?.kind === 'meter',
      onChannelsChange: ({ visible } = {}) => {
        if (this._pwrCb) this._pwrCb.checked = !!this.chart.includeComputedPower;
        this._rebuildSettingsControls();
        this._rebuildLimitsControls();
        this.menuBar?.sync();
        if (visible) this._triggerViewportLoad({ immediate: false });
      },
      onLimitsReset: () => {
        this._rebuildLimitsControls();
        this._syncLimitsHighlight();
        this._syncLockCheckboxes();
        this.menuBar?.sync();
      },
      onViewAction: () => {
        this._paintLiveBtn(this.chart.live);
        this._syncWindowUi(this.chart.windowSeconds);
        this.menuBar?.sync();
        this._triggerViewportLoad({ immediate: false });
      },
      onActiveChange: () => {
        this.app?.ui?.refreshHints?.();
      },
    });
    if (this.app?.keys) this._kbd.attachKeys(this.app.keys);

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
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.GRAPH, () => standardGraphHints({
      active: !!this._kbd?.isActive,
      hasChannels: true,
      canFollow: this.store.getSource()?.kind === 'meter',
      extra: [{ keys: 'Alt+,', label: 'settings' }],
    })) || null;
  }

  attachKeys(keys) {
    this._kbd?.attachKeys(keys);
  }

  openChannelPicker(anchor = null) {
    return this._kbd?.openChannelPicker(anchor || this._menuAnchor() || this._plotArea) || null;
  }

  _menuAnchor() {
    if (this.menuBar?.el?.isConnected) return this.menuBar.el;
    return this._settingsBtn?.isConnected ? this._settingsBtn : this.el;
  }

  _mountMenuBar() {
    if (typeof this.app?.ui?.createMenuBar !== 'function') {
      this.menuBar = null;
      return;
    }
    const bar = this.el.querySelector('.um-bar');
    if (!bar) {
      this.menuBar = null;
      return;
    }
    const recWrap = document.createElement('span');
    recWrap.className = 'um-g-rec-wrap';
    recWrap.style.display = 'inline-flex';
    recWrap.style.alignItems = 'center';
    recWrap.style.gap = '3px';
    recWrap.append(this._recBtn, this._recStopBtn);

    const menus = [
      {
        id: 'graph',
        label: 'Graph',
        title: 'Channels, Y-axis limits, zoom, pan, and live follow',
        items: [
          { act: 'graph:channels', label: 'Channels & Axes…', keys: 'y' },
          { act: 'graph:settings', label: 'Settings & Tiers…', keys: 'Alt+,' },
          { act: 'graph:limits', label: 'Y-Axis Limits…' },
          { act: 'graph:reset-y', label: 'Reset Y Limits', keys: '0' },
          '-',
          { act: 'graph:live', label: 'Follow Live', check: true, keys: 'f' },
          { act: 'graph:zoom-in', label: 'Zoom In', keys: '+' },
          { act: 'graph:zoom-out', label: 'Zoom Out', keys: '-' },
          { act: 'graph:pan-left', label: 'Pan Earlier', keys: '[' },
          { act: 'graph:pan-right', label: 'Pan Later', keys: ']' },
        ],
      },
      {
        id: 'capture',
        label: 'Capture',
        title: 'SD card recording, energy counter, and log export',
        items: [
          { act: 'capture:rec', label: 'Start / Pause Recording' },
          { act: 'capture:stop', label: 'Stop & Save Session' },
          '-',
          { act: 'capture:reset-wh', label: 'Reset Energy (Wh)', danger: true },
          { act: 'capture:log', label: 'Log & Export…' },
        ],
      },
      {
        id: 'view',
        label: 'View',
        title: 'Overlays, resolution tiers, and toolbar layout',
        items: [
          { act: 'view:pd', label: 'Show PD Markers', check: true, keepOpen: true },
          { act: 'view:pwr', label: 'Computed Power (W)', check: true, keepOpen: true },
          { act: 'view:hires', label: 'Stream High-Res on Zoom', check: true, keepOpen: true },
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
    ];

    this.menuBar = this.app.ui.createMenuBar({
      id: WIN_IDS.GRAPH,
      prefKey: 'usbMeterGraphBar',
      menus,
      slots: {
        src: this._srcSel,
        rate: this._rateSel,
        live: this._liveBtn,
        rec: recWrap,
        win: this._winLbl,
        status: this._statusEl,
      },
      slotMeta: [
        { id: 'src', label: 'Meter / capture selector', face: 'KM003C ▾' },
        { id: 'rate', label: 'Sample rate', face: '10 SPS ▾' },
        { id: 'live', label: 'Live follow toggle', face: 'Live' },
        { id: 'rec', label: 'SD record / stop buttons', face: '● Rec ■' },
        { id: 'win', label: 'Time window span', face: '10s' },
        { id: 'status', label: 'Status text', face: 'Ready' },
      ],
      defaultLayout: {
        left: ['m:graph', 'm:capture', 'm:view', 'src', 'rate'],
        center: [],
        right: ['live', 'rec', 'win', 'status'],
      },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._menuStates(),
      onAction: (act) => this._onMenuAction(act),
    });
    bar.replaceWith(this.menuBar.el);
    this.menuBar.sync();
  }

  _menuStates() {
    const cur = this.store.getSource();
    const isMeter = cur?.kind === 'meter' && !cur.desc?.isBootloader;
    const rs = cur?.desc?.recState || 'stopped';
    const recLabel = rs === 'recording' ? 'Pause SD Recording'
      : rs === 'paused' ? 'Resume SD Recording'
      : 'Start SD Recording';
    return new Map([
      ['graph:limits', { checked: !!this.chart?.hasCustomLimits?.() }],
      ['graph:reset-y', { disabled: !this.chart?.hasCustomLimits?.() }],
      ['graph:live', { checked: !!this.chart?.live, disabled: !isMeter }],
      ['capture:rec', { disabled: !isMeter, label: recLabel }],
      ['capture:stop', { disabled: !isMeter || (rs !== 'recording' && rs !== 'paused') }],
      ['capture:reset-wh', { disabled: !isMeter }],
      ['view:pd', { checked: !!this._pdCb?.checked }],
      ['view:pwr', { checked: !!this._pwrCb?.checked }],
      ['view:hires', { checked: !!this._hiResCb?.checked }],
    ]);
  }

  _onMenuAction(act) {
    if (act === 'custombar') { this.menuBar?.openCustomize?.(); return; }
    if (act === 'graph:channels') { this.openChannelPicker(this._menuAnchor()); return; }
    if (act === 'graph:settings') { this.openSettings(); return; }
    if (act === 'graph:limits') { this.openLimits(); return; }
    if (act === 'graph:reset-y') {
      this.chart.clearAllAxisLimits?.();
      this._rebuildLimitsControls();
      this._syncLimitsHighlight();
      this._syncLockCheckboxes();
      this.menuBar?.sync();
      return;
    }
    if (act === 'graph:live') {
      const src = this.store.getSource();
      if (src && src.kind !== 'meter') return;
      this.chart.setLive(!this.chart.live);
      this._paintLiveBtn(this.chart.live);
      this.menuBar?.sync();
      return;
    }
    if (act === 'graph:zoom-in') { this._kbd?.zoom?.(0.5); return; }
    if (act === 'graph:zoom-out') { this._kbd?.zoom?.(2.0); return; }
    if (act === 'graph:pan-left') { this._kbd?.pan?.(-0.25); return; }
    if (act === 'graph:pan-right') { this._kbd?.pan?.(0.25); return; }
    if (act === 'capture:rec') { this._recBtn?.click(); return; }
    if (act === 'capture:stop') { this._recStopBtn?.click(); return; }
    if (act === 'capture:reset-wh') { this._resetWhBtn?.click(); return; }
    if (act === 'capture:log') { this._logBtn?.click(); return; }
    if (act === 'view:pd' && this._pdCb) {
      this._pdCb.checked = !this._pdCb.checked;
      this._pdCb.dispatchEvent(new Event('change'));
      this.menuBar?.sync();
      return;
    }
    if (act === 'view:pwr' && this._pwrCb) {
      this._pwrCb.checked = !this._pwrCb.checked;
      this._pwrCb.dispatchEvent(new Event('change'));
      this.menuBar?.sync();
      return;
    }
    if (act === 'view:hires' && this._hiResCb) {
      this._hiResCb.checked = !this._hiResCb.checked;
      this._hiResCb.dispatchEvent(new Event('change'));
      this.menuBar?.sync();
    }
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
    this.app.popover.open(this._menuAnchor(), this._settingsEl, WIN_IDS.GRAPH);
  }

  openLimits() {
    if (!this.app.popover) return;
    this._rebuildLimitsControls();
    this.app.popover.open(this._menuAnchor(), this._limitsEl, `${WIN_IDS.GRAPH}-limits`);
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
    this.menuBar?.sync();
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
        const lv = this.chart.lastView;
        if (!lv || !(lv.b > lv.a)) return;
        const curPx = lv.plotPx || this.chart._shownWidth() || 600;
        if (this._targetTierForView(nowSrc, lv.a, lv.b, curPx) !== res.tier) return;
        if (!(lv.a < b && lv.b > a)) return;
        let delayMs;
        if (res.fetched > 0) {
          this._continueRetries = 0;
          delayMs = pol.transport === 'ble' ? 350 : pol.transport === 'serial' ? 200 : pol.transport === 'ws' ? 50 : 60;
        } else {
          if (this._continueRetries >= 3) return;
          this._continueRetries++;
          delayMs = (pol.transport === 'ble' ? 900 : 600) * this._continueRetries;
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
    this._kbd?.exitActive?.();
    this._kbd?.closeChannelPicker?.({ restore: false });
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
    this.menuBar?.destroy?.();
    this._kbd?.dispose?.();
    this._disposeHints?.();
    this._unsub?.();
    this.chart.destroy();
  }
}
