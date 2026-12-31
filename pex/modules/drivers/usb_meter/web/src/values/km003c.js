// Authentic KM003C 240x240 RGB565 TFT SVG readout theme.
// Matched to KM003C v2.0.7 firmware (home_screen_create.c, add_row_container.c,
// app_row_create.c, task_dashboard.c, font_din_digits_44, font_pixel_14):
//   - 3 stacked 234x56 gauge tiles (VBUS #39be94, IBUS #f68194, PWR #29a1ff)
//     with translucent grey bar fill (#838183 @ 20%), DIN-44 vector digits
//     ("%d.%03d %03d" capped to 9 chars), V/A/W units, current direction arrow,
//     thermometer + temp, and compact Wh/mAh energy readout.
//   - Bottom 234x60 dark (#202020) Protocol & Aux panel with live USB-PD PDO
//     contract tracking (Fixed, PPS, EPR/SPR AVS, PD version, SRC count, SVID),
//     voltage-based non-PD fallback (QC2/3, Apple 2.4A, Samsung, DCP, FCP/AFC),
//     and D+/D-/CC1/CC2 icons + active-CC highlight box (#001c73 / #00ff73).

import { svgEl, clamp01, latestPhys } from './format.js';
import { extractPdContract, classifyFallbackProtocol } from './km003c-pd.js';

const S = 240;
const TILE_X = 3;
const TILE_W = 234;
const BAND_H = 56;
const PROTO_Y = 177;
const PROTO_H = 60;
const MAX_GLYPHS = 9;
const IBUS_ARROW_MIN_A = 0.00015; // 150 uA firmware threshold

const BANDS = {
  vbus: { y: 3,   label: 'VBUS', unit: 'V' },
  ibus: { y: 61,  label: 'IBUS', unit: 'A' },
  pwr:  { y: 119, label: 'PWR',  unit: 'W' },
};

// Exact DIN-44 digit vector paths matching firmware font_din_digits_44
// (25x35 cell for digits, 10x35 for '.' and ' ', stroke width ~4.8-5.0, fill-rule evenodd).
export const DIN44_GLYPHS = Object.freeze({
  '.': 'M3 29h6v6H3z',
  '-': 'M4 15.5h17v4.5H4z',
  '0': 'M12.5.5c5.7 0 10 4.1 10 10v14c0 5.9-4.3 10-10 10s-10-4.1-10-10v-14c0-5.9 4.3-10 10-10zm0 4.8c-2.9 0-5.1 2.1-5.1 5.2v14c0 3.1 2.2 5.2 5.1 5.2s5.1-2.1 5.1-5.2v-14c0-3.1-2.2-5.2-5.1-5.2z',
  '1': 'M12.5.5h5v34h-5V6.6l-7 4.7V6.1L12.5.5z',
  '2': 'M3.2 9.5C3.4 4.1 7.5.5 13 .5c5.7 0 9.8 3.9 9.8 9.3 0 2.7-1 5-3.1 7.6L9.7 29.8h13.5v4.7H3.2v-4.2l12.2-15c1.7-2.1 2.4-3.7 2.4-5.5 0-2.7-2-4.6-4.9-4.6-2.9 0-4.8 1.8-5 4.3z',
  '3': 'M2.8 9.2C3.1 4 7.1.5 12.6.5c5.6 0 9.6 3.7 9.6 9.1 0 3.5-1.5 6.2-4.4 7.5 3.4 1.3 5 4.2 5 8.1 0 5.7-4.2 9.3-10.2 9.3-5.6 0-9.8-3.4-10.1-8.9h4.9c.3 2.7 2.2 4.2 5.2 4.2 3.2 0 5.3-1.9 5.3-4.9 0-3.3-2-5.2-5.7-5.2h-1.6v-4.5h1.6c3.2 0 5.1-1.9 5.1-5 0-2.9-1.9-4.9-4.8-4.9-2.8 0-4.6 1.5-4.9 3.9z',
  '4': 'M13.5.5h5.2L6.8 25.4h9v-7.9h4.8v7.9h3.4v4.6h-3.4v4.5h-4.8V30H1.4v-4.5z',
  '5': 'M3.5.5h18.2v4.6H8.3v8.4c1.4-1 3.1-1.5 5-1.5 5.4 0 9.5 4.1 9.5 11.2 0 6.8-4 11.3-10 11.3-5.4 0-9.4-3.3-9.8-8.8h4.9c.4 2.7 2.1 4.1 4.9 4.1 3.2 0 5.1-2.4 5.1-6.6 0-4.3-1.9-6.6-5.2-6.6-2.2 0-3.9 1-4.7 2.7H3.5z',
  '6': 'M13.3.5h5.3l-7.1 14.2c.6-.1 1.2-.2 1.8-.2 5.4 0 9.4 4.1 9.4 10 0 5.9-4.2 10-10 10-5.9 0-10-4.1-10-10 0-3.2.9-5.8 2.6-9.1zm-.6 18.8c-3.1 0-5.1 2.1-5.1 5.2s2 5.2 5.1 5.2 5.1-2.1 5.1-5.2-2-5.2-5.1-5.2z',
  '7': 'M3.4.5h19.8v4.4L12.7 34.5H7.5L17.9 5.2H8.1v4.4H3.4z',
  '8': 'M12.5.5c5.5 0 9.4 3.5 9.4 8.7 0 3.2-1.4 5.8-3.9 7.2 3 1.4 4.7 4.3 4.7 8 0 6-4.2 10.1-10.2 10.1S2.3 30.4 2.3 24.4c0-3.7 1.7-6.6 4.7-8-2.5-1.4-3.9-4-3.9-7.2 0-5.2 3.9-8.7 9.4-8.7zm0 4.6c-2.7 0-4.6 1.8-4.6 4.5s1.9 4.6 4.6 4.6 4.6-1.9 4.6-4.6-1.9-4.5-4.6-4.5zm0 13.7c-3.2 0-5.3 2.2-5.3 5.4s2.1 5.5 5.3 5.5 5.3-2.2 5.3-5.5-2.1-5.4-5.3-5.4z',
  '9': 'M12.5.5c5.9 0 10 4.1 10 10 0 3.2-.9 5.8-2.6 9.1l-8 14.9H6.6l7.1-14.2c-.6.1-1.2.2-1.8.2-5.4 0-9.4-4.1-9.4-10 0-5.9 4.2-10 10-10zm0 4.7c-3.1 0-5.1 2.1-5.1 5.2s2 5.2 5.1 5.2 5.1-2.1 5.1-5.2-2-5.2-5.1-5.2z',
});

// Firmware font_pixel_14 custom icons (D+ circle-plus, D- circle-minus, CC1, CC2, thermometer)
const ICON_DP = 'M5 1a4.5 4.5 0 1 0 0 9a4.5 4.5 0 1 0 0-9ZM4.3 3h1.4v1.8h1.8v1.4H5.7V8H4.3V6.2H2.5V4.8h1.8Z';
const ICON_DM = 'M5 1a4.5 4.5 0 1 0 0 9a4.5 4.5 0 1 0 0-9ZM2.5 4.8h5v1.4h-5Z';
const ICON_CC1 = 'M4 1H1.5C.7 1 0 1.7 0 2.5v6C0 9.3.7 10 1.5 10H4V8.8H1.7c-.3 0-.5-.2-.5-.5V2.7c0-.3.2-.5.5-.5H4ZM9.5 1H7C6.2 1 5.5 1.7 5.5 2.5v6c0 .8.7 1.5 1.5 1.5h2.5V8.8H7.2c-.3 0-.5-.2-.5-.5V2.7c0-.3.2-.5.5-.5h2.3ZM11.5 1h1.2v9h-1.2Z';
const ICON_CC2 = 'M4 1H1.5C.7 1 0 1.7 0 2.5v6C0 9.3.7 10 1.5 10H4V8.8H1.7c-.3 0-.5-.2-.5-.5V2.7c0-.3.2-.5.5-.5H4ZM9.5 1H7C6.2 1 5.5 1.7 5.5 2.5v6c0 .8.7 1.5 1.5 1.5h2.5V8.8H7.2c-.3 0-.5-.2-.5-.5V2.7c0-.3.2-.5.5-.5h2.3ZM10.8 1h3.6c.4 0 .8.3.8.8v3.1c0 .5-.4.9-.8.9H12v3h3.2V10h-4.4V5c0-.3.3-.6.6-.6H14V2.2h-3.2Z';
const ICON_THERM = 'M3.5 0A1.5 1.5 0 0 0 2 1.5v5.3A2.7 2.7 0 1 0 5 6.8V1.5A1.5 1.5 0 0 0 3.5 0Zm0 1a.5.5 0 0 1 .5.5V7l.4.3a1.7 1.7 0 1 1-1.8 0L3 7V1.5a.5.5 0 0 1 .5-.5Zm0 6.7a1 1 0 1 0 0 2a1 1 0 0 0 0-2Z';

const AUX_COLORS = ['#00ff00', '#ffff00', '#00ffff', '#ff00ff'];
const AUX_ICONS = { dp: ICON_DP, dm: ICON_DM, cc1: ICON_CC1, cc2: ICON_CC2 };
const AUX_ICON_COLORS = { dp: '#00ff00', dm: '#ffff00', cc1: '#00ffff', cc2: '#ff00ff' };

let seqId = 0;

// Exact KM003C firmware formatting: snprintf(buf, 10, "%d.%03d %03d", whole, milli, micro)
// Always yields <= 9 chars so 1/2/3-digit readings occupy the exact same 195 px width.
export function formatKm3Digits(value) {
  const abs = Math.abs(Number.isFinite(value) ? value : 0);
  const micro = Math.round(abs * 1_000_000);
  const whole = Math.floor(micro / 1_000_000);
  const milli = Math.floor((micro / 1000) % 1000);
  const rem = micro % 1000;
  return `${whole}.${String(milli).padStart(3, '0')} ${String(rem).padStart(3, '0')}`.slice(0, MAX_GLYPHS);
}

function inferCcPinFromVoltages(cc1, cc2) {
  const c1 = Number.isFinite(cc1) && cc1 > 0.35 && cc1 < 2.6;
  const c2 = Number.isFinite(cc2) && cc2 > 0.35 && cc2 < 2.6;
  if (c1 && !c2) return 1;
  if (c2 && !c1) return 2;
  return 0;
}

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
    const protoClipId = `um-km3-pclip-${uid}`;
    const protoClip = svgEl('clipPath', { id: protoClipId });
    protoClip.appendChild(svgEl('rect', { x: TILE_X, y: PROTO_Y, width: 165, height: PROTO_H }));
    defs.appendChild(protoClip);
    svg.appendChild(defs);

    this._lastDigitStr = { vbus: '', ibus: '', pwr: '' };

    for (const [key, b] of Object.entries(BANDS)) {
      const clipId = `um-km3-clip-${key}-${uid}`;
      const clip = svgEl('clipPath', { id: clipId });
      clip.appendChild(svgEl('rect', { x: TILE_X, y: b.y, width: TILE_W, height: BAND_H, rx: 5 }));
      defs.appendChild(clip);

      svg.appendChild(svgEl('rect', {
        x: TILE_X, y: b.y, width: TILE_W, height: BAND_H, rx: 5,
        class: `um-km3-band um-km3-${key}`,
      }));
      this[`_${key}Fill`] = svgEl('rect', {
        x: TILE_X, y: b.y, width: 0, height: BAND_H, rx: 5,
        'clip-path': `url(#${clipId})`,
        class: `um-km3-fill um-km3-${key}-fill`,
      });
      svg.appendChild(this[`_${key}Fill`]);

      svg.appendChild(svgEl('text', { x: TILE_X + 15, y: b.y + 10.5, class: 'um-km3-label' }, b.label));
      svg.appendChild(svgEl('text', { x: TILE_X + TILE_W - 3, y: b.y + 50, class: 'um-km3-unit' }, b.unit));

      const g = svgEl('g', {
        class: 'um-km3-digits',
        transform: `translate(${TILE_X + 2},${b.y + 15})`,
        'data-value': '',
      });
      const paths = [];
      for (let i = 0; i < MAX_GLYPHS; i++) {
        const p = svgEl('path', { class: 'um-km3-glyph', d: '' });
        g.appendChild(p);
        paths.push(p);
      }
      svg.appendChild(g);
      this[`_${key}Group`] = g;
      this[`_${key}Paths`] = paths;
    }

    // Tile 0 top-right: compact Energy readout (Wh / mAh)
    this._energy = svgEl('text', { x: TILE_X + TILE_W - 4, y: BANDS.vbus.y + 10.5, class: 'um-km3-energy' }, '');
    svg.appendChild(this._energy);

    // Tile 1 top-right: current direction circle-arrow (fa-arrow-circle-right / left)
    this._arrow = svgEl('path', { class: 'um-km3-arrow', d: '' });
    svg.appendChild(this._arrow);

    // Tile 2 top-right: thermometer icon + temperature
    this._tempGroup = svgEl('g', { class: 'um-km3-temp-grp', opacity: 0 });
    this._tempIcon = svgEl('path', { class: 'um-km3-temp-icon', d: ICON_THERM });
    this._temp = svgEl('text', { x: TILE_X + TILE_W - 4, y: BANDS.pwr.y + 10.5, class: 'um-km3-temp' }, '');
    this._tempGroup.append(this._tempIcon, this._temp);
    svg.appendChild(this._tempGroup);

    // Tile 3: Bottom dark Protocol & Aux panel (234x60, #202020)
    svg.appendChild(svgEl('rect', {
      x: TILE_X, y: PROTO_Y, width: TILE_W, height: PROTO_H, rx: 6,
      class: 'um-km3-proto-bg',
    }));

    const protoG = svgEl('g', { 'clip-path': `url(#${protoClipId})` });
    this._protoHeader = svgEl('text', { x: TILE_X + 15, y: PROTO_Y + 9.5, class: 'um-km3-proto-hdr' }, 'Protocol');
    this._protoLine1 = svgEl('text', { x: TILE_X + 3, y: PROTO_Y + 29, class: 'um-km3-proto-main' }, '[ N/A ]');
    this._protoLine2 = svgEl('text', { x: TILE_X + 3, y: PROTO_Y + 43, class: 'um-km3-proto-sub' }, '[ N/A ]');
    this._protoLine3 = svgEl('text', { x: TILE_X + 3, y: PROTO_Y + 55, class: 'um-km3-proto-src' }, '');
    protoG.append(this._protoHeader, this._protoLine1, this._protoLine2, this._protoLine3);
    svg.appendChild(protoG);

    // Active CC highlight bar (65x14 navy box with #00ff73 mint border)
    this._ccBar = svgEl('rect', {
      x: 171, y: PROTO_Y + 29, width: 64, height: 14, rx: 2,
      class: 'um-km3-cc-bar',
      opacity: 0,
    });
    svg.appendChild(this._ccBar);

    // 4 right-side aux rows (D+, D-, CC1, CC2 — or dynamic fallback channels)
    this._auxSlots = [];
    for (let slot = 0; slot < 4; slot++) {
      const rowY = PROTO_Y + 2 + slot * 14;
      const icon = svgEl('path', {
        class: 'um-km3-aux-icon',
        transform: `translate(174,${rowY + 1})`,
        fill: AUX_COLORS[slot],
        d: '',
        opacity: 0,
      });
      const badge = svgEl('rect', {
        x: 172, y: rowY + 1.5, width: 22, height: 10, rx: 2,
        fill: AUX_COLORS[slot],
        opacity: 0,
      });
      const lbl = svgEl('text', { x: 183, y: rowY + 9.2, class: 'um-km3-badge-text' }, '');
      const val = svgEl('text', { x: TILE_X + TILE_W - 4, y: rowY + 10.5, class: 'um-km3-aux' }, '--');
      svg.append(icon, badge, lbl, val);
      this._auxSlots.push({ icon, badge, lbl, val });
    }

    container.appendChild(svg);
  },

  render(session) {
    if (!this._vbusGroup) return;
    const ring = session?.ring;
    const desc = session?.desc;
    const idx = latestPhys(ring);
    const vIdx = ring ? ring.vbusIdx : -1;
    const iIdx = ring ? ring.ibusIdx : -1;

    const hasSample = idx >= 0;
    const vbus = hasSample && vIdx >= 0 ? ring.valueAt(vIdx, idx) : 0;
    const amps = hasSample && iIdx >= 0 ? ring.valueAt(iIdx, idx) : 0;
    const watts = Math.abs(vbus * amps);

    const vFull = desc?.vMax || 50;
    const iFull = desc?.iMax || 8;
    const pFull = desc?.pMax || 300;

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

    // Energy (Wh / mAh) in Tile 0 top-right
    const energyNwh = desc?.energyNwh ?? (idx >= 0 ? ring.energyNwh[idx] : 0);
    const chargeNah = desc?.chargeNah ?? (idx >= 0 ? ring.chargeNah[idx] : 0);
    if (desc?.online !== false) {
      const whVal = energyNwh * 1e-9;
      const wh = whVal.toFixed(whVal >= 100 ? 2 : whVal >= 10 ? 3 : 4);
      const mah = (chargeNah * 1e-6).toFixed(1);
      this._energy.textContent = `${wh}Wh · ${mah}mAh`;
    } else {
      this._energy.textContent = '';
    }

    // Temperature in Tile 2 top-right (thermometer icon + value)
    const tempIdx = ring ? ring.channelIndex('temp') : -1;
    if (tempIdx >= 0 && idx >= 0) {
      const tStr = `${ring.valueAt(tempIdx, idx).toFixed(1)}°C`;
      this._temp.textContent = tStr;
      // Place thermometer icon immediately left of text (~5.6px per char)
      const iconX = Math.max(150, TILE_X + TILE_W - 13 - tStr.length * 5.6);
      this._tempIcon.setAttribute('transform', `translate(${iconX.toFixed(1)},${BANDS.pwr.y + 1.5})`);
      this._tempGroup.setAttribute('opacity', '1');
    } else {
      this._temp.textContent = '';
      this._tempGroup.setAttribute('opacity', '0');
    }

    // Auxiliary channels (D+, D-, CC1, CC2 or dynamic non-V/I/Temp channels)
    const channels = ring?.channels || desc?.channels || [];
    const auxChannels = [];
    let dpV = NaN;
    let dmV = NaN;
    let cc1V = NaN;
    let cc2V = NaN;
    let cc1Slot = -1;
    let cc2Slot = -1;

    for (let c = 0; c < channels.length; c++) {
      if (c === vIdx || c === iIdx || c === tempIdx) continue;
      const ch = channels[c];
      const slotIdx = auxChannels.length;
      auxChannels.push({ ch, c });
      if (hasSample) {
        const v = ring.valueAt(c, idx);
        if (ch.id === 'dp') dpV = v;
        else if (ch.id === 'dm') dmV = v;
        else if (ch.id === 'cc1') { cc1V = v; cc1Slot = slotIdx; }
        else if (ch.id === 'cc2') { cc2V = v; cc2Slot = slotIdx; }
      } else {
        if (ch.id === 'cc1') cc1Slot = slotIdx;
        else if (ch.id === 'cc2') cc2Slot = slotIdx;
      }
    }

    for (let s = 0; s < 4; s++) {
      const slot = this._auxSlots[s];
      const item = auxChannels[s];
      if (!item) {
        slot.icon.setAttribute('opacity', '0');
        slot.badge.setAttribute('opacity', '0');
        slot.lbl.textContent = '';
        slot.val.textContent = '';
        continue;
      }
      const iconPath = AUX_ICONS[item.ch.id];
      if (iconPath) {
        const ix = (item.ch.id === 'dp' || item.ch.id === 'dm') ? 176 : 174;
        const rowY = PROTO_Y + 2 + s * 14;
        slot.icon.setAttribute('transform', `translate(${ix},${rowY + 1})`);
        slot.icon.setAttribute('d', iconPath);
        slot.icon.setAttribute('fill', AUX_ICON_COLORS[item.ch.id] || AUX_COLORS[s]);
        slot.icon.setAttribute('opacity', '1');
        slot.badge.setAttribute('opacity', '0');
        slot.lbl.textContent = '';
      } else {
        slot.icon.setAttribute('opacity', '0');
        slot.badge.setAttribute('opacity', '1');
        slot.badge.setAttribute('fill', item.ch.color || AUX_COLORS[s]);
        slot.lbl.textContent = item.ch.label.slice(0, 4);
      }
      if (hasSample) {
        const v = ring.valueAt(item.c, idx);
        slot.val.textContent = `${v.toFixed(Math.min(3, item.ch.decimals))}${item.ch.unit}`;
      } else {
        slot.val.textContent = '--';
      }
    }

    // Protocol & live USB-PD PDO contract panel
    const pd = extractPdContract(session?.pdRing, { vbusV: hasSample ? vbus : NaN });
    let line1 = '[ N/A ]';
    let line2 = '[ N/A ]';
    let line3 = '';
    let activeCc = 0;

    if (pd.active) {
      line1 = pd.line1;
      line2 = pd.line2;
      line3 = pd.line3;
      activeCc = pd.ccPin || (hasSample ? inferCcPinFromVoltages(cc1V, cc2V) : 0);
    } else if (hasSample) {
      const fb = classifyFallbackProtocol(vbus, dpV, dmV);
      line1 = fb.line1;
      line2 = fb.line2;
      line3 = '';
    }

    this._protoLine1.textContent = line1;
    this._protoLine1.setAttribute('class', line1.length > 13 ? 'um-km3-proto-main is-compact' : 'um-km3-proto-main');
    this._protoLine2.textContent = line2;
    this._protoLine3.textContent = line3;

    // Position the active CC highlight box over CC1 (slot 2) or CC2 (slot 3)
    const ccSlot = activeCc === 1 ? cc1Slot : (activeCc === 2 ? cc2Slot : -1);
    if (ccSlot >= 0 && ccSlot < 4) {
      this._ccBar.setAttribute('y', PROTO_Y + 1 + ccSlot * 14);
      this._ccBar.setAttribute('opacity', '1');
    } else {
      this._ccBar.setAttribute('opacity', '0');
    }
  },

  _renderDigits(key, str) {
    if (this._lastDigitStr[key] === str) return;
    this._lastDigitStr[key] = str;
    const g = this[`_${key}Group`];
    const paths = this[`_${key}Paths`];
    g.setAttribute('data-value', str);
    let x = 0;
    for (let i = 0; i < MAX_GLYPHS; i++) {
      const ch = i < str.length ? str[i] : '';
      const d = ch ? (DIN44_GLYPHS[ch] || '') : '';
      const p = paths[i];
      if (d) {
        p.setAttribute('d', d);
        p.setAttribute('transform', `translate(${x},0)`);
      } else {
        p.setAttribute('d', '');
      }
      if (ch) x += (ch === '.' || ch === ' ') ? 10 : 25;
    }
  },

  _band(key, value, fullScale) {
    this._renderDigits(key, formatKm3Digits(value));
    this[`_${key}Fill`].setAttribute('width', TILE_W * clamp01(Math.abs(value) / (fullScale || 1)));
  },

  _bandBlank(key) {
    this._renderDigits(key, '-');
    this[`_${key}Fill`].setAttribute('width', 0);
  },

  _setArrow(amps) {
    if (!Number.isFinite(amps) || Math.abs(amps) < IBUS_ARROW_MIN_A) {
      this._arrow.setAttribute('d', '');
      return;
    }
    const cx = TILE_X + TILE_W - 13;
    const cy = BANDS.ibus.y + 11;
    const r = 8.2;
    const dir = amps < 0 ? -1 : 1;
    const tip = cx + dir * r * 0.56;
    const tail = cx - dir * r * 0.52;
    const neck = cx + dir * r * 0.08;
    this._arrow.setAttribute(
      'd',
      `M${cx} ${cy} m${-r} 0 a${r} ${r} 0 1 0 ${2 * r} 0 a${r} ${r} 0 1 0 ${-2 * r} 0 Z `
      + `M${tail} ${cy - 1.5} L${neck} ${cy - 1.5} L${neck} ${cy - 4.2} `
      + `L${tip} ${cy} L${neck} ${cy + 4.2} L${neck} ${cy + 1.5} `
      + `L${tail} ${cy + 1.5} Z`,
    );
  },
};
