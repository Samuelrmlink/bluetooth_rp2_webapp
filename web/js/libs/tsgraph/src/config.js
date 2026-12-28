// Declarative configuration normalizer for tsgraph.
export const WINDOW_OPTIONS = Object.freeze([1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 18000, 28800, 43200, 86400]);
export const MIN_SPAN_SECONDS = 0.05, MAX_SPAN_SECONDS = 86400;
export const DEFAULT_PALETTE = Object.freeze(['#4fd07f', '#e0625e', '#3f95e0', '#f59e0b', '#c084fc', '#40cce8', '#f472b6', '#a3e635']);

const fin = Number.isFinite, num = (v) => (v != null && v !== '' && fin(+v) ? +v : null), pos = (v, fb, lo = 0) => (fin(+v) && +v > lo ? +v : fb), fn = (v) => (typeof v === 'function' ? v : null);
const int0 = (v, fb) => (Number.isInteger(v) && v >= 0 ? v : fb), upsert = (a, x) => (a.some((i) => i.id === x.id) ? a.map((i) => (i.id === x.id ? x : i)) : [...a, x]);
const uniq = (list, fnMap) => { const s = new Set(); return list.map((x, i) => { const n = fnMap(x, i); if (s.has(n.id)) n.id += `_${i}`; s.add(n.id); return n; }); };

export function formatSpanLabel(sec) {
  const s = +sec; if (!fin(s) || s <= 0) return '--';
  if (s < 1) return `${Math.round(s * 1000)}ms`;
  const [v, u] = s < 60 ? [s, 's'] : s < 3600 ? [s / 60, 'm'] : [s / 3600, 'h'];
  return `${Math.abs(v - Math.round(v)) < 0.05 ? Math.round(v) : v.toFixed(1)}${u}`;
}
export const WINDOW_LABELS = Object.freeze(WINDOW_OPTIONS.map(formatSpanLabel));

export function nearestWindowIndex(spanSec, wins = WINDOW_OPTIONS) {
  const list = wins?.length ? wins : WINDOW_OPTIONS, ls = Math.log(Math.max(1e-6, +spanSec || list[0]));
  let best = 0, bd = Infinity;
  list.forEach((w, i) => { const d = Math.abs(ls - Math.log(Math.max(1e-6, w))); if (d < bd) { bd = d; best = i; } });
  return best;
}

export function normalizeLimit(l) {
  const mode = l?.mode === 'lock' || l?.mode === 'manual' ? l.mode : 'auto', min = num(l?.min), max = num(l?.max);
  return mode === 'manual' && min !== null && max !== null && max <= min ? { mode: 'auto', min: null, max: null } : { mode, min, max };
}

export function normalizeAxis(a = {}, fbId, fbLbl = '') {
  const id = String(a?.id || fbId || 'y'), unit = String(a?.unit ?? ''), label = String(a?.label ?? (unit || fbLbl || id));
  return {
    id, side: a?.side === 'right' ? 'right' : 'left', label, unit, decimals: int0(a?.decimals, 3),
    autoPad: fin(+a?.autoPad) && +a.autoPad >= 0 ? +a.autoPad : 0.08,
    color: a?.color ? String(a.color) : null, lockLabel: String(a?.lockLabel || `Lock ${label || id}`),
    formatValue: fn(a?.formatValue), limit: normalizeLimit(a?.limit), defaultRange: a?.defaultRange?.length === 2 ? [...a.defaultRange] : null,
  };
}

export function normalizePlot(p = {}, i = 0) {
  const id = String(p?.id || `plot_${i}`), label = String(p?.label ?? p?.title ?? id), sharedAxis = !!p?.sharedAxis;
  const list = p?.axes?.length && !sharedAxis ? p.axes : [{ ...p, ...(p?.axes?.[0] || {}), label: p?.axes?.[0]?.label ?? p?.axisLabel ?? p?.unit ?? '' }];
  return { id, label, heightRatio: pos(p?.heightRatio, 1), minHeightPx: pos(p?.minHeightPx, 84, 47.99), collapsible: p?.collapsible !== false, sharedAxis, axes: uniq(list, (ax, j) => normalizeAxis(ax, j ? `${id}_y${j}` : id, label)), meta: p?.meta ?? null };
}

export function normalizeSeries(s = {}, i = 0, pm = new Map(), firstId = null) {
  const id = String(s?.id || `series_${i}`), plotId = pm.has(String(s?.plotId)) ? String(s.plotId) : firstId, plot = pm.get(plotId);
  let axisId = s?.axisId != null ? String(s.axisId) : (plot?.axes[0]?.id ?? null);
  if (plot && !plot.axes.some((a) => a.id === axisId)) axisId = plot.axes[0]?.id ?? null;
  const ax = plot?.axes.find((a) => a.id === axisId), derive = fn(s?.derive), integrateFrom = s?.integrateFrom ? String(s.integrateFrom) : null;
  const colIdx = Number.isInteger(s?.colIdx) ? s.colIdx : (derive || integrateFrom ? null : i);
  return {
    id, plotId, axisId, colIdx, chIdx: Number.isInteger(s?.chIdx) ? s.chIdx : colIdx,
    label: String(s?.label ?? id), chipLabel: String(s?.chipLabel ?? s?.label ?? id),
    color: String(s?.color || DEFAULT_PALETTE[i % DEFAULT_PALETTE.length]),
    unit: String(s?.unit ?? ax?.unit ?? ''), decimals: int0(s?.decimals, ax?.decimals ?? 3),
    defaultOn: s?.defaultOn !== false, envelope: s?.envelope !== false, width: pos(s?.width, 1.5),
    derive, deriveBounds: fn(s?.deriveBounds), integrateFrom,
    integrateScale: fin(+s?.integrateScale) && +s.integrateScale ? +s.integrateScale : 1 / 3600,
    maxGapSec: pos(s?.maxGapSec, 5), anchorKey: s?.anchorKey ? String(s.anchorKey) : null,
    formatTooltip: fn(s?.formatTooltip), meta: s?.meta ?? null,
  };
}

export const normalizeMarker = (m = {}, i = 0) => ({
  id: String(m?.id || `marker_${i}`), label: String(m?.label ?? m?.id ?? `marker_${i}`), defaultOn: m?.defaultOn !== false,
  plotIds: m?.plotIds === 'all' || Array.isArray(m?.plotIds) ? m.plotIds : 'first',
  colorFor: fn(m?.colorFor) || (() => String(m?.color || '#f2f2f2')), selectedColor: String(m?.selectedColor || '#ffd933'),
  labelFor: fn(m?.labelFor), formatTooltip: fn(m?.formatTooltip), pickable: m?.pickable !== false,
});

export function normalizeConfig(c = {}) {
  const plots = uniq(c?.plots || [], normalizePlot), rawS = c?.series || [];
  if (!plots.length && rawS.length) plots.push(normalizePlot({ id: 'main', label: rawS[0]?.label || 'Plot', unit: rawS[0]?.unit || '' }));
  const pm = new Map(plots.map((p) => [p.id, p])), series = uniq(rawS, (s, i) => normalizeSeries(s, i, pm, plots[0]?.id ?? null));
  const tl = c?.timeline || {}, minSpanSec = pos(tl.minSpanSec, MIN_SPAN_SECONDS), maxSpanSec = pos(tl.maxSpanSec, MAX_SPAN_SECONDS, minSpanSec);
  const wins = tl.windows?.length ? tl.windows.map(Number).filter((n) => fin(n) && n > 0).sort((a, b) => a - b) : [...WINDOW_OPTIONS];
  return {
    plots, series, markers: (c?.markers || []).map(normalizeMarker),
    timeline: {
      xMode: tl.xMode === 'wallClock' || tl.xMode === 'elapsed' ? tl.xMode : 'relative',
      windows: wins.length ? wins : [...WINDOW_OPTIONS], defaultWindowSec: Math.max(minSpanSec, Math.min(maxSpanSec, pos(tl.defaultWindowSec, 10))),
      minSpanSec, maxSpanSec, liveLock: tl.liveLock !== false, allowUnlockOnPan: tl.allowUnlockOnPan !== false, persistKey: String(tl.persistKey || ''),
    },
    ui: c?.ui && typeof c.ui === 'object' ? { ...c.ui } : {}, formatTooltipFooter: fn(c?.formatTooltipFooter),
  };
}

export const addPlotToConfig = (c, s) => { const n = normalizeConfig(c); return { ...n, plots: upsert(n.plots, normalizePlot(s, n.plots.length)) }; };
export const removePlotFromConfig = (c, id) => { const n = normalizeConfig(c), k = String(id); return { ...n, plots: n.plots.filter((p) => p.id !== k), series: n.series.filter((s) => s.plotId !== k) }; };
export const addSeriesToConfig = (c, s) => { const n = normalizeConfig(c); return { ...n, series: upsert(n.series, normalizeSeries(s, n.series.length, new Map(n.plots.map((p) => [p.id, p])), n.plots[0]?.id ?? null)) }; };
export const removeSeriesFromConfig = (c, id) => { const n = normalizeConfig(c); return { ...n, series: n.series.filter((s) => s.id !== String(id)) }; };
