# PEX Module Developer & API Guide

A **PEX** module is freestanding C compiled into a portable, relocatable binary
(`.m33.pex` for RP2350, `.m0p.pex` for RP2040, `.c5.pex` for ESP32-C5, `.c6.pex`
for ESP32-C6). Modules never include MCU SDK headers or touch hardware registers
directly — all interaction with the board goes through the versioned host API in
`#include "pex.h"` (generated from `pex/host_api.json`, currently **API v1.0**
across **19 groups / 300 symbols**).

---

## 1. Quick Start & Minimal Module

```c
#include "pex.h"

PEX_META_STR("description", "Minimal counter app");

static int s_count;

static int op_ping(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    s_count++;
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "count", s_count);
    pex_jw_int(&w, "uptime_ms", (int64_t)pex_ms());
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)arg;
    switch (reason) {
    case PEX_INIT:
        pex_log(PEX_LOG_INFO, "loaded on %s", host->host_name);
        return PEX_OK;
    case PEX_APP_RUN:
        pex_bus_op("demo.ping", op_ping, NULL);
        pex_bus_emit("demo.started", "{\"ok\":true}");
        return PEX_OK;
    case PEX_APP_STOP:
    case PEX_DEINIT:
        pex_bus_op_remove("demo.ping");
        return PEX_OK;
    default:
        return PEX_OK;
    }
}
```

### CMake Build Integration

```cmake
pex_add_module(my_mod
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/my_mod.c
    TARGETS m33 c5 c6
    MODEL reloc          # reloc (RAM) or pic (XIP on RP2350)
    KIND app             # app | lua | lib
    VERSION 1.0.0
    OUTPUT_DIR ${CMAKE_BINARY_DIR}/pex)
```

### Deploying & Running (Over Wi-Fi or BLE)

```sh
# Preferred on RP2350/RP2040 over HTTP: stream straight into the PEX flash partition
# (no LittleFS or SD copy required):
curl --data-binary @build/pex/my_mod.m33.pex http://<IP>/api/pex/install

# Or cache on MicroSD (preferred over LittleFS when a card is present) and install:
curl -X PUT --data-binary @build/pex/my_mod.m33.pex http://<IP>/api/sd/files/pex/my_mod.m33.pex
python3 tools/wsapi.py --host <IP> pex.install '{"path":"sd:/pex/my_mod.m33.pex"}'

# Or upload to LittleFS over BLE (skips if SHA-256 unchanged; useful on boards without SD):
python3 tools/ota_delta.py fs --ble <MAC> put build/pex/my_mod.c6.pex pex/my_mod.c6.pex

# Load (uses installed XIP copy first, else lfs:/pex/<name>.<arch>.pex), start, call, stop:
python3 tools/wsapi.py --host <IP> pex.load   '{"name":"my_mod"}'
python3 tools/wsapi.py --host <IP> pex.run    '{"name":"my_mod"}'
python3 tools/wsapi.py --host <IP> demo.ping
python3 tools/wsapi.py --host <IP> pex.stop   '{"name":"my_mod"}'
python3 tools/wsapi.py --host <IP> pex.unload '{"name":"my_mod"}'
```

Or manage everything visually in the **Web Bluetooth PC Console** (`tools/ble_gui/index.html`).

### Storage, Dedicated PEX Partition & Execution Modes

#### Dedicated Executable PEX Flash Partition

PEX modules are installed into a **dedicated raw flash partition** separate from
LittleFS (see [flash-layout.md](flash-layout.md)):

- **RP2350 Pico 2 W (4 MB):** `0x37C000`, **512 KiB** (mapped for cached XIP via
  QMI `ATRANS1` at `0x10400000`).
- **RP2350B Fruit Jam (16 MB):** `0xEFC000`, **1024 KiB**.
- **RP2040 Pico W (2 MB) / Feather USBH (8 MB):** **256–752 KiB** (executed at
  `XIP_BASE + FS_PEX_OFF`).
- **ESP32-C5 (4 MiB):** `0x380000`, **512 KiB** (stores `.c5.pex` binaries raw
  outside LittleFS; loaded into contiguous RAM at runtime).

Keeping modules outside LittleFS leaves LittleFS free for `cfg/`, Lua scripts,
and web assets, and on RP2350/RP2040 lets `.text` and `.rodata` execute directly
in place (**XIP**) without consuming SRAM or PSRAM from the PEX pool (only RW
`.data`/`.bss` and runtime allocations use the pool).

#### Caching `.pex` Files: MicroSD (Preferred) vs LittleFS vs Direct Stream

| Staging method | Path / Endpoint | Notes |
|---|---|---|
| **Direct HTTP stream** | `POST /api/pex/install` | Streams raw `.pex` bytes directly into the PEX partition without writing to LittleFS or SD. |
| **MicroSD cache *(preferred)*** | `sd:/pex/` (`sd/pex/` in UI) | Preferred file cache whenever an SD card is available — avoids consuming limited LittleFS blocks and reduces internal flash wear. `pex.install {"path":"sd:/pex/..."}` streams chunks directly from SD to flash (async: replies `{"pending":true,"event":"pex.sd_done"}` and emits `pex.sd_done`) without buffering the whole file in RAM. |
| **LittleFS cache** | `lfs:/pex/` (`pex/`) | Fallback when no SD card is attached. `pex.install {"name":"my_mod"}` installs `lfs:/pex/my_mod.<arch>.pex` synchronously. |

Once a module is installed in the PEX partition, the cached `.pex` file on SD or
LittleFS is not needed to run it.

#### When Modules Execute XIP vs Load into RAM/PSRAM

- **XIP from the PEX partition (default when installed on RP2350/RP2040):**
  `pex.load {"name":"my_mod"}` (and autostart) looks up `xip:<name>` first.
  Model B (`pic`) runs directly from any partition sector; Model A (`reloc`) has
  its RO words pre-relocated at install time to its flash address and a reserved
  RW slot at the top of the PEX pool.
- **Loaded into RAM/PSRAM (the PEX pool — static SRAM, C heap, or PSRAM XIP when
  `CONFIG_PSRAM` is enabled):**
  - Loading directly by path (`pex.load {"path":"sd:/pex/..."}` or
    `{"path":"lfs:/pex/..."}`) or passing `"ram":true` (note: loading from `sd:/`
    buffers the entire file in the PEX pool asynchronously before linking).
  - Loading by name when the module is not installed in the PEX partition (falls
    back to `lfs:/pex/<name>.<arch>.pex`).
  - Modules marked `PEX_F_RAM_ONLY` (not installable) or Espressif RISC-V
    targets (`c5`/`c6`, which always copy code + RW into a contiguous RAM span).
  - Installed Model A (`reloc`) fallback cases: loading a second concurrent
    instance while the XIP copy is in use, before its fixed RW slot is reserved
    (until next boot), or if firmware/pool addresses shifted with no free room to
    re-relocate in flash.

#### Updating the PEX Partition & Execution Pauses

- **Flash write pauses:** Installing, replacing, uninstalling, or compacting
  (`pex.compact`) erases 4 KiB flash sectors and programs 256-byte pages inside
  `flash_safe_execute()`. Because QSPI flash programming temporarily takes XIP
  (both flash CS0 and PSRAM CS1) offline, Core 1 is parked and Core 0 interrupts
  are disabled during each erase/program op — causing brief execution pauses
  across both cores (a full compaction can take several seconds; the watchdog is
  fed per operation). Re-installing the exact same build (`build_id` + CRC-32)
  skips flash writes.
- **Stop & unload before replacing or uninstalling:** If an installed module is
  currently loaded from its XIP copy, `pex.install` (replace) and
  `pex.uninstall` return `PEX_EBUSY`. Call `pex.stop` and `pex.unload` first.
- **Copy-then-commit & compaction:** Replacements write the new binary into free
  sectors and verify it in place before atomically flipping the dual-sector
  partition index (so the old copy stays intact if space runs out or power is
  lost). Uninstalling updates only the index sector. `pex.compact` slides
  non-running installed modules down to coalesce free space (journaled against
  power loss), while **currently loaded XIP modules remain pinned in place**.

---

## 2. Lifecycle, Exports, Weak Imports & Error Codes

### Entry Reasons (`pex_main`)
| Constant | Value | When Called |
|---|---|---|
| `PEX_INIT` | `1` | Once per load after linking. Return `PEX_OK` or negative `PEX_E*` to abort load. |
| `PEX_LUA_OPEN` | `2` | `arg = lua_State *` — push Lua module table, return `1`. |
| `PEX_APP_RUN` | `3` | `arg = const char *cfg_json` (may be `NULL`). Start timers/listeners/ops and **return quickly** (cooperative main loop). |
| `PEX_APP_STOP` | `5` | Host requested graceful stop — remove ops/listeners/timers. |
| `PEX_DEINIT` | `4` | Before unload — free resources, cancel pending work. |

### Module Macros (`pex.h`)
- `PEX_EXPORT(fn)` — export a C symbol callable via `pex.call` or sibling `pex_sym()` / `pex_call()`.
- `PEX_WEAK_IMPORT(sym)` + `pex_avail(sym)` — allow loading on hosts that omit an optional group (e.g., `pio`, `psram`, `lua`, `classic`); always guard calls with `if (pex_avail(sym))`.
- `PEX_META_STR("key", "value")` — embed metadata (`description`, `author`, `url`, `license`, `lua_name`).
- `PEX_PTR_TABLE` — prefix non-const static tables of function/string pointers so ROPI/PIC builds place them in RW.

### Standard Error Codes (`PEX_E*`)
| Code | Val | Meaning | Code | Val | Meaning |
|---|---:|---|---|---:|---|
| `PEX_OK` | `0` | Success | `PEX_EIO` | `-12` | Flash / bus / transport I/O error |
| `PEX_EINVAL` | `-1` | Invalid argument | `PEX_EORDER` | `-13` | Scratch arena ended out of LIFO order |
| `PEX_ENOMEM` | `-2` | Out of memory / table full | `PEX_ERELOC` | `-14` | Unsupported relocation |
| `PEX_EFORMAT` | `-3` | Bad PEX binary format | `PEX_EINIT` | `-15` | `PEX_INIT` returned failure |
| `PEX_EVERSION` | `-4` | Unsupported format version | `PEX_ENOTSUP` | `-16` | Feature/group not enabled on host |
| `PEX_ETARGET` | `-5` | Wrong MCU architecture | `PEX_EEXIST` | `-17` | Already registered / exists |
| `PEX_EAPI` | `-6` | Missing strong import / API mismatch | `PEX_ESTATE` | `-18` | Wrong state (e.g. radio/periph disabled) |
| `PEX_ECRC` | `-7` | CRC / SHA-256 mismatch | `PEX_EFAULT` | `-19` | Module faulted previously |
| `PEX_ESIG` | `-8` | Invalid ECDSA P-256 signature | `PEX_EAGAIN` | `-20` | Would block / retry later |
| `PEX_EUNSIGNED` | `-9` | Policy requires signature | `PEX_EPENDING` | `-21` | Async operation queued (callback later) |
| `PEX_EBUSY` | `-10` | Busy / in use | `PEX_ENOSPC` | `-22` | No flash/partition space |
| `PEX_ENOENT` | `-11` | Not found | | | |

---

## 3. Worked Patterns

### A. Composable BLE Peripheral Service with Active-Bond & On-Demand Read

```c
static int s_chr_pub = -1, s_chr_sec = -1;

static int on_dyn_read(void *arg, const uint8_t addr[6], int chr,
                       uint16_t off, uint8_t *out, uint16_t max_len) {
    (void)arg; (void)addr; (void)chr;
    if (off != 0) return 0;
    return pex_snprintf((char *)out, max_len, "up=%lu", (unsigned long)pex_ms());
}

static void register_ble(void) {
    if (pex_gatt_begin() != PEX_OK) {
        char msg[96];
        int why = pex_gatt_last_error(msg, sizeof msg);
        pex_log(PEX_LOG_WARN, "GATT rejected (%d): %s", why, msg);
        return;
    }
    pex_gatt_service("a1b2c3d4-0001-4000-8000-00805f9b34fb");
    /* Public on-demand read + notify characteristic */
    s_chr_pub = pex_gatt_characteristic("a1b2c3d4-0002-4000-8000-00805f9b34fb",
                                        0x02 | 0x10); /* READ | NOTIFY */
    /* Characteristic requiring an ACTIVE bonded + encrypted connection */
    s_chr_sec = pex_gatt_characteristic("a1b2c3d4-0003-4000-8000-00805f9b34fb",
                                        0x02 | 0x08 | PEX_GATT_READ_BOND | PEX_GATT_WRITE_BOND);
    if (pex_gatt_commit() == PEX_OK) {
        pex_gatt_on_read(s_chr_pub, on_dyn_read, NULL);
        pex_gatt_update(s_chr_sec, "secret", 6);
        pex_gatt_advertise_service("a1b2c3d4-0001-4000-8000-00805f9b34fb", 1);
    }
}
```

Listen for `PEX_BT_PERIPH_STATE` (`e->status & PEX_BT_PERIPH_ENABLED`) via
`pex_bt_listen(NULL, on_bt, NULL)` to react cleanly whenever BLE peripheral mode
switches ON or OFF at runtime (e.g. `recent_boot`, `wifi`, `wireguard`, or user toggle).

### B. Checking Group Support Across Targets

| Group | RP2350 | RP2040 | ESP32-C5 / C6 | Notes |
|---|---|---|---|---|
| `core`, `log`, `mem`, `sched`, `pex`, `sys`, `json`, `bus`, `fs`, `bt`, `ui`, `gpio`, `psram` | Yes | Yes* | Yes | *RP2040/C6 report `psram.present=false` if no PSRAM chip |
| `pio` | Yes | Yes | No | Use `PEX_WEAK_IMPORT` or `pex_gpio_*` fallback on ESP32 |
| `classic` | Pico W/2W Classic | Classic build | No | BLE-only on ESP32-C5/C6 |
| `lua` | Lua builds | Lua builds | No | Import weak unless Lua-only |
| `net` | Yes | Yes | Partial | HTTP(S) client |

---

## 4. Complete Host API Reference (All 19 Groups)

### Group 1: `core` (v1.1)

version and capability queries, time, libc string/memory helpers the compilers call implicitly

<details>
<summary>Types &amp; Constants</summary>

```c
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
```

</details>

| Function | Notes |
|---|---|
| `uint32_t pex_api_version(void)` | api_major << 16 \| api_minor of the host |
| `uint32_t pex_has(uint32_t group)` | group major << 16 \| minor if the host provides it, else 0 |
| `uint32_t pex_target(void)` | the host's target id (spec section 5) |
| `uint32_t pex_ms(void)` | milliseconds since boot (wraps) |
| `uint64_t pex_us(void)` | microseconds since boot |
| `int pex_snprintf(char *dst, size_t cap, const char *fmt, ...)` |  |
| `int pex_vsnprintf(char *dst, size_t cap, const char *fmt, va_list ap)` |  |
| `void pex_assert_fail(const char *expr, const char *file, int line)` | logs and returns: asserts never stop the host |
| `void *memcpy(void *dst, const void *src, size_t n)` |  |
| `void *memmove(void *dst, const void *src, size_t n)` |  |
| `void *memset(void *dst, int c, size_t n)` |  |
| `int memcmp(const void *a, const void *b, size_t n)` |  |
| `size_t strlen(const char *s)` |  |
| `int strcmp(const char *a, const char *b)` |  |
| `int strncmp(const char *a, const char *b, size_t n)` |  |
| `char *strchr(const char *s, int c)` |  |
| `void __aeabi_memcpy(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memcpy4(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memcpy8(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memmove(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memmove4(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memmove8(void *dst, const void *src, size_t n)` |  |
| `void __aeabi_memset(void *dst, size_t n, int c)` |  |
| `void __aeabi_memset4(void *dst, size_t n, int c)` |  |
| `void __aeabi_memset8(void *dst, size_t n, int c)` |  |
| `void __aeabi_memclr(void *dst, size_t n)` |  |
| `void __aeabi_memclr4(void *dst, size_t n)` |  |
| `void __aeabi_memclr8(void *dst, size_t n)` |  |
| `double __adddf3(double a, double b)` | Soft-float double and 64-bit integer helpers (core 1.1). A RISC-V module imports these instead of linking libgcc, whose members are medlow (HI20/LO12) and jump-table code that a c5/c6 reloc module cannot carry. *(v1.1+)* |
| `double __subdf3(double a, double b)` |  *(v1.1+)* |
| `double __muldf3(double a, double b)` |  *(v1.1+)* |
| `double __divdf3(double a, double b)` |  *(v1.1+)* |
| `int __eqdf2(double a, double b)` |  *(v1.1+)* |
| `int __nedf2(double a, double b)` |  *(v1.1+)* |
| `int __ltdf2(double a, double b)` |  *(v1.1+)* |
| `int __ledf2(double a, double b)` |  *(v1.1+)* |
| `int __gtdf2(double a, double b)` |  *(v1.1+)* |
| `int __gedf2(double a, double b)` |  *(v1.1+)* |
| `int __unorddf2(double a, double b)` |  *(v1.1+)* |
| `int32_t __fixdfsi(double a)` |  *(v1.1+)* |
| `uint32_t __fixunsdfsi(double a)` |  *(v1.1+)* |
| `int64_t __fixdfdi(double a)` |  *(v1.1+)* |
| `uint64_t __fixunsdfdi(double a)` |  *(v1.1+)* |
| `double __floatsidf(int32_t a)` |  *(v1.1+)* |
| `double __floatunsidf(uint32_t a)` |  *(v1.1+)* |
| `double __floatdidf(int64_t a)` |  *(v1.1+)* |
| `double __floatundidf(uint64_t a)` |  *(v1.1+)* |
| `double __extendsfdf2(float a)` |  *(v1.1+)* |
| `float __truncdfsf2(double a)` |  *(v1.1+)* |
| `int64_t __divdi3(int64_t a, int64_t b)` |  *(v1.1+)* |
| `int64_t __moddi3(int64_t a, int64_t b)` |  *(v1.1+)* |
| `uint64_t __udivdi3(uint64_t a, uint64_t b)` |  *(v1.1+)* |
| `uint64_t __umoddi3(uint64_t a, uint64_t b)` |  *(v1.1+)* |
| `int __clzsi2(uint32_t a)` |  *(v1.1+)* |

### Group 2: `log` (v1.0)

the host's log (UART/RTT/console), prefixed with the module's name

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_LOG_ERR 0
#define PEX_LOG_WARN 1
#define PEX_LOG_INFO 2
#define PEX_LOG_DEBUG 3
```

</details>

| Function | Notes |
|---|---|
| `void pex_log(int level, const char *fmt, ...)` |  |
| `void pex_logv(int level, const char *fmt, va_list ap)` |  |
| `void pex_log_hex(int level, const char *what, const void *data, size_t len)` |  |

### Group 3: `mem` (v1.1)

lifetime-separated memory (spec 7.2): long-term from the top of the PEX pool, LIFO scratch arenas from the bottom, fixed-size pools; all of a module's long-term blocks are freed at unload

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct pex_arena pex_arena_t;
typedef struct pex_pool pex_pool_t;
#define PEX_MEM_DMA 1u
typedef struct {
    uint32_t long_bytes;     /* long-term bytes held (incl. pools, malloc) */
    uint32_t long_blocks;
    uint32_t scratch_bytes;  /* scratch bytes reserved right now */
    uint32_t scratch_peak;   /* high-water mark of scratch_bytes */
    uint32_t pool_free;      /* whole PEX pool: bytes free */
    uint32_t pool_largest;   /* whole pool: largest free run between the two sides */
    uint32_t pool_size;
} pex_mem_stats_t;
```

</details>

| Function | Notes |
|---|---|
| `void *pex_alloc_long(size_t size)` |  |
| `void *pex_alloc_ex(size_t size, uint32_t flags)` | Long-term, never scratch. flags 0 is 8-byte aligned. PEX_MEM_DMA alone is 32-byte aligned. Since mem 1.1, OR PEX_MEM_DMA with one power of two from 8 to 32768 to ask for that alignment: a 16 KB ring is pex_alloc_ex(16384, PEX_MEM_DMA \| 16384). The pool may insert up to one alignment of padding in front of the block. Any other bit, or an alignment outside that range, returns NULL. Unload frees the block after DMA has been aborted. pex_pio_dma_rx accepts the pointer |
| `void pex_free(void *p)` |  |
| `void *pex_malloc(size_t size)` |  |
| `void *pex_calloc(size_t n, size_t size)` |  |
| `void *pex_realloc(void *p, size_t size)` |  |
| `pex_arena_t *pex_scratch_begin(size_t cap)` | reserve cap bytes from the scratch side; NULL if they do not fit |
| `void *pex_scratch_alloc(pex_arena_t *a, size_t size)` | bump allocation, 8-aligned; NULL when the arena is full |
| `int pex_scratch_end(pex_arena_t *a)` | frees the whole arena; arenas end in reverse order (PEX_EORDER otherwise) |
| `size_t pex_scratch_avail(void)` |  |
| `pex_pool_t *pex_pool_new(size_t obj_size, uint32_t count)` |  |
| `void *pex_pool_get(pex_pool_t *p)` |  |
| `void pex_pool_put(pex_pool_t *p, void *obj)` |  |
| `void pex_pool_delete(pex_pool_t *p)` |  |
| `int pex_mem_stats(pex_mem_stats_t *out)` | the calling module's accounting plus the pool's |

### Group 4: `sched` (v1.0)

cooperative tasks on the host's main loop: no RTOS; callbacks must return quickly

<details>
<summary>Types &amp; Constants</summary>

```c
/* Return PEX_TASK_AGAIN to stay scheduled, PEX_TASK_DONE to end the task. */
typedef int (*pex_task_fn)(void *arg);
#define PEX_TASK_AGAIN 0
#define PEX_TASK_DONE 1
```

</details>

| Function | Notes |
|---|---|
| `int pex_sched_every(uint32_t period_ms, pex_task_fn fn, void *arg)` | task id > 0, or a negative PEX_E* code |
| `int pex_sched_after(uint32_t delay_ms, pex_task_fn fn, void *arg)` | one shot |
| `int pex_sched_post(pex_task_fn fn, void *arg)` | run on the next main-loop pass |
| `int pex_sched_cancel(int id)` |  |
| `uint32_t pex_sched_count(void)` | tasks the calling module has scheduled |

### Group 5: `pex` (v1.1)

the module's own handle, references (spec 8) and app control; 1.1: calling another loaded module (a driver module such as driver.m33.pex) by name, through the trampoline

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct pex_mod pex_mod_t;
```

</details>

| Function | Notes |
|---|---|
| `pex_mod_t *pex_self(void)` |  |
| `void pex_ref(pex_mod_t *m)` | a live reference blocks unload |
| `void pex_unref(pex_mod_t *m)` |  |
| `const char *pex_name(pex_mod_t *m)` |  |
| `void pex_app_exit(int code)` | an app ends: its tasks are cancelled after the current callback returns; UNLOAD_ON_EXIT apps are then unloaded |
| `pex_mod_t *pex_find(const char *name)` | a loaded module by instance name, or NULL (pex_ref it while using it) *(v1.1+)* |
| `uint32_t pex_sym(pex_mod_t *m, const char *name)` | the address of one of m's EXPORTS (Thumb bit set), or 0 *(v1.1+)* |
| `uint64_t pex_call(pex_mod_t *m, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)` | call fn of module m through the trampoline (r9 = m's RW base, active count, executing-module stack); up to four word arguments, r0:r1 back; PEX_EFAULT if m faulted *(v1.1+)* |

### Group 6: `board` (v1.0)

board identity; optional (a host may leave it out: import it WEAK)

| Function | Notes |
|---|---|
| `const char *pex_board_name(void)` |  |
| `uint32_t pex_board_cpu_hz(void)` |  |
| `int pex_board_uid(uint8_t *out, size_t cap)` | bytes written |

### Group 7: `sys` (v1.1)

system facts: wall clock, host name, firmware version, memory, credential files

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct {
    uint32_t c_heap_free;     /* C heap (malloc) headroom, bytes */
    uint32_t lua_used, lua_size; /* the Lua arena, 0 without Lua */
    uint32_t pex_free, pex_size; /* the PEX pool */
    uint32_t stack_max;       /* deepest main stack seen */
} pex_sys_mem_t;
```

</details>

| Function | Notes |
|---|---|
| `int64_t pex_sys_time(void)` | Unix seconds, 0 until the clock is set (SNTP) |
| `const char *pex_sys_hostname(void)` |  |
| `const char *pex_sys_version(void)` | firmware version, e.g. "1.201" |
| `int pex_sys_mem(pex_sys_mem_t *out)` |  |
| `int pex_sys_secret(const char *name, const char *key, char *out, size_t cap)` | one top-level string from cfg/<name>.json (no slash or dot in name); length, or a negative PEX_E*. The HTTP filesystem does not serve cfg/. Same rule as Lua sys.secret *(v1.1+)* |

### Group 8: `json` (v1.0)

small JSON helpers so modules need no parser of their own: path lookups ("a.b.0.c") on a JSON text, and a streaming writer into a caller buffer. Portable: part of the runtime, any host can register it.

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct {
    char *buf;
    size_t cap, len;
    uint32_t depth, first, arr; /* per depth: first element pending, is an array */
    int err;                 /* PEX_ENOMEM once it overflowed */
} pex_jw_t;
```

</details>

| Function | Notes |
|---|---|
| `const char *pex_json_find(const char *json, const char *path, size_t *len)` | the raw value at path (object, array, string with quotes, number, literal), or NULL |
| `int pex_json_str(const char *json, const char *path, char *out, size_t cap)` | 1 = a string (unescaped into out), 0 = absent or not a string |
| `int pex_json_int(const char *json, const char *path, int64_t *out)` |  |
| `int pex_json_num(const char *json, const char *path, double *out)` |  |
| `int pex_json_bool(const char *json, const char *path, int *out)` |  |
| `int pex_json_len(const char *json, const char *path)` | elements of the array/object at path, -1 if none |
| `void pex_jw_init(pex_jw_t *w, char *buf, size_t cap)` |  |
| `void pex_jw_obj(pex_jw_t *w, const char *key)` | open an object (key NULL inside an array or at the top) |
| `void pex_jw_arr(pex_jw_t *w, const char *key)` |  |
| `void pex_jw_end(pex_jw_t *w)` |  |
| `void pex_jw_str(pex_jw_t *w, const char *key, const char *v)` |  |
| `void pex_jw_strn(pex_jw_t *w, const char *key, const char *v, size_t n)` |  |
| `void pex_jw_int(pex_jw_t *w, const char *key, int64_t v)` |  |
| `void pex_jw_num(pex_jw_t *w, const char *key, double v)` |  |
| `void pex_jw_bool(pex_jw_t *w, const char *key, int v)` |  |
| `void pex_jw_null(pex_jw_t *w, const char *key)` |  |
| `void pex_jw_raw(pex_jw_t *w, const char *key, const char *json)` | a value that is JSON already |
| `void pex_jw_hex(pex_jw_t *w, const char *key, const void *data, size_t n)` | bytes as a hex string |
| `int pex_jw_finish(pex_jw_t *w)` | length, or PEX_ENOMEM if it did not fit |

### Group 9: `bus` (v1.3)

Serve the web UI directly: register ops (request JSON in, reply JSON out, synchronous) and emit events; a module's ops go away at unload. 1.1: call sibling bus ops and launch/stop/inspect installed PEX modules. 1.2: raw binary HTTP streaming endpoints (`POST /api/pex/stream/<name>`) with TCP backpressure. 1.3: Pipe Protocol v2 service discovery (`pex_bus_declare_events`), producer short-circuiting (`pex_bus_has_subs`), and Class 2 originating-pipe async replies (`pex_bus_caller`, `pex_bus_caller_id`, `pex_bus_emit_to`). See **[docs/PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)** for full subscription firewall usage and worked C examples.

<details>
<summary>Types &amp; Constants</summary>

```c
/* Write the reply (a JSON value) into reply[0..cap) and return its length;
   or return a negative PEX_E* with an error message in reply. */
typedef int (*pex_op_fn)(void *arg, const char *params_json, char *reply, size_t cap);
/* Binary HTTP streaming handler for POST /api/pex/stream/<name>[?<query>].
   begin(): returns 0 or negative PEX_E*.
   data():  returns bytes accepted (0..len; 0 pauses TCP via backpressure) or negative PEX_E*.
   poll():  called every main-loop tick; returns PEX_EPENDING while draining, >= 0 JSON reply len on done, or negative PEX_E*.
   abort(): called if TCP disconnects or module unloads mid-stream. */
typedef struct {
    int  (*begin)(void *arg, const char *query, uint32_t content_len);
    int  (*data)(void *arg, const uint8_t *buf, uint32_t len);
    int  (*poll)(void *arg, int eof, char *reply, size_t cap);
    void (*abort)(void *arg);
} pex_stream_ops_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_bus_op(const char *name, pex_op_fn fn, void *arg)` | register op "ns.name"; built-in and Lua op names are refused |
| `int pex_bus_op_remove(const char *name)` |  |
| `int pex_bus_emit(const char *topic, const char *json)` | emit Class 3 event `{"evt":topic,"data":json}` to pipes subscribed to this module & topic (see [PIPE_PROTOCOL.md](PIPE_PROTOCOL.md)) |
| `int pex_bus_call(const char *op, const char *params_json, char *reply, size_t cap)` | invoke a sibling module's registered bus op synchronously; returns reply length >= 0 or negative PEX_E* *(v1.1+)* |
| `int pex_bus_mod_launch(const char *name, const char *cfg_json)` | load (if needed) and start an installed PEX module by name; PEX_OK if started or already running *(v1.1+)* |
| `int pex_bus_mod_stop(const char *name, int unload)` | stop (and optionally unload) a sibling PEX module by name; refuses self *(v1.1+)* |
| `int pex_bus_mod_state(const char *name, char *state_out, size_t cap)` | write module state ("running", "loaded", "stopped", "exited", "faulted", "installed") into state_out, or PEX_ENOENT *(v1.1+)* |
| `int pex_bus_mod_installed(char *json_out, size_t cap)` | write installed XIP PEX partition JSON into json_out; returns length or negative PEX_E* *(v1.1+)* |
| `int pex_bus_stream_reg(const char *name, const pex_stream_ops_t *ops, void *arg)` | register raw binary HTTP stream handler at POST /api/pex/stream/<name> *(v1.2+)* |
| `int pex_bus_stream_unreg(const char *name)` | unregister binary HTTP stream handler *(v1.2+)* |
| `int pex_bus_declare_events(const pex_ev_desc_t *evs, uint32_t count)` | register this module's event topics & rate classes (`PEX_EV_STATE`/`MED`/`HIGH`/`BURST`) in `sys.services` *(v1.3+)* |
| `uint64_t pex_bus_caller(void)` | capture opaque handle of the pipe invoking the current RPC (`0` outside RPC dispatch) *(v1.3+)* |
| `int32_t pex_bus_caller_id(void)` | capture numeric `"id"` of the RPC currently executing *(v1.3+)* |
| `int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *topic, const char *json)` | emit Class 2 async completion `{"evt":topic,"rid":rid,"data":json}` strictly to `caller` (dropped if closed/recycled) *(v1.3+)* |
| `int pex_bus_has_subs(const char *topic)` | return `1` if any active pipe allows `(self, topic)` (`NULL` = any event of self), `0` otherwise — skip JSON serialization when `0` *(v1.3+)* |

### Group 10: `fs` (v1.0)

files on lfs:/ (LittleFS) and sd:/ (the SD card) with the Lua file module's semantics. LittleFS calls complete synchronously; the card is asynchronous: pass a callback (it runs from the main loop later). With cb == NULL a call is synchronous and sd:/ answers PEX_EAGAIN.

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_FS_READ 0
#define PEX_FS_WRITE 1   /* create/truncate, parents created */
#define PEX_FS_APPEND 2
typedef void (*pex_fs_cb)(void *arg, int rc);  /* rc: result (>= 0) or PEX_E* */
typedef struct { char name[65]; uint8_t is_dir; uint32_t size; } pex_fs_entry_t;
typedef void (*pex_fs_list_cb)(void *arg, const pex_fs_entry_t *e);  /* e == NULL: the end */
typedef struct { int lfs_ok; uint32_t lfs_free, lfs_total; char sd_state[12]; uint64_t sd_free, sd_total; } pex_fs_media_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg)` | a file handle (>= 0) |
| `int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg)` | bytes read (0 = end) |
| `int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg)` | bytes written; buf is copied before the call returns |
| `int pex_fs_seek(int fd, uint32_t pos, pex_fs_cb cb, void *arg)` |  |
| `int32_t pex_fs_size(int fd)` |  |
| `int pex_fs_close(int fd)` |  |
| `int pex_fs_stat(const char *path, pex_fs_entry_t *out, pex_fs_cb cb, void *arg)` |  |
| `int pex_fs_list(const char *dir, pex_fs_list_cb each, void *arg)` | entries, then each(arg, NULL); sync on lfs:/, from the main loop on sd:/ |
| `int pex_fs_mkdir(const char *path, pex_fs_cb cb, void *arg)` |  |
| `int pex_fs_remove(const char *path, pex_fs_cb cb, void *arg)` |  |
| `int pex_fs_rename(const char *from, const char *to, pex_fs_cb cb, void *arg)` |  |
| `int pex_fs_media(pex_fs_media_t *out)` |  |

### Group 11: `net` (v1.0)

the firmware's HTTP(S) client: start, status, cancel; the body into a module buffer or straight into a file (lfs:/)

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct {
    const char *method;      /* NULL = GET */
    const char *url;
    const char *headers;     /* "Name: value\r\n" lines, or NULL */
    const void *body; size_t body_len;
    uint32_t timeout_ms;     /* 0 = 30 s */
    uint8_t follow;          /* redirects to follow */
    uint8_t insecure;        /* skip certificate checks */
    void *buf; size_t buf_cap; /* the body goes here (truncated past cap) ... */
    const char *to_file;     /* ... or into this file: lfs:/... or (fw 1.317+) sd:/... */
} pex_http_req_t;
typedef struct { int status; int err; uint32_t bytes; int64_t total; uint8_t done, truncated; char msg[48]; } pex_http_res_t;
typedef void (*pex_http_cb)(void *arg, const pex_http_res_t *res);
```

</details>

| Function | Notes |
|---|---|
| `int pex_http_start(const pex_http_req_t *req, pex_http_cb done, void *arg)` | request id (> 0); done runs once from the main loop. A User-Agent line in headers replaces the firmware's own (fw 1.231+). to_file sd:/path (fw 1.317+) streams to the card as path.part, renamed over path only when the whole 2xx body is written; an older firmware refuses it at once with PEX_EINVAL |
| `int pex_http_status(int id, pex_http_res_t *out)` |  |
| `int pex_http_cancel(int id)` |  |

### Group 12: `bt` (v1.5)

Bluetooth LE central and composable peripheral: scan, connect, discovered GATT, read/write/subscribe, plus multi-owner local GATT services, live updates/notify/indicate, on-demand read callbacks, service-UUID broadcasts, and arbitrary non-connectable beacons. Events arrive via a listener from the main loop.

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct {
    uint8_t addr[6]; uint8_t addr_type; int8_t rssi;
    char name[31]; uint8_t connectable, connected, n_uuid16;
    uint16_t uuid16[4];
    uint8_t mfg_len; uint8_t mfg[31];
    uint32_t age_ms;
} pex_bt_dev_t;
#define PEX_BT_SCAN_NONE    0   /* pex_bt_scan_state: no request */
#define PEX_BT_SCAN_ON      1   /* scanning now */
#define PEX_BT_SCAN_WAITING 2   /* low priority, between bursts */
#define PEX_BT_SCAN_QUIET   3   /* held off by another module's quiet slot */
#define PEX_BT_SCAN_BLOCKED 4   /* wanted; a connect, discovery, or WiFi holds the radio */
#define PEX_BT_NOTIFY 1
#define PEX_BT_INDICATE 2
#define PEX_BT_READ 3
#define PEX_BT_WRITE 4      /* a write completed: status = att_error | reason << 8 (0 = ok) */
#define PEX_BT_LINK_UP 16
#define PEX_BT_LINK_DOWN 17
#define PEX_BT_READY 18     /* GATT discovered: pex_bt_find works */
#define PEX_BT_FAILED 19    /* connect or discovery failed */
#define PEX_BT_JUST_WORKS 20
#define PEX_BT_PASSKEY 21       /* stack wants a passkey typed in */
#define PEX_BT_CONFIRM 22       /* numeric comparison; answer with pex_bt_confirm */
#define PEX_BT_BONDED 23
#define PEX_BT_PAIR_FAIL 24
#define PEX_BT_PASSKEY_DISP 25  /* stack is showing a passkey */
#define PEX_BT_LOCAL_WRITE 26   /* a peer wrote a local characteristic (ev->chr = logical chr_id) */
#define PEX_BT_LOCAL_SUB 27     /* a peer changed local CCCD: status = 0 off, 1 notify, 2 indicate */
#define PEX_BT_LOCAL_IND_DONE 28 /* local indication completed: status = 0 ok, else ATT/HCI error */
#define PEX_BT_PERIPH_STATE 29  /* BLE peripheral mode changed: status = PEX_BT_PERIPH_* bitmask, data = policy mode name */
#define PEX_BT_PERIPH_SUPPORTED (1u << 0)
#define PEX_BT_PERIPH_ENABLED   (1u << 1) /* peripheral policy currently allows advertising/registration */
#define PEX_BT_PERIPH_ADV       (1u << 2) /* controller is actively advertising */
#define PEX_BT_PERIPH_SMP       (1u << 3) /* system MCUmgr BLE SMP service is enabled */
#define PEX_GATT_REJ_NONE        0
#define PEX_GATT_REJ_UNSUPPORTED 1 /* BLE peripheral not compiled in */
#define PEX_GATT_REJ_DISABLED    2 /* BLE peripheral mode is off or gated off by policy */
#define PEX_GATT_REJ_SVC_EXISTS  3 /* service UUID already registered (by system or another module) */
#define PEX_GATT_REJ_CHR_EXISTS  4 /* characteristic UUID already registered in service */
#define PEX_GATT_REJ_BUSY        5 /* another module is staging GATT or holds custom ADV */
#define PEX_GATT_REJ_FULL        6 /* GATT service/characteristic/ATT DB table full */
#define PEX_GATT_REJ_INVALID     7 /* invalid UUID, flags, empty service, or begin not called */
#define PEX_GATT_REJ_NOT_READY   8 /* BLE host/controller not synced yet */
#define PEX_BT_ROLE_NONE 0
#define PEX_BT_ROLE_CENTRAL 1
#define PEX_BT_ROLE_PERIPHERAL 2
#define PEX_GATT_READ_ENC 0x0100
#define PEX_GATT_WRITE_ENC 0x0200
#define PEX_GATT_READ_AUTH 0x0400
#define PEX_GATT_WRITE_AUTH 0x0800
#define PEX_GATT_READ_BOND 0x1000
#define PEX_GATT_WRITE_BOND 0x2000
#define PEX_ADV_CONNECTABLE (1u << 0)
#define PEX_ADV_AUTO_RESTART (1u << 1)
#define PEX_ADV_INCLUDE_SMP (1u << 2)
typedef struct {
    uint8_t addr[6]; uint16_t offset;
    int16_t chr; uint16_t max_len;
    uint8_t *out;
} pex_gatt_read_t;
typedef int (*pex_gatt_read_fn)(void *arg, const pex_gatt_read_t *req);
typedef struct {
    uint8_t addr[6]; uint8_t kind; uint8_t pad;
    int16_t chr; int16_t status;
    uint16_t len; const uint8_t *data;
} pex_bt_event_t;
typedef void (*pex_bt_fn)(void *arg, const pex_bt_event_t *ev);
#define PEX_BT_DISCONNECTED 0
#define PEX_BT_CONNECTING 1
#define PEX_BT_CONNECTED 2
```

</details>

| Function | Notes |
|---|---|
| `int pex_bt_scan(uint32_t duration_ms, int active)` | 0 = until pex_bt_scan_stop |
| `void pex_bt_scan_stop(void)` |  |
| `int pex_bt_scanning(void)` |  |
| `int pex_bt_scan_periodic(uint32_t burst_ms, uint32_t period_ms, int active)` | low-priority scan: one burst of burst_ms (1..30 s) every period_ms (at least 10 s and burst + 5 s). Replaces this module's scan request (one per module); the same call again keeps its schedule. Held off during another module's quiet slot, and given at least 25 s of scanning when the slot ends. pex_bt_scan_stop drops it *(v1.4+)* |
| `int pex_bt_scan_state(void)` | this module's scan request: PEX_BT_SCAN_NONE, _ON (scanning now), _WAITING (low priority, between bursts), _QUIET (held off by another module's quiet slot) or _BLOCKED (wanted; a connect, GATT discovery, or WiFi holds the radio) *(v1.4+)* |
| `int pex_bt_quiet(uint32_t ms)` | ask for a quiet slot: every other module's scans are held off for ms (at most 10 minutes from the grant). Returns the slot id (> 0), PEX_EBUSY while another module holds one, or PEX_EAGAIN in the 25 s after a slot ends. The holder asking again extends its slot. The holder's own scans still run *(v1.4+)* |
| `int pex_bt_quiet_extend(int id, uint32_t ms)` | the slot now ends ms from now, never past 10 minutes from its grant. Returns the ms left, or PEX_ENOENT when the slot has ended or was revoked *(v1.4+)* |
| `int pex_bt_quiet_release(int id)` | end the slot early, when the work it was for is done. PEX_ENOENT when it already ended *(v1.4+)* |
| `int pex_bt_quiet_left(int id)` | ms left in the slot, or PEX_ENOENT once it has expired or been revoked (pex.radio_revoke, or the module unloading). Poll it during the work the slot is for *(v1.4+)* |
| `int pex_bt_devices(pex_bt_dev_t *out, uint32_t max, const char *name_prefix, const char *uuid128)` | the scan table from the front, in registry order, not by RSSI. Either filter matches; NULLs mean every LE device. Stops at max, so an unfiltered caller that passes less than the registry size never sees the rest |
| `int pex_bt_uuids128(const uint8_t *addr, char (*out)[37], int max)` |  |
| `int pex_bt_addr(const char *str, uint8_t *addr)` | parse "AA:BB:.." |
| `void pex_bt_addr_str(const uint8_t *addr, char *out)` | 18 bytes |
| `int pex_bt_connect(const uint8_t *addr)` | asynchronous: PEX_BT_LINK_UP then PEX_BT_READY (or PEX_BT_FAILED: also a connect the controller reports as failed or cancelled -- no link is made, fw 1.234+) |
| `int pex_bt_disconnect(const uint8_t *addr)` |  |
| `int pex_bt_state(const uint8_t *addr, int *ready)` |  |
| `int pex_bt_mtu(const uint8_t *addr)` |  |
| `int pex_bt_find(const uint8_t *addr, const char *svc_uuid, const char *chr_uuid, int instance)` | a characteristic id (>= 0) or PEX_ENOENT |
| `int pex_bt_props(const uint8_t *addr, int chr)` | ATT property bits |
| `int pex_bt_read(const uint8_t *addr, int chr)` | the value comes as a PEX_BT_READ event |
| `int pex_bt_write(const uint8_t *addr, int chr, const void *data, size_t len, int with_response, int want_done)` | want_done: a PEX_BT_WRITE event reports completion; len at most MTU - 3 and 252 (PEX_EINVAL beyond; 244 before fw 1.233) |
| `int pex_bt_subscribe(const uint8_t *addr, int chr, int mode)` | 0 off, 1 notify, 2 indicate |
| `int pex_bt_listen(const uint8_t *addr, pex_bt_fn fn, void *arg)` | events of one device (addr NULL: all); id |
| `int pex_bt_unlisten(int id)` |  |
| `int pex_gatt_begin(void)` | start staging this module's local GATT services (does not remove system or other modules' services). PEX_ENOTSUP when BT_PERIPHERAL is off *(v1.1+)* |
| `int pex_gatt_service(const char *uuid)` | 4 hex chars or a dashed 128-bit UUID *(v1.1+)* |
| `int pex_gatt_characteristic(const char *uuid, int properties)` | ATT property bits plus optional PEX_GATT_* security flags. Returns stable logical chr_id >= 0 on success, or negative error *(v1.1+)* |
| `int pex_gatt_commit(void)` | install this module's staged services into the composable local GATT server and notify bonded peers via Service Changed *(v1.1+)* |
| `int pex_adv_data(const uint8_t *adv, uint16_t adv_len, const uint8_t *scan_rsp, uint16_t scan_len)` | store a 0..31 byte advertising payload and an optional scan response. The next pex_adv_start uses them. Does not stop the central scanner. PEX_ENOTSUP when BT_PERIPHERAL is off *(v1.2+)* |
| `int pex_adv_start(uint16_t interval_min, uint16_t interval_max)` | connectable advertising. 0 for either bound is the default 0x00A0..0x00F0 (units of 0.625 ms). Does not stop the central scanner *(v1.2+)* |
| `int pex_adv_stop(void)` | stop advertising. The central scanner keeps running *(v1.2+)* |
| `int pex_bt_set_io(const char *io_capability, int mitm)` | no_input_no_output, display_only, display_yes_no, keyboard_only, keyboard_display. NULL keeps the capability. mitm < 0 leaves MITM unchanged *(v1.2+)* |
| `int pex_bt_set_policy(const char *policy)` | never, on_demand, or always. Same bond.c policy, including declining Just Works when never *(v1.2+)* |
| `int pex_bt_passkey(const uint8_t *addr, uint32_t passkey)` | answer a passkey request on a connected link. passkey is 0..999999 *(v1.2+)* |
| `int pex_bt_confirm(const uint8_t *addr, int accept)` | answer a numeric comparison. accept non-zero confirms, zero declines *(v1.2+)* |
| `int pex_bt_forget(const uint8_t *addr)` | drop one stored bond. NULL deletes every bond in the existing store *(v1.2+)* |
| `int pex_bt_pair(const uint8_t *addr)` | ask for pairing on a connected link. PEX_ESTATE when the policy is never *(v1.2+)* |
| `int pex_bt_set_addr(const uint8_t addr[6], int random)` | 1 sets a static random address (BTstack forces the two MSBs) before advertising. 0, the public address, returns PEX_ENOTSUP. PEX_ENOTSUP when BT_LE is off *(v1.2+)* |
| `int pex_gatt_set(const uint8_t *data, uint16_t len)` | bytes for the next pex_gatt_characteristic. Empty (len 0) is allowed. PEX_ENOTSUP when BT_PERIPHERAL is off *(v1.3+)* |
| `int pex_gatt_name(const char *name)` | set GAP Device Name (0x2A00). NULL or empty restores board hostname *(v1.5+)* |
| `int pex_gatt_update(int chr, const void *data, uint16_t len)` | update live cached value (0..252 bytes) of local characteristic chr without rebuilding the GATT database *(v1.5+)* |
| `int pex_gatt_on_read(int chr, pex_gatt_read_fn fn, void *arg)` | register an optional on-demand read callback for local characteristic chr (fn == NULL reverts to cached value) *(v1.5+)* |
| `int pex_gatt_notify(const uint8_t *addr, int chr, const void *data, uint16_t len)` | update cached value (when data != NULL) and send ATT Notification to addr (or all subscribed peripheral peers when addr == NULL). Returns peers notified (>= 0), PEX_EAGAIN if TX queue full, or negative error *(v1.5+)* |
| `int pex_gatt_indicate(const uint8_t *addr, int chr, const void *data, uint16_t len)` | update cached value (when data != NULL) and send ATT Indication to subscribed peer addr. Completion arrives as PEX_BT_LOCAL_IND_DONE *(v1.5+)* |
| `int pex_gatt_subs(const uint8_t *addr, int chr)` | CCCD subscription mode for (addr, chr): 0 off, 1 notify, 2 indicate; or active subscriber count when addr == NULL *(v1.5+)* |
| `int pex_gatt_advertise_service(const char *uuid, int enable)` | request that the peripheral driver include (enable != 0) or remove a 16-bit or 128-bit service UUID in its composable broadcast *(v1.5+)* |
| `int pex_gatt_reset(void)` | remove this module's local GATT services, advertised service UUIDs, interval override, and custom advertising without affecting system or other modules' services *(v1.5+)* |
| `int pex_adv_config(uint32_t flags)` | configure PEX custom advertising: PEX_ADV_CONNECTABLE (clear for non-connectable ADV_NONCONN_IND), PEX_ADV_AUTO_RESTART, PEX_ADV_INCLUDE_SMP *(v1.5+)* |
| `int pex_adv_set_interval(uint16_t min_ms, uint16_t max_ms)` | set this module's runtime advertising interval override in ms (20..10240; 0, 0 reverts to Settings default) *(v1.5+)* |
| `int pex_adv_beacon(const uint8_t *data, uint16_t len, uint32_t duration_ms, uint16_t interval_ms)` | emit an arbitrary non-connectable ADV_NONCONN_IND beacon burst (0..31 B, duration 20..10000 ms, interval 20..1000 ms or 0 for 20 ms) and restore prior advertising afterward *(v1.5+)* |
| `int pex_bt_role(const uint8_t *addr)` | return PEX_BT_ROLE_NONE (0), PEX_BT_ROLE_CENTRAL (1), or PEX_BT_ROLE_PERIPHERAL (2) for addr *(v1.5+)* |
| `int pex_bt_periph_state(void)` | return current BLE peripheral state bitmask (PEX_BT_PERIPH_SUPPORTED/ENABLED/ADV/SMP), or 0 when peripheral mode is not built *(v1.5+)* |
| `int pex_gatt_last_error(char *buf, size_t cap)` | return PEX_GATT_REJ_* code of the last local GATT/peripheral rejection and optionally copy a human-readable explanation into buf *(v1.5+)* |

### Group 13: `codec` (v1.1)

The firmware's Anker frame, TLV and session crypto, the same C Lua's frame, tlv and crypto tables call. Present only when the firmware is built with PROTO_ANKER_CRYPTO. A module must not link uECC or tiny-AES. GCM decrypt does not check the tag.

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_CODEC_REASM_SIZE 680
#define PEX_CODEC_TLV_STRING 0
#define PEX_CODEC_TLV_U8 1
#define PEX_CODEC_TLV_U16 2
#define PEX_CODEC_TLV_U32 3
#define PEX_CODEC_TLV_F32 4
#define PEX_CODEC_TLV_BYTES 5
#define PEX_CODEC_TLV_UNKNOWN 6
#define PEX_CODEC_ENC_STRING 0
#define PEX_CODEC_ENC_U8 1
#define PEX_CODEC_ENC_U16 2
#define PEX_CODEC_ENC_U32 3
#define PEX_CODEC_ENC_F32 4
#define PEX_CODEC_ENC_BYTES 5
typedef struct {
    uint8_t version, slave_id, function_type;
    uint8_t encrypted, fragmented, is_response;
    uint8_t frag_index, frag_count, checksum_ok, length_ok;
    uint16_t opcode, payload_len;
    const uint8_t *payload; /* into the caller's buffer, after a frag header */
} pex_codec_frame_t;
typedef struct {
    uint8_t tag, type;       /* type is PEX_CODEC_TLV_* */
    int16_t type_byte;       /* -1 when the item has none */
    uint16_t raw_len, val_len;
    int64_t ival;
    const uint8_t *raw;      /* charging: includes the type byte; negotiation: the value */
    const uint8_t *val;
} pex_codec_tlv_t;
typedef struct {
    uint8_t tag, enc;        /* enc is PEX_CODEC_ENC_*; not the type byte */
    int16_t type_byte;       /* -2 omit, -1 default for enc, >= 0 explicit */
    int64_t ival;
    const uint8_t *data;
    uint16_t data_len;
} pex_codec_spec_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_codec_frame_parse(const uint8_t *buf, size_t len, pex_codec_frame_t *out)` | 1 if the buffer is an FF09 frame (checksum_ok is separate), 0 if not, or a negative PEX_E* |
| `int pex_codec_frame_build(uint8_t function_type, uint16_t opcode, int encrypted, uint8_t slave_id, const uint8_t *payload, size_t n, uint8_t *out, size_t cap)` | frame length, or a negative PEX_E* |
| `void pex_codec_reasm_reset(void *st)` | st is PEX_CODEC_REASM_SIZE bytes, owned by the caller |
| `int pex_codec_reasm_push(void *st, const pex_codec_frame_t *f, const uint8_t **out, size_t *outlen)` | 0 while a fragmented frame is incomplete; else the payload length. *out points at the caller's frame or into st: copy it before returning |
| `int pex_codec_tlv_next(const uint8_t **body, size_t *len, pex_codec_tlv_t *out)` | one charging-dialect item; advances *body. 1, or 0 at the end. raw includes the type byte |
| `int pex_codec_tlv_neg(const uint8_t **body, size_t *len, pex_codec_tlv_t *out)` | one negotiation-dialect item (no type byte). raw is the value |
| `int pex_codec_tlv_build(const pex_codec_spec_t *specs, size_t n, uint8_t *out, size_t cap)` | bytes written. type_byte -2 omits the type byte, so a u8 0x21 is tag, len 1, 0x21 |
| `int pex_codec_pubkey(const uint8_t *d, uint8_t *xy)` | d is 32 bytes, xy is X\|\|Y 64 bytes; 64 or a negative PEX_E*. The private scalar is the caller's |
| `int pex_codec_ecdh(const uint8_t *d, const uint8_t *peer, size_t peer_len, uint8_t *Z)` | Z is the 32-byte X coordinate. peer is 04\|\|X\|\|Y or bare X\|\|Y. About 40 ms. 32 or a negative PEX_E* |
| `int pex_codec_gcm_encrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12, const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t n, uint8_t *out, size_t cap)` | ciphertext \|\| tag; returns n + 16 |
| `int pex_codec_gcm_decrypt(const uint8_t *key, size_t keylen, const uint8_t *iv12, const uint8_t *body, size_t n, uint8_t *out, size_t cap)` | does NOT check the tag. body is ciphertext \|\| tag. plaintext length |
| `void pex_codec_gcm_tag(const uint8_t *key, size_t keylen, const uint8_t *iv12, const uint8_t *aad, size_t aad_len, const uint8_t *ct, size_t ct_len, uint8_t *tag)` | the 16-byte tag a conforming implementation would produce. Decrypt never checks one. Same C as Lua crypto.gcm_tag *(v1.1+)* |
| `int pex_codec_cbc(int encrypt, const uint8_t *key, size_t keylen, const uint8_t *iv, const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *outlen)` | AES-CBC. Encrypt PKCS7-pads. Decrypt unpads leniently. iv is 16 bytes. byte count or a negative PEX_E* |
| `int pex_codec_kdf(const uint8_t *Z, uint8_t *out, size_t outlen)` | Anker ECIES KDF. outlen bytes, or a negative PEX_E* |
| `int pex_codec_account_key(const char *id, uint8_t *key, uint8_t *iv)` | AesConferV1: key is the id padded to 32, iv is 16 zero bytes. 32 or a negative PEX_E* |
| `void pex_codec_ghash(const uint8_t *H, const uint8_t *aad, size_t aad_len, const uint8_t *ct, size_t ct_len, uint8_t *out)` | GHASH(H, aad, ct) -> 16 bytes. The negotiation tag is this XOR a recovered E(J0); the constants stay in the module |

### Group 14: `classic` (v1.0)

Bluetooth Classic RFCOMM sessions. Present only when the firmware is built with BT_CLASSIC. One module may hold several sessions, and another module may hold others at the same time. The caller supplies the 16-bit UUID, the channel, and the security policy. The host has no PIN and no service of its own. A fixed PIN list answers a legacy PIN in order; when that list runs out, or the controller asks for a passkey or a numeric comparison, the session emits PEX_CL_PIN, PEX_CL_PASSKEY, or PEX_CL_CONFIRM and waits. The module answers at once with a fixed code, or later after a person types, through the same submit calls. A weak import of this group still loads on an image without Classic, and pex_avail() is false there.

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_CL_PIN 1
#define PEX_CL_PASSKEY 2
#define PEX_CL_CONFIRM 3
#define PEX_CL_OPEN 4
#define PEX_CL_CLOSED 5
#define PEX_CL_FAILED 6
#define PEX_CL_RX 7
#define PEX_CL_TX_ROOM 8
#define PEX_CL_SDP 9
#define PEX_CL_IO_NONE 0
#define PEX_CL_IO_DISPLAY 1
#define PEX_CL_IO_YESNO 2
#define PEX_CL_IO_KEYBOARD 3
#define PEX_CL_BOND_NONE 0
#define PEX_CL_BOND_GENERAL 1
#define PEX_CL_BOND_DEDICATED 2
#define PEX_CL_BOND_OMIT 0xFF
#define PEX_CL_LEVEL_OMIT 0xFF
#define PEX_CL_PIN_MAX 4
#define PEX_CL_PIN_LEN 16
typedef struct {
    int handle;
    int kind;               /* PEX_CL_* */
    int why;
    int status;             /* SDP: 0 found a channel */
    uint32_t number;        /* numeric comparison, or the passkey value */
    uint16_t len;
    const uint8_t *data;    /* RX peek only; valid during the callback; listen consumes */
    uint8_t addr[6];
    uint8_t channel;
    uint16_t uuid;
} pex_cl_event_t;
typedef void (*pex_cl_fn)(void *arg, const pex_cl_event_t *ev);
typedef struct {
    uint8_t addr[6];
    uint16_t uuid;          /* channel 0 looks this up; the host does not assume one */
    uint8_t channel;        /* 0: SDP */
    uint8_t fallback;       /* 0: no fallback channel */
    uint8_t level;          /* 0..4, or PEX_CL_LEVEL_OMIT (level 2) */
    uint8_t io;             /* PEX_CL_IO_* */
    uint8_t bond;           /* PEX_CL_BOND_*, or PEX_CL_BOND_OMIT (general) */
    uint8_t drop_key;       /* on auth failure, drop the link key and try once more */
    uint32_t deadline_ms;   /* 0: no connect deadline. Short for a fixed PIN, longer for a person */
    uint8_t npin;
    char pin[PEX_CL_PIN_MAX][PEX_CL_PIN_LEN];
    pex_cl_fn fn;
    void *arg;
} pex_cl_open_t;
typedef struct {
    uint8_t addr[6];
    char name[32];
    int8_t rssi;
    uint32_t cod;
} pex_cl_dev_t;
typedef struct {
    int handle;
    uint8_t addr[6];
    uint16_t uuid;
    uint8_t channel, state, ask, level, secure;
    int why;
    uint16_t mtu;
    uint32_t cod, rx_drop, confirm_num;
    char error[48];
} pex_cl_info_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_bt_classic_scan(uint32_t duration_ms)` | 0 until stop. PEX_EBUSY if an inquiry is already running. An open session does not block it |
| `void pex_bt_classic_scan_stop(void)` |  |
| `int pex_bt_classic_scanning(void)` |  |
| `int pex_bt_classic_devices(pex_cl_dev_t *out, uint32_t max, uint32_t cod_mask, uint32_t cod_value, const char *name_prefix)` | this caller's view. cod_mask 0 and a NULL prefix are the whole shared table. count |
| `int pex_bt_classic_sdp(const uint8_t *addr, uint16_t uuid, pex_cl_fn fn, void *arg)` | one lookup of a 16-bit UUID. 0 accepted; the channel arrives as PEX_CL_SDP. PEX_EBUSY if a query is already running |
| `int pex_bt_classic_open(const pex_cl_open_t *opt)` | a session handle, or PEX_ENOMEM when the table is full, or PEX_EBUSY when the radio or the IO capability exchange cannot start another. Level 3 or 4 with no input and no output is PEX_EINVAL. Up to four PIN strings are tried in order and do not wait; the next request after that is PEX_CL_PIN |
| `int pex_bt_classic_pin(int handle, const char *pin)` | answer PEX_CL_PIN. A fixed code or whatever a person typed. Empty or NULL cancels that session |
| `int pex_bt_classic_passkey(int handle, int negative, uint32_t passkey)` | answer PEX_CL_PASSKEY. negative non-zero cancels. passkey is 0..999999 |
| `int pex_bt_classic_confirm(int handle, int accept)` | answer PEX_CL_CONFIRM. accept 0 declines. The six-digit number was in the event |
| `int pex_bt_classic_send(int handle, const void *data, size_t len)` | bytes queued, or PEX_EBUSY while the link is short of the requested level or the TX buffer is full |
| `int pex_bt_classic_tx_room(int handle)` | bytes free in this session's TX buffer |
| `int pex_bt_classic_listen(int handle, void *buf, size_t cap)` | consumes up to 252 bytes from this session's RX ring, only after the level is met. The RX event is a peek and does not consume |
| `int pex_bt_classic_close(int handle)` |  |
| `int pex_bt_classic_state(int handle, pex_cl_info_t *out)` |  |
| `int pex_bt_classic_forget(const uint8_t *addr)` | drop that address's link key. Does not close a session |

### Group 15: `pio` (v1.4)

RP2040/RP2350 PIO claim ledger. Instruction words are shadowed here because INSTR_MEM is write-only. A Pico build registers it; other chips do not, so import it weak and check pex_has. A refusal returns a negative PEX_E* and the ledger prints one console line. This wrapper does not print another. pex_pio_load places a program in a free gap and will not rewrite a program that is already loaded. A protected program (the CYW43439 bus) cannot be released or reconfigured, and its block keeps its GPIO base. A module cannot mark its own program protected. Group 1.2 feeds a machine the caller owns from a buffer in that module's RAM. The module does not name a DMA channel. A protected machine is refused. At most four module channels. The completion callback runs on the main loop. Group 1.3 adds a continuous RX ring in that same RAM and an open-drain pin setup. The ring is a power of two, 2 to 8192 words, aligned to its own byte length. On RP2350 the channel self-triggers every half ring and the write address wraps; RP2040 re-arms that half from the DMA interrupt. pex_pio_dma_rx_head is a monotonic word count. A sample that covers a whole ring or more under-counts, so drain before the ring fills. pex_pio_dma_listen is the half-full callback while a ring runs, and the TX completion callback otherwise. pex_pio_pins sets direction and pulls before the machine drives. Masks are GPIO numbers (bit i is GP i, GP0-GP31 only), not indexes into the claim. Without that call, out/set/sideset pins are outputs, which a WS2812 program needs. A stop, unload, or fault aborts the module's DMA. Group 1.4 also accepts a ring allocated with pex_alloc_ex. The loader still aligns a module's RW to 8 bytes, so a ring longer than two words is that allocation, not a static buffer.

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct {
    int32_t gpio_base;       /* -1 until a machine sets it, else 0 or 16 */
    uint32_t instr_used;
    uint32_t instr_free;
    uint32_t instr_map;      /* bit i set when instruction word i is taken */
    uint32_t sm_free;        /* bit i set when state machine i is free */
    uint32_t irq_used;       /* instruction flags 0-3 a loaded word references */
    uint32_t irq_line_used;  /* bit i set when CPU IRQ line i has a handler */
} pex_pio_block_t;
typedef struct {
    uint32_t offset;
    uint32_t length;
    int32_t origin;          /* -1 when the loader picked the offset */
    uint32_t sm_mask;        /* machines on this block executing the copy */
    uint32_t irq_flags;      /* bits 0-3 this block, bits 4-7 the next block's 0-3 */
    char owner[24];
    uint32_t prot;           /* 1 when this copy must keep running */
} pex_pio_prog_t;
typedef struct {
    uint8_t out_base, out_count;
    uint8_t set_base, set_count;
    uint8_t sideset_base, sideset_count, sideset_opt;
    uint8_t shift_right;     /* 1: shift both directions right */
    uint8_t autopush, autopull;
    uint8_t push_thresh, pull_thresh; /* 0 means 32 */
    uint8_t fifo_join;       /* 0 none, 1 TX (8 deep, no RX), 2 RX */
    int16_t in_base;         /* -1: do not set the input base */
    int16_t jmp_pin;         /* -1: do not set the jump pin */
    uint32_t clkdiv;         /* 16.8 fixed point. 0 and 0x100 both mean 1.0 */
} pex_pio_cfg_t;
typedef void (*pex_pio_irq_fn)(void *arg);
#define PEX_PIO_IRQ_RX   1u  /* this machine's RX FIFO is not empty */
#define PEX_PIO_IRQ_TX   2u  /* this machine's TX FIFO is not full */
#define PEX_PIO_IRQ_FLAG 4u  /* instruction flags this program references */
#define PEX_PIO_JOIN_NONE 0u
#define PEX_PIO_JOIN_TX   1u
#define PEX_PIO_JOIN_RX   2u
typedef void (*pex_pio_dma_fn)(void *arg);
typedef struct {
    uint32_t pindirs_init;       /* GPIO number bit: 1 = output. 0 leaves that pin an input */
    uint32_t pull_up_mask;
    uint32_t pull_down_mask;
    uint32_t pull_none_mask;
    uint32_t pull_up_on_release; /* pull-up when the claim is released. Others: input, pulls off */
} pex_pio_pins_cfg_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_pio_stat(pex_pio_block_t *out, size_t cap, size_t *n)` | *n is how many blocks this chip has. out receives min(cap, *n). gpio_base is -1 until a claim sets it |
| `int pex_pio_programs(int block, pex_pio_prog_t *out, size_t cap, size_t *n)` | loaded ranges on one block. *n is the count; out receives min(cap, *n). A shared copy is one row |
| `int pex_pio_instr(int block, uint32_t offset, uint16_t *words, size_t cap)` | copies the shadowed instruction words at offset. cap 0 returns the length. PEX_ENOENT when nothing is loaded there |
| `int pex_pio_fit(const uint8_t *pins, size_t npins, uint32_t nwords, int origin)` | the block a claim would pick, or the PEX_E* it would return. origin -1 is any free run. Does not claim |
| `int pex_pio_claim(const uint8_t *pins, size_t npins, uint32_t nwords, int origin)` | a handle (>= 1) or a negative PEX_E*. The machine, its FIFOs, and the instruction gap are reserved. An origin that names an existing range of the same length shares that copy. An origin on a protected copy is refused |
| `int pex_pio_load(const uint8_t *pins, size_t npins, const uint16_t *words, size_t nwords)` | allocates a state machine, places words in a free gap, and returns a handle. Does not attach to a program that is already loaded. A protected range, or a gap that would overlap one, is PEX_EBUSY and the loaded words stay. The module cannot set the protect flag *(v1.1+)* |
| `int pex_pio_program(int handle, const uint16_t *words, size_t nwords)` | loads words into the reserved gap and scans IRQ opcodes. A shared copy must match the words already loaded. nwords must equal the claim |
| `int pex_pio_init(int handle, const pex_pio_cfg_t *cfg)` | out/set/sideset bases and counts, shift, autopush/autopull, FIFO join, and the 16.8 clock divider. Pin bases must be in the claim and inside the block window. WAIT GPIO operands are not checked |
| `int pex_pio_enable(int handle, int on)` | on nonzero starts the machine |
| `int pex_pio_put(int handle, uint32_t word)` | one word into this machine's TX FIFO. PEX_EAGAIN when it is full. Does not spin |
| `int pex_pio_get(int handle, uint32_t *word)` | one word from this machine's RX FIFO. PEX_EAGAIN when it is empty |
| `int pex_pio_levels(int handle, uint32_t *tx_level, uint32_t *rx_level)` | how many words are in this machine's FIFOs. A joined FIFO is 8 in that direction and 0 in the other |
| `int pex_pio_irq(int handle, int line, uint32_t sources, pex_pio_irq_fn fn, void *arg)` | one handler for CPU IRQ line 0 or 1 of this machine's block. sources is PEX_PIO_IRQ_RX, TX, FLAG. A second handler on that line is PEX_EBUSY. The callback runs on the main loop, never from the interrupt |
| `int pex_pio_release(int handle)` | gives this handle back. The instruction shadow is cleared when the last machine on that range is gone. A DMA feed on this handle is aborted first |
| `int pex_pio_dma_tx(int handle, const uint32_t *src, uint32_t nwords)` | start a paced copy of nwords (1..65535) into this machine's TX FIFO. src is 32-bit words in this module's RAM. PEX_EBUSY when a transfer is already running (arm the next section). PEX_ENOMEM when four module channels are already taken or the chip has none free. A protected machine is refused *(v1.2+)* |
| `int pex_pio_dma_arm(int handle, const uint32_t *src, uint32_t nwords)` | store one next section. If a transfer is running, the DMA interrupt starts it when the current one finishes. If nothing is running, it starts now. A second arm while one is stored is PEX_EAGAIN *(v1.2+)* |
| `int pex_pio_dma_idle(int handle)` | 1 when nothing is running and nothing is armed on this handle. A running RX ring is not idle. After pex_pio_dma_rx_stop the handle is idle and head still returns the frozen count *(v1.2+)* |
| `int pex_pio_dma_zero(int handle, uint32_t nwords)` | abort the current color transfer, clear the TX FIFO, and shift nwords zeros from one firmware word. The read address does not advance. Used to blank a strip without a buffer the size of the string *(v1.2+)* |
| `int pex_pio_dma_listen(int handle, pex_pio_dma_fn fn, void *arg)` | one callback for this handle. While a TX section runs, it fires on the main loop once per finished section, including a section that started an armed buffer. While an RX ring runs, it fires once per half ring; a late poll can deliver more than one. The DMA interrupt does not enter the module. fn NULL clears it *(v1.2+)* |
| `int pex_pio_dma_rx(int handle, uint32_t *buf, uint32_t nwords)` | continuous read of this machine's RX FIFO into buf. nwords is a power of two from 2 to 8192. buf is 32-bit words aligned to nwords*4 bytes, and the whole ring must fit in one place: this module's RW, or one long-term block from pex_alloc_ex (group 1.4). Scratch and another module's block are refused. The channel wraps. PEX_EBUSY when a TX transfer or an RX ring is already running on this handle. PEX_ENOMEM when four module channels are taken or the chip has none free. A protected machine is refused. On RP2350 the count self-triggers every half ring. RP2040 re-arms that half from the DMA interrupt. Stop, unload, and fault abort it *(v1.3+)* |
| `int pex_pio_dma_rx_head(int handle, uint32_t *head)` | monotonic count of words stored in the ring. The module's fill is head minus the tail it has consumed. More than nwords unread is an overrun, which the module detects. The count wraps at 2^32. A sample that spans a whole ring or more under-counts. After stop, the last sample stays. PEX_EINVAL when this handle has no ring *(v1.3+)* |
| `int pex_pio_dma_rx_stop(int handle)` | stop the ring, sample the head once more, and release the DMA channel. A later head call returns that frozen count. Stopping again is success. The count is dropped when the handle is released, the module stops or unloads, or a TX transfer reuses the handle *(v1.3+)* |
| `int pex_pio_pins(int handle, const pex_pio_pins_cfg_t *cfg)` | direction and pulls for this claim. Call it before pex_pio_enable. A later pex_pio_init applies the same masks. Calling it again after init applies them at once and re-runs state-machine init, which resets the program counter. Masks use GPIO numbers: bit i is GP i, and only GP0-GP31 can be named. A 1 in pindirs_init makes that out, set, or sideset pin an output; a 0 leaves it an input. Pull masks apply to any claimed pin, and a claimed pin in no pull mask has its pulls turned off (that clears the RP2350 pad's reset pull-down). Two pull masks on one pin, or a set bit outside the claim, is PEX_EINVAL. pull_up_on_release puts a pull-up on those pins when the claim is released; every other released pin is an input with pulls off. When this is never called, out, set, and sideset pins are driven as outputs *(v1.3+)* |

### Group 16: `lua` (v1.0)

pexlua: the curated, Lua-version-independent bridge (spec 7.3 option C); only present on hosts built with Lua, so import it WEAK unless the module is Lua-only. Errors raised here unwind the module call safely (the bridge calls modules under protection).

<details>
<summary>Types &amp; Constants</summary>

```c
typedef struct lua_State lua_State;
typedef int (*pexlua_fn)(lua_State *L);
typedef struct { const char *name; pexlua_fn fn; } pexlua_reg_t;
#define PEXLUA_TNONE (-1)
#define PEXLUA_TNIL 0
#define PEXLUA_TBOOLEAN 1
#define PEXLUA_TLIGHTUSERDATA 2
#define PEXLUA_TNUMBER 3
#define PEXLUA_TSTRING 4
#define PEXLUA_TTABLE 5
#define PEXLUA_TFUNCTION 6
```

</details>

| Function | Notes |
|---|---|
| `int pexlua_gettop(lua_State *L)` |  |
| `void pexlua_settop(lua_State *L, int idx)` |  |
| `void pexlua_pushvalue(lua_State *L, int idx)` |  |
| `int pexlua_type(lua_State *L, int idx)` |  |
| `int64_t pexlua_checkint(lua_State *L, int arg)` |  |
| `int64_t pexlua_optint(lua_State *L, int arg, int64_t def)` |  |
| `double pexlua_checknum(lua_State *L, int arg)` |  |
| `const char *pexlua_checkstr(lua_State *L, int arg, size_t *len)` |  |
| `const char *pexlua_optstr(lua_State *L, int arg, const char *def, size_t *len)` |  |
| `int pexlua_toboolean(lua_State *L, int idx)` |  |
| `void pexlua_checktype(lua_State *L, int arg, int type)` |  |
| `void pexlua_pushint(lua_State *L, int64_t v)` |  |
| `void pexlua_pushnum(lua_State *L, double v)` |  |
| `void pexlua_pushstr(lua_State *L, const char *s)` |  |
| `void pexlua_pushbytes(lua_State *L, const void *p, size_t len)` |  |
| `void pexlua_pushbool(lua_State *L, int b)` |  |
| `void pexlua_pushnil(lua_State *L)` |  |
| `void pexlua_newtable(lua_State *L, int narr, int nrec)` |  |
| `void pexlua_setfield(lua_State *L, int idx, const char *k)` | t[k] = top, pops it |
| `int pexlua_getfield(lua_State *L, int idx, const char *k)` | pushes t[k], returns its type |
| `void pexlua_seti(lua_State *L, int idx, int64_t i)` |  |
| `int pexlua_geti(lua_State *L, int idx, int64_t i)` |  |
| `size_t pexlua_rawlen(lua_State *L, int idx)` |  |
| `void pexlua_register(lua_State *L, const pexlua_reg_t *fns, uint32_t n)` | adds n functions to the table on top; each call enters the module through the trampoline and holds a reference until collected |
| `int pexlua_error(lua_State *L, const char *msg)` | raises a Lua error; does not return |
| `int pexlua_argerror(lua_State *L, int arg, const char *msg)` |  |

### Group 17: `ui` (v1.0)

A module registers one web pane. The entry is a file on the gateway, js/pexui/<name>/index.js, which the page imports and calls register(app) on. The page does not load that directory at startup. The strings are copied out of the module. At most eight panes. ui.added is {id,title,entry,module} and ui.removed is {id}. The websocket op ui.list returns {"ui":[{"id","title","entry","module"}, ...]}. Registration is removed when the module stops, unloads, or faults, and a second removal emits nothing. A Pico build registers the group; other chips do not, so import it weak and check pex_has.

| Function | Notes |
|---|---|
| `int pex_ui_register(const char *id, const char *title, const char *entry)` | id is 1 to 31 of [A-Za-z0-9_-]. title is 1 to 48 characters and has no control characters. entry is exactly js/pexui/<name>/index.js, and name is that same set, 1 to 32 characters. The same module may register the same id again, which updates the row and emits both `ui.added` and `ui.reload` (`scope:"pexui", reason:"register"`) so connected browsers hot-reload the pane in place. Another module's id is PEX_EEXIST. A full table is PEX_ENOMEM. A bad string is PEX_EINVAL. register(app) must add its window under this same id |
| `int pex_ui_unregister(const char *id)` | drops this module's row and emits ui.removed. An id this module does not hold is success and emits nothing when the row is absent, or PEX_ENOENT when another module holds it |

#### Live-Reloading Web Assets (`ui.reload`)

Connected WebSocket and BLE-WS browsers automatically hot-reload web assets without losing active connections, tile layout, or window state:

- **Automatic on file upload**: Uploading or renaming files under `js/pexui/<name>/`, `js/ext/<name>/`, `p/<feature>.json(.gz)`, `css/*`, standalone images/CSS, or `pack.json(.gz)` / `index.html(.gz)` via HTTP `PUT`, WS `fs.write`, or MCUmgr SMP (`fs_mgmt`) emits `ui.reload`.
- **From a PEX module**:
  1. Call `pex_ui_register(id, title, entry)` again for an already-registered pane (automatically emits `ui.reload` for `scope:"pexui"`), OR
  2. Call `pex_bus_call("ui.reload", "{\"scope\":\"pexui\",\"id\":\"my_pane\",\"reason\":\"updated\"}", reply, sizeof reply)` to trigger any scope (`"pexui"`, `"ext"`, `"feature"`, `"asset"`, `"core"`, or `"all"`), OR
  3. Call `pex_bus_emit("ui.reload", "{\"scope\":\"asset\",\"path\":\"js/pexui/my_pane/style.css\"}")`.
- **From a host script / WebSocket client**: Call `{"op":"ui.reload","params":{"scope":"pexui","id":"my_pane"}}` (or pass `"path"` for auto-classification, or `{}` for `"all"`).
- **Preserving pane state across reloads**: A PEX UI `index.js` (or extension / window class) may export optional `saveState(app)` and `restoreState(app, state)` hooks (and `register(app, savedState)` receives the saved state as its second argument). Core asset updates (`scope:"core"`) never force a page reload; instead they surface a non-destructive `Reload UI ↻` button in the toolbar.

### Group 18: `gpio` (v1.2)

brokered GPIO access through the host pin registry; pins claimed by a module are released and returned to input on unload

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_GPIO_IN         0u
#define PEX_GPIO_OUT        (1u << 0)
#define PEX_GPIO_PULL_UP    (1u << 1)
#define PEX_GPIO_PULL_DN    (1u << 2)
#define PEX_GPIO_INIT_HIGH  (1u << 3)
```

</details>

| Function | Notes |
|---|---|
| `int pex_gpio_claim(uint8_t pin, uint32_t flags)` | claim pin for this module (flags: PEX_GPIO_OUT, PEX_GPIO_PULL_UP, PEX_GPIO_PULL_DN); refuses reserved system pins |
| `int pex_gpio_release(uint8_t pin)` | release pin owned by this module and return it to hi-Z input |
| `int pex_gpio_dir(uint8_t pin, int out)` |  |
| `int pex_gpio_pulls(uint8_t pin, int up, int down)` |  |
| `int pex_gpio_put(uint8_t pin, int val)` |  |
| `int pex_gpio_get(uint8_t pin)` |  |
| `void pex_gpio_delay_ns(uint32_t ns)` |  |
| `int pex_gpio_shift(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns, int drive_io, uint32_t tx, int nbits, uint32_t *rx)` | clock nbits (1..32) LSB-first on clk_pin/io_pin; drive_io nonzero shifts tx out, zero samples io_pin into *rx |
| `int pex_gpio_swd_write_burst(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns, uint8_t req, const uint32_t *words, uint32_t nwords)` | fused SWD ORUNDETECT AP-DRW write burst of nwords (8b req, 5b turnaround/ACK, 32b data, 1b parity, 4b idle per word + 8 trailing idle clocks) |
| `int pex_gpio_spi_swd_open(uint8_t clk_pin, uint8_t mosi_pin, int16_t miso_pin, uint32_t freq_khz)` | open hardware SPI controller in LSB-first SWD mode (4-wire resistor-bridged MOSI+MISO); returns PEX_EBUSY if SPI is in use by W5500 or PEX_ENOTSUP when unavailable |
| `void pex_gpio_spi_swd_close(void)` | release hardware SPI SWD controller and return its pins to hi-Z input |
| `int pex_gpio_spi_swd_freq(uint32_t freq_khz)` | change hardware SPI SWD clock frequency in kHz |
| `int pex_gpio_spi_swd_xfer(const uint8_t *tx, uint8_t *rx, uint32_t nbits)` | full-duplex LSB-first hardware SPI bit transfer (nbits >= 1) |
| `int pex_gpio_spi_swd_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords)` | GDMA-backed hardware SPI SWD ORUNDETECT AP-DRW write burst (6 bytes/word: 8b req, 5b pull-up turn/ACK, 32b data, 1b parity, 2b idle + 8 trailing idle clocks) |

### Group 19: `psram` (v1.0)

external QSPI PSRAM dynamic allocator (owner-tracked, freed on module unload) and system-wide named content-addressed cache (survives module reloads; LRU-evicts unpinned entries under pressure). Safe on boards without PSRAM: pex_psram_info() reports present=0 and allocations/cache calls return NULL or PEX_ENOTSUP. Import weak and check pex_has(PEX_GROUP_PSRAM).

<details>
<summary>Types &amp; Constants</summary>

```c
#define PEX_PSRAM_CACHE_PINNED (1u << 0)
typedef struct {
    uint8_t  present;
    int8_t   cs_pin;
    uint16_t cache_count;
    uint32_t size;
    uint32_t used;
    uint32_t free;
    uint32_t largest_free;
    uint32_t cache_bytes;
} pex_psram_info_t;
typedef struct {
    char     name[64];
    char     target[24];
    uint8_t  sha256[32];
    uint32_t crc32;
    uint32_t size;
    uint32_t flags;
    uint32_t created_ms;
    uint32_t last_used_ms;
    uint32_t use_count;
} pex_psram_cache_info_t;
```

</details>

| Function | Notes |
|---|---|
| `int pex_psram_info(pex_psram_info_t *out)` | query PSRAM hardware presence, size, free space, largest contiguous free block, and cache usage |
| `void *pex_psram_alloc(size_t n)` | allocate n bytes from external PSRAM tagged to the calling module (auto-freed on unload); NULL if absent or OOM |
| `void pex_psram_free(void *p)` | free a block previously returned by pex_psram_alloc() |
| `int pex_psram_cache_begin(const char *name, const char *target, uint32_t size, uint32_t flags)` | start streaming a named blob into the system PSRAM cache (evicts unpinned LRU entries if needed); returns handle >= 0 or PEX_E* |
| `int pex_psram_cache_write(int handle, const void *src, uint32_t len)` | append bytes to an open cache write handle while incrementally computing SHA-256 and CRC32 |
| `int pex_psram_cache_commit(int handle, const uint8_t *expect_sha256)` | finalize SHA-256/CRC32, verify optional 32-byte expect_sha256 (PEX_ECRC on mismatch), and publish entry atomically |
| `void pex_psram_cache_abort(int handle)` | abort an uncommitted cache write and free its PSRAM storage |
| `int pex_psram_cache_stat(const char *name, pex_psram_cache_info_t *out)` | look up metadata for a committed cache entry by name |
| `int pex_psram_cache_find_sha256(const uint8_t sha256[32], pex_psram_cache_info_t *out)` | look up a committed cache entry by its 32-byte SHA-256 digest (for deduplication) |
| `const void *pex_psram_cache_map(const char *name, uint32_t *size_out)` | return a direct zero-copy read pointer into XIP-mapped PSRAM for a committed entry (updates LRU timestamp and use_count) |
| `int pex_psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len)` | bounds-checked copy of len bytes starting at off from a committed cache entry |
| `int pex_psram_cache_list(uint32_t idx, pex_psram_cache_info_t *out)` | enumerate committed cache entries by 0-based index; returns PEX_ENOENT past the end |
| `int pex_psram_cache_delete(const char *name)` | delete a named cache entry and return its storage to the PSRAM heap |
| `int pex_psram_cache_pin(const char *name, int pinned)` | set or clear PEX_PSRAM_CACHE_PINNED to protect an entry from LRU eviction |

