# PE128128 firmware requests — what landed

Branch: `feature/pex-pio-rx-dma-ui` (off `dev` at `d184612`). Not merged.

Implementation commit: `5cf71fe50761e8b4ca4dbebea12d5ce43b7b23f2`
(`Add a PIO RX ring, open-drain pin setup, and PEX web panes.`).

Later commits on this same branch are in `git log --oneline d184612..HEAD`.
The Lua-arena cut that makes `pico2w_defconfig` link is one of them.

Required items 1, 2, 3, and the `ui.list` reply from item 7 are in.
Items 4–6 and 8–12 are not.

`pex.h` still says format 1.1. Group versions live in `pex/host_api.json`.
`pex_api.h` is generated at build time and is not committed. A module
checks the running host with `pex_has`:

- PIO RX and pin setup: `(pex_has(15) & 0xffff) >= 3`. The four new symbols
  are `since` 3. `pex_pio_dma_listen` stays `since` 2. A ring from
  `pex_alloc_ex` needs minor at least 4.
- That allocation: `(pex_has(3) & 0xffff) >= 1` (mem group 1.1).
- Web pane: `pex_has(17) == 0x00010000` (group 17, v1.0).

The ESP32-C5 image does not register either group, so both calls return 0.

## API

PIO group 15 is v1.4. The 1.3 symbols are unchanged. 1.4 is the pool ring
below. Signatures:

```c
typedef struct {
    uint32_t pindirs_init;       /* GPIO number bit: 1 = output. 0 leaves that pin an input */
    uint32_t pull_up_mask;
    uint32_t pull_down_mask;
    uint32_t pull_none_mask;
    uint32_t pull_up_on_release; /* pull-up when the claim is released. Others: input, pulls off */
} pex_pio_pins_cfg_t;

int pex_pio_dma_rx(int handle, uint32_t *buf, uint32_t nwords);
int pex_pio_dma_rx_head(int handle, uint32_t *head);
int pex_pio_dma_rx_stop(int handle);
int pex_pio_pins(int handle, const pex_pio_pins_cfg_t *cfg);
int pex_pio_dma_listen(int handle, pex_pio_dma_fn fn, void *arg); /* since 1.2, reused */
```

`nwords` is a power of two from 2 to 8192. `buf` is in the module's RAM,
aligned to `nwords * 4` bytes, and the whole ring must fit. The buffer is
8 bytes to 32 KB. On RP2350 the channel self-triggers every half ring and
the write address wraps. RP2040 re-arms that half from the DMA interrupt.
`head` is a monotonic word count and wraps at 2^32. Fill is `head - tail`.
More than `nwords` unread is an overrun, which the module detects. After
`pex_pio_dma_rx_stop`, `head` stays at the last sample and the DMA channel
is free. Stopping again is success. A handle with no ring returns
`PEX_EINVAL` (`no dma ring`). TX and RX on the same handle at once is
`PEX_EBUSY`. A later TX on an idle handle drops the frozen ring.

`pex_pio_dma_listen` is the half-full callback while a ring runs (one call
per half, and a late poll can deliver more than one). It is still the TX
completion callback otherwise. The interrupt does not enter the module.

Call `pex_pio_pins` before `pex_pio_enable`. Masks are GPIO numbers: bit i
is GP i, and only GP0–GP31 can be named. A 1 in `pindirs_init` makes that
out, set, or sideset pin an output before the pin function is PIO and
before the state machine is enabled. A 0 leaves it an input. Pull masks
apply to claimed pins. A claimed pin in no pull mask has its pulls turned
off, which clears the RP2350 pad reset pull-down. Two pull masks on one
pin, or a set bit outside the claim, is `PEX_EINVAL`. If `pex_pio_pins` is
never called, out, set, and sideset pins are still forced to outputs
(WS2812).

UI group 17 is v1.0:

```c
int pex_ui_register(const char *id, const char *title, const char *entry);
int pex_ui_unregister(const char *id);
```

`id` is 1–31 of `[A-Za-z0-9_-]`. `title` is 1–48 characters and has no
control characters. `entry` is exactly `js/pexui/<name>/index.js`, and
`name` is that same set, 1–32 characters. `js/ext/...` and any `..` are
refused. Strings are copied. At most eight panes. The same module may
register the same id again: the row updates and `ui.added` is emitted
again. Another module's id is `PEX_EEXIST` (-17). A full table is
`PEX_ENOMEM` (-2). A bad string, or a call with no module name, is
`PEX_EINVAL` (-1). `pex_ui_unregister` of an id this module does not hold
is success and emits nothing when the row is absent, or `PEX_ENOENT`
(-11) when another module holds it.

Websocket op `ui.list` (namespace `ui`) replies:

```json
{"ui":[{"id":"...","title":"...","entry":"...","module":"..."}]}
```

`ui.added` data is `{id,title,entry,module}`. `ui.removed` data is `{id}`.
An old firmware answers `ui.list` with `unknown_op`. The page stays quiet
in that case.

`web/js/uihost.js` runs from the app constructor, after extensions load
and before the websocket connects. On `_open` it calls `ui.list` and
imports each entry, then calls `register(app)`. `register` must call
`app.addWindow` with the same id. `ui.removed` calls `app.removeWindow(id)`.
`web/js/extensions.js` does not load `js/pexui/`. The firmware does not
ship the pane; the module image (or a file copy) puts `index.js` on
LittleFS at that path.

Stop (a real transition, not a second stop and not a fault) aborts the
module's DMA and removes its panes. The PIO claim stays. Unload and fault
abort DMA, release the PIO claim, and remove the panes. A second removal
emits nothing.

## Deviations from the request

- Pin setup is `pex_pio_pins` plus `pex_pio_pins_cfg_t`, not new fields on
  `pex_pio_cfg_t`. Existing modules keep the old struct size.
- Masks are GPIO numbers, GP0–GP31 only, not indexes into the claim.
- `pull_up_on_release` is included, so /CS and /RES can idle high.
- The RX ring uses RP2350 `TRIGGER_SELF` with a half-ring count, not
  `ENDLESS` and not a second chained channel. `ENDLESS` never raises the
  half-full IRQ. RP2040 re-arms the half count in the DMA IRQ.
- `head` is `uint32_t` and wraps at 2^32. A sample that spans a full ring
  or more under-counts. Drain before the ring fills. A 4096-word ring
  drained every 5–10 ms is the intended use.
- Half-full reuses `pex_pio_dma_listen`. There is no `pex_pio_dma_listen`
  `since` bump.
- There is no `PEX_EPERM`. Another module's id is `PEX_EEXIST` on register
  and `PEX_ENOENT` on unregister.
- UI is its own group (17, v1.0), not a PIO function. The op is `ui.list`.
- `on_stop` aborts DMA and drops panes. It does not release PIO claims.
- `addWindow` still has no extra context (request item 9).
- The entry path is only `js/pexui/<name>/index.js`.
- Titles reject control characters so the event JSON stays bounded.
- Schmitt trigger and slew were not added.
- The loader does not honour an ELF section alignment. Module RW stays
  8-byte aligned. A ring uses `pex_alloc_ex` (below).

## Tests

| check | result |
|---|---|
| `gen_host_api.py check` | api 1.0, 17 groups, 219 symbols, no collisions |
| `t_pio_res` (host fake of the claim, pins, and RX ring) | pass, 227 checks |
| `t_pex_ui` (pane table and `ui.list` JSON) | pass, 31 checks |
| `t_pex_mem_align` (pool alignment and which block a ring may use) | pass, 18 checks |
| `t_pex_host` (runtime, including `on_stop` and the pool) | pass, xip 24976/24976 |
| `web` `uihost.test.js` + `extensions.test.js` | 9 pass, 0 fail |

Not flashed and not run on a board. A Pico SDK build of
`configs/pico2w_defconfig` compiles `src/io/pio_port_pico.c`,
`src/pex/pex_gw_pio.c`, and `pex/runtime/pex_mem.c`, and it links. The host
fake covers the pin order (input, SIO latch 0, pull, then PIO) and the RX
head sample. The browser was not opened. Node checks the pane host,
including the default importer: one request for
`http://gw.local/js/pexui/pe128128/index.js`.

## pico2w RAM

`configs/pico2w_defconfig` is the Wi-Fi image for this board. With the Lua
arena at 100 KB the link failed: `region RAM overflowed` by 7684 bytes on
this branch, and by 5644 bytes on `dev` at `d184612`. The new static RAM
(the pane table, the pin masks, the RX ring state) is about 2 KB of that.

`CONFIG_LUA_HEAP_KB` is now 64, the same as the SD images. The PEX pool
stays 64 KB. A fresh SDK 2.3.0 build (`PICO_TOOLCHAIN_PATH` 15.2 Rel1,
`-DAPP_DEFCONFIG=configs/pico2w_defconfig`) links:

| | |
|---|---|
| `__end__` | `0x20078604` |
| `__HeapLimit` | `0x20080000` |
| heap gap (`__HeapLimit - __end__`) | **31228 bytes** |
| text / bss | 849744 / 477860 |

The project floor is 8192 bytes (`include/btstack_config.h`, and
`RAM_GAP_FLOOR` in `tools/run_tests.py`). This image is 23036 bytes above
that floor. The follow-up below adds 216 bytes of text. `__end__` and the
gap are unchanged. Tier 1 runs the build and fails the suite if the gap is under
8192: `tools/run_tests.py --tier 1`, step `build pico2w_defconfig`. Tier 0
does not build the firmware.

## Follow-ups

`web/js/uihost.js` passes the entry path (`js/pexui/<name>/index.js`) to
the importer. The default importer builds one absolute URL from that path.
An absolute URL is not wrapped again. A test sets `globalThis.__btgwUiImport`
and checks the URL the default importer requests. The page does not set
that hook.

A 16 KB ring does not go in `.bss`. The file format is initialised data
followed by bss, and the loader aligns the whole RW block to 8 bytes, so
`ALIGN(16384)` on a section still cannot put the ring on a 16 KB boundary
without a second 16 KB of padding inside the image. Instead, mem group 1.1:

```c
uint32_t *ring = pex_alloc_ex(16384, PEX_MEM_DMA | 16384);
```

`align` is one power of two from 8 to 32768. `PEX_MEM_DMA` with no
alignment is still 32 bytes. Any other bit returns NULL. The pointer is
16384-byte aligned. `pex_pio_dma_rx` accepts it when
`(pex_has(15) & 0xffff) >= 4` and the block belongs to the calling module.
Scratch, a runtime block, and another module's block are refused. The pool
may insert up to one alignment of padding in front of the block, so a
16 KB ring wants a free run of about 32 KB in the worst case. The pico2w
pool is 64 KB. Do not `pex_free` the ring while the DMA is running. Unload
aborts the DMA first, then frees the block. Stop aborts the DMA and leaves
the block allocated.
