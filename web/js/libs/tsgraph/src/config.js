// Declarative configuration validator & normalizer for tsgraph.
// Supports arbitrary N stacked plots, multiple left/right Y-axes per plot,
// arbitrary raw/derived/integrated series, event markers, timeline options,
// and UI chrome flags. Pure and DOM-free.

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

export const MIN_SPAN_SECONDS = 0.05;
export const MAX_SPAN_SECONDS = 86400;

export const DEFAULT_PALETTE = Object.freeze([
  '#4fd07f', '#e0625e', '#3f95e0', '#f59e0b',
  '#c084fc', '#40cce8', '#f472b6', '#a3e635',
]);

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

export function nearestWindowIndex(spanSeconds, windows = WINDOW_OPTIONS) {
  const list = Array.isArray(windows) && windows.length ? windows : WINDOW_OPTIONS;
  const s = Math.max(1e-6, Number(spanSeconds) || list[0]);
  const logS = Math.log(s);
  let bestIdx = 0;
  let bestDist = Infinity;
  for (let i = 0; i < list.length; i++) {
    const d = Math.abs(logS - Math.log(Math.max(1e-6, list[i])));
    if (d < bestDist) {
      bestDist = d;
      bestIdx = i;
    }
  }
  return bestIdx;
}

export function normalizeLimit(lim) {
  if (!lim || typeof lim !== 'object') return { mode: 'auto', min: null, max: null };
  const mode = lim.mode === 'lock' ? 'lock' : (lim.mode === 'manual' ? 'manual' : 'auto');
  const min = (lim.min !== null && lim.min !== undefined && lim.min !== '' && Number.isFinite(Number(lim.min)))
    ? Number(lim.min)
    : null;
  const max = (lim.max !== null && lim.max !== undefined && lim.max !== '' && Number.isFinite(Number(lim.max)))
    ? Number(lim.max)
    : null;
  if (mode === 'manual' && min !== null && max !== null && max <= min) {
    return { mode: 'auto', min: null, max: null };
  }
  return { mode, min, max };
}

export function normalizeAxis(raw, fallbackId, fallbackLabel = '') {
  const ax = raw && typeof raw === 'object' ? raw : {};
  const id = String(ax.id || fallbackId || 'y');
  const side = ax.side === 'right' ? 'right' : 'left';
  const unit = ax.unit != null ? String(ax.unit) : '';
  const label = ax.label != null ? String(ax.label) : (unit || fallbackLabel || id);
  const decimals = Number.isInteger(ax.decimals) && ax.decimals >= 0 ? ax.decimals : 3;
  const autoPad = Number.isFinite(Number(ax.autoPad)) && Number(ax.autoPad) >= 0 ? Number(ax.autoPad) : 0.08;
  return {
    id,
    side,
    label,
    unit,
    decimals,
    autoPad,
    color: ax.color ? String(ax.color) : null,
    lockLabel: ax.lockLabel ? String(ax.lockLabel) : `Lock ${label || id}`,
    formatValue: typeof ax.formatValue === 'function' ? ax.formatValue : null,
    limit: normalizeLimit(ax.limit),
    defaultRange: Array.isArray(ax.defaultRange) && ax.defaultRange.length === 2 ? [ax.defaultRange[0], ax.defaultRange[1]] : null,
  };
}

export function normalizePlot(raw, idx = 0) {
  const p = raw && typeof raw === 'object' ? raw : {};
  const id = String(p.id || `plot_${idx}`);
  const label = String(p.label ?? p.title ?? id);
  const heightRatio = Number.isFinite(Number(p.heightRatio)) && Number(p.heightRatio) > 0
    ? Number(p.heightRatio)
    : 1;
  const minHeightPx = Number.isFinite(Number(p.minHeightPx)) && Number(p.minHeightPx) >= 48
    ? Number(p.minHeightPx)
    : 84;
  const collapsible = p.collapsible !== false;

  let axes;
  if (Array.isArray(p.axes) && p.axes.length > 0) {
    const seen = new Set();
    axes = [];
    p.axes.forEach((ax, aIdx) => {
      const norm = normalizeAxis(ax, aIdx === 0 ? id : `${id}_y${aIdx}`, label);
      if (seen.has(norm.id)) norm.id = `${norm.id}_${aIdx}`;
      seen.add(norm.id);
      axes.push(norm);
    });
  } else {
    axes = [normalizeAxis({
      id,
      side: p.side || 'left',
      label: p.axisLabel ?? p.unit ?? '',
      unit: p.unit ?? '',
      decimals: p.decimals ?? 3,
      autoPad: p.autoPad ?? 0.08,
      lockLabel: p.lockLabel ?? `Lock ${label}`,
      formatValue: p.formatValue,
      limit: p.limit,
      defaultRange: p.defaultRange,
    }, id, label)];
  }

  return {
    id,
    label,
    heightRatio,
    minHeightPx,
    collapsible,
    axes,
    meta: p.meta ?? null,
  };
}

export function normalizeSeries(raw, idx = 0, plotMap = new Map(), firstPlotId = null) {
  const s = raw && typeof raw === 'object' ? raw : {};
  const id = String(s.id || `series_${idx}`);
  let plotId = s.plotId != null ? String(s.plotId) : firstPlotId;
  if (!plotMap.has(plotId)) {
    plotId = firstPlotId;
  }
  const plot = plotMap.get(plotId);
  let axisId = s.axisId != null ? String(s.axisId) : (plot?.axes[0]?.id ?? null);
  if (plot && !plot.axes.some((a) => a.id === axisId)) {
    axisId = plot.axes[0]?.id ?? null;
  }
  const axis = plot?.axes.find((a) => a.id === axisId) || null;
  const derive = typeof s.derive === 'function' ? s.derive : null;
  const deriveBounds = typeof s.deriveBounds === 'function' ? s.deriveBounds : null;
  const integrateFrom = s.integrateFrom ? String(s.integrateFrom) : null;
  const hasExplicitCol = Number.isInteger(s.colIdx);
  const colIdx = hasExplicitCol ? s.colIdx : (derive || integrateFrom ? null : idx);

  return {
    id,
    plotId,
    axisId,
    colIdx,
    chIdx: Number.isInteger(s.chIdx) ? s.chIdx : colIdx,
    label: String(s.label ?? id),
    chipLabel: String(s.chipLabel ?? s.label ?? id),
    color: String(s.color || DEFAULT_PALETTE[idx % DEFAULT_PALETTE.length]),
    unit: s.unit != null ? String(s.unit) : (axis?.unit ?? ''),
    decimals: Number.isInteger(s.decimals) && s.decimals >= 0 ? s.decimals : (axis?.decimals ?? 3),
    defaultOn: s.defaultOn !== undefined ? !!s.defaultOn : true,
    envelope: s.envelope !== false,
    width: Number.isFinite(Number(s.width)) && Number(s.width) > 0 ? Number(s.width) : 1.25,
    derive,
    deriveBounds,
    integrateFrom,
    integrateScale: Number.isFinite(Number(s.integrateScale)) && Number(s.integrateScale) !== 0
      ? Number(s.integrateScale)
      : (1 / 3600), // default seconds -> hours (e.g. W -> Wh)
    maxGapSec: Number.isFinite(Number(s.maxGapSec)) && Number(s.maxGapSec) > 0 ? Number(s.maxGapSec) : 5.0,
    anchorKey: s.anchorKey ? String(s.anchorKey) : null,
    formatTooltip: typeof s.formatTooltip === 'function' ? s.formatTooltip : null,
    meta: s.meta ?? null,
  };
}

export function normalizeMarker(raw, idx = 0) {
  const m = raw && typeof raw === 'object' ? raw : {};
  const id = String(m.id || `marker_${idx}`);
  return {
    id,
    label: String(m.label ?? id),
    defaultOn: m.defaultOn !== undefined ? !!m.defaultOn : true,
    plotIds: m.plotIds === 'all' || Array.isArray(m.plotIds) ? m.plotIds : 'first',
    colorFor: typeof m.colorFor === 'function' ? m.colorFor : (() => String(m.color || '#f2f2f2')),
    selectedColor: String(m.selectedColor || '#ffd933'),
    labelFor: typeof m.labelFor === 'function' ? m.labelFor : null,
    formatTooltip: typeof m.formatTooltip === 'function' ? m.formatTooltip : null,
    pickable: m.pickable !== false,
  };
}

export function normalizeConfig(rawConfig = {}) {
  const cfg = rawConfig && typeof rawConfig === 'object' ? rawConfig : {};
  const rawPlots = Array.isArray(cfg.plots) ? cfg.plots : [];
  const plots = [];
  const plotMap = new Map();
  rawPlots.forEach((p, idx) => {
    const norm = normalizePlot(p, idx);
    if (plotMap.has(norm.id)) norm.id = `${norm.id}_${idx}`;
    plotMap.set(norm.id, norm);
    plots.push(norm);
  });

  // If caller provided series without plots, auto-create a single default plot.
  const rawSeries = Array.isArray(cfg.series) ? cfg.series : [];
  if (!plots.length && rawSeries.length) {
    const defPlot = normalizePlot({
      id: 'main',
      label: rawSeries[0]?.label || 'Plot',
      unit: rawSeries[0]?.unit || '',
    }, 0);
    plotMap.set(defPlot.id, defPlot);
    plots.push(defPlot);
  }

  const firstPlotId = plots[0]?.id ?? null;
  const series = [];
  const seenSeries = new Set();
  rawSeries.forEach((s, idx) => {
    const norm = normalizeSeries(s, idx, plotMap, firstPlotId);
    if (seenSeries.has(norm.id)) norm.id = `${norm.id}_${idx}`;
    seenSeries.add(norm.id);
    series.push(norm);
  });

  const markers = Array.isArray(cfg.markers)
    ? cfg.markers.map((m, idx) => normalizeMarker(m, idx))
    : [];

  const tl = cfg.timeline && typeof cfg.timeline === 'object' ? cfg.timeline : {};
  const rawWindows = Array.isArray(tl.windows) && tl.windows.length
    ? tl.windows.map(Number).filter((n) => Number.isFinite(n) && n > 0).sort((a, b) => a - b)
    : [...WINDOW_OPTIONS];
  const minSpanSec = Number.isFinite(Number(tl.minSpanSec)) && Number(tl.minSpanSec) > 0
    ? Number(tl.minSpanSec)
    : MIN_SPAN_SECONDS;
  const maxSpanSec = Number.isFinite(Number(tl.maxSpanSec)) && Number(tl.maxSpanSec) > minSpanSec
    ? Number(tl.maxSpanSec)
    : MAX_SPAN_SECONDS;
  const defaultWindowSec = Number.isFinite(Number(tl.defaultWindowSec)) && Number(tl.defaultWindowSec) > 0
    ? Math.max(minSpanSec, Math.min(maxSpanSec, Number(tl.defaultWindowSec)))
    : 10;
  const xMode = (tl.xMode === 'wallClock' || tl.xMode === 'elapsed') ? tl.xMode : 'relative';

  const timeline = {
    xMode,
    windows: rawWindows.length ? rawWindows : [...WINDOW_OPTIONS],
    defaultWindowSec,
    minSpanSec,
    maxSpanSec,
    liveLock: tl.liveLock !== undefined ? !!tl.liveLock : true,
    allowUnlockOnPan: tl.allowUnlockOnPan !== undefined ? !!tl.allowUnlockOnPan : true,
    persistKey: tl.persistKey ? String(tl.persistKey) : '',
  };

  const uiRaw = cfg.ui && typeof cfg.ui === 'object' ? cfg.ui : {};
  const ui = {
    title: uiRaw.title ? String(uiRaw.title) : '',
    showToolbar: uiRaw.showToolbar !== false,
    showChannels: uiRaw.showChannels !== false,
    showLimits: uiRaw.showLimits !== false,
    showLiveLock: uiRaw.showLiveLock !== false,
    showWindowSlider: uiRaw.showWindowSlider !== false,
    showWindowPresets: uiRaw.showWindowPresets !== false,
    showTiers: !!uiRaw.showTiers,
    showExport: !!uiRaw.showExport,
    extraActions: Array.isArray(uiRaw.extraActions) ? uiRaw.extraActions : [],
    mobileBreakpointPx: Number.isFinite(Number(uiRaw.mobileBreakpointPx)) && Number(uiRaw.mobileBreakpointPx) > 0
      ? Number(uiRaw.mobileBreakpointPx)
      : 640,
  };

  return {
    plots,
    series,
    markers,
    timeline,
    ui,
    formatTooltipFooter: typeof cfg.formatTooltipFooter === 'function' ? cfg.formatTooltipFooter : null,
  };
}

export function addPlotToConfig(config, plotSpec) {
  const norm = normalizeConfig(config);
  const next = normalizePlot(plotSpec, norm.plots.length);
  if (norm.plots.some((p) => p.id === next.id)) {
    return {
      ...norm,
      plots: norm.plots.map((p) => (p.id === next.id ? next : p)),
    };
  }
  return {
    ...norm,
    plots: [...norm.plots, next],
  };
}

export function removePlotFromConfig(config, plotId) {
  const norm = normalizeConfig(config);
  const id = String(plotId);
  return {
    ...norm,
    plots: norm.plots.filter((p) => p.id !== id),
    series: norm.series.filter((s) => s.plotId !== id),
  };
}

export function addSeriesToConfig(config, seriesSpec) {
  const norm = normalizeConfig(config);
  const plotMap = new Map(norm.plots.map((p) => [p.id, p]));
  const firstPlotId = norm.plots[0]?.id ?? null;
  const next = normalizeSeries(seriesSpec, norm.series.length, plotMap, firstPlotId);
  if (norm.series.some((s) => s.id === next.id)) {
    return {
      ...norm,
      series: norm.series.map((s) => (s.id === next.id ? next : s)),
    };
  }
  return {
    ...norm,
    series: [...norm.series, next],
  };
}

export function removeSeriesFromConfig(config, seriesId) {
  const norm = normalizeConfig(config);
  const id = String(seriesId);
  return {
    ...norm,
    series: norm.series.filter((s) => s.id !== id),
  };
}
