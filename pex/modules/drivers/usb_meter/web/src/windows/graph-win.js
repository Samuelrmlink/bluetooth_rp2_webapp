// Shared Adaptive USB Meter Graph Window (`usb_meter.graph`).
//
// - Built on the boot-loaded BTGW MenuBar framework (`app.ui.createMenuBar`):
//   File | Data | View | Logging | Help + compact right-side status readout.
// - Corner `Live` overlay button inside the graph viewport (targeted shortcut
//   exception mirroring `View -> Follow Live` for right-edge live lock).
// - Seamless Live + Backlog Stitching via usb_meter.log_query on pan-left,
//   zoom-in on throttled transports (BLE/Serial/Peer), and wake from sleep.

import { AdaptiveChartGroup, WINDOW_OPTIONS, ENERGY_CHANNEL_ID, ENERGY_CHANNEL_SPEC } from '../chart.js';
import { WIN_IDS } from '../state.js';
import { TIERS } from '../log/planner.js';
import { chooseViewportTier, sourceTiersMask } from '../log/viewport-loader.js';
import { formatSpanLabel, nearestWindowIndex } from '../../../../../../../web/js/libs/tsgraph/src/config.js';
import { MenuBar } from '../../../../../../../web/js/controls/menubar.js';
import { askConfirm } from '../../../../../../../web/js/controls/confirm.js';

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
  const def = { combineVI: true, separateYAxes: false, powerOwnPlot: false, energyOwnPlot: true };
  try {
    if (typeof localStorage === 'undefined') return def;
    const raw = JSON.parse(localStorage.getItem(LAYOUT_PREF_KEY) || 'null');
    if (!raw || typeof raw !== 'object') return def;
    return {
      combineVI: raw.combineVI !== undefined ? !!raw.combineVI : true,
      separateYAxes: !!raw.separateYAxes,
      powerOwnPlot: !!raw.powerOwnPlot,
      energyOwnPlot: raw.energyOwnPlot !== undefined ? !!raw.energyOwnPlot : true,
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
        energyOwnPlot: !!pref.energyOwnPlot,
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
    this._powerEnabled = false;
    this._energyEnabled = false;

    el.innerHTML = `
      <div class="um-pane">
        <div class="um-g-bar-host"></div>
        <div class="pane-settings um-g-limits" hidden></div>
        <div class="tsg-inspect-bar" hidden></div>
        <div class="um-plot-wrap">
          <button type="button" class="um-live-corner um-live-btn" aria-pressed="true" title="Toggle right-edge live lock (View → Follow Live)">Live</button>
          <div class="um-plot-area tsg-plot-area"></div>
        </div>
      </div>`;

    const q = (s) => el.querySelector(s);
    this._barHost = q('.um-g-bar-host');
    this._limitsEl = q('.um-g-limits');
    this._liveBtn = q('.um-live-corner');
    this._inspectBar = q('.tsg-inspect-bar');
    this._plotArea = q('.um-plot-area');

    this._statusEl = document.createElement('span');
    this._statusEl.className = 'um-g-status um-g-status-slot dim';

    // Window slider widget (lives inside View -> Show -> Time Window submenu)
    this._slider = document.createElement('input');
    this._slider.type = 'range';
    this._slider.className = 'um-g-slider';
    this._slider.min = '0';
    this._slider.max = String(WINDOW_OPTIONS.length - 1);
    this._slider.value = String(this._windowIdx);
    this._winVal = document.createElement('span');
    this._winVal.className = 'um-g-win-val dim';
    this._winVal.textContent = formatSpanLabel(WINDOW_OPTIONS[this._windowIdx]);

    this._buildMenuBar();

    this.chart = new AdaptiveChartGroup(this._plotArea, {
      inspectBarEl: this._inspectBar,
      combineVI: this._layoutPref.combineVI,
      separateYAxes: this._layoutPref.separateYAxes,
      powerOwnPlot: this._layoutPref.powerOwnPlot,
      energyOwnPlot: this._layoutPref.energyOwnPlot,
      onEventPick: (pick) => {
        if (!pick) return;
        this.store.setEventSelection(pick.isUsb ? -1 : pick.idx, pick.isUsb ? pick.idx : -1);
        this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);
      },
      onLiveChange: (live) => {
        this._paintLiveBtn(live);
        this.menuBar?.sync();
      },
      onWindowChange: (spanSeconds) => this._syncWindowUi(spanSeconds),
      onViewChange: (view) => this._onViewChange(view),
    });

    this.chart.histProvider = (a, b, plotPx) => this.store.histChunksForSession(this.store.getSource(), a, b, plotPx);
    this.chart.bandsProvider = (a, b, plotPx) => this.store.bandsForSession(this.store.getSource(), a, b, plotPx);
    this.chart.holesProvider = () => this.store.getSource()?.ringHoles || null;

    this._wireControls();
    this._unsub = store.subscribe((reason) => {
      if (reason === 'view-window') return;
      if (reason === 'event-selection') {
        this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);
        return;
      }
      if (reason === 'highres') {
        this._rebuildHistorySubmenu();
        this.menuBar?.sync();
        this.chart.dirty = true;
        return;
      }
      if (reason === 'samples' && !this.chart.live) {
        const cur = this.store.getSource();
        const lv = this.chart.lastView;
        if (cur?.kind === 'meter' && lv && lv.b > lv.a && cur.ring?.n > 2 && cur.lastLiveUs > lv.b) return;
      }
      this.chart.dirty = true;
      if (reason === 'selection' || reason === 'meters' || reason === 'list' || reason === 'offline') {
        this._syncSource();
      }
    });
    this._syncSource();
  }

  _buildMenuBar() {
    const menus = [
      {
        id: 'file',
        label: 'File',
        title: 'Open captures and export logs',
        items: [
          { act: 'open-log', label: 'Open Local Capture…', icon: 'upload', short: 'Open' },
          { act: 'open-export', label: 'Export CSV / Manage Logs…', icon: 'download', short: 'Export' },
        ],
      },
      {
        id: 'data',
        label: 'Data',
        title: 'Meter selection, sample rate, and streaming control',
        items: [
          { sub: 'meters', label: 'Meter', open: false, items: [] },
          { sub: 'rates', label: 'Sample Rate', open: false, items: [] },
          '-',
          { act: 'stream-start', label: 'Start Sampling', icon: 'run', short: 'Start' },
          { act: 'stream-pause', label: 'Pause Sampling', icon: 'stop', short: 'Pause' },
        ],
      },
      {
        id: 'view',
        label: 'View',
        title: 'Channels, overlays, independent graphs, axes, and toolbar',
        items: [
          { act: 'live', label: 'Follow Live', check: true, keepOpen: true, keys: 'L', short: 'Live' },
          { sub: 'channels', label: 'Channels', open: false, items: [] },
          '-',
          { group: 'Show' },
          { act: 'show-pd', label: 'PD Markers', check: true, keepOpen: true, short: 'PD' },
          { act: 'open-limits', label: 'Y-Axis Limits…', short: 'Limits' },
          {
            sub: 'window',
            label: 'Time Window',
            open: false,
            items: [
              {
                widget: 'win-slider',
                render: (host) => {
                  const row = document.createElement('div');
                  row.className = 'um-win-slider-row';
                  row.append(this._slider, this._winVal);
                  host.replaceChildren(row);
                },
              },
              '-',
              ...WINDOW_OPTIONS.map((secs, i) => ({
                act: `win:${i}`,
                label: formatSpanLabel(secs),
                radio: 'window',
                keepOpen: true,
              })),
            ],
          },
          { sub: 'history', label: 'History Detail', open: false, items: [] },
          '-',
          { group: 'Independent Graphs' },
          { act: 'ind-split-vi', label: 'Separate Voltage / Current Graphs', check: true, keepOpen: true, short: 'Split V/I' },
          { act: 'ind-power-own', label: 'Computed Power (W) on Own Graph', check: true, keepOpen: true, short: 'Power Plot' },
          { act: 'ind-energy-own', label: 'Total Computed Energy (Wh) on Own Graph', check: true, keepOpen: true, short: 'Wh Plot' },
          { act: 'ind-multi-y', label: 'Multi-Y-Axis Left Legends', check: true, keepOpen: true, short: 'Left Axes' },
          '-',
          { act: 'custombar', label: 'Customize toolbar…' },
        ],
      },
      {
        id: 'logging',
        label: 'Logging',
        title: 'SD card recording, restart, energy reset, and log manager',
        items: [
          { act: 'rec-toggle', label: 'Start Recording', icon: 'run', short: 'Rec' },
          { act: 'rec-stop', label: 'Stop & Save Recording', icon: 'stop', short: 'Stop Rec' },
          { act: 'rec-restart', label: 'Restart Recording…', danger: true, short: 'Restart Rec' },
          '-',
          { act: 'reset-wh', label: 'Reset Wh…', danger: true, short: 'Reset Wh' },
          '-',
          { act: 'open-log', label: 'Manage Logs & Browser Cache…', short: 'Logs' },
        ],
      },
      {
        id: 'help',
        label: 'Help',
        title: 'Graph gestures and shortcuts',
        items: [
          { act: 'graph-help', label: 'Gestures & Shortcuts…', short: '?' },
        ],
      },
    ];

    const opts = {
      id: 'usb_meter.graph',
      menus,
      slots: { status: this._statusEl },
      slotMeta: [{ id: 'status', label: 'Meter status readout', face: 'Status' }],
      defaultLayout: {
        left: ['m:file', 'm:data', 'm:view', 'm:logging', 'm:help'],
        center: [],
        right: ['status'],
      },
      fixed: ['m:view'],
      customizable: true,
      getStates: () => this._actionStates(),
      onOpenMenu: (which) => this._onOpenMenu(which),
      onAction: (act) => this._onMenuAction(act),
    };
    this.menuBar = this.app?.ui?.createMenuBar
      ? this.app.ui.createMenuBar(opts)
      : new MenuBar(this.app, opts);
    this._barHost.appendChild(this.menuBar.el);
  }

  _confirm(opts) {
    if (this.app?.ui?.confirm) return this.app.ui.confirm(opts);
    return askConfirm(this.app, opts);
  }

  _onOpenMenu(which) {
    if (which === 'data') {
      this._rebuildMetersSubmenu();
      this._rebuildRatesSubmenu();
    } else if (which === 'view') {
      this._rebuildChannelsSubmenu();
      this._rebuildHistorySubmenu();
    }
  }

  _actionStates() {
    const s = new Map();
    const cur = this.store.getSource();
    const isMeter = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);
    const streaming = isMeter && !!cur.desc.streaming;
    const rs = isMeter ? (cur.desc.recState || 'stopped') : 'stopped';

    // Data menu
    for (const src of this.store.allSources()) {
      s.set(`src:${src.id}`, { checked: cur?.id === src.id });
    }
    const rates = isMeter && cur.desc.rates?.length ? cur.desc.rates : [2, 10, 50, 1000];
    for (const r of rates) {
      s.set(`rate:${r}`, { disabled: !isMeter, checked: isMeter && Number(cur.desc.sps) === Number(r) });
    }
    s.set('stream-start', { disabled: !isMeter || streaming });
    s.set('stream-pause', { disabled: !isMeter || !streaming });

    // View menu
    s.set('live', { disabled: !isMeter, checked: !!(isMeter && this.chart?.live) });
    s.set('show-pd', { checked: !!this.chart?.pdVisible });
    s.set('open-limits', { label: this.chart?.hasCustomLimits() ? 'Y-Axis Limits… (active)' : 'Y-Axis Limits…' });

    // Channels tickboxes
    const chVis = (id) => !!this.chart?.isChannelVisible(id);
    if (this.chart) {
      for (const sub of this.chart.subplots) {
        for (const ch of sub.group.channels) {
          if (ch.id === 'power_calc' || ch.id === ENERGY_CHANNEL_ID) continue;
          s.set(`ch:${ch.id}`, { checked: chVis(ch.id) });
        }
      }
    }
    const pwrOn = !!this._powerEnabled;
    const energyOn = !!this._energyEnabled;
    s.set('ch:power_calc', { checked: pwrOn });
    s.set(`ch:${ENERGY_CHANNEL_ID}`, { checked: energyOn, disabled: !this.chart?.supportsComputedEnergy() });

    // Time Window radios
    for (let i = 0; i < WINDOW_OPTIONS.length; i++) {
      s.set(`win:${i}`, { checked: i === this._windowIdx });
    }

    // History Detail
    s.set('hist-hires', { checked: !!this.store.highResEnabled });
    const availMask = cur ? sourceTiersMask(cur) : 0x1f;
    const availTiers = TIERS.filter((_, i) => (availMask & (1 << i)) !== 0);
    const enabledCount = availTiers.filter((t) => this.store.isTierEnabled(t)).length;
    for (const tier of availTiers) {
      const on = this.store.isTierEnabled(tier);
      s.set(`tier:${tier}`, { checked: on, disabled: on && enabledCount <= 1 });
    }

    // Independent Graphs section
    const split = !this._layoutPref.combineVI;
    s.set('ind-split-vi', { checked: split });
    s.set('ind-power-own', {
      checked: !!this._layoutPref.powerOwnPlot,
      disabled: !pwrOn || split,
      title: !pwrOn ? 'Enable Computed Power (W) under Channels first' : 'Give Computed Power (W) its own stacked graph',
    });
    s.set('ind-energy-own', {
      checked: !!this._layoutPref.energyOwnPlot,
      disabled: !energyOn || split,
      title: !energyOn ? 'Enable Total Computed Energy (Wh) under Channels first' : 'Give Total Computed Energy (Wh) its own stacked graph',
    });
    s.set('ind-multi-y', {
      checked: !!this._layoutPref.separateYAxes,
      disabled: split,
      title: split
        ? 'Independent graphs already have dedicated Y-axes; uncheck Separate Voltage / Current to use multi-Y-axis left legends on a combined graph'
        : 'Show color-coded independent Y-axis legends on the left side (otherwise values appear on hover)',
    });

    // Logging menu
    s.set('rec-toggle', {
      disabled: !isMeter,
      label: rs === 'recording' ? 'Pause Recording' : (rs === 'paused' ? 'Resume Recording' : 'Start Recording'),
    });
    s.set('rec-stop', { disabled: !isMeter || rs === 'stopped' });
    s.set('rec-restart', { disabled: !isMeter });
    s.set('reset-wh', { disabled: !isMeter });

    return s;
  }

  _applyLayoutChange(patch) {
    Object.assign(this._layoutPref, patch);
    saveGraphLayoutPref(this._layoutPref);
    this.chart.combineVI = this._layoutPref.combineVI;
    this.chart.separateYAxes = this._layoutPref.separateYAxes;
    this.chart.powerOwnPlot = this._layoutPref.powerOwnPlot;
    this.chart.energyOwnPlot = this._layoutPref.energyOwnPlot;
    const src = this.store.getSource();
    if (src) {
      this.chart.setSchema(src.desc.channels, {
        includeComputedPower: this._powerEnabled,
        includeComputedEnergy: this._energyEnabled,
        combineVI: this._layoutPref.combineVI,
        separateYAxes: this._layoutPref.separateYAxes,
        powerOwnPlot: this._layoutPref.powerOwnPlot,
        energyOwnPlot: this._layoutPref.energyOwnPlot,
        force: true,
      });
    }
    this._rebuildChannelsSubmenu();
    this._rebuildLimitsControls();
    this.menuBar?.sync();
    this.chart.dirty = true;
  }

  async _onMenuAction(act) {
    const src = this.store.getSource();
    const isMeter = !!(src && src.kind === 'meter' && !src.desc.isBootloader);

    if (act === 'open-log' || act === 'open-export') {
      this.store.openLogDialog(src);
      return;
    }
    if (act.startsWith('src:')) {
      this.store.selectSource(act.slice(4));
      this._syncSource();
      return;
    }
    if (act.startsWith('rate:')) {
      if (!isMeter) return;
      const sps = Number(act.slice(5));
      if (!Number.isFinite(sps) || sps <= 0) return;
      try {
        await this.store.control(src.devId, 'set_rate', { sps });
        this.store.refreshAll();
      } catch {}
      this.menuBar?.sync();
      return;
    }
    if (act === 'stream-start') {
      if (!isMeter) return;
      try {
        await this.store.control(src.devId, 'start', { sps: src.desc.sps || 10 });
        this.store.refreshAll();
      } catch {}
      return;
    }
    if (act === 'stream-pause') {
      if (!isMeter) return;
      try {
        await this.store.control(src.devId, 'stop');
        this.store.refreshAll();
      } catch {}
      return;
    }
    if (act === 'live') {
      if (!isMeter) return;
      this.chart.setLive(!this.chart.live);
      this._paintLiveBtn(this.chart.live);
      this.menuBar?.sync();
      return;
    }
    if (act.startsWith('ch:')) {
      const id = act.slice(3);
      if (id === 'power_calc') {
        this._powerEnabled = !this._powerEnabled;
        if (src) {
          this.chart.setSchema(src.desc.channels, {
            includeComputedPower: this._powerEnabled,
            includeComputedEnergy: this._energyEnabled,
            combineVI: this._layoutPref.combineVI,
            separateYAxes: this._layoutPref.separateYAxes,
            powerOwnPlot: this._layoutPref.powerOwnPlot,
            energyOwnPlot: this._layoutPref.energyOwnPlot,
            force: true,
          });
        }
        this._rebuildLimitsControls();
        this.menuBar?.sync();
        return;
      }
      if (id === ENERGY_CHANNEL_ID) {
        this._energyEnabled = !this._energyEnabled;
        this.chart.setChannelVisible(ENERGY_CHANNEL_ID, this._energyEnabled);
        this._rebuildLimitsControls();
        if (this._energyEnabled) this._triggerViewportLoad({ immediate: false });
        this.menuBar?.sync();
        return;
      }
      const next = !this.chart.isChannelVisible(id);
      this.chart.setChannelVisible(id, next);
      this._rebuildLimitsControls();
      if (next) this._triggerViewportLoad({ immediate: false });
      this.menuBar?.sync();
      return;
    }
    if (act === 'show-pd') {
      const next = !this.chart.pdVisible;
      this.chart.setPdVisible(next);
      this.store.graphPdVisible = next;
      this._syncLease();
      if (next) this._triggerViewportLoad({ immediate: true });
      this.menuBar?.sync();
      return;
    }
    if (act === 'open-limits') {
      this.openLimits();
      return;
    }
    if (act.startsWith('win:')) {
      const idx = parseInt(act.slice(4), 10);
      if (Number.isFinite(idx) && idx >= 0 && idx < WINDOW_OPTIONS.length) {
        this._windowIdx = idx;
        const secs = WINDOW_OPTIONS[idx];
        this._syncWindowUi(secs);
        this.chart.setWindowSeconds(secs);
        this._triggerViewportLoad({ immediate: true });
        this.menuBar?.sync();
      }
      return;
    }
    if (act === 'hist-hires') {
      this.store.setHighResEnabled(!this.store.highResEnabled);
      this._rebuildHistorySubmenu();
      this._triggerViewportLoad({ immediate: true });
      this.menuBar?.sync();
      return;
    }
    if (act.startsWith('tier:')) {
      const tier = act.slice(5);
      this.store.setTierEnabled(tier, !this.store.isTierEnabled(tier));
      this._rebuildHistorySubmenu();
      this._triggerViewportLoad({ immediate: true });
      this.menuBar?.sync();
      return;
    }
    if (act === 'ind-split-vi') {
      this._applyLayoutChange({ combineVI: !this._layoutPref.combineVI });
      return;
    }
    if (act === 'ind-power-own') {
      if (!this._powerEnabled) return;
      this._applyLayoutChange({ powerOwnPlot: !this._layoutPref.powerOwnPlot });
      return;
    }
    if (act === 'ind-energy-own') {
      if (!this._energyEnabled) return;
      this._applyLayoutChange({ energyOwnPlot: !this._layoutPref.energyOwnPlot });
      return;
    }
    if (act === 'ind-multi-y') {
      this._applyLayoutChange({ separateYAxes: !this._layoutPref.separateYAxes });
      return;
    }
    if (act === 'rec-toggle') {
      if (!isMeter) return;
      const rs = src.desc.recState;
      const cmd = rs === 'recording' ? 'pause' : (rs === 'paused' ? 'resume' : 'start');
      this.store.logControl(src.devId, cmd).catch(() => {});
      return;
    }
    if (act === 'rec-stop') {
      if (!isMeter) return;
      this.store.logControl(src.devId, 'stop').catch(() => {});
      return;
    }
    if (act === 'rec-restart') {
      if (!isMeter) return;
      const ok = await this._confirm({
        title: 'Restart Recording',
        message: 'Stop the current SD recording session and start a brand-new recording session now?',
        ok: 'Restart Recording',
        danger: true,
      });
      if (!ok) return;
      try {
        if (src.desc.recState && src.desc.recState !== 'stopped') {
          await this.store.logControl(src.devId, 'stop');
        }
        await this.store.logControl(src.devId, 'start');
      } catch {}
      return;
    }
    if (act === 'reset-wh') {
      if (!isMeter) return;
      const ok = await this._confirm({
        title: 'Reset Energy Counter (Wh)',
        message: 'Reset the meter’s accumulated Energy (Wh) and Charge (Ah) counters to zero?',
        ok: 'Reset Wh',
        danger: true,
      });
      if (!ok) return;
      this.store.control(src.devId, 'energy_reset').catch(() => {});
      return;
    }
    if (act === 'graph-help') {
      await this._confirm({
        title: 'Meter Graph — Gestures & Shortcuts',
        message: 'Scroll / Pinch: Zoom timeline · Drag: Pan history (exits Live) · Corner Live pill or View → Follow Live: Snap back to live right-edge · Drag divider bar: Resize stacked graphs (double-click resets) · Hover / Tap: Inspect exact values.',
        ok: 'Close',
        danger: false,
      });
    }
  }

  _wireControls() {
    this._liveBtn.addEventListener('click', () => {
      const src = this.store.getSource();
      if (src && src.kind !== 'meter') return;
      this.chart.setLive(!this.chart.live);
      this._paintLiveBtn(this.chart.live);
      this.menuBar?.sync();
    });
    this._slider.addEventListener('input', () => {
      if (this._syncingSlider) return;
      this._windowIdx = parseInt(this._slider.value, 10) || 0;
      const secs = WINDOW_OPTIONS[this._windowIdx];
      this._winVal.textContent = formatSpanLabel(secs);
      this.chart.setWindowSeconds(secs);
      this.menuBar?.sync();
    });
    this._slider.addEventListener('change', () => {
      if (this._syncingSlider) return;
      this._triggerViewportLoad({ immediate: true });
    });
  }

  _rebuildMetersSubmenu() {
    const sources = this.store.allSources();
    const cur = this.store.getSource();
    const items = sources.length
      ? sources.map((s) => ({
          act: `src:${s.id}`,
          label: s.kind === 'meter'
            ? `${s.desc.model}${s.desc.serial ? ` · ${s.desc.serial}` : ` #${s.devId}`}`
            : `${s.kind === 'sd' ? '[SD] ' : '[File] '}${s.name}`,
          radio: 'meter',
          checked: cur?.id === s.id,
        }))
      : [{ act: 'src:none', label: 'No meters connected', disabled: true }];
    this.menuBar?.setSubmenuItems('data', 'meters', items);
  }

  _rebuildRatesSubmenu() {
    const cur = this.store.getSource();
    const usable = !!(cur && cur.kind === 'meter' && !cur.desc.isBootloader);
    const rates = usable && cur.desc.rates?.length ? cur.desc.rates : [2, 10, 50, 1000];
    const items = rates.map((r) => ({
      act: `rate:${r}`,
      label: `${r} SPS`,
      radio: 'rate',
      checked: usable && Number(cur.desc.sps) === Number(r),
      disabled: !usable,
    }));
    this.menuBar?.setSubmenuItems('data', 'rates', items);
  }

  _rebuildChannelsSubmenu() {
    const items = [];
    const seen = new Set();
    if (this.chart) {
      for (const sub of this.chart.subplots) {
        for (const ch of sub.group.channels) {
          if (seen.has(ch.id) || ch.id === 'power_calc' || ch.id === ENERGY_CHANNEL_ID) continue;
          seen.add(ch.id);
          items.push({
            act: `ch:${ch.id}`,
            label: ch.unit ? `${ch.label} (${ch.unit})` : ch.label,
            check: true,
            checked: this.chart.isChannelVisible(ch.id),
            keepOpen: true,
          });
        }
      }
    }
    items.push('-');
    items.push({
      act: 'ch:power_calc',
      label: 'Computed Power (W)',
      check: true,
      checked: !!this._powerEnabled,
      keepOpen: true,
    });
    if (this.chart?.supportsComputedEnergy()) {
      items.push({
        act: `ch:${ENERGY_CHANNEL_ID}`,
        label: 'Total Computed Energy (Wh)',
        check: true,
        checked: !!this._energyEnabled,
        keepOpen: true,
      });
    }
    this.menuBar?.setSubmenuItems('view', 'channels', items);
  }

  _rebuildHistorySubmenu() {
    const cur = this.store.getSource();
    const availMask = cur ? sourceTiersMask(cur) : 0x1f;
    const sps = cur?.kind === 'meter' ? (cur.desc?.sps || 0) : 0;
    const availTiers = TIERS.filter((_, i) => (availMask & (1 << i)) !== 0);
    const enabledCount = availTiers.filter((t) => this.store.isTierEnabled(t)).length;
    const items = [
      {
        act: 'hist-hires',
        label: 'Stream high-res on zoom',
        check: true,
        checked: !!this.store.highResEnabled,
        keepOpen: true,
      },
    ];
    if (availTiers.length > 1) {
      items.push('-');
      for (const tier of availTiers) {
        const checked = this.store.isTierEnabled(tier);
        items.push({
          act: `tier:${tier}`,
          label: tier === 'raw' && sps > 0 ? `Raw (${sps} SPS)` : (TIER_LABELS[tier] || tier),
          check: true,
          checked,
          disabled: checked && enabledCount <= 1,
          keepOpen: true,
        });
      }
    }
    this.menuBar?.setSubmenuItems('view', 'history', items);
  }

  _syncWindowUi(spanSeconds) {
    const lbl = formatSpanLabel(spanSeconds);
    this._winVal.textContent = lbl;
    const idx = nearestWindowIndex(spanSeconds);
    this._windowIdx = idx;
    this._syncingSlider = true;
    try {
      this._slider.value = String(idx);
    } finally {
      this._syncingSlider = false;
    }
    this.menuBar?.sync();
  }

  openSettings() {
    this.menuBar?.openMenu('view');
  }

  openLimits() {
    if (!this.app?.popover) return;
    this._rebuildLimitsControls();
    const anchor = this.menuBar?.el?.querySelector('[data-menu="view"]') || this.menuBar?.el || this.el;
    this.app.popover.open(anchor, this._limitsEl, `${WIN_IDS.GRAPH}-limits`);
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

          if (minVal === null && maxVal === null) this.chart.setAxisLimit(key, { mode: 'auto' });
          else this.chart.setAxisLimit(key, { mode: 'manual', min: minVal, max: maxVal });
          this.menuBar?.sync();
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
          this.menuBar?.sync();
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
          this.menuBar?.sync();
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
      this.menuBar?.sync();
    });
    foot.append(resetAllBtn, errEl);
    rows.push(foot);

    this._limitsEl.replaceChildren(...rows);
  }

  _paintLiveBtn(live) {
    this._liveBtn.setAttribute('aria-pressed', live ? 'true' : 'false');
    this._liveBtn.textContent = live ? 'Live' : 'Paused';
  }

  _syncSource() {
    const cur = this.store.getSource();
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
        includeComputedPower: this._powerEnabled,
        includeComputedEnergy: this._energyEnabled,
        combineVI: this._layoutPref.combineVI,
        separateYAxes: this._layoutPref.separateYAxes,
        powerOwnPlot: this._layoutPref.powerOwnPlot,
        energyOwnPlot: this._layoutPref.energyOwnPlot,
      });
      if (rebuilt || changed) {
        this._rebuildChannelsSubmenu();
        this._rebuildLimitsControls();
      }
      this.chart.setSelection(this.store.selectedPd, this.store.selectedUsb);

      if (changed) {
        if (cur.kind === 'meter') {
          this.chart.setLive(true);
          this._liveBtn.disabled = false;
          this._liveBtn.hidden = false;
        } else {
          const spanS = (cur.meta?.t_end_us > cur.meta?.t_start_us)
            ? (cur.meta.t_end_us - cur.meta.t_start_us) * 1e-6
            : (cur.ring.n > 1 ? (cur.ring.timeAt(cur.ring.n - 1) - cur.ring.timeAt(0)) * 1e-6 : 1);
          this.chart.showWholeRange(spanS);
          this._liveBtn.disabled = true;
          this._liveBtn.hidden = true;
        }
        this._paintLiveBtn(this.chart.live);
      }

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

    this._rebuildMetersSubmenu();
    this._rebuildRatesSubmenu();
    this._rebuildHistorySubmenu();
    this.menuBar?.sync();
    this._syncLease();
    this.chart.dirty = true;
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

  _onViewChange(view) {
    const cur = this.store.getSource();
    if (!cur || (cur.kind !== 'meter' && cur.kind !== 'sd')) return;
    if (!view || !(view.toUs > view.fromUs)) return;
    const plotPx = this.chart.lastView?.plotPx || this.chart._shownWidth() || 600;
    const chMask = this.chart.visibleChannelMask();

    this._requestViewportWithContinue(cur, view.fromUs, view.toUs, plotPx, { chMask });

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
    this.menuBar?.close();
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
      const name = cur.desc.model || `#${cur.devId}`;
      const rate = cur.backlogNote || (pol.throttled ? `${pol.transport.toUpperCase()} ${pol.maxSps}/${cur.desc.sps} SPS` : `${cur.desc.sps} SPS`);
      const rec = cur.desc.recState === 'recording' ? '● Rec' : (cur.desc.recState === 'paused' ? '⏸ Rec' : '');
      const win = formatSpanLabel(this.chart.windowSeconds || WINDOW_OPTIONS[this._windowIdx] || 10);
      statusText = [name, rate, rec, win].filter(Boolean).join(' · ');
    } else if (cur.kind === 'sd') {
      const parts = [cur.name || 'SD log'];
      if (cur.backlogNote) parts.push(cur.backlogNote);
      if (cur.meta?.samples) parts.push(`${cur.meta.samples} pts`);
      statusText = parts.filter(Boolean).join(' · ');
    } else {
      statusText = `${cur.name || cur.kind} · ${cur.ring.n} pts`;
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
      if (cur.kind === 'meter' || cur.kind === 'sd') {
        const effPx = plotPx || this.chart._shownWidth() || 600;
        const targetTier = this._targetTierForView(cur, a, b, effPx);
        this.store.viewportLoader.cancelIfIrrelevant(cur.id, a, b, targetTier);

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
    this.menuBar?.destroy();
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
