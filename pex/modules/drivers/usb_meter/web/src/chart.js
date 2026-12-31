// Thin USB meter compatibility wrapper over tsgraph's LockStepChartGroup.
// Keeps 100% API and property parity for graph-win.js and all existing unit tests
// while delegating uPlot, splitters, envelopes, bands, offscreen badges, tooltips,
// and mobile gestures to the shared lazy-loaded tsgraph library.

import { METER_AXIS } from './protocol.js';
import {
  LockStepChartGroup,
  WINDOW_OPTIONS,
  WINDOW_LABELS,
  MIN_SPAN_SECONDS,
  MAX_SPAN_SECONDS,
  withGaps,
  fmtClock,
  computePinchRange,
  resolveAxisYRange,
  detectOffscreenClipping,
} from '../../../../../../web/js/libs/tsgraph/src/chart.js';
import { BackendLodDataSource } from '../../../../../../web/js/libs/tsgraph/src/datasource.js';
import { CH_IDX_POWER, CH_IDX_ENERGY, integrateEnergyWh } from '../../../../../../web/js/libs/tsgraph/src/log/view.js';
import {
  ENERGY_CHANNEL_ID,
  ENERGY_CHANNEL_SPEC,
  buildAxisGroups,
  formatChannelTooltipValue,
  buildUsbMeterGraphConfig,
} from './graph-adapter.js';

export {
  WINDOW_OPTIONS,
  WINDOW_LABELS,
  MIN_SPAN_SECONDS,
  MAX_SPAN_SECONDS,
  CH_IDX_POWER,
  CH_IDX_ENERGY,
  ENERGY_CHANNEL_ID,
  ENERGY_CHANNEL_SPEC,
  integrateEnergyWh,
  withGaps,
  fmtClock,
  computePinchRange,
  resolveAxisYRange,
  detectOffscreenClipping,
  buildAxisGroups,
  formatChannelTooltipValue,
};

export class AdaptiveChartGroup {
  constructor(plotAreaEl, {
    inspectBarEl = null,
    onEventPick = null,
    onLiveChange = null,
    onViewChange = null,
    onWindowChange = null,
  } = {}) {
    this._plotArea = plotAreaEl;
    this.onEventPick = onEventPick;
    this.onLiveChange = onLiveChange;
    this.onViewChange = onViewChange;
    this.onWindowChange = onWindowChange;

    this.includeComputedPower = false;
    this.includeComputedEnergy = false;
    this.pdVisible = false;
    this.selectedPd = -1;
    this.selectedUsb = -1;

    this.histProvider = null;
    this.bandsProvider = null;
    this.holesProvider = null;

    this._channels = [];
    this._groups = [];
    this._ring = null;
    this._pdRing = null;
    this._usbRing = null;
    this._histChunks = [];
    this._captureT0Us = 0;
    this._anchorEnergyNwh = 0;

    this._ds = new BackendLodDataSource({
      getLiveRing: () => this._ring,
      getT0Us: () => this._captureT0Us,
      getBounds: () => {
        const ring = this._ring;
        if (ring && ring.n > 0) {
          return { startUs: this._captureT0Us || ring.timeAt(0), endUs: ring.timeAt(ring.n - 1) };
        }
        return { startUs: this._captureT0Us, endUs: this._captureT0Us };
      },
      getMarkers: (id) => (id === 'pd' ? this._pdRing : (id === 'usb' ? this._usbRing : null)),
      getChunks: (a, b, plotPx) => {
        const res = this.histProvider ? this.histProvider(a, b, plotPx) : [];
        const chunks = Array.isArray(res) ? res : (res?.chunks || []);
        const fallbackChunks = Array.isArray(res) ? [] : (res?.fallbackChunks || []);
        const liveIsThrottled = Array.isArray(res) ? false : !!res?.liveIsThrottled;
        this._histChunks = fallbackChunks.length ? [...chunks, ...fallbackChunks] : chunks;
        return { chunks, fallbackChunks, liveIsThrottled };
      },
      getCoverageBands: (a, b, plotPx) => (this.bandsProvider ? this.bandsProvider(a, b, plotPx) : []),
      getHoles: () => (this.holesProvider ? this.holesProvider() : null),
      getAnchors: () => ({ energyNwh: this._anchorEnergyNwh }),
    });

    this._core = new LockStepChartGroup(plotAreaEl, {
      dataSource: this._ds,
      inspectBarEl,
      onMarkerPick: (pick) => {
        if (!pick) return;
        this.onEventPick?.({ isUsb: pick.markerId === 'usb', idx: pick.idx });
      },
      onLiveChange: (live) => this.onLiveChange?.(live),
      onWindowChange: (span) => this.onWindowChange?.(span),
      onViewChange: (view) => this.onViewChange?.(view),
    });
  }

  get dirty() { return this._core.dirty; }
  set dirty(v) { this._core.dirty = !!v; }

  get live() { return this._core.live; }
  set live(v) { this._core.live = !!v; }

  get windowSeconds() { return this._core.windowSeconds; }
  set windowSeconds(v) { this._core.windowSeconds = v; }

  get xMin() { return this._core.xMin; }
  get xMax() { return this._core.xMax; }

  get _xMin() { return this._core._xMin; }
  set _xMin(v) { this._core._xMin = v; }

  get _xMax() { return this._core._xMax; }
  set _xMax(v) { this._core._xMax = v; }

  get _bands() { return this._core._bands; }
  set _bands(v) { this._core._bands = v; }

  get _lastSeries() { return this._core._lastSeries; }

  get lastView() { return this._core.lastView; }
  set lastView(v) { this._core.lastView = v; }

  get channels() { return this._channels; }

  get subplots() {
    // Decorate each core subplot lazily with `.group` and `.yRange` aliases expected by callers/tests.
    for (const sub of this._core.subplots) {
      if (!sub.group) sub.group = sub.plot.meta;
      if (!Object.getOwnPropertyDescriptor(sub, 'yRange')) {
        Object.defineProperty(sub, 'yRange', {
          configurable: true,
          get: () => sub.axes[0]?.yRange || [0, 1],
          set: (val) => { if (sub.axes[0]) sub.axes[0].yRange = val; },
        });
      }
    }
    return this._core.subplots;
  }

  supportsComputedPower() {
    let hasVolt = false;
    let hasCurr = false;
    let hasPower = false;
    for (const ch of this._channels) {
      if (ch.axis === METER_AXIS.VOLT) hasVolt = true;
      if (ch.axis === METER_AXIS.CURR) hasCurr = true;
      if (ch.axis === METER_AXIS.POWER) hasPower = true;
    }
    return hasVolt && hasCurr && !hasPower;
  }

  supportsComputedEnergy() {
    let hasVolt = false;
    let hasCurr = false;
    let hasEnergy = false;
    for (const ch of this._channels) {
      if (ch.axis === METER_AXIS.VOLT) hasVolt = true;
      if (ch.axis === METER_AXIS.CURR) hasCurr = true;
      if (ch.axis === METER_AXIS.ENERGY) hasEnergy = true;
    }
    return hasVolt && hasCurr && !hasEnergy;
  }

  isChannelVisible(id) {
    if (id === ENERGY_CHANNEL_ID && !this._core._visibleBySeries.has(id)) return false;
    if (id === 'power_calc' && !this._core._visibleBySeries.has(id)) return !!this.includeComputedPower;
    return this._core.isSeriesVisible(id);
  }

  listChannels() {
    const out = [];
    const seen = new Set();
    for (const sub of this.subplots) {
      for (const ch of sub.group?.channels || []) {
        seen.add(ch.id);
        out.push({
          id: ch.id,
          label: ch.label,
          chipLabel: ch.chipLabel || ch.label,
          color: ch.color,
          unit: ch.unit || '',
          plotId: sub.plot.id,
          axisId: sub.plot.id,
          visible: this.isChannelVisible(ch.id),
        });
      }
    }
    if (!seen.has('power_calc') && this.supportsComputedPower()) {
      out.push({
        id: 'power_calc',
        label: 'Power',
        chipLabel: 'Power (W)',
        color: '#3f95e0',
        unit: 'W',
        plotId: 'power',
        axisId: 'power',
        visible: this.isChannelVisible('power_calc'),
      });
    }
    if (!seen.has(ENERGY_CHANNEL_ID) && this.supportsComputedEnergy()) {
      out.push({
        id: ENERGY_CHANNEL_ID,
        label: ENERGY_CHANNEL_SPEC.label,
        chipLabel: ENERGY_CHANNEL_SPEC.chipLabel,
        color: ENERGY_CHANNEL_SPEC.color,
        unit: ENERGY_CHANNEL_SPEC.unit,
        plotId: 'energy',
        axisId: 'energy',
        visible: this.isChannelVisible(ENERGY_CHANNEL_ID),
      });
    }
    return out.map((ch, idx) => ({
      ...ch,
      index: idx + 1,
      shortcut: idx < 9 ? String(idx + 1) : '',
    }));
  }

  getAxisLimit(axisKey) { return this._core.getAxisLimit(axisKey); }
  setAxisLimit(axisKey, spec) { return this._core.setAxisLimit(axisKey, spec); }
  resetAllAxisLimits() { this._core.resetAllAxisLimits(); }
  hasCustomLimits() { return this._core.hasCustomLimits(); }
  isAxisLocked(axisKey) { return this._core.isAxisLocked(axisKey); }
  setAxisLock(axisKey, locked) { this._core.setAxisLock(axisKey, locked); }

  setSchema(channels, {
    includeComputedPower = this.includeComputedPower,
    includeComputedEnergy = this.includeComputedEnergy,
    force = false,
  } = {}) {
    this.includeComputedPower = !!includeComputedPower;
    this.includeComputedEnergy = !!includeComputedEnergy;
    this._channels = Array.isArray(channels) ? channels : [];
    const { groups, config } = buildUsbMeterGraphConfig(this._channels, {
      includeComputedPower: this.includeComputedPower,
      includeComputedEnergy: this.includeComputedEnergy,
      pdVisible: this.pdVisible,
      getEnergyInfo: () => ({ ring: this._ring, chunks: this._histChunks }),
    });
    this._groups = groups;
    return this._core.setConfig(config, { force });
  }

  setChannelVisible(id, visible) {
    const on = !!visible;
    this._core._visibleBySeries.set(id, on);
    if (id === 'power_calc' && this.supportsComputedPower() && on !== this.includeComputedPower) {
      this.setSchema(this._channels, {
        includeComputedPower: on,
        includeComputedEnergy: this.includeComputedEnergy,
        force: true,
      });
      return on;
    }
    if (id === ENERGY_CHANNEL_ID && this.supportsComputedEnergy() && on !== this.includeComputedEnergy) {
      this.setSchema(this._channels, {
        includeComputedPower: this.includeComputedPower,
        includeComputedEnergy: on,
        force: true,
      });
      return on;
    }
    this._core.setSeriesVisible(id, on);
    return this.isChannelVisible(id);
  }

  toggleChannel(id) {
    const ch = this.listChannels().find((c) => c.id === id);
    if (!ch) return null;
    return this.setChannelVisible(id, !ch.visible);
  }

  setPdVisible(visible) {
    this.pdVisible = !!visible;
    this._core.setMarkerVisible('pd', this.pdVisible);
  }

  setSelection(selectedPd, selectedUsb) {
    this.selectedPd = selectedPd;
    this.selectedUsb = selectedUsb;
    this._core.setMarkerSelection('pd', selectedPd);
    this._core.setMarkerSelection('usb', selectedUsb);
  }

  visibleChannelMask() {
    let mask = 0;
    let needVI = false;
    for (const sub of this.subplots) {
      for (const ch of sub.group.channels) {
        if (!this.isChannelVisible(ch.id)) continue;
        if (ch.chIdx >= 0 && ch.chIdx < 8) mask |= (1 << ch.chIdx);
        else if (ch.chIdx === CH_IDX_POWER || ch.chIdx === CH_IDX_ENERGY) needVI = true;
      }
    }
    if (needVI) mask |= 0x03;
    return mask;
  }

  setWindowSeconds(s) { this._core.setWindowSeconds(s); }
  setLiveLock(live) { this._core.setLiveLock(live); }
  getLiveEdgeX() { return this._core.getLiveEdgeX(); }
  zoomIn(factor) { this._core.zoomIn(factor); }
  zoomOut(factor) { this._core.zoomOut(factor); }
  panFraction(fraction, opts) { return this._core.panFraction(fraction, opts); }
  followLive() { return this._core.followLive(); }
  resetYAxes() { return this._core.resetYAxes(); }
  setLive(live) {
    const prev = this._core.live;
    this._core.live = !!live;
    this._core.dirty = true;
    if (!live && prev && this._core.subplots.length) {
      const s = this._core.subplots[0].chart.scales.x;
      if (Number.isFinite(s.min) && Number.isFinite(s.max)) {
        this._core._xMin = s.min;
        this._core._xMax = s.max;
      }
    }
    if (!this._core.live) this._core._notifyViewChange();
  }
  showWholeRange(spanSeconds) { this._core.showWholeRange(spanSeconds); }
  resize() { this._core.resize(); }
  _shownWidth() { return this._core._shownWidth(); }
  _zoomAround(anchor, factor) { this._core._zoomAround(anchor, factor); }
  _applyPinch(prevMidFrac, curMidFrac, prevDist, curDist) { this._core._applyPinch(prevMidFrac, curMidFrac, prevDist, curDist); }
  _panBy(deltaSeconds) { this._core._panBy(deltaSeconds); }
  _drawEnvelopes(u, sub) { this._core._drawEnvelopes(u, sub); }

  update(ring, captureT0Us, pdRing, usbRing, opts = null) {
    this._ring = ring;
    this._pdRing = pdRing;
    this._usbRing = usbRing;
    this._captureT0Us = captureT0Us;
    this._anchorEnergyNwh = opts?.anchorEnergyNwh || 0;
    if ((!ring || ring.n === 0) && !this.histProvider) return;
    this._core.update({ anchorEnergyNwh: this._anchorEnergyNwh, force: true });
  }

  destroy() {
    this._core.destroy();
  }
}
