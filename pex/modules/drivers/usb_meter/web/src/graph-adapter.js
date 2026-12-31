// Thin USB Meter configuration builder & DataSource adapter for tsgraph.
// Translates any meter's channels[] schema (KM003C, KM001, future 4-axis meters)
// + UsbMeterStore into declarative tsgraph config & DataSource.

import { AXIS_META, METER_AXIS } from './protocol.js';
import { CH_IDX_POWER, CH_IDX_ENERGY, energyAt } from '../../../../../../web/js/libs/tsgraph/src/log/view.js';
import { BackendLodDataSource } from '../../../../../../web/js/libs/tsgraph/src/datasource.js';

export const ENERGY_CHANNEL_ID = 'energy_wh';
export const ENERGY_CHANNEL_SPEC = Object.freeze({
  chIdx: CH_IDX_ENERGY,
  id: ENERGY_CHANNEL_ID,
  label: 'Energy',
  chipLabel: 'Energy (Wh)',
  unit: 'Wh',
  decimals: 4,
  color: '#f59e0b',
  defaultOn: false,
});

const AXIS_ORDER = [
  METER_AXIS.VOLT,
  METER_AXIS.CURR,
  METER_AXIS.POWER,
  METER_AXIS.ENERGY,
  METER_AXIS.TEMP,
  METER_AXIS.OTHER,
];

const COLOR_PD_MSG = 'rgba(242,242,242,1)';
const COLOR_PD_CONNECT = 'rgba(102,230,140,1)';
const COLOR_PD_DISCONNECT = 'rgba(255,89,77,1)';
const COLOR_PD_RESET = 'rgba(255,128,0,1)';
const COLOR_PD_SELECTED = 'rgba(255,217,51,1)';
const COLOR_USB = 'rgba(115,166,242,1)';
const COLOR_USB_SELECTED = 'rgba(255,64,51,1)';

// Formats a USB meter channel tooltip value (with mWh sub-display, + current sign, and min–max spread).
export function formatChannelTooltipValue(ch, axis, val, minVal = NaN, maxVal = NaN) {
  if (!Number.isFinite(val)) return '--';
  let txt;
  if (axis === METER_AXIS.ENERGY && Math.abs(val) > 0 && Math.abs(val) < 0.1) {
    txt = `${val.toFixed(ch.decimals)} ${ch.unit} (${(val * 1000).toFixed(2)} mWh)`;
  } else {
    const sign = axis === METER_AXIS.CURR && val >= 0 ? '+' : '';
    txt = ch.unit ? `${sign}${val.toFixed(ch.decimals)} ${ch.unit}` : `${sign}${val.toFixed(ch.decimals)}`;
  }
  if (Number.isFinite(minVal) && Number.isFinite(maxVal) && Math.abs(maxVal - minVal) > 1e-6) {
    const rDec = ch.decimals > 3 ? 3 : ch.decimals;
    txt += ` (${minVal.toFixed(rDec)}–${maxVal.toFixed(rDec)})`;
  }
  return txt;
}

// Groups any meter's channels[] schema into ordered subplot specs.
export function buildAxisGroups(channels, { includeComputedPower = false, includeComputedEnergy = false } = {}) {
  const list = Array.isArray(channels) ? channels : [];
  const byAxis = new Map();
  let hasVolt = false;
  let hasCurr = false;
  let hasPower = false;
  let hasEnergy = false;

  list.forEach((ch, idx) => {
    const axis = ch.axis ?? METER_AXIS.OTHER;
    if (axis === METER_AXIS.VOLT) hasVolt = true;
    if (axis === METER_AXIS.CURR) hasCurr = true;
    if (axis === METER_AXIS.POWER) hasPower = true;
    if (axis === METER_AXIS.ENERGY) hasEnergy = true;
    if (!byAxis.has(axis)) byAxis.set(axis, []);
    byAxis.get(axis).push({
      chIdx: idx,
      id: ch.id,
      label: ch.label,
      unit: ch.unit,
      decimals: ch.decimals ?? 3,
      color: ch.color || '#40cce8',
      defaultOn: !!ch.defaultOn,
    });
  });

  if (includeComputedPower && hasVolt && hasCurr && !hasPower) {
    byAxis.set(METER_AXIS.POWER, [{
      chIdx: CH_IDX_POWER,
      id: 'power_calc',
      label: 'Power',
      unit: 'W',
      decimals: 3,
      color: '#3f95e0',
      defaultOn: true,
    }]);
  }

  if (includeComputedEnergy && hasVolt && hasCurr && !hasEnergy) {
    byAxis.set(METER_AXIS.ENERGY, [{ ...ENERGY_CHANNEL_SPEC }]);
  }

  const groups = [];
  for (const axis of AXIS_ORDER) {
    const chs = byAxis.get(axis);
    if (!chs || !chs.length) continue;
    const meta = AXIS_META[axis] || AXIS_META[METER_AXIS.OTHER];
    const unit = chs[0].unit || meta.unit;
    groups.push({
      axis,
      key: meta.key,
      title: meta.title,
      unit,
      lockLabel: meta.lockLabel,
      channels: chs,
    });
  }
  return groups;
}

function buildSeriesSpec(ch, g, plotId, axisId) {
  return {
    id: ch.id,
    plotId,
    axisId,
    colIdx: ch.chIdx >= 0 ? ch.chIdx : null,
    chIdx: ch.chIdx,
    label: ch.label,
    chipLabel: ch.chipLabel || ch.label,
    color: ch.color,
    unit: ch.unit,
    decimals: ch.decimals,
    defaultOn: ch.defaultOn,
    envelope: ch.chIdx !== CH_IDX_ENERGY,
    integrateFrom: ch.chIdx === CH_IDX_ENERGY ? 'power_calc' : null,
    formatTooltip: (val, minVal, maxVal) => formatChannelTooltipValue(ch, g.axis, val, minVal, maxVal),
    meta: { axis: g.axis, ch },
  };
}

// Translates USB meter channels[] into a declarative tsgraph configuration.
// Default mode: Voltage & Current combined on ONE plot sharing ONE vertical axis
// (`combineVI: true`, `separateYAxes: false`).
// Options:
// - `combineVI`: true -> V & I share one plot; false -> separate stacked plots with visible splitter
// - `separateYAxes`: true -> each metric sharing the combined plot gets its own color-coded LEFT Y-axis
// - `powerOwnPlot`: true -> Power gets its own stacked subplot even when `combineVI` is true
export function buildUsbMeterGraphConfig(channels, {
  includeComputedPower = false,
  includeComputedEnergy = false,
  pdVisible = false,
  persistKey = 'usb-meter-adv',
  getEnergyInfo = null,
  combineVI = true,
  separateYAxes = false,
  powerOwnPlot = false,
  energyOwnPlot = true,
} = {}) {
  const groups = buildAxisGroups(channels, { includeComputedPower, includeComputedEnergy });
  const plots = [];
  const series = [];

  const voltGroup = groups.find((g) => g.axis === METER_AXIS.VOLT) || null;
  const currGroup = groups.find((g) => g.axis === METER_AXIS.CURR) || null;
  const powerGroup = groups.find((g) => g.axis === METER_AXIS.POWER) || null;
  const energyGroup = groups.find((g) => g.axis === METER_AXIS.ENERGY) || null;

  const shouldCombine = !!combineVI && !!voltGroup && !!currGroup;
  const mergedKeys = new Set();

  if (shouldCombine) {
    const merged = [voltGroup, currGroup];
    if (powerGroup && !powerOwnPlot) merged.push(powerGroup);
    if (energyGroup && !energyOwnPlot) merged.push(energyGroup);
    for (const g of merged) mergedKeys.add(g.key);

    const unitsLabel = merged.map((g) => g.unit).filter(Boolean).join(' / ');
    const titleLabel = merged.map((g) => g.title).join(', ').replace(/, ([^,]+)$/, ' & $1');
    const combinedGroupMeta = {
      axis: METER_AXIS.VOLT,
      key: 'vi',
      title: titleLabel,
      unit: unitsLabel,
      lockLabel: 'Lock Y',
      channels: merged.flatMap((g) => g.channels),
      mergedGroups: merged,
    };

    const axes = separateYAxes
      ? merged.map((g) => ({
          id: g.key,
          side: 'left',
          label: g.unit || g.title,
          unit: g.unit,
          color: g.channels[0]?.color || null,
          lockLabel: g.lockLabel,
          defaultRange: g.axis === METER_AXIS.CURR ? [-0.1, 0.1] : [0, 1],
        }))
      : [{
          id: 'vi',
          side: 'left',
          label: unitsLabel,
          unit: unitsLabel,
          lockLabel: 'Lock Y',
          defaultRange: [0, 5],
        }];

    plots.push({
      id: 'vi',
      label: titleLabel,
      heightRatio: 1.5,
      minHeightPx: 96,
      collapsible: true,
      sharedAxis: !separateYAxes,
      meta: combinedGroupMeta,
      axes,
    });

    for (const g of merged) {
      const axisId = separateYAxes ? g.key : 'vi';
      for (const ch of g.channels) {
        series.push(buildSeriesSpec(ch, g, 'vi', axisId));
      }
    }
  }

  for (const g of groups) {
    if (mergedKeys.has(g.key)) continue;
    plots.push({
      id: g.key,
      label: g.title,
      heightRatio: 1,
      minHeightPx: 84,
      collapsible: true,
      meta: g,
      axes: [{
        id: g.key,
        side: 'left',
        label: g.unit,
        unit: g.unit,
        lockLabel: g.lockLabel,
        defaultRange: g.axis === METER_AXIS.CURR ? [-0.1, 0.1] : [0, 1],
      }],
    });

    for (const ch of g.channels) {
      series.push(buildSeriesSpec(ch, g, g.key, g.key));
    }
  }

  const markers = [
    {
      id: 'pd',
      label: 'Show PD markers',
      defaultOn: !!pdVisible,
      plotIds: 'first',
      selectedColor: COLOR_PD_SELECTED,
      pickable: true,
      colorFor: (e, { visible }) => {
        if (e.kind === 'connect') return COLOR_PD_CONNECT;
        if (e.kind === 'disconnect') return COLOR_PD_DISCONNECT;
        if (e.kind === 'hard_reset' || e.kind === 'cable_reset') return COLOR_PD_RESET;
        return visible ? COLOR_PD_MSG : null;
      },
    },
    {
      id: 'usb',
      label: 'USB events',
      defaultOn: true,
      plotIds: 'first',
      selectedColor: COLOR_USB_SELECTED,
      pickable: false,
      colorFor: () => COLOR_USB,
    },
  ];

  const formatTooltipFooter = ({ tUs, items, dataSource }) => {
    const lines = [];
    let vbus = NaN;
    let ibus = NaN;
    let hasPowerShown = false;
    let hasEnergyShown = false;
    const ring = dataSource?.getLiveRing?.();
    const vbusIdx = ring?.vbusIdx ?? 0;
    const ibusIdx = ring?.ibusIdx ?? 1;

    for (const item of items) {
      const axis = item.series.meta?.axis;
      const chIdx = item.series.chIdx;
      if (chIdx === vbusIdx) vbus = item.val;
      if (chIdx === ibusIdx) ibus = item.val;
      if (axis === METER_AXIS.POWER) hasPowerShown = true;
      if (axis === METER_AXIS.ENERGY) hasEnergyShown = true;
    }
    if (!hasPowerShown && Number.isFinite(vbus) && Number.isFinite(ibus)) {
      lines.push(`Power: ${(vbus * ibus).toFixed(4)} W`);
    }
    if (!hasEnergyShown) {
      const info = getEnergyInfo?.();
      const energyWh = energyAt(tUs, info?.ring ?? ring, info?.chunks ?? []) * 1e-9;
      lines.push(Number.isFinite(energyWh) ? `Energy: ${energyWh.toFixed(3)} Wh` : 'Energy: --');
    }
    return lines;
  };

  return {
    groups,
    config: {
      plots,
      series,
      markers,
      timeline: {
        xMode: 'relative',
        defaultWindowSec: 10,
        liveLock: true,
        allowUnlockOnPan: true,
        persistKey,
      },
      ui: {
        showToolbar: false,
      },
      formatTooltipFooter,
    },
  };
}

// Bridges a UsbMeterStore (active meter / SD log / offline file) to tsgraph's DataSource contract.
export function createUsbMeterDataSource(store, { getPlotPx = () => 600, getChMask = () => 0 } = {}) {
  return new BackendLodDataSource({
    getLiveRing: () => store.getSource()?.ring ?? null,
    getHistStore: () => store.getSource()?.hist ?? null,
    getT0Us: () => store.getSource()?.captureT0Us ?? 0,
    getBounds: () => {
      const src = store.getSource();
      if (!src) return { startUs: 0, endUs: 0 };
      if (src.kind === 'sd') {
        const startUs = Number(src.meta?.t_start_us ?? src.captureT0Us ?? 0) || 0;
        const endUs = Number(src.meta?.t_end_us ?? 0)
          || (startUs > 0 && src.meta?.dur_us ? startUs + Number(src.meta.dur_us) : 0);
        return { startUs, endUs };
      }
      const startUs = Number(src.desc?.logTStartUs || src.captureT0Us || 0) || 0;
      const ringEnd = src.ring?.n ? src.ring.timeAt(src.ring.n - 1) : 0;
      const endUs = Math.max(Number(src.desc?.logTEndUs || 0), Number(src.lastLiveUs || 0), ringEnd);
      return { startUs, endUs };
    },
    getMarkers: (markerId) => {
      const src = store.getSource();
      if (!src) return [];
      if (markerId === 'pd') return src.pdRing || [];
      if (markerId === 'usb') return src.usbRing || [];
      return [];
    },
    getChunks: (a, b, plotPx) => store.histChunksForSession(store.getSource(), a, b, plotPx),
    getCoverageBands: (a, b, plotPx) => store.bandsForSession(store.getSource(), a, b, plotPx),
    getHoles: () => store.getSource()?.ringHoles || null,
    getAnchors: () => {
      const src = store.getSource();
      return { energyNwh: src?.kind === 'meter' ? (Number(src.desc?.energyNwh) || 0) : 0 };
    },
    requestViewport: (a, b, opts = {}) => {
      const src = store.getSource();
      if (!src || (src.kind !== 'meter' && src.kind !== 'sd')) {
        return Promise.resolve({ fetched: 0, tier: 'raw', cancelled: false, remaining: 0 });
      }
      return store.requestViewport(src, a, b, opts.plotPx || getPlotPx(), {
        chMask: opts.chMask ?? getChMask(),
        immediate: !!opts.immediate,
      });
    },
    cancelViewport: () => {
      const src = store.getSource();
      if (src) store.viewportLoader.cancel(src.id);
    },
    onUpdate: (cb) => store.subscribe(cb),
  });
}
