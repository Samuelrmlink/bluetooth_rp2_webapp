/* pex_alloc_ex alignment and the long-term span pex_pio_dma_rx accepts.
 * The loader still places module RW at 8 bytes. A ring asks the pool. */
#include <stdio.h>
#include <stdint.h>

#include "pex_internal.h"

static int g_fail;

static void check(int cond, const char *msg) {
    if (!cond) {
        printf("FAIL %s\n", msg);
        g_fail++;
    }
}

uint8_t pex__current_owner(void) { return 3; }
pex_mod_t *pex__mod_by_id(uint8_t id) { (void)id; return NULL; }
pex_mod_t *pex__current(void) { return NULL; }
void pex__logf(int level, const char *fmt, ...) { (void)level; (void)fmt; }

int main(void) {
    static uint8_t pool[128 * 1024] __attribute__((aligned(8)));
    int n = 0;
    pex__mem_init(pool, sizeof pool);

    void *plain = pex_alloc_ex(64, 0);
    n++; check(plain && ((uintptr_t)plain & 7u) == 0, "flags 0 is 8-aligned");
    n++; check(pex__owned_long(plain, 64, 3), "flags 0 is this owner's long-term block");

    void *dma = pex_alloc_ex(64, PEX_MEM_DMA);
    n++; check(dma && ((uintptr_t)dma & 31u) == 0, "PEX_MEM_DMA alone is 32-aligned");
    n++; check(pex__owned_long(dma, 64, 3), "DMA block is owned");
    n++; check(!pex__owned_long(dma, 64, 4), "another owner is refused");
    n++; check(!pex__owned_long(dma, 65, 3), "a span past the block is refused");

    void *ring = pex_alloc_ex(16384, PEX_MEM_DMA | 16384u);
    n++; check(ring && ((uintptr_t)ring % 16384u) == 0, "16 KB ring is 16384-aligned");
    n++; check(pex__owned_long(ring, 16384, 3), "the ring span is owned");
    n++; check(!pex__owned_long((uint8_t *)ring + 4, 16384, 3), "a span that runs off the ring is refused");

    void *wide = pex_alloc_ex(32768, PEX_MEM_DMA | 32768u);
    n++; check(wide && ((uintptr_t)wide % 32768u) == 0, "32 KB is the largest alignment");

    n++; check(pex_alloc_ex(16, PEX_MEM_DMA | 6u) == NULL, "a non power of two is refused");
    n++; check(pex_alloc_ex(16, 65536u) == NULL, "65536 is above 32 KB");
    n++; check(pex_alloc_ex(16, 2u) == NULL, "alignment below 8 is refused");
    n++; check(pex_alloc_ex(16, PEX_MEM_DMA | 4u) == NULL, "PEX_MEM_DMA does not hide a bad alignment");

    void *sys = pex__alloc(64, 32, 3, 1);
    n++; check(sys && !pex__owned_long(sys, 64, 3), "a runtime block is not a ring");

    void *other = pex__alloc(64, 8, 4, 0);
    n++; check(other && pex__owned_long(other, 64, 4) && !pex__owned_long(other, 64, 3),
               "ownership follows the block");

    pex_arena_t *a = pex__scratch_begin(128, 3);
    void *s = a ? pex__scratch_alloc(a, 32) : NULL;
    n++; check(s && !pex__owned_long(s, 32, 3), "scratch is not a ring");
    if (a) { pex__scratch_end(a); }

    pex__free(ring);
    n++; check(!pex__owned_long(ring, 16384, 3), "a freed ring is not owned");

    printf("%d checks, %d failed\n", n, g_fail);
    return g_fail ? 1 : 0;
}
