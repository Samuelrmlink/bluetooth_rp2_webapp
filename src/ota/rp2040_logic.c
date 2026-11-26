#include "ota/rp2040_logic.h"

#include <string.h>

#include "ota/crc32.h"

bool rp2040_state_ok(const rp2040_boot_state_t *s) {
    if (!s || s->magic != RP2040_BOOT_MAGIC) { return false; }
    if (s->active > 1u) { return false; }
    if (s->pending != RP2040_PENDING_NONE && s->pending > 1u) { return false; }
    if (s->tries > 8u) { return false; }
    return crc32_update(0, s, offsetof(rp2040_boot_state_t, crc)) == s->crc;
}

void rp2040_state_seal(rp2040_boot_state_t *s) {
    s->magic = RP2040_BOOT_MAGIC;
    s->crc = crc32_update(0, s, offsetof(rp2040_boot_state_t, crc));
}

const rp2040_boot_state_t *rp2040_state_choose(const rp2040_boot_state_t *a,
                                              const rp2040_boot_state_t *b) {
    bool ao = rp2040_state_ok(a);
    bool bo = rp2040_state_ok(b);
    if (ao && bo) {
        return ((int32_t)(a->seq - b->seq) >= 0) ? a : b;
    }
    if (ao) { return a; }
    if (bo) { return b; }
    return NULL;
}

int rp2040_state_dest(const rp2040_boot_state_t *a, const rp2040_boot_state_t *b) {
    bool ao = rp2040_state_ok(a);
    bool bo = rp2040_state_ok(b);
    if (ao && bo) {
        return ((int32_t)(a->seq - b->seq) >= 0) ? 1 : 0;
    }
    if (ao) { return 1; }
    return 0;
}

bool rp2040_trailer_ok(const rp2040_trailer_t *t) {
    if (!t || t->magic != RP2040_TRAILER_MAGIC) { return false; }
    if ((t->flags & RP2040_TR_PRESENT) == 0u) { return false; }
    if (t->image_len < 0x108u || t->image_len > RP2040_IMAGE_MAX) { return false; }
    return crc32_update(0, t, offsetof(rp2040_trailer_t, crc)) == t->crc;
}

void rp2040_trailer_seal(rp2040_trailer_t *t) {
    t->magic = RP2040_TRAILER_MAGIC;
    t->flags |= RP2040_TR_PRESENT;
    t->crc = crc32_update(0, t, offsetof(rp2040_trailer_t, crc));
}

/* noipa: GCC otherwise rewrites `magic_not == ~magic` into a compare against
 * ~RP2040_VER_MAGIC and parks that word beside the magic in the literal pool.
 * The scan and the packer then see a second version mark. */
static uint32_t rp2040_invert(uint32_t w) __attribute__((noinline, noipa));
static uint32_t rp2040_invert(uint32_t w) { return ~w; }

bool rp2040_find_ver(const uint8_t *b, uint32_t len, uint16_t *major, uint16_t *minor) {
    if (!b || len < sizeof(rp2040_ver_mark_t)) { return false; }
    for (uint32_t i = 0; i + sizeof(rp2040_ver_mark_t) <= len; i += 4u) {
        rp2040_ver_mark_t v;
        memcpy(&v, b + i, sizeof v);
        if (v.magic == RP2040_VER_MAGIC && v.magic_not == rp2040_invert(v.magic)) {
            if (major) { *major = v.major; }
            if (minor) { *minor = v.minor; }
            return true;
        }
    }
    return false;
}
