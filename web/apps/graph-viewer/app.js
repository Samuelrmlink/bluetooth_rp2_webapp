// Standalone zero-BTGW demo & offline viewer importing tsgraph.js directly.

import {
  createTimeSeriesGraph,
  LiveRingDataSource,
  OfflineDataSource,
  DEFAULT_PALETTE,
} from '../../js/libs/tsgraph.js';

const DEMO_COLUMNS = [
  { id: 'vbus', scale: 1 },
  { id: 'ibus', scale: 1 },
  { id: 'temp', scale: 1 },
  { id: 'aux', scale: 1 },
];

function buildDemoConfig({ liveLock = true } = {}) {
  return {
    plots: [
      {
        id: 'volt_temp',
        label: 'Voltage & Temperature',
        heightRatio: 1.2,
        axes: [
          { id: 'volt', side: 'left', label: 'Voltage (V)', unit: 'V', decimals: 3 },
          { id: 'temp', side: 'right', label: 'Temp (°C)', unit: '°C', decimals: 1, color: '#c084fc' },
        ],
      },
      {
        id: 'curr',
        label: 'Current',
        heightRatio: 1.0,
        axes: [
          { id: 'curr', side: 'left', label: 'Current (A)', unit: 'A', decimals: 3 },
        ],
      },
      {
        id: 'power_energy',
        label: 'Power & Energy (Derived)',
        heightRatio: 1.0,
        axes: [
          { id: 'pwr', side: 'left', label: 'Power (W)', unit: 'W', decimals: 2, color: '#3f95e0' },
          { id: 'wh', side: 'right', label: 'Energy (Wh)', unit: 'Wh', decimals: 4, color: '#f59e0b' },
        ],
      },
    ],
    series: [
      { id: 'vbus', plotId: 'volt_temp', axisId: 'volt', colIdx: 0, label: 'VBUS', color: '#4fd07f', unit: 'V', decimals: 3 },
      { id: 'temp', plotId: 'volt_temp', axisId: 'temp', colIdx: 2, label: 'Board Temp', color: '#c084fc', unit: '°C', decimals: 1 },
      { id: 'ibus', plotId: 'curr', axisId: 'curr', colIdx: 1, label: 'IBUS', color: '#e0625e', unit: 'A', decimals: 3 },
      {
        id: 'power',
        plotId: 'power_energy',
        axisId: 'pwr',
        label: 'Power',
        color: '#3f95e0',
        unit: 'W',
        decimals: 2,
        derive: (s) => s.get('vbus') * s.get('ibus'),
      },
      {
        id: 'energy',
        plotId: 'power_energy',
        axisId: 'wh',
        label: 'Energy',
        color: '#f59e0b',
        unit: 'Wh',
        decimals: 4,
        envelope: false,
        integrateFrom: 'power',
        integrateScale: 1 / 3600,
      },
    ],
    markers: [
      {
        id: 'events',
        label: 'Load Steps',
        defaultOn: true,
        plotIds: 'all',
        colorFor: (ev) => (ev.kind === 'step_up' ? '#f59e0b' : '#38bdf8'),
        labelFor: (ev) => ev.label || '',
      },
    ],
    timeline: {
      xMode: 'relative',
      defaultWindowSec: 15,
      liveLock,
      allowUnlockOnPan: true,
      persistKey: 'tsgraph-standalone-demo',
    },
    ui: {
      showToolbar: true,
      showChannels: true,
      showLimits: true,
      showLiveLock: true,
      showWindowSlider: true,
      showWindowPresets: true,
      showExport: true,
      mobileBreakpointPx: 640,
    },
  };
}

function synthSample(tSec) {
  const phase = tSec % 20;
  const stage = phase < 6 ? 5 : (phase < 13 ? 9 : 20);
  const v = stage + 0.08 * Math.sin(tSec * 2.1) + 0.02 * Math.sin(tSec * 19);
  const i = (stage === 5 ? 0.5 : (stage === 9 ? 1.4 : 2.6)) + 0.25 * Math.sin(tSec * 0.9) + (Math.sin(tSec * 7.3) > 0.95 ? 0.8 : 0);
  const temp = 28 + 0.35 * (v * i) + 0.6 * Math.sin(tSec * 0.2);
  const aux = 1.65 + 0.4 * Math.cos(tSec * 1.3);
  return [v, i, temp, aux];
}

function buildOfflineDemoSource(nSamples = 50_000, dtUs = 50_000) {
  const tUs = new Float64Array(nSamples);
  const vCol = new Float32Array(nSamples);
  const iCol = new Float32Array(nSamples);
  const tCol = new Float32Array(nSamples);
  const aCol = new Float32Array(nSamples);
  const events = [];
  const t0 = 1_000_000;
  for (let k = 0; k < nSamples; k++) {
    const t = t0 + k * dtUs;
    const sec = k * dtUs * 1e-6;
    tUs[k] = t;
    const [v, i, temp, aux] = synthSample(sec);
    vCol[k] = v;
    iCol[k] = i;
    tCol[k] = temp;
    aCol[k] = aux;
    if (k > 0 && k % 10_000 === 0) {
      events.push({ tUs: t, kind: (k / 10_000) % 2 === 0 ? 'step_down' : 'step_up', label: `Step #${k / 10_000}` });
    }
  }
  return OfflineDataSource.fromArrays({
    id: 'offline-50k',
    tUs,
    columns: [vCol, iCol, tCol, aCol],
    schema: DEMO_COLUMNS,
    t0Us: t0,
    markers: { events },
  });
}

function configFromOfflineSchema(schema, persistKey = 'tsgraph-offline-file') {
  const plots = [];
  const series = [];
  const list = Array.isArray(schema) && schema.length ? schema : [{ id: 'ch0', label: 'Ch 1', unit: '', colIdx: 0 }];
  // Group up to 2 columns per plot if same unit, else separate stacked plots (up to 4 plots)
  const byUnit = new Map();
  for (const col of list) {
    const key = (col.unit || col.id).toLowerCase();
    if (!byUnit.has(key)) byUnit.set(key, []);
    byUnit.get(key).push(col);
  }
  let sIdx = 0;
  for (const [uKey, cols] of byUnit.entries()) {
    const plotId = `p_${uKey.replace(/[^a-z0-9]/g, '_') || plots.length}`;
    const unit = cols[0].unit || '';
    plots.push({
      id: plotId,
      label: cols.length === 1 ? cols[0].label : (unit ? `Channels (${unit})` : cols.map((c) => c.label).join(' / ')),
      unit,
    });
    for (const c of cols) {
      series.push({
        id: c.id,
        plotId,
        axisId: plotId,
        colIdx: c.colIdx,
        label: c.label,
        unit: c.unit,
        color: DEFAULT_PALETTE[sIdx % DEFAULT_PALETTE.length],
        decimals: 3,
      });
      sIdx++;
    }
  }
  return {
    plots,
    series,
    timeline: {
      xMode: 'relative',
      defaultWindowSec: 30,
      liveLock: false,
      allowUnlockOnPan: true,
      persistKey,
    },
    ui: {
      showToolbar: true,
      showChannels: true,
      showLimits: true,
      showLiveLock: true,
      showWindowSlider: true,
      showExport: true,
      mobileBreakpointPx: 640,
    },
  };
}

const host = document.getElementById('graph-host');
const modeSel = document.getElementById('mode-sel');
const metaLbl = document.getElementById('meta-lbl');
const fileInput = document.getElementById('file-input');
const dropZone = document.getElementById('drop-zone');
const dropOverlay = document.getElementById('drop-overlay');
const cfgDrawer = document.getElementById('cfg-drawer');
const cfgJsonEl = document.getElementById('cfg-json');
const cfgErrEl = document.getElementById('cfg-err');

let liveTimer = null;
let liveDs = null;
let liveTUs = 1_000_000;
let extraPlotSeq = 0;
let rafId = 0;

function stopLive() {
  if (liveTimer) {
    clearInterval(liveTimer);
    liveTimer = null;
  }
}

const view = createTimeSeriesGraph(host, buildDemoConfig({ liveLock: true }), null);

function syncConfigEditor() {
  const serializable = {
    plots: view.config.plots.map((p) => ({
      id: p.id,
      label: p.label,
      heightRatio: p.heightRatio,
      axes: p.axes.map((a) => ({ id: a.id, side: a.side, label: a.label, unit: a.unit })),
    })),
    series: view.config.series.map((s) => ({
      id: s.id,
      plotId: s.plotId,
      axisId: s.axisId,
      colIdx: s.colIdx,
      label: s.label,
      color: s.color,
      unit: s.unit,
      integrateFrom: s.integrateFrom || undefined,
    })),
    timeline: {
      xMode: view.config.timeline.xMode,
      defaultWindowSec: view.config.timeline.defaultWindowSec,
      liveLock: view.chart.live,
    },
  };
  cfgJsonEl.value = JSON.stringify(serializable, null, 2);
}

function startLiveDemo() {
  stopLive();
  liveDs = new LiveRingDataSource({ id: 'live-demo', columns: DEMO_COLUMNS, cap: 8192 });
  liveTUs = 1_000_000;
  // Pre-seed 20 seconds @ 20 Hz so graph is immediately populated
  for (let i = 0; i < 400; i++) {
    const t = liveTUs + i * 50_000;
    const sec = i * 0.05;
    liveDs.push(t, synthSample(sec));
    if (i > 0 && i % 120 === 0) {
      liveDs.addMarker('events', { tUs: t, kind: i % 240 === 0 ? 'step_down' : 'step_up', label: `Step @ ${sec.toFixed(0)}s` });
    }
  }
  liveTUs += 400 * 50_000;

  view.setConfig(buildDemoConfig({ liveLock: true }));
  view.setDataSource(liveDs);
  view.setLiveLock(true);
  view.setWindowSeconds(15);
  syncConfigEditor();

  liveTimer = setInterval(() => {
    const sec = (liveTUs - 1_000_000) * 1e-6;
    liveDs.push(liveTUs, synthSample(sec));
    if (Math.round(sec * 20) % 200 === 0) {
      liveDs.addMarker('events', { tUs: liveTUs, kind: 'step_up', label: `Pulse ${sec.toFixed(0)}s` });
    }
    liveTUs += 50_000;
    metaLbl.textContent = `Live · ${liveDs.ring.n} samples · 20 Hz`;
    view.setStatus(`${liveDs.ring.n} pts`);
  }, 50);
}

function startOfflineDemo() {
  stopLive();
  const ds = buildOfflineDemoSource(50_000, 50_000);
  view.setConfig(buildDemoConfig({ liveLock: false }));
  view.setDataSource(ds, { fitRange: true });
  view.setLiveLock(false);
  metaLbl.textContent = `Offline · ${ds.n.toLocaleString()} samples · ${Object.keys(ds.hist.chunks).length || ds.hist.chunks.size} LOD tiers`;
  view.setStatus(`${ds.n.toLocaleString()} pts (offline rollups)`);
  syncConfigEditor();
}

async function loadFile(file) {
  if (!file) return;
  stopLive();
  const text = await file.text();
  let ds;
  if (file.name.toLowerCase().endsWith('.json')) {
    ds = OfflineDataSource.fromJson(JSON.parse(text), { id: file.name });
  } else {
    ds = OfflineDataSource.fromCsv(text, { id: file.name });
  }
  view.setConfig(configFromOfflineSchema(ds.schema));
  view.setDataSource(ds, { fitRange: true });
  view.setLiveLock(false);
  metaLbl.textContent = `File: ${file.name} · ${ds.n.toLocaleString()} rows`;
  view.setStatus(`${ds.n.toLocaleString()} rows · ${ds.schema.length} ch`);
  syncConfigEditor();
}

modeSel.addEventListener('change', () => {
  if (modeSel.value === 'offline') startOfflineDemo();
  else startLiveDemo();
});

document.getElementById('btn-import').addEventListener('click', () => fileInput.click());
fileInput.addEventListener('change', () => {
  if (fileInput.files?.[0]) loadFile(fileInput.files[0]).catch((e) => { cfgErrEl.textContent = e.message; });
  fileInput.value = '';
});

document.getElementById('btn-add-plot').addEventListener('click', () => {
  extraPlotSeq++;
  const pid = `aux_${extraPlotSeq}`;
  view.addPlot({
    id: pid,
    label: `Aux Signal #${extraPlotSeq}`,
    unit: 'V',
    heightRatio: 0.85,
  });
  view.addSeries({
    id: `aux_s_${extraPlotSeq}`,
    plotId: pid,
    axisId: pid,
    colIdx: 3,
    label: `Aux ${extraPlotSeq}`,
    color: DEFAULT_PALETTE[(extraPlotSeq + 4) % DEFAULT_PALETTE.length],
    unit: 'V',
    decimals: 3,
  });
  syncConfigEditor();
});

document.getElementById('btn-rm-plot').addEventListener('click', () => {
  if (view.config.plots.length <= 1) return;
  const last = view.config.plots[view.config.plots.length - 1];
  view.removePlot(last.id);
  syncConfigEditor();
});

document.getElementById('btn-cfg').addEventListener('click', () => {
  cfgDrawer.hidden = !cfgDrawer.hidden;
  if (!cfgDrawer.hidden) syncConfigEditor();
  view.resize();
});
document.getElementById('btn-close-cfg').addEventListener('click', () => {
  cfgDrawer.hidden = true;
  view.resize();
});
document.getElementById('btn-apply-cfg').addEventListener('click', () => {
  cfgErrEl.textContent = '';
  try {
    const parsed = JSON.parse(cfgJsonEl.value);
    view.setConfig(parsed);
    view.resize();
  } catch (e) {
    cfgErrEl.textContent = String(e?.message || e);
  }
});

dropZone.addEventListener('dragover', (e) => {
  e.preventDefault();
  dropOverlay.hidden = false;
});
dropZone.addEventListener('dragleave', (e) => {
  if (e.target === dropZone) dropOverlay.hidden = true;
});
dropZone.addEventListener('drop', (e) => {
  e.preventDefault();
  dropOverlay.hidden = true;
  const f = e.dataTransfer?.files?.[0];
  if (f) loadFile(f).catch((err) => { metaLbl.textContent = `Import error: ${err.message}`; });
});

function tick() {
  view.render();
  rafId = requestAnimationFrame(tick);
}

startLiveDemo();
rafId = requestAnimationFrame(tick);

// Expose handle for Playwright / console inspection
window.__tsgraphDemo = { view, startLiveDemo, startOfflineDemo, loadFile };
window.addEventListener('beforeunload', () => {
  cancelAnimationFrame(rafId);
  stopLive();
  view.dispose();
});
