import test from 'node:test';
import assert from 'node:assert/strict';

import {
  normalizeConfig,
  addPlotToConfig,
  removePlotFromConfig,
  addSeriesToConfig,
  removeSeriesFromConfig,
  formatSpanLabel,
  nearestWindowIndex,
  WINDOW_OPTIONS,
} from '../src/config.js';
import { SampleRing } from '../src/ring.js';
import { buildSeries, integrateSeries } from '../src/log/view.js';
import { exportCsv } from '../src/log/export.js';
import {
  parseCsvDataset,
  LiveRingDataSource,
  OfflineDataSource,
} from '../src/datasource.js';

test('normalizeConfig: N plots, shorthand & multi left/right Y-axes, dynamic add/remove mutations', () => {
  const cfg = normalizeConfig({
    plots: [
      {
        id: 'vt',
        label: 'Voltage & Temp',
        heightRatio: 1.5,
        axes: [
          { id: 'v', side: 'left', unit: 'V', decimals: 4 },
          { id: 't', side: 'right', unit: '°C', decimals: 1, limit: { mode: 'manual', min: 15, max: 85 } },
        ],
      },
      { id: 'curr', label: 'Current', unit: 'A', decimals: 3 },
      { id: 'pwr', label: 'Power', unit: 'W' },
    ],
    series: [
      { id: 'vbus', plotId: 'vt', axisId: 'v', colIdx: 0, label: 'VBUS' },
      { id: 'temp', plotId: 'vt', axisId: 't', colIdx: 2, label: 'Temp' },
      { id: 'ibus', plotId: 'curr', colIdx: 1, label: 'IBUS' },
      { id: 'power', plotId: 'pwr', label: 'Power', derive: (s) => s.get('vbus') * s.get('ibus') },
    ],
    timeline: { defaultWindowSec: 30, liveLock: false, persistKey: 'test-key' },
  });

  assert.equal(cfg.plots.length, 3);
  assert.equal(cfg.plots[0].axes.length, 2);
  assert.equal(cfg.plots[0].axes[0].side, 'left');
  assert.equal(cfg.plots[0].axes[1].side, 'right');
  assert.deepEqual(cfg.plots[0].axes[1].limit, { mode: 'manual', min: 15, max: 85 });
  assert.equal(cfg.plots[1].axes.length, 1);
  assert.equal(cfg.plots[1].axes[0].unit, 'A');
  assert.equal(cfg.series[2].axisId, 'curr');
  assert.equal(cfg.series[3].colIdx, null);
  assert.equal(cfg.timeline.liveLock, false);
  assert.equal(cfg.timeline.defaultWindowSec, 30);

  // Add & remove plot + series dynamically
  const with4 = addPlotToConfig(cfg, { id: 'aux', label: 'Aux', unit: 'mV' });
  assert.equal(with4.plots.length, 4);
  const withAuxSeries = addSeriesToConfig(with4, { id: 'aux1', plotId: 'aux', colIdx: 3, label: 'AUX1' });
  assert.equal(withAuxSeries.series.length, 5);
  assert.equal(withAuxSeries.series[4].axisId, 'aux');

  const withoutAuxSeries = removeSeriesFromConfig(withAuxSeries, 'aux1');
  assert.equal(withoutAuxSeries.series.length, 4);
  const withoutPwr = removePlotFromConfig(withoutAuxSeries, 'pwr');
  assert.equal(withoutPwr.plots.length, 3);
  assert.equal(withoutPwr.series.some((s) => s.plotId === 'pwr'), false);

  // Window helpers
  assert.equal(formatSpanLabel(0.25), '250ms');
  assert.equal(formatSpanLabel(90), '1.5m');
  assert.equal(WINDOW_OPTIONS[nearestWindowIndex(55)], 60);
});

test('buildSeries: generic declarative derive() and integrateFrom series pipelines', () => {
  const ring = new SampleRing([{ id: 'v' }, { id: 'i' }], 256);
  const t0 = 1_000_000;
  for (let s = 0; s <= 100; s++) {
    ring.pushRow(t0 + s * 1_000_000, [10.0, 2.0]); // constant 20 W
  }

  const cfg = normalizeConfig({
    plots: [
      { id: 'vi', label: 'V & I', axes: [{ id: 'v', side: 'left', unit: 'V' }, { id: 'i', side: 'right', unit: 'A' }] },
      { id: 'pe', label: 'Power & Energy', axes: [{ id: 'w', side: 'left', unit: 'W' }, { id: 'wh', side: 'right', unit: 'Wh' }] },
    ],
    series: [
      { id: 'v', plotId: 'vi', axisId: 'v', colIdx: 0, label: 'V' },
      { id: 'i', plotId: 'vi', axisId: 'i', colIdx: 1, label: 'I' },
      { id: 'p', plotId: 'pe', axisId: 'w', label: 'Power', derive: (s) => s.get('v') * s.get('i') },
      { id: 'e', plotId: 'pe', axisId: 'wh', label: 'Energy', integrateFrom: 'p', integrateScale: 1 / 3600 },
    ],
  });

  const built = buildSeries({
    a: t0,
    b: t0 + 100 * 1_000_000,
    t0Us: t0,
    plotPx: 500,
    seriesSpecs: cfg.series,
    ring,
    chunks: [],
  });

  const pArr = built.ysById.get('p');
  const eArr = built.ysById.get('e');
  assert.equal(pArr.length, 101);
  assert.ok(Math.abs(pArr[50] - 20.0) < 1e-9);
  const expectedWh = (20.0 * 100) / 3600;
  assert.ok(Math.abs(eArr[100] - expectedWh) < 1e-9, `expected ${expectedWh} Wh, got ${eArr[100]}`);

  // Direct integrateSeries sanity (custom scale = 1 for raw area)
  const area = integrateSeries([0, 1, 2], [2, 2, 2], { scale: 1 });
  assert.deepEqual(Array.from(area), [0, 2, 4]);

  // Generic CSV export
  const csvBlob = exportCsv({ xs: built.xs.subarray(0, 3), ysById: built.ysById, series: cfg.series });
  assert.equal(csvBlob.type, 'text/csv;charset=utf-8');
});

test('OfflineDataSource: CSV/JSON import, automatic multi-tier client-side rollups, zero-network zoom', async () => {
  const csv = [
    't_s,vbus_v,ibus_a,"Board Temp (°C)"',
    '0.0,5.00,1.00,30.5',
    '0.5,5.10,1.20,31.0',
    '1.0,9.00,2.00,32.5',
    '1.5,9.05,2.10,33.0',
  ].join('\n');

  const parsed = parseCsvDataset(csv);
  assert.equal(parsed.n, 4);
  assert.equal(parsed.schema.length, 3);
  assert.equal(parsed.schema[0].id, 'vbus');
  assert.equal(parsed.schema[0].unit, 'V');
  assert.equal(parsed.schema[2].unit, '°C');
  assert.equal(parsed.tUs[2], 1_000_000);
  assert.ok(Math.abs(parsed.columns[0][2] - 9.0) < 1e-5);

  const csvDs = OfflineDataSource.fromCsv(csv);
  assert.deepEqual(csvDs.getBounds(), { startUs: 0, endUs: 1_500_000 });
  const reqRes = await csvDs.requestViewport(0, 1_500_000);
  assert.equal(reqRes.fetched, 0);

  // Large offline dataset (10,000 samples over 1000s @ 10 Hz) builds client-side rollups automatically!
  const n = 10_000;
  const tUs = new Float64Array(n);
  const vCol = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    tUs[i] = i * 100_000; // 10 Hz -> 1000 s total
    vCol[i] = i === 5000 ? 18.0 : 5.0; // transient spike at 500s
  }
  const bigDs = OfflineDataSource.fromArrays({
    id: 'big-offline',
    tUs,
    columns: [vCol],
    schema: [{ id: 'v', label: 'V', unit: 'V', colIdx: 0 }],
    rollupThreshold: 1000,
  });

  // Should have built t1s and t10s rollups in HistStore
  assert.ok(bigDs.hist.chunks.has('raw'));
  assert.ok(bigDs.hist.chunks.has('t1s'), 'built client-side t1s rollup');
  assert.ok(bigDs.hist.chunks.has('t10s'), 'built client-side t10s rollup');

  // Zoomed out to full 1000s -> selects coarse rollup tier with spike preserved in max envelope!
  const coarse = bigDs.getChunks(0, 1_000_000_000, 500);
  assert.ok(coarse.tier !== 'raw', `zoomed out should use rollup tier, got ${coarse.tier}`);
  assert.ok(coarse.chunks.length === 1);
  const maxSpike = Math.max(...Array.from(coarse.chunks[0].max[0]));
  assert.ok(maxSpike >= 17.99, `rollup max envelope must preserve 18V spike, got ${maxSpike}`);

  // Zoomed into 2 seconds -> selects raw tier
  const fine = bigDs.getChunks(499_000_000, 501_000_000, 600);
  assert.equal(fine.tier, 'raw');

  // LiveRingDataSource push + markers + subscription
  let updates = 0;
  const liveDs = new LiveRingDataSource({ columns: [{ id: 'v' }, { id: 'i' }] });
  const off = liveDs.onUpdate(() => updates++);
  liveDs.push(1_000_000, [5.0, 1.0]);
  liveDs.addMarker('ev', { tUs: 1_000_000, label: 'Start' });
  assert.equal(updates, 2);
  assert.equal(liveDs.getMarkers('ev').length, 1);
  off();
});
