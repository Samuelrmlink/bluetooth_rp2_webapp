// CSV export wrapper binding btgw-meter-log IndexedDB cache into tsgraph's exporter.

import {
  csvHeader,
  chunkCsv,
  ringCsv,
  runExport as baseRunExport,
  downloadBlob,
} from '../../../../../../../web/js/libs/tsgraph/src/log/export.js';
import { meterIdb } from './idb.js';

export { csvHeader, chunkCsv, ringCsv, downloadBlob };

export function runExport(o) {
  return baseRunExport({ idb: meterIdb, ...o });
}
