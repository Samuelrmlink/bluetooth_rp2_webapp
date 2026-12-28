// tsgraph-lite: Ultra-lightweight pure Canvas2D time-series graphing core.
// ZERO uPlot, ZERO LOD/HistStore/IDB/export, ZERO toolbar shell.

export {
  CanvasPlot,
  generateLinearTicks,
  generateTimeTicks,
  formatLinearTick,
  formatElapsedTick,
  formatWallClockTick,
  nearestIndex,
  lowerBoundX,
  isCoarsePointerDevice,
} from './canvas-plot.js';

export {
  TSGRAPH_CSS,
  TSGRAPH_STYLE_ID,
  acquireTsGraphStyle,
  releaseTsGraphStyle,
} from './styles.js';

export { makeSplitter, clamp } from './splitter.js';

export {
  WINDOW_OPTIONS,
  WINDOW_LABELS,
  MIN_SPAN_SECONDS,
  MAX_SPAN_SECONDS,
  DEFAULT_PALETTE,
  formatSpanLabel,
  nearestWindowIndex,
  normalizeLimit,
  normalizeAxis,
  normalizePlot,
  normalizeSeries,
  normalizeMarker,
  normalizeConfig,
  addPlotToConfig,
  removePlotFromConfig,
  addSeriesToConfig,
  removeSeriesFromConfig,
} from './config.js';

export { SampleRing, ringLowerBound, DEFAULT_MAX_CAP } from './ring-core.js';

export {
  LiveRingDataSource,
  MemoryDataSource,
  MemoryDataSource as OfflineDataSource,
  buildLiteSeries,
} from './datasource-lite.js';

export {
  LockStepChartGroup,
  withGaps,
  fmtClock,
  fmtWallClock,
  formatSeriesValue,
  classifyTouchGesture,
  computePinchRange,
  resolveAxisYRange,
  detectOffscreenClipping,
  persistPlotRatios,
  loadPlotRatios,
} from './chart-lite.js';
