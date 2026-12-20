// Firmware file name helpers for KM003C .mencrypt images.
// Ported from km003c_rp2_webapp/web/js/flash/fw-name.js.

const BUILD_RE = /^km003c_([^_]+)_(.+)_b(\d{4})(\d{2})(\d{2})\.(\d{2})(\d{2})(?: ?\(\d+\))?\.mencrypt$/i;

export function parseBuildName(name) {
  const m = BUILD_RE.exec(String(name || '').trim());
  if (!m) return null;
  const [, version, tag, y, mo, d, h, mi] = m;
  if (+mo < 1 || +mo > 12 || +d < 1 || +d > 31 || +h > 23 || +mi > 59) return null;
  return { version, tag, stamp: `${y}-${mo}-${d} ${h}:${mi}` };
}

export function vLabel(version) {
  const v = String(version || '').trim();
  if (!v) return '';
  return /^v/i.test(v) ? v : `v${v}`;
}

export function fwLabel(name, version) {
  const parts = [];
  const n = String(name || '').trim();
  if (n) parts.push(n);
  const v = vLabel(version);
  if (v) parts.push(v);
  let s = parts.join(' — ');
  const b = parseBuildName(n);
  if (b) s += ` · build ${b.stamp}`;
  return s;
}

export function buildLabel(name) {
  const b = parseBuildName(name);
  return b ? `build ${b.stamp}` : '';
}

export function cloudFileName(key) {
  const k = String(key || '');
  return k.slice(k.lastIndexOf('/') + 1);
}
