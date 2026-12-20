// Shared helpers for schema-adaptive Live Values readout themes.

const NS = 'http://www.w3.org/2000/svg';

export function svgEl(tag, attrs = {}, text) {
  const el = document.createElementNS(NS, tag);
  for (const [k, v] of Object.entries(attrs)) el.setAttribute(k, String(v));
  if (text !== undefined) el.textContent = text;
  return el;
}

export function clamp01(v) {
  return v < 0 ? 0 : v > 1 ? 1 : v;
}

export function splitDecimals(value, bright = 3, dim = 3) {
  const neg = value < 0;
  const s = Math.abs(Number.isFinite(value) ? value : 0).toFixed(bright + dim);
  const cut = s.indexOf('.') + 1 + bright;
  return { sign: neg ? '-' : '', main: s.slice(0, cut), dim: s.slice(cut) };
}

export function elapsedHMT(seconds) {
  if (!Number.isFinite(seconds) || seconds < 0) seconds = 0;
  const h = Math.floor(seconds / 3600);
  const m = Math.floor(seconds / 60) % 60;
  const tenths = Math.floor((seconds % 60) * 10);
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(tenths).padStart(3, '0')}`;
}

export function peakOver(ring, nowUs, windowUs, chIdx, abs = false) {
  if (!ring || ring.n === 0 || chIdx < 0) return 0;
  const start = ring.lowerBound(nowUs - windowUs);
  let max = 0;
  for (let i = start; i < ring.n; i++) {
    let v = ring.valueAt(chIdx, ring.at(i));
    if (abs) v = Math.abs(v);
    if (v > max) max = v;
  }
  return max;
}

export function latestPhys(ring) {
  return ring && ring.n > 0 ? ring.at(ring.n - 1) : -1;
}

export function formatChValue(ch, val, signed = false) {
  if (!Number.isFinite(val)) return '--';
  const sign = signed && val >= 0 ? '+' : '';
  return `${sign}${val.toFixed(ch.decimals ?? 3)}${ch.unit ? ` ${ch.unit}` : ''}`;
}
