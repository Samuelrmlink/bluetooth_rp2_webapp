// Schema-adaptive Plain numeric readout theme — displays every channel from
// the selected meter's channels[] schema plus computed Power, Energy, and Charge.

import { latestPhys } from './format.js';
import { METER_AXIS } from '../protocol.js';

export const plainTheme = {
  id: 'plain',
  title: 'Plain list',

  mount(container) {
    container.replaceChildren();
    this._body = document.createElement('div');
    this._body.className = 'um-plain-values';
    container.appendChild(this._body);
  },

  render(session) {
    if (!this._body) return;
    const ring = session?.ring;
    const desc = session?.desc;
    const channels = ring?.channels || desc?.channels || [];
    const idx = latestPhys(ring);

    const rows = [];
    if (idx >= 0 && channels.length) {
      let vbus = NaN;
      let ibus = NaN;
      let hasNativePower = false;
      for (let c = 0; c < channels.length; c++) {
        const ch = channels[c];
        const val = ring.valueAt(c, idx);
        if (c === ring.vbusIdx) vbus = val;
        if (c === ring.ibusIdx) ibus = val;
        if (ch.axis === METER_AXIS.POWER) hasNativePower = true;
        const signed = ch.axis === METER_AXIS.CURR && val >= 0 ? '+' : '';
        rows.push(
          `<div class="um-pv-row">`
          + `<span class="um-pv-lbl" style="color:${ch.color}">${ch.label}</span>`
          + `<span class="um-pv-val">${signed}${val.toFixed(ch.decimals)} ${ch.unit}</span>`
          + `</div>`
        );
      }
      if (!hasNativePower && Number.isFinite(vbus) && Number.isFinite(ibus)) {
        rows.push(
          `<div class="um-pv-row">`
          + `<span class="um-pv-lbl" style="color:#3f95e0">Power</span>`
          + `<span class="um-pv-val">${(vbus * ibus).toFixed(4)} W</span>`
          + `</div>`
        );
      }
    } else if (session?.kind === 'meter' && !desc?.streaming) {
      rows.push('<div class="dim">Idle — press Start to stream live values.</div>');
    } else {
      rows.push('<div class="dim">Waiting for samples…</div>');
    }

    const energyWh = (desc?.energyNwh ?? (idx >= 0 ? ring.energyNwh[idx] : 0)) * 1e-9;
    const chargeMah = (desc?.chargeNah ?? (idx >= 0 ? ring.chargeNah[idx] : 0)) * 1e-6;
    rows.push('<hr>');
    if (desc?.online !== false) {
      rows.push(
        `<div class="um-pv-row"><span class="um-pv-lbl dim">Energy</span><span class="um-pv-val">${energyWh.toFixed(4)} Wh</span></div>`
        + `<div class="um-pv-row"><span class="um-pv-lbl dim">Charge</span><span class="um-pv-val">${chargeMah.toFixed(2)} mAh</span></div>`
      );
    } else {
      rows.push('<div class="dim">Meter offline</div>');
    }
    this._body.innerHTML = rows.join('');
  },
};
