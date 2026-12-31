// LockStepChartGroup: generic N-plot lock-step uPlot 1.6.32 chart engine.
//
// Features:
// - Arbitrary stacked plots synchronized on a shared X-axis (zoom, pan, crosshair)
// - Multiple left/right Y-axes per plot with independent auto/lock/manual limits
//   and off-screen clipping bars + badges
// - Touch-friendly draggable dividers with double-tap/double-click reset & persistence
// - Live-lock vs free navigation (wheel zoom, 2-finger pinch zoom, drag pan)
// - Mobile gesture disambiguation (horizontal pan vs vertical scroll vs 2-finger pinch),
//   tap/long-press pinned inspection header strip, and mobile 30 fps live cap
// - Generic event markers, min/max envelopes, and loading/refining/no-data coverage bands.

import uPlot from './vendor/uplot.js';
import { buildSeries } from './log/view.js';
import { isCoarsePointerDevice } from './log/histstore.js';
import { makeSplitter, clamp } from './splitter.js';
import {
  MIN_SPAN_SECONDS,
  MAX_SPAN_SECONDS,
  WINDOW_OPTIONS,
  WINDOW_LABELS,
  normalizeConfig,
  addPlotToConfig,
  removePlotFromConfig,
  addSeriesToConfig,
  removeSeriesFromConfig,
} from './config.js';

export { WINDOW_OPTIONS, WINDOW_LABELS, MIN_SPAN_SECONDS, MAX_SPAN_SECONDS };

const AXIS_STROKE = '#b8bcc4';
const GRID_STROKE = 'rgba(255,255,255,0.09)';
const TICK_STROKE = 'rgba(255,255,255,0.18)';
const TITLE_HEIGHT = 27;
const DRAG_PX_THRESHOLD = 5;
const ZOOM_FACTOR = 1.15;
const MIN_PINCH_DIST_PX = 8;
const MOBILE_LIVE_FRAME_MS = 33; // ~30 fps cap on coarse-pointer mobile

// uPlot breaks a line only at `null`; convert NaN markers in typed arrays to null
// only when a gap is actually present.
export function withGaps(ys) {
  let i = 0;
  while (i < ys.length && !Number.isNaN(ys[i])) i++;
  if (i === ys.length) return ys;
  const out = Array.from(ys);
  for (; i < out.length; i++) if (Number.isNaN(out[i])) out[i] = null;
  return out;
}

export function fmtClock(sec) {
  if (!Number.isFinite(sec)) return '--';
  const neg = sec < 0;
  let ms = Math.round(Math.abs(sec) * 1000);
  const h = Math.floor(ms / 3600000);
  ms -= h * 3600000;
  const m = Math.floor(ms / 60000);
  ms -= m * 60000;
  const s = Math.floor(ms / 1000);
  ms -= s * 1000;
  const p2 = (v) => String(v).padStart(2, '0');
  return `${neg ? '−' : ''}${h}:${p2(m)}:${p2(s)}.${String(ms).padStart(3, '0')}`;
}

export function fmtWallClock(epochUs) {
  if (!Number.isFinite(epochUs)) return '--';
  const d = new Date(epochUs / 1000);
  if (Number.isNaN(d.getTime())) return '--';
  const p2 = (v) => String(v).padStart(2, '0');
  const p3 = (v) => String(v).padStart(3, '0');
  return `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}.${p3(d.getMilliseconds())}`;
}

export function formatSeriesValue(series, val, minVal = NaN, maxVal = NaN) {
  if (typeof series?.formatTooltip === 'function') {
    return series.formatTooltip(val, minVal, maxVal, series);
  }
  if (!Number.isFinite(val)) return '--';
  const dec = Number.isInteger(series?.decimals) ? series.decimals : 3;
  let txt = series?.unit ? `${val.toFixed(dec)} ${series.unit}` : val.toFixed(dec);
  if (Number.isFinite(minVal) && Number.isFinite(maxVal) && Math.abs(maxVal - minVal) > 1e-6) {
    const rDec = dec > 3 ? 3 : dec;
    txt += ` (${minVal.toFixed(rDec)}–${maxVal.toFixed(rDec)})`;
  }
  return txt;
}

// Pure mobile gesture disambiguator: distinguishes 2-finger pinch vs horizontal
// timeline pan vs vertical scroll (when stacked plots overflow on small screens).
export function classifyTouchGesture(dx, dy, pointerCount = 1, { thresholdPx = 6, canScrollY = false } = {}) {
  if (pointerCount >= 2) return 'pinch';
  const adx = Math.abs(dx);
  const ady = Math.abs(dy);
  if (Math.hypot(adx, ady) < thresholdPx) return 'undecided';
  if (canScrollY && ady > adx * 1.25) return 'scroll';
  return 'pan';
}

export function computePinchRange({
  xMin,
  xMax,
  live = false,
  prevMidFrac = 0.5,
  curMidFrac = 0.5,
  prevDist = 0,
  curDist = 0,
  minSpan = MIN_SPAN_SECONDS,
  maxSpan = MAX_SPAN_SECONDS,
}) {
  if (!(prevDist >= MIN_PINCH_DIST_PX && curDist >= MIN_PINCH_DIST_PX)) return null;
  const curSpan = Math.max(minSpan, Number(xMax) - Number(xMin));
  const factor = prevDist / curDist;
  const newSpan = clamp(curSpan * factor, minSpan, maxSpan);
  if (live) {
    return {
      xMin: xMax - newSpan,
      xMax,
      spanSeconds: newSpan,
      live: true,
    };
  }
  const anchorVal = xMin + prevMidFrac * curSpan;
  const newXMin = anchorVal - curMidFrac * newSpan;
  return {
    xMin: newXMin,
    xMax: newXMin + newSpan,
    spanSeconds: newSpan,
    live: false,
  };
}

function axisPad(lo, hi, padFrac = 0.08) {
  if (!Number.isFinite(lo) || !Number.isFinite(hi)) return [0, 1];
  if (lo === hi) {
    const pad = Math.abs(lo) * 0.05 || 0.1;
    return [lo - pad, hi + pad];
  }
  const pad = (hi - lo) * padFrac;
  return [lo - pad, hi + pad];
}

export function resolveAxisYRange(limit, dataLo, dataHi, currentRange = [0, 1], autoPad = 0.08) {
  const autoRange = (Number.isFinite(dataLo) && Number.isFinite(dataHi))
    ? axisPad(dataLo, dataHi, autoPad)
    : (Array.isArray(currentRange) && currentRange.length === 2 ? [currentRange[0], currentRange[1]] : [0, 1]);
  if (!limit || limit.mode === 'auto') return autoRange;
  if (limit.mode === 'lock') {
    if (Number.isFinite(limit.min) && Number.isFinite(limit.max) && limit.max > limit.min) {
      return [limit.min, limit.max];
    }
    return Array.isArray(currentRange) && currentRange.length === 2 ? [currentRange[0], currentRange[1]] : autoRange;
  }
  const hasMin = limit.min !== null && limit.min !== undefined && Number.isFinite(limit.min);
  const hasMax = limit.max !== null && limit.max !== undefined && Number.isFinite(limit.max);
  if (hasMin && hasMax && limit.max > limit.min) {
    return [limit.min, limit.max];
  }
  if (hasMin) {
    let hi = autoRange[1];
    if (!Number.isFinite(hi) || hi <= limit.min) {
      hi = limit.min + (Math.abs(limit.min) * 0.1 || 1);
    }
    return [limit.min, hi];
  }
  if (hasMax) {
    let lo = autoRange[0];
    if (!Number.isFinite(lo) || lo >= limit.max) {
      lo = limit.max - (Math.abs(limit.max) * 0.1 || 1);
    }
    return [lo, limit.max];
  }
  return autoRange;
}

export function detectOffscreenClipping(xs, ys, yMin, yMax, { envMin = null, envMax = null } = {}) {
  if (!xs || !ys || !xs.length || !Number.isFinite(yMin) || !Number.isFinite(yMax)) {
    return { over: null, under: null };
  }
  const n = Math.min(xs.length, ys.length);
  let overPeak = -Infinity;
  let overPeakX = 0;
  let overCount = 0;
  const overSpans = [];
  let inOver = false;

  let underTrough = Infinity;
  let underTroughX = 0;
  let underCount = 0;
  const underSpans = [];
  let inUnder = false;

  for (let i = 0; i < n; i++) {
    const v = ys[i];
    const x = xs[i];
    if (v === null || v === undefined || !Number.isFinite(v) || !Number.isFinite(x)) {
      inOver = false;
      inUnder = false;
      continue;
    }
    const hiV = (envMax && Number.isFinite(envMax[i])) ? Math.max(v, envMax[i]) : v;
    const loV = (envMin && Number.isFinite(envMin[i])) ? Math.min(v, envMin[i]) : v;
    if (hiV > yMax) {
      overCount++;
      if (hiV > overPeak) {
        overPeak = hiV;
        overPeakX = x;
      }
      if (!inOver) {
        overSpans.push([x, x]);
        inOver = true;
      } else {
        overSpans[overSpans.length - 1][1] = x;
      }
    } else {
      inOver = false;
    }
    if (loV < yMin) {
      underCount++;
      if (loV < underTrough) {
        underTrough = loV;
        underTroughX = x;
      }
      if (!inUnder) {
        underSpans.push([x, x]);
        inUnder = true;
      } else {
        underSpans[underSpans.length - 1][1] = x;
      }
    } else {
      inUnder = false;
    }
  }

  return {
    over: overCount > 0 ? { peak: overPeak, peakX: overPeakX, spans: overSpans } : null,
    under: underCount > 0 ? { trough: underTrough, troughX: underTroughX, spans: underSpans } : null,
  };
}

export function persistPlotRatios(persistKey, ratios, storage = (typeof localStorage !== 'undefined' ? localStorage : null)) {
  if (!persistKey || !storage || !ratios || typeof ratios !== 'object') return false;
  try {
    storage.setItem(`tsgraph.ratios.${persistKey}`, JSON.stringify(ratios));
    return true;
  } catch {
    return false;
  }
}

export function loadPlotRatios(persistKey, storage = (typeof localStorage !== 'undefined' ? localStorage : null)) {
  if (!persistKey || !storage) return null;
  try {
    const raw = storage.getItem(`tsgraph.ratios.${persistKey}`);
    if (!raw) return null;
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === 'object' ? parsed : null;
  } catch {
    return null;
  }
}

function axisStyle(extra) {
  return {
    stroke: AXIS_STROKE,
    grid: { stroke: GRID_STROKE, width: 1 },
    ticks: { stroke: TICK_STROKE, width: 1 },
    ...extra,
  };
}

function axisLimitKey(plotId, axisId, multiAxis) {
  return multiAxis ? `${plotId}:${axisId}` : plotId;
}

function scaleKeyForAxis(axis, idx) {
  return idx === 0 ? 'y' : `y_${axis.id}`;
}

function pickThreshold(spanSeconds) {
  return Math.max(spanSeconds * 0.02, 0.02);
}

export class LockStepChartGroup {
  constructor(plotAreaEl, {
    config = null,
    dataSource = null,
    inspectBarEl = null,
    onMarkerPick = null,
    onLiveChange = null,
    onViewChange = null,
    onWindowChange = null,
    onRatiosChange = null,
    onInspectChange = null,
  } = {}) {
    this._plotArea = plotAreaEl;
    this._inspectBarEl = inspectBarEl;
    this.onMarkerPick = onMarkerPick;
    this.onLiveChange = onLiveChange;
    this.onViewChange = onViewChange;
    this.onWindowChange = onWindowChange;
    this.onRatiosChange = onRatiosChange;
    this.onInspectChange = onInspectChange;

    this.config = normalizeConfig(config || {});
    this.dataSource = dataSource || null;

    this.dirty = true;
    this.live = this.config.timeline.liveLock;
    this.windowSeconds = this.config.timeline.defaultWindowSec;
    this.lastView = null;

    this._visibleBySeries = new Map();
    this._visibleByMarker = new Map();
    this._selectedMarkers = new Map();
    this._yLimits = new Map();
    this._plotRatios = new Map();
    this._subplots = [];
    this._splitters = [];
    this._ac = null;

    this._lastSeries = null;
    this._bands = [];
    this._bandPatterns = new Map();
    this._captureT0Us = 0;
    this._tNow = 0;
    this._liveEdgeX = null;
    this._xMin = 0;
    this._xMax = this.windowSeconds;
    this._viewA = 0;
    this._viewB = 0;
    this._lastPointer = null;
    this._pinnedInspect = null;
    this._lastLiveDrawMs = 0;

    this._syncKey = `tsg-sync-${Math.random().toString(36).slice(2)}`;
    this._sync = { key: this._syncKey };

    this._tooltipEl = typeof document !== 'undefined' ? document.createElement('div') : null;
    if (this._tooltipEl) {
      this._tooltipEl.className = 'tsg-tooltip';
      this._tooltipEl.hidden = true;
      document.body?.appendChild?.(this._tooltipEl);
    }

    this._gapAc = new AbortController();
    this._ro = null;
    if (plotAreaEl) {
      if (!plotAreaEl.getAttribute?.('tabindex')) plotAreaEl.setAttribute?.('tabindex', '0');
      if (!plotAreaEl.getAttribute?.('role')) plotAreaEl.setAttribute?.('role', 'application');
      if (!plotAreaEl.getAttribute?.('aria-label')) {
        plotAreaEl.setAttribute?.('aria-label', 'Interactive time-series graph');
      }
      this._wireGapHover(plotAreaEl, this._gapAc.signal);
      this._wirePlotInteraction(plotAreaEl, this._gapAc.signal);
      if (typeof ResizeObserver === 'function') {
        this._ro = new ResizeObserver(() => {
          if (this._subplots.length) this.resize();
        });
        this._ro.observe(plotAreaEl);
      }
    }

    this._applyConfig(this.config, { force: true });
  }

  get subplots() { return this._subplots; }
  get xMin() { return this._xMin; }
  get xMax() { return this._xMax; }
  get liveLock() { return this.live; }

  setDataSource(ds) {
    this.dataSource = ds || null;
    this.dirty = true;
  }

  setConfig(rawConfig, { force = false } = {}) {
    const next = normalizeConfig(rawConfig || {});
    const changed = this._applyConfig(next, { force });
    this.dirty = true;
    return changed;
  }

  _applyConfig(next, { force = false } = {}) {
    const sig = JSON.stringify({
      plots: next.plots.map((p) => [p.id, p.label, p.axes.map((a) => [a.id, a.side, a.label, a.unit])]),
      series: next.series.map((s) => [s.id, s.plotId, s.axisId, s.color, s.width, s.unit]),
    });
    this.config = next;

    // Seed initial defaults for visibility, markers, limits, and persisted ratios
    for (const s of next.series) {
      if (!this._visibleBySeries.has(s.id)) this._visibleBySeries.set(s.id, s.defaultOn);
    }
    for (const m of next.markers) {
      if (!this._visibleByMarker.has(m.id)) this._visibleByMarker.set(m.id, m.defaultOn);
    }
    for (const p of next.plots) {
      const multi = p.axes.length > 1;
      for (const ax of p.axes) {
        const key = axisLimitKey(p.id, ax.id, multi);
        if (!this._yLimits.has(key) && ax.limit && ax.limit.mode !== 'auto') {
          this._yLimits.set(key, { ...ax.limit });
        }
      }
    }
    const savedRatios = next.timeline.persistKey ? loadPlotRatios(next.timeline.persistKey) : null;
    for (const p of next.plots) {
      if (!this._plotRatios.has(p.id)) {
        const r = savedRatios && Number.isFinite(Number(savedRatios[p.id])) && Number(savedRatios[p.id]) > 0
          ? Number(savedRatios[p.id])
          : p.heightRatio;
        this._plotRatios.set(p.id, r);
      }
    }

    if (!force && sig === this._configSig && this._subplots.length === next.plots.length) {
      return false;
    }
    this._configSig = sig;
    this._rebuildSubplots();
    return true;
  }

  addPlot(plotSpec) {
    this.setConfig(addPlotToConfig(this.config, plotSpec), { force: true });
  }

  removePlot(plotId) {
    this._plotRatios.delete(String(plotId));
    this.setConfig(removePlotFromConfig(this.config, plotId), { force: true });
  }

  addSeries(seriesSpec) {
    this.setConfig(addSeriesToConfig(this.config, seriesSpec), { force: true });
  }

  removeSeries(seriesId) {
    this._visibleBySeries.delete(String(seriesId));
    this.setConfig(removeSeriesFromConfig(this.config, seriesId), { force: true });
  }

  isSeriesVisible(id) {
    if (this._visibleBySeries.has(id)) return !!this._visibleBySeries.get(id);
    const s = this.config.series.find((c) => c.id === id);
    return s ? !!s.defaultOn : true;
  }

  setSeriesVisible(id, visible) {
    const on = !!visible;
    this._visibleBySeries.set(id, on);
    this.dirty = true;
    for (const sub of this._subplots) {
      const sIdx = sub.series.findIndex((s) => s.id === id);
      if (sIdx >= 0) {
        sub.chart.setSeries(sIdx + 1, { show: on });
      }
    }
    this._syncHiddenSubplots();
    this.resize();
  }

  listChannels() {
    return this.config.series.map((s, idx) => ({
      id: s.id,
      label: s.label,
      chipLabel: s.chipLabel || s.label,
      color: s.color,
      unit: s.unit || '',
      plotId: s.plotId,
      axisId: s.axisId,
      visible: this.isSeriesVisible(s.id),
      index: idx + 1,
      shortcut: idx < 9 ? String(idx + 1) : '',
    }));
  }

  setChannelVisible(id, visible) {
    if (!this.config.series.some((s) => s.id === id)) return false;
    this.setSeriesVisible(id, !!visible);
    return this.isSeriesVisible(id);
  }

  toggleChannel(id) {
    if (!this.config.series.some((s) => s.id === id)) return null;
    const next = !this.isSeriesVisible(id);
    this.setSeriesVisible(id, next);
    return next;
  }

  isMarkerVisible(markerId) {
    if (this._visibleByMarker.has(markerId)) return !!this._visibleByMarker.get(markerId);
    const m = this.config.markers.find((x) => x.id === markerId);
    return m ? !!m.defaultOn : false;
  }

  setMarkerVisible(markerId, visible) {
    this._visibleByMarker.set(markerId, !!visible);
    this.dirty = true;
  }

  setMarkerSelection(markerId, idx) {
    if (idx === null || idx === undefined || idx < 0) this._selectedMarkers.delete(markerId);
    else this._selectedMarkers.set(markerId, idx);
    this.dirty = true;
  }

  getPlotRatios() {
    const out = {};
    for (const sub of this._subplots) {
      out[sub.plot.id] = Number(sub.grow.toFixed(4));
    }
    return out;
  }

  setPlotRatios(ratios, { persist = true } = {}) {
    if (!ratios) return;
    if (Array.isArray(ratios)) {
      this._subplots.forEach((sub, idx) => {
        const val = Number(ratios[idx]);
        if (Number.isFinite(val) && val > 0) {
          sub.grow = val;
          this._plotRatios.set(sub.plot.id, val);
          if (sub.el?.style) sub.el.style.flex = `${val} 1 0`;
        }
      });
    } else if (typeof ratios === 'object') {
      for (const sub of this._subplots) {
        const val = Number(ratios[sub.plot.id]);
        if (Number.isFinite(val) && val > 0) {
          sub.grow = val;
          this._plotRatios.set(sub.plot.id, val);
          if (sub.el?.style) sub.el.style.flex = `${val} 1 0`;
        }
      }
    }
    if (persist && this.config.timeline.persistKey) {
      persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
    }
    this.onRatiosChange?.(this.getPlotRatios());
    this.resize();
  }

  resetPlotRatios() {
    const equal = {};
    for (const sub of this._subplots) equal[sub.plot.id] = sub.plot.heightRatio || 1;
    this.setPlotRatios(equal);
  }

  _resolveAxisEntry(key) {
    for (const sub of this._subplots) {
      const multi = sub.axes.length > 1;
      for (const ax of sub.axes) {
        const k = axisLimitKey(sub.plot.id, ax.spec.id, multi);
        if (key === k || (!multi && key === sub.plot.id) || key === ax.spec.id) {
          return { key: k, sub, ax };
        }
      }
    }
    return { key, sub: null, ax: null };
  }

  getAxisLimit(axisKey) {
    const { key } = this._resolveAxisEntry(axisKey);
    const lim = this._yLimits.get(key) || this._yLimits.get(axisKey);
    if (!lim) return { mode: 'auto', min: null, max: null };
    return { mode: lim.mode, min: lim.min, max: lim.max };
  }

  setAxisLimit(axisKey, spec) {
    if (!axisKey) return false;
    const { key, ax } = this._resolveAxisEntry(axisKey);
    if (!spec || spec.mode === 'auto') {
      this._yLimits.delete(key);
      this._yLimits.delete(axisKey);
      this.dirty = true;
      return true;
    }
    if (spec.mode === 'lock') {
      const min = Number.isFinite(Number(spec.min)) && spec.min !== null && spec.min !== ''
        ? Number(spec.min)
        : (ax?.yRange ? ax.yRange[0] : null);
      const max = Number.isFinite(Number(spec.max)) && spec.max !== null && spec.max !== ''
        ? Number(spec.max)
        : (ax?.yRange ? ax.yRange[1] : null);
      this._yLimits.set(key, { mode: 'lock', min, max });
      this.dirty = true;
      return true;
    }
    const rawMin = spec.min;
    const rawMax = spec.max;
    const min = (rawMin !== null && rawMin !== undefined && rawMin !== '' && Number.isFinite(Number(rawMin)))
      ? Number(rawMin)
      : null;
    const max = (rawMax !== null && rawMax !== undefined && rawMax !== '' && Number.isFinite(Number(rawMax)))
      ? Number(rawMax)
      : null;
    if (min === null && max === null) {
      this._yLimits.delete(key);
      this.dirty = true;
      return true;
    }
    if (min !== null && max !== null && max <= min) return false;
    this._yLimits.set(key, { mode: 'manual', min, max });
    this.dirty = true;
    return true;
  }

  setAxisLock(axisKey, locked) {
    return this.setAxisLimit(axisKey, locked ? { mode: 'lock' } : { mode: 'auto' });
  }

  resetAllAxisLimits() {
    this._yLimits.clear();
    this.dirty = true;
  }

  hasCustomLimits() {
    for (const lim of this._yLimits.values()) {
      if (lim && lim.mode !== 'auto') return true;
    }
    return false;
  }

  isAxisLocked(axisKey) {
    return this.getAxisLimit(axisKey).mode !== 'auto';
  }

  setLiveLock(live) {
    const next = !!live;
    this.dirty = true;
    if (!next && this.live && this._subplots.length) {
      const s = this._subplots[0].chart.scales.x;
      if (Number.isFinite(s.min) && Number.isFinite(s.max)) {
        this._xMin = s.min;
        this._xMax = s.max;
      }
    }
    const changed = this.live !== next;
    this.live = next;
    if (changed) this.onLiveChange?.(next);
    if (!this.live) this._notifyViewChange();
  }

  setLive(live) {
    this.setLiveLock(live);
  }

  setWindowSeconds(s) {
    const clamped = clamp(Number(s) || 10, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    this.windowSeconds = clamped;
    if (Number.isFinite(this._xMax)) {
      this._xMin = this._xMax - clamped;
      this._applyXScales();
      this._notifyViewChange();
    }
    this.onWindowChange?.(clamped);
  }

  setViewRange(xMin, xMax) {
    if (!Number.isFinite(xMin) || !Number.isFinite(xMax) || !(xMax > xMin)) return;
    const span = clamp(xMax - xMin, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this._xMin = xMin;
    this._xMax = xMin + span;
    this.windowSeconds = span;
    this._applyXScales();
    this.onWindowChange?.(span);
    this._notifyViewChange();
  }

  showWholeRange(spanSeconds) {
    const span = clamp(spanSeconds > 0 ? spanSeconds : 1, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true;
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this.windowSeconds = span;
    this._xMin = 0;
    this._xMax = span;
    this._applyXScales();
    this.onWindowChange?.(span);
    this._notifyViewChange();
  }

  getLiveEdgeX() {
    const ds = this.dataSource;
    const ring = ds?.getLiveRing?.() ?? null;
    const bounds = ds?.getBounds?.() ?? null;
    const ringEnd = ring && ring.n > 0 ? ring.tUs[ring.at(ring.n - 1)] : 0;
    const boundsEnd = Number(bounds?.endUs) || 0;
    const endUs = Math.max(ringEnd || 0, boundsEnd, this._tNow || 0);
    if (endUs > 0) {
      const t0 = this._captureT0Us || ds?.getT0Us?.() || bounds?.startUs || 0;
      return (endUs - t0) * 1e-6;
    }
    return Number.isFinite(this._liveEdgeX) ? this._liveEdgeX : null;
  }

  zoomIn(factor = 1 / 1.4) {
    const f = Number.isFinite(factor) && factor > 0 && factor < 1 ? factor : (1 / 1.4);
    const anchor = this.live ? this._xMax : (this._xMin + this._xMax) / 2;
    this._zoomAround(anchor, f);
  }

  zoomOut(factor = 1.4) {
    const f = Number.isFinite(factor) && factor > 1 ? factor : 1.4;
    const anchor = this.live ? this._xMax : (this._xMin + this._xMax) / 2;
    this._zoomAround(anchor, f);
  }

  panFraction(fraction, { canFollowLive = true } = {}) {
    const frac = Number(fraction);
    if (!Number.isFinite(frac) || frac === 0) return false;
    const span = Math.max(this.config.timeline.minSpanSec, (this._xMax - this._xMin) || this.windowSeconds || 10);
    const delta = span * frac;
    if (this.live) {
      if (delta > 0) return true; // already at live edge
      if (!this.config.timeline.allowUnlockOnPan) return false;
      this._liveEdgeX = this._xMax;
      this._panBy(delta);
      return true;
    }
    if (delta > 0 && canFollowLive) {
      const edge = this.getLiveEdgeX();
      if (edge !== null && this._xMax + delta >= edge - 1e-6) {
        this._xMax = edge;
        this._xMin = edge - span;
        this.setLiveLock(true);
        this._applyXScales();
        this._notifyViewChange();
        return true;
      }
    }
    this._panBy(delta);
    return true;
  }

  followLive() {
    const edge = this.getLiveEdgeX();
    if (edge !== null) {
      const span = Math.max(this.config.timeline.minSpanSec, this.windowSeconds || (this._xMax - this._xMin) || 10);
      this._xMax = edge;
      this._xMin = edge - span;
    }
    this.setLiveLock(true);
    this._applyXScales();
    this._notifyViewChange();
    return true;
  }

  resetYAxes() {
    this.resetAllAxisLimits();
    return true;
  }

  _teardownSubplots() {
    this._ac?.abort();
    this._ac = null;
    for (const sp of this._splitters) sp.destroy();
    this._splitters = [];
    for (const sub of this._subplots) {
      try { sub.chart?.destroy(); } catch {}
    }
    this._subplots = [];
    this._plotArea?.replaceChildren?.();
  }

  _rebuildSubplots() {
    this._teardownSubplots();
    if (!this._plotArea || !this.config.plots.length) return;
    this._ac = new AbortController();

    this.config.plots.forEach((plot, idx) => {
      if (idx > 0) {
        const handle = document.createElement('div');
        handle.className = 'tsg-splitter';
        handle.dataset.splitter = String(idx - 1);
        handle.title = 'Drag to resize plots (double-click to reset)';
        this._plotArea.appendChild(handle);
        let pair = null;
        let topH0 = 0;
        let botH0 = 0;
        const sp = makeSplitter(handle, {
          axis: 'y',
          onStart: () => {
            pair = this._adjacentVisiblePair(idx - 1);
            if (!pair) return;
            topH0 = pair.top.el.clientHeight || 150;
            botH0 = pair.bot.el.clientHeight || 150;
          },
          onDrag: (dy) => {
            if (!pair) return;
            const minTop = pair.top.plot.minHeightPx || 84;
            const minBot = pair.bot.plot.minHeightPx || 84;
            const total = topH0 + botH0;
            if (total <= minTop + minBot) return;
            const nextTop = clamp(topH0 + dy, minTop, total - minBot);
            const nextBot = total - nextTop;
            pair.top.grow = nextTop;
            pair.bot.grow = nextBot;
            this._plotRatios.set(pair.top.plot.id, nextTop);
            this._plotRatios.set(pair.bot.plot.id, nextBot);
            pair.top.el.style.flex = `${nextTop} 1 0`;
            pair.bot.el.style.flex = `${nextBot} 1 0`;
            this.resize();
          },
          onEnd: () => {
            if (this.config.timeline.persistKey) {
              persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
            }
            this.onRatiosChange?.(this.getPlotRatios());
            this.resize();
          },
          onReset: () => this.resetPlotRatios(),
        });
        this._splitters.push(sp);
      }

      const el = document.createElement('div');
      el.className = 'tsg-chart';
      el.dataset.plot = plot.id;
      const ratio = this._plotRatios.get(plot.id) || plot.heightRatio || 1;
      el.style.flex = `${ratio} 1 0`;
      el.style.minHeight = `${plot.minHeightPx || 84}px`;
      this._plotArea.appendChild(el);

      const plotSeries = this.config.series.filter((s) => s.plotId === plot.id);
      const axesState = plot.axes.map((ax, aIdx) => ({
        spec: ax,
        scaleKey: scaleKeyForAxis(ax, aIdx),
        limitKey: axisLimitKey(plot.id, ax.id, plot.axes.length > 1),
        yRange: ax.defaultRange ? [...ax.defaultRange] : [0, 1],
      }));

      const sub = {
        plot,
        el,
        chart: null,
        series: plotSeries,
        axes: axesState,
        envelopes: [],
        offscreen: [],
        grow: ratio,
      };
      const chart = new uPlot(this._mkOpts(el, sub, idx), this._emptyData(plotSeries.length), el);
      if (chart.over?.style) chart.over.style.touchAction = 'none';
      sub.chart = chart;
      this._subplots.push(sub);
    });

    this._syncHiddenSubplots();
    this.resize();
  }

  _adjacentVisiblePair(handleIdx) {
    let top = null;
    for (let i = handleIdx; i >= 0; i--) {
      if (this._subplots[i] && !this._subplots[i].el.hidden) {
        top = this._subplots[i];
        break;
      }
    }
    let bot = null;
    for (let i = handleIdx + 1; i < this._subplots.length; i++) {
      if (this._subplots[i] && !this._subplots[i].el.hidden) {
        bot = this._subplots[i];
        break;
      }
    }
    return top && bot ? { top, bot } : null;
  }

  _emptyData(nSeries) {
    const d = [[]];
    for (let i = 0; i < nSeries; i++) d.push([]);
    return d;
  }

  _mkOpts(el, sub, plotIdx) {
    const axisById = new Map(sub.axes.map((a) => [a.spec.id, a]));
    const firstScale = sub.axes[0]?.scaleKey || 'y';

    const series = [{}];
    for (const s of sub.series) {
      const ax = axisById.get(s.axisId) || sub.axes[0];
      series.push({
        label: s.label,
        scale: ax ? ax.scaleKey : firstScale,
        stroke: s.color,
        width: s.width || 1.25,
        points: { show: false },
        show: this.isSeriesVisible(s.id),
      });
    }

    const scales = { x: { time: false } };
    const xAxis = axisStyle({
      values: this.config.timeline.xMode === 'wallClock'
        ? (u, vals) => vals.map((v) => fmtWallClock(this._captureT0Us + v * 1e6).slice(0, 8))
        : undefined,
    });
    const axes = [xAxis];
    sub.axes.forEach((ax, aIdx) => {
      scales[ax.scaleKey] = {};
      const side = ax.spec.side === 'right' ? 1 : 3;
      const stroke = ax.spec.color || (sub.axes.length > 1
        ? (sub.series.find((s) => s.axisId === ax.spec.id)?.color || AXIS_STROKE)
        : AXIS_STROKE);
      axes.push(axisStyle({
        scale: ax.scaleKey,
        side,
        stroke,
        label: ax.spec.label || ax.spec.unit || '',
        grid: aIdx === 0 ? { stroke: GRID_STROKE, width: 1 } : { show: false },
        values: typeof ax.spec.formatValue === 'function'
          ? (u, vals) => vals.map((v) => ax.spec.formatValue(v))
          : undefined,
      }));
    });

    const hooks = {
      setCursor: [(u) => this._onSetCursor(u)],
      drawClear: [(u) => this._drawBands(u)],
      drawAxes: [(u) => this._drawEnvelopes(u, sub)],
      draw: [(u) => {
        this._drawMarkers(u, sub, plotIdx);
        this._drawOffscreenIndicators(u, sub);
      }],
    };

    return {
      width: el.clientWidth || 600,
      height: Math.max(60, (el.clientHeight || 200) - TITLE_HEIGHT),
      title: sub.plot.label,
      series,
      scales,
      axes,
      cursor: { sync: this._sync, points: { size: 5 } },
      legend: { show: false },
      hooks,
    };
  }

  _syncHiddenSubplots() {
    for (const sub of this._subplots) {
      if (!sub.plot.collapsible) {
        sub.el.hidden = false;
        continue;
      }
      const anyOn = sub.series.length === 0 || sub.series.some((s) => this.isSeriesVisible(s.id));
      sub.el.hidden = !anyOn;
    }
    const handles = this._plotArea?.querySelectorAll?.('.tsg-splitter') || [];
    const visibleIds = new Set();
    handles.forEach((h, idx) => {
      const pair = this._adjacentVisiblePair(idx);
      const pairKey = pair ? `${pair.top.plot.id}->${pair.bot.plot.id}` : '';
      if (pair && !visibleIds.has(pairKey)) {
        visibleIds.add(pairKey);
        h.hidden = false;
      } else {
        h.hidden = true;
      }
    });
  }

  resize() {
    this.dirty = true;
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const w = sub.el.clientWidth;
      const h = sub.el.clientHeight - TITLE_HEIGHT;
      if (w > 0 && h > 0) {
        sub.chart.setSize({ width: w, height: h });
        sub.chart.syncRect(true);
      }
    }
  }

  _shownWidth() {
    for (const sub of this._subplots) {
      if (!sub.el.hidden && sub.chart.over.offsetParent !== null && sub.chart.width > 0) {
        return sub.chart.width;
      }
    }
    return 0;
  }

  _applyXScales() {
    for (const sub of this._subplots) {
      sub.chart.setScale('x', { min: this._xMin, max: this._xMax });
    }
  }

  update(opts = null) {
    if (!this._subplots.length || !this.dataSource) return false;
    if (this.live && !opts?.force && isCoarsePointerDevice()) {
      const now = Date.now();
      if (now - this._lastLiveDrawMs < MOBILE_LIVE_FRAME_MS) return false;
      this._lastLiveDrawMs = now;
    }

    const ds = this.dataSource;
    const ring = ds.getLiveRing?.() ?? null;
    const bounds = ds.getBounds?.() ?? { startUs: 0, endUs: 0 };
    const t0Us = ds.getT0Us?.() ?? bounds.startUs ?? 0;
    this._captureT0Us = t0Us;

    if (ring && ring.n > 0) {
      this._tNow = ring.tUs[ring.at(ring.n - 1)];
    } else if (bounds.endUs > 0) {
      this._tNow = bounds.endUs;
    }
    const tNow = this._tNow;
    if (tNow > 0) this._liveEdgeX = (tNow - t0Us) * 1e-6;
    if (this.live && !tNow && !ring?.n && !(bounds.endUs > bounds.startUs)) return false;

    if (this.live) {
      this._xMax = (tNow - t0Us) * 1e-6;
      this._xMin = this._xMax - this.windowSeconds;
    }

    const a = t0Us + this._xMin * 1e6;
    const b = t0Us + this._xMax * 1e6;
    this._viewA = a;
    this._viewB = b;

    const plotWidthPx = this._shownWidth() || 600;
    this.lastView = { a, b, plotPx: plotWidthPx };

    const histRes = ds.getChunks ? ds.getChunks(a, b, plotWidthPx) : { chunks: [], fallbackChunks: [], liveIsThrottled: false };
    const chunks = Array.isArray(histRes) ? histRes : (histRes?.chunks || []);
    const fallbackChunks = Array.isArray(histRes) ? [] : (histRes?.fallbackChunks || []);
    const liveIsThrottled = Array.isArray(histRes) ? false : !!histRes?.liveIsThrottled;
    this._bands = ds.getCoverageBands ? ds.getCoverageBands(a, b, plotWidthPx) : [];
    const holes = ds.getHoles ? ds.getHoles() : null;
    const anchors = ds.getAnchors ? ds.getAnchors() : opts?.anchors;

    // Build all series required (visible series + dependencies of visible integrated/derived series)
    const activeSpecs = [];
    const activeIds = new Set();
    const byId = new Map(this.config.series.map((s) => [s.id, s]));
    const includeSpec = (s) => {
      if (!s || activeIds.has(s.id)) return;
      if (s.integrateFrom && byId.has(s.integrateFrom)) includeSpec(byId.get(s.integrateFrom));
      activeIds.add(s.id);
      activeSpecs.push(s);
    };
    for (const s of this.config.series) {
      if (this.isSeriesVisible(s.id)) includeSpec(s);
    }

    const series = buildSeries({
      a,
      b,
      t0Us,
      plotPx: plotWidthPx,
      seriesSpecs: activeSpecs,
      nCh: ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || this.config.series.length || 1),
      vbusIdx: ring?.vbusIdx ?? 0,
      ibusIdx: ring?.ibusIdx ?? 1,
      chunks,
      fallbackChunks,
      liveIsThrottled,
      ring,
      breaks: this._bands,
      holes,
      anchors,
      anchorEnergyNwh: opts?.anchorEnergyNwh ?? anchors?.energyNwh,
    });
    this._lastSeries = series;

    let blank = null;
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const data = [series.xs];
      const envelopes = [];
      const axisMinMax = new Map();
      for (const ax of sub.axes) axisMinMax.set(ax.spec.id, { lo: Infinity, hi: -Infinity });
      const axisById = new Map(sub.axes.map((a) => [a.spec.id, a]));

      for (const s of sub.series) {
        let ys = series.ysById.get(s.id);
        if (!ys) {
          if (!blank) blank = new Float64Array(series.xs.length).fill(NaN);
          ys = blank;
        } else if (this.isSeriesVisible(s.id)) {
          ys = withGaps(ys);
        }
        data.push(ys);

        if (this.isSeriesVisible(s.id)) {
          const ax = axisById.get(s.axisId) || sub.axes[0];
          const mm = axisMinMax.get(ax.spec.id);
          const clo = series.loById.get(s.id);
          const chi = series.hiById.get(s.id);
          if (clo < mm.lo) mm.lo = clo;
          if (chi > mm.hi) mm.hi = chi;

          if (s.envelope) {
            const yMin = series.yMinById.get(s.id);
            const yMax = series.yMaxById.get(s.id);
            if (yMin && yMax) {
              let hasSpread = false;
              const len = Math.min(series.xs.length, yMin.length, yMax.length);
              for (let k = 0; k < len; k++) {
                if (Number.isFinite(yMin[k]) && Number.isFinite(yMax[k]) && yMax[k] - yMin[k] > 1e-6) {
                  hasSpread = true;
                  break;
                }
              }
              if (hasSpread) envelopes.push({ s, scaleKey: ax.scaleKey, xs: series.xs, yMin, yMax });
            }
          }
        }
      }

      sub.envelopes = envelopes;
      for (const ax of sub.axes) {
        const mm = axisMinMax.get(ax.spec.id);
        ax.yRange = resolveAxisYRange(
          this.getAxisLimit(ax.limitKey),
          mm.lo,
          mm.hi,
          ax.yRange,
          ax.spec.autoPad,
        );
      }

      const offscreen = [];
      sub.series.forEach((s, sIdx) => {
        if (!this.isSeriesVisible(s.id)) return;
        const ax = axisById.get(s.axisId) || sub.axes[0];
        const clip = detectOffscreenClipping(series.xs, data[sIdx + 1], ax.yRange[0], ax.yRange[1], {
          envMin: series.yMinById.get(s.id) || null,
          envMax: series.yMaxById.get(s.id) || null,
        });
        if (clip.over || clip.under) {
          offscreen.push({ s, over: clip.over, under: clip.under });
        }
      });
      sub.offscreen = offscreen;

      const cw = sub.el.clientWidth;
      const ch = sub.el.clientHeight - TITLE_HEIGHT;
      if (cw > 0 && ch > 0 && (sub.chart.width !== cw || sub.chart.height !== ch)) {
        sub.chart.setSize({ width: cw, height: ch });
        sub.chart.syncRect(true);
      }
      sub.chart.setData(data, false);
      for (const ax of sub.axes) {
        sub.chart.setScale(ax.scaleKey, { min: ax.yRange[0], max: ax.yRange[1] });
      }
    }
    this._applyXScales();

    if (this._pinnedInspect) {
      this._renderPinnedInspect(this._pinnedInspect.idx);
    }
    return true;
  }

  _bandPattern(ctx, kind, dpr) {
    const key = `${kind}@${dpr}`;
    let pat = this._bandPatterns.get(key);
    if (pat) return pat;
    const size = Math.round(14 * dpr);
    const c = document.createElement('canvas');
    c.width = c.height = size;
    const g = c.getContext('2d');
    if (!g || typeof ctx.createPattern !== 'function') return 'rgba(148,163,184,0.12)';
    const stripe = (color, offset, width) => {
      g.strokeStyle = color;
      g.lineWidth = width;
      for (const k of [-1, 0, 1]) {
        g.beginPath();
        g.moveTo(offset + k * size, size);
        g.lineTo(offset + (k + 1) * size, 0);
        g.stroke();
      }
    };
    if (kind === 'loading') {
      stripe('rgba(239, 68, 68, 0.42)', 0, size * 0.16);
      stripe('rgba(250, 204, 21, 0.38)', size / 2, size * 0.16);
    } else if (kind === 'refining') {
      g.fillStyle = 'rgba(56, 189, 248, 0.05)';
      g.fillRect(0, 0, size, size);
      stripe('rgba(56, 189, 248, 0.18)', 0, Math.max(1, dpr));
    } else {
      g.fillStyle = 'rgba(148, 163, 184, 0.07)';
      g.fillRect(0, 0, size, size);
      stripe('rgba(148, 163, 184, 0.32)', 0, Math.max(1, dpr));
    }
    pat = ctx.createPattern(c, 'repeat');
    this._bandPatterns.set(key, pat);
    return pat;
  }

  _drawBands(u) {
    const bands = this._bands;
    if (!bands || !bands.length) return;
    const ctx = u.ctx;
    const dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    const t0 = this._captureT0Us;
    const left = u.bbox.left;
    const right = u.bbox.left + u.bbox.width;
    const top = u.bbox.top;
    const height = u.bbox.height;
    ctx.save();
    for (const band of bands) {
      let x0 = u.valToPos((band.from - t0) * 1e-6, 'x', true);
      let x1 = u.valToPos((band.to - t0) * 1e-6, 'x', true);
      if (!Number.isFinite(x0) || !Number.isFinite(x1)) continue;
      x0 = Math.max(left, x0);
      x1 = Math.min(right, x1);
      if (x1 - x0 < 1) continue;
      ctx.fillStyle = this._bandPattern(ctx, band.kind, dpr);
      ctx.fillRect(x0, top, x1 - x0, height);
      const label = band.kind === 'loading' ? 'loading…' : (band.kind === 'refining' ? 'refining…' : 'no data');
      ctx.font = `${Math.round(11 * dpr)}px system-ui, sans-serif`;
      const w = typeof ctx.measureText === 'function' ? ctx.measureText(label).width : 48;
      if (x1 - x0 > w + 12 * dpr) {
        ctx.fillStyle = band.kind === 'loading'
          ? 'rgba(254, 240, 138, 0.85)'
          : (band.kind === 'refining' ? 'rgba(186, 230, 253, 0.72)' : 'rgba(203, 213, 225, 0.75)');
        ctx.textAlign = 'center';
        ctx.textBaseline = 'top';
        ctx.fillText(label, (x0 + x1) / 2, top + 4 * dpr);
      }
    }
    ctx.restore();
  }

  _drawEnvelopes(u, sub) {
    const envs = sub?.envelopes;
    if (!envs || !envs.length) return;
    const ctx = u.ctx;
    if (!ctx || typeof ctx.beginPath !== 'function' || typeof ctx.fill !== 'function') return;
    if (u.bbox.width <= 0 || u.bbox.height <= 0) return;

    const dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();

    for (const env of envs) {
      const { s, scaleKey, xs, yMin, yMax } = env;
      const n = Math.min(xs.length, yMin.length, yMax.length);
      if (!n) continue;
      ctx.fillStyle = s.color;
      ctx.globalAlpha = 0.18;

      let i = 0;
      while (i < n) {
        while (i < n && (!Number.isFinite(xs[i]) || !Number.isFinite(yMin[i]) || !Number.isFinite(yMax[i]))) i++;
        if (i >= n) break;
        const start = i;
        while (i < n && Number.isFinite(xs[i]) && Number.isFinite(yMin[i]) && Number.isFinite(yMax[i])) i++;
        const end = i - 1;

        if (end === start) {
          const px = u.valToPos(xs[start], 'x', true);
          const pyTop = u.valToPos(yMax[start], scaleKey, true);
          const pyBot = u.valToPos(yMin[start], scaleKey, true);
          if (Number.isFinite(px) && Number.isFinite(pyTop) && Number.isFinite(pyBot)) {
            const h = Math.max(1, Math.abs(pyBot - pyTop));
            ctx.fillRect(px - dpr, Math.min(pyTop, pyBot), Math.max(2, 2 * dpr), h);
          }
          continue;
        }

        ctx.beginPath();
        let moved = false;
        for (let k = start; k <= end; k++) {
          const px = u.valToPos(xs[k], 'x', true);
          const py = u.valToPos(yMax[k], scaleKey, true);
          if (!Number.isFinite(px) || !Number.isFinite(py)) continue;
          if (!moved) { ctx.moveTo(px, py); moved = true; }
          else ctx.lineTo(px, py);
        }
        if (!moved) continue;
        for (let k = end; k >= start; k--) {
          const px = u.valToPos(xs[k], 'x', true);
          const py = u.valToPos(yMin[k], scaleKey, true);
          if (!Number.isFinite(px) || !Number.isFinite(py)) continue;
          ctx.lineTo(px, py);
        }
        ctx.closePath();
        ctx.fill();
      }
    }
    ctx.restore();
  }

  _iterMarkerEvents(markerId, aUs, bUs, fn) {
    const raw = this.dataSource?.getMarkers?.(markerId);
    if (!raw) return;
    if (Array.isArray(raw)) {
      for (let i = 0; i < raw.length; i++) {
        const e = raw[i];
        if (!e || e.tUs < aUs || e.tUs > bUs) continue;
        fn(e, i);
      }
      return;
    }
    if (typeof raw.n === 'number' && typeof raw.get === 'function') {
      const start = typeof raw.lowerBound === 'function' ? raw.lowerBound(aUs) : 0;
      const end = typeof raw.lowerBound === 'function' ? raw.lowerBound(bUs + 1) : raw.n;
      for (let i = start; i < end && i < raw.n; i++) {
        const e = raw.get(i);
        if (e && e.tUs >= aUs && e.tUs <= bUs) fn(e, i);
      }
    }
  }

  _markerAppliesToPlot(marker, plotId, plotIdx) {
    if (marker.plotIds === 'all') return true;
    if (Array.isArray(marker.plotIds)) return marker.plotIds.includes(plotId);
    return plotIdx === 0;
  }

  _drawMarkers(u, sub, plotIdx) {
    if (!this.config.markers.length || !this.dataSource) return;
    const ctx = u.ctx;
    const t0 = this._captureT0Us;
    const dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    const top = u.bbox.top;
    const bot = u.bbox.top + u.bbox.height;

    const drawLine = (xVal, color, width = 1, label = null) => {
      const px = u.valToPos(xVal, 'x', true);
      if (px < u.bbox.left || px > u.bbox.left + u.bbox.width) return;
      ctx.save();
      ctx.strokeStyle = color;
      ctx.lineWidth = dpr * width;
      ctx.beginPath();
      ctx.moveTo(px, top);
      ctx.lineTo(px, bot);
      ctx.stroke();
      if (label) {
        ctx.font = `600 ${Math.round(10 * dpr)}px system-ui, sans-serif`;
        ctx.fillStyle = color;
        ctx.textAlign = 'left';
        ctx.textBaseline = 'top';
        ctx.fillText(label, px + 3 * dpr, top + 3 * dpr);
      }
      ctx.restore();
    };

    for (const marker of this.config.markers) {
      if (!this._markerAppliesToPlot(marker, sub.plot.id, plotIdx)) continue;
      const visible = this.isMarkerVisible(marker.id);
      const selIdx = this._selectedMarkers.get(marker.id) ?? -1;
      this._iterMarkerEvents(marker.id, this._viewA, this._viewB, (ev, idx) => {
        if (idx === selIdx) return;
        const color = marker.colorFor(ev, { visible });
        if (!color) return;
        const lbl = marker.labelFor ? marker.labelFor(ev) : null;
        drawLine((ev.tUs - t0) * 1e-6, color, 1, lbl);
      });
      if (selIdx >= 0) {
        const raw = this.dataSource?.getMarkers?.(marker.id);
        const ev = Array.isArray(raw) ? raw[selIdx] : (raw && typeof raw.get === 'function' && selIdx < raw.n ? raw.get(selIdx) : null);
        if (ev) {
          drawLine((ev.tUs - t0) * 1e-6, marker.selectedColor || '#ffd933', 2, marker.labelFor ? marker.labelFor(ev) : null);
        }
      }
    }
  }

  _drawOffscreenIndicators(u, sub) {
    const list = sub?.offscreen;
    if (!list || !list.length) return;
    const ctx = u.ctx;
    if (!ctx || typeof ctx.fillRect !== 'function') return;
    const dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    const left = u.bbox.left;
    const right = u.bbox.left + u.bbox.width;
    const top = u.bbox.top;
    const bottom = u.bbox.top + u.bbox.height;
    if (u.bbox.width <= 0 || u.bbox.height <= 0) return;

    const barH = Math.max(2, Math.round(2 * dpr));
    const fontSize = Math.round(10.5 * dpr);
    const padX = Math.round(5 * dpr);
    const padY = Math.round(2.5 * dpr);
    const gap = Math.round(4 * dpr);
    const pillH = fontSize + padY * 2;
    const radius = Math.round(3 * dpr);

    ctx.save();
    for (const item of list) {
      ctx.fillStyle = item.s.color;
      for (const [dir, spans, yPos] of [
        ['over', item.over?.spans, top],
        ['under', item.under?.spans, bottom - barH],
      ]) {
        if (!spans) continue;
        for (const [sx0, sx1] of spans) {
          let px0 = u.valToPos(sx0, 'x', true);
          let px1 = u.valToPos(sx1, 'x', true);
          if (!Number.isFinite(px0) || !Number.isFinite(px1)) continue;
          if (px1 < px0) [px0, px1] = [px1, px0];
          if (px1 - px0 < 4 * dpr) {
            const mid = (px0 + px1) / 2;
            px0 = mid - 2 * dpr;
            px1 = mid + 2 * dpr;
          }
          px0 = Math.max(left, px0);
          px1 = Math.min(right, px1);
          if (px1 > px0) ctx.fillRect(px0, yPos, px1 - px0, barH);
        }
      }
    }

    ctx.font = `600 ${fontSize}px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace`;
    const drawEdgePills = (edge) => {
      const pills = [];
      for (const item of list) {
        const info = edge === 'top' ? item.over : item.under;
        if (!info) continue;
        const val = edge === 'top' ? info.peak : info.trough;
        const anchorX = u.valToPos(edge === 'top' ? info.peakX : info.troughX, 'x', true);
        const arrow = edge === 'top' ? '▲' : '▼';
        const unitPart = item.s.unit ? ` ${item.s.unit}` : '';
        const text = `${arrow} ${item.s.label} ${val.toFixed(item.s.decimals)}${unitPart}`;
        const tw = typeof ctx.measureText === 'function' ? ctx.measureText(text).width : text.length * fontSize * 0.62;
        const w = Math.ceil(tw + padX * 2);
        const desiredX = Number.isFinite(anchorX) ? anchorX - w / 2 : left + gap;
        pills.push({ text, color: item.s.color, w, desiredX });
      }
      if (!pills.length) return;
      pills.sort((a, b) => a.desiredX - b.desiredX);
      const y = edge === 'top' ? top + barH + gap : bottom - barH - gap - pillH;
      let cursorX = left + gap;
      for (const p of pills) {
        const maxX = Math.max(left + gap, right - gap - p.w);
        let x = clamp(p.desiredX, cursorX, maxX);
        if (x + p.w > right - gap) x = maxX;
        cursorX = x + p.w + gap;

        ctx.fillStyle = 'rgba(20,22,26,0.9)';
        ctx.strokeStyle = p.color;
        ctx.lineWidth = Math.max(1, dpr);
        ctx.beginPath();
        if (typeof ctx.roundRect === 'function') ctx.roundRect(x, y, p.w, pillH, radius);
        else ctx.rect(x, y, p.w, pillH);
        ctx.fill();
        ctx.stroke();

        ctx.fillStyle = '#f1f5f9';
        ctx.textAlign = 'left';
        ctx.textBaseline = 'middle';
        ctx.fillText(p.text, x + padX, y + pillH / 2);
      }
    };
    drawEdgePills('top');
    drawEdgePills('bottom');
    ctx.restore();
  }

  _handleTapPick(sub, clientX, pointerType) {
    const chart = sub?.chart;
    if (!chart) return;
    const rect = chart.over.getBoundingClientRect();
    const relX = clamp(clientX - rect.left, 0, Math.max(0, rect.width - 1));
    const xVal = chart.posToVal(relX, 'x');

    // 1. Check pickable markers first
    const span = Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin);
    const threshold = pickThreshold(span);
    let best = null;
    for (const marker of this.config.markers) {
      if (!marker.pickable) continue;
      this._iterMarkerEvents(marker.id, this._viewA, this._viewB, (ev, idx) => {
        const x = (ev.tUs - this._captureT0Us) * 1e-6;
        const d = Math.abs(x - xVal);
        if (d < (best ? best.d : threshold)) {
          best = { markerId: marker.id, idx, event: ev, d };
        }
      });
    }
    if (best) {
      this.onMarkerPick?.({ markerId: best.markerId, idx: best.idx, event: best.event });
    }

    // 2. On touch, pin the mobile inspection header bar so readout is never under a finger
    if (pointerType !== 'mouse') {
      this.pinInspectAtClientX(sub, clientX);
    }
  }

  pinInspectAtClientX(sub, clientX) {
    const targetSub = sub || this._subplots.find((s) => !s.el.hidden && s.chart);
    if (!targetSub?.chart) return null;
    const rect = targetSub.chart.over.getBoundingClientRect();
    const left = clamp(clientX - rect.left, 0, Math.max(0, rect.width - 1));
    targetSub.chart.setCursor({ left, top: Math.max(1, rect.height / 2) });
    const idx = targetSub.chart.cursor?.idx;
    if (idx == null || !targetSub.chart.data?.[0] || idx >= targetSub.chart.data[0].length) return null;
    this._pinnedInspect = { idx, tSec: targetSub.chart.data[0][idx] };
    this._renderPinnedInspect(idx);
    this.onInspectChange?.(this._pinnedInspect);
    return this._pinnedInspect;
  }

  clearPinnedInspect() {
    this._pinnedInspect = null;
    if (this._inspectBarEl) this._inspectBarEl.hidden = true;
    this._clearCursor();
    this.onInspectChange?.(null);
  }

  _collectInspection(idx) {
    const firstSub = this._subplots.find((s) => !s.el.hidden && s.chart?.data?.[0]?.length > idx);
    if (!firstSub) return null;
    const tSec = firstSub.chart.data[0][idx];
    if (!Number.isFinite(tSec)) return null;
    const timeLabel = this.config.timeline.xMode === 'wallClock'
      ? fmtWallClock(this._captureT0Us + tSec * 1e6)
      : `${fmtClock(tSec)} (${tSec.toFixed(3)} s)`;

    const items = [];
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      sub.series.forEach((s, sIdx) => {
        if (!this.isSeriesVisible(s.id)) return;
        const rawVal = sub.chart.data[sIdx + 1]?.[idx];
        const val = rawVal === null ? NaN : rawVal;
        const minVal = this._lastSeries?.yMinById?.get(s.id)?.[idx];
        const maxVal = this._lastSeries?.yMaxById?.get(s.id)?.[idx];
        items.push({
          series: s,
          val,
          minVal,
          maxVal,
          text: formatSeriesValue(s, val, minVal, maxVal),
        });
      });
    }
    return { idx, tSec, timeLabel, items };
  }

  _renderPinnedInspect(idx) {
    if (!this._inspectBarEl) return;
    const info = this._collectInspection(idx);
    if (!info) {
      this._inspectBarEl.hidden = true;
      return;
    }
    this._inspectBarEl.hidden = false;
    const timeEl = document.createElement('span');
    timeEl.className = 'tsg-inspect-time';
    timeEl.textContent = info.timeLabel;

    const valsEl = document.createElement('span');
    valsEl.className = 'tsg-inspect-vals';
    for (const item of info.items) {
      const sp = document.createElement('span');
      sp.className = 'tsg-inspect-item';
      const dot = document.createElement('span');
      dot.className = 'tsg-dot';
      dot.style.background = item.series.color;
      sp.append(dot, document.createTextNode(`${item.series.label}: ${item.text}`));
      valsEl.appendChild(sp);
    }

    const closeBtn = document.createElement('button');
    closeBtn.type = 'button';
    closeBtn.className = 'tsg-inspect-close';
    closeBtn.ariaLabel = 'Close inspection';
    closeBtn.textContent = '×';
    closeBtn.addEventListener('click', () => this.clearPinnedInspect());

    this._inspectBarEl.replaceChildren(timeEl, valsEl, closeBtn);
  }

  _wireGapHover(plotAreaEl, signal) {
    plotAreaEl.addEventListener('pointermove', (e) => {
      if (e.pointerType !== 'mouse') return;
      this._lastPointer = { x: e.clientX, y: e.clientY };
      if (e.target?.closest?.('.u-over')) return;
      const shown = this._subplots.filter((s) => !s.el.hidden && s.chart.over.offsetParent !== null);
      if (!shown.length) return;
      let best = null;
      let bestDist = Infinity;
      for (const s of shown) {
        const r = s.chart.over.getBoundingClientRect();
        const d = e.clientY < r.top ? r.top - e.clientY : (e.clientY > r.bottom ? e.clientY - r.bottom : 0);
        if (d < bestDist) { bestDist = d; best = { chart: s.chart, rect: r }; }
      }
      if (!best) return;
      const left = Math.max(0, Math.min(e.clientX - best.rect.left, best.rect.width - 1));
      const top = Math.max(0, Math.min(e.clientY - best.rect.top, best.rect.height - 1));
      best.chart.setCursor({ left, top });
    }, { signal });

    plotAreaEl.addEventListener('pointerleave', () => {
      if (!this._pinnedInspect) this._clearCursor();
    }, { signal });
  }

  _clearCursor() {
    this._lastPointer = null;
    for (const s of this._subplots) {
      if (!s.el.hidden && s.chart.over.offsetParent !== null) {
        s.chart.setCursor({ left: -10, top: -10 });
      }
    }
    if (this._tooltipEl) this._tooltipEl.hidden = true;
  }

  _referenceSubplot(target) {
    const chartEl = target?.closest?.('.tsg-chart');
    if (chartEl) {
      const match = this._subplots.find((s) => s.el === chartEl && !s.el.hidden && s.chart);
      if (match) return match;
    }
    return this._subplots.find((s) => !s.el.hidden && s.chart) || null;
  }

  _wirePlotInteraction(plotAreaEl, signal) {
    const pointers = new Map();
    let tracking = false;
    let gesture = 'undecided'; // 'undecided' | 'pan' | 'scroll' | 'pinch'
    let downSub = null;
    let lastClientX = 0;
    let lastClientY = 0;
    let downClientX = 0;
    let downClientY = 0;
    let prevDist = 0;
    let prevMidX = 0;
    let longPressTimer = null;

    if (plotAreaEl?.style) plotAreaEl.style.touchAction = 'none';

    const clearLongPress = () => {
      if (longPressTimer) {
        clearTimeout(longPressTimer);
        longPressTimer = null;
      }
    };

    const spread = () => {
      const [a, b] = [...pointers.values()];
      return {
        dist: Math.hypot(a.x - b.x, a.y - b.y),
        midX: (a.x + b.x) / 2,
      };
    };

    plotAreaEl.addEventListener('touchstart', (e) => {
      if (e.target?.closest?.('.tsg-splitter')) return;
      if (e.touches && e.touches.length >= 2) e.preventDefault();
    }, { passive: false, signal });

    plotAreaEl.addEventListener('touchmove', (e) => {
      if (e.target?.closest?.('.tsg-splitter')) return;
      if (gesture === 'pan' || gesture === 'pinch' || (e.touches && e.touches.length >= 2)) {
        e.preventDefault();
      }
    }, { passive: false, signal });

    plotAreaEl.addEventListener('pointerdown', (e) => {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      if (e.target?.closest?.('.tsg-splitter')) return;
      const ref = this._referenceSubplot(e.target);
      if (!ref) return;

      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY, type: e.pointerType });
      try { plotAreaEl.setPointerCapture?.(e.pointerId); } catch {}

      if (pointers.size === 1) {
        tracking = true;
        gesture = 'undecided';
        downSub = ref;
        lastClientX = e.clientX;
        lastClientY = e.clientY;
        downClientX = e.clientX;
        downClientY = e.clientY;
        prevDist = 0;
        if (e.pointerType !== 'mouse') {
          clearLongPress();
          longPressTimer = setTimeout(() => {
            longPressTimer = null;
            if (tracking && gesture === 'undecided') {
              this.pinInspectAtClientX(downSub, downClientX);
            }
          }, 340);
        }
      } else if (pointers.size === 2) {
        clearLongPress();
        tracking = false;
        gesture = 'pinch';
        downSub = null;
        this._clearCursor();
        const s = spread();
        prevDist = s.dist;
        prevMidX = s.midX;
      }
      if (e.pointerType === 'mouse' || pointers.size >= 2) e.preventDefault();
    }, { signal });

    if (typeof window !== 'undefined') {
      window.addEventListener('pointermove', (e) => {
        const p = pointers.get(e.pointerId);
        if (!p) return;
        p.x = e.clientX;
        p.y = e.clientY;
        const ref = this._referenceSubplot(null);
        if (!ref) return;
        const chart = ref.chart;
        const rect = chart.over.getBoundingClientRect();
        if (!(rect.width > 0)) return;

        if (pointers.size >= 2) {
          const { dist, midX } = spread();
          if (dist >= MIN_PINCH_DIST_PX && prevDist >= MIN_PINCH_DIST_PX) {
            const prevMidFrac = (prevMidX - rect.left) / rect.width;
            const curMidFrac = (midX - rect.left) / rect.width;
            this._applyPinch(prevMidFrac, curMidFrac, prevDist, dist);
            prevDist = dist;
            prevMidX = midX;
          } else if (prevDist < MIN_PINCH_DIST_PX && dist >= MIN_PINCH_DIST_PX) {
            prevDist = dist;
            prevMidX = midX;
          }
          return;
        }
        if (!tracking) return;

        const dx = e.clientX - downClientX;
        const dy = e.clientY - downClientY;
        if (gesture === 'undecided') {
          const canScrollY = e.pointerType !== 'mouse'
            && plotAreaEl.scrollHeight > plotAreaEl.clientHeight + 4;
          gesture = classifyTouchGesture(dx, dy, 1, { thresholdPx: DRAG_PX_THRESHOLD, canScrollY });
          if (gesture === 'undecided') return;
          clearLongPress();
        }
        if (gesture === 'scroll') {
          plotAreaEl.scrollTop -= (e.clientY - lastClientY);
          lastClientY = e.clientY;
          return;
        }
        const curVal = chart.posToVal(e.clientX - rect.left, 'x');
        const prevVal = chart.posToVal(lastClientX - rect.left, 'x');
        this._panBy(prevVal - curVal);
        lastClientX = e.clientX;
        lastClientY = e.clientY;
      }, { signal });

      const release = (e) => {
        if (!pointers.delete(e.pointerId)) return;
        clearLongPress();
        if (pointers.size === 1) {
          const [rest] = [...pointers.values()];
          tracking = true;
          gesture = 'pan';
          downSub = null;
          lastClientX = rest.x;
          lastClientY = rest.y;
          downClientX = rest.x;
          downClientY = rest.y;
          prevDist = 0;
          return;
        }
        if (pointers.size > 1) return;
        const wasTracking = tracking;
        const wasTap = gesture === 'undecided';
        const tapSub = downSub;
        tracking = false;
        gesture = 'undecided';
        downSub = null;
        prevDist = 0;
        if (wasTracking && wasTap && tapSub) {
          this._handleTapPick(tapSub, e.clientX, e.pointerType);
        }
        if (e.pointerType !== 'mouse' && !this._pinnedInspect) this._clearCursor();
      };
      window.addEventListener('pointerup', release, { signal });
      window.addEventListener('pointercancel', release, { signal });
    }

    plotAreaEl.addEventListener('wheel', (e) => {
      if (e.target?.closest?.('.tsg-splitter')) return;
      const ref = this._referenceSubplot(e.target);
      if (!ref) return;
      e.preventDefault();
      const chart = ref.chart;
      const rect = chart.over.getBoundingClientRect();
      const anchor = chart.posToVal(e.clientX - rect.left, 'x');
      this._zoomAround(anchor, e.deltaY > 0 ? ZOOM_FACTOR : 1 / ZOOM_FACTOR);
    }, { passive: false, signal });
  }

  _panBy(deltaSeconds) {
    if (this.live && !this.config.timeline.allowUnlockOnPan) return;
    this._xMin += deltaSeconds;
    this._xMax += deltaSeconds;
    this._applyXRange();
  }

  _applyPinch(prevMidFrac, curMidFrac, prevDist, curDist) {
    const next = computePinchRange({
      xMin: this._xMin,
      xMax: this._xMax,
      live: this.live,
      prevMidFrac,
      curMidFrac,
      prevDist,
      curDist,
      minSpan: this.config.timeline.minSpanSec,
      maxSpan: this.config.timeline.maxSpanSec,
    });
    if (!next) return;
    this._xMin = next.xMin;
    this._xMax = next.xMax;
    this.windowSeconds = next.spanSeconds;
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(next.spanSeconds);
    this._notifyViewChange();
  }

  _zoomAround(anchor, factor) {
    const minS = this.config.timeline.minSpanSec;
    const maxS = this.config.timeline.maxSpanSec;
    const curSpan = Math.max(minS, this._xMax - this._xMin);
    const newSpan = clamp(curSpan * factor, minS, maxS);
    if (this.live) {
      this.windowSeconds = newSpan;
      this._xMin = this._xMax - newSpan;
    } else {
      const effFactor = newSpan / curSpan;
      const min = anchor - (anchor - this._xMin) * effFactor;
      this._xMin = min;
      this._xMax = min + newSpan;
      this.windowSeconds = newSpan;
    }
    this.dirty = true;
    this._applyXScales();
    this.onWindowChange?.(newSpan);
    this._notifyViewChange();
  }

  _applyXRange() {
    if (this.live) {
      this.live = false;
      this.onLiveChange?.(false);
    }
    this.dirty = true;
    this._applyXScales();
    this._notifyViewChange();
  }

  _notifyViewChange() {
    const fromUs = Math.max(0, Math.floor(this._captureT0Us + this._xMin * 1e6));
    const toUs = Math.max(0, Math.ceil(this._captureT0Us + this._xMax * 1e6));
    const plotPx = this._shownWidth() || this.lastView?.plotPx || 600;
    if (toUs > fromUs) {
      this.lastView = { a: fromUs, b: toUs, plotPx };
    }
    this.onViewChange?.({
      xMin: this._xMin,
      xMax: this._xMax,
      spanSeconds: Math.max(0, this._xMax - this._xMin),
      live: this.live,
      fromUs,
      toUs,
    });
  }

  _onSetCursor(u) {
    const idx = u.cursor.idx;
    if (this._pinnedInspect) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    if (idx == null || !this._lastSeries?.xs?.length) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const info = this._collectInspection(idx);
    if (!info || !this._tooltipEl) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const lines = [`Timestamp: ${info.timeLabel}`];
    for (const item of info.items) {
      lines.push(`${item.series.label}: ${item.text}`);
    }
    if (typeof this.config.formatTooltipFooter === 'function') {
      const extra = this.config.formatTooltipFooter({
        tSec: info.tSec,
        tUs: this._captureT0Us + info.tSec * 1e6,
        items: info.items,
        dataSource: this.dataSource,
      });
      if (Array.isArray(extra)) lines.push(...extra.filter(Boolean));
      else if (typeof extra === 'string' && extra) lines.push(extra);
    }

    this._tooltipEl.hidden = false;
    this._tooltipEl.innerHTML = lines.join('<br>');

    const rect = u.over.getBoundingClientRect();
    const ptr = this._lastPointer;
    const sx = typeof window !== 'undefined' ? window.scrollX : 0;
    const sy = typeof window !== 'undefined' ? window.scrollY : 0;
    const anchorX = sx + (ptr ? ptr.x : rect.left + (u.cursor.left ?? 0));
    const anchorY = sy + (ptr ? ptr.y : rect.top + (u.cursor.top ?? 0));

    const GAP = 12;
    const MARGIN = 2;
    const w = this._tooltipEl.offsetWidth || 160;
    const h = this._tooltipEl.offsetHeight || 60;
    const viewRight = sx + (document.documentElement?.clientWidth || 1024);
    const viewBottom = sy + (document.documentElement?.clientHeight || 768);

    let x = anchorX + GAP;
    if (x + w > viewRight - MARGIN) x = anchorX - GAP - w;
    x = Math.max(sx + MARGIN, Math.min(x, viewRight - MARGIN - w));

    let y = anchorY + GAP;
    if (y + h > viewBottom - MARGIN) y = anchorY - GAP - h;
    y = Math.max(sy + MARGIN, Math.min(y, viewBottom - MARGIN - h));

    this._tooltipEl.style.left = `${x}px`;
    this._tooltipEl.style.top = `${y}px`;
  }

  destroy() {
    this._ro?.disconnect?.();
    this._ro = null;
    this._gapAc?.abort();
    this._teardownSubplots();
    this._tooltipEl?.remove?.();
    this._tooltipEl = null;
  }
}
