// CSV / TSV / JSON export wrapper binding btgw-meter-log IndexedDB cache into tsgraph's exporter.

import {
  TIMESTAMP_FORMATS,
  timestampHeader,
  formatTimestamp,
  inferWallBaseMs,
  csvHeader,
  chunkCsv,
  ringCsv,
  runExport as baseRunExport,
  downloadBlob,
} from '../../../../../../../web/js/libs/tsgraph/src/log/export.js';
import { meterIdb } from './idb.js';

export {
  TIMESTAMP_FORMATS,
  timestampHeader,
  formatTimestamp,
  inferWallBaseMs,
  csvHeader,
  chunkCsv,
  ringCsv,
  downloadBlob,
};

export function runExport(o) {
  return baseRunExport({ idb: meterIdb, ...o });
}
