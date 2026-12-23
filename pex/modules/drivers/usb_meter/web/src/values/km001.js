// Schema-adaptive KM001 128x64 OLED SVG readout theme.
// Adapts dynamically to the selected meter's channels[], vMax, iMax, and aux channels.

import { svgEl, clamp01, elapsedHMT, peakOver, latestPhys } from './format.js';

const W = 128;
const H = 64;
const PEAK_WINDOW_US = 1_000_000;
const PEAK_MIN_DELTA = 0.02;
const RAMP_EXP = 1.6;
const RAMPS = {
  vbus: { x0: 2, x1: 50, yBase: 16, yTop: 3 },
  load: { x0: 2, x1: 50, yBase: 33, yTop: 20 },
};

let seqId = 0;

function rampY(r, frac) {
  return r.yBase - (r.yBase - r.yTop) * Math.pow(clamp01(frac), RAMP_EXP);
}

function rampPath(r) {
  const steps = Math.round(r.x1 - r.x0);
  let d = `M${r.x0},${r.yBase}`;
  for (let i = 1; i <= steps; i++) {
    const f = i / steps;
    d += ` L${(r.x0 + (r.x1 - r.x0) * f).toFixed(2)},${rampY(r, f).toFixed(2)}`;
  }
  return `${d} L${r.x1},${r.yBase} Z`;
}

export const km001Theme = {
  id: 'km001',
  title: 'KM001 OLED',

  mount(container) {
    container.replaceChildren();
    const uid = ++seqId;
    const svg = svgEl('svg', {
      class: 'um-km001',
      viewBox: `0 0 ${W} ${H}`,
      preserveAspectRatio: 'xMidYMid meet',
    });

    svg.appendChild(svgEl('rect', { x: 0, y: 0, width: W, height: H, class: 'um-km-bg' }));
    const defs = svgEl('defs');
    svg.appendChild(defs);

    for (const [key, r] of Object.entries(RAMPS)) {
      svg.appendChild(svgEl('line', { class: 'um-km-track', x1: r.x0, y1: r.yBase, x2: r.x1, y2: r.yBase }));
      const clipId = `um-km-clip-${key}-${uid}`;
      const clip = svgEl('clipPath', { id: clipId });
      this[`_${key}Clip`] = svgEl('rect', {
        x: r.x0, y: r.yTop - 1, width: 0, height: r.yBase - r.yTop + 2,
      });
      clip.appendChild(this[`_${key}Clip`]);
      defs.appendChild(clip);

      svg.appendChild(svgEl('path', { class: 'um-km-fill', d: rampPath(r), 'clip-path': `url(#${clipId})` }));
      this[`_${key}Peak`] = svgEl('line', { class: 'um-km-peak', x1: 0, y1: 0, x2: 0, y2: 0 });
      svg.appendChild(this[`_${key}Peak`]);
    }

    svg.appendChild(svgEl('text', { x: 2, y: 8, class: 'um-km-label' }, 'VBUS'));
    svg.appendChild(svgEl('text', { x: 2, y: 25, class: 'um-km-label' }, 'LOAD'));

    this._time = svgEl('text', { x: 2, y: 43, class: 'um-km-small' }, '00:00:000');
    this._sps = svgEl('text', { x: 2, y: 51, class: 'um-km-small' }, 'SPS --');
    svg.appendChild(this._time);
    svg.appendChild(this._sps);

    const big = (y, unit) => {
      const value = svgEl('text', { x: 118, y, class: 'um-km-big' }, '0.0000');
      svg.appendChild(value);
      svg.appendChild(svgEl('text', { x: 120, y: y - 6, class: 'um-km-unit' }, unit));
      return value;
    };
    this._volts = big(15, 'V');
    this._amps = big(32, 'A');
    this._watts = big(49, 'W');

    svg.appendChild(svgEl('line', { class: 'um-km-rule', x1: 2, y1: 53, x2: 126, y2: 53 }));
    this._aux = svgEl('text', { x: 2, y: 61, class: 'um-km-small' }, 'CC --');
    this._wh = svgEl('text', { x: 126, y: 61, class: 'um-km-small um-km-right' }, '-- Wh');
    svg.appendChild(this._aux);
    svg.appendChild(this._wh);

    container.appendChild(svg);
  },

  render(session) {
    if (!this._volts) return;
    const ring = session?.ring;
    const desc = session?.desc;
    const idx = latestPhys(ring);
    const vIdx = ring ? ring.vbusIdx : -1;
    const iIdx = ring ? ring.ibusIdx : -1;

    const hasSample = idx >= 0;
    const vbus = hasSample && vIdx >= 0 ? ring.valueAt(vIdx, idx) : 0;
    const amps = hasSample && iIdx >= 0 ? ring.valueAt(iIdx, idx) : 0;
    const watts = vbus * amps;

    this._volts.textContent = hasSample ? vbus.toFixed(4) : '—';
    this._amps.textContent = hasSample ? amps.toFixed(4) : '—';
    this._watts.textContent = hasSample ? watts.toFixed(4) : '—';

    // Dynamic footer left: prefer CC1/CC2 if present, else Temp, else D+/D-, else n/a
    const cc1Idx = ring ? ring.channelIndex('cc1') : -1;
    const cc2Idx = ring ? ring.channelIndex('cc2') : -1;
    const tempIdx = ring ? ring.channelIndex('temp') : -1;
    const dpIdx = ring ? ring.channelIndex('dp') : -1;
    const dmIdx = ring ? ring.channelIndex('dm') : -1;
    if (cc1Idx >= 0 && cc2Idx >= 0 && desc?.caps?.cc !== false) {
      this._aux.textContent = idx >= 0
        ? `CC ${ring.valueAt(cc1Idx, idx).toFixed(2)}/${ring.valueAt(cc2Idx, idx).toFixed(2)}`
        : 'CC --';
    } else if (tempIdx >= 0) {
      this._aux.textContent = idx >= 0 ? `T ${ring.valueAt(tempIdx, idx).toFixed(1)}C` : 'T --';
    } else if (dpIdx >= 0 && dmIdx >= 0) {
      this._aux.textContent = idx >= 0
        ? `D ${ring.valueAt(dpIdx, idx).toFixed(2)}/${ring.valueAt(dmIdx, idx).toFixed(2)}`
        : 'D --';
    } else {
      this._aux.textContent = 'AUX n/a';
    }

    const energyNwh = desc?.energyNwh ?? (idx >= 0 ? ring.energyNwh[idx] : 0);
    const chargeNah = desc?.chargeNah ?? (idx >= 0 ? ring.chargeNah[idx] : 0);
    if (desc?.online !== false) {
      const wh = (energyNwh * 1e-9).toFixed(3);
      const mah = (chargeNah * 1e-6).toFixed(0);
      this._wh.textContent = chargeNah > 0 ? `${mah}mAh ${wh}Wh` : `${(energyNwh * 1e-9).toFixed(4)} Wh`;
    } else {
      this._wh.textContent = '-- Wh';
    }

    const elapsed = idx >= 0 && session?.captureT0Us ? (ring.tUs[idx] - session.captureT0Us) * 1e-6 : 0;
    this._time.textContent = elapsedHMT(elapsed);
    const tempSuffix = tempIdx >= 0 && idx >= 0 ? ` ${ring.valueAt(tempIdx, idx).toFixed(0)}C` : '';
    this._sps.textContent = (desc?.sps ? `SPS ${desc.sps}` : 'SPS --') + tempSuffix;

    const nowUs = idx >= 0 ? ring.tUs[idx] : 0;
    const vFull = desc?.vMax || 50;
    const iFull = desc?.iMax || 6;
    this._gauge('vbus', hasSample ? clamp01(vbus / vFull) : 0, hasSample ? clamp01(peakOver(ring, nowUs, PEAK_WINDOW_US, vIdx, false) / vFull) : 0);
    this._gauge('load', hasSample ? clamp01(Math.abs(amps) / iFull) : 0, hasSample ? clamp01(peakOver(ring, nowUs, PEAK_WINDOW_US, iIdx, true) / iFull) : 0);
  },

  _gauge(key, frac, peakFrac) {
    const r = RAMPS[key];
    this[`_${key}Clip`].setAttribute('width', (r.x1 - r.x0) * frac);
    const line = this[`_${key}Peak`];
    if (peakFrac - frac < PEAK_MIN_DELTA) {
      line.setAttribute('x1', 0); line.setAttribute('x2', 0);
      line.setAttribute('y1', 0); line.setAttribute('y2', 0);
      return;
    }
    const x = r.x0 + (r.x1 - r.x0) * peakFrac;
    const y = rampY(r, peakFrac);
    line.setAttribute('x1', x); line.setAttribute('x2', x);
    line.setAttribute('y1', r.yBase); line.setAttribute('y2', y);
  },
};
