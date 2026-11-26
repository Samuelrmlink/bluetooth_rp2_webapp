/* RP2040 second stage.
 *
 * The ROM copies the first 256 bytes (the SDK boot2) into SRAM, that stub
 * brings up XIP, and it jumps to the vector table at 0x10000100, which is
 * this program. This program then jumps to the chosen slot's vector table
 * at slot_base + 0x100. Slot images are linked at their own flash addresses.
 * The RP2040 XIP window does not translate, so one image cannot be copied
 * into the other slot.
 *
 * The link keeps this program inside the first 24 KB. The two state sectors
 * start at 24 KB. SHA-256 of a slot runs before the watchdog is armed, so a
 * slow hash cannot reset the chip halfway through the check. The 8 s
 * watchdog starts immediately before the jump. main() reads the reboot
 * cause and arms the same timer again.
 */
#include <string.h>

#include "hardware/flash.h"
#include "hardware/structs/scb.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"

#include "crypto/sha256.h"
#include "ota/rp2040_logic.h"

static void boot_store(const rp2040_boot_state_t *s) {
    const rp2040_boot_state_t *a =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE0);
    const rp2040_boot_state_t *b =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE1);
    uint32_t off = rp2040_state_dest(a, b) ? RP2040_BOOT_STATE1 : RP2040_BOOT_STATE0;
    uint8_t page[256];
    memset(page, 0xff, sizeof page);
    memcpy(page, s, sizeof *s);
    flash_range_erase(off, 4096);
    flash_range_program(off, page, 256);
}

static bool image_ok(int which) {
    uint32_t off = rp2040_slot_off(which);
    const uint8_t *base = (const uint8_t *)(RP2040_XIP_BASE + off);
    rp2040_trailer_t t;
    memcpy(&t, base + RP2040_TRAILER_SKIP, sizeof t);
    if (!rp2040_trailer_ok(&t)) {
        return false;
    }
    uint32_t sp, reset;
    memcpy(&sp, base + 0x100, 4);
    memcpy(&reset, base + 0x104, 4);
    if (!rp2040_sp_ok(sp) || !rp2040_reset_in_slot(reset, off, t.image_len)) {
        return false;
    }
    uint8_t dig[32];
    sha256(base, t.image_len, dig);
    return memcmp(dig, t.sha256, 32) == 0;
}

static void __attribute__((noreturn)) jump_slot(int which) {
    uint32_t vtor = RP2040_XIP_BASE + rp2040_slot_off(which) + 0x100u;
    uint32_t sp, reset;
    memcpy(&sp, (const void *)vtor, 4);
    memcpy(&reset, (const void *)(vtor + 4u), 4);

    watchdog_enable(8000, true);
    __asm volatile("cpsid i" ::: "memory");
    *(volatile uint32_t *)0xE000E010u = 0;          /* SysTick CTRL */
    *(volatile uint32_t *)0xE000E180u = 0xFFFFFFFFu; /* NVIC ICER */
    *(volatile uint32_t *)0xE000E280u = 0xFFFFFFFFu; /* NVIC ICPR */
    scb_hw->vtor = vtor;
    __asm volatile("msr msp, %0\n\tbx %1" :: "r"(sp), "r"(reset) : "memory");
    __builtin_unreachable();
}

static void __attribute__((noreturn)) give_up(void) {
    watchdog_disable();
    reset_usb_boot(0, 0);
    for (;;) {
        __asm volatile("wfi");
    }
}

int main(void) {
    const rp2040_boot_state_t *a =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE0);
    const rp2040_boot_state_t *b =
        (const rp2040_boot_state_t *)(RP2040_XIP_BASE + RP2040_BOOT_STATE1);
    const rp2040_boot_state_t *chosen = rp2040_state_choose(a, b);

    bool ok[2];
    ok[0] = image_ok(0);
    ok[1] = image_ok(1);

    rp2040_boot_state_t cur;
    bool have = chosen != NULL;
    if (have) {
        cur = *chosen;
    }

    /* A pending image that fails the hash must not be rechecked forever. */
    if (have && cur.pending <= 1u && !ok[cur.pending]) {
        cur.pending = RP2040_PENDING_NONE;
        cur.tries = 0;
        cur.seq += 1u;
        rp2040_state_seal(&cur);
        boot_store(&cur);
    }

    int slot = rp2040_pick_slot(have ? &cur : NULL, ok);
    if (slot < 0) {
        give_up();
    }

    /* One trial. The decrement is durable before the jump, so a hang in the
     * new image consumes the try and the next boot returns to the confirmed
     * slot. A torn write leaves the older sector, and the try is repeated. */
    if (have && cur.pending == (uint32_t)slot && cur.tries > 0u) {
        cur.tries -= 1u;
        cur.seq += 1u;
        rp2040_state_seal(&cur);
        boot_store(&cur);
    }

    jump_slot(slot);
}
