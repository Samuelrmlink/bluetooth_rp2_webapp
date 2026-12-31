// tsgraph-lod: Optional lazy-loaded LOD / History / IDB / Rollup / CSV Export add-on.
import './ring.js';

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
  OfflineDataSource,
  BackendLodDataSource,
} from './datasource.js';
