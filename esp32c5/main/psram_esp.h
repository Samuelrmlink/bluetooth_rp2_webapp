#ifndef BTGW_PSRAM_ESP_H
#define BTGW_PSRAM_ESP_H

/*
 * External PSRAM owner-tracked dynamic allocator, system-wide named
 * content-addressed cache, WebSocket op helpers (psram.*), and PEX Group 19
 * (psram v1.0) implementation for ESP32-C5 / ESP32-C6.
 *
 * Compiles cleanly with or without CONFIG_SPIRAM enabled. When PSRAM is
 * absent at compile time or runtime, psram_esp_available() returns false,
 * pex_psram_info() reports present=0 / cs_pin=-1 / sizes 0, and allocations
 * or cache operations cleanly return NULL / PSRAM_ENODEV / PEX_ENOTSUP.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PSRAM_ESP_CACHE_MAX_ENTRIES   16u
#define PSRAM_ESP_CACHE_NAME_MAX      64u
#define PSRAM_ESP_CACHE_TARGET_MAX    24u

#define PSRAM_ESP_CACHE_FLAG_PINNED   (1u << 0)

/* Negative error codes matching RP2350 src/mem/psram.h */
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
} psram_esp_stats_t;

typedef struct {
    char     name[PSRAM_ESP_CACHE_NAME_MAX];
    char     target[PSRAM_ESP_CACHE_TARGET_MAX];
    uint8_t  sha256[32];
    uint32_t crc32;
    uint32_t size;
    uint32_t flags;
    uint32_t created_ms;
    uint32_t last_used_ms;
    uint32_t use_count;
} psram_esp_cache_info_t;

/* Idempotent init/detection via heap_caps_get_total_size(MALLOC_CAP_SPIRAM).
 * Returns total PSRAM size in bytes, or 0 if absent. */
uint32_t psram_esp_init(void);
bool     psram_esp_available(void);
uint32_t psram_esp_size(void);
void     psram_esp_stats(psram_esp_stats_t *out);

/* Owner-tracked dynamic PSRAM allocator (owner may be NULL for system
 * allocations, or pex_mod_t * so pex_esp_unload() reclaims module blocks). */
void *psram_esp_alloc_for(size_t n, void *owner);
void  psram_esp_free(void *p);
void  psram_esp_free_owner(void *owner);

/* System-wide named content-addressed cache (survives PEX module reloads;
 * LRU-evicts unpinned entries under slot or memory pressure). */
int         psram_esp_cache_begin(const char *name, const char *target, uint32_t expected_size, uint32_t flags);
int         psram_esp_cache_write(int handle, const void *src, uint32_t len);
int         psram_esp_cache_commit(int handle, const uint8_t *expect_sha256);
void        psram_esp_cache_abort(int handle);

int         psram_esp_cache_stat(const char *name, psram_esp_cache_info_t *out);
int         psram_esp_cache_find_sha256(const uint8_t sha256[32], psram_esp_cache_info_t *out);
const void *psram_esp_cache_map(const char *name, uint32_t *size_out);
int         psram_esp_cache_read(const char *name, uint32_t off, void *dst, uint32_t len);
int         psram_esp_cache_list(uint32_t idx, psram_esp_cache_info_t *out);
int         psram_esp_cache_delete(const char *name);
int         psram_esp_cache_clear(bool include_pinned);
int         psram_esp_cache_pin(const char *name, bool pinned);

/* Utility: format/parse 64-char hex SHA-256 */
void psram_esp_sha256_hex(const uint8_t sha[32], char out[65]);
bool psram_esp_parse_sha256_hex(const char *hex, uint8_t out[32]);

/* JSON formatting & WebSocket op dispatch helpers for http_api.c */
size_t psram_esp_info_json(char *dst, size_t cap);
size_t psram_esp_entry_json(const psram_esp_cache_info_t *e, char *dst, size_t cap);
size_t psram_esp_list_json(char *dst, size_t cap);
int    psram_esp_stat_json(const char *name, const char *sha256_hex, char *dst, size_t cap,
                           const char **err, const char **code);
int    psram_esp_op_dispatch(const char *op, const char *frame, char *dst, size_t cap,
                             const char **err, const char **code);

#endif /* BTGW_PSRAM_ESP_H */
