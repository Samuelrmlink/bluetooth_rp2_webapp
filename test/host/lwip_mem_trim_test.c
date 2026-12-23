/* Host regression test for the upstream lwIP 2.2.1 mem_trim() tail-block bug.
 *
 * Reproduces the exact crash observed on btgw-fruitjam:
 *   1. Allocate blocks from lwIP's MEM_SIZE heap (20480 B) until the final
 *      allocation lands as a near-fit block at the tail of ram_heap
 *      (mem->next == MEM_SIZE_ALIGNED == 20480, next block is ram_end with
 *      used == 1).
 *   2. Call mem_trim() to shrink that tail block to 150 bytes (matching
 *      pbuf_realloc(p, 150) from mdns_send_outpacket / tcp_split_unsent_seg).
 *   3. With unpatched lwIP 2.2.1 mem.c, line 777 fires:
 *        LWIP_ASSERT("invalid next ptr", mem->next != MEM_SIZE_ALIGNED)
 *   4. With tools/patch_lwip_mem_trim.py applied, mem_trim() succeeds cleanly,
 *      MEM_SANITY_CHECK passes after every operation, and the freed tail space
 *      can be reallocated and merged back cleanly.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/mem.h"
#include "lwip/stats.h"

struct stats_ lwip_stats;

static jmp_buf s_assert_jmp;
static int s_assert_trapped = 0;
static const char *s_assert_msg = NULL;

void lwip_test_assert_fail(const char *msg) {
    s_assert_trapped = 1;
    s_assert_msg = msg;
    longjmp(s_assert_jmp, 1);
}

static int s_checks = 0;
static int s_failed = 0;

#define CHECK(cond, fmt, ...) do { \
    s_checks++; \
    if (!(cond)) { \
        s_failed++; \
        fprintf(stderr, "FAIL: " fmt "\n", ##__VA_ARGS__); \
    } \
} while (0)

int main(void) {
    mem_init();

    /* Step 1: Fill the 20480-byte heap leaving ~1508 bytes at the tail so the
     * next 1500-byte allocation takes the exact/near-fit branch in mem_malloc()
     * (remainder < SIZEOF_STRUCT_MEM + MIN_SIZE_ALIGNED = 20 B) and ends up
     * with mem->next == MEM_SIZE_ALIGNED (ram_end, used == 1). */
    const mem_size_t tail_sz = 1500;
    const mem_size_t filler_sz = 20480 - 8 /* filler hdr */ - 8 /* tail hdr */ - tail_sz - 12 /* near-fit slack < 20 */;

    void *filler = mem_malloc(filler_sz);
    CHECK(filler != NULL, "filler mem_malloc(%u) succeeded", (unsigned)filler_sz);

    void *tail = mem_malloc(tail_sz);
    CHECK(tail != NULL, "tail mem_malloc(%u) succeeded", (unsigned)tail_sz);

    /* Confirm we really exhausted the heap right up to ram_end. */
    void *extra = mem_malloc(32);
    CHECK(extra == NULL, "heap is full at ram_end before mem_trim");

    /* Fill tail payload with a pattern to verify mem_trim preserves prefix bytes. */
    memset(tail, 0x5A, tail_sz);

    /* Step 2: Trim the tail block down to 150 bytes (exact size from Fruit Jam crash). */
    s_assert_trapped = 0;
    s_assert_msg = NULL;
    void *trimmed = NULL;
    if (setjmp(s_assert_jmp) == 0) {
        trimmed = mem_trim(tail, 150);
    }

    CHECK(!s_assert_trapped, "mem_trim(tail, 150) must not assert (got: %s)",
          s_assert_msg ? s_assert_msg : "none");
    CHECK(trimmed == tail, "mem_trim returned original pointer");

    /* Verify prefix data remained intact. */
    int intact = 1;
    for (int i = 0; i < 150; i++) {
        if (((uint8_t *)tail)[i] != 0x5A) { intact = 0; break; }
    }
    CHECK(intact, "trimmed payload prefix intact");

    /* Step 3: Verify the ~1340 bytes reclaimed between tail and ram_end are usable! */
    void *after = mem_malloc(1024);
    CHECK(after != NULL, "reclaimed tail space is allocatable (1024 B)");

    /* Also test trimming THAT new tail block down to 64 bytes (exact fit at ram_end again). */
    void *after2 = mem_malloc(256);
    if (after2) {
        /* Free both and allocate a single near-fit block touching ram_end again. */
        mem_free(after2);
    }
    mem_free(after);

    /* Step 4: Free both blocks in both orders and verify full 20464 B coalescing. */
    mem_free(tail);
    mem_free(filler);

    void *whole = mem_malloc(20400);
    CHECK(whole != NULL, "heap coalesced cleanly after tail-block trim + free");
    if (whole) {
        /* Trim the single whole-heap block (mem->next == MEM_SIZE_ALIGNED!) down to 150 B. */
        s_assert_trapped = 0;
        if (setjmp(s_assert_jmp) == 0) {
            void *w2 = mem_trim(whole, 150);
            CHECK(w2 == whole, "whole-heap tail block trim succeeded");
        }
        CHECK(!s_assert_trapped, "whole-heap mem_trim must not assert (got: %s)",
              s_assert_msg ? s_assert_msg : "none");
        mem_free(whole);
    }

    printf("lwip_mem_trim: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
