/* RP2040 slot driver. Same calls as ota/ota_slot.h. Flash offsets are real
 * XIP addresses: there is no QMI translation and no boot-ROM buy. Confirm
 * writes the boot record. A trial boot writes pending and tries, then resets
 * through the watchdog. The second stage decrements tries before it jumps. */
#include "ota/rp2040_slot.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "launch.h"
#include "ota/rp2040_logic.h"
#include "pico/flash.h"
#include "pico/stdlib.h"

#if CONFIG_RADIO_CYW43
#include "pico/cyw43_arch.h"
#endif

#ifndef BTGW_VERSION_MAJOR
#define BTGW_VERSION_MAJOR 1
#endif
#ifndef BTGW_VERSION_MINOR
#define BTGW_VERSION_MINOR 0
#endif

const rp2040_ver_mark_t btgw_rp2040_ver __attribute__((used, aligned(4))) = {
    .magic = RP2040_VER_MAGIC,
    .magic_not = ~RP2040_VER_MAGIC,
    .major = BTGW_VERSION_MAJOR,
    .minor = BTGW_VERSION_MINOR,
};

static rp2040_boot_state_t g_state = { .pending = RP2040_PENDING_NONE };
static bool g_have_state;
static bool g_bought;

typedef struct { bool erase; uint32_t off; const uint8_t *page; } fop_t;

static void do_fop(void *p) {
    fop_t *f = p;
    if (f->erase) {
        flash_range_erase(f->off, 4096);
    } else {
        flash_range_program(f->off, f->page, 256);
    }
}

static int fop(bool erase, uint32_t off, const uint8_t *page) {
    fop_t f = { .erase = erase, .off = off, .page = page };
    int rc = flash_safe_execute(do_fop, &f, 2000);
    return rc == PICO_OK ? 0 : rc;
}

static int flash_erase_abs(uint32_t off) { return fop(true, off, NULL); }
static int flash_prog_abs(uint32_t off, const uint8_t page[256]) { return fop(false, off, page); }

static void load_state(void) {
    const rp2040_boot_state_t *a =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE0);
    const rp2040_boot_state_t *b =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE1);
    const rp2040_boot_state_t *c = rp2040_state_choose(a, b);
    if (c) {
        g_state = *c;
        g_have_state = true;
        return;
    }
    memset(&g_state, 0, sizeof g_state);
    g_state.pending = RP2040_PENDING_NONE;
    g_state.seq = 1;
    g_have_state = false;
}

static int store_state(rp2040_boot_state_t next) {
    const rp2040_boot_state_t *a =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE0);
    const rp2040_boot_state_t *b =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE1);
    next.seq = g_state.seq + 1u;
    rp2040_state_seal(&next);
    uint32_t off = rp2040_state_dest(a, b) ? RP2040_BOOT_STATE1 : RP2040_BOOT_STATE0;
    uint8_t page[256];
    memset(page, 0xff, sizeof page);
    memcpy(page, &next, sizeof next);
    watchdog_update();
    if (flash_erase_abs(off) || flash_prog_abs(off, page)) {
        return -1;
    }
    g_state = next;
    g_have_state = true;
    return 0;
}

void ota_slot_init(void) {
    /* A used+referenced object survives --gc-sections. The packer finds it. */
    __asm volatile("" :: "r"(&btgw_rp2040_ver));
    load_state();
    int me = ota_slot_active();
    char ver[32];
    if (btgw_rp2040_ver.major >= 256u) {
        snprintf(ver, sizeof ver, "%u.%u.%u",
                 (unsigned)(btgw_rp2040_ver.major >> 8),
                 (unsigned)(btgw_rp2040_ver.major & 0xffu),
                 (unsigned)btgw_rp2040_ver.minor);
    } else {
        snprintf(ver, sizeof ver, "%u.%u.0",
                 (unsigned)btgw_rp2040_ver.major,
                 (unsigned)btgw_rp2040_ver.minor);
    }
    printf("ota: rp2040 slot %d version %s active %lu pending %lu tries %lu\n",
           me, ver,
           (unsigned long)g_state.active, (unsigned long)g_state.pending,
           (unsigned long)g_state.tries);
}

int ota_slot_active(void) {
    uint32_t off = (uint32_t)((uintptr_t)ota_slot_active - RP2040_XIP_BASE);
    if (off >= RP2040_SLOT0_OFF && off < RP2040_SLOT0_OFF + RP2040_SLOT_BYTES) {
        return 0;
    }
    if (off >= RP2040_SLOT1_OFF && off < RP2040_SLOT1_OFF + RP2040_SLOT_BYTES) {
        return 1;
    }
    return -1;
}

bool ota_slot_get(int which, ota_part_t *out) {
    if (which < 0 || which > 1 || !out) {
        return false;
    }
    out->start = rp2040_slot_off(which);
    out->size = RP2040_IMAGE_MAX;
    return true;
}

const uint8_t *ota_slot_bytes(int which) {
    if (which < 0 || which > 1) {
        return NULL;
    }
    return (const uint8_t *)(RP2040_XIP_BASE + rp2040_slot_off(which));
}

uint8_t ota_boot_type(void) { return ota_buy_pending() ? 1u : 0u; }

bool ota_buy_pending(void) {
    int me = ota_slot_active();
    return g_have_state && me >= 0 && g_state.pending == (uint32_t)me;
}

bool ota_bought(void) { return g_bought; }

static uint8_t s_work_buf[4096] __attribute__((aligned(4)));
uint8_t *ota_slot_work_buf(void) { return s_work_buf; }
void ota_reserve_buy_buf(void) { /* no ROM work area on RP2040 */ }

int ota_buy(void) {
    if (!ota_buy_pending()) {
        return 0;
    }
    return rp2040_confirm_running();
}

bool rp2040_slot_read_trailer(int which, rp2040_trailer_t *out) {
    const uint8_t *b = ota_slot_bytes(which);
    if (!b) {
        return false;
    }
    rp2040_trailer_t t;
    memcpy(&t, b + RP2040_TRAILER_SKIP, sizeof t);
    if (!rp2040_trailer_ok(&t)) {
        return false;
    }
    if (out) {
        *out = t;
    }
    return true;
}

int rp2040_slot_write_trailer(int which, const rp2040_trailer_t *t) {
    if (which < 0 || which > 1 || !t) {
        return -1;
    }
    uint8_t page[256];
    memset(page, 0xff, sizeof page);
    memcpy(page, t, sizeof *t);
    uint32_t off = rp2040_slot_off(which) + RP2040_TRAILER_SKIP;
    watchdog_update();
    if (flash_erase_abs(off)) {
        return -1;
    }
    return flash_prog_abs(off, page);
}

int rp2040_slot_erase_trailer(int which) {
    if (which < 0 || which > 1) {
        return -1;
    }
    return flash_erase_abs(rp2040_slot_off(which) + RP2040_TRAILER_SKIP);
}

bool rp2040_slot_trailer_bootable(int which) {
    rp2040_trailer_t t;
    const uint8_t *b = ota_slot_bytes(which);
    if (!b || !rp2040_slot_read_trailer(which, &t)) {
        return false;
    }
    uint32_t sp, reset;
    memcpy(&sp, b + 0x100, 4);
    memcpy(&reset, b + 0x104, 4);
    return rp2040_sp_ok(sp) && rp2040_reset_in_slot(reset, rp2040_slot_off(which), t.image_len);
}

bool rp2040_slot_is_pending(int which) {
    return which >= 0 && which <= 1 && g_have_state &&
           g_state.pending == (uint32_t)which && g_state.tries > 0u;
}

int rp2040_arm_trial(int slot) {
    if (slot < 0 || slot > 1 || !rp2040_slot_trailer_bootable(slot)) {
        return -1;
    }
    rp2040_boot_state_t n = g_state;
    n.pending = (uint32_t)slot;
    n.tries = 1;
    return store_state(n);
}

int rp2040_confirm_running(void) {
    int me = ota_slot_active();
    if (me < 0) {
        return -1;
    }
    rp2040_boot_state_t n = g_state;
    n.active = (uint32_t)me;
    n.pending = RP2040_PENDING_NONE;
    n.tries = 0;
    int rc = store_state(n);
    if (rc == 0) {
        g_bought = true;
    }
    return rc;
}

bool ota_slot_version(int which, uint16_t *major, uint16_t *minor) {
    rp2040_trailer_t t;
    if (!rp2040_slot_read_trailer(which, &t)) {
        return false;
    }
    if (major) {
        *major = t.major;
    }
    if (minor) {
        *minor = t.minor;
    }
    return true;
}

void ota_slot_version_str(int which, char *dst, size_t cap) {
    uint16_t ma, mi;
    if (!ota_slot_version(which, &ma, &mi)) {
        snprintf(dst, cap, "0.0.0");
    } else if (ma >= 256u) {
        snprintf(dst, cap, "%u.%u.%u", (unsigned)(ma >> 8), (unsigned)(ma & 0xffu), (unsigned)mi);
    } else {
        snprintf(dst, cap, "%u.%u.0", (unsigned)ma, (unsigned)mi);
    }
}

int ota_slot_erase_sector(int which, uint32_t off) {
    if (which < 0 || which > 1 || off + 4096u > RP2040_IMAGE_MAX) {
        return -1;
    }
    return flash_erase_abs(rp2040_slot_off(which) + off);
}

int ota_slot_program_page(int which, uint32_t off, const uint8_t page[256]) {
    if (which < 0 || which > 1 || off + 256u > RP2040_IMAGE_MAX) {
        return -1;
    }
    return flash_prog_abs(rp2040_slot_off(which) + off, page);
}

static void reboot_quiesce(void) {
#if CONFIG_RADIO_CYW43
    /* A GPIO write, not a driver teardown. The teardown can block forever
     * inside the radio it is trying to stop, and then the reset never happens.
     * Dropping WL_REG_ON powers the CYW43 down. The next boot starts it clean. */
    if (!cyw43_is_initialized(&cyw43_state)) {
        return;
    }
    gpio_init(CYW43_PIN_WL_REG_ON);
    gpio_set_dir(CYW43_PIN_WL_REG_ON, GPIO_OUT);
    gpio_put(CYW43_PIN_WL_REG_ON, 0);
    busy_wait_ms(20);
#endif
}

const char *ota_slot_arch_str(int which) {
    if (which < 0 || which > 1) return "";
    return rp2040_slot_trailer_bootable(which) ? "rp2040" : "";
}

void ota_reboot(bool flash_update_other) {
    int me = ota_slot_active();
    launch_mark_requested();
    if (flash_update_other && me >= 0) {
        int other = me ^ 1;
        if (!rp2040_slot_trailer_bootable(other)) {
            printf("ota: other slot has no image; rebooting this one\n");
        } else if (rp2040_arm_trial(other) != 0) {
            printf("ota: could not arm slot %d; rebooting this one\n", other);
        } else {
            printf("ota: trial reboot into slot %d\n", other);
        }
    } else {
        printf("ota: reboot\n");
    }
    reboot_quiesce();
    watchdog_reboot(0, 0, 100);
    for (;;) {
        __asm volatile("wfi");
    }
}
