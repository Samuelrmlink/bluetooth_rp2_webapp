#ifndef BTGW_PSRAM_H
#define BTGW_PSRAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * System-level external QSPI PSRAM driver (RP2350 QMI CS1 -> 0x11000000),
 * owner-tracked dynamic allocator, and named content-addressed cache.
 *
 * Safe when no PSRAM hardware is populated: psram_init() probes cleanly,
 * leaves the CS pin unused, and all APIs report present=false / return
 * NULL or negative error codes without crashing.
 */

#define PSRAM_CACHE_MAX_ENTRIES   16u
#define PSRAM_CACHE_NAME_MAX      64u
#define PSRAM_CACHE_TARGET_MAX    24u

#define PSRAM_CACHE_FLAG_PINNED   (1u << 0)

/* Negative error codes matching PEX_E* conventions */
#define PSRAM_OK                  0
#define PSRAM_EINVAL             -1
#define PSRAM_ENOMEM             -2
#define PSRAM_ENOENT             -3
#define PSRAM_EBUSY              -4
#define PSRAM_ENOSPC             -5
#define PSRAM_ENODEV             -6
#define PSRAM_ECRC               -7
#define PSRAM_ESTATE             -8

typedef struct {
    uint8_t  present;
    int8_t   cs_pin;
    uint16_t cache_count;
    uint32_t size;
    uint32_t used;
    uint32_t free;
    uint32_t largest_free;
    uint32_t alloc_count;
    uint32_t cache_bytes;
} psram_stats_t;

typedef struct {
    char     name[PSRAM_CACHE_NAME_MAX];
    char     target[PSRAM_CACHE_TARGET_MAX];
    uint8_t  sha256[32];
    uint32_t crc32;
    uint32_t size;
    uint32_t flags;
    uint32_t created_ms;
    uint32_t last_used_ms;
    uint32_t use_count;
} psram_cache_info_t;

/* Hardware probe & init (safe on boards without PSRAM; idempotent). Returns detected size in bytes (0 if absent). */
uint32_t psram_init(void);

/* Host unit-test initializer backed by an ordinary RAM buffer. */
void psram_init_buffer(void *base, size_t size);

bool     psram_available(void);
uint32_t psram_size(void);
void     psram_stats(psram_stats_t *out);
size_t   psram_info_json(char *dst, size_t cap);

/* Owner-tracked dynamic PSRAM allocator (owner may be NULL for system allocations, or pex_mod_t *). */
void *psram_alloc(size_t size, void *owner);
void  psram_free(void *ptr);
void  psram_free_owner(void *owner);

/* Named content-addressed PSRAM cache (survives PEX module reloads; LRU-evicts unpinned entries under pressure). */
int         psram_cache_begin(const char *name, const char *target, uint32_t expected_size, uint32_t flags);
int         psram_cache_write(int handle, const void *src, uint32_t len);
int         psram_cache_commit(int handle, const uint8_t *expect_sha256);
void        psram_cache_abort(int handle);

int         psram_cache_stat(const char *name, psram_cache_info_t *out);
int         psram_cache_find_sha256(const uint8_t sha256[32], psram_cache_info_t *out);
const void *psram_cache_map(const char *name, uint32_t *size_out);
int         psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len);
int         psram_cache_list(uint32_t idx, psram_cache_info_t *out);
int         psram_cache_delete(const char *name);
int         psram_cache_clear(bool include_pinned);
int         psram_cache_pin(const char *name, bool pinned);

/* Utility: format/parse 64-char hex SHA-256 */
void psram_sha256_hex(const uint8_t sha[32], char out[65]);
bool psram_parse_sha256_hex(const char *hex, uint8_t out[32]);

#endif /* BTGW_PSRAM_H */
