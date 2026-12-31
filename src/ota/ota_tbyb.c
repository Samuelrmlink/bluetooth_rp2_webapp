/*
 * BTGW-OTA v1 persistent checkpoint, crash-safe config rollback, and
 * cooperative non-blocking Self-TBYB + post-confirm execution engine.
 */
#include "ota/ota_tbyb.h"

#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("autoconf.h")
#include "autoconf.h"
#endif
#endif

#ifndef CONFIG_OTA_TBYB_REVERT_S
#define CONFIG_OTA_TBYB_REVERT_S 180
#endif

#define TBYB_STATE_JSON_CAP             3072u
#define TBYB_COOP_CHUNK                 2048u
#define TBYB_COPROC_FLASH_TIMEOUT_MS    120000u
#define TBYB_COPROC_ROLLBACK_TIMEOUT_MS  90000u

enum {
    SUB_INIT = 0,
    SUB_DELTA_VERIFY_BASE,
    SUB_DELTA_OPEN,
    SUB_DELTA_FEED,
    SUB_DELTA_FINISH,
    SUB_DELTA_COMMIT,
    SUB_PEX_INSTALL_PATCHED,
    SUB_PEX_FINALIZE,
    SUB_SD_COPY_STREAM,
    SUB_SD_COPY_FINISH,
};

/* ---------- Tiny zero-heap JSON parser for state.json ---------- */

typedef struct {
    const char *p;
    const char *end;
    int         depth;
} sjp_t;

static void sjp_ws(sjp_t *j) {
    while (j->p < j->end) {
        char c = *j->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') j->p++;
        else break;
    }
}

static bool sjp_eat(sjp_t *j, char ch) {
    sjp_ws(j);
    if (j->p < j->end && *j->p == ch) { j->p++; return true; }
    return false;
}

static bool sjp_str(sjp_t *j, char *out, size_t cap) {
    sjp_ws(j);
    if (j->p >= j->end || *j->p != '"') return false;
    j->p++;
    size_t w = 0;
    while (j->p < j->end) {
        char c = *j->p++;
        if (c == '"') {
            if (out && cap > 0) out[w] = '\0';
            return true;
        }
        if (c == '\\') {
            if (j->p >= j->end) return false;
            char e = *j->p++;
            switch (e) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            default:   c = e;    break;
            }
        }
        if (out && cap > 0) {
            if (w + 1u >= cap) return false;
            out[w++] = c;
        }
    }
    return false;
}

static bool sjp_bool(sjp_t *j, bool *out) {
    sjp_ws(j);
    if ((size_t)(j->end - j->p) >= 4u && memcmp(j->p, "true", 4) == 0) {
        j->p += 4; *out = true; return true;
    }
    if ((size_t)(j->end - j->p) >= 5u && memcmp(j->p, "false", 5) == 0) {
        j->p += 5; *out = false; return true;
    }
    return false;
}

static bool sjp_i32(sjp_t *j, int32_t *out) {
    sjp_ws(j);
    bool neg = false;
    if (j->p < j->end && *j->p == '-') { neg = true; j->p++; }
    if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
    int64_t v = 0;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
        v = v * 10 + (*j->p - '0');
        if (v > INT32_MAX) return false;
        j->p++;
    }
    *out = neg ? (int32_t)(-v) : (int32_t)v;
    return true;
}

static bool sjp_u32(sjp_t *j, uint32_t *out) {
    sjp_ws(j);
    if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
    uint64_t v = 0;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
        v = v * 10u + (uint64_t)(*j->p - '0');
        if (v > UINT32_MAX) return false;
        j->p++;
    }
    *out = (uint32_t)v;
    return true;
}

static bool sjp_skip(sjp_t *j);

static bool sjp_skip_obj(sjp_t *j) {
    if (++j->depth > 12) return false;
    if (!sjp_eat(j, '{')) return false;
    if (sjp_eat(j, '}')) { j->depth--; return true; }
    for (;;) {
        if (!sjp_str(j, NULL, 0) || !sjp_eat(j, ':') || !sjp_skip(j)) return false;
        if (sjp_eat(j, ',')) continue;
        if (sjp_eat(j, '}')) { j->depth--; return true; }
        return false;
    }
}

static bool sjp_skip_arr(sjp_t *j) {
    if (++j->depth > 12) return false;
    if (!sjp_eat(j, '[')) return false;
    if (sjp_eat(j, ']')) { j->depth--; return true; }
    for (;;) {
        if (!sjp_skip(j)) return false;
        if (sjp_eat(j, ',')) continue;
        if (sjp_eat(j, ']')) { j->depth--; return true; }
        return false;
    }
}

static bool sjp_skip(sjp_t *j) {
    sjp_ws(j);
    if (j->p >= j->end) return false;
    char c = *j->p;
    if (c == '"') return sjp_str(j, NULL, 0);
    if (c == '{') return sjp_skip_obj(j);
    if (c == '[') return sjp_skip_arr(j);
    if (c == 't' && (size_t)(j->end - j->p) >= 4u && memcmp(j->p, "true", 4) == 0) { j->p += 4; return true; }
    if (c == 'f' && (size_t)(j->end - j->p) >= 5u && memcmp(j->p, "false", 5) == 0) { j->p += 5; return true; }
    if (c == 'n' && (size_t)(j->end - j->p) >= 4u && memcmp(j->p, "null", 4) == 0) { j->p += 4; return true; }
    if (c == '-' || (c >= '0' && c <= '9')) {
        if (*j->p == '-') j->p++;
        while (j->p < j->end && (*j->p >= '0' && *j->p <= '9')) j->p++;
        return true;
    }
    return false;
}

static bool parse_str_array(sjp_t *j, char arr[][OTA_PKG_PATH_MAX], uint8_t *cnt, uint8_t cap) {
    *cnt = 0;
    if (!sjp_eat(j, '[')) return false;
    if (sjp_eat(j, ']')) return true;
    for (;;) {
        if (*cnt >= cap) return false;
        if (!sjp_str(j, arr[*cnt], OTA_PKG_PATH_MAX)) return false;
        (*cnt)++;
        if (sjp_eat(j, ',')) continue;
        return sjp_eat(j, ']');
    }
}

/* ---------- ota/state.json serialization / deserialization ---------- */

int ota_tbyb_state_serialize(const ota_tbyb_state_t *st, char *dst, size_t cap) {
    if (!st || !dst || cap == 0) return OTA_TBYB_ERR_ARG;
    char mhex[65] = "";
    if (st->has_manifest_sha256) {
        ota_hex_encode(st->manifest_sha256, 32, mhex);
    }
    int pos = snprintf(
        dst, cap,
        "{\"schema\":\"btgw.ota.state.v1\",\"pkg_id\":\"%s\",\"version\":\"%s\","
        "\"mode\":\"%s\",\"tar_path\":\"%s\",\"manifest_sha256\":\"%s\","
        "\"phase\":\"%s\",\"next_step\":%u,\"armed_slot\":%d,\"prev_slot\":%d,"
        "\"has_fw_flash\":%s,\"coproc_flashed\":%s,\"coproc_rollback_needed\":%s,"
        "\"coproc_target\":\"%s\",\"cfg_backed_up\":[",
        st->pkg_id,
        st->version,
        st->mode == OTA_PKG_MODE_SD ? "sd" : "stream",
        st->tar_path,
        mhex,
        ota_phase_name(st->phase),
        (unsigned)st->next_step,
        (int)st->armed_slot,
        (int)st->prev_slot,
        st->has_fw_flash ? "true" : "false",
        st->coproc_flashed ? "true" : "false",
        st->coproc_rollback_needed ? "true" : "false",
        ota_coproc_target_name((ota_coproc_target_t)st->coproc_target));
    if (pos < 0 || (size_t)pos >= cap) return OTA_TBYB_ERR_IO;

    for (uint8_t i = 0; i < st->cfg_backed_up_count; i++) {
        int n = snprintf(dst + pos, cap - (size_t)pos, "%s\"%s\"",
                         i ? "," : "", st->cfg_backed_up[i]);
        if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
        pos += n;
    }
    int n = snprintf(dst + pos, cap - (size_t)pos, "],\"cfg_created\":[");
    if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
    pos += n;

    for (uint8_t i = 0; i < st->cfg_created_count; i++) {
        n = snprintf(dst + pos, cap - (size_t)pos, "%s\"%s\"",
                     i ? "," : "", st->cfg_created[i]);
        if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
        pos += n;
    }
    n = snprintf(dst + pos, cap - (size_t)pos, "],\"step_offsets\":[");
    if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
    pos += n;

    for (uint8_t i = 0; i < st->step_offset_count; i++) {
        n = snprintf(dst + pos, cap - (size_t)pos, "%s%lu",
                     i ? "," : "", (unsigned long)st->step_offsets[i]);
        if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
        pos += n;
    }
    n = snprintf(dst + pos, cap - (size_t)pos,
                 "],\"tbyb_deadline_ms\":%lu,\"error\":\"%s\"}",
                 (unsigned long)st->tbyb_deadline_ms,
                 st->error);
    if (n < 0 || (size_t)(pos + n) >= cap) return OTA_TBYB_ERR_IO;
    pos += n;
    return pos;
}

int ota_tbyb_state_deserialize(const char *json, size_t len, ota_tbyb_state_t *out) {
    if (!json || len == 0 || !out) return OTA_TBYB_ERR_ARG;
    memset(out, 0, sizeof *out);
    out->armed_slot = -1;
    out->prev_slot = -1;

    sjp_t j = { .p = json, .end = json + len, .depth = 0 };
    if (!sjp_eat(&j, '{')) return OTA_TBYB_ERR_STATE;
    if (!sjp_eat(&j, '}')) {
        for (;;) {
            char key[32];
            if (!sjp_str(&j, key, sizeof key) || !sjp_eat(&j, ':')) return OTA_TBYB_ERR_STATE;
            if (strcmp(key, "schema") == 0) {
                if (!sjp_str(&j, out->schema, sizeof out->schema)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "pkg_id") == 0) {
                if (!sjp_str(&j, out->pkg_id, sizeof out->pkg_id)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "version") == 0) {
                if (!sjp_str(&j, out->version, sizeof out->version)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "mode") == 0) {
                char mv[16];
                if (!sjp_str(&j, mv, sizeof mv)) return OTA_TBYB_ERR_STATE;
                out->mode = (strcmp(mv, "sd") == 0) ? OTA_PKG_MODE_SD : OTA_PKG_MODE_STREAM;
            } else if (strcmp(key, "tar_path") == 0) {
                if (!sjp_str(&j, out->tar_path, sizeof out->tar_path)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "manifest_sha256") == 0) {
                char hex[72];
                if (!sjp_str(&j, hex, sizeof hex)) return OTA_TBYB_ERR_STATE;
                if (hex[0]) {
                    if (!ota_hex_decode(hex, out->manifest_sha256, 32)) return OTA_TBYB_ERR_STATE;
                    out->has_manifest_sha256 = true;
                }
            } else if (strcmp(key, "phase") == 0) {
                char pv[32];
                if (!sjp_str(&j, pv, sizeof pv)) return OTA_TBYB_ERR_STATE;
                out->phase = ota_phase_from_name(pv);
            } else if (strcmp(key, "next_step") == 0) {
                uint32_t v = 0;
                if (!sjp_u32(&j, &v) || v > OTA_PKG_MAX_STEPS) return OTA_TBYB_ERR_STATE;
                out->next_step = (uint8_t)v;
            } else if (strcmp(key, "armed_slot") == 0) {
                int32_t v = 0;
                if (!sjp_i32(&j, &v) || v < -1 || v > 127) return OTA_TBYB_ERR_STATE;
                out->armed_slot = (int8_t)v;
            } else if (strcmp(key, "prev_slot") == 0) {
                int32_t v = 0;
                if (!sjp_i32(&j, &v) || v < -1 || v > 127) return OTA_TBYB_ERR_STATE;
                out->prev_slot = (int8_t)v;
            } else if (strcmp(key, "has_fw_flash") == 0) {
                if (!sjp_bool(&j, &out->has_fw_flash)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "coproc_flashed") == 0) {
                if (!sjp_bool(&j, &out->coproc_flashed)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "coproc_rollback_needed") == 0) {
                if (!sjp_bool(&j, &out->coproc_rollback_needed)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "coproc_target") == 0) {
                char tv[24];
                if (!sjp_str(&j, tv, sizeof tv)) return OTA_TBYB_ERR_STATE;
                out->coproc_target = (uint8_t)ota_coproc_target_from_name(tv);
            } else if (strcmp(key, "cfg_backed_up") == 0) {
                if (!parse_str_array(&j, out->cfg_backed_up, &out->cfg_backed_up_count,
                                     OTA_PKG_MAX_CFGS)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "cfg_created") == 0) {
                if (!parse_str_array(&j, out->cfg_created, &out->cfg_created_count,
                                     OTA_PKG_MAX_CFGS)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "step_offsets") == 0) {
                out->step_offset_count = 0;
                if (!sjp_eat(&j, '[')) return OTA_TBYB_ERR_STATE;
                if (!sjp_eat(&j, ']')) {
                    for (;;) {
                        if (out->step_offset_count >= OTA_PKG_MAX_STEPS) return OTA_TBYB_ERR_STATE;
                        if (!sjp_u32(&j, &out->step_offsets[out->step_offset_count])) {
                            return OTA_TBYB_ERR_STATE;
                        }
                        out->step_offset_count++;
                        if (sjp_eat(&j, ',')) continue;
                        if (!sjp_eat(&j, ']')) return OTA_TBYB_ERR_STATE;
                        break;
                    }
                }
            } else if (strcmp(key, "tbyb_deadline_ms") == 0) {
                if (!sjp_u32(&j, &out->tbyb_deadline_ms)) return OTA_TBYB_ERR_STATE;
            } else if (strcmp(key, "error") == 0) {
                if (!sjp_str(&j, out->error, sizeof out->error)) return OTA_TBYB_ERR_STATE;
            } else {
                if (!sjp_skip(&j)) return OTA_TBYB_ERR_STATE;
            }
            if (sjp_eat(&j, ',')) continue;
            if (!sjp_eat(&j, '}')) return OTA_TBYB_ERR_STATE;
            break;
        }
    }
    if (strcmp(out->schema, "btgw.ota.state.v1") != 0) return OTA_TBYB_ERR_STATE;
    return OTA_TBYB_OK;
}

/* ---------- LittleFS helpers ---------- */

static void ensure_parents_io(const ota_tbyb_io_t *io, const char *path) {
    if (!io->fs_mkdir || !path) return;
    char dir[OTA_PKG_PATH_MAX + 8];
    size_t n = strlen(path);
    if (n >= sizeof dir) return;
    memcpy(dir, path, n + 1);
    for (char *c = dir; *c; c++) {
        if (*c == '/') {
            *c = '\0';
            if (dir[0]) (void)io->fs_mkdir(io->ctx, dir);
            *c = '/';
        }
    }
}

static int write_atomic_io(const ota_tbyb_io_t *io, const char *dst,
                           const uint8_t *data, size_t len) {
    if (!io->fs_open_write || !io->fs_write || !io->fs_close || !io->fs_replace) {
        return OTA_TBYB_ERR_IO;
    }
    char tmp[OTA_PKG_PATH_MAX + 8];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    if (n <= 0 || (size_t)n >= sizeof tmp) return OTA_TBYB_ERR_IO;
    ensure_parents_io(io, dst);
    void *h = io->fs_open_write(io->ctx, tmp);
    if (!h) return OTA_TBYB_ERR_IO;
    if (len > 0 && io->fs_write(io->ctx, h, data, len) < 0) {
        (void)io->fs_close(io->ctx, h, true);
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_TBYB_ERR_IO;
    }
    if (io->fs_close(io->ctx, h, false) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_TBYB_ERR_IO;
    }
    if (io->fs_replace(io->ctx, tmp, dst) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_TBYB_ERR_IO;
    }
    return OTA_TBYB_OK;
}

int ota_tbyb_state_load(const ota_tbyb_io_t *io, ota_tbyb_state_t *out) {
    if (!io || !out || !io->fs_open_read || !io->fs_read || !io->fs_close) {
        return OTA_TBYB_ERR_ARG;
    }
    size_t sz = 0;
    void *h = io->fs_open_read(io->ctx, "ota/state.json", &sz);
    if (!h) return OTA_TBYB_ERR_STATE;
    char buf[TBYB_STATE_JSON_CAP];
    size_t fill = 0;
    while (fill + 1u < sizeof buf) {
        int r = io->fs_read(io->ctx, h, (uint8_t *)buf + fill, sizeof(buf) - 1u - fill);
        if (r < 0) {
            (void)io->fs_close(io->ctx, h, false);
            return OTA_TBYB_ERR_IO;
        }
        if (r == 0) break;
        fill += (size_t)r;
    }
    (void)io->fs_close(io->ctx, h, false);
    buf[fill] = '\0';
    return ota_tbyb_state_deserialize(buf, fill, out);
}

int ota_tbyb_state_save(const ota_tbyb_io_t *io, const ota_tbyb_state_t *st) {
    if (!io || !st) return OTA_TBYB_ERR_ARG;
    char buf[TBYB_STATE_JSON_CAP];
    int len = ota_tbyb_state_serialize(st, buf, sizeof buf);
    if (len < 0) return len;
    return write_atomic_io(io, "ota/state.json", (const uint8_t *)buf, (size_t)len);
}

/* ---------- Cleanup & Rollback helpers ---------- */

static void cleanup_stage_and_pending(const ota_tbyb_io_t *io, bool discard_coproc) {
    if (io->fs_remove) {
        for (uint8_t i = 0; i < OTA_PKG_MAX_STEPS; i++) {
            char sp[40];
            snprintf(sp, sizeof sp, "ota/stage/%u.bin", (unsigned)i);
            (void)io->fs_remove(io->ctx, sp);
            snprintf(sp, sizeof sp, "ota/stage/deltas/%u.btgd", (unsigned)i);
            (void)io->fs_remove(io->ctx, sp);
        }
        (void)io->fs_remove(io->ctx, "ota/stage/pex_patch.tmp");
        (void)io->fs_remove(io->ctx, "ota/manifest.json");
        (void)io->fs_remove(io->ctx, "ota/manifest.json.tmp");
        if (discard_coproc) {
            (void)io->fs_remove(io->ctx, "fw/c6/pending.bin.z");
            (void)io->fs_remove(io->ctx, "fw/c6/pending.bin");
            (void)io->fs_remove(io->ctx, "fw/cyw43/pending.bin.z");
            (void)io->fs_remove(io->ctx, "fw/cyw43/pending.bin");
        }
    }
    if (io->fs_remove_tree) {
        (void)io->fs_remove_tree(io->ctx, "ota/stage");
    }
    if (discard_coproc && io->discard_pending_coproc) {
        io->discard_pending_coproc(io->ctx);
    }
}

static void delete_backups(const ota_tbyb_io_t *io, ota_tbyb_state_t *st) {
    if (io->fs_remove) {
        for (uint8_t i = 0; i < st->cfg_backed_up_count; i++) {
            char bak[OTA_PKG_PATH_MAX + 12];
            int n = snprintf(bak, sizeof bak, "ota/bak/%s", st->cfg_backed_up[i]);
            if (n > 0 && (size_t)n < sizeof bak) {
                (void)io->fs_remove(io->ctx, bak);
            }
        }
    }
    if (io->fs_remove_tree) {
        (void)io->fs_remove_tree(io->ctx, "ota/bak");
    }
    st->cfg_backed_up_count = 0;
    st->cfg_created_count = 0;
}

static void restore_configs(const ota_tbyb_io_t *io, ota_tbyb_state_t *st) {
    /* Restore every backed-up config atomically via fs_replace */
    for (uint8_t i = 0; i < st->cfg_backed_up_count; i++) {
        char bak[OTA_PKG_PATH_MAX + 12];
        int n = snprintf(bak, sizeof bak, "ota/bak/%s", st->cfg_backed_up[i]);
        if (n > 0 && (size_t)n < sizeof bak) {
            size_t sz = 0;
            if (io->fs_stat && io->fs_stat(io->ctx, bak, &sz) == 0 && io->fs_replace) {
                ensure_parents_io(io, st->cfg_backed_up[i]);
                (void)io->fs_replace(io->ctx, bak, st->cfg_backed_up[i]);
            }
        }
    }
    /* Remove every newly created config */
    if (io->fs_remove) {
        for (uint8_t i = 0; i < st->cfg_created_count; i++) {
            (void)io->fs_remove(io->ctx, st->cfg_created[i]);
        }
    }
    if (io->fs_remove_tree) {
        (void)io->fs_remove_tree(io->ctx, "ota/bak");
    }
    st->cfg_backed_up_count = 0;
    st->cfg_created_count = 0;
}

static void emit_done_ev(const ota_tbyb_io_t *io, const ota_tbyb_state_t *st,
                         bool ok, uint8_t steps_done, uint32_t elapsed_ms) {
    if (!io->emit_event) return;
    char buf[384];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.done\",\"ok\":%s,\"pkg_id\":\"%s\",\"phase\":\"%s\","
             "\"version\":\"%s\",\"steps_done\":%u,\"elapsed_ms\":%lu,\"error\":\"%s\"}",
             ok ? "true" : "false",
             st->pkg_id,
             ota_phase_name(st->phase),
             st->version,
             (unsigned)steps_done,
             (unsigned long)elapsed_ms,
             st->error);
    io->emit_event(io->ctx, "ota.done", buf);
}

/* ---------- Early-boot crash / watchdog / power-loss recovery ---------- */

int ota_tbyb_boot_recover(const ota_tbyb_io_t *io) {
    if (!io) return OTA_TBYB_ERR_ARG;
    ota_tbyb_state_t st;
    if (ota_tbyb_state_load(io, &st) != OTA_TBYB_OK) {
        return 0; /* No active state file */
    }

    bool in_trial = (st.phase == OTA_PHASE_ARMED ||
                     st.phase == OTA_PHASE_TRIAL_BOOT ||
                     st.phase == OTA_PHASE_PROBING_TBYB ||
                     st.phase == OTA_PHASE_AWAITING_CONFIRM ||
                     st.phase == OTA_PHASE_REVERTING ||
                     st.phase == OTA_PHASE_ROLLING_BACK_COPROC ||
                     (st.phase == OTA_PHASE_FLASHING_COPROC &&
                      (st.coproc_rollback_needed || st.has_fw_flash ||
                       st.cfg_backed_up_count > 0 || st.cfg_created_count > 0)));
    if (!in_trial) {
        return 0;
    }

    /* Already recovered on the previous slot and awaiting coproc rollback in
     * ota_tbyb_init()/poll() — make boot_recover() cleanly idempotent. */
    if (st.phase == OTA_PHASE_ROLLING_BACK_COPROC && !st.has_fw_flash &&
        st.cfg_backed_up_count == 0 && st.cfg_created_count == 0) {
        return 0;
    }

    bool buy_pend = io->buy_pending ? io->buy_pending(io->ctx) : false;
    /* If the new slot IS running in TBYB pending state, do NOT revert here —
     * normal ota_tbyb_init/poll will supervise the trial boot. */
    if (st.has_fw_flash && buy_pend) {
        return 0;
    }

    /* Previous slot booted after hard crash / watchdog / power loss (or a
     * config-only trial lost power before confirming). Restore configs NOW
     * BEFORE wifi_init() / wg_init()! */
    restore_configs(io, &st);
    cleanup_stage_and_pending(io, true);

    bool needs_coproc_rb = st.coproc_flashed || st.coproc_rollback_needed ||
                           st.phase == OTA_PHASE_FLASHING_COPROC ||
                           st.phase == OTA_PHASE_ROLLING_BACK_COPROC;
    if (!st.error[0] || st.phase != OTA_PHASE_ROLLING_BACK_COPROC) {
        snprintf(st.error, sizeof st.error, "crash_or_watchdog");
    }

    if (needs_coproc_rb) {
        /* Preserve rolling_back_coproc so the recovered previous RP2350 slot
         * invokes esp_flasher.rollback during ota_tbyb_poll() without rebooting
         * the RP2350 again. */
        st.phase = OTA_PHASE_ROLLING_BACK_COPROC;
        st.coproc_rollback_needed = true;
        st.has_fw_flash = false;
        (void)ota_tbyb_state_save(io, &st);
        return 1;
    }

    st.phase = OTA_PHASE_REVERTED;
    (void)ota_tbyb_state_save(io, &st);
    emit_done_ev(io, &st, false, 0, 0);
    return 1;
}

/* ---------- Manifest loader (Mode A direct from SD .tar, Mode B from LFS) ---------- */

static bool parse_tar_octal(const uint8_t *p, size_t n, uint32_t *out) {
    size_t i = 0;
    while (i < n && p[i] == ' ') i++;
    if (i == n || p[i] < '0' || p[i] > '7') return false;
    uint64_t v = 0;
    while (i < n && p[i] >= '0' && p[i] <= '7') {
        v = (v << 3) | (uint64_t)(p[i] - '0');
        if (v > UINT32_MAX) return false;
        i++;
    }
    *out = (uint32_t)v;
    return true;
}

static int load_manifest(ota_tbyb_t *t) {
    /* Use instance-owned scratch buffer (lives in PSRAM or transient heap on
     * embedded targets rather than permanent static BSS). */
    uint8_t *mbuf = t->manifest_scratch;
    uint32_t mlen = 0;

    if (t->state.mode == OTA_PKG_MODE_SD) {
        if (!t->io.sd_read_at || !t->state.tar_path[0]) return OTA_TBYB_ERR_MANIFEST;
        uint8_t hdr[512];
        int r = t->io.sd_read_at(t->io.ctx, t->state.tar_path, 0, hdr, 512);
        if (r != 512 || !ota_pkg_detect_ustar(hdr, 512)) return OTA_TBYB_ERR_MANIFEST;
        if (strncmp((const char *)hdr, "manifest.json", 13) != 0 || hdr[13] != '\0') {
            return OTA_TBYB_ERR_MANIFEST;
        }
        if (!parse_tar_octal(hdr + 124, 12, &mlen) || mlen == 0 || mlen > OTA_PKG_MANIFEST_MAX) {
            return OTA_TBYB_ERR_MANIFEST;
        }
        uint32_t got = 0;
        while (got < mlen) {
            int n = t->io.sd_read_at(t->io.ctx, t->state.tar_path, 512u + got,
                                     mbuf + got, mlen - got);
            if (n <= 0) return OTA_TBYB_ERR_IO;
            got += (uint32_t)n;
        }
    } else {
        if (!t->io.fs_open_read || !t->io.fs_read || !t->io.fs_close) return OTA_TBYB_ERR_IO;
        size_t sz = 0;
        void *h = t->io.fs_open_read(t->io.ctx, "ota/manifest.json", &sz);
        if (!h) return OTA_TBYB_ERR_MANIFEST;
        while (mlen < OTA_PKG_MANIFEST_MAX) {
            int n = t->io.fs_read(t->io.ctx, h, mbuf + mlen, OTA_PKG_MANIFEST_MAX - mlen);
            if (n < 0) { (void)t->io.fs_close(t->io.ctx, h, false); return OTA_TBYB_ERR_IO; }
            if (n == 0) break;
            mlen += (uint32_t)n;
        }
        (void)t->io.fs_close(t->io.ctx, h, false);
        if (mlen == 0) return OTA_TBYB_ERR_MANIFEST;
    }

    mbuf[mlen] = '\0';
    if (t->state.has_manifest_sha256) {
        uint8_t digest[32];
        sha256(mbuf, mlen, digest);
        if (memcmp(digest, t->state.manifest_sha256, 32) != 0) {
            return OTA_TBYB_ERR_MANIFEST;
        }
    }

    char err[64] = "";
    if (ota_pkg_parse_manifest((const char *)mbuf, mlen, &t->manifest, err, sizeof err) != OTA_PKG_OK) {
        return OTA_TBYB_ERR_MANIFEST;
    }

    /* Restore Mode A tar member byte offsets recorded in state.json */
    uint8_t n_off = t->state.step_offset_count < t->manifest.step_count
                        ? t->state.step_offset_count
                        : t->manifest.step_count;
    for (uint8_t i = 0; i < n_off; i++) {
        t->manifest.steps[i].tar_data_off = t->state.step_offsets[i];
    }

    t->manifest_loaded = true;
    return OTA_TBYB_OK;
}

/* ---------- Status & Event formatting ---------- */

size_t ota_tbyb_status_json(const ota_tbyb_t *t, uint32_t now_ms, char *dst, size_t cap) {
    if (!t || !dst || cap == 0) return 0;
    uint32_t rem_s = 0;
    if (t->state.phase == OTA_PHASE_TRIAL_BOOT ||
        t->state.phase == OTA_PHASE_PROBING_TBYB ||
        t->state.phase == OTA_PHASE_AWAITING_CONFIRM) {
        uint32_t elapsed = (uint32_t)(now_ms - t->start_ms);
        if (elapsed < t->timeout_ms) {
            rem_s = (t->timeout_ms - elapsed + 999u) / 1000u;
        }
    }
    int pos = snprintf(
        dst, cap,
        "{\"ev\":\"ota.state\",\"pkg_id\":\"%s\",\"phase\":\"%s\","
        "\"tbyb_mode\":\"%s\",\"tbyb_remaining_s\":%lu,\"gates\":[",
        t->state.pkg_id,
        ota_phase_name(t->state.phase),
        ota_tbyb_mode_name(t->manifest.tbyb.mode),
        (unsigned long)rem_s);
    if (pos < 0 || (size_t)pos >= cap) { dst[0] = '\0'; return 0; }

    for (uint8_t i = 0; i < t->manifest.tbyb.gate_count; i++) {
        const ota_tbyb_gate_t *g = &t->manifest.tbyb.gates[i];
        int n = 0;
        if (g->type == OTA_GATE_UPLINK) {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"uplink\",\"interface\":\"%s\",\"state\":\"%s\"}",
                         i ? "," : "", g->interface_name, ota_gate_state_name(t->gate_states[i]));
        } else if (g->type == OTA_GATE_ICMP_PING) {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"icmp_ping\",\"host\":\"%s\",\"state\":\"%s\",\"ok\":%u,\"need\":%u}",
                         i ? "," : "", g->host, ota_gate_state_name(t->gate_states[i]),
                         (unsigned)t->gate_ok_counts[i], (unsigned)g->count);
        } else if (g->type == OTA_GATE_TCP_CONNECT) {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"tcp_connect\",\"host\":\"%s\",\"port\":%u,\"state\":\"%s\"}",
                         i ? "," : "", g->host, (unsigned)g->port,
                         ota_gate_state_name(t->gate_states[i]));
        } else if (g->type == OTA_GATE_HTTP_PROBE) {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"http_probe\",\"url\":\"%s\",\"state\":\"%s\"}",
                         i ? "," : "", g->host, ota_gate_state_name(t->gate_states[i]));
        } else if (g->type == OTA_GATE_PIPE_CLIENT) {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"pipe_client\",\"transport\":\"%s\",\"state\":\"%s\"}",
                         i ? "," : "", g->transport, ota_gate_state_name(t->gate_states[i]));
        } else {
            n = snprintf(dst + pos, cap - (size_t)pos,
                         "%s{\"type\":\"%s\",\"state\":\"%s\"}",
                         i ? "," : "", ota_gate_type_name(g->type),
                         ota_gate_state_name(t->gate_states[i]));
        }
        if (n < 0 || (size_t)(pos + n) >= cap) break;
        pos += n;
    }

    int n = snprintf(dst + pos, cap - (size_t)pos, "]}");
    if (n > 0 && (size_t)(pos + n) < cap) pos += n;
    return (size_t)pos;
}

static void emit_state(ota_tbyb_t *t, uint32_t now_ms) {
    if (!t->io.emit_event) return;
    char buf[768];
    ota_tbyb_status_json(t, now_ms, buf, sizeof buf);
    t->io.emit_event(t->io.ctx, "ota.state", buf);
}

static void emit_step_progress(ota_tbyb_t *t, const ota_pkg_step_t *st,
                               uint32_t done, uint32_t total) {
    if (!t->io.emit_event) return;
    uint32_t pct = (total > 0) ? (uint32_t)(((uint64_t)done * 100ULL) / total) : 100u;
    if (pct > 100u) pct = 100u;
    char buf[320];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.progress\",\"pkg_id\":\"%s\",\"mode\":\"%s\",\"phase\":\"%s\","
             "\"step\":%u,\"step_count\":%u,\"step_id\":\"%s\",\"step_op\":\"%s\","
             "\"bytes_done\":%lu,\"bytes_total\":%lu,\"pct\":%u}",
             t->state.pkg_id,
             t->state.mode == OTA_PKG_MODE_SD ? "sd" : "stream",
             ota_phase_name(t->state.phase),
             (unsigned)t->state.next_step,
             (unsigned)t->manifest.step_count,
             st ? st->id : "",
             st ? ota_step_op_name(st->op) : "",
             (unsigned long)done,
             (unsigned long)total,
             (unsigned)pct);
    t->io.emit_event(t->io.ctx, "ota.progress", buf);
}

static void emit_coproc_progress(ota_tbyb_t *t, int8_t step_idx, const char *step_id,
                                 const char *step_op, uint8_t pct) {
    if (!t->io.emit_event) return;
    if (pct > 100u) pct = 100u;
    char buf[320];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.progress\",\"pkg_id\":\"%s\",\"mode\":\"%s\",\"phase\":\"%s\","
             "\"step\":%d,\"step_count\":%u,\"step_id\":\"%s\",\"step_op\":\"%s\","
             "\"bytes_done\":%u,\"bytes_total\":100,\"pct\":%u}",
             t->state.pkg_id,
             t->state.mode == OTA_PKG_MODE_SD ? "sd" : "stream",
             ota_phase_name(t->state.phase),
             (int)(step_idx >= 0 ? step_idx : 0),
             (unsigned)t->manifest.step_count,
             step_id ? step_id : "",
             step_op ? step_op : "",
             (unsigned)pct,
             (unsigned)pct);
    t->io.emit_event(t->io.ctx, "ota.progress", buf);
}

static int8_t find_pre_confirm_coproc_step(const ota_pkg_manifest_t *m) {
    if (!m) return -1;
    for (uint8_t i = 0; i < m->step_count; i++) {
        if (m->steps[i].op == OTA_OP_COPROC_FLASH &&
            m->steps[i].phase == OTA_STEP_PHASE_PRE_CONFIRM) {
            return (int8_t)i;
        }
    }
    return -1;
}

static void coproc_update_dst_path(const ota_pkg_step_t *st, char *dst, size_t cap) {
    const char *dir = (st->coproc_target == OTA_COPROC_CYW43439) ? "fw/cyw43" : "fw/c6";
    snprintf(dst, cap, "%s/%s", dir,
             st->encoding == OTA_ENC_ZLIB ? "update.bin.z" : "update.bin");
}

static void close_step_handles(ota_tbyb_t *t, bool abort_write) {
    if (t->src_handle) {
        (void)t->io.fs_close(t->io.ctx, t->src_handle, false);
        t->src_handle = NULL;
    }
    if (t->dst_handle) {
        (void)t->io.fs_close(t->io.ctx, t->dst_handle, abort_write);
        t->dst_handle = NULL;
        if (abort_write && t->io.fs_remove && t->dst_tmp_path[0]) {
            (void)t->io.fs_remove(t->io.ctx, t->dst_tmp_path);
        }
    }
    t->dst_tmp_path[0] = '\0';
    t->delta_base_path[0] = '\0';
    t->delta_reconstructed_size = 0;
    t->step_substate = SUB_INIT;
    t->step_off = 0;
    t->delta_in_pos = 0;
    t->delta_in_len = 0;
}

static void finish_revert(ota_tbyb_t *t, uint32_t now_ms, const char *reason, bool request_reboot) {
    close_step_handles(t, true);
    t->state.phase = OTA_PHASE_REVERTING;
    emit_state(t, now_ms);

    if (!t->manifest_loaded || t->manifest.tbyb.revert_configs_on_fail) {
        restore_configs(&t->io, &t->state);
    } else {
        delete_backups(&t->io, &t->state);
    }
    cleanup_stage_and_pending(&t->io, true);

    t->state.coproc_flashed = false;
    t->state.coproc_rollback_needed = false;
    t->state.phase = OTA_PHASE_REVERTED;
    snprintf(t->state.error, sizeof t->state.error, "%s", reason ? reason : "reverted");
    (void)ota_tbyb_state_save(&t->io, &t->state);
    emit_state(t, now_ms);
    emit_done_ev(&t->io, &t->state, false, t->steps_done, (uint32_t)(now_ms - t->start_ms));
    t->active = false;

    if (request_reboot && t->state.has_fw_flash && t->io.reboot) {
        t->io.reboot(t->io.ctx, false);
    }
}

static void do_revert(ota_tbyb_t *t, uint32_t now_ms, const char *reason, bool request_reboot) {
    /* Case 2: If RF co-processor was flashed pre-confirm and is holding in
     * "testing", roll back the co-processor FIRST before restoring configs and
     * rebooting the host slot. */
    if (t->state.coproc_flashed && t->io.coproc_rollback_start) {
        close_step_handles(t, true);
        t->state.phase = OTA_PHASE_ROLLING_BACK_COPROC;
        t->state.coproc_rollback_needed = true;
        snprintf(t->abort_reason, sizeof t->abort_reason, "%s", reason ? reason : "reverted");
        snprintf(t->state.error, sizeof t->state.error, "%s", t->abort_reason);
        t->coproc_rb_started = false;
        t->coproc_rb_reboot_after = request_reboot;
        t->coproc_start_ms = now_ms;
        t->coproc_last_pct = 255u;
        (void)ota_tbyb_state_save(&t->io, &t->state);
        emit_state(t, now_ms);
        if (t->io.coproc_rollback_start(t->io.ctx,
                                        (ota_coproc_target_t)t->state.coproc_target) != 0) {
            finish_revert(t, now_ms, t->abort_reason, request_reboot);
            return;
        }
        t->coproc_rb_started = true;
        emit_coproc_progress(t, t->coproc_step_idx,
                             (t->coproc_step_idx >= 0 && t->manifest_loaded)
                                 ? t->manifest.steps[t->coproc_step_idx].id : "coproc",
                             "coproc_rollback", 0u);
        return;
    }
    finish_revert(t, now_ms, reason, request_reboot);
}

static void fail_post_confirm(ota_tbyb_t *t, uint32_t now_ms, const char *reason) {
    close_step_handles(t, true);
    cleanup_stage_and_pending(&t->io, false);
    t->state.phase = OTA_PHASE_ERROR;
    snprintf(t->state.error, sizeof t->state.error, "%s", reason ? reason : "post_confirm error");
    (void)ota_tbyb_state_save(&t->io, &t->state);
    emit_state(t, now_ms);
    emit_done_ev(&t->io, &t->state, false, t->steps_done, (uint32_t)(now_ms - t->start_ms));
    t->active = false;
}

static ota_phase_t phase_for_step(const ota_pkg_step_t *st) {
    switch (st->op) {
    case OTA_OP_PEX_INSTALL:
    case OTA_OP_PEX_UNINSTALL:
        return OTA_PHASE_INSTALLING_PEX;
    case OTA_OP_COPROC_FLASH:
        return OTA_PHASE_FLASHING_COPROC;
    default:
        return OTA_PHASE_APPLYING_DELTAS;
    }
}

static void complete_ota(ota_tbyb_t *t, uint32_t now_ms) {
    /* Spread last_completed.json and state.json across two cooperative ticks so
     * every single ota_tbyb_poll() performs <= 1 LittleFS sector erase. */
    if (!t->last_completed_written) {
        cleanup_stage_and_pending(&t->io, false);
        char mhex[65] = "";
        if (t->state.has_manifest_sha256) {
            ota_hex_encode(t->state.manifest_sha256, 32, mhex);
        }
        char lc[256];
        int n = snprintf(lc, sizeof lc,
                         "{\"pkg_id\":\"%s\",\"version\":\"%s\",\"manifest_sha256\":\"%s\"}",
                         t->state.pkg_id, t->state.version, mhex);
        if (n > 0 && (size_t)n < sizeof lc) {
            (void)write_atomic_io(&t->io, "ota/last_completed.json", (const uint8_t *)lc, (size_t)n);
        }
        t->last_completed_written = true;
        return;
    }

    t->state.phase = OTA_PHASE_COMPLETE;
    t->state.error[0] = '\0';
    (void)ota_tbyb_state_save(&t->io, &t->state);
    emit_state(t, now_ms);
    emit_done_ev(&t->io, &t->state, true, t->steps_done, (uint32_t)(now_ms - t->start_ms));
    t->active = false;
}

static void advance_to_next_post_step(ota_tbyb_t *t, uint32_t now_ms) {
    close_step_handles(t, false);
    while (t->state.next_step < t->manifest.step_count) {
        const ota_pkg_step_t *st = &t->manifest.steps[t->state.next_step];
        if (st->phase == OTA_STEP_PHASE_POST_CONFIRM) {
            ota_phase_t ph = phase_for_step(st);
            if (t->state.phase != ph) {
                t->state.phase = ph;
                emit_state(t, now_ms);
            }
            (void)ota_tbyb_state_save(&t->io, &t->state);
            return;
        }
        t->state.next_step++;
    }
    complete_ota(t, now_ms);
}

/* ---------- BTGD delta callbacks for file_delta ---------- */

static int cb_delta_hdr(void *ctx, const btgd_hdr_t *hdr) {
    ota_tbyb_t *t = (ota_tbyb_t *)ctx;
    const ota_pkg_step_t *st = &t->manifest.steps[t->state.next_step];
    if (st->has_base_sha256 && memcmp(hdr->base_sha256, st->base_sha256, 32) != 0) {
        return DELTA_ERR_BASE;
    }
    if (st->has_target_sha256 && memcmp(hdr->new_sha256, st->target_sha256, 32) != 0) {
        return DELTA_ERR_HASH;
    }
    if (st->target_size > 0 && hdr->new_len != st->target_size) {
        return DELTA_ERR_SIZE;
    }
    t->delta_hdr_ok = true;
    return DELTA_OK;
}

static int cb_delta_read_base(void *ctx, uint32_t off, uint8_t *dst, size_t n) {
    ota_tbyb_t *t = (ota_tbyb_t *)ctx;
    const char *base_path = t->delta_base_path[0]
                                ? t->delta_base_path
                                : t->manifest.steps[t->state.next_step].dst;
    if (strncmp(base_path, "sd:/", 4) == 0) {
        if (!t->io.sd_read_at) return -1;
        int r = t->io.sd_read_at(t->io.ctx, base_path, off, dst, n);
        return (r == (int)n) ? 0 : -1;
    }
    if (t->io.fs_read_at) {
        int r = t->io.fs_read_at(t->io.ctx, base_path, off, dst, n);
        return (r == (int)n) ? 0 : -1;
    }
    if (!t->io.fs_open_read || !t->io.fs_read || !t->io.fs_close) return -1;
    size_t sz = 0;
    void *h = t->io.fs_open_read(t->io.ctx, base_path, &sz);
    if (!h) return -1;
    uint8_t skip[256];
    uint32_t rem_skip = off;
    while (rem_skip > 0) {
        size_t chunk = rem_skip < sizeof(skip) ? rem_skip : sizeof(skip);
        int r = t->io.fs_read(t->io.ctx, h, skip, chunk);
        if (r <= 0) { (void)t->io.fs_close(t->io.ctx, h, false); return -1; }
        rem_skip -= (uint32_t)r;
    }
    size_t got = 0;
    while (got < n) {
        int r = t->io.fs_read(t->io.ctx, h, dst + got, n - got);
        if (r <= 0) { (void)t->io.fs_close(t->io.ctx, h, false); return -1; }
        got += (size_t)r;
    }
    (void)t->io.fs_close(t->io.ctx, h, false);
    return 0;
}

static int cb_delta_write_out(void *ctx, const uint8_t *src, size_t n) {
    ota_tbyb_t *t = (ota_tbyb_t *)ctx;
    if (!t->dst_handle || !t->io.fs_write) return -1;
    if (t->io.fs_write(t->io.ctx, t->dst_handle, src, n) < 0) return -1;
    t->tick_write_bytes += (uint32_t)n;
    return 0;
}

/* ---------- Cooperative post-confirm step runners ---------- */

static void poll_file_delta(ota_tbyb_t *t, const ota_pkg_step_t *st, uint32_t now_ms) {
    bool is_pex_delta = (st->op == OTA_OP_PEX_INSTALL && st->encoding == OTA_ENC_BTGD);

    if (t->step_substate == SUB_INIT) {
        if (is_pex_delta) {
            if (!ota_pkg_pex_base_path(&t->manifest, st, NULL,
                                       t->delta_base_path, sizeof t->delta_base_path)) {
                fail_post_confirm(t, now_ms, "pex base_path overflow");
                return;
            }
        } else {
            snprintf(t->delta_base_path, sizeof t->delta_base_path, "%s", st->dst);
        }

        if (st->has_base_sha256) {
            if (strncmp(t->delta_base_path, "sd:/", 4) != 0) {
                size_t bsz = 0;
                t->src_handle = t->io.fs_open_read(t->io.ctx, t->delta_base_path, &bsz);
                if (!t->src_handle) {
                    fail_post_confirm(t, now_ms, "delta base file missing");
                    return;
                }
            } else if (!t->io.sd_read_at) {
                fail_post_confirm(t, now_ms, "sd_read_at missing for pex delta");
                return;
            }
            sha256_init(&t->step_sha);
            t->step_off = 0;
            t->step_substate = SUB_DELTA_VERIFY_BASE;
            return;
        }
        t->step_substate = SUB_DELTA_OPEN;
        return;
    }

    if (t->step_substate == SUB_DELTA_VERIFY_BASE) {
        bool base_is_sd = (strncmp(t->delta_base_path, "sd:/", 4) == 0);
        uint8_t buf[512];
        uint32_t budget = TBYB_COOP_CHUNK;
        while (budget > 0) {
            size_t chunk = budget < sizeof(buf) ? budget : sizeof(buf);
            int r = base_is_sd
                        ? t->io.sd_read_at(t->io.ctx, t->delta_base_path, t->step_off, buf, chunk)
                        : t->io.fs_read(t->io.ctx, t->src_handle, buf, chunk);
            if (r < 0) {
                fail_post_confirm(t, now_ms, "delta base read error");
                return;
            }
            if (r == 0) {
                if (t->src_handle) {
                    (void)t->io.fs_close(t->io.ctx, t->src_handle, false);
                    t->src_handle = NULL;
                }
                uint8_t digest[32];
                sha256_final(&t->step_sha, digest);
                if (memcmp(digest, st->base_sha256, 32) != 0) {
                    fail_post_confirm(t, now_ms, "delta base sha256 mismatch");
                    return;
                }
                t->step_substate = SUB_DELTA_OPEN;
                return;
            }
            sha256_update(&t->step_sha, buf, (size_t)r);
            t->step_off += (uint32_t)r;
            budget -= (uint32_t)r;
        }
        return;
    }

    if (t->step_substate == SUB_DELTA_OPEN) {
        if (t->state.mode == OTA_PKG_MODE_STREAM) {
            char sp[OTA_PKG_PATH_MAX];
            if (!ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
                fail_post_confirm(t, now_ms, "stage path error");
                return;
            }
            size_t ssz = 0;
            t->src_handle = t->io.fs_open_read(t->io.ctx, sp, &ssz);
            if (!t->src_handle) {
                fail_post_confirm(t, now_ms, "staged delta missing");
                return;
            }
        }
        int tn;
        if (is_pex_delta && strncmp(t->delta_base_path, "sd:/", 4) == 0) {
            tn = snprintf(t->dst_tmp_path, sizeof t->dst_tmp_path, "ota/stage/pex_patch.tmp");
        } else {
            tn = snprintf(t->dst_tmp_path, sizeof t->dst_tmp_path, "%s.tmp",
                          is_pex_delta ? t->delta_base_path : st->dst);
        }
        if (tn <= 0 || (size_t)tn >= sizeof t->dst_tmp_path) {
            fail_post_confirm(t, now_ms, "tmp path overflow");
            return;
        }
        ensure_parents_io(&t->io, t->dst_tmp_path);
        t->dst_handle = t->io.fs_open_write(t->io.ctx, t->dst_tmp_path);
        if (!t->dst_handle) {
            fail_post_confirm(t, now_ms, "failed to open delta tmp");
            return;
        }
        delta_init(&t->delta, cb_delta_hdr, cb_delta_read_base, cb_delta_write_out, t);
        t->delta_hdr_ok = false;
        t->step_off = 0;
        t->delta_in_pos = 0;
        t->delta_in_len = 0;
        t->step_substate = SUB_DELTA_FEED;
        return;
    }

    if (t->step_substate == SUB_DELTA_FEED) {
        t->tick_write_bytes = 0;
        uint32_t tick_in = 0;
        uint32_t start_sector = t->delta.out_pos / OTA_PKG_SECTOR_SIZE;

        /* Feed 1 byte at a time from our 64-byte read-ahead buffer so a cluster
         * of compact COPY opcodes can NEVER expand past <= 1 flash sector in a
         * single cooperative ota_tbyb_poll() tick. */
        while (t->step_off < st->size || t->delta_in_pos < t->delta_in_len) {
            if (t->tick_write_bytes >= TBYB_COOP_CHUNK || tick_in >= TBYB_COOP_CHUNK) break;
            if (t->tick_write_bytes > 0 &&
                (t->delta.out_pos / OTA_PKG_SECTOR_SIZE) != start_sector) {
                break;
            }
            if (t->delta_in_pos >= t->delta_in_len) {
                uint32_t rem = st->size - t->step_off;
                size_t want = rem < sizeof(t->delta_in_buf) ? rem : sizeof(t->delta_in_buf);
                int r = 0;
                if (t->state.mode == OTA_PKG_MODE_SD) {
                    r = t->io.sd_read_at(t->io.ctx, t->state.tar_path,
                                         st->tar_data_off + t->step_off,
                                         t->delta_in_buf, want);
                } else {
                    r = t->io.fs_read(t->io.ctx, t->src_handle, t->delta_in_buf, want);
                }
                if (r <= 0) {
                    fail_post_confirm(t, now_ms, "delta read error");
                    return;
                }
                t->step_off += (uint32_t)r;
                t->delta_in_pos = 0;
                t->delta_in_len = (uint8_t)r;
            }
            uint8_t b = t->delta_in_buf[t->delta_in_pos++];
            int drc = delta_feed(&t->delta, &b, 1u);
            if (drc != DELTA_OK) {
                fail_post_confirm(t, now_ms, "delta decode error");
                return;
            }
            tick_in++;
        }

        uint32_t prog_total = st->target_size
                                  ? st->target_size
                                  : (t->delta.hdr_ready ? t->delta.hdr.new_len : st->size);
        emit_step_progress(t, st, t->delta.out_pos, prog_total);
        if (t->step_off >= st->size && t->delta_in_pos >= t->delta_in_len) {
            t->step_substate = SUB_DELTA_FINISH;
        }
        return;
    }

    if (t->step_substate == SUB_DELTA_FINISH) {
        if (delta_finish(&t->delta) != DELTA_OK) {
            fail_post_confirm(t, now_ms, "delta target hash/size mismatch");
            return;
        }
        if (t->src_handle) {
            (void)t->io.fs_close(t->io.ctx, t->src_handle, false);
            t->src_handle = NULL;
        }
        if (t->io.fs_close(t->io.ctx, t->dst_handle, false) < 0) {
            t->dst_handle = NULL;
            fail_post_confirm(t, now_ms, "delta tmp close failed");
            return;
        }
        t->dst_handle = NULL;

        if (is_pex_delta) {
            t->delta_reconstructed_size = t->delta.hdr.new_len;
            t->step_substate = SUB_PEX_INSTALL_PATCHED;
            return;
        }

        t->step_substate = SUB_DELTA_COMMIT;
        return;
    }

    if (t->step_substate == SUB_DELTA_COMMIT) {
        if (t->io.fs_replace(t->io.ctx, t->dst_tmp_path, st->dst) < 0) {
            fail_post_confirm(t, now_ms, "delta fs_replace failed");
            return;
        }
        t->dst_tmp_path[0] = '\0';

        /* Mode B: immediately unlink staged ota/stage/deltas/<idx>.btgd to reclaim blocks! */
        if (t->state.mode == OTA_PKG_MODE_STREAM && t->io.fs_remove) {
            char sp[OTA_PKG_PATH_MAX];
            if (ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
                (void)t->io.fs_remove(t->io.ctx, sp);
            }
        }
        emit_step_progress(t, st, t->delta.hdr.new_len, t->delta.hdr.new_len);
        t->steps_done++;
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        return;
    }

    if (t->step_substate == SUB_PEX_INSTALL_PATCHED) {
        if (!t->io.pex_install_step) {
            fail_post_confirm(t, now_ms, "pex_install_step missing");
            return;
        }
        bool done = false;
        uint32_t bytes_done = 0;
        int rc = t->io.pex_install_step(t->io.ctx, st->name, t->dst_tmp_path,
                                        false, 0, t->delta_reconstructed_size,
                                        st->start_after, st->autostart,
                                        &done, &bytes_done);
        if (rc < 0) {
            fail_post_confirm(t, now_ms, "pex_install (btgd) failed");
            return;
        }
        emit_step_progress(t, st, done ? t->delta_reconstructed_size : bytes_done,
                           t->delta_reconstructed_size);
        if (done) {
            t->step_substate = SUB_PEX_FINALIZE;
        }
        return;
    }

    if (t->step_substate == SUB_PEX_FINALIZE) {
        /* Update cached base .pex on LFS (or remove temp if base was on SD) */
        if (strncmp(t->delta_base_path, "sd:/", 4) != 0 && t->io.fs_replace) {
            ensure_parents_io(&t->io, t->delta_base_path);
            (void)t->io.fs_replace(t->io.ctx, t->dst_tmp_path, t->delta_base_path);
        } else if (t->io.fs_remove) {
            (void)t->io.fs_remove(t->io.ctx, t->dst_tmp_path);
        }
        t->dst_tmp_path[0] = '\0';

        /* Mode B: immediately unlink staged ota/stage/deltas/<idx>.btgd! */
        if (t->state.mode == OTA_PKG_MODE_STREAM && t->io.fs_remove) {
            char sp[OTA_PKG_PATH_MAX];
            if (ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
                (void)t->io.fs_remove(t->io.ctx, sp);
            }
        }
        t->steps_done++;
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
    }
}

static void poll_file_or_coproc_put(ota_tbyb_t *t, const ota_pkg_step_t *st,
                                    const char *dst_path, bool is_coproc, uint32_t now_ms) {
    /* Mode B: staged file already verified on LittleFS — atomic rename in 1 tick! */
    if (t->state.mode == OTA_PKG_MODE_STREAM) {
        char sp[OTA_PKG_PATH_MAX];
        if (!ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
            fail_post_confirm(t, now_ms, "stage path error");
            return;
        }
        ensure_parents_io(&t->io, dst_path);
        if (t->io.fs_replace(t->io.ctx, sp, dst_path) < 0) {
            fail_post_confirm(t, now_ms, "atomic replace failed");
            return;
        }
        if (is_coproc && t->io.launch_coproc_flasher) {
            t->io.launch_coproc_flasher(t->io.ctx);
        }
        emit_step_progress(t, st, st->size, st->size);
        t->steps_done++;
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        return;
    }

    /* Mode A: cooperatively stream <= 2048 B per tick straight from SD tar_path */
    if (t->step_substate == SUB_INIT) {
        if (!t->io.sd_read_at) {
            fail_post_confirm(t, now_ms, "sd_read_at missing");
            return;
        }
        int tn = snprintf(t->dst_tmp_path, sizeof t->dst_tmp_path, "%s.tmp", dst_path);
        if (tn <= 0 || (size_t)tn >= sizeof t->dst_tmp_path) {
            fail_post_confirm(t, now_ms, "tmp path overflow");
            return;
        }
        ensure_parents_io(&t->io, dst_path);
        t->dst_handle = t->io.fs_open_write(t->io.ctx, t->dst_tmp_path);
        if (!t->dst_handle) {
            fail_post_confirm(t, now_ms, "open dst tmp failed");
            return;
        }
        sha256_init(&t->step_sha);
        t->step_off = 0;
        t->step_substate = SUB_SD_COPY_STREAM;
        return;
    }

    if (t->step_substate == SUB_SD_COPY_STREAM) {
        uint32_t budget = TBYB_COOP_CHUNK;
        uint8_t buf[512];
        while (t->step_off < st->size && budget > 0) {
            uint32_t rem = st->size - t->step_off;
            size_t want = rem < sizeof(buf) ? rem : sizeof(buf);
            if (want > budget) want = budget;
            int r = t->io.sd_read_at(t->io.ctx, t->state.tar_path,
                                     st->tar_data_off + t->step_off, buf, want);
            if (r <= 0) {
                fail_post_confirm(t, now_ms, "sd read error");
                return;
            }
            sha256_update(&t->step_sha, buf, (size_t)r);
            if (t->io.fs_write(t->io.ctx, t->dst_handle, buf, (size_t)r) < 0) {
                fail_post_confirm(t, now_ms, "lfs write error");
                return;
            }
            t->step_off += (uint32_t)r;
            budget -= (uint32_t)r;
        }

        emit_step_progress(t, st, t->step_off, st->size);
        if (t->step_off >= st->size) {
            t->step_substate = SUB_SD_COPY_FINISH;
        }
        return;
    }

    uint8_t digest[32];
    sha256_final(&t->step_sha, digest);
    if (st->has_sha256 && memcmp(digest, st->sha256, 32) != 0) {
        fail_post_confirm(t, now_ms, "sd member sha256 mismatch");
        return;
    }
    if (t->io.fs_close(t->io.ctx, t->dst_handle, false) < 0) {
        t->dst_handle = NULL;
        fail_post_confirm(t, now_ms, "dst close failed");
        return;
    }
    t->dst_handle = NULL;
    if (t->io.fs_replace(t->io.ctx, t->dst_tmp_path, dst_path) < 0) {
        fail_post_confirm(t, now_ms, "dst replace failed");
        return;
    }
    t->dst_tmp_path[0] = '\0';
    if (is_coproc && t->io.launch_coproc_flasher) {
        t->io.launch_coproc_flasher(t->io.ctx);
    }
    t->steps_done++;
    t->state.next_step++;
    advance_to_next_post_step(t, now_ms);
}

static void poll_post_confirm_step(ota_tbyb_t *t, uint32_t now_ms) {
    if (t->state.next_step >= t->manifest.step_count) {
        complete_ota(t, now_ms);
        return;
    }
    const ota_pkg_step_t *st = &t->manifest.steps[t->state.next_step];
    if (st->phase != OTA_STEP_PHASE_POST_CONFIRM) {
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        return;
    }

    switch (st->op) {
    case OTA_OP_FILE_DELTA:
        poll_file_delta(t, st, now_ms);
        break;

    case OTA_OP_FILE_PUT:
    case OTA_OP_CFG_PUT:
        poll_file_or_coproc_put(t, st, st->dst, false, now_ms);
        break;

    case OTA_OP_FILE_DELETE: {
        int rc = t->io.fs_remove ? t->io.fs_remove(t->io.ctx, st->dst) : -1;
        if (rc < 0 && !st->optional) {
            fail_post_confirm(t, now_ms, "file_delete failed");
            return;
        }
        emit_step_progress(t, st, 1, 1);
        t->steps_done++;
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        break;
    }

    case OTA_OP_PEX_INSTALL: {
        if (st->encoding == OTA_ENC_BTGD) {
            poll_file_delta(t, st, now_ms);
            break;
        }
        if (t->step_substate == SUB_PEX_FINALIZE) {
            bool is_sd = (t->state.mode == OTA_PKG_MODE_SD);
            if (!is_sd && t->io.fs_remove) {
                char sp[OTA_PKG_PATH_MAX];
                if (ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
                    (void)t->io.fs_remove(t->io.ctx, sp);
                }
            }
            t->steps_done++;
            t->state.next_step++;
            advance_to_next_post_step(t, now_ms);
            break;
        }
        if (!t->io.pex_install_step) {
            if (st->optional) {
                t->steps_done++;
                t->state.next_step++;
                advance_to_next_post_step(t, now_ms);
                return;
            }
            fail_post_confirm(t, now_ms, "pex_install_step missing");
            return;
        }
        char sp[OTA_PKG_PATH_MAX];
        const char *src_path = t->state.tar_path;
        bool is_sd = (t->state.mode == OTA_PKG_MODE_SD);
        if (!is_sd) {
            if (!ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp)) {
                fail_post_confirm(t, now_ms, "pex stage path error");
                return;
            }
            src_path = sp;
        }
        bool done = false;
        uint32_t bytes_done = 0;
        int rc = t->io.pex_install_step(t->io.ctx, st->name, src_path, is_sd,
                                        st->tar_data_off, st->size,
                                        st->start_after, st->autostart,
                                        &done, &bytes_done);
        if (rc < 0) {
            fail_post_confirm(t, now_ms, "pex_install failed");
            return;
        }
        emit_step_progress(t, st, done ? st->size : bytes_done, st->size);
        if (done) {
            t->step_substate = SUB_PEX_FINALIZE;
        }
        break;
    }

    case OTA_OP_PEX_UNINSTALL: {
        if (t->io.pex_uninstall) {
            int rc = t->io.pex_uninstall(t->io.ctx, st->name);
            if (rc < 0 && !st->optional) {
                fail_post_confirm(t, now_ms, "pex_uninstall failed");
                return;
            }
        }
        emit_step_progress(t, st, 1, 1);
        t->steps_done++;
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        break;
    }

    case OTA_OP_COPROC_FLASH: {
        ota_coproc_target_t ctgt = (ota_coproc_target_t)st->coproc_target;
        if (t->io.coproc_promote) {
            char sp[OTA_PKG_PATH_MAX];
            bool is_sd = (t->state.mode == OTA_PKG_MODE_SD);
            const char *src_path = t->state.tar_path;
            if (!is_sd) {
                ota_pkg_step_staged_path(t->state.next_step, st, sp, sizeof sp);
                src_path = sp;
            }
            bool done = false;
            uint32_t bytes_done = 0;
            int rc = t->io.coproc_promote(t->io.ctx, ctgt, src_path, is_sd,
                                          st->tar_data_off, st->size, st->encoding,
                                          &done, &bytes_done);
            if (rc < 0) {
                fail_post_confirm(t, now_ms, "coproc_promote failed");
                return;
            }
            emit_step_progress(t, st, done ? st->size : bytes_done, st->size);
            if (done) {
                if (t->io.coproc_flash_start) {
                    (void)t->io.coproc_flash_start(t->io.ctx, ctgt, false);
                } else if (t->io.launch_coproc_flasher) {
                    t->io.launch_coproc_flasher(t->io.ctx);
                }
                t->steps_done++;
                t->state.next_step++;
                advance_to_next_post_step(t, now_ms);
            }
        } else {
            char dst[48];
            coproc_update_dst_path(st, dst, sizeof dst);
            poll_file_or_coproc_put(t, st, dst, true, now_ms);
        }
        break;
    }

    default:
        t->state.next_step++;
        advance_to_next_post_step(t, now_ms);
        break;
    }
}

/* ---------- Pre-confirm RF co-processor flash & rollback runners ---------- */

static void start_pre_confirm_flasher(ota_tbyb_t *t, const ota_pkg_step_t *st, uint32_t now_ms) {
    ota_coproc_target_t ctgt = (ota_coproc_target_t)st->coproc_target;
    if (t->io.coproc_flash_start) {
        if (t->io.coproc_flash_start(t->io.ctx, ctgt, true) != 0) {
            t->state.coproc_rollback_needed = false;
            do_revert(t, now_ms, "coproc_flash_failed", true);
            return;
        }
    } else if (t->io.launch_coproc_flasher) {
        t->io.launch_coproc_flasher(t->io.ctx);
    } else {
        t->state.coproc_rollback_needed = false;
        do_revert(t, now_ms, "coproc_flash_failed", true);
        return;
    }
    t->coproc_flash_started = true;
    t->coproc_start_ms = now_ms;
    t->coproc_last_pct = 0u;
    emit_coproc_progress(t, t->coproc_step_idx, st->id, "coproc_flash", 0u);
}

static void poll_pre_confirm_coproc(ota_tbyb_t *t, uint32_t now_ms) {
    const ota_pkg_step_t *st = &t->manifest.steps[t->coproc_step_idx];
    ota_coproc_target_t ctgt = (ota_coproc_target_t)st->coproc_target;

    if (t->abort_requested) {
        t->state.coproc_rollback_needed = false;
        do_revert(t, now_ms, t->abort_reason[0] ? t->abort_reason : "aborted", true);
        return;
    }

    if ((uint32_t)(now_ms - t->coproc_start_ms) >= TBYB_COPROC_FLASH_TIMEOUT_MS) {
        t->state.coproc_rollback_needed = false;
        do_revert(t, now_ms, "coproc_flash_failed", true);
        return;
    }

    /* Phase 1: Stage/promote coproc binary before starting the flasher */
    if (!t->coproc_flash_started) {
        if (t->io.coproc_promote) {
            char sp[OTA_PKG_PATH_MAX];
            bool is_sd = (t->state.mode == OTA_PKG_MODE_SD);
            const char *src_path = t->state.tar_path;
            if (!is_sd) {
                if (!ota_pkg_step_staged_path((uint8_t)t->coproc_step_idx, st, sp, sizeof sp)) {
                    t->state.coproc_rollback_needed = false;
                    do_revert(t, now_ms, "coproc_flash_failed", true);
                    return;
                }
                src_path = sp;
            }
            bool done = false;
            uint32_t bytes_done = 0;
            int rc = t->io.coproc_promote(t->io.ctx, ctgt, src_path, is_sd,
                                          st->tar_data_off, st->size, st->encoding,
                                          &done, &bytes_done);
            if (rc < 0) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            emit_step_progress(t, st, done ? st->size : bytes_done, st->size);
            if (!done) return;
            start_pre_confirm_flasher(t, st, now_ms);
            return;
        }

        char dst_path[48];
        coproc_update_dst_path(st, dst_path, sizeof dst_path);

        if (t->state.mode == OTA_PKG_MODE_STREAM) {
            char sp[OTA_PKG_PATH_MAX];
            if (!ota_pkg_step_staged_path((uint8_t)t->coproc_step_idx, st, sp, sizeof sp)) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            ensure_parents_io(&t->io, dst_path);
            if (!t->io.fs_replace || t->io.fs_replace(t->io.ctx, sp, dst_path) < 0) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            start_pre_confirm_flasher(t, st, now_ms);
            return;
        }

        /* Mode A: cooperatively stream <= TBYB_COOP_CHUNK per tick from SD tar */
        if (t->step_substate == SUB_INIT) {
            if (!t->io.sd_read_at) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            int tn = snprintf(t->dst_tmp_path, sizeof t->dst_tmp_path, "%s.tmp", dst_path);
            if (tn <= 0 || (size_t)tn >= sizeof t->dst_tmp_path) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            ensure_parents_io(&t->io, dst_path);
            t->dst_handle = t->io.fs_open_write(t->io.ctx, t->dst_tmp_path);
            if (!t->dst_handle) {
                t->state.coproc_rollback_needed = false;
                do_revert(t, now_ms, "coproc_flash_failed", true);
                return;
            }
            sha256_init(&t->step_sha);
            t->step_off = 0;
            t->step_substate = SUB_SD_COPY_STREAM;
            return;
        }

        if (t->step_substate == SUB_SD_COPY_STREAM) {
            uint32_t budget = TBYB_COOP_CHUNK;
            uint8_t buf[512];
            while (t->step_off < st->size && budget > 0) {
                uint32_t rem = st->size - t->step_off;
                size_t want = rem < sizeof(buf) ? rem : sizeof(buf);
                if (want > budget) want = budget;
                int r = t->io.sd_read_at(t->io.ctx, t->state.tar_path,
                                         st->tar_data_off + t->step_off, buf, want);
                if (r <= 0) {
                    t->state.coproc_rollback_needed = false;
                    do_revert(t, now_ms, "coproc_flash_failed", true);
                    return;
                }
                sha256_update(&t->step_sha, buf, (size_t)r);
                if (t->io.fs_write(t->io.ctx, t->dst_handle, buf, (size_t)r) < 0) {
                    t->state.coproc_rollback_needed = false;
                    do_revert(t, now_ms, "coproc_flash_failed", true);
                    return;
                }
                t->step_off += (uint32_t)r;
                budget -= (uint32_t)r;
            }
            emit_step_progress(t, st, t->step_off, st->size);
            if (t->step_off >= st->size) {
                t->step_substate = SUB_SD_COPY_FINISH;
            }
            return;
        }

        /* SUB_SD_COPY_FINISH */
        uint8_t digest[32];
        sha256_final(&t->step_sha, digest);
        if (st->has_sha256 && memcmp(digest, st->sha256, 32) != 0) {
            t->state.coproc_rollback_needed = false;
            do_revert(t, now_ms, "coproc_flash_failed", true);
            return;
        }
        if (t->io.fs_close(t->io.ctx, t->dst_handle, false) < 0) {
            t->dst_handle = NULL;
            t->state.coproc_rollback_needed = false;
            do_revert(t, now_ms, "coproc_flash_failed", true);
            return;
        }
        t->dst_handle = NULL;
        if (t->io.fs_replace(t->io.ctx, t->dst_tmp_path, dst_path) < 0) {
            t->state.coproc_rollback_needed = false;
            do_revert(t, now_ms, "coproc_flash_failed", true);
            return;
        }
        t->dst_tmp_path[0] = '\0';
        t->step_substate = SUB_INIT;
        start_pre_confirm_flasher(t, st, now_ms);
        return;
    }

    /* Phase 2: Poll RF co-processor flasher cooperatively */
    ota_coproc_status_t cst = OTA_COPROC_IDLE;
    uint8_t pct = 100u;
    char err[64] = "";
    if (t->io.coproc_poll) {
        cst = t->io.coproc_poll(t->io.ctx, ctgt, &pct, err, sizeof err);
    }

    if (cst == OTA_COPROC_RUNNING) {
        if (pct != t->coproc_last_pct) {
            t->coproc_last_pct = pct;
            emit_coproc_progress(t, t->coproc_step_idx, st->id, "coproc_flash", pct);
        }
        return;
    }

    if (cst == OTA_COPROC_VERIFIED || cst == OTA_COPROC_IDLE) {
        emit_coproc_progress(t, t->coproc_step_idx, st->id, "coproc_flash", 100u);
        t->state.coproc_flashed = true;
        t->steps_done++;
        /* Reset TBYB start clock so C6 flash time does NOT eat into the TBYB
         * network/BLE probing window! */
        t->start_ms = now_ms;
        if (!t->state.has_fw_flash && !t->manifest.tbyb.present) {
            t->state.phase = OTA_PHASE_CONFIRMING;
        } else {
            t->state.phase = (t->manifest.tbyb.mode == OTA_TBYB_MANUAL)
                                 ? OTA_PHASE_AWAITING_CONFIRM
                                 : OTA_PHASE_PROBING_TBYB;
        }
        (void)ota_tbyb_state_save(&t->io, &t->state);
        emit_state(t, now_ms);
        return;
    }

    /* Case 1: OTA_COPROC_ROLLED_BACK or OTA_COPROC_FAILED — C6 already reverted
     * (or failed before flashing). Restore configs and reboot RP2350! */
    t->state.coproc_rollback_needed = false;
    do_revert(t, now_ms, err[0] ? err : "coproc_flash_failed", true);
}

static void poll_rolling_back_coproc(ota_tbyb_t *t, uint32_t now_ms) {
    ota_coproc_target_t ctgt = (ota_coproc_target_t)t->state.coproc_target;
    const char *reason = t->abort_reason[0]
                             ? t->abort_reason
                             : (t->state.error[0] ? t->state.error : "reverted");
    const char *step_id = (t->coproc_step_idx >= 0 && t->manifest_loaded)
                              ? t->manifest.steps[t->coproc_step_idx].id
                              : "coproc";

    if (!t->coproc_rb_started) {
        if (!t->io.coproc_rollback_start) {
            finish_revert(t, now_ms, reason, t->coproc_rb_reboot_after);
            return;
        }
        if (t->io.coproc_rollback_start(t->io.ctx, ctgt) != 0) {
            finish_revert(t, now_ms, reason, t->coproc_rb_reboot_after);
            return;
        }
        t->coproc_rb_started = true;
        t->coproc_start_ms = now_ms;
        t->coproc_last_pct = 0u;
        emit_coproc_progress(t, t->coproc_step_idx, step_id, "coproc_rollback", 0u);
        return;
    }

    if ((uint32_t)(now_ms - t->coproc_start_ms) >= TBYB_COPROC_ROLLBACK_TIMEOUT_MS) {
        finish_revert(t, now_ms, reason, t->coproc_rb_reboot_after);
        return;
    }

    if (!t->io.coproc_poll) {
        finish_revert(t, now_ms, reason, t->coproc_rb_reboot_after);
        return;
    }

    uint8_t pct = 0u;
    char err[64] = "";
    ota_coproc_status_t cst = t->io.coproc_poll(t->io.ctx, ctgt, &pct, err, sizeof err);
    if (cst == OTA_COPROC_RUNNING) {
        if (pct != t->coproc_last_pct) {
            t->coproc_last_pct = pct;
            emit_coproc_progress(t, t->coproc_step_idx, step_id, "coproc_rollback", pct);
        }
        return;
    }

    emit_coproc_progress(t, t->coproc_step_idx, step_id, "coproc_rollback", 100u);
    finish_revert(t, now_ms, reason, t->coproc_rb_reboot_after);
}

/* ---------- Gate evaluation ---------- */

static ota_gate_state_t eval_single_gate(ota_tbyb_t *t, uint8_t idx, uint32_t now_ms) {
    const ota_tbyb_gate_t *g = &t->manifest.tbyb.gates[idx];
    switch (g->type) {
    case OTA_GATE_UPLINK:
        return t->io.probe_uplink
                   ? t->io.probe_uplink(t->io.ctx, g->interface_name)
                   : OTA_GATE_FAIL;
    case OTA_GATE_ICMP_PING:
        return t->io.probe_icmp_ping
                   ? t->io.probe_icmp_ping(t->io.ctx, g->host, g->count,
                                           g->interval_ms, now_ms, &t->gate_ok_counts[idx])
                   : OTA_GATE_FAIL;
    case OTA_GATE_TCP_CONNECT:
        return t->io.probe_tcp_connect
                   ? t->io.probe_tcp_connect(t->io.ctx, g->host, g->port, now_ms)
                   : OTA_GATE_FAIL;
    case OTA_GATE_HTTP_PROBE:
        return t->io.probe_http
                   ? t->io.probe_http(t->io.ctx, g->host, g->expect_status, now_ms)
                   : OTA_GATE_FAIL;
    case OTA_GATE_BLE_READY:
        return t->io.probe_ble_ready
                   ? t->io.probe_ble_ready(t->io.ctx)
                   : OTA_GATE_FAIL;
    case OTA_GATE_C6_READY:
        return t->io.probe_c6_ready
                   ? t->io.probe_c6_ready(t->io.ctx)
                   : OTA_GATE_FAIL;
    case OTA_GATE_PIPE_CLIENT:
        return t->io.probe_pipe_client
                   ? t->io.probe_pipe_client(t->io.ctx, g->transport)
                   : OTA_GATE_FAIL;
    default:
        return OTA_GATE_FAIL;
    }
}

/* ---------- Public API ---------- */

int ota_tbyb_init(ota_tbyb_t *t, const ota_tbyb_io_t *io, uint32_t now_ms) {
    if (!t || !io) return OTA_TBYB_ERR_ARG;
    memset(t, 0, sizeof *t);
    t->io = *io;
    t->start_ms = now_ms;
    t->coproc_step_idx = -1;

    if (ota_tbyb_state_load(io, &t->state) != OTA_TBYB_OK) {
        t->state.phase = OTA_PHASE_IDLE;
        return OTA_TBYB_OK;
    }

    if (t->state.phase == OTA_PHASE_IDLE ||
        t->state.phase == OTA_PHASE_COMPLETE ||
        t->state.phase == OTA_PHASE_REVERTED ||
        t->state.phase == OTA_PHASE_ERROR) {
        return OTA_TBYB_OK;
    }

    /* Case 3 recovery: previous RP2350 slot booted after hard crash with
     * phase == ROLLING_BACK_COPROC (ota/manifest.json already cleaned by
     * boot_recover). Do not fail on missing manifest — complete C6 rollback! */
    if (t->state.phase == OTA_PHASE_ROLLING_BACK_COPROC) {
        (void)load_manifest(t);
        t->coproc_step_idx = t->manifest_loaded
                                 ? find_pre_confirm_coproc_step(&t->manifest)
                                 : -1;
        t->coproc_rb_started = false;
        t->coproc_rb_reboot_after = t->state.has_fw_flash;
        t->coproc_start_ms = now_ms;
        t->coproc_last_pct = 255u;
        if (t->state.error[0]) {
            snprintf(t->abort_reason, sizeof t->abort_reason, "%.47s", t->state.error);
        }
        t->active = true;
        return OTA_TBYB_OK;
    }

    int rc = load_manifest(t);
    if (rc != OTA_TBYB_OK) {
        /* Manifest missing/corrupt during trial boot -> safe revert! */
        if (t->state.phase == OTA_PHASE_ARMED ||
            t->state.phase == OTA_PHASE_TRIAL_BOOT ||
            t->state.phase == OTA_PHASE_PROBING_TBYB ||
            t->state.phase == OTA_PHASE_AWAITING_CONFIRM ||
            (t->state.phase == OTA_PHASE_FLASHING_COPROC &&
             (t->state.coproc_rollback_needed || t->state.has_fw_flash))) {
            do_revert(t, now_ms, "manifest_corrupt", true);
        } else {
            fail_post_confirm(t, now_ms, "manifest_corrupt");
        }
        return rc;
    }

    /* Effective TBYB timeout capped by CONFIG_OTA_TBYB_REVERT_S safety max */
    uint32_t t_s = t->manifest.tbyb.present ? t->manifest.tbyb.timeout_s
                                            : (uint32_t)CONFIG_OTA_TBYB_REVERT_S;
    if (t_s == 0) t_s = 180u;
    if (CONFIG_OTA_TBYB_REVERT_S > 0 && t_s > (uint32_t)CONFIG_OTA_TBYB_REVERT_S) {
        t_s = (uint32_t)CONFIG_OTA_TBYB_REVERT_S;
    }
    t->timeout_ms = t_s * 1000u;

    t->coproc_step_idx = find_pre_confirm_coproc_step(&t->manifest);
    if (t->coproc_step_idx >= 0) {
        t->state.coproc_target = t->manifest.steps[t->coproc_step_idx].coproc_target;
    }

    /* Count pre-reboot / flash steps already done for final steps_done metric */
    t->steps_done = 0;
    for (uint8_t i = 0; i < t->manifest.step_count; i++) {
        ota_step_phase_t sp = t->manifest.steps[i].phase;
        if (sp == OTA_STEP_PHASE_PRE_REBOOT ||
            sp == OTA_STEP_PHASE_FLASH_SLOT ||
            (sp == OTA_STEP_PHASE_PRE_CONFIRM && t->state.coproc_flashed)) {
            t->steps_done++;
        }
    }

    if (t->state.phase == OTA_PHASE_ARMED) {
        if (t->state.has_fw_flash) {
            bool buy_pend = t->io.buy_pending ? t->io.buy_pending(t->io.ctx) : false;
            if (!buy_pend) {
                do_revert(t, now_ms, "crash_or_watchdog", false);
                return OTA_TBYB_OK;
            }
            t->state.phase = OTA_PHASE_TRIAL_BOOT;
        } else if (t->coproc_step_idx >= 0 && !t->state.coproc_flashed) {
            t->state.phase = OTA_PHASE_TRIAL_BOOT;
        } else if (t->manifest.tbyb.present) {
            t->state.phase = (t->manifest.tbyb.mode == OTA_TBYB_MANUAL)
                                 ? OTA_PHASE_AWAITING_CONFIRM
                                 : OTA_PHASE_PROBING_TBYB;
        } else {
            t->state.phase = OTA_PHASE_CONFIRMING;
        }
        (void)ota_tbyb_state_save(&t->io, &t->state);
        emit_state(t, now_ms);
    }

    t->active = true;
    return OTA_TBYB_OK;
}

bool ota_tbyb_active(const ota_tbyb_t *t) {
    return t && t->active;
}

int ota_tbyb_confirm(ota_tbyb_t *t, const char *channel) {
    if (!t || !t->active) return OTA_TBYB_ERR_NOT_ACTIVE;
    if (t->state.phase != OTA_PHASE_TRIAL_BOOT &&
        t->state.phase != OTA_PHASE_PROBING_TBYB &&
        t->state.phase != OTA_PHASE_AWAITING_CONFIRM) {
        return OTA_TBYB_ERR_NOT_ACTIVE;
    }

    /* Validate allowed manual channel */
    const ota_tbyb_cfg_t *cfg = &t->manifest.tbyb;
    if (cfg->manual_channel_count > 0) {
        if (!channel || !channel[0]) return OTA_TBYB_ERR_CHANNEL;
        bool allowed = false;
        for (uint8_t i = 0; i < cfg->manual_channel_count; i++) {
            if (strcmp(cfg->manual_channels[i], channel) == 0) {
                allowed = true;
                break;
            }
        }
        if (!allowed) return OTA_TBYB_ERR_CHANNEL;
    }

    /* Hybrid mode with require_gates_for_manual: reject early confirm before gates pass */
    if (cfg->mode == OTA_TBYB_HYBRID && cfg->require_gates_for_manual && !t->gates_all_passed) {
        return OTA_TBYB_ERR_GATES_PENDING;
    }

    t->manual_confirmed = true;
    return OTA_TBYB_OK;
}

int ota_tbyb_abort(ota_tbyb_t *t, const char *reason, uint32_t now_ms) {
    if (!t || !t->active) return OTA_TBYB_ERR_NOT_ACTIVE;
    if (t->state.phase == OTA_PHASE_ROLLING_BACK_COPROC) {
        return OTA_TBYB_OK;
    }
    bool is_pre_confirm_coproc = (t->state.phase == OTA_PHASE_FLASHING_COPROC &&
                                  t->coproc_step_idx >= 0 && !t->state.coproc_flashed);
    if (t->state.phase == OTA_PHASE_TRIAL_BOOT ||
        t->state.phase == OTA_PHASE_PROBING_TBYB ||
        t->state.phase == OTA_PHASE_AWAITING_CONFIRM ||
        is_pre_confirm_coproc) {
        do_revert(t, now_ms, reason ? reason : "aborted", true);
        return OTA_TBYB_OK;
    }
    fail_post_confirm(t, now_ms, reason ? reason : "aborted");
    return OTA_TBYB_OK;
}

void ota_tbyb_poll(ota_tbyb_t *t, uint32_t now_ms) {
    if (!t || !t->active) return;

    if (t->state.phase == OTA_PHASE_ROLLING_BACK_COPROC) {
        poll_rolling_back_coproc(t, now_ms);
        return;
    }

    if (t->state.phase == OTA_PHASE_TRIAL_BOOT) {
        if (t->coproc_step_idx >= 0 && !t->state.coproc_flashed) {
            const ota_pkg_step_t *cst = &t->manifest.steps[t->coproc_step_idx];
            t->state.phase = OTA_PHASE_FLASHING_COPROC;
            t->state.coproc_target = cst->coproc_target;
            t->state.coproc_rollback_needed = true;
            t->coproc_flash_started = false;
            t->coproc_start_ms = now_ms;
            t->coproc_last_pct = 255u;
            close_step_handles(t, false);
            (void)ota_tbyb_state_save(&t->io, &t->state);
            emit_state(t, now_ms);
            return;
        }
        if (!t->state.has_fw_flash && !t->manifest.tbyb.present) {
            t->state.phase = OTA_PHASE_CONFIRMING;
        } else {
            t->state.phase = (t->manifest.tbyb.mode == OTA_TBYB_MANUAL)
                                 ? OTA_PHASE_AWAITING_CONFIRM
                                 : OTA_PHASE_PROBING_TBYB;
        }
        (void)ota_tbyb_state_save(&t->io, &t->state);
        emit_state(t, now_ms);
        return;
    }

    if (t->state.phase == OTA_PHASE_FLASHING_COPROC &&
        t->coproc_step_idx >= 0 && !t->state.coproc_flashed) {
        poll_pre_confirm_coproc(t, now_ms);
        return;
    }

    if (t->state.phase == OTA_PHASE_PROBING_TBYB ||
        t->state.phase == OTA_PHASE_AWAITING_CONFIRM) {
        uint32_t elapsed = (uint32_t)(now_ms - t->start_ms);
        if (elapsed >= t->timeout_ms) {
            do_revert(t, now_ms, "tbyb_timeout", true);
            return;
        }
        if (t->abort_requested) {
            do_revert(t, now_ms, t->abort_reason[0] ? t->abort_reason : "aborted", true);
            return;
        }

        const ota_tbyb_cfg_t *cfg = &t->manifest.tbyb;
        if (cfg->mode == OTA_TBYB_MANUAL) {
            if (t->manual_confirmed) {
                t->state.phase = OTA_PHASE_CONFIRMING;
                (void)ota_tbyb_state_save(&t->io, &t->state);
                emit_state(t, now_ms);
            }
            return;
        }

        /* AUTO or HYBRID: evaluate composable gates */
        bool changed = false;
        bool all_pass = true;
        for (uint8_t i = 0; i < cfg->gate_count; i++) {
            if (t->gate_states[i] == OTA_GATE_PASS) continue;
            uint16_t prev_ok = t->gate_ok_counts[i];
            ota_gate_state_t prev_st = t->gate_states[i];

            if (cfg->gates[i].timeout_s > 0 &&
                elapsed >= (uint32_t)cfg->gates[i].timeout_s * 1000u) {
                t->gate_states[i] = OTA_GATE_FAIL;
                emit_state(t, now_ms);
                do_revert(t, now_ms, "gate_timeout", true);
                return;
            }

            ota_gate_state_t st = eval_single_gate(t, i, now_ms);
            t->gate_states[i] = st;
            if (st != prev_st || t->gate_ok_counts[i] != prev_ok) {
                changed = true;
            }
            if (st == OTA_GATE_FAIL) {
                emit_state(t, now_ms);
                do_revert(t, now_ms, "gate_failed", true);
                return;
            }
            if (st != OTA_GATE_PASS) {
                all_pass = false;
            }
        }
        if (changed) {
            emit_state(t, now_ms);
        }

        bool uptime_ok = (elapsed >= cfg->min_uptime_s * 1000u);
        t->gates_all_passed = all_pass && uptime_ok;

        if (cfg->mode == OTA_TBYB_AUTO) {
            if (t->gates_all_passed || t->manual_confirmed) {
                t->state.phase = OTA_PHASE_CONFIRMING;
                (void)ota_tbyb_state_save(&t->io, &t->state);
                emit_state(t, now_ms);
            }
        } else { /* OTA_TBYB_HYBRID */
            if (t->gates_all_passed && t->state.phase != OTA_PHASE_AWAITING_CONFIRM) {
                t->state.phase = OTA_PHASE_AWAITING_CONFIRM;
                emit_state(t, now_ms);
            }
            if (t->manual_confirmed && (!cfg->require_gates_for_manual || t->gates_all_passed)) {
                t->state.phase = OTA_PHASE_CONFIRMING;
                (void)ota_tbyb_state_save(&t->io, &t->state);
                emit_state(t, now_ms);
            }
        }
        return;
    }

    if (t->state.phase == OTA_PHASE_CONFIRMING) {
        if (t->state.has_fw_flash) {
            if (!t->io.buy || t->io.buy(t->io.ctx) != 0) {
                do_revert(t, now_ms, "buy_failed", true);
                return;
            }
            t->state.has_fw_flash = false;
        }
        if (t->state.coproc_flashed && t->io.coproc_confirm) {
            (void)t->io.coproc_confirm(t->io.ctx,
                                       (ota_coproc_target_t)t->state.coproc_target);
        }
        t->state.coproc_rollback_needed = false;
        delete_backups(&t->io, &t->state);
        t->state.next_step = 0;
        advance_to_next_post_step(t, now_ms);
        return;
    }

    if (t->state.phase == OTA_PHASE_APPLYING_DELTAS ||
        t->state.phase == OTA_PHASE_INSTALLING_PEX ||
        t->state.phase == OTA_PHASE_FLASHING_COPROC) {
        poll_post_confirm_step(t, now_ms);
        return;
    }
}
