/*
 * RP2040 flash map for dual-image OTA.
 *
 * The RP2040 XIP window does not translate, so a byte at flash offset N
 * executes at 0x10000000+N. Slot 0 and slot 1 are different link addresses.
 * The RP2350 boot-ROM map (CONFIG_OTA) and the ESP32-C5 IDF OTA are not this
 * layout. Numbers here are the one source the linker script, the bootloader,
 * the running image, and tools/rp2040_pack.py all follow.
 *
 * 2 MB:
 *   32 KB  second stage (boot2 + selector). State sectors occupy the last 8 KB.
 *   576 KB slot 0, linked at 0x10008000. The last 4 KB is the image trailer.
 *   576 KB slot 1, linked at 0x10098000. Same trailer rule.
 *   256 KB shared CYW43439 blob (wifi + CLM). Not inside either image.
 *   336 KB LittleFS
 *   256 KB PEX, still at 0x1BC000
 *   16 KB  BTstack NVM
 */
#ifndef OTA_RP2040_MAP_H
#define OTA_RP2040_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RP2040_FLASH_BYTES      0x00200000u
#define RP2040_XIP_BASE         0x10000000u

#define RP2040_BOOT_OFF         0x00000000u
#define RP2040_BOOT_BYTES       0x00008000u
#define RP2040_BOOT_CODE_BYTES  0x00006000u
#define RP2040_BOOT_STATE0      0x00006000u
#define RP2040_BOOT_STATE1      0x00007000u

#define RP2040_SLOT_BYTES       0x00090000u
#define RP2040_SLOT0_OFF        0x00008000u
#define RP2040_SLOT1_OFF        0x00098000u
#define RP2040_IMAGE_MAX        (RP2040_SLOT_BYTES - 4096u)
#define RP2040_TRAILER_SKIP     (RP2040_SLOT_BYTES - 4096u)

#define RP2040_CYW43_OFF        0x00128000u
#define RP2040_CYW43_BYTES      0x00040000u
#define RP2040_CYW43_WIFI_LEN   231077u
#define RP2040_CYW43_CLM_LEN    984u
#define RP2040_CYW43_BLOB_LEN   232408u

#define RP2040_FS_OFF           0x00168000u
#define RP2040_FS_BYTES         (336u * 1024u)
#define RP2040_PEX_OFF          0x001BC000u
#define RP2040_PEX_BYTES        (256u * 1024u)
#define RP2040_BT_OFF           0x001FC000u
#define RP2040_BT_BYTES         (16u * 1024u)

#define RP2040_BOOT_MAGIC       0x42323034u /* 'B204' little-endian */
#define RP2040_PENDING_NONE     0xFFFFFFFFu
#define RP2040_VER_MAGIC        0x42525632u /* 'BRV2' */
#define RP2040_TRAILER_MAGIC    0x42325452u /* 'B2TR' */
#define RP2040_TR_PRESENT       1u

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t active;     /* 0 or 1, the last confirmed slot */
    uint32_t pending;    /* 0, 1, or RP2040_PENDING_NONE */
    uint32_t tries;      /* remaining trial boots of pending */
    uint32_t crc;
} rp2040_boot_state_t;

typedef struct {
    uint32_t magic;
    uint32_t magic_not;
    uint16_t major;
    uint16_t minor;
} rp2040_ver_mark_t;

typedef struct {
    uint32_t magic;
    uint16_t major;
    uint16_t minor;
    uint32_t image_len;
    uint32_t flags;
    uint8_t sha256[32];
    uint8_t sig[64];
    uint32_t crc;
} rp2040_trailer_t;

_Static_assert(sizeof(rp2040_boot_state_t) == 24, "boot state packing");
_Static_assert(sizeof(rp2040_ver_mark_t) == 12, "version mark packing");
_Static_assert(sizeof(rp2040_trailer_t) == 116, "trailer packing");
_Static_assert(RP2040_BOOT_BYTES + (2u * RP2040_SLOT_BYTES) + RP2040_CYW43_BYTES
               + RP2040_FS_BYTES + RP2040_PEX_BYTES + RP2040_BT_BYTES == RP2040_FLASH_BYTES,
               "RP2040 OTA map is not 2 MB");
_Static_assert(RP2040_BOOT_OFF + RP2040_BOOT_BYTES == RP2040_SLOT0_OFF, "boot/slot0");
_Static_assert(RP2040_SLOT0_OFF + RP2040_SLOT_BYTES == RP2040_SLOT1_OFF, "slot0/slot1");
_Static_assert(RP2040_SLOT1_OFF + RP2040_SLOT_BYTES == RP2040_CYW43_OFF, "slot1/cyw43");
_Static_assert(RP2040_CYW43_OFF + RP2040_CYW43_BYTES == RP2040_FS_OFF, "cyw43/fs");
_Static_assert(RP2040_FS_OFF + RP2040_FS_BYTES == RP2040_PEX_OFF, "fs/pex");
_Static_assert(RP2040_PEX_OFF + RP2040_PEX_BYTES == RP2040_BT_OFF, "pex/bt");
_Static_assert(RP2040_BT_OFF + RP2040_BT_BYTES == RP2040_FLASH_BYTES, "bt/end");
_Static_assert(RP2040_CYW43_BLOB_LEN <= RP2040_CYW43_BYTES, "cyw43 blob exceeds its partition");
_Static_assert(RP2040_CYW43_BLOB_LEN == 232408u, "combined 43439 blob size drifted");
_Static_assert((RP2040_BOOT_STATE0 % 4096u) == 0 && (RP2040_BOOT_STATE1 % 4096u) == 0, "state sectors");
_Static_assert((RP2040_TRAILER_SKIP % 4096u) == 0, "trailer sector");
_Static_assert(RP2040_BOOT_CODE_BYTES == RP2040_BOOT_STATE0, "code must stop at the state sectors");

static inline uint32_t rp2040_slot_off(int which) {
    return which == 0 ? RP2040_SLOT0_OFF : RP2040_SLOT1_OFF;
}

/* Which slot to boot. ok[i] is the caller's image check (trailer, hash, vectors). */
static inline int rp2040_pick_slot(const rp2040_boot_state_t *st, const bool ok[2]) {
    if (st && st->pending <= 1u && st->tries > 0u && ok[st->pending]) {
        return (int)st->pending;
    }
    if (st && st->active <= 1u && ok[st->active]) {
        return (int)st->active;
    }
    if (ok[0]) { return 0; }
    if (ok[1]) { return 1; }
    return -1;
}

static inline bool rp2040_reset_in_slot(uint32_t reset, uint32_t slot_off, uint32_t image_len) {
    uint32_t addr = reset & ~1u;
    uint32_t base = RP2040_XIP_BASE + slot_off;
    if ((reset & 1u) == 0u) { return false; }
    if (image_len < 0x108u || image_len > RP2040_IMAGE_MAX) { return false; }
    return addr >= base + 0x100u && addr < base + image_len;
}

static inline bool rp2040_sp_ok(uint32_t sp) {
    return sp >= 0x20000000u && sp <= 0x20042000u && (sp & 3u) == 0u;
}

static inline bool rp2040_ver_newer(uint16_t major, uint16_t minor,
                                    uint16_t cur_major, uint16_t cur_minor) {
    return major > cur_major || (major == cur_major && minor > cur_minor);
}

#endif
