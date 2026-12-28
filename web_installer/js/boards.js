/**
 * BTGW Board Catalog & GitHub Release Asset Matcher.
 *
 * Covers every RP2350, RP2040, ESP32-C5, and ESP32-C6 BTGW board target,
 * its bootloader protocol, default web UI tar profile, and release asset rules.
 */

export const BOARD_GROUPS = [
  { id: 'rp2350', label: 'RP2350 (ARM Cortex-M33)' },
  { id: 'rp2040', label: 'RP2040 (ARM Cortex-M0+)' },
  { id: 'esp32c5', label: 'ESP32-C5 (Dual-Band Wi-Fi 6 + BLE 5.3)' },
  { id: 'esp32c6', label: 'ESP32-C6 (Wi-Fi 6 + BLE 5.3)' },
];

export const BOARDS = [
  // ---- RP2350 ----
  {
    id: 'pico2w',
    name: 'Raspberry Pi Pico 2 W',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'CYW43439 (Wi-Fi + BLE)',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-pico2w-v[^/]+-provision\.uf2$/i,
      /btgw-pico2w-v[^/]+\.uf2$/i,
      /pico2w[^/]*\.uf2$/i,
    ],
    excludePatterns: [/pico2w-sd/i],
    bootHint: 'Hold BOOTSEL while plugging in USB (or click Reset while holding BOOTSEL). Board enumerates as RP2350 PICOBOOT / RP2350 drive.',
    notes: 'Standard Pico 2 W image (4 MB flash, CYW43439 Wi-Fi + BLE, WireGuard, USB-NCM, USB Serial, PEX).',
  },
  {
    id: 'pico2w-sd',
    name: 'Raspberry Pi Pico 2 W (SD Card)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'CYW43439 (Wi-Fi + BLE)',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-pico2w-sd-v[^/]+-provision\.uf2$/i,
      /btgw-pico2w-sd-v[^/]+\.uf2$/i,
      /pico2w-sd[^/]*\.uf2$/i,
    ],
    excludePatterns: [/pico2w-sd-spp/i],
    bootHint: 'Hold BOOTSEL while plugging in USB. Board enumerates as RP2350 PICOBOOT / RP2350 drive.',
    notes: 'Pico 2 W with MicroSD card support (SDIO/SPI) and crash logging.',
  },
  {
    id: 'pico2w-sd-spp',
    name: 'Raspberry Pi Pico 2 W (SD + BT Classic SPP)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'CYW43439 (Wi-Fi + BLE + Classic SPP)',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-pico2w-sd-spp-v[^/]+-provision\.uf2$/i,
      /btgw-pico2w-sd-spp-v[^/]+\.uf2$/i,
      /pico2w-sd-spp[^/]*\.uf2$/i,
    ],
    bootHint: 'Hold BOOTSEL while plugging in USB. Board enumerates as RP2350 PICOBOOT / RP2350 drive.',
    notes: 'Pico 2 W with MicroSD card and Bluetooth Classic SPP/NAP enabled.',
  },
  {
    id: 'fruit-jam',
    name: 'Adafruit Fruit Jam (RP2350B + ESP32-C6)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'ESP32-C6 SPI Co-Processor (Wi-Fi 6 + BLE 5.3)',
    flashMB: 16,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    companionBoardId: 'fruit-jam-esp32c6-rf',
    assetPatterns: [
      /btgw-fruit-jam-v[^/]+-provision\.uf2$/i,
      /btgw-fruit-jam-v[^/]+\.uf2$/i,
      /fruit-jam(?!-esp32c6)[^/]*\.uf2$/i,
    ],
    excludePatterns: [/esp32c6/i],
    bootHint: 'Hold BOOTSEL while pressing RESET (or plugging USB-C). Enumerates as RP2350 PICOBOOT / RP2350 drive.',
    notes: '16 MB flash, 8 MB PSRAM, 4-bit SDIO MicroSD, PIO-USB Host hub. Pair with companion Fruit Jam ESP32-C6 RF co-processor firmware.',
  },
  {
    id: 'fruit-jam-esp32c6-rf',
    name: 'Adafruit Fruit Jam — ESP32-C6 RF Co-Processor',
    group: 'esp32c6',
    mcu: 'esp32c6',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: 'On-board ESP32-C6 SPI RF Co-Processor',
    flashMB: 4,
    defaultWebTar: 'none',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-fruit-jam-esp32c6-rf-v[^/]+-merged\.bin$/i,
      /fruit-jam-esp32c6-rf[^/]*\.bin$/i,
    ],
    bootHint: 'Connect to the ESP32-C6 UART bridge (or flash from RP2350 using the esp_flasher PEX module).',
    notes: 'Companion SPI Wi-Fi 6 / BLE 5.3 RF firmware for Adafruit Fruit Jam. Does not require web UI or config tars.',
  },
  {
    id: 'waveshare-rp2350b-plus-w-psram',
    name: 'Waveshare RP2350B-Plus-W (PSRAM)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'RM2 / CYW43439 (Wi-Fi + BLE)',
    flashMB: 16,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-waveshare-rp2350b-plus-w-psram-v[^/]+-provision\.uf2$/i,
      /waveshare-rp2350b-plus-w-psram[^/]*\.uf2$/i,
    ],
    bootHint: 'Hold BOOT button while plugging USB-C (or tap RESET while holding BOOT).',
    notes: 'RP2350B with QSPI PSRAM, 48 GPIOs, RM2 (CYW43439) Wi-Fi + BLE.',
  },
  {
    id: 'waveshare-rp2350b-plus-w-nopsram',
    name: 'Waveshare RP2350B-Plus-W (No PSRAM)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'RM2 / CYW43439 (Wi-Fi + BLE)',
    flashMB: 16,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-waveshare-rp2350b-plus-w-nopsram-v[^/]+-provision\.uf2$/i,
      /waveshare-rp2350b-plus-w-nopsram[^/]*\.uf2$/i,
    ],
    bootHint: 'Hold BOOT button while plugging USB-C (or tap RESET while holding BOOT).',
    notes: 'RP2350B without PSRAM (standard SRAM heap), RM2 (CYW43439) Wi-Fi + BLE.',
  },
  {
    id: 'pico2',
    name: 'Raspberry Pi Pico 2 (No Radio)',
    group: 'rp2350',
    mcu: 'rp2350',
    flasher: 'picoboot',
    radio: 'None (USB-NCM / W5500 Ethernet / USB Serial)',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-pico2-v[^/]+-provision\.uf2$/i,
      /btgw-pico2-v[^/]+\.uf2$/i,
    ],
    excludePatterns: [/pico2w/i],
    bootHint: 'Hold BOOTSEL while plugging in USB. Board enumerates as RP2350 PICOBOOT / RP2350 drive.',
    notes: 'Non-wireless RP2350 with USB-NCM, optional W5500 Ethernet, USB Serial, and PEX.',
  },

  // ---- RP2040 ----
  {
    id: 'picow',
    name: 'Raspberry Pi Pico W',
    group: 'rp2040',
    mcu: 'rp2040',
    flasher: 'picoboot',
    radio: 'CYW43439 (Wi-Fi + BLE)',
    flashMB: 2,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-picow-v[^/]+-provision\.uf2$/i,
      /btgw-picow-v[^/]+\.uf2$/i,
      /picow[^/]*\.uf2$/i,
    ],
    bootHint: 'Hold BOOTSEL while plugging in USB. Board enumerates as RP2040 PICOBOOT / RPI-RP2 drive.',
    notes: '2 MB flash, 264 KB SRAM, CYW43439 Wi-Fi + BLE. Consider unchecking Web UI tar and using the Hosted BTGW Web App to keep flash free.',
  },
  {
    id: 'pico',
    name: 'Raspberry Pi Pico (No Radio)',
    group: 'rp2040',
    mcu: 'rp2040',
    flasher: 'picoboot',
    radio: 'None (USB-NCM / USB Serial)',
    flashMB: 2,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-pico-v[^/]+-provision\.uf2$/i,
      /btgw-pico-v[^/]+\.uf2$/i,
    ],
    excludePatterns: [/picow|pico2/i],
    bootHint: 'Hold BOOTSEL while plugging in USB. Board enumerates as RP2040 PICOBOOT / RPI-RP2 drive.',
    notes: '2 MB flash, 264 KB SRAM, USB-NCM, USB Serial, PEX m0p.',
  },
  {
    id: 'feather-rp2040-usbh',
    name: 'Adafruit Feather RP2040 USB Host',
    group: 'rp2040',
    mcu: 'rp2040',
    flasher: 'picoboot',
    radio: 'None (PIO-USB Host / USB-NCM / Serial)',
    flashMB: 8,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-feather-rp2040-usbh-v[^/]+-provision\.uf2$/i,
      /btgw-feather-rp2040-usbh-v[^/]+\.uf2$/i,
    ],
    excludePatterns: [/usbh-wifi/i],
    bootHint: 'Hold BOOTSEL while tapping RESET (or plugging USB-C). Enumerates as RP2040 PICOBOOT / RPI-RP2 drive.',
    notes: '8 MB flash, PIO-USB Host port for USB power meters & peripherals.',
  },
  {
    id: 'feather-rp2040-usbh-wifi',
    name: 'Adafruit Feather RP2040 USB Host + Wi-Fi',
    group: 'rp2040',
    mcu: 'rp2040',
    flasher: 'picoboot',
    radio: 'External CYW43439 (Wi-Fi + BLE)',
    flashMB: 8,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-feather-rp2040-usbh-wifi-v[^/]+-provision\.uf2$/i,
      /btgw-feather-rp2040-usbh-wifi-v[^/]+\.uf2$/i,
      /feather-rp2040-usbh-wifi[^/]*\.uf2$/i,
    ],
    bootHint: 'Hold BOOTSEL while tapping RESET (or plugging USB-C). Enumerates as RP2040 PICOBOOT / RPI-RP2 drive.',
    notes: '8 MB flash, PIO-USB Host + external CYW43439 SPI radio.',
  },

  // ---- ESP32-C5 ----
  {
    id: 'xiao-esp32c5-psram',
    name: 'Seeed XIAO ESP32-C5 (PSRAM)',
    group: 'esp32c5',
    mcu: 'esp32c5',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: 'Dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5.3',
    flashMB: 8,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-xiao-esp32c5-psram-v[^/]+-merged\.bin$/i,
      /xiao-esp32c5-psram[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset over USB-C usually enters ROM bootloader automatically. If sync fails: hold BOOT, tap RESET, release BOOT.',
    notes: '8 MB flash, 8 MB PSRAM, dual-band Wi-Fi 6 + BLE 5.3, WireGuard, native USB-Serial/JTAG.',
  },
  {
    id: 'generic-esp32c5-psram',
    name: 'Generic ESP32-C5 (PSRAM)',
    group: 'esp32c5',
    mcu: 'esp32c5',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: 'Dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5.3',
    flashMB: 8,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-generic-esp32c5-psram-v[^/]+-merged\.bin$/i,
      /generic-esp32c5-psram[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset enters ROM bootloader automatically. Manual assist: hold BOOT (GPIO28), tap RESET/EN, release BOOT.',
    notes: 'Generic ESP32-C5 devkit with PSRAM (8 MB flash).',
  },
  {
    id: 'generic-esp32c5-nopsram',
    name: 'Generic ESP32-C5 (No PSRAM)',
    group: 'esp32c5',
    mcu: 'esp32c5',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: 'Dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5.3',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-generic-esp32c5-nopsram-v[^/]+-merged\.bin$/i,
      /generic-esp32c5-nopsram[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset enters ROM bootloader automatically. Manual assist: hold BOOT, tap RESET/EN, release BOOT.',
    notes: 'Generic 4 MB ESP32-C5 devkit without PSRAM.',
  },
  {
    id: 'waveshare-esp32c5-mini-nopsram',
    name: 'Waveshare ESP32-C5-MINI',
    group: 'esp32c5',
    mcu: 'esp32c5',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: 'Dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5.3',
    flashMB: 4,
    defaultWebTar: 'full',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-waveshare-esp32c5-mini-nopsram-v[^/]+-merged\.bin$/i,
      /waveshare-esp32c5-mini[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset enters ROM bootloader automatically. Manual assist: hold BOOT, tap RESET, release BOOT.',
    notes: '4 MB flash, dual-band Wi-Fi 6 + BLE 5.3, optional W5500 Ethernet.',
  },

  // ---- ESP32-C6 ----
  {
    id: 'xiao-esp32c6',
    name: 'Seeed XIAO ESP32-C6',
    group: 'esp32c6',
    mcu: 'esp32c6',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: '2.4 GHz Wi-Fi 6 + BLE 5.3 (RF antenna switch)',
    flashMB: 4,
    defaultWebTar: 'esp32c6',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-xiao-esp32c6-v[^/]+-merged\.bin$/i,
      /xiao-esp32c6[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset over USB-C usually enters ROM bootloader automatically. Manual assist: hold BOOT, tap RESET, release BOOT.',
    notes: '4 MB flash with compact 384 KB LittleFS — auto-selects compact ESP32-C6 web UI tar (or use Hosted BTGW Web App!).',
  },
  {
    id: 'generic-esp32c6',
    name: 'Generic ESP32-C6',
    group: 'esp32c6',
    mcu: 'esp32c6',
    flasher: 'esptool',
    flashOffset: 0x0,
    radio: '2.4 GHz Wi-Fi 6 + BLE 5.3',
    flashMB: 4,
    defaultWebTar: 'esp32c6',
    defaultTransport: 'serial',
    assetPatterns: [
      /btgw-generic-esp32c6-v[^/]+-merged\.bin$/i,
      /generic-esp32c6[^/]*\.bin$/i,
    ],
    bootHint: 'Auto-reset enters ROM bootloader automatically. Manual assist: hold BOOT (GPIO9), tap RESET/EN, release BOOT.',
    notes: '4 MB flash ESP32-C6 devkit — auto-selects compact ESP32-C6 web UI tar (or use Hosted BTGW Web App!).',
  },
];

export function getBoardById(id) {
  return BOARDS.find((b) => b.id === id) || BOARDS[0];
}

function findAsset(assets, patterns, exclude = []) {
  if (!Array.isArray(assets)) return null;
  for (const rx of patterns) {
    const hit = assets.find((a) => {
      const name = String(a?.name || '');
      if (!rx.test(name)) return false;
      return !exclude.some((ex) => ex.test(name));
    });
    if (hit) return hit;
  }
  return null;
}

/**
 * Match firmware, default web UI tar, and optional PEX drivers tar for a board
 * from a GitHub release object (or mirrored releases.json entry).
 */
export function matchReleaseAssets(boardOrId, release) {
  const board = typeof boardOrId === 'string' ? getBoardById(boardOrId) : boardOrId;
  const assets = Array.isArray(release?.assets) ? release.assets : [];

  const firmware = findAsset(assets, board.assetPatterns || [], board.excludePatterns || []);

  let webTar = null;
  if (board.defaultWebTar === 'esp32c6') {
    webTar = findAsset(assets, [
      /btgw-web-esp32c6-v[^/]+\.tar\.gz$/i,
      /btgw-web-esp32c6[^/]*\.tar(\.gz)?$/i,
      /btgw-web-full-v[^/]+\.tar\.gz$/i,
    ]);
  } else if (board.defaultWebTar === 'full') {
    webTar = findAsset(assets, [
      /btgw-web-full-v[^/]+\.tar\.gz$/i,
      /btgw-web-full[^/]*\.tar(\.gz)?$/i,
    ]);
  }

  const pexTar = findAsset(assets, [
    /btgw-pex-drivers-v[^/]+\.tar\.gz$/i,
    /btgw-pex-drivers[^/]*\.tar(\.gz)?$/i,
  ]);

  let companionFirmware = null;
  if (board.companionBoardId) {
    const comp = getBoardById(board.companionBoardId);
    companionFirmware = findAsset(assets, comp.assetPatterns || [], comp.excludePatterns || []);
  }

  return { firmware, webTar, pexTar, companionFirmware };
}
