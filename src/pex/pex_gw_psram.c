/*
 * PEX Group psram (id=19, v1.0): external PSRAM dynamic allocation and
 * system-wide named content-addressed cache for PEX modules.
 *
 * - pex_psram_alloc / pex_psram_free tag each block with pex_self() so
 *   unloading a module automatically reclaims any PSRAM it allocated.
 * - Named cache entries (pex_psram_cache_*) are system-owned and survive
 *   module reloads so cached firmware images remain available across runs
 *   or standalone triggers.
 * - Safe on boards without PSRAM: pex_psram_info() reports present=0 and
 *   allocations/cache ops cleanly return NULL / PEX_ENOTSUP.
 */
#include "pex/pex_gw.h"
#include "mem/psram.h"

#include <string.h>

static int map_psram_rc(int rc) {
    if (rc >= 0) { return rc; }
    switch (rc) {
        case PSRAM_EINVAL: return PEX_EINVAL;
        case PSRAM_ENOMEM: return PEX_ENOMEM;
        case PSRAM_ENOENT: return PEX_ENOENT;
        case PSRAM_EBUSY:  return PEX_EBUSY;
        case PSRAM_ENOSPC: return PEX_ENOSPC;
        case PSRAM_ENODEV: return PEX_ENOTSUP;
        case PSRAM_ECRC:   return PEX_ECRC;
        case PSRAM_ESTATE: return PEX_ESTATE;
        default:           return PEX_EIO;
    }
}

static void copy_cache_info(const psram_cache_info_t *in, pex_psram_cache_info_t *out) {
    if (!in || !out) { return; }
    memset(out, 0, sizeof *out);
    memcpy(out->name, in->name, sizeof out->name < sizeof in->name ? sizeof out->name : sizeof in->name);
    out->name[sizeof(out->name) - 1u] = '\0';
    memcpy(out->target, in->target, sizeof out->target < sizeof in->target ? sizeof out->target : sizeof in->target);
    out->target[sizeof(out->target) - 1u] = '\0';
    memcpy(out->sha256, in->sha256, 32u);
    out->crc32        = in->crc32;
    out->size         = in->size;
    out->flags        = in->flags;
    out->created_ms   = in->created_ms;
    out->last_used_ms = in->last_used_ms;
    out->use_count    = in->use_count;
}

int pex_psram_info(pex_psram_info_t *out) {
    if (!out) { return PEX_EINVAL; }
    psram_stats_t st;
    psram_stats(&st);
    memset(out, 0, sizeof *out);
    out->present      = st.present;
    out->cs_pin       = st.cs_pin;
    out->cache_count  = st.cache_count;
    out->size         = st.size;
    out->used         = st.used;
    out->free         = st.free;
    out->largest_free = st.largest_free;
    out->cache_bytes  = st.cache_bytes;
    return PEX_OK;
}

void *pex_psram_alloc(size_t n) {
    if (!psram_available() || n == 0u) { return NULL; }
    return psram_alloc(n, pex_self());
}

void pex_psram_free(void *p) {
    psram_free(p);
}

int pex_psram_cache_begin(const char *name, const char *target, uint32_t size, uint32_t flags) {
    return map_psram_rc(psram_cache_begin(name, target, size, flags));
}

int pex_psram_cache_write(int handle, const void *src, uint32_t len) {
    return map_psram_rc(psram_cache_write(handle, src, len));
}

int pex_psram_cache_commit(int handle, const uint8_t *expect_sha256) {
    return map_psram_rc(psram_cache_commit(handle, expect_sha256));
}

void pex_psram_cache_abort(int handle) {
    psram_cache_abort(handle);
}

int pex_psram_cache_stat(const char *name, pex_psram_cache_info_t *out) {
    psram_cache_info_t ci;
    int rc = psram_cache_stat(name, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

int pex_psram_cache_find_sha256(const uint8_t sha256[32], pex_psram_cache_info_t *out) {
    psram_cache_info_t ci;
    int rc = psram_cache_find_sha256(sha256, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

const void *pex_psram_cache_map(const char *name, uint32_t *size_out) {
    return psram_cache_map(name, size_out);
}

int pex_psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len) {
    return map_psram_rc(psram_cache_read(name, off, dst, len));
}

int pex_psram_cache_list(uint32_t idx, pex_psram_cache_info_t *out) {
    psram_cache_info_t ci;
    int rc = psram_cache_list(idx, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

int pex_psram_cache_delete(const char *name) {
    return map_psram_rc(psram_cache_delete(name));
}

int pex_psram_cache_pin(const char *name, int pinned) {
    return map_psram_rc(psram_cache_pin(name, pinned != 0));
}

void pex_gw_psram_unload(pex_mod_t *m) {
    if (m) { psram_free_owner(m); }
}
