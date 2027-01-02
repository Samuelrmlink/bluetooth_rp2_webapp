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
import { chooseViewportTier, sessionBoundsFor, sourceTiersMask } from '../log/viewport-loader.js';
import { openCaptureFile, describeCapture } from '../capture.js';
import { toast } from '../host-deps.js';
import { formatSpanLabel, nearestWindowIndex } from '../../../../../../../web/js/libs/tsgraph/src/config.js';
import { attachGraphKeyboard, standardGraphHints } from '../../../../../../../web/js/libs/tsgraph/src/keyboard.js';
import { MenuBar } from '../../../../../../../web/js/controls/menubar.js';
import { askConfirm } from '../../../../../../../web/js/controls/confirm.js';
import {
  buildDataMenuSpec,
  buildLoggingMenuSpec,
  buildMetersSubmenuItems,
  buildRatesSubmenuItems,
  populateSharedMeterStates,
  handleSharedMeterAction,
} from './meter-menus.js';

export { formatSpanLabel, nearestWindowIndex };

const TIER_LABELS = Object.freeze({
  raw:    'Raw',
  t100ms: '100ms (10 Hz)',
  t1s:    '1s (1 Hz)',
  t10s:   '10s',
  t1m:    '1m',
});

const LAYOUT_PREF_KEY = 'usb-meter.graph.layout';
const GRAPH_PREF_KEY = 'btgw.usbMeter.graphPrefs';

function loadGraphPrefs() {
  const defLayout = { combineVI: true, separateYAxes: false, powerOwnPlot: false, energyOwnPlot: false };
  const def = {
    layout: { ...defLayout },
    powerEnabled: false,
    energyEnabled: false,
    pdVisible: false,
    windowSeconds: WINDOW_OPTIONS[3] || 10,
    channels: {},
    limits: {},
  };
  try {
    if (typeof localStorage === 'undefined') return def;
    const raw = JSON.parse(localStorage.getItem(GRAPH_PREF_KEY) || 'null');
    if (raw && typeof raw === 'object') {
      const l = raw.layout && typeof raw.layout === 'object' ? raw.layout : raw;
      const channels = {};
      if (raw.channels && typeof raw.channels === 'object') {
        for (const [k, v] of Object.entries(raw.channels)) {
          if (typeof v === 'boolean') channels[k] = v;
        }
      }
      const limits = {};
      if (raw.limits && typeof raw.limits === 'object') {
        for (const [k, v] of Object.entries(raw.limits)) {
          if (!v || typeof v !== 'object' || v.mode === 'auto') continue;
          const min = v.min != null && Number.isFinite(Number(v.min)) ? Number(v.min) : null;
          const max = v.max != null && Number.isFinite(Number(v.max)) ? Number(v.max) : null;
          if (min === null && max === null) continue;
          if (min !== null && max !== null && max <= min) continue;
          limits[k] = { mode: v.mode === 'lock' ? 'lock' : 'manual', min, max };
        }
      }
      const winSec = Number(raw.windowSeconds);
      return {
        layout: {
          combineVI: l.combineVI !== undefined ? !!l.combineVI : true,
          separateYAxes: !!l.separateYAxes,
          powerOwnPlot: !!l.powerOwnPlot,
          energyOwnPlot: !!l.energyOwnPlot,
        },
        powerEnabled: !!raw.powerEnabled,
        energyEnabled: !!raw.energyEnabled,
        pdVisible: !!raw.pdVisible,
        windowSeconds: Number.isFinite(winSec) && winSec > 0 ? winSec : def.windowSeconds,
        channels,
        limits,
      };
    }
    // Migrate legacy layout-only preference key if present
    const legacy = JSON.parse(localStorage.getItem(LAYOUT_PREF_KEY) || 'null');
    if (legacy && typeof legacy === 'object') {
      def.layout = {
        combineVI: legacy.combineVI !== undefined ? !!legacy.combineVI : true,
        separateYAxes: !!legacy.separateYAxes,
        powerOwnPlot: !!legacy.powerOwnPlot,
        energyOwnPlot: !!legacy.energyOwnPlot,
      };
    }
    return def;
  } catch {
    return def;
  }
}

function saveGraphPrefs(prefs) {
  try {
    if (typeof localStorage === 'undefined') return;
    localStorage.setItem(GRAPH_PREF_KEY, JSON.stringify({
      layout: {
        combineVI: !!prefs.layout?.combineVI,
        separateYAxes: !!prefs.layout?.separateYAxes,
        powerOwnPlot: !!prefs.layout?.powerOwnPlot,
        energyOwnPlot: !!prefs.layout?.energyOwnPlot,
      },
      powerEnabled: !!prefs.powerEnabled,
      energyEnabled: !!prefs.energyEnabled,
      pdVisible: !!prefs.pdVisible,
      windowSeconds: Number(prefs.windowSeconds) || 10,
      channels: prefs.channels || {},
      limits: prefs.limits || {},
    }));
  } catch {}
}

export class UsbMeterGraphWindow {
  constructor(el, store) {
    this.el = el;
    this.store = store;
    this.app = store.app;
    this._visible = false;
    this._prefs = loadGraphPrefs();
    this._windowIdx = nearestWindowIndex(this._prefs.windowSeconds);
    this._syncingSlider = false;
    this._sourceId = '';
    this._sdNeedsInitialFit = '';
    this._lastStatusText = '';
    this._continueTimer = null;
    this._continueRetries = 0;
    this._viewportReqGen = 0;
    this._lastHealMs = 0;
    this._healAttempts = 0;
    this._healSig = '';
    this._layoutPref = this._prefs.layout;
    this._powerEnabled = !!this._prefs.powerEnabled;
    this._energyEnabled = !!this._prefs.energyEnabled;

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

    this._fileIn = document.createElement('input');
    this._fileIn.type = 'file';
    this._fileIn.accept = '.csv,.sqlite,.db,.sqlite3';
    this._fileIn.hidden = true;
    this.el.appendChild(this._fileIn);
    this._fileIn.addEventListener('change', () => this._onLocalFile());

    // Window slider widget (lives inside View -> Show -> Time Window submenu)
    this._slider = document.createElement('input');
    this._slider.type = 'range';
    this._slider.className = 'um-g-slider';
    this._slider.min = '0';
    this._slider.max = String(WINDOW_OPTIONS.length - 1);
    this._slider.value = String(this._windowIdx);
    this._winVal = document.createElement('span');
    this._winVal.className = 'um-g-win-val dim';
    this._winVal.textContent = formatSpanLabel(this._prefs.windowSeconds || WINDOW_OPTIONS[this._windowIdx]);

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

    // Restore persisted graph filter / channel / limit / PD marker / time window prefs
    this.chart.windowSeconds = this._prefs.windowSeconds || WINDOW_OPTIONS[this._windowIdx] || 10;
    for (const [chId, vis] of Object.entries(this._prefs.channels || {})) {
      this.chart.setChannelVisible(chId, !!vis);
    }
    if (this._energyEnabled) {
      this.chart.setChannelVisible(ENERGY_CHANNEL_ID, true);
    }
    if (this._prefs.pdVisible) {
      this.chart.setPdVisible(true);
      this.store.graphPdVisible = true;
    }
    for (const [axisKey, lim] of Object.entries(this._prefs.limits || {})) {
      this.chart.setAxisLimit(axisKey, lim);
    }

    this.chart.histProvider = (a, b, plotPx) => this.store.histChunksForSession(this.store.getSource(), a, b, plotPx);
    this.chart.bandsProvider = (a, b, plotPx) => this.store.bandsForSession(this.store.getSource(), a, b, plotPx);
    this.chart.holesProvider = () => this.store.getSource()?.ringHoles || null;
    this.chart.boundsProvider = () => sessionBoundsFor(this.store.getSource());

    this._wireControls();
    this._kbd = attachGraphKeyboard(this.chart, {
      scopeEl: this.el,
      plotEl: this._plotArea,
      anchorEl: this.menuBar?.el?.querySelector('[data-menu="view"]') || this.menuBar?.el || this._plotArea,
      popoverHost: this.app?.popover || null,
      paneId: `${WIN_IDS.GRAPH}-chpicker`,
      canFollowLive: () => this.store.getSource()?.kind === 'meter',
      onChannelsChange: ({ id, visible } = {}) => {
        if (id === 'power_calc') this._powerEnabled = !!this.chart.includeComputedPower;
        else if (id === ENERGY_CHANNEL_ID) this._energyEnabled = !!this.chart.includeComputedEnergy;
        else if (id) this._prefs.channels[id] = !!visible;
        this._savePrefs();
        this._rebuildChannelsSubmenu();
        this._rebuildLimitsControls();
        this.menuBar?.sync();
        if (visible) this._triggerViewportLoad({ immediate: false });
      },
      onLimitsReset: () => {
        this._prefs.limits = {};
        this._savePrefs();
        this._rebuildLimitsControls();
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
      if (reason === 'session-reset') {
        this._viewportReqGen++;
        this._cancelContinue();
        this._healSig = '';
        this._healAttempts = 0;
        this._continueRetries = 0;
        this.chart.reset();
        const cur = this.store.getSource();
        if (cur?.kind === 'meter') {
          this.chart.setLive(true);
          this._paintLiveBtn(true);
        }
        this.menuBar?.sync();
        return;
      }
      if (reason === 'resume' || reason === 'gap') {
        this._healSig = '';
        this._healAttempts = 0;
        this._continueRetries = 0;
        this.chart.dirty = true;
        if (this._visible) {
          this._triggerViewportLoad({ immediate: true });
        }
        return;
      }
      if (reason === 'logs') {
        this._rebuildSdOpenSubmenu();
        this.menuBar?.sync();
        return;
      }
      if (reason === 'sd-bounds' || reason === 'backlog') {
        const cur = this.store.getSource();
        if (cur && cur.kind === 'sd' && this._sdNeedsInitialFit === cur.id && cur.meta?.t_end_us > cur.meta?.t_start_us) {
          this._fitSdSourceRange(cur);
        }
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
    this._disposeHints = this.app?.ui?.registerHints?.(WIN_IDS.GRAPH, () => standardGraphHints({
      active: !!this._kbd?.isActive,
      hasChannels: true,
      canFollow: this.store.getSource()?.kind === 'meter',
      extra: [{ keys: 'Alt+U', label: 'menu bar' }],
    })) || null;
  }

  attachKeys(keys) {
    this._kbd?.attachKeys(keys);
  }

  openChannelPicker(anchor = null) {
    return this._kbd?.openChannelPicker(anchor || this.menuBar?.el?.querySelector('[data-menu="view"]') || this.menuBar?.el || this._plotArea) || null;
  }

  _buildMenuBar() {
    const menus = [
      {
        id: 'file',
        label: 'File',
        title: 'Open SD card captures, local files, and export logs',
        items: [
          { sub: 'sd-open', label: 'Open from SD Card', open: false, items: [] },
          { act: 'open-sd-dialog', label: 'Browse SD Captures…', short: 'SD Logs' },
          '-',
          { act: 'open-local', label: 'Open Local Capture…', icon: 'upload', short: 'Open' },
          { act: 'open-export', label: 'Export CSV…', icon: 'download', short: 'Export' },
          '-',
          { act: 'close-capture', label: 'Close Current Capture', short: 'Close' },
        ],
      },
      buildDataMenuSpec({ includeResetWh: false }),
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
          { act: `ch:${ENERGY_CHANNEL_ID}`, label: 'Total Computed Energy (Wh)', check: true, keepOpen: true, short: 'Wh' },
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
      buildLoggingMenuSpec({ includeResetWh: true }),
    ];

    const opts = {
      id: 'usb_meter.graph',
      menus,
      slots: { status: this._statusEl },
      slotMeta: [{ id: 'status', label: 'Meter status readout', face: 'Status' }],
      defaultLayout: {
        left: ['m:file', 'm:data', 'm:view', 'm:logging'],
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
    if (which === 'file') {
      this._rebuildSdOpenSubmenu();
      if (!this.store.sdLogs?.sessions?.length && this.store.ws?.connected) {
        this.store.refreshSdLogs(false);
      }
    } else if (which === 'data') {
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
    populateSharedMeterStates(s, this.store, cur);
    const isOfflineCap = !!(cur && (cur.kind === 'sd' || cur.kind === 'offline'));
    s.set('close-capture', { disabled: !isOfflineCap });
    for (const row of this.store.sdLogs?.sessions || []) {
      const id = `sd:${row.serial || ''}/${row.session_id}`;
      s.set(`sdopen:${row.serial || ''}/${row.session_id}`, { checked: cur?.id === id });
    }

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

    return s;
  }

  _savePrefs() {
    this._prefs.layout = this._layoutPref;
    this._prefs.powerEnabled = !!this._powerEnabled;
    this._prefs.energyEnabled = !!this._energyEnabled;
    this._prefs.pdVisible = !!this.chart?.pdVisible;
    saveGraphPrefs(this._prefs);
  }

  _persistAxisLimit(key, spec) {
    if (!this._prefs.limits) this._prefs.limits = {};
    if (!spec || spec.mode === 'auto') {
      delete this._prefs.limits[key];
      const suffix = key.includes(':') ? key.split(':').pop() : key;
      for (const k of Object.keys(this._prefs.limits)) {
        if (k === suffix || k.endsWith(`:${suffix}`)) delete this._prefs.limits[k];
      }
    } else {
      this._prefs.limits[key] = {
        mode: spec.mode === 'lock' ? 'lock' : 'manual',
        min: spec.min ?? null,
        max: spec.max ?? null,
      };
    }
    this._savePrefs();
  }

  _applyLayoutChange(patch) {
    Object.assign(this._layoutPref, patch);
    this._savePrefs();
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

    if (act === 'open-sd-dialog') {
      this.store.openLogDialog(src, { focus: 'sessions' });
      return;
    }
    if (act === 'open-local') {
      this._fileIn?.click?.();
      return;
    }
    if (act === 'sd-refresh') {
      this.store.refreshSdLogs(true);
      return;
    }
    if (act.startsWith('sdopen:')) {
      const key = act.slice(7);
      const entry = (this.store.sdLogs?.sessions || []).find((r) => `${r.serial || ''}/${r.session_id}` === key);
      if (entry) {
        try {
          await this.store.openSdSession(entry);
          this._syncSource();
        } catch (err) {
          toast(`Open SD log failed: ${err?.message || err}`);
        }
      }
      return;
    }
    if (act === 'close-capture') {
      if (src && (src.kind === 'sd' || src.kind === 'offline')) {
        this.store.removeOfflineSession(src.id);
        this._syncSource();
      }
      return;
    }

    const handled = await handleSharedMeterAction(act, {
      store: this.store,
      app: this.app,
      cur: src,
      confirm: (opts) => this._confirm(opts),
      onSourceSelected: () => this._syncSource(),
      onSynced: () => {
        this._rebuildRatesSubmenu();
        this.menuBar?.sync();
      },
    });
    if (handled) return;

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
        this._savePrefs();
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
        this._savePrefs();
        this.chart.setChannelVisible(ENERGY_CHANNEL_ID, this._energyEnabled);
        this._rebuildLimitsControls();
        if (this._energyEnabled) this._triggerViewportLoad({ immediate: false });
        this.menuBar?.sync();
        return;
      }
      const next = !this.chart.isChannelVisible(id);
      this.chart.setChannelVisible(id, next);
      this._prefs.channels[id] = next;
      this._savePrefs();
      this._rebuildLimitsControls();
      if (next) this._triggerViewportLoad({ immediate: false });
      this.menuBar?.sync();
      return;
    }
    if (act === 'show-pd') {
      const next = !this.chart.pdVisible;
      this.chart.setPdVisible(next);
      this.store.graphPdVisible = next;
      this._savePrefs();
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
        this._prefs.windowSeconds = secs;
        this._savePrefs();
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
      this._prefs.windowSeconds = secs;
      this._savePrefs();
      this._winVal.textContent = formatSpanLabel(secs);
      this.chart.setWindowSeconds(secs);
      this.menuBar?.sync();
    });
    this._slider.addEventListener('change', () => {
      if (this._syncingSlider) return;
      this._triggerViewportLoad({ immediate: true });
    });
  }

  _rebuildSdOpenSubmenu() {
    const rows = this.store.sdLogs?.sessions || [];
    const cur = this.store.getSource();
    const items = [];
    if (this.store.sdLogs?.scanning && !rows.length) {
      items.push({ act: 'sd-scanning', label: 'Scanning SD card…', disabled: true });
    } else if (!rows.length) {
      items.push({ act: 'sd-none', label: 'No SD captures found', disabled: true });
    } else {
      const maxMenu = 20;
      for (const r of rows.slice(0, maxMenu)) {
        const key = `${r.serial || ''}/${r.session_id}`;
        const id = `sd:${key}`;
        const mb = (Number(r.mlog_bytes) || 0) / 1048576;
        const sizeStr = mb >= 1 ? `${mb.toFixed(1)} MB` : `${Math.max(1, Math.round((Number(r.mlog_bytes) || 0) / 1024))} KB`;
        const tag = r.active ? '● ' : '';
        const who = r.model || r.serial || 'Meter';
        items.push({
          act: `sdopen:${key}`,
          label: `${tag}${who} · ${r.session_id} (${sizeStr})`,
          radio: 'sd-capture',
          checked: cur?.id === id,
        });
      }
      if (rows.length > maxMenu) {
        items.push({ act: 'open-sd-dialog', label: `All ${rows.length} SD Captures…` });
      }
    }
    items.push('-');
    items.push({ act: 'sd-refresh', label: this.store.sdLogs?.scanning ? 'Scanning SD card…' : 'Refresh SD List', disabled: !!this.store.sdLogs?.scanning, keepOpen: true });
    this.menuBar?.setSubmenuItems('file', 'sd-open', items);
  }

  async _onLocalFile() {
    const file = this._fileIn?.files?.[0];
    if (this._fileIn) this._fileIn.value = '';
    if (!file) return;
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
      toast(`Opened ${describeCapture(cap, file.name)}`);
      this._syncSource();
    } catch (err) {
      toast(`Open failed: ${err?.message || err}`);
    }
  }

  _fitSdSourceRange(cur) {
    if (!cur || cur.kind !== 'sd') return;
    const tStart = Number(cur.meta?.t_start_us || cur.captureT0Us || 0);
    const tEnd = Number(cur.meta?.t_end_us || 0);
    if (!(tEnd > tStart)) return;
    this._sdNeedsInitialFit = '';
    const t0 = cur.captureT0Us || tStart;
    this.chart.setCaptureT0Us(t0);
    const spanS = Math.max(0.05, (tEnd - tStart) * 1e-6);
    this.chart.showWholeRange(spanS);
    this._paintLiveBtn(this.chart.live);
    this.menuBar?.sync();
    this.chart.dirty = true;
  }

  _rebuildMetersSubmenu() {
    this.menuBar?.setSubmenuItems('data', 'meters', buildMetersSubmenuItems(this.store, this.store.getSource()));
  }

  _rebuildRatesSubmenu() {
    this.menuBar?.setSubmenuItems('data', 'rates', buildRatesSubmenuItems(this.store.getSource()));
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
    const cur = this.store.getSource();
    if (!cur || cur.kind === 'meter') {
      if (Number.isFinite(spanSeconds) && spanSeconds > 0 && Math.abs(spanSeconds - (this._prefs.windowSeconds || 0)) > 0.05) {
        this._prefs.windowSeconds = Number(spanSeconds.toFixed(3));
        this._savePrefs();
      }
    }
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
    this.app.popover.open(anchor, this._limitsEl, `${WIN_IDS.GRAPH}-limits`, { title: 'Y-Axis Limits' });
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
        minIn.placeholder = 'Min (Auto)';
        minIn.className = 'um-lim-in um-lim-min';
        minIn.ariaLabel = `${title} min`;
        if (lim.mode !== 'auto' && lim.min !== null && Number.isFinite(lim.min)) {
          minIn.value = String(Number(lim.min.toFixed(4)));
        }

        const maxIn = document.createElement('input');
        maxIn.type = 'number';
        maxIn.step = 'any';
        maxIn.placeholder = 'Max (Auto)';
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
            this._persistAxisLimit(key, { mode: 'auto' });
          } else {
            const spec = { mode: 'manual', min: minVal, max: maxVal };
            this.chart.setAxisLimit(key, spec);
            this._persistAxisLimit(key, spec);
          }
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
          const spec = { mode: 'manual', min: rMin, max: rMax };
          this.chart.setAxisLimit(key, spec);
          this._persistAxisLimit(key, spec);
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
          this._persistAxisLimit(key, { mode: 'auto' });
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
      this._prefs.limits = {};
      this._savePrefs();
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
          this._sdNeedsInitialFit = '';
          this.chart.setCaptureT0Us(cur.captureT0Us || cur.desc?.logTStartUs || 0);
          this.chart.setLive(true);
          this._liveBtn.disabled = false;
          this._liveBtn.hidden = false;
        } else if (cur.kind === 'sd') {
          this._liveBtn.disabled = true;
          this._liveBtn.hidden = true;
          const tStart = Number(cur.meta?.t_start_us || cur.captureT0Us || 0);
          const tEnd = Number(cur.meta?.t_end_us || 0);
          if (tEnd > tStart) {
            this._fitSdSourceRange(cur);
          } else {
            this._sdNeedsInitialFit = cur.id;
            this.chart.setCaptureT0Us(tStart);
            this.chart.live = false;
            this.chart.dirty = true;
          }
        } else {
          this._sdNeedsInitialFit = '';
          this.chart.setCaptureT0Us(cur.captureT0Us || (cur.ring.n > 0 ? cur.ring.timeAt(0) : 0));
          const spanS = cur.ring.n > 1 ? (cur.ring.timeAt(cur.ring.n - 1) - cur.ring.timeAt(0)) * 1e-6 : 1;
          this.chart.showWholeRange(spanS);
          this._liveBtn.disabled = true;
          this._liveBtn.hidden = true;
        }
        this._paintLiveBtn(this.chart.live);
      } else if (cur.kind === 'sd' && this._sdNeedsInitialFit === cur.id && cur.meta?.t_end_us > cur.meta?.t_start_us) {
        this._fitSdSourceRange(cur);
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

    this._rebuildSdOpenSubmenu();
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
      } else if (cur.kind === 'sd') {
        const pol = this.store.transportPolicyForSource(cur);
        this.store.querySdPdBacklog(cur, view.fromUs, view.toUs, {
          maxPages: pol.maxPages,
          supersedeKey: `viewport-pd:${cur.id}`,
          priority: 1,
        });
      }
    }
  }

  _triggerViewportLoad({ immediate = false } = {}) {
    const cur = this.store.getSource();
    if (!cur || (cur.kind !== 'meter' && cur.kind !== 'sd')) return;
    if (cur.kind === 'sd' && !(cur.meta?.t_end_us > cur.meta?.t_start_us)) {
      if (!this.store.viewportLoader.getActiveFetch(cur.id)) {
        this._requestViewportWithContinue(cur, 0, 0, this.chart._shownWidth() || 600, {
          chMask: this.chart.visibleChannelMask(),
          immediate: true,
          maxPages: 1,
        });
      }
      return;
    }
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

    if (this.chart.dirty) {
      this.chart.dirty = false;
      const anchorEnergyNwh = cur.kind === 'meter' ? (Number(cur.desc?.energyNwh) || 0) : 0;
      this.chart.update(cur.ring, cur.captureT0Us, cur.pdRing, cur.usbRing, { anchorEnergyNwh });
    }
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
            const cooldown = Math.min(6400, 800 * Math.pow(2, Math.min(3, this._healAttempts)));
            if (this._healAttempts < 10 && (now - this._lastHealMs) >= cooldown) {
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
    this._kbd?.dispose?.();
    this._disposeHints?.();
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
