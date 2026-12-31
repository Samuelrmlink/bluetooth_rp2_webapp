// LockStepChartGroup: Pure Canvas2D N-plot lock-step chart engine (Zero uPlot, Zero LOD).
import { CanvasPlot, isCoarsePointerDevice, fmtClock, fmtWallClock, nearestIndex } from './canvas-plot.js';
import { buildLiteSeries } from './datasource-lite.js';
import { makeSplitter, clamp } from './splitter.js';
import {
  MIN_SPAN_SECONDS, MAX_SPAN_SECONDS, WINDOW_OPTIONS, WINDOW_LABELS,
  normalizeConfig, addPlotToConfig, removePlotFromConfig, addSeriesToConfig, removeSeriesFromConfig,
} from './config.js';

export { CanvasPlot, fmtClock, fmtWallClock, WINDOW_OPTIONS, WINDOW_LABELS, MIN_SPAN_SECONDS, MAX_SPAN_SECONDS };

const BANDS = {
  loading: ['rgba(239,68,68,.12)', 'rgba(250,204,21,.35)', '#fef08a', 'loading…'],
  refining: ['rgba(56,189,248,.06)', 'rgba(56,189,248,.2)', '#bae6fd', 'refining…'],
  nodata: ['rgba(148,163,184,.07)', 'rgba(148,163,184,.28)', '#cbd5e1', 'no data'],
};
const fin = Number.isFinite, limKey = (p, a, m) => (m ? `${p}:${a}` : p);
const el = (t, p) => Object.assign(document.createElement(t), p);
const clip = (u, fn) => { const { ctx, bbox: b } = u; if (!ctx || b.width <= 0 || b.height <= 0) return; ctx.save(); ctx.beginPath(); ctx.rect(b.left, b.top, b.width, b.height); ctx.clip(); fn(ctx, b, u.dpr || 1); ctx.restore(); };
const stRef = () => (typeof localStorage !== 'undefined' ? localStorage : null);

export const withGaps = (ys) => (ys.some?.(Number.isNaN) ? Array.from(ys, (v) => (Number.isNaN(v) ? null : v)) : ys);

export function formatSeriesValue(s, val, mn = NaN, mx = NaN) {
  if (s?.formatTooltip) return s.formatTooltip(val, mn, mx, s);
  if (!fin(val)) return '--';
  const d = Number.isInteger(s?.decimals) ? s.decimals : 3, rd = Math.min(3, d);
  return `${val.toFixed(d)}${s?.unit ? ` ${s.unit}` : ''}${fin(mn) && fin(mx) && Math.abs(mx - mn) > 1e-6 ? ` (${mn.toFixed(rd)}–${mx.toFixed(rd)})` : ''}`;
}

export const classifyTouchGesture = (dx, dy, ptrs = 1, { thresholdPx = 6, canScrollY = false } = {}) =>
  ptrs >= 2 ? 'pinch' : Math.hypot(dx, dy) < thresholdPx ? 'undecided' : (canScrollY && Math.abs(dy) > Math.abs(dx) * 1.25 ? 'scroll' : 'pan');

export function computePinchRange({ xMin, xMax, live = false, prevMidFrac = 0.5, curMidFrac = 0.5, prevDist = 0, curDist = 0, minSpan = MIN_SPAN_SECONDS, maxSpan = MAX_SPAN_SECONDS }) {
  if (!(prevDist >= 8 && curDist >= 8)) return null;
  const cur = Math.max(minSpan, +xMax - +xMin), next = clamp(cur * (prevDist / curDist), minSpan, maxSpan);
  const nx = live ? xMax - next : (xMin + prevMidFrac * cur) - curMidFrac * next;
  return { xMin: nx, xMax: live ? xMax : nx + next, spanSeconds: next, live: !!live };
}

export function resolveAxisYRange(limit, lo, hi, cur = [0, 1], pad = 0.08) {
  const auto = fin(lo) && fin(hi) ? ((d) => [lo - d, hi + d])((hi - lo) * pad || Math.abs(lo) * 0.05 || 0.1) : (cur?.length === 2 ? [...cur] : [0, 1]);
  if (!limit || limit.mode === 'auto') return auto;
  if (limit.mode === 'lock') return fin(limit.min) && fin(limit.max) && limit.max > limit.min ? [limit.min, limit.max] : (cur?.length === 2 ? [...cur] : auto);
  const hMn = limit.min != null && fin(limit.min), hMx = limit.max != null && fin(limit.max);
  if (hMn && hMx && limit.max > limit.min) return [limit.min, limit.max];
  if (hMn) return [limit.min, auto[1] > limit.min ? auto[1] : limit.min + (Math.abs(limit.min) * 0.1 || 1)];
  if (hMx) return [auto[0] < limit.max ? auto[0] : limit.max - (Math.abs(limit.max) * 0.1 || 1), limit.max];
  return auto;
}

export function detectOffscreenClipping(xs, ys, yMin, yMax, { envMin = null, envMax = null } = {}) {
  if (!xs?.length || !ys?.length || !fin(yMin) || !fin(yMax)) return { over: null, under: null };
  const ov = { e: -Infinity, x: 0, n: 0, on: 0, s: [] }, un = { e: Infinity, x: 0, n: 0, on: 0, s: [] };
  const hit = (st, v, x, b) => { st.n++; if (b) { st.e = v; st.x = x; } st.on ? (st.s[st.s.length - 1][1] = x) : (st.s.push([x, x]), st.on = 1); };
  for (let i = 0, n = Math.min(xs.length, ys.length); i < n; i++) {
    const v = ys[i], x = xs[i];
    if (v == null || !fin(v) || !fin(x)) { ov.on = un.on = 0; continue; }
    const hi = envMax && fin(envMax[i]) ? Math.max(v, envMax[i]) : v, lo = envMin && fin(envMin[i]) ? Math.min(v, envMin[i]) : v;
    hi > yMax ? hit(ov, hi, x, hi > ov.e) : (ov.on = 0);
    lo < yMin ? hit(un, lo, x, lo < un.e) : (un.on = 0);
  }
  return { over: ov.n ? { peak: ov.e, peakX: ov.x, spans: ov.s } : null, under: un.n ? { trough: un.e, troughX: un.x, spans: un.s } : null };
}

export const persistPlotRatios = (k, r, st = stRef()) => { try { if (!k || !st || !r || typeof r !== 'object') return false; st.setItem(`tsgraph.ratios.${k}`, JSON.stringify(r)); return true; } catch { return false; } };
export const loadPlotRatios = (k, st = stRef()) => { try { const p = k && st && JSON.parse(st.getItem(`tsgraph.ratios.${k}`) || 'null'); return p && typeof p === 'object' ? p : null; } catch { return null; } };

export class LockStepChartGroup {
  constructor(plotAreaEl, opts = {}) {
    this._plotArea = plotAreaEl; this._inspectBarEl = opts.inspectBarEl || null;
    this._seriesBuilder = typeof opts.seriesBuilder === 'function' ? opts.seriesBuilder : null;
    for (const k of ['onMarkerPick', 'onLiveChange', 'onViewChange', 'onWindowChange', 'onRatiosChange', 'onInspectChange']) this[k] = opts[k] || null;
    this.config = normalizeConfig(opts.config || {}); this.dataSource = opts.dataSource || null;
    this.dirty = true; this.live = this.config.timeline.liveLock; this.windowSeconds = this.config.timeline.defaultWindowSec; this.lastView = null;
    this._visS = new Map(); this._visM = new Map(); this._selM = new Map(); this._yLim = new Map(); this._ratios = new Map();
    this._hooks = { drawClear: [], drawAxes: [], drawSeries: [], draw: [] };
    this._subplots = []; this._splitters = []; this._bands = [];
    this._lastSeries = this._lastPtr = this._pinned = this._ro = null;
    this._t0Us = this._tNow = this._xMin = this._vA = this._vB = this._lastMs = 0; this._xMax = this.windowSeconds;
    this._sync = { key: `tsg-${Math.random().toString(36).slice(2)}` };
    this._tip = typeof document !== 'undefined' ? document.body?.appendChild?.(el('div', { className: 'tsg-tooltip', hidden: true })) : null;
    this._gapAc = new AbortController();
    if (plotAreaEl) {
      this._wireInteraction(plotAreaEl, this._gapAc.signal);
      if (typeof ResizeObserver === 'function') (this._ro = new ResizeObserver(() => this._subplots.length && this.resize())).observe(plotAreaEl);
    }
    this._applyConfig(this.config, { force: true });
  }

  get subplots() { return this._subplots; }
  get xMin() { return this._xMin; }
  get xMax() { return this._xMax; }
  get liveLock() { return this.live; }

  addDrawHook(st, fn) {
    if (!this._hooks[st] || typeof fn !== 'function') return () => {};
    this._hooks[st].push(fn);
    const offs = this._subplots.map((sub) => sub.chart.addHook(st, (u) => fn(u, sub)));
    this.dirty = true;
    return () => { const i = this._hooks[st].indexOf(fn); if (i >= 0) this._hooks[st].splice(i, 1); offs.forEach((o) => o()); this.dirty = true; };
  }

  setDataSource(ds) { this.dataSource = ds || null; this.dirty = true; }
  setConfig(raw, { force = false } = {}) {
    const chg = this._applyConfig(normalizeConfig(raw || {}), { force }); this.dirty = true;
    if (chg) { this._applyXScales(); if (this.dataSource && this._subplots.length) this.update({ force: true }); }
    return chg;
  }

  _applyConfig(next, { force = false } = {}) {
    const sig = JSON.stringify([next.plots.map((p) => [p.id, p.label, p.sharedAxis, p.axes.map((a) => [a.id, a.side, a.label, a.unit, a.color])]), next.series.map((s) => [s.id, s.plotId, s.axisId, s.color, s.width, s.unit])]);
    this.config = next;
    for (const s of next.series) if (!this._visS.has(s.id)) this._visS.set(s.id, s.defaultOn);
    for (const m of next.markers) if (!this._visM.has(m.id)) this._visM.set(m.id, m.defaultOn);
    const saved = next.timeline.persistKey ? loadPlotRatios(next.timeline.persistKey) : null;
    for (const p of next.plots) {
      if (!this._ratios.has(p.id)) this._ratios.set(p.id, +saved?.[p.id] > 0 ? +saved[p.id] : p.heightRatio);
      for (const ax of p.axes) {
        const key = limKey(p.id, ax.id, p.axes.length > 1);
        if (!this._yLim.has(key)) {
          const carry = this._yLim.get(ax.id) || [...this._yLim].find(([k]) => k.endsWith(`:${ax.id}`))?.[1] || (ax.limit?.mode !== 'auto' ? ax.limit : null);
          if (carry) this._yLim.set(key, { ...carry });
        }
      }
    }
    if (!force && sig === this._sig && this._subplots.length === next.plots.length) return false;
    this._sig = sig; this._rebuildSubplots(); return true;
  }

  addPlot(s) { this.setConfig(addPlotToConfig(this.config, s), { force: true }); }
  removePlot(id) { this._ratios.delete(String(id)); this.setConfig(removePlotFromConfig(this.config, id), { force: true }); }
  addSeries(s) { this.setConfig(addSeriesToConfig(this.config, s), { force: true }); }
  removeSeries(id) { this._visS.delete(String(id)); this.setConfig(removeSeriesFromConfig(this.config, id), { force: true }); }

  isSeriesVisible(id) { return this._visS.has(id) ? !!this._visS.get(id) : (this.config.series.find((c) => c.id === id)?.defaultOn ?? true); }
  setSeriesVisible(id, v) {
    this._visS.set(id, !!v); this.dirty = true;
    for (const s of this._subplots) { const i = s.series.findIndex((x) => x.id === id); if (i >= 0) s.chart.setSeries(i + 1, { show: !!v }); }
    this._syncHidden(); this.resize();
  }
  isMarkerVisible(id) { return this._visM.has(id) ? !!this._visM.get(id) : !!this.config.markers.find((x) => x.id === id)?.defaultOn; }
  setMarkerVisible(id, v) { this._visM.set(id, !!v); this.dirty = true; }
  setMarkerSelection(id, idx) { idx == null || idx < 0 ? this._selM.delete(id) : this._selM.set(id, idx); this.dirty = true; }

  getPlotRatios() { return Object.fromEntries(this._subplots.map((s) => [s.plot.id, +s.grow.toFixed(4)])); }
  setPlotRatios(ratios, { persist = true } = {}) {
    if (!ratios) return;
    this._subplots.forEach((s, i) => { const v = +(Array.isArray(ratios) ? ratios[i] : ratios[s.plot.id]); if (fin(v) && v > 0) { s.grow = v; this._ratios.set(s.plot.id, v); if (s.el?.style) s.el.style.flex = `${v} 1 0`; } });
    if (persist && this.config.timeline.persistKey) persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios());
    this.onRatiosChange?.(this.getPlotRatios()); this.resize();
  }
  resetPlotRatios() { this.setPlotRatios(Object.fromEntries(this._subplots.map((s) => [s.plot.id, s.plot.heightRatio || 1]))); }

  _resolveAxis(key) {
    for (const sub of this._subplots) for (const ax of sub.axes) {
      if (key === ax.limitKey || (sub.axes.length === 1 && key === sub.plot.id) || key === ax.spec.id) return { key: ax.limitKey, ax };
    }
    return { key, ax: null };
  }

  getAxisLimit(k) {
    const { key, ax } = this._resolveAxis(k), l = this._yLim.get(key) || this._yLim.get(k) || (ax && this._yLim.get(ax.spec.id));
    return l ? { ...l } : { mode: 'auto', min: null, max: null };
  }

  setAxisLimit(k, spec) {
    if (!k) return false;
    const { key, ax } = this._resolveAxis(k), alt = ax?.spec?.id, pn = (v) => (v != null && v !== '' && fin(+v) ? +v : null);
    const clr = () => { this._yLim.delete(key); this._yLim.delete(k); if (alt) for (const x of [...this._yLim.keys()]) if (x === alt || x.endsWith(`:${alt}`)) this._yLim.delete(x); return (this.dirty = true); };
    const save = (v) => { this._yLim.set(key, v); if (alt && alt !== key) this._yLim.set(alt, { ...v }); return (this.dirty = true); };
    if (!spec || spec.mode === 'auto') return clr();
    if (spec.mode === 'lock') return save({ mode: 'lock', min: pn(spec.min) ?? ax?.yRange?.[0] ?? null, max: pn(spec.max) ?? ax?.yRange?.[1] ?? null });
    const min = pn(spec.min), max = pn(spec.max);
    return min === null && max === null ? clr() : (min !== null && max !== null && max <= min ? false : save({ mode: 'manual', min, max }));
  }

  setAxisLock(k, locked) { return this.setAxisLimit(k, locked ? { mode: 'lock' } : { mode: 'auto' }); }
  resetAllAxisLimits() { this._yLim.clear(); this.dirty = true; }
  hasCustomLimits() { return [...this._yLim.values()].some((l) => l?.mode !== 'auto'); }
  isAxisLocked(k) { return this.getAxisLimit(k).mode !== 'auto'; }

  setLiveLock(live) {
    const next = !!live; this.dirty = true;
    if (!next && this.live && this._subplots.length) { const s = this._subplots[0].chart.scales.x; if (fin(s.min) && fin(s.max)) { this._xMin = s.min; this._xMax = s.max; } }
    if (this.live !== next) { this.live = next; this.onLiveChange?.(next); }
    if (!this.live) this._notifyViewChange();
  }
  setLive(live) { this.setLiveLock(live); }

  setWindowSeconds(s) {
    const c = clamp(+s || 10, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true; this.windowSeconds = c;
    if (fin(this._xMax)) { this._xMin = this._xMax - c; this._applyXScales(); this._notifyViewChange(); }
    this.onWindowChange?.(c);
  }
  setViewRange(xMin, xMax) {
    if (!(xMax > xMin) || !fin(xMin) || !fin(xMax)) return;
    const sp = clamp(xMax - xMin, this.config.timeline.minSpanSec, this.config.timeline.maxSpanSec);
    this.dirty = true; if (this.live) { this.live = false; this.onLiveChange?.(false); }
    this._xMin = xMin; this._xMax = xMin + sp; this.windowSeconds = sp;
    this._applyXScales(); this.onWindowChange?.(sp); this._notifyViewChange();
  }
  showWholeRange(s) { this.setViewRange(0, s > 0 ? s : 1); }

  _teardownSubplots() {
    this._splitters.forEach((sp) => sp.destroy()); this._splitters = [];
    this._subplots.forEach((s) => { try { s.chart?.destroy(); } catch {} }); this._subplots = [];
    this._plotArea?.replaceChildren?.();
  }

  _rebuildSubplots() {
    this._teardownSubplots();
    if (!this._plotArea || !this.config.plots.length) return;
    this.config.plots.forEach((plot, idx) => {
      if (idx) {
        const h = el('div', { className: 'tsg-splitter', title: 'Drag to resize plots (double-click to reset)' });
        h.dataset.splitter = String(idx - 1); this._plotArea.appendChild(h);
        let pair = null, t0 = 0, b0 = 0;
        this._splitters.push(makeSplitter(h, {
          onStart: () => { pair = this._adj(idx - 1); if (pair) { t0 = pair.top.el.clientHeight || 150; b0 = pair.bot.el.clientHeight || 150; } },
          onDrag: (dy) => {
            if (!pair) return;
            const mT = pair.top.plot.minHeightPx || 84, mB = pair.bot.plot.minHeightPx || 84, tot = t0 + b0;
            if (tot <= mT + mB) return;
            const nt = clamp(t0 + dy, mT, tot - mB);
            [[pair.top, nt], [pair.bot, tot - nt]].forEach(([s, v]) => { s.grow = v; this._ratios.set(s.plot.id, v); s.el.style.flex = `${v} 1 0`; });
            this.resize();
          },
          onEnd: () => { if (this.config.timeline.persistKey) persistPlotRatios(this.config.timeline.persistKey, this.getPlotRatios()); this.onRatiosChange?.(this.getPlotRatios()); this.resize(); },
          onReset: () => this.resetPlotRatios(),
        }));
      }
      const box = el('div', { className: 'tsg-chart' }), ratio = this._ratios.get(plot.id) || plot.heightRatio || 1;
      box.dataset.plot = plot.id; Object.assign(box.style, { flex: `${ratio} 1 0`, minHeight: `${plot.minHeightPx || 84}px` });
      this._plotArea.appendChild(box);
      const pSeries = this.config.series.filter((s) => s.plotId === plot.id);
      const axes = plot.axes.map((ax, ai) => ({ spec: ax, scaleKey: ai ? `y_${ax.id}` : 'y', limitKey: limKey(plot.id, ax.id, plot.axes.length > 1), yRange: ax.defaultRange ? [...ax.defaultRange] : [0, 1] }));
      const sub = { plot, el: box, chart: null, series: pSeries, axes, envelopes: [], offscreen: [], grow: ratio };
      const scales = { x: { min: this._xMin, max: this._xMax } }, cAxes = [{}];
      axes.forEach((ax, ai) => {
        scales[ax.scaleKey] = { min: ax.yRange[0], max: ax.yRange[1] };
        cAxes.push({
          scale: ax.scaleKey, side: ax.spec.side === 'right' ? 1 : 3,
          stroke: ax.spec.color || (axes.length > 1 ? pSeries.find((s) => s.axisId === ax.spec.id)?.color : null),
          label: ax.spec.label || ax.spec.unit || '', grid: !ai,
          values: ax.spec.formatValue ? (_u, vs) => vs.map((v) => ax.spec.formatValue(v)) : null,
        });
      });
      const hk = (st, base = []) => [...base, ...this._hooks[st].map((fn) => (u) => fn(u, sub))];
      sub.chart = new CanvasPlot({
        width: box.clientWidth || 600, height: Math.max(64, box.clientHeight || 180), title: plot.label,
        xMode: this.config.timeline.xMode, getT0Us: () => this._t0Us, scales, axes: cAxes,
        series: [{}, ...pSeries.map((s) => ({ label: s.label, scale: (plot.sharedAxis ? axes[0] : (axes.find((a) => a.spec.id === s.axisId) || axes[0]))?.scaleKey || 'y', stroke: s.color, width: s.width || 1.5, show: this.isSeriesVisible(s.id) }))],
        cursor: { sync: this._sync },
        hooks: { setCursor: [(u) => this._onSetCursor(u)], drawClear: hk('drawClear', [(u) => this._drawBands(u)]), drawAxes: hk('drawAxes', [(u) => this._drawEnvelopes(u, sub)]), drawSeries: hk('drawSeries'), draw: hk('draw', [(u) => { this._drawMarkers(u, sub, idx); this._drawOffscreen(u, sub); }]) },
      }, [[], ...pSeries.map(() => [])], box);
      this._subplots.push(sub);
    });
    this._syncHidden(); this.resize();
  }

  _adj(hi) {
    let top = null, bot = null;
    for (let i = hi; i >= 0 && !top; i--) if (!this._subplots[i]?.el.hidden) top = this._subplots[i];
    for (let i = hi + 1; i < this._subplots.length && !bot; i++) if (!this._subplots[i]?.el.hidden) bot = this._subplots[i];
    return top && bot ? { top, bot } : null;
  }

  _syncHidden() {
    for (const s of this._subplots) s.el.hidden = s.plot.collapsible && s.series.length > 0 && !s.series.some((x) => this.isSeriesVisible(x.id));
    const seen = new Set();
    (this._plotArea?.querySelectorAll?.('.tsg-splitter') || []).forEach((h, i) => {
      const p = this._adj(i), k = p ? `${p.top.plot.id}->${p.bot.plot.id}` : '';
      h.hidden = !(p && !seen.has(k)); if (!h.hidden) seen.add(k);
    });
  }

  _eachVis(fn) { for (const s of this._subplots) if (!s.el.hidden) fn(s); }
  _alignGutters() {
    let l = 14, r = 14;
    this._eachVis((s) => { const g = s.chart.computeRequiredGutters(); if (g.left > l) l = g.left; if (g.right > r) r = g.right; });
    this._eachVis((s) => s.chart.setGutters({ left: l, right: r }));
  }

  resize() {
    this.dirty = true; this._alignGutters();
    this._eachVis((s) => { if (s.el.clientWidth > 0 && s.el.clientHeight > 0) s.chart.setSize({ width: s.el.clientWidth, height: s.el.clientHeight }); });
  }

  _shownWidth() { for (const s of this._subplots) if (!s.el.hidden && s.chart.over.offsetParent !== null && s.chart.width > 0) return s.chart._cssBbox?.width || s.chart.width; return 0; }
  _applyXScales() { for (const s of this._subplots) s.chart.setScale('x', { min: this._xMin, max: this._xMax }); }

  update(opts = null) {
    if (!this._subplots.length || !this.dataSource) return false;
    if (this.live && !opts?.force && isCoarsePointerDevice()) { const now = Date.now(); if (now - this._lastMs < 33) return false; this._lastMs = now; }
    const ds = this.dataSource, ring = ds.getLiveRing?.() ?? null, bnd = ds.getBounds?.() ?? { startUs: 0, endUs: 0 };
    const t0Us = this._t0Us = ds.getT0Us?.() ?? bnd.startUs ?? 0;
    if (ring?.n) this._tNow = ring.tUs[ring.at(ring.n - 1)]; else if (bnd.endUs > 0) this._tNow = bnd.endUs;
    if (this.live && !this._tNow && !ring?.n && !(bnd.endUs > bnd.startUs)) return false;

    if (this.live) { this._xMax = (this._tNow - t0Us) * 1e-6; this._xMin = this._xMax - this.windowSeconds; }
    const a = this._vA = t0Us + this._xMin * 1e6, b = this._vB = t0Us + this._xMax * 1e6, plotPx = this._shownWidth() || 600;
    this.lastView = { a, b, plotPx };

    const hr = ds.getChunks?.(a, b, plotPx), chunks = Array.isArray(hr) ? hr : (hr?.chunks || []), fallbackChunks = Array.isArray(hr) ? [] : (hr?.fallbackChunks || []);
    this._bands = ds.getCoverageBands?.(a, b, plotPx) || [];
    const anchors = ds.getAnchors?.() || opts?.anchors, active = [], seen = new Set();
    const inc = (s) => { if (!s || seen.has(s.id)) return; if (s.integrateFrom) inc(this.config.series.find((x) => x.id === s.integrateFrom)); seen.add(s.id); active.push(s); };
    for (const s of this.config.series) if (this.isSeriesVisible(s.id)) inc(s);

    const builder = this._seriesBuilder || (ds.buildSeries ? (o) => ds.buildSeries(o) : buildLiteSeries);
    const series = this._lastSeries = builder({
      a, b, t0Us, plotPx, seriesSpecs: active, nCh: ring?.nCh ?? (chunks[0]?.nCh || fallbackChunks[0]?.nCh || this.config.series.length || 1),
      vbusIdx: ring?.vbusIdx ?? 0, ibusIdx: ring?.ibusIdx ?? 1, chunks, fallbackChunks,
      liveIsThrottled: !!hr?.liveIsThrottled, ring, breaks: this._bands,
      holes: ds.getHoles?.() ?? null, anchors, anchorEnergyNwh: opts?.anchorEnergyNwh ?? anchors?.energyNwh,
    });

    const blank = new Float64Array(series.xs.length).fill(NaN);
    for (const sub of this._subplots) {
      if (sub.el.hidden) continue;
      const data = [series.xs], envs = [], axOf = (s) => (sub.plot.sharedAxis ? sub.axes[0] : (sub.axes.find((x) => x.spec.id === s.axisId) || sub.axes[0]));
      sub.axes.forEach((ax) => { ax._lo = Infinity; ax._hi = -Infinity; });
      for (const s of sub.series) {
        data.push(series.ysById.get(s.id) || blank);
        if (!this.isSeriesVisible(s.id)) continue;
        const ax = axOf(s), clo = series.loById.get(s.id), chi = series.hiById.get(s.id);
        if (clo < ax._lo) ax._lo = clo; if (chi > ax._hi) ax._hi = chi;
        const yMn = s.envelope && series.yMinById?.get(s.id), yMx = s.envelope && series.yMaxById?.get(s.id);
        if (yMn && yMx && yMn.some((v, k) => fin(v) && fin(yMx[k]) && yMx[k] - v > 1e-6)) envs.push({ s, scaleKey: ax.scaleKey, xs: series.xs, yMin: yMn, yMax: yMx });
      }
      sub.envelopes = envs; sub.offscreen = [];
      for (const ax of sub.axes) ax.yRange = resolveAxisYRange(this.getAxisLimit(ax.limitKey), ax._lo, ax._hi, ax.yRange, ax.spec.autoPad);
      sub.series.forEach((s, si) => {
        if (!this.isSeriesVisible(s.id)) return;
        const ax = axOf(s), c = detectOffscreenClipping(series.xs, data[si + 1], ax.yRange[0], ax.yRange[1], { envMin: series.yMinById?.get(s.id), envMax: series.yMaxById?.get(s.id) });
        if (c.over || c.under) sub.offscreen.push({ s, ...c });
      });
      const ch = sub.chart;
      ch.data = data; ch.scales.x = { min: this._xMin, max: this._xMax };
      for (const ax of sub.axes) ch.scales[ax.scaleKey] = { min: ax.yRange[0], max: ax.yRange[1] };
      if (sub.el.clientWidth > 0 && sub.el.clientHeight > 0 && (sub.el.clientWidth !== ch.width || sub.el.clientHeight !== ch.height)) { ch.width = sub.el.clientWidth; ch.height = sub.el.clientHeight; ch._applySize(); }
    }
    this._alignGutters();
    const xs = series.xs, p = this._pinned;
    if (p) {
      const i = nearestIndex(xs, p.tSec), ok = i >= 0 && xs[i] >= this._xMin && xs[i] <= this._xMax && Math.abs(xs[i] - p.tSec) <= Math.max(2, (this._xMax - this._xMin) * 0.05);
      this._eachVis((s) => { s.chart.cursor = ok ? { left: s.chart.valToPos(xs[i], 'x', false), top: -10, idx: i } : { left: -10, top: -10, idx: null }; });
      if (ok) { p.idx = i; this._renderPinned(i); }
    } else if (this._tip && !this._tip.hidden) {
      const ref = this._subplots.find((s) => !s.el.hidden && s.chart.cursor.left >= 0);
      if (ref) {
        const i = nearestIndex(xs, ref.chart.posToVal(ref.chart.cursor.left, 'x'));
        this._eachVis((s) => { s.chart.cursor.idx = i >= 0 ? i : null; });
        this._onSetCursor(ref.chart);
      }
    }
    this._eachVis((s) => s.chart.redraw());
    return true;
  }

  _drawBands(u) {
    if (!this._bands?.length) return;
    clip(u, (ctx, b, dpr) => {
      const step = Math.round(12 * dpr);
      for (const band of this._bands) {
        const x0 = Math.max(b.left, u.valToPos((band.from - this._t0Us) * 1e-6, 'x', true)), x1 = Math.min(b.left + b.width, u.valToPos((band.to - this._t0Us) * 1e-6, 'x', true));
        if (!(x1 - x0 >= 1)) continue;
        const [bg, st, txt, lbl] = BANDS[band.kind] || BANDS.nodata;
        ctx.save(); ctx.beginPath(); ctx.rect(x0, b.top, x1 - x0, b.height); ctx.clip();
        ctx.fillStyle = bg; ctx.fillRect(x0, b.top, x1 - x0, b.height);
        ctx.strokeStyle = st; ctx.lineWidth = Math.max(1, (band.kind === 'loading' ? 2 : 1) * dpr); ctx.beginPath();
        for (let x = x0 - b.height; x < x1; x += step) { ctx.moveTo(x, b.top + b.height); ctx.lineTo(x + b.height, b.top); }
        ctx.stroke();
        if (x1 - x0 > 60 * dpr) { ctx.font = `${Math.round(11 * dpr)}px sans-serif`; ctx.fillStyle = txt; ctx.textAlign = 'center'; ctx.textBaseline = 'top'; ctx.fillText(lbl, (x0 + x1) / 2, b.top + 4 * dpr); }
        ctx.restore();
      }
    });
  }

  _drawEnvelopes(u, sub) {
    if (!sub?.envelopes?.length) return;
    clip(u, (ctx, _b, dpr) => {
      for (const { s, scaleKey, xs, yMin, yMax } of sub.envelopes) {
        const n = Math.min(xs.length, yMin.length, yMax.length); ctx.fillStyle = s.color; ctx.globalAlpha = 0.18;
        for (let i = 0; i < n;) {
          while (i < n && (!fin(xs[i]) || !fin(yMin[i]) || !fin(yMax[i]))) i++;
          const st = i; while (i < n && fin(xs[i]) && fin(yMin[i]) && fin(yMax[i])) i++;
          if (st >= n) break;
          if (i - 1 === st) { const px = u.valToPos(xs[st], 'x', true), pt = u.valToPos(yMax[st], scaleKey, true), pb = u.valToPos(yMin[st], scaleKey, true); ctx.fillRect(px - dpr, Math.min(pt, pb), Math.max(2, 2 * dpr), Math.max(1, Math.abs(pb - pt))); continue; }
          ctx.beginPath();
          for (let k = st; k < i; k++) k === st ? ctx.moveTo(u.valToPos(xs[k], 'x', true), u.valToPos(yMax[k], scaleKey, true)) : ctx.lineTo(u.valToPos(xs[k], 'x', true), u.valToPos(yMax[k], scaleKey, true));
          for (let k = i - 1; k >= st; k--) ctx.lineTo(u.valToPos(xs[k], 'x', true), u.valToPos(yMin[k], scaleKey, true));
          ctx.closePath(); ctx.fill();
        }
      }
    });
  }

  _iterMarkers(id, a, b, fn) {
    const raw = this.dataSource?.getMarkers?.(id); if (!raw) return;
    if (Array.isArray(raw)) raw.forEach((e, i) => e?.tUs >= a && e.tUs <= b && fn(e, i));
    else if (raw.get) for (let i = raw.lowerBound?.(a) ?? 0, e = raw.lowerBound?.(b + 1) ?? raw.n; i < e && i < raw.n; i++) { const ev = raw.get(i); if (ev?.tUs >= a && ev.tUs <= b) fn(ev, i); }
  }

  _drawMarkers(u, sub, plotIdx) {
    if (!this.config.markers.length || !this.dataSource) return;
    clip(u, (ctx, b, dpr) => {
      const draw = (tUs, col, w, lbl) => {
        const px = u.valToPos((tUs - this._t0Us) * 1e-6, 'x', true); if (px < b.left || px > b.left + b.width) return;
        ctx.strokeStyle = col; ctx.lineWidth = dpr * w; ctx.beginPath(); ctx.moveTo(px, b.top); ctx.lineTo(px, b.top + b.height); ctx.stroke();
        if (lbl) { ctx.font = `600 ${Math.round(10 * dpr)}px sans-serif`; ctx.fillStyle = col; ctx.textAlign = 'left'; ctx.textBaseline = 'top'; ctx.fillText(lbl, px + 3 * dpr, b.top + 3 * dpr); }
      };
      for (const m of this.config.markers) {
        if (!(m.plotIds === 'all' || (Array.isArray(m.plotIds) ? m.plotIds.includes(sub.plot.id) : !plotIdx))) continue;
        const vis = this.isMarkerVisible(m.id), sel = this._selM.get(m.id) ?? -1;
        this._iterMarkers(m.id, this._vA, this._vB, (ev, i) => { const c = i === sel ? (m.selectedColor || '#ffd933') : m.colorFor(ev, { visible: vis }); if (c) draw(ev.tUs, c, i === sel ? 2 : 1, m.labelFor?.(ev)); });
      }
    });
  }

  _drawOffscreen(u, sub) {
    if (!sub?.offscreen?.length) return;
    clip(u, (ctx, b, dpr) => {
      const R = b.left + b.width, B = b.top + b.height, bh = Math.max(2, Math.round(2 * dpr)), fs = Math.round(10.5 * dpr), px = Math.round(5 * dpr), g = Math.round(4 * dpr), ph = fs + px;
      ctx.font = `600 ${fs}px monospace`; ctx.textAlign = 'left'; ctx.textBaseline = 'middle'; ctx.lineWidth = Math.max(1, dpr);
      for (const top of [true, false]) {
        const pills = [];
        for (const { s, over, under } of sub.offscreen) {
          const inf = top ? over : under; if (!inf) continue;
          ctx.fillStyle = s.color;
          for (const [s0, s1] of inf.spans || []) {
            let p0 = u.valToPos(s0, 'x', true), p1 = u.valToPos(s1, 'x', true);
            if (!fin(p0) || !fin(p1)) continue;
            if (p1 - p0 < 4 * dpr) { p0 -= 2 * dpr; p1 += 2 * dpr; }
            p0 = Math.max(b.left, p0); p1 = Math.min(R, p1);
            if (p1 > p0) ctx.fillRect(p0, top ? b.top : B - bh, p1 - p0, bh);
          }
          const t = `${top ? '▲' : '▼'} ${s.label} ${(top ? inf.peak : inf.trough).toFixed(s.decimals)}${s.unit ? ` ${s.unit}` : ''}`;
          const w = Math.ceil((ctx.measureText?.(t).width ?? t.length * fs * 0.62) + px * 2), ax = u.valToPos(top ? inf.peakX : inf.troughX, 'x', true);
          pills.push([fin(ax) ? ax - w / 2 : b.left + g, w, t, s.color]);
        }
        pills.sort((a, z) => a[0] - z[0]);
        let cx = b.left + g; const y = top ? b.top + bh + g : B - bh - g - ph;
        for (const [dx, w, t, c] of pills) {
          const x = clamp(dx, cx, Math.max(b.left + g, R - g - w)); cx = x + w + g;
          ctx.fillStyle = '#14161ae6'; ctx.strokeStyle = c; ctx.beginPath(); ctx.rect(x, y, w, ph); ctx.fill(); ctx.stroke();
          ctx.fillStyle = '#f1f5f9'; ctx.fillText(t, x + px, y + ph / 2);
        }
      }
    });
  }

  _handleTapPick(sub, clientX, pType) {
    const r = sub?.chart?.over.getBoundingClientRect(); if (!r) return;
    const xv = sub.chart.posToVal(clamp(clientX - r.left, 0, Math.max(0, r.width - 1)), 'x'), thr = Math.max(Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin) * 0.02, 0.02);
    let best = null;
    for (const m of this.config.markers) if (m.pickable) this._iterMarkers(m.id, this._vA, this._vB, (ev, idx) => { const d = Math.abs((ev.tUs - this._t0Us) * 1e-6 - xv); if (d < (best ? best.d : thr)) best = { markerId: m.id, idx, event: ev, d }; });
    if (best) this.onMarkerPick?.({ markerId: best.markerId, idx: best.idx, event: best.event });
    if (pType !== 'mouse') this.pinInspectAtClientX(sub, clientX);
  }

  pinInspectAtClientX(sub, clientX) {
    const t = sub || this._subplots.find((s) => !s.el.hidden && s.chart); if (!t?.chart) return null;
    const r = t.chart.over.getBoundingClientRect();
    t.chart.setCursor({ left: clamp(clientX - r.left, 0, Math.max(0, r.width - 1)), top: Math.max(1, r.height / 2) });
    const idx = t.chart.cursor?.idx;
    if (idx == null || idx >= (t.chart.data?.[0]?.length || 0)) return null;
    this._pinned = { idx, tSec: t.chart.data[0][idx] };
    this._renderPinned(idx); this.onInspectChange?.(this._pinned);
    return this._pinned;
  }

  clearPinnedInspect() { this._pinned = null; if (this._inspectBarEl) this._inspectBarEl.hidden = true; this._clearCursor(); this.onInspectChange?.(null); }

  _inspect(idx) {
    const first = this._subplots.find((s) => !s.el.hidden && s.chart?.data?.[0]?.length > idx), tSec = first?.chart.data[0][idx];
    if (!fin(tSec)) return null;
    const timeLabel = this.config.timeline.xMode === 'wallClock' ? fmtWallClock(this._t0Us + tSec * 1e6) : `${fmtClock(tSec)} (${tSec.toFixed(3)} s)`, items = [];
    for (const sub of this._subplots) if (!sub.el.hidden) sub.series.forEach((s, si) => {
      if (!this.isSeriesVisible(s.id)) return;
      const rv = sub.chart.data[si + 1]?.[idx], val = rv === null ? NaN : rv, mn = this._lastSeries?.yMinById?.get(s.id)?.[idx], mx = this._lastSeries?.yMaxById?.get(s.id)?.[idx];
      items.push({ series: s, val, minVal: mn, maxVal: mx, text: formatSeriesValue(s, val, mn, mx) });
    });
    return { idx, tSec, timeLabel, items };
  }

  _renderPinned(idx) {
    if (!this._inspectBarEl) return;
    const info = this._inspect(idx); if (!info) { this._inspectBarEl.hidden = true; return; }
    this._inspectBarEl.hidden = false;
    const vEl = el('span', { className: 'tsg-inspect-vals' }), cls = el('button', { type: 'button', className: 'tsg-inspect-close', ariaLabel: 'Close inspection', textContent: '×' });
    for (const it of info.items) { const sp = el('span', { className: 'tsg-inspect-item' }), d = el('span', { className: 'tsg-dot' }); d.style.background = it.series.color; sp.append(d, el('span', { textContent: `${it.series.label}: ${it.text}` })); vEl.appendChild(sp); }
    cls.onclick = () => this.clearPinnedInspect();
    this._inspectBarEl.replaceChildren(el('span', { className: 'tsg-inspect-time', textContent: info.timeLabel }), vEl, cls);
  }

  _clearCursor() {
    this._lastPtr = null;
    for (const s of this._subplots) if (!s.el.hidden && s.chart.over.offsetParent !== null) s.chart.setCursor({ left: -10, top: -10 }, false);
    if (this._tip) this._tip.hidden = true;
  }

  _refSub(t) { const c = t?.closest?.('.tsg-chart'); return (c && this._subplots.find((s) => s.el === c && !s.el.hidden && s.chart)) || this._subplots.find((s) => !s.el.hidden && s.chart) || null; }

  _wireInteraction(area, signal) {
    const ptrs = new Map(), o = { signal }, clr = () => { if (lp) { clearTimeout(lp); lp = null; } };
    let gest = '', sub0 = null, lx = 0, ly = 0, dx0 = 0, dy0 = 0, pd = 0, pm = 0, lp = null;
    if (area?.style) area.style.touchAction = 'none';
    const sp = () => { const [a, b] = [...ptrs.values()]; return [Math.hypot(a.x - b.x, a.y - b.y), (a.x + b.x) / 2]; };
    area.addEventListener('pointermove', (e) => { if (e.pointerType === 'mouse') this._lastPtr = { x: e.clientX, y: e.clientY }; }, o);
    area.addEventListener('pointerleave', () => !this._pinned && this._clearCursor(), o);
    area.addEventListener('pointerdown', (e) => {
      if ((e.pointerType === 'mouse' && e.button !== 0) || e.target?.closest?.('.tsg-splitter')) return;
      const ref = this._refSub(e.target); if (!ref) return;
      ptrs.set(e.pointerId, { x: e.clientX, y: e.clientY });
      try { area.setPointerCapture?.(e.pointerId); } catch {}
      if (ptrs.size === 1) {
        gest = 'undecided'; sub0 = ref; lx = dx0 = e.clientX; ly = dy0 = e.clientY; pd = 0;
        if (e.pointerType !== 'mouse') { clr(); lp = setTimeout(() => { lp = null; if (gest === 'undecided') this.pinInspectAtClientX(sub0, dx0); }, 340); }
      } else if (ptrs.size === 2) { clr(); gest = 'pinch'; sub0 = null; this._clearCursor(); [pd, pm] = sp(); }
      if (e.pointerType === 'mouse' || ptrs.size >= 2) e.preventDefault();
    }, o);
    if (typeof window !== 'undefined') {
      window.addEventListener('pointermove', (e) => {
        const p = ptrs.get(e.pointerId); if (!p) return;
        p.x = e.clientX; p.y = e.clientY;
        const ref = this._refSub(null), r = ref?.chart.over.getBoundingClientRect(); if (!r?.width) return;
        if (ptrs.size >= 2) {
          const [d, m] = sp();
          if (d >= 8 && pd >= 8) this._applyPinch((pm - r.left) / r.width, (m - r.left) / r.width, pd, d);
          if (d >= 8) { pd = d; pm = m; }
          return;
        }
        if (!gest || gest === 'pinch') return;
        if (gest === 'undecided') { gest = classifyTouchGesture(e.clientX - dx0, e.clientY - dy0, 1, { thresholdPx: 5, canScrollY: e.pointerType !== 'mouse' && area.scrollHeight > area.clientHeight + 4 }); if (gest === 'undecided') return; clr(); }
        if (gest === 'scroll') { area.scrollTop -= e.clientY - ly; ly = e.clientY; return; }
        this._panBy(ref.chart.posToVal(lx - r.left, 'x') - ref.chart.posToVal(e.clientX - r.left, 'x'));
        lx = e.clientX; ly = e.clientY;
      }, o);
      const rel = (e) => {
        if (!ptrs.delete(e.pointerId)) return; clr();
        if (ptrs.size === 1) { const [q] = [...ptrs.values()]; gest = 'pan'; sub0 = null; lx = dx0 = q.x; ly = dy0 = q.y; pd = 0; return; }
        if (ptrs.size > 1) return;
        const tap = gest === 'undecided' ? sub0 : null; gest = ''; sub0 = null; pd = 0;
        if (tap) this._handleTapPick(tap, e.clientX, e.pointerType);
        if (e.pointerType !== 'mouse' && !this._pinned) this._clearCursor();
      };
      window.addEventListener('pointerup', rel, o); window.addEventListener('pointercancel', rel, o);
    }
    area.addEventListener('wheel', (e) => {
      if (e.target?.closest?.('.tsg-splitter')) return;
      const ref = this._refSub(e.target); if (!ref) return;
      e.preventDefault();
      this._zoomAround(ref.chart.posToVal(e.clientX - ref.chart.over.getBoundingClientRect().left, 'x'), e.deltaY > 0 ? 1.15 : 1 / 1.15);
    }, { passive: false, signal });
  }

  _panBy(d) {
    if (this.live && !this.config.timeline.allowUnlockOnPan) return;
    this._xMin += d; this._xMax += d; if (this.live) { this.live = false; this.onLiveChange?.(false); }
    this.dirty = true; this._applyXScales(); this._notifyViewChange();
  }

  _applyPinch(prevMidFrac, curMidFrac, prevDist, curDist) {
    const n = computePinchRange({ xMin: this._xMin, xMax: this._xMax, live: this.live, prevMidFrac, curMidFrac, prevDist, curDist, minSpan: this.config.timeline.minSpanSec, maxSpan: this.config.timeline.maxSpanSec });
    if (!n) return;
    this._xMin = n.xMin; this._xMax = n.xMax; this.windowSeconds = n.spanSeconds;
    this.dirty = true; this._applyXScales(); this.onWindowChange?.(n.spanSeconds); this._notifyViewChange();
  }

  _zoomAround(anchor, factor) {
    const { minSpanSec: mn, maxSpanSec: mx } = this.config.timeline, cur = Math.max(mn, this._xMax - this._xMin), next = clamp(cur * factor, mn, mx);
    if (this.live) this._xMin = this._xMax - next;
    else { const m = anchor - (anchor - this._xMin) * (next / cur); this._xMin = m; this._xMax = m + next; }
    this.windowSeconds = next; this.dirty = true; this._applyXScales(); this.onWindowChange?.(next); this._notifyViewChange();
  }

  _notifyViewChange() {
    const fromUs = Math.max(0, Math.floor(this._t0Us + this._xMin * 1e6)), toUs = Math.max(0, Math.ceil(this._t0Us + this._xMax * 1e6));
    if (toUs > fromUs) this.lastView = { a: fromUs, b: toUs, plotPx: this._shownWidth() || this.lastView?.plotPx || 600 };
    this.onViewChange?.({ xMin: this._xMin, xMax: this._xMax, spanSeconds: Math.max(0, this._xMax - this._xMin), live: this.live, fromUs, toUs });
  }

  _onSetCursor(u) {
    const idx = u.cursor.idx, info = !this._pinned && idx != null && this._lastSeries?.xs?.length ? this._inspect(idx) : null;
    if (!info || !this._tip) { if (this._tip) this._tip.hidden = true; return; }
    const lines = [`Timestamp: ${info.timeLabel}`, ...info.items.map((it) => `${it.series.label}: ${it.text}`)];
    const ex = this.config.formatTooltipFooter?.({ tSec: info.tSec, tUs: this._t0Us + info.tSec * 1e6, items: info.items, dataSource: this.dataSource });
    if (ex) lines.push(...(Array.isArray(ex) ? ex.filter(Boolean) : [String(ex)]));
    this._tip.hidden = false; this._tip.innerHTML = lines.join('<br>');
    const r = u.over.getBoundingClientRect(), sx = typeof window !== 'undefined' ? window.scrollX : 0, sy = typeof window !== 'undefined' ? window.scrollY : 0;
    const ax = sx + (this._lastPtr?.x ?? r.left + (u.cursor.left ?? 0)), ay = sy + (this._lastPtr?.y ?? r.top + (u.cursor.top ?? 0));
    const w = this._tip.offsetWidth || 160, h = this._tip.offsetHeight || 60, vr = sx + (document.documentElement?.clientWidth || 1024), vb = sy + (document.documentElement?.clientHeight || 768);
    Object.assign(this._tip.style, { left: `${clamp(ax + 12 + w > vr - 2 ? ax - 12 - w : ax + 12, sx + 2, vr - 2 - w)}px`, top: `${clamp(ay + 12 + h > vb - 2 ? ay - 12 - h : ay + 12, sy + 2, vb - 2 - h)}px` });
  }

  listChannels() { return (this.config?.series || []).map((s, i) => ({ id: s.id, label: s.label || s.id, chipLabel: s.chipLabel || s.label || s.id, color: s.color || '#56b4e9', unit: s.unit || '', plotId: s.plotId || '', axisId: s.axisId || s.plotId || '', visible: this.isSeriesVisible(s.id), index: i + 1, shortcut: i < 9 ? String(i + 1) : '' })); }
  setChannelVisible(id, v) { this.setSeriesVisible(id, !!v); return this.isSeriesVisible(id); }
  toggleChannel(id) { return (this.config?.series || []).some((s) => s.id === id) ? this.setChannelVisible(id, !this.isSeriesVisible(id)) : null; }
  getLiveEdgeX() {
    const ds = this.dataSource, ring = ds?.getLiveRing?.(), bnd = ds?.getBounds?.(), t0Us = ds?.getT0Us?.() ?? bnd?.startUs ?? this._t0Us ?? 0;
    const endUs = Math.max(ring?.n ? ring.tUs[ring.at(ring.n - 1)] : 0, bnd?.endUs || 0, this._tNow || 0);
    if (endUs > t0Us || ring?.n) return (endUs - t0Us) * 1e-6;
    const xs = this._lastSeries?.xs, v = xs?.length ? xs[xs.length - 1] : NaN;
    return fin(v) ? v : (fin(this._xMax) ? this._xMax : this.windowSeconds);
  }
  zoomIn(f = 0.5) { this._zoomAround(this.live ? this._xMax : (this._xMin + this._xMax) / 2, fin(f) && f > 0 ? Math.min(0.95, f) : 0.5); return this.windowSeconds; }
  zoomOut(f = 2) { this._zoomAround(this.live ? this._xMax : (this._xMin + this._xMax) / 2, fin(f) && f > 1 ? f : 2); return this.windowSeconds; }
  panFraction(f = 0.25, o = null) {
    if (!fin(f) || !f) return false;
    const sp = Math.max(this.config.timeline.minSpanSec, this._xMax - this._xMin), le = this.getLiveEdgeX();
    if (f > 0 && o?.canFollowLive !== false && o?.reLockAtLiveEdge !== false && fin(le) && this._xMax + sp * f >= le - 1e-6) return this.followLive();
    if (this.live && o?.unlockLive !== false) { this.live = false; this.onLiveChange?.(false); }
    this._panBy(sp * f); return true;
  }
  followLive() {
    const r = this.getLiveEdgeX(), sp = Math.max(this.config.timeline.minSpanSec, this.windowSeconds || (this._xMax - this._xMin));
    this._xMax = r; this._xMin = r - sp;
    if (!this.live) { this.live = true; this.onLiveChange?.(true); }
    this.dirty = true; this._applyXScales(); this._notifyViewChange(); return true;
  }
  resetYAxes() { this.resetAllAxisLimits(); this.dirty = true; return true; }

  destroy() { this._ro?.disconnect?.(); this._ro = null; this._gapAc?.abort(); this._teardownSubplots(); this._tip?.remove?.(); this._tip = null; }
}
