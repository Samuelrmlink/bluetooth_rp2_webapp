// Schema-adaptive KM003C 240x240 RGB565 TFT SVG readout theme.
// Three coloured gauge bands (VBUS / IBUS / PWR) + polarity arrow + Energy +
// up to 4 dynamic auxiliary badges pulled from the meter's channels[].

import { svgEl, clamp01, splitDecimals, latestPhys } from './format.js';

const S = 240;
const BAND_X = 8;
const BAND_W = S - 16;
const BAND_H = 58;
const BANDS = {
  vbus: { y: 8,   label: 'VBUS', unit: 'V' },
  ibus: { y: 72,  label: 'IBUS', unit: 'A' },
  pwr:  { y: 136, label: 'PWR',  unit: 'W' },
};

const AUX_COLORS = ['#7ed321', '#e8d43a', '#3ad6d6', '#e055d0'];
let seqId = 0;

export const km003cTheme = {
  id: 'km003c',
  title: 'KM003C TFT',

  mount(container) {
    container.replaceChildren();
    const uid = ++seqId;
    const svg = svgEl('svg', {
      class: 'um-km3',
      viewBox: `0 0 ${S} ${S}`,
      preserveAspectRatio: 'xMidYMid meet',
    });
    svg.appendChild(svgEl('rect', { x: 0, y: 0, width: S, height: S, class: 'um-km-bg' }));

    const defs = svgEl('defs');
    svg.appendChild(defs);

    for (const [key, b] of Object.entries(BANDS)) {
      const clipId = `um-km3-clip-${key}-${uid}`;
      const clip = svgEl('clipPath', { id: clipId });
      clip.appendChild(svgEl('rect', { x: BAND_X, y: b.y, width: BAND_W, height: BAND_H, rx: 7 }));
      defs.appendChild(clip);

      svg.appendChild(svgEl('rect', {
        x: BAND_X, y: b.y, width: BAND_W, height: BAND_H, rx: 7,
        class: `um-km3-band um-km3-${key}`,
      }));
      this[`_${key}Fill`] = svgEl('rect', {
        x: BAND_X, y: b.y, width: 0, height: BAND_H,
        'clip-path': `url(#${clipId})`,
        class: `um-km3-fill um-km3-${key}-fill`,
      });
      svg.appendChild(this[`_${key}Fill`]);

      svg.appendChild(svgEl('text', { x: BAND_X + 10, y: b.y + 17, class: 'um-km3-label' }, b.label));
      svg.appendChild(svgEl('text', { x: BAND_X + BAND_W - 8, y: b.y + BAND_H - 8, class: 'um-km3-unit' }, b.unit));

      const value = svgEl('text', { x: BAND_X + 8, y: b.y + BAND_H - 10, class: 'um-km3-value' });
      this[`_${key}Main`] = svgEl('tspan', {}, '0.000');
      this[`_${key}Dim`] = svgEl('tspan', { class: 'um-km3-dim' }, '000');
      value.appendChild(this[`_${key}Main`]);
      value.appendChild(this[`_${key}Dim`]);
      svg.appendChild(value);
    }

    this._arrow = svgEl('path', { class: 'um-km3-arrow', d: '' });
    svg.appendChild(this._arrow);

    svg.appendChild(svgEl('text', { x: BAND_X + 8, y: 207, class: 'um-km3-foot-label' }, 'Energy'));
    this._temp = svgEl('text', { x: 138, y: 207, class: 'um-km3-foot-temp' }, '');
    this._wh = svgEl('text', { x: BAND_X + 8, y: 223, class: 'um-km3-foot-value' }, '-- Wh');
    this._mah = svgEl('text', { x: BAND_X + 8, y: 236, class: 'um-km3-foot-sub' }, '');
    svg.append(this._temp, this._wh, this._mah);

    this._auxSlots = [];
    let y = 204;
    for (let slot = 0; slot < 4; slot++) {
      const rect = svgEl('rect', { x: 146, y: y - 7.5, width: 25, height: 10, rx: 2, fill: AUX_COLORS[slot] });
      const lbl = svgEl('text', { x: 158.5, y: y + 0.5, class: 'um-km3-badge-text' }, '');
      const val = svgEl('text', { x: 232, y: y + 0.5, class: 'um-km3-aux' }, '--');
      svg.append(rect, lbl, val);
      this._auxSlots.push({ rect, lbl, val });
      y += 10;
    }

    container.appendChild(svg);
  },

  render(session) {
    if (!this._vbusMain) return;
    const ring = session?.ring;
    const desc = session?.desc;
    const idx = latestPhys(ring);
    const vIdx = ring ? ring.vbusIdx : -1;
    const iIdx = ring ? ring.ibusIdx : -1;

    const hasSample = idx >= 0;
    const vbus = hasSample && vIdx >= 0 ? ring.valueAt(vIdx, idx) : 0;
    const amps = hasSample && iIdx >= 0 ? ring.valueAt(iIdx, idx) : 0;
    const watts = vbus * amps;

    const vFull = desc?.vMax || 50;
    const iFull = desc?.iMax || 6;
    const pFull = desc?.pMax || vFull * iFull;

    if (hasSample) {
      this._band('vbus', vbus, vFull);
      this._band('ibus', amps, iFull);
      this._band('pwr', watts, pFull);
      this._setArrow(amps);
    } else {
      this._bandBlank('vbus');
      this._bandBlank('ibus');
      this._bandBlank('pwr');
      this._arrow.setAttribute('d', '');
    }

    const energyNwh = desc?.energyNwh ?? (idx >= 0 ? ring.energyNwh[idx] : 0);
    const chargeNah = desc?.chargeNah ?? (idx >= 0 ? ring.chargeNah[idx] : 0);
    this._wh.textContent = desc?.online !== false ? `${(energyNwh * 1e-9).toFixed(4)} Wh` : '-- Wh';
    this._mah.textContent = desc?.online !== false ? `${(chargeNah * 1e-6).toFixed(1)} mAh` : '';

    // Temperature readout if supported in channels[]
    const tempIdx = ring ? ring.channelIndex('temp') : -1;
    if (tempIdx >= 0 && idx >= 0) {
      this._temp.textContent = `${ring.valueAt(tempIdx, idx).toFixed(1)}°C`;
    } else {
      this._temp.textContent = '';
    }

    // Populate up to 4 aux slots dynamically from non-VBUS/non-IBUS/non-Temp channels
    const channels = ring?.channels || desc?.channels || [];
    const auxChannels = [];
    for (let c = 0; c < channels.length; c++) {
      if (c === vIdx || c === iIdx || c === tempIdx) continue;
      auxChannels.push({ ch: channels[c], c });
    }
    for (let s = 0; s < 4; s++) {
      const slot = this._auxSlots[s];
      const item = auxChannels[s];
      if (!item) {
        slot.rect.setAttribute('opacity', '0');
        slot.lbl.textContent = '';
        slot.val.textContent = '';
        continue;
      }
      slot.rect.setAttribute('opacity', '1');
      slot.rect.setAttribute('fill', item.ch.color || AUX_COLORS[s]);
      slot.lbl.textContent = item.ch.label.slice(0, 4);
      if (idx >= 0) {
        const v = ring.valueAt(item.c, idx);
        slot.val.textContent = `${v.toFixed(Math.min(3, item.ch.decimals))}${item.ch.unit}`;
      } else {
        slot.val.textContent = '--';
      }
    }
  },

  _band(key, value, fullScale) {
    const { main, dim } = splitDecimals(value, 3, 3);
    this[`_${key}Main`].textContent = main;
    this[`_${key}Dim`].textContent = dim;
    this[`_${key}Fill`].setAttribute('width', BAND_W * clamp01(Math.abs(value) / (fullScale || 1)));
  },

  _bandBlank(key) {
    this[`_${key}Main`].textContent = '—';
    this[`_${key}Dim`].textContent = '';
    this[`_${key}Fill`].setAttribute('width', 0);
  },

  _setArrow(amps) {
    const cx = BAND_X + BAND_W - 26;
    const cy = BANDS.ibus.y + 20;
    const r = 9;
    const dir = amps < 0 ? -1 : 1;
    const tip = cx + dir * r * 0.55;
    const tail = cx - dir * r * 0.5;
    this._arrow.setAttribute(
      'd',
      `M${cx} ${cy} m${-r} 0 a${r} ${r} 0 1 0 ${2 * r} 0 a${r} ${r} 0 1 0 ${-2 * r} 0 Z `
      + `M${tail} ${cy - 1.6} L${cx + dir * r * 0.1} ${cy - 1.6} L${cx + dir * r * 0.1} ${cy - 4.5} `
      + `L${tip} ${cy} L${cx + dir * r * 0.1} ${cy + 4.5} L${cx + dir * r * 0.1} ${cy + 1.6} `
      + `L${tail} ${cy + 1.6} Z`,
    );
  },
};
