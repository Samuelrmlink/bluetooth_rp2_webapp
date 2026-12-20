/*
 * External PSRAM dynamic allocator, system-wide named content-addressed cache,
 * WebSocket op helpers (psram.*), and PEX Group 19 (psram v1.0) on ESP32-C5/C6.
 *
 * Matches the RP2350 contracts in src/mem/psram.c, src/mem/psram_ops.c,
 * src/pex/pex_gw_psram.c, and pex/host_api.json (group 19 v1.0).
 */
#include "psram_esp.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "crypto/sha256.h"
#include "pex_rt.h"

static const char *TAG = "psram";

/* ---- Hardware heap wrappers (compile cleanly with or without CONFIG_SPIRAM) */

static size_t hw_psram_total(void) {
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
#else
    return 0u;
#endif
}

static size_t hw_psram_free(void) {
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return 0u;
#endif
}

static size_t hw_psram_largest(void) {
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return 0u;
#endif
}

static void *hw_psram_malloc(size_t n) {
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    (void)n;
    return NULL;
#endif
}

static void hw_psram_free_ptr(void *p) {
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    heap_caps_free(p);
#else
    (void)p;
#endif
}

/* ---- Lightweight IEEE 802.3 CRC32 (matches src/ota/crc32.c) --------------- */

static uint32_t psram_crc32_update(uint32_t crc, const void *data, size_t n) {
    static const uint32_t T[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = T[crc & 15u] ^ (crc >> 4);
        crc = T[crc & 15u] ^ (crc >> 4);
    }
    return ~crc;
}

static uint32_t psram_now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/* ---- Owner-tracked allocator & cache state -------------------------------- */

#define PSRAM_NODE_MAGIC 0x5053524Du /* "PSRM" */

typedef struct psram_node {
    uint32_t           magic;
    uint32_t           size;
    void              *owner;
    struct psram_node *prev;
    struct psram_node *next;
    uintptr_t          pad;
} psram_node_t;

_Static_assert(sizeof(psram_node_t) % 8u == 0u, "psram_node_t must stay 8-byte aligned");

typedef struct {
    uint8_t      active;
    uint8_t      complete;
    uint8_t      pad[2];
    char         name[PSRAM_ESP_CACHE_NAME_MAX];
    char         target[PSRAM_ESP_CACHE_TARGET_MAX];
    uint8_t      sha256[32];
    uint32_t     crc32;
    uint32_t     size;
    uint32_t     capacity;
    uint32_t     flags;
    uint32_t     created_ms;
    uint32_t     last_used_ms;
    uint32_t     use_count;
    uint8_t     *data;
    sha256_ctx_t sha_ctx;
} cache_slot_t;

static SemaphoreHandle_t s_mu;
static bool              s_inited;
static bool              s_present;
static uint32_t          s_total_size;
static psram_node_t     *s_alloc_head;
static uint32_t          s_alloc_count;
/* Allocated in PSRAM during psram_esp_init() so boards without PSRAM
 * (e.g. XIAO ESP32-C6) do not spend ~4.3 KB of internal SRAM on an unused
 * cache table. */
static cache_slot_t     *s_cache;

static int s_cache_owner_tag;
#define CACHE_OWNER ((void *)&s_cache_owner_tag)

static void psram_lock(void) {
    if (s_mu) { xSemaphoreTakeRecursive(s_mu, portMAX_DELAY); }
}

static void psram_unlock(void) {
    if (s_mu) { xSemaphoreGiveRecursive(s_mu); }
}

uint32_t psram_esp_init(void) {
    if (s_inited) { return s_total_size; }
    s_inited = true;
    if (!s_mu) {
        s_mu = xSemaphoreCreateRecursiveMutex();
    }
    s_cache       = NULL;
    s_alloc_head  = NULL;
    s_alloc_count = 0u;

    size_t tot = hw_psram_total();
    if (tot > 0u) {
        size_t csz = sizeof(cache_slot_t) * PSRAM_ESP_CACHE_MAX_ENTRIES;
        s_cache = (cache_slot_t *)hw_psram_malloc(csz);
        if (s_cache) {
            memset(s_cache, 0, csz);
            s_total_size = (uint32_t)tot;
            s_present    = true;
            ESP_LOGI(TAG, "%u KB ready (free %u KB, largest %u KB)",
                     (unsigned)(s_total_size / 1024u),
                     (unsigned)(hw_psram_free() / 1024u),
                     (unsigned)(hw_psram_largest() / 1024u));
        } else {
            s_total_size = 0u;
            s_present    = false;
            ESP_LOGW(TAG, "cache table alloc failed");
        }
    } else {
        s_total_size = 0u;
        s_present    = false;
        ESP_LOGI(TAG, "not present");
    }
    return s_total_size;
}

bool psram_esp_available(void) {
    if (!s_inited) { psram_esp_init(); }
    return s_present && s_total_size > 0u;
}

uint32_t psram_esp_size(void) {
    if (!s_inited) { psram_esp_init(); }
    return s_total_size;
}

/* ---- Owner-tracked dynamic allocator -------------------------------------- */

void *psram_esp_alloc_for(size_t n, void *owner) {
    if (!psram_esp_available() || n == 0u || n > (size_t)s_total_size) { return NULL; }
    if (n > SIZE_MAX - sizeof(psram_node_t)) { return NULL; }

    psram_lock();
    psram_node_t *node = (psram_node_t *)hw_psram_malloc(sizeof(psram_node_t) + n);
    if (!node) {
        psram_unlock();
        return NULL;
    }
    node->magic = PSRAM_NODE_MAGIC;
    node->size  = (uint32_t)n;
    node->owner = owner;
    node->prev  = NULL;
    node->next  = s_alloc_head;
    node->pad   = 0u;
    if (s_alloc_head) { s_alloc_head->prev = node; }
    s_alloc_head = node;
    s_alloc_count++;
    psram_unlock();
    return (void *)(node + 1);
}

static void unlink_and_free_locked(psram_node_t *node) {
    if (node->prev) { node->prev->next = node->next; }
    else            { s_alloc_head = node->next; }
    if (node->next) { node->next->prev = node->prev; }
    node->magic = 0u;
    node->owner = NULL;
    node->prev  = NULL;
    node->next  = NULL;
    if (s_alloc_count > 0u) { s_alloc_count--; }
    hw_psram_free_ptr(node);
}

void psram_esp_free(void *p) {
    if (!p || !psram_esp_available()) { return; }
    psram_lock();
    for (psram_node_t *cur = s_alloc_head; cur; cur = cur->next) {
        if ((void *)(cur + 1) == p && cur->magic == PSRAM_NODE_MAGIC) {
            unlink_and_free_locked(cur);
            break;
        }
    }
    psram_unlock();
}

void psram_esp_free_owner(void *owner) {
    if (!owner || !s_inited || !s_present) { return; }
    psram_lock();
    psram_node_t *cur = s_alloc_head;
    while (cur) {
        psram_node_t *nx = cur->next;
        if (cur->magic == PSRAM_NODE_MAGIC && cur->owner == owner) {
            unlink_and_free_locked(cur);
        }
        cur = nx;
    }
    psram_unlock();
}

void psram_esp_stats(psram_esp_stats_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    out->cs_pin = -1;
    if (!psram_esp_available()) { return; }

    psram_lock();
    uint32_t free_b    = (uint32_t)hw_psram_free();
    uint32_t largest_b = (uint32_t)hw_psram_largest();
    out->present       = 1u;
    out->cs_pin        = -1;
    out->size          = s_total_size;
    out->free          = free_b;
    out->used          = (s_total_size >= free_b) ? (s_total_size - free_b) : 0u;
    out->largest_free  = largest_b;
    out->alloc_count   = s_alloc_count;
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            out->cache_count++;
            out->cache_bytes += s_cache[i].size;
        }
    }
    psram_unlock();
}

/* ---- Named Content-Addressed PSRAM Cache ---------------------------------- */

static bool valid_cache_name(const char *name) {
    if (!name || !name[0]) { return false; }
    size_t len = strlen(name);
    if (len >= PSRAM_ESP_CACHE_NAME_MAX) { return false; }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == '"' || c == '\\' || c == '/') { return false; }
    }
    return true;
}

static void fill_cache_info(const cache_slot_t *s, psram_esp_cache_info_t *out) {
    if (!s || !out) { return; }
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", s->name);
    snprintf(out->target, sizeof out->target, "%s", s->target);
    memcpy(out->sha256, s->sha256, 32u);
    out->crc32        = s->crc32;
    out->size         = s->size;
    out->flags        = s->flags;
    out->created_ms   = s->created_ms;
    out->last_used_ms = s->last_used_ms;
    out->use_count    = s->use_count;
}

static void free_cache_slot_locked(cache_slot_t *s) {
    if (s->data) {
        psram_esp_free(s->data);
        s->data = NULL;
    }
    memset(s, 0, sizeof *s);
}

static bool evict_one_lru_locked(const char *skip_name) {
    int best = -1;
    uint32_t oldest = 0u;
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        cache_slot_t *s = &s_cache[i];
        if (!s->active || !s->complete) { continue; }
        if (s->flags & PSRAM_ESP_CACHE_FLAG_PINNED) { continue; }
        if (skip_name && strcmp(s->name, skip_name) == 0) { continue; }
        if (best < 0 || (int32_t)(s->last_used_ms - oldest) < 0) {
            best   = (int)i;
            oldest = s->last_used_ms;
        }
    }
    if (best < 0) { return false; }
    free_cache_slot_locked(&s_cache[best]);
    return true;
}

static cache_slot_t *find_complete_by_name_locked(const char *name) {
    if (!name || !name[0]) { return NULL; }
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete && strcmp(s_cache[i].name, name) == 0) {
            return &s_cache[i];
        }
    }
    return NULL;
}

int psram_esp_cache_begin(const char *name, const char *target, uint32_t expected_size, uint32_t flags) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    if (!valid_cache_name(name) || expected_size == 0u || expected_size >= s_total_size) {
        return PSRAM_EINVAL;
    }

    psram_lock();
    int idx = -1;
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (!s_cache[i].active) { idx = (int)i; break; }
    }
    if (idx < 0) {
        if (!evict_one_lru_locked(NULL)) {
            psram_unlock();
            return PSRAM_ENOSPC;
        }
        for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
            if (!s_cache[i].active) { idx = (int)i; break; }
        }
        if (idx < 0) {
            psram_unlock();
            return PSRAM_ENOSPC;
        }
    }

    uint8_t *buf = (uint8_t *)psram_esp_alloc_for(expected_size, CACHE_OWNER);
    while (!buf && evict_one_lru_locked(name)) {
        buf = (uint8_t *)psram_esp_alloc_for(expected_size, CACHE_OWNER);
    }
    if (!buf) {
        cache_slot_t *old = find_complete_by_name_locked(name);
        if (old && !(old->flags & PSRAM_ESP_CACHE_FLAG_PINNED)) {
            free_cache_slot_locked(old);
            buf = (uint8_t *)psram_esp_alloc_for(expected_size, CACHE_OWNER);
        }
    }
    if (!buf) {
        psram_unlock();
        return PSRAM_ENOMEM;
    }

    cache_slot_t *s = &s_cache[idx];
    memset(s, 0, sizeof *s);
    s->active       = 1u;
    s->complete     = 0u;
    snprintf(s->name, sizeof s->name, "%s", name);
    snprintf(s->target, sizeof s->target, "%s", (target && target[0]) ? target : "");
    s->capacity     = expected_size;
    s->size         = 0u;
    s->flags        = flags & PSRAM_ESP_CACHE_FLAG_PINNED;
    s->created_ms   = psram_now_ms();
    s->last_used_ms = s->created_ms;
    s->data         = buf;
    s->crc32        = 0u;
    sha256_init(&s->sha_ctx);
    psram_unlock();
    return idx;
}

int psram_esp_cache_write(int handle, const void *src, uint32_t len) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    if (handle < 0 || (uint32_t)handle >= PSRAM_ESP_CACHE_MAX_ENTRIES) { return PSRAM_EINVAL; }
    if (len == 0u) { return 0; }
    if (!src) { return PSRAM_EINVAL; }

    psram_lock();
    cache_slot_t *s = &s_cache[handle];
    if (!s->active || s->complete || !s->data) {
        psram_unlock();
        return PSRAM_ESTATE;
    }
    if (len > s->capacity - s->size) {
        psram_unlock();
        return PSRAM_ENOSPC;
    }

    memcpy(s->data + s->size, src, len);
    sha256_update(&s->sha_ctx, src, len);
    s->crc32 = psram_crc32_update(s->crc32, src, len);
    s->size += len;
    psram_unlock();
    return (int)len;
}

int psram_esp_cache_commit(int handle, const uint8_t *expect_sha256) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    if (handle < 0 || (uint32_t)handle >= PSRAM_ESP_CACHE_MAX_ENTRIES) { return PSRAM_EINVAL; }

    psram_lock();
    cache_slot_t *s = &s_cache[handle];
    if (!s->active || s->complete || !s->data) {
        psram_unlock();
        return PSRAM_ESTATE;
    }
    if (s->size == 0u) {
        free_cache_slot_locked(s);
        psram_unlock();
        return PSRAM_EINVAL;
    }

    sha256_final(&s->sha_ctx, s->sha256);
    if (expect_sha256 && memcmp(s->sha256, expect_sha256, 32u) != 0) {
        free_cache_slot_locked(s);
        psram_unlock();
        return PSRAM_ECRC;
    }

    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if ((int)i != handle && s_cache[i].active && s_cache[i].complete &&
            strcmp(s_cache[i].name, s->name) == 0) {
            free_cache_slot_locked(&s_cache[i]);
        }
    }

    s->complete     = 1u;
    s->last_used_ms = psram_now_ms();
    psram_unlock();
    return PSRAM_OK;
}

void psram_esp_cache_abort(int handle) {
    if (!s_inited || !s_cache || handle < 0 || (uint32_t)handle >= PSRAM_ESP_CACHE_MAX_ENTRIES) { return; }
    psram_lock();
    cache_slot_t *s = &s_cache[handle];
    if (s->active && !s->complete) {
        free_cache_slot_locked(s);
    }
    psram_unlock();
}

int psram_esp_cache_stat(const char *name, psram_esp_cache_info_t *out) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    psram_lock();
    cache_slot_t *s = find_complete_by_name_locked(name);
    if (!s) {
        psram_unlock();
        return PSRAM_ENOENT;
    }
    if (out) { fill_cache_info(s, out); }
    psram_unlock();
    return PSRAM_OK;
}

int psram_esp_cache_find_sha256(const uint8_t sha256[32], psram_esp_cache_info_t *out) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    if (!sha256) { return PSRAM_EINVAL; }
    psram_lock();
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete &&
            memcmp(s_cache[i].sha256, sha256, 32u) == 0) {
            if (out) { fill_cache_info(&s_cache[i], out); }
            psram_unlock();
            return PSRAM_OK;
        }
    }
    psram_unlock();
    return PSRAM_ENOENT;
}

const void *psram_esp_cache_map(const char *name, uint32_t *size_out) {
    if (size_out) { *size_out = 0u; }
    if (!psram_esp_available()) { return NULL; }
    psram_lock();
    cache_slot_t *s = find_complete_by_name_locked(name);
    if (!s || !s->data) {
        psram_unlock();
        return NULL;
    }
    s->last_used_ms = psram_now_ms();
    s->use_count++;
    const void *ptr = s->data;
    if (size_out) { *size_out = s->size; }
    psram_unlock();
    return ptr;
}

int psram_esp_cache_read(const char *name, uint32_t off, void *dst, uint32_t len) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    if (!dst && len > 0u) { return PSRAM_EINVAL; }
    psram_lock();
    cache_slot_t *s = find_complete_by_name_locked(name);
    if (!s || !s->data) {
        psram_unlock();
        return PSRAM_ENOENT;
    }
    if (off >= s->size) {
        psram_unlock();
        return 0;
    }
    uint32_t avail = s->size - off;
    uint32_t n     = len < avail ? len : avail;
    if (n > 0u) {
        memcpy(dst, s->data + off, n);
    }
    s->last_used_ms = psram_now_ms();
    psram_unlock();
    return (int)n;
}

int psram_esp_cache_list(uint32_t idx, psram_esp_cache_info_t *out) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    psram_lock();
    uint32_t seen = 0u;
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            if (seen == idx) {
                if (out) { fill_cache_info(&s_cache[i], out); }
                psram_unlock();
                return PSRAM_OK;
            }
            seen++;
        }
    }
    psram_unlock();
    return PSRAM_ENOENT;
}

int psram_esp_cache_delete(const char *name) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    psram_lock();
    cache_slot_t *s = find_complete_by_name_locked(name);
    if (!s) {
        psram_unlock();
        return PSRAM_ENOENT;
    }
    free_cache_slot_locked(s);
    psram_unlock();
    return PSRAM_OK;
}

int psram_esp_cache_clear(bool include_pinned) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    psram_lock();
    int count = 0;
    for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
        if (s_cache[i].active && s_cache[i].complete) {
            if (!include_pinned && (s_cache[i].flags & PSRAM_ESP_CACHE_FLAG_PINNED)) {
                continue;
            }
            free_cache_slot_locked(&s_cache[i]);
            count++;
        }
    }
    psram_unlock();
    return count;
}

int psram_esp_cache_pin(const char *name, bool pinned) {
    if (!psram_esp_available()) { return PSRAM_ENODEV; }
    psram_lock();
    cache_slot_t *s = find_complete_by_name_locked(name);
    if (!s) {
        psram_unlock();
        return PSRAM_ENOENT;
    }
    if (pinned) { s->flags |= PSRAM_ESP_CACHE_FLAG_PINNED; }
    else        { s->flags &= ~PSRAM_ESP_CACHE_FLAG_PINNED; }
    psram_unlock();
    return PSRAM_OK;
}

/* ---- Hex helpers & JSON formatting / WebSocket op dispatch ---------------- */

void psram_esp_sha256_hex(const uint8_t sha[32], char out[65]) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = hx[(sha[i] >> 4) & 0xFu];
        out[i * 2 + 1] = hx[sha[i] & 0xFu];
    }
    out[64] = '\0';
}

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

bool psram_esp_parse_sha256_hex(const char *hex, uint8_t out[32]) {
    if (!hex || !out || strlen(hex) != 64u) { return false; }
    for (int i = 0; i < 32; i++) {
        int hi = hex_nib(hex[i * 2]);
        int lo = hex_nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) { return false; }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static void json_escape(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    size_t o = 0u;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && o + 2u < cap; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') {
                if (o + 3u >= cap) { break; }
                dst[o++] = '\\';
                dst[o++] = (char)c;
            } else if (c >= 0x20u) {
                dst[o++] = (char)c;
            }
        }
    }
    dst[o] = '\0';
}

size_t psram_esp_info_json(char *dst, size_t cap) {
    if (!dst || cap == 0u) { return 0u; }
    psram_esp_stats_t st;
    psram_esp_stats(&st);
    int n = snprintf(dst, cap,
                     "{\"present\":%s,\"cs_pin\":%d,\"size\":%lu,\"used\":%lu,"
                     "\"free\":%lu,\"largest_free\":%lu,\"alloc_count\":%lu,"
                     "\"cache_count\":%u,\"cache_bytes\":%lu}",
                     st.present ? "true" : "false", (int)st.cs_pin,
                     (unsigned long)st.size, (unsigned long)st.used,
                     (unsigned long)st.free, (unsigned long)st.largest_free,
                     (unsigned long)st.alloc_count, (unsigned)st.cache_count,
                     (unsigned long)st.cache_bytes);
    if (n < 0) { dst[0] = '\0'; return 0u; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}

size_t psram_esp_entry_json(const psram_esp_cache_info_t *e, char *dst, size_t cap) {
    if (!e || !dst || cap == 0u) { return 0u; }
    char esc_name[PSRAM_ESP_CACHE_NAME_MAX * 2 + 4];
    char esc_tgt[PSRAM_ESP_CACHE_TARGET_MAX * 2 + 4];
    char sha[65];
    json_escape(esc_name, sizeof esc_name, e->name);
    json_escape(esc_tgt, sizeof esc_tgt, e->target);
    psram_esp_sha256_hex(e->sha256, sha);
    int n = snprintf(dst, cap,
                     "{\"name\":\"%s\",\"path\":\"psram:/%s\",\"target\":\"%s\","
                     "\"size\":%lu,\"sha256\":\"%s\",\"crc32\":\"0x%08lx\","
                     "\"pinned\":%s,\"use_count\":%lu,\"created_ms\":%lu,\"last_used_ms\":%lu}",
                     esc_name, esc_name, esc_tgt,
                     (unsigned long)e->size, sha, (unsigned long)e->crc32,
                     (e->flags & PSRAM_ESP_CACHE_FLAG_PINNED) ? "true" : "false",
                     (unsigned long)e->use_count,
                     (unsigned long)e->created_ms,
                     (unsigned long)e->last_used_ms);
    if (n < 0) { dst[0] = '\0'; return 0u; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}

size_t psram_esp_list_json(char *dst, size_t cap) {
    if (!dst || cap == 0u) { return 0u; }
    char info[320];
    psram_esp_info_json(info, sizeof info);

    int w = snprintf(dst, cap, "{\"present\":%s,\"info\":%s,\"entries\":[",
                     psram_esp_available() ? "true" : "false", info);
    if (w < 0) { dst[0] = '\0'; return 0u; }
    size_t pos = (size_t)w < cap ? (size_t)w : cap - 1u;

    if (psram_esp_available()) {
        psram_esp_cache_info_t e;
        for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
            if (psram_esp_cache_list(i, &e) != PSRAM_OK) { break; }
            char item[360];
            size_t il = psram_esp_entry_json(&e, item, sizeof item);
            size_t need = il + (i > 0u ? 1u : 0u) + 3u;
            if (pos + need >= cap) { break; }
            if (i > 0u) { dst[pos++] = ','; }
            memcpy(dst + pos, item, il);
            pos += il;
        }
    }
    if (pos + 2u < cap) {
        dst[pos++] = ']';
        dst[pos++] = '}';
        dst[pos]   = '\0';
    } else if (cap > 0u) {
        dst[cap - 1u] = '\0';
    }
    return pos;
}

int psram_esp_stat_json(const char *name, const char *sha256_hex, char *dst, size_t cap,
                        const char **err, const char **code) {
    if (!dst || cap == 0u) {
        if (code) { *code = "error"; }
        if (err)  { *err  = "bad buffer"; }
        return -1;
    }
    if (!psram_esp_available()) {
        snprintf(dst, cap, "{\"present\":false,\"found\":false}");
        return 0;
    }
    bool has_name = name && name[0];
    bool has_sha  = sha256_hex && sha256_hex[0];
    if (!has_name && !has_sha) {
        if (code) { *code = "invalid_argument"; }
        if (err)  { *err  = "need \"name\" or \"sha256\""; }
        return -1;
    }
    psram_esp_cache_info_t e;
    int rc = PSRAM_ENOENT;
    if (has_sha) {
        uint8_t want[32];
        if (!psram_esp_parse_sha256_hex(sha256_hex, want)) {
            if (code) { *code = "invalid_argument"; }
            if (err)  { *err  = "sha256 must be 64 hex chars"; }
            return -1;
        }
        rc = psram_esp_cache_find_sha256(want, &e);
    } else {
        rc = psram_esp_cache_stat(name, &e);
    }

    if (rc != PSRAM_OK) {
        snprintf(dst, cap, "{\"present\":true,\"found\":false}");
        return 0;
    }
    char item[360];
    psram_esp_entry_json(&e, item, sizeof item);
    snprintf(dst, cap, "{\"present\":true,\"found\":true,\"entry\":%s}", item);
    return 0;
}

int psram_esp_op_dispatch(const char *op, const char *frame, char *dst, size_t cap,
                          const char **err, const char **code) {
    if (!op || !dst || cap == 0u) {
        if (code) { *code = "error"; }
        if (err)  { *err  = "bad request"; }
        return -1;
    }
    if (strcmp(op, "psram.info") == 0) {
        psram_esp_info_json(dst, cap);
        return 0;
    }
    if (strcmp(op, "psram.list") == 0) {
        psram_esp_list_json(dst, cap);
        return 0;
    }
    if (strcmp(op, "psram.stat") == 0) {
        char name[PSRAM_ESP_CACHE_NAME_MAX] = "";
        char sha_hex[72] = "";
        if (frame) {
            pex_json_str(frame, "params.name", name, sizeof name);
            pex_json_str(frame, "params.sha256", sha_hex, sizeof sha_hex);
        }
        return psram_esp_stat_json(name, sha_hex, dst, cap, err, code);
    }
    if (strcmp(op, "psram.delete") == 0) {
        if (!psram_esp_available()) {
            if (code) { *code = "not_available"; }
            if (err)  { *err  = "no PSRAM detected"; }
            return -1;
        }
        char name[PSRAM_ESP_CACHE_NAME_MAX] = "";
        if (!frame || !pex_json_str(frame, "params.name", name, sizeof name) || !name[0]) {
            if (code) { *code = "invalid_argument"; }
            if (err)  { *err  = "need \"name\""; }
            return -1;
        }
        int rc = psram_esp_cache_delete(name);
        if (rc == PSRAM_ENOENT) {
            if (code) { *code = "not_found"; }
            if (err)  { *err  = "cache entry not found"; }
            return -1;
        }
        if (rc < 0) {
            if (code) { *code = "error"; }
            if (err)  { *err  = "delete failed"; }
            return -1;
        }
        snprintf(dst, cap, "{\"deleted\":true}");
        return 0;
    }
    if (strcmp(op, "psram.clear") == 0) {
        if (!psram_esp_available()) {
            if (code) { *code = "not_available"; }
            if (err)  { *err  = "no PSRAM detected"; }
            return -1;
        }
        int all = 0;
        if (frame) { pex_json_bool(frame, "params.all", &all); }
        int n = psram_esp_cache_clear(all != 0);
        snprintf(dst, cap, "{\"cleared\":%d}", n < 0 ? 0 : n);
        return 0;
    }
    if (strcmp(op, "psram.pin") == 0) {
        if (!psram_esp_available()) {
            if (code) { *code = "not_available"; }
            if (err)  { *err  = "no PSRAM detected"; }
            return -1;
        }
        char name[PSRAM_ESP_CACHE_NAME_MAX] = "";
        int pinned = 1;
        if (!frame || !pex_json_str(frame, "params.name", name, sizeof name) || !name[0]) {
            if (code) { *code = "invalid_argument"; }
            if (err)  { *err  = "need \"name\""; }
            return -1;
        }
        pex_json_bool(frame, "params.pinned", &pinned);
        int rc = psram_esp_cache_pin(name, pinned != 0);
        if (rc == PSRAM_ENOENT) {
            if (code) { *code = "not_found"; }
            if (err)  { *err  = "cache entry not found"; }
            return -1;
        }
        if (rc < 0) {
            if (code) { *code = "error"; }
            if (err)  { *err  = "pin failed"; }
            return -1;
        }
        snprintf(dst, cap, "{\"pinned\":%s}", pinned ? "true" : "false");
        return 0;
    }
    if (code) { *code = "unknown_op"; }
    if (err)  { *err  = "not supported on this image"; }
    return -1;
}

/* ---- PEX Group 19 (psram v1.0) -------------------------------------------- */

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

static void copy_cache_info(const psram_esp_cache_info_t *in, pex_psram_cache_info_t *out) {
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
    psram_esp_stats_t st;
    psram_esp_stats(&st);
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
    if (!psram_esp_available() || n == 0u) { return NULL; }
    return psram_esp_alloc_for(n, pex_self());
}

void pex_psram_free(void *p) {
    psram_esp_free(p);
}

int pex_psram_cache_begin(const char *name, const char *target, uint32_t size, uint32_t flags) {
    return map_psram_rc(psram_esp_cache_begin(name, target, size, flags));
}

int pex_psram_cache_write(int handle, const void *src, uint32_t len) {
    return map_psram_rc(psram_esp_cache_write(handle, src, len));
}

int pex_psram_cache_commit(int handle, const uint8_t *expect_sha256) {
    return map_psram_rc(psram_esp_cache_commit(handle, expect_sha256));
}

void pex_psram_cache_abort(int handle) {
    psram_esp_cache_abort(handle);
}

int pex_psram_cache_stat(const char *name, pex_psram_cache_info_t *out) {
    psram_esp_cache_info_t ci;
    int rc = psram_esp_cache_stat(name, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

int pex_psram_cache_find_sha256(const uint8_t sha256[32], pex_psram_cache_info_t *out) {
    psram_esp_cache_info_t ci;
    int rc = psram_esp_cache_find_sha256(sha256, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

const void *pex_psram_cache_map(const char *name, uint32_t *size_out) {
    return psram_esp_cache_map(name, size_out);
}

int pex_psram_cache_read(const char *name, uint32_t off, void *dst, uint32_t len) {
    return map_psram_rc(psram_esp_cache_read(name, off, dst, len));
}

int pex_psram_cache_list(uint32_t idx, pex_psram_cache_info_t *out) {
    psram_esp_cache_info_t ci;
    int rc = psram_esp_cache_list(idx, &ci);
    if (rc < 0) { return map_psram_rc(rc); }
    if (out) { copy_cache_info(&ci, out); }
    return PEX_OK;
}

int pex_psram_cache_delete(const char *name) {
    return map_psram_rc(psram_esp_cache_delete(name));
}

int pex_psram_cache_pin(const char *name, int pinned) {
    return map_psram_rc(psram_esp_cache_pin(name, pinned != 0));
}
