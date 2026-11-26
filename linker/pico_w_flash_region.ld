/* Pico W (RP2040, 2 MB). Replaces the SDK's generated pico_flash_region.ld
 * for that board only (CMake copies this file to that name). The image,
 * boot2, and the embedded CYW43439 blob share this region. LittleFS starts
 * at the end of it. There is no A/B slot and no partition table.
 *
 * PICO_FLASH_SIZE_BYTES stays the real 2 MB, so flash_range_erase and
 * flash_range_program can still reach LittleFS and the PEX partition.
 */
FLASH(rx) : ORIGIN = 0x10000000, LENGTH = 1024 * 1024
