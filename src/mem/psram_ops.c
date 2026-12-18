/*
 * WebSocket ops for system PSRAM and named content-addressed cache:
 *   psram.info   -> presence, capacity, free/largest_free, cache count/bytes
 *   psram.list   -> list complete cached entries (name, target, size, sha256, crc32, pinned, use_count)
 *   psram.stat   -> look up by name or sha256 (client-side upload deduplication)
 *   psram.delete -> remove one cached entry by name
 *   psram.clear  -> remove all unpinned entries (or all entries if {"all":true})
 *   psram.pin    -> toggle LRU-eviction protection on an entry
 */
#include "mem/psram.h"

#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/ops.h"

static size_t format_entry_json(const psram_cache_info_t *e, char *dst, size_t cap) {
    char esc_name[PSRAM_CACHE_NAME_MAX * 2 + 4];
    char esc_tgt[PSRAM_CACHE_TARGET_MAX * 2 + 4];
    char sha[65];
    api_json_escape(esc_name, sizeof esc_name, e->name);
    api_json_escape(esc_tgt, sizeof esc_tgt, e->target);
    psram_sha256_hex(e->sha256, sha);
    int n = snprintf(dst, cap,
                     "{\"name\":\"%s\",\"path\":\"psram:/%s\",\"target\":\"%s\","
                     "\"size\":%lu,\"sha256\":\"%s\",\"crc32\":\"0x%08lx\","
                     "\"pinned\":%s,\"use_count\":%lu,\"created_ms\":%lu,\"last_used_ms\":%lu}",
                     esc_name, esc_name, esc_tgt,
                     (unsigned long)e->size, sha, (unsigned long)e->crc32,
                     (e->flags & PSRAM_CACHE_FLAG_PINNED) ? "true" : "false",
                     (unsigned long)e->use_count,
                     (unsigned long)e->created_ms,
                     (unsigned long)e->last_used_ms);
    if (n < 0) { dst[0] = 0; return 0u; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}

static void op_psram_info(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char buf[320];
    psram_info_json(buf, sizeof buf);
    api_reply_ok(reply, ctx, id, buf);
}

static void op_psram_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char *out = api_scratch();
    size_t cap = api_scratch_size();
    char info[320];
    psram_info_json(info, sizeof info);

    size_t pos = (size_t)snprintf(out, cap, "{\"present\":%s,\"info\":%s,\"entries\":[",
                                  psram_available() ? "true" : "false", info);
    if (psram_available()) {
        psram_cache_info_t e;
        for (uint32_t i = 0; i < PSRAM_CACHE_MAX_ENTRIES; i++) {
            if (psram_cache_list(i, &e) != PSRAM_OK) { break; }
            if (i > 0u && pos + 2u < cap) { out[pos++] = ','; }
            char item[360];
            size_t il = format_entry_json(&e, item, sizeof item);
            if (pos + il + 4u >= cap) { break; }
            memcpy(out + pos, item, il);
            pos += il;
        }
    }
    if (pos + 3u < cap) {
        out[pos++] = ']';
        out[pos++] = '}';
        out[pos] = '\0';
    }
    api_reply_ok(reply, ctx, id, out);
}

static void op_psram_stat(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!psram_available()) {
        api_reply_ok(reply, ctx, id, "{\"present\":false,\"found\":false}");
        return;
    }
    char name[PSRAM_CACHE_NAME_MAX] = "";
    char sha_hex[72] = "";
    bool has_name = api_json_str(params, "name", name, sizeof name) && name[0];
    bool has_sha  = api_json_str(params, "sha256", sha_hex, sizeof sha_hex) && sha_hex[0];
    if (!has_name && !has_sha) {
        api_reply_err(reply, ctx, id, "invalid_argument", "need \"name\" or \"sha256\"");
        return;
    }

    psram_cache_info_t e;
    int rc = PSRAM_ENOENT;
    if (has_sha) {
        uint8_t want[32];
        if (!psram_parse_sha256_hex(sha_hex, want)) {
            api_reply_err(reply, ctx, id, "invalid_argument", "sha256 must be 64 hex chars");
            return;
        }
        rc = psram_cache_find_sha256(want, &e);
    } else if (has_name) {
        rc = psram_cache_stat(name, &e);
    }

    if (rc != PSRAM_OK) {
        api_reply_ok(reply, ctx, id, "{\"present\":true,\"found\":false}");
        return;
    }

    char item[360];
    format_entry_json(&e, item, sizeof item);
    char out[420];
    snprintf(out, sizeof out, "{\"present\":true,\"found\":true,\"entry\":%s}", item);
    api_reply_ok(reply, ctx, id, out);
}

static void op_psram_delete(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!psram_available()) {
        api_reply_err(reply, ctx, id, "not_available", "no PSRAM detected");
        return;
    }
    char name[PSRAM_CACHE_NAME_MAX] = "";
    if (!api_json_str(params, "name", name, sizeof name) || !name[0]) {
        api_reply_err(reply, ctx, id, "invalid_argument", "need \"name\"");
        return;
    }
    int rc = psram_cache_delete(name);
    if (rc == PSRAM_ENOENT) {
        api_reply_err(reply, ctx, id, "not_found", "cache entry not found");
        return;
    }
    if (rc < 0) {
        api_reply_err(reply, ctx, id, "error", "delete failed");
        return;
    }
    api_reply_ok(reply, ctx, id, "{\"deleted\":true}");
}

static void op_psram_clear(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!psram_available()) {
        api_reply_err(reply, ctx, id, "not_available", "no PSRAM detected");
        return;
    }
    bool all = false;
    api_json_bool(params, "all", &all);
    int n = psram_cache_clear(all);
    char out[64];
    snprintf(out, sizeof out, "{\"cleared\":%d}", n < 0 ? 0 : n);
    api_reply_ok(reply, ctx, id, out);
}

static void op_psram_pin(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!psram_available()) {
        api_reply_err(reply, ctx, id, "not_available", "no PSRAM detected");
        return;
    }
    char name[PSRAM_CACHE_NAME_MAX] = "";
    bool pinned = true;
    if (!api_json_str(params, "name", name, sizeof name) || !name[0]) {
        api_reply_err(reply, ctx, id, "invalid_argument", "need \"name\"");
        return;
    }
    api_json_bool(params, "pinned", &pinned);
    int rc = psram_cache_pin(name, pinned);
    if (rc == PSRAM_ENOENT) {
        api_reply_err(reply, ctx, id, "not_found", "cache entry not found");
        return;
    }
    if (rc < 0) {
        api_reply_err(reply, ctx, id, "error", "pin failed");
        return;
    }
    char out[64];
    snprintf(out, sizeof out, "{\"pinned\":%s}", pinned ? "true" : "false");
    api_reply_ok(reply, ctx, id, out);
}

static const op_def_t psram_ops[] = {
    { "psram.info",   op_psram_info   },
    { "psram.list",   op_psram_list   },
    { "psram.stat",   op_psram_stat   },
    { "psram.delete", op_psram_delete },
    { "psram.clear",  op_psram_clear  },
    { "psram.pin",    op_psram_pin    },
    { NULL, NULL }
};

static const char *const psram_topics[] = { NULL };

const op_module_t op_module_psram = {
    .ns     = "psram",
    .ops    = psram_ops,
    .topics = psram_topics,
    .init   = NULL,
};
