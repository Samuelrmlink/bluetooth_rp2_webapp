// KM003C .mencrypt firmware parser & HW 2.1 vs 2.4 bootloader compatibility checks.
// Ported from km003c_rp2_webapp/web/js/flash/flasher.js.

export const LEGACY_APP_CEILING = 0x6fffe; // HW 2.1 bootloader app-size limit (~448 KiB)

export function roundUp16(n) {
  return (n + 15) & ~15;
}

// Bootloader generation from HW version string:
//   HW 2.1 -> 'legacy' (0x6FFFE ceiling)
//   HW 2.4+ -> 'current' (no 0x6FFFE ceiling)
export function bootGen(hwVer) {
  const m = /^(\d+)\.(\d+)/.exec(String(hwVer || '').trim());
  if (!m) return 'unknown';
  const n = parseInt(m[1], 10) * 100 + parseInt(m[2], 10);
  return n >= 204 ? 'current' : 'legacy';
}

// Qt QDataStream (big-endian): u32 count, N UTF-16BE QStrings, QByteArray body.
export function parseMencrypt(buf) {
  const b = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
  if (b.length < 8) throw new Error('file too small to be a .mencrypt');
  const dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
  let o = 0;
  const need = (n) => {
    if (o + n > b.length) throw new Error('truncated .mencrypt file');
  };
  const u32 = () => { need(4); const v = dv.getUint32(o, false); o += 4; return v >>> 0; };
  const qstr = () => {
    const n = u32();
    if (n === 0xffffffff) return null;
    need(n);
    let s = '';
    for (let i = 0; i + 1 < n; i += 2) {
      s += String.fromCharCode((b[o + i] << 8) | b[o + i + 1]);
    }
    o += n;
    return s;
  };
  const count = u32();
  if (count === 0 || count > 64) throw new Error('not a .mencrypt (bad header)');
  const strings = [];
  for (let i = 0; i < count; i++) strings.push(qstr());
  const blen = u32();
  if (blen === 0xffffffff || blen === 0) throw new Error('no firmware body');
  need(blen);
  const body = b.subarray(o, o + blen);
  const size = strings[7] ? parseInt(strings[7], 10) : body.length;
  const crc = strings[6] ? (parseInt(strings[6], 16) >>> 0) : 0;
  return {
    strings,
    body,
    model: strings[3] || '',
    version: strings[4] || '',
    date: strings[5] || '',
    size: Number.isFinite(size) && size > 0 ? size : body.length,
    crc,
    changelog: strings[9] || strings[8] || '',
    trimmedCipher() {
      const sendLen = Math.min(body.length, roundUp16(this.size));
      return body.subarray(0, sendLen);
    },
  };
}

// Returns a blocking error string, or '' if safe to flash.
export function checkFirmwareCompat(fw, meter) {
  if (!fw) return 'No firmware file selected.';
  if (meter && !meter.isBootloader) {
    if (meter.model && fw.model && meter.model.toUpperCase() !== fw.model.toUpperCase()) {
      return `Firmware is for ${fw.model}, but this meter is ${meter.model}.`;
    }
    const gen = bootGen(meter.hwVer);
    if (gen === 'legacy' && fw.size > LEGACY_APP_CEILING) {
      return `Firmware (${(fw.size / 1024).toFixed(1)} KiB) exceeds HW ${meter.hwVer} legacy bootloader ceiling (${(LEGACY_APP_CEILING / 1024).toFixed(1)} KiB); it would flash but not boot.`;
    }
  }
  return '';
}
