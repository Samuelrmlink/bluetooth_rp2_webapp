/* RP2040 boot-state, trailer, and slot-pick rules. No SDK, no flash. */
#include <stdio.h>
#include <string.h>

#include "ota/crc32.h"
#include "ota/rp2040_logic.h"

static int checks, failed;
#define CHECK(c, msg) do { \
    checks++; \
    if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static rp2040_boot_state_t state_of(uint32_t seq, uint32_t active, uint32_t pending, uint32_t tries) {
    rp2040_boot_state_t s;
    memset(&s, 0, sizeof s);
    s.seq = seq;
    s.active = active;
    s.pending = pending;
    s.tries = tries;
    rp2040_state_seal(&s);
    return s;
}

static void test_crc_vector(void) {
    /* IEEE/zlib check value. The packer must produce this same number. */
    const char *v = "123456789";
    CHECK(crc32_update(0, v, 9) == 0xCBF43926u, "crc32 of 123456789");
}

static void test_state(void) {
    rp2040_boot_state_t s = state_of(1, 0, RP2040_PENDING_NONE, 0);
    CHECK(rp2040_state_ok(&s), "sealed factory state");
    s.crc ^= 1u;
    CHECK(!rp2040_state_ok(&s), "bad crc rejected");
    s = state_of(1, 2, RP2040_PENDING_NONE, 0);
    CHECK(!rp2040_state_ok(&s), "active > 1 rejected");
    s = state_of(1, 0, 2, 1);
    CHECK(!rp2040_state_ok(&s), "pending > 1 rejected");
    s = state_of(1, 0, RP2040_PENDING_NONE, 9);
    CHECK(!rp2040_state_ok(&s), "tries > 8 rejected");
    s = state_of(3, 1, 0, 1);
    CHECK(rp2040_state_ok(&s), "pending slot 0 with tries is ok");

    rp2040_boot_state_t a = state_of(1, 0, RP2040_PENDING_NONE, 0);
    rp2040_boot_state_t b = state_of(2, 1, RP2040_PENDING_NONE, 0);
    const rp2040_boot_state_t *pick = rp2040_state_choose(&a, &b);
    CHECK(pick == &b, "higher seq wins");
    CHECK(rp2040_state_dest(&a, &b) == 0, "older sector is the one overwritten");
    b.crc ^= 1u;
    pick = rp2040_state_choose(&a, &b);
    CHECK(pick == &a, "bad crc is ignored");
    CHECK(rp2040_state_dest(&a, &b) == 1, "the bad copy is the one overwritten");
    a.crc ^= 1u;
    CHECK(rp2040_state_choose(&a, &b) == NULL, "both bad");
    CHECK(rp2040_state_dest(&a, &b) == 0, "no valid copy writes sector 0");

    /* Serial-number wrap: seq 1 is two steps ahead of 0xFFFFFFFF. */
    a = state_of(1, 0, RP2040_PENDING_NONE, 0);
    b = state_of(0xFFFFFFFFu, 1, RP2040_PENDING_NONE, 0);
    CHECK(rp2040_state_choose(&a, &b) == &a, "wrapped seq 1 is newer");
}

static void test_pick(void) {
    bool ok[2];
    rp2040_boot_state_t s = state_of(4, 0, 1, 1);
    ok[0] = true;
    ok[1] = true;
    CHECK(rp2040_pick_slot(&s, ok) == 1, "pending with tries boots the pending slot");
    s.tries = 0;
    CHECK(rp2040_pick_slot(&s, ok) == 0, "tries 0 boots the confirmed slot");
    s = state_of(4, 1, 0, 1);
    ok[0] = false;
    ok[1] = true;
    CHECK(rp2040_pick_slot(&s, ok) == 1, "pending image not ok falls back to active");
    ok[0] = true;
    ok[1] = false;
    CHECK(rp2040_pick_slot(NULL, ok) == 0, "no state boots slot 0 when it is ok");
    ok[0] = false;
    ok[1] = true;
    CHECK(rp2040_pick_slot(NULL, ok) == 1, "no state boots slot 1 when only it is ok");
    ok[0] = false;
    ok[1] = false;
    CHECK(rp2040_pick_slot(NULL, ok) == -1, "nothing ok");
    s = state_of(4, 1, RP2040_PENDING_NONE, 0);
    ok[0] = true;
    ok[1] = true;
    CHECK(rp2040_pick_slot(&s, ok) == 1, "confirmed slot 1 wins over a good slot 0");
}

static void test_vectors(void) {
    uint32_t slot0 = RP2040_SLOT0_OFF;
    uint32_t base = RP2040_XIP_BASE + slot0;
    uint32_t len = 0x200;
    CHECK(rp2040_reset_in_slot(base + 0x101u, slot0, len), "thumb reset inside the image");
    CHECK(!rp2040_reset_in_slot(base + 0x100u, slot0, len), "even reset is not thumb");
    CHECK(!rp2040_reset_in_slot(base + 0x101u, slot0, 0x100), "image shorter than the vector table");
    CHECK(!rp2040_reset_in_slot((RP2040_XIP_BASE + RP2040_SLOT1_OFF) + 0x101u, slot0, len),
          "other slot's reset is rejected");
    CHECK(!rp2040_reset_in_slot(base + len + 1u, slot0, len), "reset past image_len");
    CHECK(rp2040_sp_ok(0x20040000u), "sp in SRAM");
    CHECK(!rp2040_sp_ok(0x20040001u), "sp alignment");
    CHECK(!rp2040_sp_ok(0x20042004u), "sp above SRAM");
    CHECK(!rp2040_sp_ok(0x10000100u), "sp in flash");
    CHECK(rp2040_ver_newer(1, 2, 1, 1), "minor bump");
    CHECK(!rp2040_ver_newer(1, 1, 1, 1), "same version is not newer");
    CHECK(!rp2040_ver_newer(1, 0, 1, 1), "older minor rejected");
    CHECK(rp2040_ver_newer(2, 0, 1, 9), "major bump");
}

static void test_trailer_and_ver(void) {
    rp2040_trailer_t t;
    memset(&t, 0, sizeof t);
    t.major = 1;
    t.minor = 4;
    t.image_len = 0x200;
    t.sha256[0] = 0xab;
    rp2040_trailer_seal(&t);
    CHECK(rp2040_trailer_ok(&t), "sealed trailer");
    t.image_len = 0x10;
    CHECK(!rp2040_trailer_ok(&t), "trailer crc covers image_len");
    t.image_len = 0x200;
    t.flags = 0;
    CHECK(!rp2040_trailer_ok(&t), "present flag required");

    uint8_t image[64];
    memset(image, 0x11, sizeof image);
    rp2040_ver_mark_t mark = {
        .magic = RP2040_VER_MAGIC,
        .magic_not = ~RP2040_VER_MAGIC,
        .major = 1,
        .minor = 7,
    };
    memcpy(image + 8, &mark, sizeof mark);
    uint16_t maj = 0, min = 0;
    CHECK(rp2040_find_ver(image, sizeof image, &maj, &min), "version mark found");
    CHECK(maj == 1 && min == 7, "version bytes");
    image[8] ^= 0xff;
    CHECK(!rp2040_find_ver(image, sizeof image, &maj, &min), "damaged mark missed");
}

int main(void) {
    test_crc_vector();
    test_state();
    test_pick();
    test_vectors();
    test_trailer_and_ver();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
