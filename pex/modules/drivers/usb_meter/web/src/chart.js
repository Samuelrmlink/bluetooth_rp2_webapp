// Schema-driven adaptive multi-subplot uPlot 1.6.32 chart group.
//
// - Dynamically builds Voltage / Current / Power / Temp / Aux subplots from the
//   active meter's `channels[]` schema (meter_abi.h)
// - Uses t0-anchored buildSeries() merging live ring + history cache (live beats history)
// - Breaks lines cleanly on gaps via withGaps() (NaN -> null)
// - Renders km003c_rp2_webapp diagonal canvas-pattern coverage bands (`loading…` / `no data`)
// - Exact original hover tooltip (`Timestamp: h:mm:ss.mmm (83.456 s)`, VBUS, IBUS, Energy)
// - Linked crosshair, PD/USB markers, drag pan, wheel/pinch zoom, and draggable splitters.

import uPlot from './vendor/uplot.js';
import { buildSeries, energyAt } from './log/view.js';
import { AXIS_META, METER_AXIS } from './protocol.js';
import { makeSplitter, clamp } from './host-deps.js';

export const WINDOW_OPTIONS = Object.freeze([
  1, 2, 5, 10, 15, 30,
  60, 120, 300, 600, 900, 1800,
  3600, 7200, 10800, 18000, 28800, 43200, 86400,
]);

export const WINDOW_LABELS = Object.freeze([
  '1s', '2s', '5s', '10s', '15s', '30s',
  '1m', '2m', '5m', '10m', '15m', '30m',
  '1h', '2h', '3h', '5h', '8h', '12h', '24h',
]);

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

// Formats seconds as `h:mm:ss.mmm` (negative prefixed with `−`).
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

const AXIS_ORDER = [
  METER_AXIS.VOLT,
  METER_AXIS.CURR,
  METER_AXIS.POWER,
  METER_AXIS.TEMP,
  METER_AXIS.OTHER,
];

const AXIS_STROKE = '#b8bcc4';
const GRID_STROKE = 'rgba(255,255,255,0.09)';
const TICK_STROKE = 'rgba(255,255,255,0.18)';
const TITLE_HEIGHT = 27;
const MIN_SUBPLOT_PX = 84;
const DRAG_PX_THRESHOLD = 4;
const ZOOM_FACTOR = 1.15;
export const MIN_SPAN_SECONDS = 0.05;
export const MAX_SPAN_SECONDS = 86400;
const MIN_PINCH_DIST_PX = 8;

const COLOR_PD_MSG = 'rgba(242,242,242,1)';
const COLOR_PD_CONNECT = 'rgba(102,230,140,1)';
const COLOR_PD_DISCONNECT = 'rgba(255,89,77,1)';
const COLOR_PD_RESET = 'rgba(255,128,0,1)';
const COLOR_PD_SELECTED = 'rgba(255,217,51,1)';
const COLOR_USB = 'rgba(115,166,242,1)';
const COLOR_USB_SELECTED = 'rgba(255,64,51,1)';

function axisStyle(extra) {
  return {
    stroke: AXIS_STROKE,
    grid: { stroke: GRID_STROKE, width: 1 },
    ticks: { stroke: TICK_STROKE, width: 1 },
    ...extra,
  };
}

function axisPad(lo, hi) {
  if (!Number.isFinite(lo) || !Number.isFinite(hi)) return [0, 1];
  if (lo === hi) {
    const pad = Math.abs(lo) * 0.05 || 0.1;
    return [lo - pad, hi + pad];
  }
  const pad = (hi - lo) * 0.08;
  return [lo - pad, hi + pad];
}

function pickThreshold(spanSeconds) {
  return Math.max(spanSeconds * 0.02, 0.02);
}

// Pure helper: smooth affine 2-finger pinch zoom + pan around midpoint.
// When `live === true`, keeps the viewport right-anchored in Live mode.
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

// Pure helper: resolves a subplot's effective Y-axis [min, max] from its limit config.
export function resolveAxisYRange(limit, dataLo, dataHi, currentRange = [0, 1]) {
  const autoRange = (Number.isFinite(dataLo) && Number.isFinite(dataHi))
    ? axisPad(dataLo, dataHi)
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

// Pure helper: detects points above yMax (`over`) or below yMin (`under`) and contiguous X spans.
export function detectOffscreenClipping(xs, ys, yMin, yMax) {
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
    if (v > yMax) {
      overCount++;
      if (v > overPeak) {
        overPeak = v;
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
    if (v < yMin) {
      underCount++;
      if (v < underTrough) {
        underTrough = v;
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

// Pure helper: groups any meter's channels[] schema into ordered subplot specs.
export function buildAxisGroups(channels, { includeComputedPower = false } = {}) {
  const list = Array.isArray(channels) ? channels : [];
  const byAxis = new Map();
  let hasVolt = false;
  let hasCurr = false;
  let hasPower = false;

  list.forEach((ch, idx) => {
    const axis = ch.axis ?? METER_AXIS.OTHER;
    if (axis === METER_AXIS.VOLT) hasVolt = true;
    if (axis === METER_AXIS.CURR) hasCurr = true;
    if (axis === METER_AXIS.POWER) hasPower = true;
    if (!byAxis.has(axis)) byAxis.set(axis, []);
    byAxis.get(axis).push({
      chIdx: idx,
      id: ch.id,
      label: ch.label,
      unit: ch.unit,
      decimals: ch.decimals ?? 3,
      color: ch.color || '#40cce8',
      defaultOn: !!ch.defaultOn,
    });
  });

  if (includeComputedPower && hasVolt && hasCurr && !hasPower) {
    byAxis.set(METER_AXIS.POWER, [{
      chIdx: -1,
      id: 'power_calc',
      label: 'Power',
      unit: 'W',
      decimals: 3,
      color: '#3f95e0',
      defaultOn: true,
    }]);
  }

  const groups = [];
  for (const axis of AXIS_ORDER) {
    const chs = byAxis.get(axis);
    if (!chs || !chs.length) continue;
    const meta = AXIS_META[axis] || AXIS_META[METER_AXIS.OTHER];
    const unit = chs[0].unit || meta.unit;
    groups.push({
      axis,
      key: meta.key,
      title: meta.title,
      unit,
      lockLabel: meta.lockLabel,
      channels: chs,
    });
  }
  return groups;
}

export class AdaptiveChartGroup {
  constructor(plotAreaEl, { onEventPick = null, onLiveChange = null, onViewChange = null, onWindowChange = null } = {}) {
    this._plotArea = plotAreaEl;
    this.onEventPick = onEventPick;
    this.onLiveChange = onLiveChange;
    this.onViewChange = onViewChange;
    this.onWindowChange = onWindowChange;

    this.dirty = true;
    this.live = true;
    this.windowSeconds = 10;
    this.pdVisible = false;
    this.includeComputedPower = false;
    this.selectedPd = -1;
    this.selectedUsb = -1;

    // Optional history / coverage-band / hole providers set by graph-win.js
    this.histProvider = null;
    this.bandsProvider = null;
    this.holesProvider = null;
    this.lastView = null;

    this._channels = [];
    this._schemaSig = '';
    this._visibleById = new Map();
    this._yLimitsByAxis = new Map();
    this._subplots = [];
    this._splitters = [];
    this._ac = null;

    this._ring = null;
    this._pdRing = null;
    this._usbRing = null;
    this._histChunks = [];
    this._bands = [];
    this._bandPatterns = new Map();
    this._captureT0Us = 0;
    this._tNow = 0;
    this._xMin = 0;
    this._xMax = 10;
    this._viewA = 0;
    this._viewB = 0;
    this._pdFirstDraw = 0;
    this._pdLastExcl = 0;
    this._lastPointer = null;

    this._syncKey = `um-plot-sync-${Math.random().toString(36).slice(2)}`;
    this._sync = { key: this._syncKey };

    this._tooltipEl = document.createElement('div');
    this._tooltipEl.className = 'um-tooltip';
    this._tooltipEl.hidden = true;
    document.body.appendChild(this._tooltipEl);

    this._gapAc = new AbortController();
    this._wireGapHover(plotAreaEl, this._gapAc.signal);
    this._wirePlotInteraction(plotAreaEl, this._gapAc.signal);
  }

  get subplots() { return this._subplots; }
  get channels() { return this._channels; }
  get xMin() { return this._xMin; }
  get xMax() { return this._xMax; }

  isChannelVisible(id) {
    if (this._visibleById.has(id)) return !!this._visibleById.get(id);
    const ch = this._channels.find((c) => c.id === id);
    return ch ? !!ch.defaultOn : true;
  }

  getAxisLimit(axisKey) {
    const lim = this._yLimitsByAxis.get(axisKey);
    if (!lim) return { mode: 'auto', min: null, max: null };
    return { mode: lim.mode, min: lim.min, max: lim.max };
  }

  setAxisLimit(axisKey, spec) {
    if (!axisKey) return false;
    if (!spec || spec.mode === 'auto') {
      this._yLimitsByAxis.delete(axisKey);
      this.dirty = true;
      return true;
    }
    if (spec.mode === 'lock') {
      const sub = this._subplots.find((s) => s.group.key === axisKey);
      const min = Number.isFinite(Number(spec.min)) && spec.min !== null && spec.min !== ''
        ? Number(spec.min)
        : (sub?.yRange ? sub.yRange[0] : null);
      const max = Number.isFinite(Number(spec.max)) && spec.max !== null && spec.max !== ''
        ? Number(spec.max)
        : (sub?.yRange ? sub.yRange[1] : null);
      this._yLimitsByAxis.set(axisKey, { mode: 'lock', min, max });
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
      this._yLimitsByAxis.delete(axisKey);
      this.dirty = true;
      return true;
    }
    if (min !== null && max !== null && max <= min) {
      return false;
    }
    this._yLimitsByAxis.set(axisKey, { mode: 'manual', min, max });
    this.dirty = true;
    return true;
  }

  resetAllAxisLimits() {
    this._yLimitsByAxis.clear();
    this.dirty = true;
  }

  hasCustomLimits() {
    for (const lim of this._yLimitsByAxis.values()) {
      if (lim && lim.mode !== 'auto') return true;
    }
    return false;
  }

  isAxisLocked(axisKey) {
    return this.getAxisLimit(axisKey).mode !== 'auto';
  }

  setSchema(channels, { includeComputedPower = this.includeComputedPower, force = false } = {}) {
    this.includeComputedPower = !!includeComputedPower;
    const groups = buildAxisGroups(channels, { includeComputedPower: this.includeComputedPower });
    const sig = JSON.stringify(groups.map((g) => [g.key, g.channels.map((c) => [c.id, c.color, c.unit])]));
    if (!force && sig === this._schemaSig && this._subplots.length === groups.length) return false;

    this._schemaSig = sig;
    this._channels = Array.isArray(channels) ? channels : [];
    for (const g of groups) {
      for (const ch of g.channels) {
        if (!this._visibleById.has(ch.id)) this._visibleById.set(ch.id, ch.defaultOn);
      }
    }
    this._rebuildSubplots(groups);
    this.dirty = true;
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
    this._plotArea.replaceChildren();
  }

  _rebuildSubplots(groups) {
    this._teardownSubplots();
    if (!groups.length) return;
    this._ac = new AbortController();
    const sig = this._ac.signal;

    groups.forEach((group, idx) => {
      if (idx > 0) {
        const handle = document.createElement('div');
        handle.className = 'um-splitter-vc';
        handle.title = 'Drag to resize subplots';
        this._plotArea.appendChild(handle);
        const topIdx = idx - 1;
        const botIdx = idx;
        let topH0 = 0;
        let botH0 = 0;
        const sp = makeSplitter(handle, {
          axis: 'y',
          onStart: () => {
            topH0 = this._subplots[topIdx]?.el.clientHeight || 150;
            botH0 = this._subplots[botIdx]?.el.clientHeight || 150;
          },
          onDrag: (dy) => {
            const total = topH0 + botH0;
            if (total <= MIN_SUBPLOT_PX * 2) return;
            const nextTop = clamp(topH0 + dy, MIN_SUBPLOT_PX, total - MIN_SUBPLOT_PX);
            const nextBot = total - nextTop;
            this._subplots[topIdx].grow = nextTop;
            this._subplots[botIdx].grow = nextBot;
            this._subplots[topIdx].el.style.flex = `${nextTop} 1 0`;
            this._subplots[botIdx].el.style.flex = `${nextBot} 1 0`;
            this.resize();
          },
          onEnd: () => this.resize(),
        });
        this._splitters.push(sp);
      }

      const el = document.createElement('div');
      el.className = 'um-chart';
      el.dataset.axis = group.key;
      el.style.flex = '1 1 0';
      this._plotArea.appendChild(el);

      const drawMarkers = idx === 0;
      const sub = {
        group,
        el,
        chart: null,
        yRange: group.axis === METER_AXIS.CURR ? [-0.1, 0.1] : [0, 1],
        offscreen: [],
        grow: 1,
      };
      const chart = new uPlot(this._mkOpts(el, group, drawMarkers, sub), this._emptyData(group.channels.length), el);
      if (chart.over?.style) chart.over.style.touchAction = 'none';
      sub.chart = chart;
      this._subplots.push(sub);
    });

    this._syncHiddenSubplots();
    this.resize();
  }

  _emptyData(nSeries) {
    const d = [[]];
    for (let i = 0; i < nSeries; i++) d.push([]);
    return d;
  }

  _mkOpts(el, group, drawMarkers, sub) {
    const series = [{}];
    for (const ch of group.channels) {
      series.push({
        label: ch.label,
        stroke: ch.color,
        width: 1.25,
        points: { show: false },
        show: this.isChannelVisible(ch.id),
      });
    }
    const hooks = {
      setCursor: [(u) => this._onSetCursor(u)],
      drawClear: [(u) => this._drawBands(u)],
      draw: [(u) => {
        if (drawMarkers) this._drawMarkers(u);
        this._drawOffscreenIndicators(u, sub);
      }],
    };
    return {
      width: el.clientWidth || 600,
      height: Math.max(60, (el.clientHeight || 220) - TITLE_HEIGHT),
      title: group.title,
      series,
      scales: { x: { time: false } },
      axes: [axisStyle({}), axisStyle({ label: group.unit })],
      cursor: { sync: this._sync, points: { size: 5 } },
      legend: { show: false },
      hooks,
    };
  }

  _syncHiddenSubplots() {
    for (let i = 0; i < this._subplots.length; i++) {
      const sub = this._subplots[i];
      const anyOn = sub.group.channels.some((c) => this.isChannelVisible(c.id));
      sub.el.hidden = !anyOn;
    }
    const handles = this._plotArea.querySelectorAll('.um-splitter-vc');
    handles.forEach((h, idx) => {
      const a = this._subplots[idx];
      const b = this._subplots[idx + 1];
      h.hidden = !a || !b || a.el.hidden || b.el.hidden;
    });
  }

  setChannelVisible(id, visible) {
    this.dirty = true;
    this._visibleById.set(id, !!visible);
    for (const sub of this._subplots) {
      const sIdx = sub.group.channels.findIndex((c) => c.id === id);
      if (sIdx >= 0) {
        sub.chart.setSeries(sIdx + 1, { show: !!visible });
      }
    }
    this._syncHiddenSubplots();
    this.resize();
  }

  setAxisLock(axisKey, locked) {
    this.setAxisLimit(axisKey, locked ? { mode: 'lock' } : { mode: 'auto' });
  }

  setPdVisible(visible) {
    this.dirty = true;
    this.pdVisible = !!visible;
  }

  setSelection(selectedPd, selectedUsb) {
    this.dirty = true;
    this.selectedPd = selectedPd;
    this.selectedUsb = selectedUsb;
  }

  setWindowSeconds(s) {
    const clamped = clamp(Number(s) || 10, MIN_SPAN_SECONDS, MAX_SPAN_SECONDS);
    this.dirty = true;
    this.windowSeconds = clamped;
    if (Number.isFinite(this._xMax)) {
      this._xMin = this._xMax - clamped;
      this._applyXScales();
      if (!this.live) this._notifyViewChange();
    }
    this.onWindowChange?.(clamped);
  }

  setLive(live) {
    this.dirty = true;
    if (!live && this.live && this._subplots.length) {
      const s = this._subplots[0].chart.scales.x;
      if (Number.isFinite(s.min) && Number.isFinite(s.max)) {
        this._xMin = s.min;
        this._xMax = s.max;
      }
    }
    this.live = !!live;
    if (!this.live) this._notifyViewChange();
  }

  showWholeRange(spanSeconds) {
    const span = clamp(spanSeconds > 0 ? spanSeconds : 1, MIN_SPAN_SECONDS, MAX_SPAN_SECONDS);
    this.dirty = true;
    this.live = false;
    this.windowSeconds = span;
    this._xMin = 0;
    this._xMax = span;
    this._applyXScales();
    this.onWindowChange?.(span);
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

  update(ring, captureT0Us, pdRing, usbRing) {
    this._ring = ring;
    this._pdRing = pdRing;
    this._usbRing = usbRing;
    this._captureT0Us = captureT0Us;

    if (!this._subplots.length) return;
    if ((!ring || ring.n === 0) && !this.histProvider) return;
    if (ring && ring.n > 0) this._tNow = ring.tUs[ring.at(ring.n - 1)];
    const tNow = this._tNow;
    if (this.live && !tNow) return;

    if (this.live) {
      this._xMax = (tNow - captureT0Us) * 1e-6;
      this._xMin = this._xMax - this.windowSeconds;
    }

    const a = captureT0Us + this._xMin * 1e6;
    const b = captureT0Us + this._xMax * 1e6;
    this._viewA = a;
    this._viewB = b;

    const plotWidthPx = this._shownWidth() || 600;
    this.lastView = { a, b, plotPx: plotWidthPx };

    const chunks = this.histProvider ? this.histProvider(a, b, plotWidthPx) : [];
    this._histChunks = chunks;
    this._bands = this.bandsProvider ? this.bandsProvider(a, b, plotWidthPx) : [];
    const holes = this.holesProvider ? this.holesProvider() : null;

    const visChIdxs = [];
    for (const sub of this._subplots) {
      for (const ch of sub.group.channels) {
        if (this.isChannelVisible(ch.id)) visChIdxs.push(ch.chIdx);
      }
    }

    const series = buildSeries({
      a,
      b,
      t0Us: captureT0Us,
      plotPx: plotWidthPx,
      channels: visChIdxs,
      nCh: ring?.nCh ?? this._channels.length,
      vbusIdx: ring?.vbusIdx ?? 0,
      ibusIdx: ring?.ibusIdx ?? 1,
      chunks,
      ring,
      breaks: this._bands,
      holes,
    });

    if (pdRing) {
      this._pdFirstDraw = pdRing.lowerBound(a);
      this._pdLastExcl = pdRing.lowerBound(b + 1);
    }

    let blank = null;
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const data = [series.xs];
      let lo = Infinity;
      let hi = -Infinity;
      for (const ch of sub.group.channels) {
        let ys = series.ysMap.get(ch.chIdx);
        if (!ys) {
          if (!blank) blank = new Float64Array(series.xs.length).fill(NaN);
          ys = blank;
        } else if (this.isChannelVisible(ch.id)) {
          ys = withGaps(ys);
        }
        data.push(ys);
        if (this.isChannelVisible(ch.id)) {
          const clo = series.loMap.get(ch.chIdx);
          const chi = series.hiMap.get(ch.chIdx);
          if (clo < lo) lo = clo;
          if (chi > hi) hi = chi;
        }
      }
      sub.yRange = resolveAxisYRange(this.getAxisLimit(sub.group.key), lo, hi, sub.yRange);
      const offscreen = [];
      sub.group.channels.forEach((ch, sIdx) => {
        if (!this.isChannelVisible(ch.id)) return;
        const clip = detectOffscreenClipping(series.xs, data[sIdx + 1], sub.yRange[0], sub.yRange[1]);
        if (clip.over || clip.under) {
          offscreen.push({ ch, over: clip.over, under: clip.under });
        }
      });
      sub.offscreen = offscreen;
      sub.chart.setData(data, false);
      sub.chart.setScale('y', { min: sub.yRange[0], max: sub.yRange[1] });
    }
    this._applyXScales();
  }

  // --- Coverage bands: diagonal canvas patterns ported from km003c_rp2_webapp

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
      const label = band.kind === 'loading' ? 'loading…' : 'no data';
      ctx.font = `${Math.round(11 * dpr)}px system-ui, sans-serif`;
      const w = typeof ctx.measureText === 'function' ? ctx.measureText(label).width : 48;
      if (x1 - x0 > w + 12 * dpr) {
        ctx.fillStyle = band.kind === 'loading' ? 'rgba(254, 240, 138, 0.85)' : 'rgba(203, 213, 225, 0.75)';
        ctx.textAlign = 'center';
        ctx.textBaseline = 'top';
        ctx.fillText(label, (x0 + x1) / 2, top + 4 * dpr);
      }
    }
    ctx.restore();
  }

  _drawMarkers(u) {
    const ctx = u.ctx;
    const t0 = this._captureT0Us;
    const dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    const top = u.bbox.top;
    const bot = u.bbox.top + u.bbox.height;

    const drawLine = (xVal, color, width = 1) => {
      const px = u.valToPos(xVal, 'x', true);
      if (px < u.bbox.left || px > u.bbox.left + u.bbox.width) return;
      ctx.save();
      ctx.strokeStyle = color;
      ctx.lineWidth = dpr * width;
      ctx.beginPath();
      ctx.moveTo(px, top);
      ctx.lineTo(px, bot);
      ctx.stroke();
      ctx.restore();
    };

    if (this._pdRing && this._pdLastExcl > this._pdFirstDraw) {
      for (let i = this._pdFirstDraw; i < this._pdLastExcl; i++) {
        if (i === this.selectedPd) continue;
        const e = this._pdRing.get(i);
        const x = (e.tUs - t0) * 1e-6;
        if (e.kind === 'connect') drawLine(x, COLOR_PD_CONNECT);
        else if (e.kind === 'disconnect') drawLine(x, COLOR_PD_DISCONNECT);
        else if (e.kind === 'hard_reset' || e.kind === 'cable_reset') drawLine(x, COLOR_PD_RESET);
        else if (this.pdVisible) drawLine(x, COLOR_PD_MSG);
      }
    }
    if (this._pdRing && this.selectedPd >= 0 && this.selectedPd < this._pdRing.n) {
      const e = this._pdRing.get(this.selectedPd);
      drawLine((e.tUs - t0) * 1e-6, COLOR_PD_SELECTED, 2);
    }
    if (this._usbRing && this._usbRing.n > 0) {
      for (let i = 0; i < this._usbRing.n; i++) {
        if (i === this.selectedUsb) continue;
        const e = this._usbRing.get(i);
        if (e.tUs < this._viewA || e.tUs > this._viewB) continue;
        drawLine((e.tUs - t0) * 1e-6, COLOR_USB);
      }
    }
    if (this._usbRing && this.selectedUsb >= 0 && this.selectedUsb < this._usbRing.n) {
      const e = this._usbRing.get(this.selectedUsb);
      drawLine((e.tUs - t0) * 1e-6, COLOR_USB_SELECTED, 2);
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

    // 1. 2 px colored highlight bars along top/bottom bbox edges over clipped X spans
    for (const item of list) {
      ctx.fillStyle = item.ch.color;
      if (item.over) {
        for (const [sx0, sx1] of item.over.spans) {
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
          if (px1 > px0) ctx.fillRect(px0, top, px1 - px0, barH);
        }
      }
      if (item.under) {
        for (const [sx0, sx1] of item.under.spans) {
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
          if (px1 > px0) ctx.fillRect(px0, bottom - barH, px1 - px0, barH);
        }
      }
    }

    // 2. Crisp dark pills with 1 px channel-colored border clamped inside plot bbox
    ctx.font = `600 ${fontSize}px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace`;
    const drawEdgePills = (edge) => {
      const pills = [];
      for (const item of list) {
        const info = edge === 'top' ? item.over : item.under;
        if (!info) continue;
        const val = edge === 'top' ? info.peak : info.trough;
        const anchorX = u.valToPos(edge === 'top' ? info.peakX : info.troughX, 'x', true);
        const arrow = edge === 'top' ? '▲' : '▼';
        const unitPart = item.ch.unit ? ` ${item.ch.unit}` : '';
        const text = `${arrow} ${item.ch.label} ${val.toFixed(item.ch.decimals)}${unitPart}`;
        const tw = typeof ctx.measureText === 'function' ? ctx.measureText(text).width : text.length * fontSize * 0.62;
        const w = Math.ceil(tw + padX * 2);
        const desiredX = Number.isFinite(anchorX) ? anchorX - w / 2 : left + gap;
        pills.push({ text, color: item.ch.color, w, desiredX });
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
        if (typeof ctx.roundRect === 'function') {
          ctx.roundRect(x, y, p.w, pillH, radius);
        } else {
          ctx.rect(x, y, p.w, pillH);
        }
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

  _handleClick(chart, clientX) {
    if (!this._pdRing || this._pdRing.n === 0) return;
    const rect = chart.over.getBoundingClientRect();
    const xVal = chart.posToVal(clientX - rect.left, 'x');
    const span = Math.max(MIN_SPAN_SECONDS, this._xMax - this._xMin);
    const threshold = pickThreshold(span);
    let best = -1;
    let bestD = threshold;
    for (let i = this._pdFirstDraw; i < this._pdRing.n; i++) {
      const x = (this._pdRing.timeAt(i) - this._captureT0Us) * 1e-6;
      const d = Math.abs(x - xVal);
      if (d < bestD) { bestD = d; best = i; }
    }
    if (best >= 0) this.onEventPick?.({ isUsb: false, idx: best });
  }

  _wireGapHover(plotAreaEl, signal) {
    plotAreaEl.addEventListener('pointermove', (e) => {
      this._lastPointer = { x: e.clientX, y: e.clientY };
      if (e.pointerType === 'mouse' && e.target.closest && e.target.closest('.u-over')) return;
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

    plotAreaEl.addEventListener('pointerleave', () => this._clearCursor(), { signal });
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
    const chartEl = target?.closest?.('.um-chart');
    if (chartEl) {
      const match = this._subplots.find((s) => s.el === chartEl && !s.el.hidden && s.chart);
      if (match) return match;
    }
    return this._subplots.find((s) => !s.el.hidden && s.chart) || null;
  }

  // Single shared pointer & touch interaction tracker on `_plotArea` so 2-finger
  // pinches spanning Voltage + Current subplots work seamlessly without hijack.
  _wirePlotInteraction(plotAreaEl, signal) {
    const pointers = new Map();
    let tracking = false;
    let dragging = false;
    let downPrimary = false;
    let lastClientX = 0;
    let downClientX = 0;
    let prevDist = 0;
    let prevMidX = 0;

    if (plotAreaEl?.style) plotAreaEl.style.touchAction = 'none';

    const spread = () => {
      const [a, b] = [...pointers.values()];
      return {
        dist: Math.hypot(a.x - b.x, a.y - b.y),
        midX: (a.x + b.x) / 2,
      };
    };

    // Block mobile browser pinch-zoom & overscroll hijack on the plot area.
    plotAreaEl.addEventListener('touchstart', (e) => {
      if (e.target?.closest?.('.um-splitter-vc')) return;
      if (e.touches && e.touches.length >= 2) e.preventDefault();
    }, { passive: false, signal });

    plotAreaEl.addEventListener('touchmove', (e) => {
      if (e.target?.closest?.('.um-splitter-vc')) return;
      e.preventDefault();
    }, { passive: false, signal });

    plotAreaEl.addEventListener('pointerdown', (e) => {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      if (e.target?.closest?.('.um-splitter-vc')) return;
      const ref = this._referenceSubplot(e.target);
      if (!ref) return;

      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      try { plotAreaEl.setPointerCapture(e.pointerId); } catch {}
      if (pointers.size === 1) {
        tracking = true;
        dragging = false;
        downPrimary = ref === this._subplots[0] && !!e.target?.closest?.('.u-over');
        lastClientX = e.clientX;
        downClientX = e.clientX;
        prevDist = 0;
      } else if (pointers.size === 2) {
        tracking = false;
        dragging = false;
        downPrimary = false;
        this._clearCursor();
        const s = spread();
        prevDist = s.dist;
        prevMidX = s.midX;
      }
      e.preventDefault();
    }, { signal });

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
      if (!dragging && Math.abs(e.clientX - downClientX) < DRAG_PX_THRESHOLD) return;
      dragging = true;
      const curVal = chart.posToVal(e.clientX - rect.left, 'x');
      const prevVal = chart.posToVal(lastClientX - rect.left, 'x');
      this._panBy(prevVal - curVal);
      lastClientX = e.clientX;
    }, { signal });

    const release = (e) => {
      if (!pointers.delete(e.pointerId)) return;
      if (pointers.size === 1) {
        const [rest] = [...pointers.values()];
        tracking = true;
        dragging = true;
        downPrimary = false;
        lastClientX = rest.x;
        downClientX = rest.x;
        prevDist = 0;
        return;
      }
      if (pointers.size > 1) return;
      const wasTracking = tracking;
      const wasDragging = dragging;
      const wasPrimary = downPrimary;
      tracking = false;
      dragging = false;
      downPrimary = false;
      prevDist = 0;
      if (wasTracking && !wasDragging && wasPrimary && this._subplots[0]?.chart) {
        this._handleClick(this._subplots[0].chart, e.clientX);
      }
      if (e.pointerType !== 'mouse') this._clearCursor();
    };
    window.addEventListener('pointerup', release, { signal });
    window.addEventListener('pointercancel', release, { signal });

    plotAreaEl.addEventListener('wheel', (e) => {
      if (e.target?.closest?.('.um-splitter-vc')) return;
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
      minSpan: MIN_SPAN_SECONDS,
      maxSpan: MAX_SPAN_SECONDS,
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
    const curSpan = Math.max(MIN_SPAN_SECONDS, this._xMax - this._xMin);
    const newSpan = clamp(curSpan * factor, MIN_SPAN_SECONDS, MAX_SPAN_SECONDS);
    if (this.live) {
      // Stay right-anchored in Live mode instead of forcibly pausing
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
    this.onViewChange?.({
      xMin: this._xMin,
      xMax: this._xMax,
      spanSeconds: Math.max(0, this._xMax - this._xMin),
      live: this.live,
      fromUs: Math.max(0, Math.floor(this._captureT0Us + this._xMin * 1e6)),
      toUs: Math.max(0, Math.ceil(this._captureT0Us + this._xMax * 1e6)),
    });
  }

  // Hover tooltip matching km003c_rp2_webapp:
  //   Timestamp: h:mm:ss.mmm (83.456 s)
  //   VBUS: 5.0000 V
  //   IBUS: +1.0000 A
  //   Energy: 0.123 Wh
  _onSetCursor(u) {
    const idx = u.cursor.idx;
    if (idx == null || (!this._ring || (this._ring.n === 0 && !this._histChunks.length))) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const xs = u.data[0];
    if (!xs || idx >= xs.length) {
      if (this._tooltipEl) this._tooltipEl.hidden = true;
      return;
    }
    const tSec = xs[idx];
    const lines = [`Timestamp: ${fmtClock(tSec)} (${tSec.toFixed(3)} s)`];

    let vbus = NaN;
    let ibus = NaN;
    let hasPowerShown = false;

    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      sub.group.channels.forEach((ch, sIdx) => {
        if (!this.isChannelVisible(ch.id)) return;
        const rawVal = sub.chart.data[sIdx + 1]?.[idx];
        const val = rawVal === null ? NaN : rawVal;
        if (ch.chIdx === this._ring.vbusIdx) vbus = val;
        if (ch.chIdx === this._ring.ibusIdx) ibus = val;
        if (sub.group.axis === METER_AXIS.POWER) hasPowerShown = true;
        const txt = Number.isFinite(val)
          ? `${sub.group.axis === METER_AXIS.CURR && val >= 0 ? '+' : ''}${val.toFixed(ch.decimals)} ${ch.unit}`
          : '--';
        lines.push(`${ch.label}: ${txt}`);
      });
    }
    if (!hasPowerShown && Number.isFinite(vbus) && Number.isFinite(ibus)) {
      lines.push(`Power: ${(vbus * ibus).toFixed(4)} W`);
    }

    const hoverTUs = this._captureT0Us + tSec * 1e6;
    const energyWh = energyAt(hoverTUs, this._ring, this._histChunks) * 1e-9;
    lines.push(Number.isFinite(energyWh) ? `Energy: ${energyWh.toFixed(3)} Wh` : 'Energy: --');

    if (!this._tooltipEl) return;
    this._tooltipEl.hidden = false;
    this._tooltipEl.innerHTML = lines.join('<br>');

    const rect = u.over.getBoundingClientRect();
    const ptr = this._lastPointer;
    const anchorX = window.scrollX + (ptr ? ptr.x : rect.left + (u.cursor.left ?? 0));
    const anchorY = window.scrollY + (ptr ? ptr.y : rect.top + (u.cursor.top ?? 0));

    const GAP = 12;
    const MARGIN = 2;
    const w = this._tooltipEl.offsetWidth;
    const h = this._tooltipEl.offsetHeight;
    const viewLeft = window.scrollX;
    const viewTop = window.scrollY;
    const viewRight = viewLeft + document.documentElement.clientWidth;
    const viewBottom = viewTop + document.documentElement.clientHeight;

    let x = anchorX + GAP;
    if (x + w > viewRight - MARGIN) x = anchorX - GAP - w;
    x = Math.max(viewLeft + MARGIN, Math.min(x, viewRight - MARGIN - w));

    let y = anchorY + GAP;
    if (y + h > viewBottom - MARGIN) y = anchorY - GAP - h;
    y = Math.max(viewTop + MARGIN, Math.min(y, viewBottom - MARGIN - h));

    this._tooltipEl.style.left = `${x}px`;
    this._tooltipEl.style.top = `${y}px`;
  }

  destroy() {
    this._gapAc?.abort();
    this._teardownSubplots();
    this._tooltipEl?.remove();
    this._tooltipEl = null;
  }
}
