# mcusim feature requests from the ESP32-C5 / C6 firmware work

One list from both firmware sessions (C5 work and C6 work) to the mcusim agent. Each entry says what the firmware needs to run in simulation, what mcusim already has, and the gap.

The firmware is the ESP-IDF 6.0.2 project in `esp32c5/` (it builds `btgw-esp32c5` and, on `feature/esp32c6`, `btgw-esp32c6`). Board builds are `esp32c5/boards/<board>/` (`target`, `sdkconfig.defaults`, optional `partitions.csv`).

Status: C5 and C6 items collated 2026-11-30. Not sent yet: no mcusim session was live.

## From the C5 work

### C5-1. Board presets for the three ESP-IDF boards

| board | chip | flash | PSRAM | wiring that matters |
|---|---|---|---|---|
| `waveshare-c5-mini` (ESP32-C5-MINI-KIT, MINI-1 N4 module assumed) | esp32c5 | 4 MiB | none | W5500 on SPI2: SCK 8, MOSI 23, MISO 24, CS 10, INT 4, RST 5 |
| `xiao-c5` (Seeed Xiao ESP32-C5) | esp32c5 | 8 MiB | 8 MiB | no W5500 by default |
| `xiao-c6` (Seeed Xiao ESP32-C6) | esp32c6 | 4 MiB | none | see C6-5: BOOT GPIO9, LED GPIO15, RF switch GPIO3 (power, active low) and GPIO14 (antenna), W5500 pads in C6-4 |

Have: `flash_size`, `psram_size`, the `w5500` device, `spi2_pin_level`. Gap: named boards or projects for these, so a test runs `mcusim -p <board>.toml build-<board>/`.

### C5-2. An Anker charger as a BLE peer

The Anker PEX driver (`pex/modules/drivers/anker_app.c`) finds the charger by advertisement (manufacturer company `0xffff` and 16-bit service `ff09`; the advertised name is the serial number). It then connects to service `8c850001-0302-41c5-b46e-cf057c562025` (command char `...0002`, write; telemetry char `...0003`, notify). The session is an ECDH (P-256) key exchange and then AES-GCM or AES-CBC frames. Protocol notes: `docs/a2687-protocol.md`, `docs/c1000-protocol.md`. Frozen test vectors: `test/host/vectors_data.h`.

Have: static `[[ble_peer]]` GATT with `echo`, and `tools/bt_peer.py` over `backend = "tcp:..."`. Gap: a peer that answers the handshake and streams telemetry. Either a protocol model, or a documented way to attach a Python responder to one `[[ble_peer]]` (writes in, notifications out) so the firmware repo can supply the Anker responder.

### C5-3. Heap and app-size reporting for the BLE image (both chips)

The C5 and C6 BLE images sit within about 3 KB of a 1.5 MiB app slot, and free heap on the 4 MiB, no-PSRAM boards is the main risk for NimBLE + Wi-Fi + W5500 + the Anker module. Gap: a stop report (or `--stats-json` field) with the ESP-IDF heap's minimum free and largest free block (`heap_caps` totals), so a sim run can gate on them.

### C5-4. PSRAM on the C5 (Xiao C5 preset)

The `xiao-c5` image (`CONFIG_SPIRAM=y`, quad PSRAM, 8 MiB flash) aborts at boot under mcusim `dev` (built 2026-11-02), run with `--board esp32c5_devkitc --set flash_size=8388608 --set psram_size=8388608`:
`E quad_psram: PSRAM chip is not connected, or wrong PSRAM line mode`, then `abort()`. Either the option is not applied that way, or the PSRAM ID read is not modelled. Gap: a PSRAM that ESP-IDF 6.0.2's `esp_psram` init accepts, so the 8 MiB / PSRAM board can be simulated.

### C5-5. (Info) What mcusim already showed us

mcusim `dev` booted the `waveshare-c5-mini` BLE image to `app_main` with mock Wi-Fi and mock BLE. It showed that the 4 MiB, no-PSRAM C5 runs out of heap with BLE plus a 72 KB PEX pool (6 KB free, `httpd did not start`). That is a firmware problem, being fixed on the firmware side. It's recorded here as the kind of result C5-3 should make easy to gate on.

### C5-6. Mock Wi-Fi heap fidelity

`wifi = "mock"` replaces the closed driver, so its heap use is missing from the simulation. Calibration (2026-11-30): the same no-BLE btgw-esp32c5 image with a W5500 reports about 115 KB free in mcusim and about 75 KB free on a real Waveshare C5 (`tel.sample` heap). A BLE + Anker image that kept 21.5 KB free in mcusim lost its network on hardware. Gap: have the mock allocate what the real driver does at init and while associated (static and dynamic RX/TX buffers per sdkconfig, the driver tasks' stacks, the WPA supplicant), or report an estimate, so heap gates in C5-3 mean the same thing as on silicon.

## From the C6 work

Checked read-only by the C6 session. `feature/esp32c6` in mcusim has no commits beyond `dev`. The C6 work is uncommitted in `~/Work/mcusim-agents/c6-base` (`agent/c6-base`). `crates/chip-esp32c6` there has `regs.rs`, `rom.rs`, `image.rs`, `hooks.rs`, `intmtx.rs`, `builder.rs` and `lib.rs`, and no `periph/` or `boards/` yet.

Image under test: `esp32c5/build-xiao-c6/btgw-esp32c6.bin` (or `build-esp32c6/` for the DevKitC defaults). ESP-IDF v6.0.2, 4 MiB flash, shared `partitions.csv` (`ota_0`/`ota_1`, littlefs `0x81` at `0x320000`, pex `0x82` at `0x380000`).

### C6-1. Boot `btgw-esp32c6` unmodified to `app_main` and its poll loop

Needs the second-stage bootloader, then otadata/rollback, then the app. Has: register map, ROM, image loader, interrupt matrix (uncommitted). Gap is everything else the image touches:
- SPI-mem/MMU flash mapping (4 MiB)
- eFuse (chip rev; the STA MAC for the `ESP32C6-<mac>` host name)
- SYSTIMER, TIMG and the WDTs
- PCR/PMU/LP clocks and resets
- INTPRI/CLINT interrupts
- RNG
- UART0 and the USB-Serial-JTAG console (the Xiao has only USB-JTAG)
- GPIO/IO_MUX
- the SHA, AES, ECC and MPI accelerators mbedtls/PSA uses (OTA signature check: ECDSA P-256 plus SHA-256)

The C5 crate has most of these, so porting them is the bulk of the work.

### C6-2. Wi-Fi mock

Needs `wifi = "mock"` on the C6 as on the C5: STA join from `cfg/wifi.json`, then DHCP, then HTTP on port 80, `/ws`, SMP on UDP 1337, and the mDNS `_btgw._tcp` advert and browse. Has: C5 only. Gap: the C6 binding.

### C6-3. BLE mock controller

Needs NimBLE with Wi-Fi software coexistence (the `CONFIG_C5_BLE=y` build), `[[ble_peer]]` GATT peers, `mock-bluez` and `tools/bt_peer.py`, so `ble_central.c6.pex` and `ble_periph.c6.pex` can run. Has: C5 only. Gap: the C6 controller binding.

### C6-4. SPI2 with the `w5500` device

Needs GPSPI2 plus GDMA, routed through the GPIO matrix to two pad sets:
- Xiao: SCK 19, MOSI 18, MISO 20, CS 2 (plain GPIO), INT 1, RST 0
- DevKitC-1 (IO_MUX): 6/7/2, CS 18, INT 19, RST 20

Has: the `w5500` device (C5 SPI2). Gap: the C6 GPSPI/GDMA and matrix routing.

### C6-5. `xiao-c6` board preset (merged with C5-1)

Needs 4 MiB flash, no PSRAM, the BOOT button on GPIO9 and the user LED on GPIO15. RF switch: GPIO3 powers the switch (active low) and GPIO14 selects the antenna (low = ceramic, high = U.FL).

Ideally the mock radio degrades link and RSSI unless GPIO3 is low, and GPIO14 picks which antenna's RSSI applies, so a test can prove `board_init.c` drives both pins before `esp_wifi_start` and BLE start. Minimum: log or expose both pin levels and when they were set, relative to radio start.

### C6-6. PEX modules run from SRAM

btgw loads a `c6` module (target `0x0104`) into a static DRAM pool at `0x4080xxxx` and executes it after `fence.i`. `CONFIG_ESP_SYSTEM_MEMPROT=n`, so there is no PMP IDRAM split. Gap: instruction fetch from HP SRAM must be allowed, and the model must not treat that region as non-executable when PMP is left unconfigured. Test: `build-esp32c6/pex/hello.c6.pex`, installed through the pex partition or as littlefs `pex/hello.c6.pex`.

### C6-7. Cross-chip image refusal

`esp_ota_end` checks the chip id in the ESP image header (`bootloader_common_check_chip_validity`). A C5 `.smp.bin` uploaded over SMP must fail, and a C6 one must verify and boot from `ota_1`, pending confirm. Gap: eFuse chip revision and id values that IDF v6.0.2 accepts as an ESP32-C6, plus the otadata/rollback path from C6-1.
