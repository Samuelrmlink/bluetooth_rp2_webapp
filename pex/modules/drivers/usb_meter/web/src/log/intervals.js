// Half-open time intervals [from, to) in microseconds — coverage arithmetic
// for history planning and gap-band computation. Pure and DOM-free.

export function mergeIntervals(list) {
  const s = (list || [])
    .filter((iv) => iv && iv[1] > iv[0])
    .map((iv) => [iv[0], iv[1]])
    .sort((p, q) => p[0] - q[0]);
  const out = [];
  for (const iv of s) {
    const last = out[out.length - 1];
    if (last && iv[0] <= last[1]) {
      if (iv[1] > last[1]) last[1] = iv[1];
    } else {
      out.push(iv);
    }
  }
  return out;
}

export function subtractIntervals(a, b, covered) {
  const out = [];
  let x = a;
  for (const iv of covered || []) {
    if (iv[1] <= x) continue;
    if (iv[0] >= b) break;
    if (iv[0] > x) out.push([x, Math.min(iv[0], b)]);
    x = Math.max(x, iv[1]);
    if (x >= b) break;
  }
  if (x < b) out.push([x, b]);
  return out;
}

export function overlaps(iv, a, b) {
  return iv[0] < b && iv[1] > a;
}

export function totalLength(list) {
  let n = 0;
  for (const iv of list || []) n += Math.max(0, iv[1] - iv[0]);
  return n;
}
