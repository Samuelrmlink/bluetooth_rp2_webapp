// tsgraph v2: Full pure-Canvas2D time-series graphing library (Zero uPlot).
// Combines tsgraph-lite core + tsgraph-lod history/IDB/export + tsgraph-shell UI.

export {
  CanvasPlot,
  generateLinearTicks,
  generateTimeTicks,
  formatLinearTick,
  formatElapsedTick,
  formatWallClockTick,
  nearestIndex,
  lowerBoundX,
} from './canvas-plot.js';

export {
  UPLOT_CSS,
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

export { SampleRing, ringLowerBound, DEFAULT_MAX_CAP } from './ring.js';

export {
  MemoryDataSource,
  buildLiteSeries,
} from './datasource-lite.js';

export {
  mergeIntervals,
  subtractIntervals,
  overlaps,
  totalLength,
} from './log/intervals.js';

export {
  createIdbCache,
  idbAvailable,
  sessKey,
  chunkKey,
  putChunk,
  getChunk,
  listSession,
  listAll,
  enforceDiskBudget,
  clearSerial,
  diskUsage,
  requestPersist,
} from './log/idb.js';

export {
  HistBudget,
  HistStore,
  MOBILE_RAM_LIMIT_BYTES,
  DESKTOP_RAM_LIMIT_BYTES,
  isCoarsePointerDevice,
  defaultRamLimitBytes,
} from './log/histstore.js';

export {
  TIERS,
  TIER_BUCKET_US,
  TIER_BIT,
  TIER_MASK_HIGH_RES,
  TIER_MASK_COARSE,
  CH_ENERGY,
  tierIndex,
  applyHighResCap,
  chooseTier,
  isViewportFetchRelevant,
  chooseOverviewTier,
  nextRequest,
  stepUs,
  tiersOfMask,
  lowerBound,
  chunkBytes,
  chunkFromRing,
  chunkFromBatch,
  chunkFromRollup,
  buildRollupChunkFromRaw,
} from './log/planner.js';

export {
  coverageBands,
  holeUs,
  LOADING,
  REFINING,
  NODATA,
} from './log/bands.js';

export {
  buildSeries,
  integrateSeries,
  integrateEnergyWh,
  deriveSeries,
  energyAt,
  CH_IDX_POWER,
  CH_IDX_ENERGY,
  ENERGY_MAX_GAP_S,
} from './log/view.js';

export {
  ViewportLoader,
  chooseViewportTier,
  retainLogPageChunk,
  sessionBoundsFor,
  sourceTiersMask,
  hasCoarseFallbackCovering,
} from './log/viewport-loader.js';

export {
  TIMESTAMP_FORMATS,
  timestampHeader,
  formatTimestamp,
  inferWallBaseMs,
  exportCsv,
  csvHeader,
  chunkCsv,
  ringCsv,
  runExport,
  downloadBlob,
} from './log/export.js';

export {
  parseCsvDataset,
  LiveRingDataSource,
  OfflineDataSource,
  BackendLodDataSource,
} from './datasource.js';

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

export {
  TimeSeriesGraphView,
  createTimeSeriesGraph,
} from './shell.js';

export {
  GraphKeyboard,
  attachGraphKeyboard,
  openChannelPicker,
  standardGraphHints,
} from './keyboard.js';
