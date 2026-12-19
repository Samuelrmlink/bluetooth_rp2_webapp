# Over-the-air firmware updates

This firmware updates itself over the network with the **MCUmgr / SMP**
protocol, so the tooling is not ours: `smpmgr`, `mcumgr-client` and nRF
Connect Device Manager all drive it unchanged. Underneath there is **no
custom bootloader** — the RP2350 boot ROM does the slot selection. That
shapes everything below, so it is worth thirty seconds on the model before
the commands.

## The model

Flash holds **two application slots, A and B** (`partitions.json`). On the
RP2350 they hold **one compiled binary**. The linker places that image at
`0x10000000` (`linker/pico_flash_region.ld`). The boot ROM programs the QSPI
XIP controller — QMI address translation — so whichever slot it picked
appears at `0x10000000` and runs there. Slot A is stored at `0x010000` and
slot B at `0x0E8000`. Code in the running image sees its own slot at
`0x10000000`, so the firmware keeps the other slot's location as a storage
offset and reads it through the NOTRANSLATE alias (`src/ota/ota_slot.h`).

An RP2040 has no such translation. XIP is a straight map: flash offset N
executes at `0x10000000 + N`. Slot 0 and slot 1 are different addresses, so
each slot needs an image linked for that slot. Copying one image into the
other slot runs it at the wrong addresses. `CONFIG_OTA` stays the RP2350
boot ROM (`partitions.json`, family `rp2350-arm-s`) and Pico W defconfigs
leave it off. `CONFIG_OTA_RP2040` is a separate implementation, on
`picow_defconfig` only, because the RP2040 has no address map and no
RP2350 bootloader. The ESP32-C5 image is still the IDF project in
`esp32c5/`, which swaps `ota_0` and `ota_1`.

## RP2040 (`CONFIG_OTA_RP2040`)

`tools/build_rp2040_ota.sh` configures `build-picow-slot0` and
`build-picow-slot1` and packs `build-picow-slot0/btgw-provision.uf2`.
The first install is that UF2. Dragging a slot UF2 alone does not replace
the bootloader at the start of flash. The map, in `src/ota/rp2040_map.h`:

| Region | Flash |
|---|---|
| Second stage (SDK `boot2` plus the selector) | 32 KB at `0x000000`. Code is capped at 24 KB. Two boot-record sectors occupy the last 8 KB. |
| Slot 0, linked at `0x10008000` | 576 KB at `0x008000`. The last 4 KB is the trailer. |
| Slot 1, linked at `0x10098000` | 576 KB at `0x098000`. Same trailer rule. |
| Shared CYW43439 blob | 256 KB at `0x128000`. Not inside either image. |
| LittleFS | 336 KB at `0x168000`. |
| PEX | 256 KB at `0x1BC000`. |
| BTstack NVM | 16 KB at `0x1FC000`. |

`picow_classic`, `picow_eth`, and `picow_nohttp` do not set the symbol.
They keep the single-image map in [docs/flash-layout.md](docs/flash-layout.md).

The selector checks the trailer (magic, CRC, vectors, SHA-256) and does
not check the ECDSA signature. The running image checks the signature
before it writes the trailer. Upload does not change the boot record.
`image state-write` without confirm arms a trial; `os reset` writes
`pending` and `tries = 1`, then the selector decrements `tries` before the
jump. `image state-write --confirm` makes the running slot the permanent
one. A reboot before that confirm boots the previous slot. The SMP file
for slot 1 is `btgw.bin` with the same 64-byte signature the RP2350
release uses (`tools/ota_sign.py`). The factory image in the provision
UF2 is already confirmed in slot 0. Installing it over an older single-image
Pico W replaces the LittleFS that used to start at `0x100000`.

The RP2350 ROM picks the slot whose image carries the **higher version number**
(`pico_set_binary_version`), so **every update must have a larger version
than the one it replaces** or the ROM keeps running the old one.

An update is written into the slot that is **not** running, then the device
reboots into it with a *flash-update boot*. New images are built
**try-before-you-buy (TBYB)**: such an image boots *only* via that
flash-update path, and the ROM's own ~16.7 s watchdog reverts to the old
slot unless the new firmware **buys** itself after proving it runs. So a bad
update cannot brick the device — worst case it boots the new image once,
fails to buy, and the ROM falls back.

LittleFS (`cfg/`, `lua/`, web assets) is a third partition **shared by both
slots and never touched by an update**. The Wi-Fi firmware blob is its own
partition, flashed once and never OTA'd. After LittleFS comes the PEX
partition (256 KB, reserved for native modules) and BTstack's NVM; the whole
map, and the one-time migration that made room for PEX, are in
[docs/flash-layout.md](docs/flash-layout.md).

Three things must line up, and they are all checked by
`tools/run_tests.py`: `partitions.json`, `src/fs/fs.h`, and
`linker/pico_flash_region.ld`.

---

## One-time setup

### 1. The signing key (once per developer machine)

Updates are refused unless they carry a valid **ECDSA P-256 signature over
the image's SHA-256**, checked against a public key baked into the firmware.

```sh
tools/ota_keygen.py
```

This writes the **private** key to `~/.config/btgw/ota-signing.pem` (mode
0600, **outside the repository**, never uploaded to the device) and the
**public** key to `src/ota/ota_pubkey.h`, which *is* committed. Override the
private-key path with `BTGW_OTA_KEY=/path/to/key`.

Losing the private key means you can no longer sign updates that this
firmware will accept; recover by re-flashing over SWD (below), which
bypasses OTA entirely. Back it up like any credential. To rotate it, see the
header comment in `tools/ota_keygen.py`.

### 2. Provision the flash layout (once per board)

A fresh board has no partition table. Provisioning writes three regions —
the partition table, the firmware into slot A, and the Wi-Fi blob — and
leaves LittleFS alone. The firmware must be a **non-TBYB** build, because the
normal boot that follows provisioning won't run a try-before-you-buy image:

```sh
cmake -B build -DBTGW_TBYB=OFF          # (defconfig already sets CONFIG_OTA=y)
cmake --build build -j8
```

**Over SWD** (with a debug probe):

```sh
tools/provision.sh                       # writes PT + slot A + Wi-Fi blob, resets
```

**Over USB, no probe** — build a single drag-and-drop image:

```sh
tools/make_provision_uf2.sh              # -> build/btgw-provision.uf2
```

Hold BOOTSEL while plugging the board in, then copy `btgw-provision.uf2`
onto the `RP2350` drive (or `picotool load build/btgw-provision.uf2`). Its
blocks are absolute-addressed, and both scripts take those addresses from
`partitions.json`: the partition table at the start of flash (`0x10000000`),
the firmware at the start of Main A, and the blob at the start of the
partition whose family is `cyw43-firmware`. The radio finds the blob by that
partition. LittleFS is not written, so a reprovision keeps `cfg/`, `lua/`
and the web assets. (A board provisioned before the PEX partition gets the
new table this way; its LittleFS is then migrated by the firmware on the
next boot, through the SD card: [docs/flash-layout.md](docs/flash-layout.md).)

Confirm it came up:

```sh
python3 tools/wsapi.py ota.status
# {"slot":0,"active":"A","version":"1.NN.0", ... }
```

---

## Building an update

The version is `1.<minor>`, where **minor defaults to the git commit
count**, so every commit already bumps it. Build a **TBYB** image (the
default) and package it:

```sh
cmake -B build -DBTGW_TBYB=ON            # ON is the default; shown for clarity
cmake --build build -j8
tools/ota_release.py
# build/btgw-1.NN.smp.bin: <image bytes> + 64 signature bytes; image sha256 ...
```

`ota_release.py` calls `tools/ota_sign.py`, which signs `build/btgw.bin`
with the private key and appends the 64-byte signature. The result,
`build/btgw-<ver>.smp.bin`, is the file you upload — image followed by its
signature, nothing else.

To force a specific version (e.g. testing two updates without committing):

```sh
cmake -B build -DBTGW_TBYB=ON -DBTGW_VERSION_MINOR=99
```

---

## Applying an update

`smpmgr` is the reference client:

```sh
pipx install smpmgr        # or: pip install --user smpmgr
```

The same commands work over every IP path. Only the address changes. USB-NCM, Wi-Fi, and WireGuard all reach the SMP server on **UDP port 1337**:

| Transport | Address |
|---|---|
| USB-NCM (wired) | `192.168.8.1` |
| Local Wi-Fi (LAN) | the device's DHCP address, e.g. `192.168.1.162` |
| WireGuard (remote) | `10.255.255.23` |

UART is not an SMP transport, and neither is USB serial. `smpmgr --port` names a serial device on the PC. It does not select UDP 1337, and this firmware does not accept SMP there.

The flow, step by step (this is the sequence verified on the bench):

```sh
ADDR=192.168.8.1

# 1. Upload into the inactive slot. --format any is REQUIRED: the image is
#    not an MCUboot image, so smpmgr's default magic check would reject it.
smpmgr --ip $ADDR --mtu 1200 --timeout 10 image upload --format any \
    build/btgw-1.NN.smp.bin

# 2. Read the slots and copy the INACTIVE slot's hash (active:false).
smpmgr --ip $ADDR image state-read

# 3. Arm the new image for a test boot on the next reset.
smpmgr --ip $ADDR image state-write <hash-from-step-2>

# 4. Reboot into it (a flash-update boot).
smpmgr --ip $ADDR os reset

# 5. Verify the new image is up and REACHABLE, then commit it:
smpmgr --ip $ADDR image state-write --confirm
```

The new image boots **try-before-you-buy and does NOT commit itself.** It runs
"buy pending" indefinitely (it owns and feeds the watchdog), waiting for the
explicit `--confirm` in step 5. This is deliberate: the commit (a brief
interrupts-off flash write) is kept well clear of the boot-time radio storm,
and — more importantly — an image is only made permanent once you have
confirmed it is actually reachable. **Until you send step 5, any reboot
(a hang, a power-cycle, or `os reset`) reverts to the previous slot**, which
stays intact until the buy. So verify connectivity first (`ota.status`,
`wg.status`, a ping), *then* confirm. After step 5, `ota.status` shows the new
slot `bought:true` and `image state-read` shows it `confirmed`.

If the update broke networking, you simply never send step 5: power-cycle and
the device comes back on the old firmware. Recovering a wedged board still
needs a power-cycle, but you never lose the known-good slot.

Notes on the hash in step 3: use the hash `state-read` prints for the slot
you just uploaded (it is the SHA-256 of the whole release file). The device
accepts either that file hash or the image's own digest, so a client that
hashed `btgw.bin` alone works too. The signature is verified during
**upload**, when the last sector is written — an image with a bad or missing
signature never becomes bootable and step 3 refuses it with
`HASH_NOT_FOUND`.

`smpmgr … upgrade --format any <file>` bundles the upload + test + reset, but
it does NOT replace step 5: this firmware never auto-buys, so you still send
`image state-write --confirm` yourself once you've verified the new image is
reachable. The explicit sequence above is the one to use.

---

## Updating a board from before the PEX partition

Firmware from the PEX layout on can shrink LittleFS from 2032 KB to 1776 KB, by
copying it through the SD card and back ([docs/flash-layout.md](docs/flash-layout.md)).
That mover is `CONFIG_FS_MIGRATE`, off unless the image was built with it.
Over OTA, on an image that has it:

* the new image **does not migrate while it is unbought** (`sys.info`:
  `"migration":"migration pending: waiting for the OTA confirm ..."`): an
  unbought image reverts on any reboot, and the old firmware would format a
  migrated filesystem;
* after step 5 (`--confirm`) it **reboots by itself** 3 s later and migrates
  (needs the SD card; without one it stays on the old geometry, working, and
  says *pending: no SD card*);
* from then on **never roll back** to a pre-PEX image (see below): it would
  format LittleFS. The copy on the card (`sd:/.lfs-migrate/<n>/`) stays as a
  backup.

## Rolling back

Not to a firmware older than the PEX layout once a board has migrated
(`cfg/migrated.json` exists): such a firmware formats the smaller LittleFS.

If a freshly-bought update misbehaves, the previous version is still intact
in the other slot. Upload nothing — just arm and reboot into it:

```sh
smpmgr --ip $ADDR image state-read                       # find the old slot's hash
smpmgr --ip $ADDR image state-write <old-slot-hash>
smpmgr --ip $ADDR os reset
```

The absolute fallback, for a board you can reach physically, is SWD
(`tools/provision.sh` or `tools/debug.sh -c "program build/btgw.bin
0x10010000 verify reset"`) or BOOTSEL (hold the button, drag `build/btgw.uf2`
onto the `RP2350` drive). Both bypass OTA verification by design — that is
the person holding the board.

---

## Also on the same port (UDP 1337)

The SMP server carries three more groups, useful during and after an update:

- **`smpmgr … os echo hi`** — a liveness check that needs no application code.
- **`smpmgr … statistics list` / `statistics get <group>`** — `sys`, `radio`,
  `lwip_ip/udp/tcp/mem`, `lua`, `bt`, `ncm` counters as plain integers (the
  same numbers `sys.info` and `lua.stats` report).
- **`smpmgr … file download /lfs/<path> <local>` / `file upload`** — read and
  write LittleFS (`cfg/`, `lua/`, staged uploads) over the same protocol.
  Writes go one chunk at a time and are paced by the flash, not the network.

---

## WireGuard and reboots

The device has no clock, so it fabricates WireGuard's handshake timestamp
from a persisted boot counter (see `src/net/wg.c`). This keeps the tunnel
reconnecting immediately after a reboot — including the reboot an OTA
triggers — instead of being locked out for the length of the previous
uptime. The only assumption is that a single boot never runs longer than
~2.1 years continuously; if one somehow did, the recovery is to restart
WireGuard on the server (`wg-quick down/up`, or reboot the VPS), which clears
the peer timestamp it remembers. No device access needed.

## Two things to expect in practice

**A stalled upload is safe, and resumes.** Over a marginal link (a phone
hotspot ran at ~22 kB/s against ~115 kB/s on USB-NCM) the transfer sometimes
stops part-way and `image state-read` then shows the inactive slot still empty
(`0.0.0`). The running image is untouched -- nothing is armed until step 3 --
and the SMP image upload is offset-based, so simply **running the same upload
command again resumes it**. Bench runs completed on the second attempt every
time. Scripted deployments should retry the upload a few times before giving
up rather than treating the first stall as a failure.

**Confirm over LAN or WireGuard, not USB-NCM.** See below.

## Known limitation

The boot-health **buy** runs a flash operation that briefly stops servicing
USB, and on the bench that has been enough to drop the **USB-NCM** link right
after an update boot — the device keeps running, but you may lose the
`192.168.8.1` route until it re-enumerates. Prefer the **LAN or WireGuard**
address for confirming an update, or re-check with `ota.status` once the link
is back. Pacing USB across the buy is tracked work; it does not affect the
revert guarantee (an image that never buys is dropped by the ROM on its next
boot).

## ESP32-C5

The C5 image is `esp32c5/`, built with ESP-IDF, not with the Pico cmake.
`CONFIG_OTA` is still the RP2350 boot ROM. The C5 bootloader swaps two
application partitions, `ota_0` and `ota_1`, through the `otadata`
partition. Rollback is on, so a new image is pending until it is confirmed.

The release file is the same shape: the app binary with a 64-byte ECDSA
P-256 signature appended. Sign the ESP-IDF app image with the same key:

```sh
python3 tools/ota_release.py esp32c5/build/btgw-esp32c5.bin --out btgw-c5.smp.bin
```

Upload with `smpmgr image upload --format any`. The file starts with the ESP
image magic `0xE9`, not an MCUboot header. The commands are the RP2350 ones,
with one difference: the new image does not buy itself. `image state-write
--confirm` marks it valid and does not reboot. A reboot before that confirm
boots the previous slot. `state-write` also refuses an image whose
`esp_app_desc` version is not strictly newer. That string is `PROJECT_VER`
in `esp32c5/CMakeLists.txt`, currently `1.0.0`.

### ESP32-C6

The same project builds the ESP32-C6 image. The target picks the chip, the
image name (`btgw-esp32c6`), the board string, and the PEX arch (`c6`). Give
each chip its own build directory and sdkconfig so the two do not overwrite
each other:

```sh
cd esp32c5
idf.py -B build-esp32c6 -DIDF_TARGET=esp32c6 -DSDKCONFIG=build-esp32c6/sdkconfig build
idf.py -B build-esp32c6 -p /dev/ttyACM0 flash monitor
python3 ../tools/ota_release.py build-esp32c6/btgw-esp32c6.bin --out btgw-c6.smp.bin
```

Partitions, rollback, the signature, and the confirm step are the C5 ones.
Uploading a C5 file to a C6 fails at `esp_ota_end`, because the ESP image
header carries the chip id.

The image joins a station at boot (default SSID `mcusim`) and listens on
UDP 1337. It does not include the W5500, WireGuard, or the gateway LAN.

---

## BLE OTA, MCUboot Envelopes (nRF Connect), Delta Updates, and File Management

Both RP2350 and ESP32-C5/C6 expose MCUmgr / SMP over **Bluetooth LE** (GATT
SMP service `8D53DC1D-1DB7-4CD3-868B-8A527460AA84`, controlled by `ble_smp` and
the BLE discovery policy) in addition to UDP port 1337.

The firmware accepts **four image formats** seamlessly at upload offset 0:

1. **Legacy raw signed image**: `image.bin || sig(64)` (`*.smp.bin`, works on all firmware versions including older boards).
2. **MCUboot-wrapped full image**: `MCUboot hdr(32) || image.bin || sig(64) || TLV(SHA256)` — standalone full image for **nRF Connect / Device Manager** (no base image required).
3. **MCUboot-wrapped `BTGD` delta**: `MCUboot hdr(32) || BTGD delta || TLV(SHA256)` — tiny sparse-extent diff (`COPY` + RLE-0 `PATCH` + `LITERAL`) for **nRF Connect / Device Manager** and `tools/ota_delta.py`.
4. **Raw `BTGD` delta**: unwrapped `BTGD` stream.

Every image — full or reconstructed delta — is verified against the baked-in
ECDSA P-256 public key (`src/ota/ota_pubkey.h`) before it becomes bootable.

### Building a full OTA image for nRF Connect (no base image needed)

When you want to update a board from a phone using **nRF Connect** or **nRF
Connect Device Manager** and do not have the board's currently-installed image
on hand, build a **standalone full image** wrapped in a standard MCUboot v1
envelope (`0x96f3b83d` header + `IMAGE_TLV_SHA256` trailer):

```sh
# Option A: sign and wrap directly with ota_release.py --mcuboot
# ESP32-C6 / ESP32-C5:
python3 tools/ota_release.py esp32c5/build-xiao-c6/btgw-esp32c6.bin \
    --mcuboot --out btgw-c6-1.0.27.mcuboot.bin

# RP2350:
python3 tools/ota_release.py build-ws-ota/btgw.bin \
    --mcuboot --out btgw-rp2350-1.390.mcuboot.bin

# Option B: wrap an existing raw .bin or already-signed .smp.bin with ota_delta.py wrap
python3 tools/ota_delta.py wrap esp32c5/build-xiao-c6/btgw-esp32c6.bin \
    --version 1.0.27 -o btgw-c6-1.0.27.mcuboot.bin
```

Both commands also store the canonical signed image in the local cache
(`~/.cache/btgw/releases/`) so future updates from this version can be delta-patched.

To flash with **nRF Connect / Device Manager** (iOS or Android):
1. Connect to the board over BLE and open the **DFU / Image** tab.
2. Select `btgw-*.mcuboot.bin` (either a full `.mcuboot.bin` or a `.delta.bin` below).
3. Choose **Test and Confirm** (or **Test Only**, then manually confirm after reboot).
   Unmodified nRF Connect reads the MCUboot version and `IMAGE_TLV_SHA256` hash,
   uploads the file, arms the inactive slot, resets, and confirms automatically.

> Note: MCUboot-wrapped images require a board already running firmware with
> MCUboot/delta support. To upgrade an older board that predates MCUboot
> envelope support, use `tools/ota_delta.py ota` (which detects legacy firmware
> automatically and falls back to the raw `.smp.bin` format) or `smpmgr --format any`.

### Building an offline delta image for nRF Connect

When you have the board's current image (`old.smp.bin` or `old.bin`), you can
produce a small MCUboot-wrapped `.delta.bin` (typically **0.02–7%** of the full
1.5 MB image, cutting BLE transfer time from ~2 minutes to **< 10 seconds**):

```sh
# ESP32-C5 / ESP32-C6:
python3 tools/ota_delta.py diff --firmware --version 1.0.27 \
    old-1.0.26.smp.bin esp32c5/build-xiao-c6/btgw-esp32c6.bin \
    -o update-26-to-27.delta.bin

# RP2350 (passes --rp2350 so mutable TBYB sector 0 is never referenced as base):
python3 tools/ota_delta.py diff --firmware --rp2350 --version 1.391 \
    btgw-1.390.smp.bin build-ws-ota/btgw.bin \
    -o update-390-to-391.delta.bin
```

Before erasing the inactive slot, the device verifies `base_sha256` against the
currently running slot; uploading a delta generated against the wrong base is
rejected immediately without touching either slot.

### Automated OTA over BLE or UDP (`tools/ota_delta.py ota`)

`tools/ota_delta.py ota` handles caching, delta generation, upload with resume,
arming, reset, and confirmation in one command. **Delta is the default**; pass
`--full` to force a full upload:

```sh
# Over BLE (delta by default if active slot is in ~/.cache/btgw/releases/):
python3 tools/ota_delta.py ota --ble A0:F2:62:77:F3:92 esp32c5/build-xiao-c6/btgw-esp32c6.bin

# Over UDP (LAN / USB-NCM / WireGuard):
python3 tools/ota_delta.py ota --ip 192.168.1.205 esp32c5/build-xiao-c6/btgw-esp32c6.bin

# Force a full upload (skips delta generation):
python3 tools/ota_delta.py ota --ble A0:F2:62:77:F3:92 --full esp32c5/build-xiao-c6/btgw-esp32c6.bin

# Pre-seed the local release cache with an existing image:
python3 tools/ota_delta.py cache-add old-1.0.26.smp.bin
```

If the target board runs older firmware that does not implement `delta_info`
(Group 1, ID 7) or rejects MCUboot/BTGD headers, `ota_delta.py` automatically
falls back to uploading the raw legacy `image.bin || sig(64)` full image.

### Bidirectional BLE / UDP File Management & Delta File / PEX Upload

MCUmgr Group 8 (`fs_mgmt`) is supported on both RP2 and ESP32 over BLE and UDP,
with full bidirectional transfer plus directory listing, hashing, deletion, and
atomic `BTGD` delta patching for LittleFS files and `pex/*.pex` modules:

```sh
# Browse, inspect, and hash remote files over BLE (or --ip <addr> for UDP):
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 ls
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 ls pex
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 stat pex/ble_periph_demo.c6.pex
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 hash pex/ble_periph_demo.c6.pex --type sha256

# Download a file (also caches it in ~/.cache/btgw/files/ for future delta uploads):
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 get pex/ble_periph_demo.c6.pex ./local.pex

# Upload a regular file (delta by default; skips with 0 B if SHA-256 already matches):
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 put web-dist/pack.json.gz pack.json.gz

# Upload a PEX module (full transfer by default since .pex files are compact;
# pass --delta to opt in to delta patching for a larger module):
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 put build/pex/my_mod.c6.pex pex/my_mod.c6.pex
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 put --delta build/pex/swd_rp2350.c6.pex pex/swd_rp2350.c6.pex

# Force full file upload on a non-PEX file (skip delta):
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 put --full web-dist/pack.json.gz pack.json.gz

# Delete a remote file or empty directory:
python3 tools/ota_delta.py fs --ble A0:F2:62:77:F3:92 rm pex/old_mod.c6.pex
```

Delta file uploads reconstruct into a temporary sibling file, verify
`SHA-256(output) == new_sha256`, and swap over the destination atomically via
LittleFS `lfs_rename` — so a dropped BLE link or mismatched base never corrupts
an existing file or running PEX module.

### BLE-WS (Nordic UART) — Managing PEX Modules & Streaming Data Over BLE

Both RP2 and ESP32-C5/C6 also expose the standard **Nordic UART Service (NUS)**
(`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`, RX `...0002`, TX `...0003`) carrying
plain newline-delimited (`\n`) `/ws` JSON-RPC frames (`ble_ws`, enabled by
default whenever BLE peripheral mode is active; toggleable via
`bt.discoverable` `{"ble_ws": true|false}`).

Use `tools/wsapi.py --ble <MAC/NAME>` for full PEX management, custom PEX RPCs,
and live asynchronous `{"evt":...}` event streaming over BLE (no Wi-Fi needed):

```sh
# Inspect system & PEX state over BLE:
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 sys.info
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 pex.list

# Load, start, call, stop, and unload PEX modules over BLE:
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 pex.load '{"path":"pex/hello.c6.pex"}'
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 pex.call '{"name":"hello","fn":"hello_answer"}'
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 pex.unload '{"name":"hello"}'

# Call any PEX-registered bus op & stream live async events over NUS TX:
python3 tools/wsapi.py --ble A0:F2:62:77:F3:92 scan.start '{"duration_ms":3000}' --listen 4
```

You can also connect with any standard BLE UART app (nRF Connect, Serial
Bluetooth Terminal, or Web Bluetooth) and send/receive newline-terminated JSON
frames directly. Periodic 1 Hz `tel.sample` frames are filtered out on BLE to
save bandwidth while all RPC replies and `pex_bus_emit` / `scan.*` / GATT
events stream immediately.


