# Flash layout and the LittleFS migration

The gateway's flash is a 4 MB W25Q32 on the Pico 2 W. Four copies of the map
must agree, and `tools/run_tests.py` ("OTA flash layout is consistent")
checks them against each other: `partitions.json` (what the boot ROM reads),
`src/fs/fs.h` (`FS_FLASH_OFF`, `FS_SIZE`, `FS_PEX_OFF`, `FS_PEX_SIZE`,
`FS_BT_TAIL`), `linker/pico_flash_region.ld` (one slot) and `fs.c`.
`tools/provision.sh` and `tools/make_provision_uf2.sh` do not keep a fifth
copy. They read Main A's start and the `cyw43-firmware` partition from
`partitions.json`. The same suite fails if those scripts stop doing that.

## The map

| Offset | Size | What | Notes |
|---|---|---|---|
| `0x000000` | 64 KB | partition table | unpartitioned; `tools/provision.sh` writes it |
| `0x010000` | 1024 KB | Main A | firmware slot (`rp2350-arm-s`); executes at `0x10000000` |
| `0x110000` | 1024 KB | Main B | same linked image as A; OTA writes the inactive one |
| `0x210000` | 256 KB | Wi-Fi Firmware | CYW43 blob, provisioned once, never OTA'd |
| `0x250000` | **1200 KB** | LittleFS | `cfg/`, `lua/`, web assets. 300 blocks |
| `0x37C000` | **512 KB** | **PEX** | native modules, executed in place ([pex-format.md](pex-format.md) 6.1). Id `0x7065780000000000` ("pex"), family `data` |
| `0x3FC000` | 16 KB | BTstack NVM | bonds + LE device DB; unpartitioned, never touched |

On the RP2350 the QSPI XIP controller maps either Main slot onto
`0x10000000`, which is the only address the image is linked at. The same
bytes boot from A or from B. An RP2040 XIP window does not translate, so
the same layout there would be two images: one linked for slot A's
addresses and one linked for slot B's. This table is the RP2350 map.
[OTA.md](../OTA.md) has the boot rule.

The bench board is already on the table above. This image mounts the 1200 KiB
volume at `0x250000`. The earlier shrink,
from 2032 KiB at `0x200000` down to 1776 KiB, is what the rest of this page
describes. It has finished on that board (`cfg/migrated.json`).

```json
"fs": {"kb": 1200, "layout_kb": 1200, "migration": "done",
       "pex": {"offset": 3653632, "size": 524288, "state": "reserved"}}
```

`kb` is the geometry actually mounted (2032 while a migration is pending),
`migration` is `none` (a filesystem formatted in the new layout), `done`
(migrated, `cfg/migrated.json` present), `migrated this boot: ...`, or
`migration pending: <why>`. PEX `state` is `inside the old LittleFS until it
migrates` while the old geometry is still mounted.

## The PEX partition

Native PEX modules are installed into and executed from their own dedicated
flash partition outside LittleFS (`FS_PEX_OFF` / `FS_PEX_SIZE` in
`src/fs/fs.h`): 512 KiB at `0x37C000` on the 4 MB Pico 2 W, 1024 KiB at
`0xEFC000` on the 16 MB Fruit Jam, and 256–752 KiB on 2 MB Pico W builds.
Keeping modules in a separate raw partition:

- **Preserves LittleFS** for `cfg/`, Lua scripts, and web assets.
- **Executes in place (XIP)** on RP2350 and RP2040 so module `.text` and
  `.rodata` run directly from flash instead of consuming SRAM/PSRAM from the
  PEX pool (only `.data`/`.bss` and dynamic allocations use the pool).

On RP2350, QMI `ATRANS0` maps the active Main A/B slot onto `0x10000000`, so
`src/pex/pex_gw_xip.c` maps the PEX partition for cached execution through QMI
**`ATRANS1` at `0x10400000`** (`XIP_BASE + 0x400000`) while reading/verifying
through the untranslated alias (`XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE +
FS_PEX_OFF`). On RP2040 there is no address translation, so PEX executes
directly at `XIP_BASE + FS_PEX_OFF`. Inside the partition (`pex/runtime/pex_xip.c`),
sectors 0 and 1 hold a dual copy-on-write index (`PXI1`, up to 32 modules,
CRC-32 + sequence number) so power loss leaves the previous index intact;
sectors 2 onward store `.pex` binaries on 4 KiB boundaries.

### Updating, compaction, and execution pauses

Every install, replacement, uninstall, or compaction (`pex.compact`) performs
4 KiB sector erases and 256-byte page programs on QSPI flash via
`flash_range_erase()` / `flash_range_program()` inside `flash_safe_execute()`:

- **Brief XIP pauses:** Because flash programming disables QMI XIP (both flash
  CS0 and PSRAM CS1), `flash_safe_execute()` parks Core 1 and disables
  interrupts on Core 0 for each erase/program operation, briefly pausing
  execution across both cores. Source buffers outside internal SRAM (such as a
  PSRAM-backed PEX pool) are bounced through a 256-byte SRAM buffer; afterward
  the SDK flushes the XIP cache and `pex_gw_xip_window()` restores `ATRANS1`.
  The watchdog is fed per operation (a full compaction takes several seconds).
  Re-installing an identical build (`build_id` + CRC-32) skips flash writes.
- **Running modules stay locked:** Replacing (`pex.install`) or uninstalling
  (`pex.uninstall`) a module that is currently loaded from its XIP copy fails
  with `PEX_EBUSY` — stop and unload it first (`pex.stop`, `pex.unload`).
- **Copy-then-commit & compaction:** A replacement writes the new image into
  free sectors and verifies it in place before committing the alternate index
  sector and dropping the old entry. Uninstalling only commits a new index
  sector; uncovered sectors become free immediately. `pex.compact` slides
  non-running installed modules down toward sector 2 to coalesce free space
  (re-relocating Model A modules and journaling overlapping moves in the index
  header against power loss) while **actively loaded XIP modules stay pinned in
  place**.

### Staging `.pex` files: MicroSD (preferred) vs LittleFS

Raw `.pex` binaries do not need to live on LittleFS:

- **MicroSD (`sd:/pex/`, shown as `sd/pex/`) is preferred** whenever a card is
  present — it avoids consuming limited LittleFS blocks and reduces wear on
  internal QSPI flash. `pex.install {"path":"sd:/pex/<mod>.m33.pex"}` streams
  chunks directly from the SD worker into flash without buffering the whole
  file in RAM.
- **Direct HTTP install (`POST /api/pex/install`)** streams a `.pex` straight
  into the PEX partition without staging a file on LittleFS or SD at all.
- **LittleFS (`lfs:/pex/`)** is the fallback cache when no SD card is attached
  (or for small self-contained setups). Once a module is installed in the PEX
  partition, the staged `.pex` file is no longer required at runtime.

See [pex-api-guide.md](pex-api-guide.md) for `pex.install`, `pex.load` (XIP vs
RAM/PSRAM), and `pex.compact` usage.

## Why a migration is needed at all

littlefs cannot shrink a filesystem, and refuses (`LFS_ERR_INVAL`) to mount
one whose superblock block count differs from its configuration. The
firmware used to **format on any mount error**, so simply shipping a smaller
`FS_SIZE` would have wiped `cfg/` -- Wi-Fi, Ethernet and the WireGuard keys,
the only way to reach a remote gateway -- on the first boot.

So `fs_init()` now mounts a mismatching filesystem **as found** (block count
taken from the superblock, bounded by the old region). The move itself is
`CONFIG_FS_MIGRATE` (`src/fs/fs_migrate.c`), which defaults to **n**. A
normal image does not link it. An old geometry still mounts, `sys.info` and
the root of `/api/fs` say `migration pending: not in this build`, and the
PEX partition stays inside that filesystem so nothing is written over it.
Set the option (it needs `CONFIG_SD`) for the one boot that copies through
the card, **before** any configuration is read, so Wi-Fi, Ethernet and
WireGuard come up from the restored files.

**Firmware older than this layout formats a migrated filesystem** (it sees
444 blocks where it expects 508, fails to mount, formats). Never boot a
pre-PEX image on a migrated board -- any build without this change (its
`sys.info` has no `"fs"` object; 1.187 and older on feature/lua-net-fs, every
dev build so far) -- not by OTA rollback, not by arming the old slot. See
"OTA" below.

## The migration

Runs when the mounted filesystem is larger than `FS_SIZE`, or when a
migration was cut short (`.migrating` in the root of LittleFS, or an empty
filesystem with a matching state on the card).

1. **Checks, nothing written yet.** The files must fit the new size (blocks in
   use + 8 <= 444); the SD card must be there (5 s to mount) and have room
   (all bytes + 128 KB per file + 1 MB). Any failure: *pending*.
2. **Copy.** State file `sd:/.lfs-migrate/state` says `copying`, run `<n>`.
   Every file (all folders, recursively, `cfg/` included) is copied to
   `sd:/.lfs-migrate/<n>/f/<index>`, then **read back from the card** and
   checked (size + CRC-32 against what was read from flash). Paths, sizes and
   CRCs go into `sd:/.lfs-migrate/<n>/manifest` (text: `D <path>`,
   `F <index> <size> <crc32> <path>`, and a final `E <entries> <crc32>` over
   every line before it). Numbered files sidestep FAT's case-insensitivity,
   its name rules and the job path limit. `cfg/` is also kept in RAM. The
   manifest is read back and checked too. Any failure: *pending*, nothing
   formatted.
3. **Point of no return.** State `formatting` (with the run, the counts, the
   board's unique id, an attempt counter). From now on the old filesystem is
   never trusted again: every boot restores from the card until a restore has
   been verified.
4. **Format** LittleFS with 444 blocks; the first thing written is `.migrating`
   in its root (an in-progress note no API can reach).
5. **Restore `cfg/` first**, then everything else, from the card. Each file
   is checked as it is read from the card (CRC against the manifest; a misread
   is retried) and **read back from flash** and checked again. A failed pass
   is retried once from a fresh format. If it still fails, `cfg/` is written
   back from RAM (and verified), the board runs, and the next boot retries
   (at most 3 boots; then *pending: restore by hand*).
6. **Finish.** State `done`, then `cfg/migrated.json`
   (`{"from_kb":2032,"to_kb":1776,"entries":..,"files":..,"bytes":..,"run":..,"sd":".lfs-migrate/<n>","ms":..}`),
   then `.migrating` is removed. The copy on the card is kept as a
   backup; delete `sd:/.lfs-migrate/` by hand when no longer wanted.

Everything runs in the boot path with the watchdog fed (every SD job, every
4 KB of flash I/O) and the SD storage worker driven from there (`sd_poll`),
so card I/O stays in the worker as everywhere else. The network is not up
yet; RTT shows progress (`migrate: ...` lines). In mcusim the real gateway's
filesystem (193 files, 30 folders, 680 KB) migrates in ~30 s of device time.

### Failure handling

| What | Result |
|---|---|
| no SD card / card does not mount within 5 s | *pending: no SD card*; old geometry mounted, board fully working |
| card identifies but every read fails (e.g. a data line not driven) | *pending: SD card present but not readable (see /api/sd)*; RTT says which line (`sdio: CRC error ...; DAT3 high`) |
| card too small | *pending: SD card full (needs N KB free)* |
| a write, close or read-back fails during the copy, card pulled | *pending: SD copy failed: ...; nothing formatted* |
| files would not fit 1776 KB | *pending: files need N KB ...* |
| try-before-you-buy image not bought yet | *pending: waiting for the OTA confirm*; after the confirm the board reboots by itself (3 s) and migrates |
| power loss during the copy | next boot copies again (same run) |
| power loss after `formatting`, during the format or the restore | next boot sees the state (old geometry still mounting, an empty filesystem, or `.migrating`) and restores from the card again |
| power loss after `done` | the marker or `.migrating` says how far; it finishes or verifies again |
| card unreadable after the format | `cfg/` from RAM (this boot) or restored first (later boots); *pending: restore incomplete* |
| a state file from another board on the card | ignored (board id), a new run |

*Pending* is reported in `sys.info` (`fs.migration`), on `GET /api/fs/`
(`"migration":"..."`) and over RTT, and is retried on every boot.

A build without `CONFIG_SD` never migrates (*pending: no SD card support in
this build*) and keeps the old geometry.

## OTA and the migration

OTA carries the new firmware but **not** the new partition table (the ROM's
table is only rewritten over SWD/BOOTSEL, `tools/provision.sh`). That is
fine: the firmware places LittleFS and PEX by `fs.h`, not by the table, and
the migration needs only the card. On a board updated over OTA:

* The new image boots try-before-you-buy and **does not migrate** while it
  is unbought: until the confirm, any reboot goes back to the old firmware,
  which would format a migrated filesystem. It reports *pending: waiting for
  the OTA confirm*.
* After `smpmgr ... image state-write --confirm`, it reboots by itself and
  migrates (card required).
* Afterwards the other slot still holds the old firmware: **do not roll back
  to it** (it would format LittleFS; the card's copy would still be there to
  restore by hand from `sd:/.lfs-migrate/<n>/`).

## First board: over SWD with the debugger

The plan in [pex-format.md](pex-format.md) section 14: flash the new partition
table and a non-TBYB build into slot A over SWD (`tools/provision.sh`, which
leaves LittleFS and the BTstack NVM alone), watch the migration over RTT,
check WireGuard. Take a raw flash dump first (`dump_image`), and put the
SD card in.

## Testing

`test/sim/lfs_migrate.py` runs it all in mcusim against an image made by the
old firmware: the happy path (every file byte-identical, `cfg/` identical,
config read after the migration, Wi-Fi joined and WireGuard configured from
the restored files, PEX in `sys.info`), no card (then a card), a full card,
failing writes, a pulled card, power cuts at eight points through the
migration, two cuts in a row, and an unbought TBYB image. Its host tools
`test/sim/lfs_tool.c` and `test/sim/sd_tool.c` read and write LittleFS and
FAT/exFAT images with the firmware's own littlefs and FatFs.

## Pico W (2 MB)

`configs/picow_*_defconfig` does not use the 4 MB table. There is no
RP2350 partition table. `picow_classic`, `picow_eth`, and `picow_nohttp`
are one image: `boot2` and the embedded CYW43439 blob sit in the firmware
region (`linker/pico_w_flash_region.ld`, 1024 KiB at `0x10000000`). The
last 16 KiB is still BTstack's NVM. CMake picks the LittleFS/PEX split
from `CONFIG_NET_HTTP_SERVER`:

| | HTTP on | HTTP off (`picow_nohttp_defconfig`) |
|---|---|---|
| LittleFS | 752 KiB at `0x100000` | 256 KiB at `0x100000` |
| PEX | 256 KiB at `0x1BC000` | 752 KiB at `0x140000` |

The HTTP images need the larger volume for the web tree (about 386 KiB
gzipped). One file is capped at 256 KiB with HTTP and 64 KiB without.
`src/fs/fs.h` keeps the 4 MB numbers as the defaults; the Pico W build
passes its own `FS_*` on the command line. `tools/run_tests.py` checks
both splits against the linker script and a 2 MB total.

### `picow_defconfig` slot pair

`CONFIG_OTA_RP2040` replaces that single image with a second-stage
bootloader and two static slots. The RP2040 cannot remap a slot onto
`0x10000000`, so slot 0 is linked at `0x10008000` and slot 1 at
`0x10098000`. `tools/build_rp2040_ota.sh` builds both. The Wi-Fi firmware
is one shared blob, not a copy inside each image. LittleFS shrinks so the
two slots fit. PEX stays 256 KiB at `0x1BC000`. BTstack NVM stays the last
16 KiB.

| Region | Offset | Size |
|---|---|---|
| Bootloader (`boot2` plus the selector; state in the last 8 KB) | `0x000000` | 32 KiB |
| Slot 0 (last 4 KB is the trailer) | `0x008000` | 576 KiB |
| Slot 1 (last 4 KB is the trailer) | `0x098000` | 576 KiB |
| CYW43439 blob | `0x128000` | 256 KiB |
| LittleFS | `0x168000` | 336 KiB |
| PEX | `0x1BC000` | 256 KiB |
| BTstack NVM | `0x1FC000` | 16 KiB |

The first provision is `build-picow-slot0/btgw-provision.uf2`. It overlaps
the old LittleFS, which used to start at `0x100000`. The other three Pico
W defconfigs do not use this table.

## Larger-flash boards

### Adafruit Fruit Jam (16 MB RP2350B)

`CONFIG_BOARD_FRUIT_JAM` uses `partitions_fruit_jam.json` and overrides
`FS_FLASH_OFF`, `FS_REGION_SIZE`, `FS_PEX_SIZE`, and `FS_FILE_MAX` (2 MiB) in
`CMakeLists.txt` (there is no CYW43439 Wi-Fi blob on flash):

| Offset | Size | What | Notes |
|---|---|---|---|
| `0x000000` | 64 KiB | partition table | unpartitioned |
| `0x010000` | 1536 KiB | Main A | firmware slot; executes at `0x10000000` |
| `0x190000` | 1536 KiB | Main B | same linked image as A (QMI ATRANS0) |
| `0x310000` | **12208 KiB** | LittleFS | `cfg/`, `lua/`, web assets. 3052 blocks |
| `0xEFC000` | **1024 KiB** | **PEX** | native XIP modules (`ATRANS1` @ `0x10400000`). Id `0x7065780000000000` |
| `0xFFC000` | 16 KiB | BTstack NVM | bonds + LE device DB; unpartitioned |

### Adafruit Feather RP2040 USB Host (8 MB)

`CONFIG_BOARD_FEATHER_RP2040_USBH` is a single RP2040 image with 1024 KiB
firmware (`0x000000`), 6640 KiB LittleFS (`0x100000`), **512 KiB PEX**
(`0x77C000`, executed at `XIP_BASE + 0x77C000`), and 16 KiB BTstack NVM
(`0x7FC000`).
