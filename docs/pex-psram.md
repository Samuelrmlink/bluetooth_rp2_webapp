# External PSRAM & PEX Group `psram` (v1.0)

BTGW provides optional system-level external QSPI PSRAM support on RP2350 boards (QMI secondary chip select `XIP_CS1` mapped at `0x11000000`), exposing:

1. **Owner-tracked dynamic PSRAM allocation** (`pex_psram_alloc` / `pex_psram_free`) for PEX modules that need large buffers outside internal SRAM.
2. **System-wide named content-addressed cache** (`pex_psram_cache_*`) that stores firmware `.tar`/`.bin` packages or arbitrary blobs in PSRAM with automatic SHA-256 + CRC32 computation, LRU eviction of unpinned entries, and persistence across PEX module reloads.
3. **Virtual filesystem volume `psram:/<name>`** inside PEX Group `fs` (`pex_fs_open`, `pex_fs_read`, `pex_fs_seek`, `pex_fs_stat`, `pex_fs_list`), so **every** PEX module (`swd_*`, `rl78_tool0`, `mcumgr_ble`, `mcu_commander`) can read cached PSRAM blobs transparently with zero code changes.
4. **System WebSocket ops (`psram.*`) and binary HTTP upload (`POST /api/psram/cache`)** for host utilities and web UIs.

---

## 1. Hardware Support & Safe Auto-Detection

- **Kconfig (`src/mem/Kconfig`)**:
  - `CONFIG_PSRAM`: enabled by default on RP2350 boards, disabled on RP2040.
  - `CONFIG_PSRAM_CS_PIN`: defaults to `-1` (use the board header's `PICO_PSRAM_CS_PIN`, e.g. `GPIO 47` on `boards/waveshare_rp2350b_plus_w.h` and Pimoroni Pico Plus 2). Valid RP2350 `XIP_CS1` pins are `0`, `8`, `19`, and `47`.
- **Boot Probe (`psram_init()`)**:
  - Runs from SRAM with interrupts masked while QMI Direct Mode is active.
  - Issues QPI Exit (`0xF5`), Reset (`0x66`/`0x99`), and `RDID` (`0x9F`). Recognizes APS6404L / LY68L6400 / ESP-PSRAM64 / IPS6404 (`MFID = 0x0D`, `KGD = 0x5D`) and decodes density (`2 / 4 / 8 / 16 MiB`).
  - Enters QPI mode (`0x35`), configures QMI M1 (`0xEB` Quad Read, `0x38` Quad Write, `1024 B` pagebreak, `tCEM <= 8 us`, `tCPH >= 50 ns`), enables `XIP_CTRL_WRITABLE_M1_BITS`, and verifies a quick write/readback pattern.
  - Reserves the CS pin in the pin broker (`pins_reserve(pin, PIN_FN_SPI, "psram")`) only when PSRAM is detected.
- **No-PSRAM Boards**:
  - If no chip responds (e.g. unpopulated bottom footprint on Waveshare RP2350B-Plus-W or standard Pico 2 W), `psram_init()` restores the CS pin to `GPIO_FUNC_NULL` and leaves `psram_available() == false`.
  - All system ops, HTTP endpoints, PEX calls, and CLI `--psram-cache` flags handle absent PSRAM cleanly without errors.

---

## 2. PEX Host API — Group `psram` (ID `19`, v1.0)

Import weakly and guard with `pex_has(PEX_GROUP_PSRAM)` (or `pex_avail(...)`) so modules remain portable to hosts without Group 19:

```c
#include "pex.h"

PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);
PEX_WEAK_IMPORT(pex_psram_cache_stat);
PEX_WEAK_IMPORT(pex_psram_cache_map);
```

### Types & Flags

```c
#define PEX_PSRAM_CACHE_PINNED (1u << 0)

typedef struct {
    uint8_t  present;      /* 1 if PSRAM hardware was detected and verified */
    int8_t   cs_pin;       /* XIP_CS1 GPIO pin, or -1 if absent */
    uint16_t cache_count;  /* number of committed cache entries */
    uint32_t size;         /* total usable PSRAM bytes */
    uint32_t used;         /* allocated bytes (blocks + headers) */
    uint32_t free;         /* total free bytes */
    uint32_t largest_free; /* largest contiguous free block */
    uint32_t cache_bytes;  /* sum of committed cache payload sizes */
} pex_psram_info_t;

typedef struct {
    char     name[64];
    char     target[24];   /* optional target hint, e.g. "efr32mg21", "rp2350" */
    uint8_t  sha256[32];
    uint32_t crc32;
    uint32_t size;
    uint32_t flags;        /* PEX_PSRAM_CACHE_PINNED */
    uint32_t created_ms;
    uint32_t last_used_ms;
    uint32_t use_count;
} pex_psram_cache_info_t;
```

### Functions

| Function | Description |
|---|---|
| `int pex_psram_info(pex_psram_info_t *out)` | Query PSRAM presence, total/free/largest_free capacity, and cache statistics. |
| `void *pex_psram_alloc(size_t n)` | Allocate `n` bytes from PSRAM tagged to `pex_self()`; automatically freed on module unload. Returns `NULL` if PSRAM is absent or full. |
| `void pex_psram_free(void *p)` | Free a block allocated by `pex_psram_alloc()`. |
| `int pex_psram_cache_begin(const char *name, const char *target, uint32_t size, uint32_t flags)` | Start streaming a named blob into the system cache (auto-evicts oldest unpinned entries under pressure). Returns handle `>= 0` or `PEX_E*`. |
| `int pex_psram_cache_write(int handle, const void *src, uint32_t len)` | Append bytes to an open cache handle while incrementally computing SHA-256 and CRC32. |
| `int pex_psram_cache_commit(int handle, const uint8_t *expect_sha256)` | Finalize SHA-256/CRC32, optionally verify against `expect_sha256` (`PEX_ECRC` on mismatch), and atomically publish the entry (replacing any older entry of the same name). |
| `void pex_psram_cache_abort(int handle)` | Abort an uncommitted write handle and free its PSRAM block. |
| `int pex_psram_cache_stat(const char *name, pex_psram_cache_info_t *out)` | Query metadata for a committed cache entry by name. |
| `int pex_psram_cache_find_sha256(const uint8_t sha256[32], pex_psram_cache_info_t *out)` | Content-addressed lookup by 32-byte SHA-256 digest (for deduplication). |
| `const void *pex_psram_cache_map(const char *name, uint32_t *size_out)` | Zero-copy read pointer into XIP-mapped PSRAM; updates `last_used_ms` and `use_count`. |
| `int pex_psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len)` | Bounds-checked copy from a committed cache entry. |
| `int pex_psram_cache_list(uint32_t idx, pex_psram_cache_info_t *out)` | Enumerate committed entries (`idx = 0, 1, ...`); returns `PEX_ENOENT` past the end. |
| `int pex_psram_cache_delete(const char *name)` | Delete a named entry and reclaim its PSRAM. |
| `int pex_psram_cache_pin(const char *name, int pinned)` | Pin or unpin an entry to protect it from LRU eviction. |

> **Lifetime rule:** `pex_psram_alloc()` blocks belong to the calling module and are automatically reclaimed on `pex.unload`. Named cache entries (`pex_psram_cache_*`) are system-owned and intentionally **survive module unloads/reloads** so cached firmware packages remain ready for repeated or standalone flashing.

---

## 3. Virtual Filesystem Volume (`psram:/<name>`)

Any PEX module using Group `fs` (`pex_fs_open`, `pex_fs_read`, `pex_fs_seek`, `pex_fs_size`, `pex_fs_stat`, `pex_fs_list`) can read cached blobs via `psram:/<name>` synchronously (no LittleFS flash wear, no SD card required):

- `swd.job {"action":"start", "path":"psram:/v3.1.14_efr32mg21.tar"}`
- `swd.job {"action":"flash_bin", "path":"psram:/app.bin", "addr":0}`
- `mcu.flash {"action":"cache_flash", "name":"v3.1.14_efr32mg21.tar"}`

---

## 4. System WebSocket Ops & HTTP Upload

### WebSocket Ops (`psram.*`)
- `psram.info` — returns `{present, cs_pin, size, used, free, largest_free, alloc_count, cache_count, cache_bytes}` (also embedded in `sys.info` under `"psram"`).
- `psram.list` — lists all committed cache entries (`name`, `path`, `target`, `size`, `sha256`, `crc32`, `pinned`, `use_count`).
- `psram.stat` (`{"name":"..."}` or `{"sha256":"<64 hex>"}`) — returns `{present, found, entry?}` for client-side deduplication.
- `psram.delete` (`{"name":"..."}`) / `psram.clear` (`{"all":false}`) / `psram.pin` (`{"name":"...","pinned":true}`).

### HTTP Binary Cache Upload
`POST /api/psram/cache?name=<name>&target=<family>&sha256=<64hex>&pin=<0|1>`
- Streams the raw binary HTTP body directly into PSRAM while computing SHA-256 and CRC32 on the fly.
- Returns `503 {"ok":false,"present":false,"error":"no psram"}` when no PSRAM hardware is present, `400` on SHA-256 mismatch, `507` if out of PSRAM, or `200` with entry metadata on success.

---

## 5. Python CLI (`--psram-cache`) & Standalone Triggering

Both `tools/swd_efr32_provision.py` and `iti_efr32_tools/efr32_flash_dir.py` accept:
- `--psram-cache`: queries `psram.info`; if PSRAM is absent on the board, logs a note and **silently falls back to normal RAM streaming** (never fails). If PSRAM is present, checks `psram.stat {"sha256": ...}` first — on a cache hit, skips uploading altogether and immediately triggers autonomous flashing from `psram:/<name>`.
- `--psram-name <name>`: custom cache name (default: `<tar filename>`).
- `--psram-pin`: pins the cached image against LRU eviction.

For standalone / GPIO-button-triggered flashing without a computer, `mcu_commander` exposes:
- WebSocket: `mcu.flash` with `action: "cache_list"`, `"cache_flash"`, `"cache_delete"`, `"cache_pin"`.
- C `PEX_EXPORT`: `int mcu_cmd_flash_cached(const char *cache_name, const char *backend)` in `pex/modules/mcu_commander/include/mcu_commander.h`.

## RP2350 Flash XIP Coexistence & Cache Coherence

External QSPI PSRAM shares the QMI bus and the 16 KiB XIP cache with the primary QSPI flash (`CS0`):

1. **Boot-time probe only pauses XIP once**: `psram_hw_probe_qmi()` runs strictly from SRAM (`__no_inline_not_in_flash_func`) with IRQs masked while `QMI_DIRECT_CSR_EN=1` sends `0xF5`/`0x66`/`0x99`/`0x9F`/`0x35` on `CS1`. Once `psram_init()` returns, QMI returns to normal memory-mapped XIP mode and never enters direct mode again for PSRAM traffic.
2. **Normal runtime reads/writes do NOT disrupt Flash XIP**: The RP2350 QMI hardware arbiter seamlessly multiplexes `CS0` (Flash at `0x10000000`) and `CS1` (PSRAM at `0x11000000`) on a per-transaction basis, respecting PSRAM's `tCEM <= 8 us` max-select and 1024-byte pagebreak limits. Flash XIP continues transparently; heavy PSRAM traffic only shares QSPI bandwidth and competes for the shared 16 KiB XIP cache.
3. **Flash erase/program coherence (`LittleFS`, `pex.install`, `OTA`)**:
   - The RP2350 XIP cache operates in **write-back** mode for writable `M1` (`0x11000000`).
   - `pico-sdk`'s `flash_range_erase()` and `flash_range_program()` automatically call `xip_cache_clean_all()` inside `flash_save_hardware_state()` before exiting XIP and flushing the cache, so dirty PSRAM cache lines are committed to the PSRAM die before any flash sector erase/program.
   - `psram_init()` registers SRAM-resident `psram_qmi_cs1_restore()` via `flash_set_qmi_cs1_setup_function()` so every flash operation restores QPI M1 read/write framing (`0xEB`/`0x38`), timing, and `XIP_CTRL_WRITABLE_M1` unconditionally.
   - `psram_cache_commit()` calls `xip_cache_clean_range()` on the newly committed payload so it is flushed immediately without triggering RP2350-E11 full-cache invalidation of hot Flash XIP code lines.

