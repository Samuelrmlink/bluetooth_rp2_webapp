/*
 * Non-blocking sequenced OTA runner for SD card files, LittleFS files,
 * BTGB multi-image bundles, and safe post-confirm co-processor flashing.
 */
#include "ota/ota_seq.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "api/api.h"
#include "api/ops.h"
#include "fs/fs.h"
#include "ota/bundle.h"
#include "ota/ota_slot.h"
#include "ota/ota_stream.h"
#include "pico/time.h"
#if CONFIG_SD
#include "sd/sd_api.h"
#endif
#if CONFIG_PEX
#include "pex/pex_gw.h"
#endif

enum {
    SEQ_IDLE = 0,
    SEQ_LOAD_MANIFEST,
    SEQ_STEP_OPEN,
    SEQ_STEP_STREAM,
    SEQ_DONE,
    SEQ_ERROR,
};

#define SEQ_CHUNK_MAX    2048u
#define SEQ_MANIFEST_MAX 768u
#define SEQ_PROG_MS      250u

static struct {
    uint8_t state;
    ota_seq_plan_t plan;
    uint8_t cur_step;

    /* Source stream state */
    bool src_is_sd;
    int  sd_x;
    int  lfs_h;
    uint32_t file_size;
    uint32_t file_off;

    /* Current step destination state */
    bool img_open;
    bool dst_open;
    char dst_tmp[72];
    char dst_final[64];

    /* Cumulative sequence results */
    bool host_fw_written;
    bool coproc_immediate;
    bool armed;
    bool rebooting;
    uint8_t staged_files;
    uint8_t last_hash[32];

    /* Deferred .json manifest buffer */
    char manifest_path[OTA_SEQ_PATH_MAX];
    char manifest_buf[SEQ_MANIFEST_MAX];
    size_t manifest_fill;
    bool manifest_arm_def;
    bool manifest_reboot_def;

    /* Progress & error */
    uint32_t last_emit_ms;
    uint8_t  last_pct;
    char     error[80];
} s;

static bool is_sd_path(const char *p) {
    return p && strncmp(p, "sd:", 3) == 0;
}

static const char *strip_prefix(const char *p) {
    if (!p) return "";
    if (strncmp(p, "sd:", 3) == 0) p += 3;
    else if (strncmp(p, "lfs:", 4) == 0) p += 4;
    while (*p == '/') p++;
    return p;
}

static bool ends_with(const char *str, const char *suf) {
    if (!str || !suf) return false;
    size_t n = strlen(str), m = strlen(suf);
    return n >= m && strcmp(str + n - m, suf) == 0;
}

static void ensure_lfs_parents(const char *path) {
    char dir[64];
    size_t n = strlen(path);
    if (n >= sizeof dir) return;
    memcpy(dir, path, n + 1);
    for (char *p = dir; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (dir[0]) (void)fs_mkdir(dir);
            *p = '/';
        }
    }
}

static const char *state_name(uint8_t st) {
    switch (st) {
    case SEQ_LOAD_MANIFEST: return "loading_manifest";
    case SEQ_STEP_OPEN:     return "opening";
    case SEQ_STEP_STREAM:   return "streaming";
    case SEQ_DONE:          return "done";
    case SEQ_ERROR:         return "error";
    default:                return "idle";
    }
}

static void close_src(void) {
#if CONFIG_SD
    if (s.src_is_sd && s.sd_x >= 0) {
        sd_xfer_release(s.sd_x);
        s.sd_x = -1;
    }
#endif
    if (!s.src_is_sd && s.lfs_h >= 0) {
        fs_end_read(s.lfs_h);
        s.lfs_h = -1;
    }
}

static void close_dst(bool abort_it) {
    if (s.img_open) {
        if (abort_it) img_mgmt_stream_abort();
        s.img_open = false;
    }
    if (s.dst_open) {
        if (abort_it) {
            fs_abort_write();
            if (s.dst_tmp[0]) fs_delete(s.dst_tmp);
        } else {
            (void)fs_end_write();
        }
        s.dst_open = false;
        s.dst_tmp[0] = '\0';
    }
}

static pipe_ref_t s_ota_origin;
static long       s_ota_rid;

static void emit_progress(bool force) {
    uint32_t now = to_ms_since_boot(get_absolute_time());
    uint8_t pct = (s.file_size > 0)
                      ? (uint8_t)(((uint64_t)s.file_off * 100ULL) / s.file_size)
                      : (s.state == SEQ_DONE ? 100u : 0u);
    if (pct > 100u) pct = 100u;
    if (!force && pct == s.last_pct && (uint32_t)(now - s.last_emit_ms) < SEQ_PROG_MS) {
        return;
    }
    s.last_emit_ms = now;
    s.last_pct = pct;

    char ev[320];
    ota_seq_status_json(ev, sizeof ev);
    if (pipe_ref_valid(s_ota_origin)) {
        (void)api_emit_to(s_ota_origin, s_ota_rid, "ota.progress", ev);
    } else {
        api_emit("ota.progress", ev);
    }
}

static void fail_seq(const char *msg) {
    close_src();
    close_dst(true);
    snprintf(s.error, sizeof s.error, "%s", msg ? msg : "ota sequence error");
    s.state = SEQ_ERROR;
    printf("ota_seq: failed: %s\n", s.error);
    emit_progress(true);
}

static int open_src(const char *path) {
    close_src();
    s.file_size = 0;
    s.file_off = 0;

    if (is_sd_path(path)) {
#if !CONFIG_SD
        fail_seq("SD card support not enabled");
        return -1;
#else
        char clean[SD_PATH_MAX];
        snprintf(clean, sizeof clean, "%s", strip_prefix(path));
        if (!sd_path_clean(clean, sizeof clean)) {
            fail_seq("invalid SD path");
            return -1;
        }
        struct sd_reply r;
        memset(&r, 0, sizeof r);
        if (!sd_api_gate(&r)) {
            fail_seq(r.error[0] ? r.error : "SD card not ready");
            return -1;
        }
        int x = sd_xfer_start(SD_OP_GET, clean, NULL, 0, &r);
        if (x < 0) {
            fail_seq(r.error[0] ? r.error : "SD card busy");
            return -1;
        }
        s.src_is_sd = true;
        s.sd_x = x;
        return 0;
#endif
    }

    const char *rel = strip_prefix(path);
    if (!fs_valid_path(rel)) {
        fail_seq("invalid LittleFS path");
        return -1;
    }
    size_t fsz = 0;
    int h = fs_begin_read(rel, &fsz);
    if (h < 0 || fsz == 0) {
        if (h >= 0) fs_end_read(h);
        fail_seq("LittleFS file not found or empty");
        return -1;
    }
    s.src_is_sd = false;
    s.lfs_h = h;
    s.file_size = (uint32_t)fsz;
    return 0;
}

static int start_step_destination(void) {
    const ota_seq_step_t *st = &s.plan.steps[s.cur_step];
    if (st->kind == OTA_STEP_IMAGE) {
        int rc = img_mgmt_stream_begin(s.file_size, NULL);
        if (rc != 0) {
            fail_seq("ota stream begin failed (bad size or slot)");
            return -1;
        }
        s.img_open = true;
        return 0;
    }

    if (st->kind == OTA_STEP_COPROC) {
#if !CONFIG_RADIO_ESP_C6
        fail_seq("no ESP32-C6 co-processor on this board");
        return -1;
#else
        bool is_z = ends_with(st->src, ".z") || ends_with(st->src, ".zlib");
        bool defer = s.host_fw_written || ota_buy_pending();
        for (uint8_t i = s.cur_step + 1; i < s.plan.count && !defer; i++) {
            if (s.plan.steps[i].kind == OTA_STEP_IMAGE) defer = true;
        }
        const char *dst = st->dst[0] ? st->dst
                                     : (defer ? (is_z ? "fw/c6/pending.bin.z" : "fw/c6/pending.bin")
                                              : (is_z ? "fw/c6/update.bin.z"  : "fw/c6/update.bin"));
        if (!fs_valid_path(dst) || strlen(dst) >= sizeof s.dst_final) {
            fail_seq("invalid coproc staging path");
            return -1;
        }
        if (s.file_size > FS_FILE_MAX) {
            fail_seq("coproc image exceeds FS_FILE_MAX");
            return -1;
        }
        ensure_lfs_parents(dst);
        snprintf(s.dst_final, sizeof s.dst_final, "%s", dst);
        snprintf(s.dst_tmp, sizeof s.dst_tmp, "%s.tmp", dst);
        if (fs_begin_write(s.dst_tmp) != 0) {
            s.dst_tmp[0] = '\0';
            fail_seq("LittleFS busy writing coproc image");
            return -1;
        }
        s.dst_open = true;
        if (!defer) s.coproc_immediate = true;
        return 0;
#endif
    }

    if (st->kind == OTA_STEP_LFS_FILE) {
        if (!st->dst[0] || !fs_valid_path(st->dst) || strlen(st->dst) >= sizeof s.dst_final) {
            fail_seq("invalid LittleFS destination path");
            return -1;
        }
        if (s.file_size > FS_FILE_MAX) {
            fail_seq("file exceeds FS_FILE_MAX");
            return -1;
        }
        ensure_lfs_parents(st->dst);
        snprintf(s.dst_final, sizeof s.dst_final, "%s", st->dst);
        snprintf(s.dst_tmp, sizeof s.dst_tmp, "%s.tmp", st->dst);
        if (fs_begin_write(s.dst_tmp) != 0) {
            s.dst_tmp[0] = '\0';
            fail_seq("LittleFS busy writing file");
            return -1;
        }
        s.dst_open = true;
        return 0;
    }

    fail_seq("unknown step kind");
    return -1;
}

static void launch_esp_flasher_now(void) {
#if CONFIG_PEX && CONFIG_RADIO_ESP_C6
    if (pex_gw_ensure()) {
        int rc = pex_gw_launch_one("esp_flasher", NULL, NULL);
        printf("ota_seq: launched esp_flasher (rc=%d)\n", rc);
    }
#endif
}

static bool promote_pending_coproc(void) {
#if CONFIG_RADIO_ESP_C6
    static const struct { const char *src; const char *dst; } pairs[] = {
        { "fw/c6/pending.bin.z", "fw/c6/update.bin.z" },
        { "fw/c6/pending.bin",   "fw/c6/update.bin"   },
    };
    bool promoted = false;
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        size_t sz = 0;
        if (fs_stat(pairs[i].src, &sz) && sz > 0) {
            if (fs_replace(pairs[i].src, pairs[i].dst) == 0) {
                printf("ota_seq: promoted %s -> %s (%lu B)\n",
                       pairs[i].src, pairs[i].dst, (unsigned long)sz);
                promoted = true;
            }
        }
    }
    if (promoted) {
        launch_esp_flasher_now();
        return true;
    }
    /* Also trigger esp_flasher if a non-deferred C6 update is already staged on LFS. */
    size_t usz = 0;
    if ((fs_stat("fw/c6/update.bin.z", &usz) && usz > 0) ||
        (fs_stat("fw/c6/update.bin", &usz) && usz > 0)) {
        launch_esp_flasher_now();
        return true;
    }
    return false;
#else
    return false;
#endif
}

void ota_seq_on_confirmed(void) {
    if (ota_buy_pending()) return;
    if (promote_pending_coproc()) {
        api_emit("ota.progress", "{\"state\":\"coproc_flashing\",\"coproc_pending\":false}");
    }
}

bool ota_seq_coproc_pending(void) {
#if CONFIG_RADIO_ESP_C6
    size_t sz = 0;
    if (fs_stat("fw/c6/pending.bin.z", &sz) && sz > 0) return true;
    if (fs_stat("fw/c6/pending.bin", &sz) && sz > 0) return true;
#endif
    return false;
}

void ota_seq_discard_pending(void) {
#if CONFIG_RADIO_ESP_C6
    (void)fs_delete("fw/c6/pending.bin.z");
    (void)fs_delete("fw/c6/pending.bin");
#endif
}

static void finish_current_step(void) {
    const ota_seq_step_t *st = &s.plan.steps[s.cur_step];
    close_src();

    if (st->kind == OTA_STEP_IMAGE) {
        bool has_host = false;
        uint8_t staged = 0;
        uint8_t h[32];
        memset(h, 0, sizeof h);
        s.img_open = false;
        int rc = img_mgmt_stream_finish(h, &has_host, &staged);
        if (rc != 0) {
            fail_seq("image verification or signature failed");
            return;
        }
        memcpy(s.last_hash, h, 32);
        if (has_host) s.host_fw_written = true;
        s.staged_files = (uint8_t)(s.staged_files + staged);
        /* If a C6-only bundle staged fw/c6/update.bin(.z) with no host fw, run esp_flasher. */
        if (!has_host && staged > 0) {
            size_t sz = 0;
            if ((fs_stat("fw/c6/update.bin.z", &sz) && sz > 0) ||
                (fs_stat("fw/c6/update.bin", &sz) && sz > 0)) {
                s.coproc_immediate = true;
            }
        }
    } else if (s.dst_open) {
        int rc = fs_end_write();
        s.dst_open = false;
        if (rc != 0) {
            fs_delete(s.dst_tmp);
            s.dst_tmp[0] = '\0';
            fail_seq("LittleFS write close failed");
            return;
        }
        if (fs_replace(s.dst_tmp, s.dst_final) != 0) {
            fs_delete(s.dst_tmp);
            s.dst_tmp[0] = '\0';
            fail_seq("LittleFS atomic rename failed");
            return;
        }
        s.dst_tmp[0] = '\0';
        s.staged_files++;
    }

    s.cur_step++;
    if (s.cur_step < s.plan.count) {
        s.state = SEQ_STEP_OPEN;
        if (open_src(s.plan.steps[s.cur_step].src) != 0) return;
        if (!s.src_is_sd) {
            if (start_step_destination() != 0) return;
            s.state = SEQ_STEP_STREAM;
        }
        emit_progress(true);
        return;
    }

    /* All steps completed! */
    if (s.host_fw_written && s.plan.arm) {
        if (img_mgmt_arm_inactive() == 0) {
            s.armed = true;
        }
    }
    if (s.coproc_immediate && !s.host_fw_written && !ota_buy_pending()) {
        launch_esp_flasher_now();
    }
    if (s.plan.reboot && s.host_fw_written) {
        s.rebooting = true;
        smp_os_schedule_reboot(250u);
    }
    s.state = SEQ_DONE;
    printf("ota_seq: completed %u step(s) (host_fw=%s armed=%s reboot=%s staged=%u)\n",
           (unsigned)s.plan.count, s.host_fw_written ? "yes" : "no",
           s.armed ? "yes" : "no", s.rebooting ? "yes" : "no", (unsigned)s.staged_files);
    emit_progress(true);
}

/* Parse a JSON sequence manifest:
 *   {"steps":[{"type":"image|coproc|file","path":"sd:/...","dst":"..."}], "arm":true, "reboot":false}
 */
static bool parse_manifest_json(const char *json, ota_seq_plan_t *out,
                                bool def_arm, bool def_reboot) {
    memset(out, 0, sizeof *out);
    out->arm = def_arm;
    out->reboot = def_reboot;
    bool bv = false;
    if (api_json_bool(json, "arm", &bv)) out->arm = bv;
    if (api_json_bool(json, "reboot", &bv)) out->reboot = bv;

    const char *p = strstr(json, "\"steps\"");
    if (!p) return false;
    p = strchr(p, '[');
    if (!p) return false;
    p++;

    while (*p && out->count < OTA_SEQ_MAX_STEPS) {
        while (*p && *p != '{' && *p != ']') p++;
        if (*p != '{') break;
        const char *obj_start = p;
        int depth = 0;
        bool in_str = false;
        while (*p) {
            if (*p == '"' && (p == obj_start || p[-1] != '\\')) in_str = !in_str;
            else if (!in_str) {
                if (*p == '{') depth++;
                else if (*p == '}') { depth--; if (depth == 0) { p++; break; } }
            }
            p++;
        }
        if (depth != 0) return false;
        size_t olen = (size_t)(p - obj_start);
        char obj[256];
        if (olen >= sizeof obj) return false;
        memcpy(obj, obj_start, olen);
        obj[olen] = '\0';

        ota_seq_step_t *st = &out->steps[out->count];
        char typ[20] = "image";
        (void)api_json_str(obj, "type", typ, sizeof typ);
        if (strcmp(typ, "image") == 0 || strcmp(typ, "bundle") == 0) st->kind = OTA_STEP_IMAGE;
        else if (strcmp(typ, "coproc") == 0 || strcmp(typ, "c6") == 0) st->kind = OTA_STEP_COPROC;
        else if (strcmp(typ, "file") == 0 || strcmp(typ, "lfs") == 0) st->kind = OTA_STEP_LFS_FILE;
        else return false;

        if (!api_json_str(obj, "path", st->src, sizeof st->src) || !st->src[0]) return false;
        (void)api_json_str(obj, "dst", st->dst, sizeof st->dst);
        out->count++;
    }
    return out->count > 0;
}

int ota_seq_start_plan(const ota_seq_plan_t *plan, char *err_buf, size_t err_cap) {
    if (!plan || plan->count == 0 || plan->count > OTA_SEQ_MAX_STEPS) {
        if (err_buf) snprintf(err_buf, err_cap, "invalid OTA plan (need 1..%d steps)", OTA_SEQ_MAX_STEPS);
        return -1;
    }
    if (ota_seq_active()) {
        if (err_buf) snprintf(err_buf, err_cap, "OTA sequence already active");
        return -16;
    }
    memset(&s, 0, sizeof s);
    s_ota_origin = api_current_pipe();
    s_ota_rid    = api_current_rpc_id();
    s.sd_x = -1;
    s.lfs_h = -1;
    s.plan = *plan;
    s.cur_step = 0;
    s.state = SEQ_STEP_OPEN;
    if (open_src(s.plan.steps[0].src) != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "%s", s.error);
        return -1;
    }
    if (!s.src_is_sd) {
        if (start_step_destination() != 0) {
            if (err_buf) snprintf(err_buf, err_cap, "%s", s.error);
            return -1;
        }
        s.state = SEQ_STEP_STREAM;
    }
    emit_progress(true);
    return 0;
}

int ota_seq_start_path(const char *path, bool arm, bool reboot, char *err_buf, size_t err_cap) {
    if (!path || !path[0]) {
        if (err_buf) snprintf(err_buf, err_cap, "missing path");
        return -1;
    }
    if (ota_seq_active()) {
        if (err_buf) snprintf(err_buf, err_cap, "OTA sequence already active");
        return -16;
    }

    if (ends_with(path, ".json")) {
        memset(&s, 0, sizeof s);
        s.sd_x = -1;
        s.lfs_h = -1;
        snprintf(s.manifest_path, sizeof s.manifest_path, "%s", path);
        s.manifest_arm_def = arm;
        s.manifest_reboot_def = reboot;
        s.state = SEQ_LOAD_MANIFEST;
        if (open_src(path) != 0) {
            if (err_buf) snprintf(err_buf, err_cap, "%s", s.error);
            return -1;
        }
        emit_progress(true);
        return 0;
    }

    ota_seq_plan_t plan;
    memset(&plan, 0, sizeof plan);
    plan.count = 1;
    plan.arm = arm;
    plan.reboot = reboot;
    plan.steps[0].kind = OTA_STEP_IMAGE;
    snprintf(plan.steps[0].src, sizeof plan.steps[0].src, "%s", path);
    return ota_seq_start_plan(&plan, err_buf, err_cap);
}

int ota_seq_start_json(const char *json, bool def_arm, bool def_reboot, char *err_buf, size_t err_cap) {
    if (!json || !json[0]) {
        if (err_buf) snprintf(err_buf, err_cap, "missing steps JSON");
        return -1;
    }
    ota_seq_plan_t plan;
    if (!parse_manifest_json(json, &plan, def_arm, def_reboot)) {
        if (err_buf) snprintf(err_buf, err_cap, "invalid steps array");
        return -1;
    }
    return ota_seq_start_plan(&plan, err_buf, err_cap);
}

void ota_seq_abort(void) {
    if (!ota_seq_active()) return;
    fail_seq("aborted");
}

bool ota_seq_active(void) {
    return s.state == SEQ_LOAD_MANIFEST || s.state == SEQ_STEP_OPEN || s.state == SEQ_STEP_STREAM;
}

static int feed_step_bytes(const uint8_t *buf, size_t n) {
    if (!n) return 0;
    if (s.img_open) {
        int rc = img_mgmt_stream_feed(buf, n);
        if (rc != 0) {
            s.img_open = false;
            fail_seq("ota image stream rejected");
            return -1;
        }
        return 0;
    }
    if (s.dst_open) {
        if (fs_write(buf, n) < 0) {
            fail_seq("LittleFS write failed");
            return -1;
        }
        return 0;
    }
    return -1;
}

void ota_seq_poll(uint32_t now_ms) {
    (void)now_ms;
    if (!ota_seq_active()) return;

    if (s.state == SEQ_LOAD_MANIFEST) {
        if (s.src_is_sd) {
#if CONFIG_SD
            enum sd_xstate xs = sd_xfer_state(s.sd_x);
            if (xs == SDX_OPENING) return;
            if (xs == SDX_FAIL) {
                struct sd_reply r;
                sd_xfer_result(s.sd_x, &r);
                fail_seq(r.error[0] ? r.error : "SD manifest read failed");
                return;
            }
            const uint8_t *p = NULL;
            size_t avail = sd_xfer_peek(s.sd_x, &p);
            if (avail > 0) {
                if (s.manifest_fill + avail >= sizeof s.manifest_buf) {
                    fail_seq("manifest JSON too large");
                    return;
                }
                memcpy(s.manifest_buf + s.manifest_fill, p, avail);
                s.manifest_fill += avail;
                sd_xfer_consume(s.sd_x, avail);
            }
            if (xs == SDX_DONE) {
                close_src();
                s.manifest_buf[s.manifest_fill] = '\0';
                ota_seq_plan_t parsed;
                if (!parse_manifest_json(s.manifest_buf, &parsed, s.manifest_arm_def, s.manifest_reboot_def)) {
                    fail_seq("invalid OTA sequence JSON");
                    return;
                }
                s.plan = parsed;
                s.cur_step = 0;
                s.state = SEQ_STEP_OPEN;
                if (open_src(s.plan.steps[0].src) != 0) return;
                if (!s.src_is_sd) {
                    if (start_step_destination() != 0) return;
                    s.state = SEQ_STEP_STREAM;
                }
                emit_progress(true);
            }
#endif
            return;
        }
        /* LittleFS manifest */
        int n = fs_read(s.lfs_h, (uint8_t *)s.manifest_buf + s.manifest_fill,
                        sizeof(s.manifest_buf) - 1u - s.manifest_fill);
        if (n < 0) { fail_seq("manifest read error"); return; }
        if (n > 0) { s.manifest_fill += (size_t)n; return; }
        close_src();
        s.manifest_buf[s.manifest_fill] = '\0';
        ota_seq_plan_t parsed;
        if (!parse_manifest_json(s.manifest_buf, &parsed, s.manifest_arm_def, s.manifest_reboot_def)) {
            fail_seq("invalid OTA sequence JSON");
            return;
        }
        s.plan = parsed;
        s.cur_step = 0;
        s.state = SEQ_STEP_OPEN;
        if (open_src(s.plan.steps[0].src) != 0) return;
        if (!s.src_is_sd) {
            if (start_step_destination() != 0) return;
            s.state = SEQ_STEP_STREAM;
        }
        emit_progress(true);
        return;
    }

    if (s.state == SEQ_STEP_OPEN && s.src_is_sd) {
#if CONFIG_SD
        enum sd_xstate xs = sd_xfer_state(s.sd_x);
        if (xs == SDX_OPENING) return;
        if (xs == SDX_FAIL) {
            struct sd_reply r;
            sd_xfer_result(s.sd_x, &r);
            fail_seq(r.error[0] ? r.error : "SD open failed");
            return;
        }
        uint64_t sz = sd_xfer_size(s.sd_x);
        if (sz == 0 || sz == UINT64_MAX || sz > BTGB_MAX_UPLOAD_LEN) {
            fail_seq("SD file empty, directory, or too large");
            return;
        }
        s.file_size = (uint32_t)sz;
        if (start_step_destination() != 0) return;
        s.state = SEQ_STEP_STREAM;
        emit_progress(true);
#endif
        return;
    }

    if (s.state == SEQ_STEP_STREAM) {
        if (s.src_is_sd) {
#if CONFIG_SD
            enum sd_xstate xs = sd_xfer_state(s.sd_x);
            if (xs == SDX_FAIL) {
                struct sd_reply r;
                sd_xfer_result(s.sd_x, &r);
                fail_seq(r.error[0] ? r.error : "SD read error");
                return;
            }
            const uint8_t *p = NULL;
            size_t avail = sd_xfer_peek(s.sd_x, &p);
            if (avail > 0) {
                if (avail > SEQ_CHUNK_MAX) avail = SEQ_CHUNK_MAX;
                if (feed_step_bytes(p, avail) != 0) return;
                sd_xfer_consume(s.sd_x, avail);
                s.file_off += (uint32_t)avail;
                emit_progress(false);
            } else if (xs == SDX_DONE) {
                if (s.file_off < s.file_size) {
                    fail_seq("SD file ended early");
                    return;
                }
                finish_current_step();
            }
#endif
            return;
        }

        /* LittleFS chunked stream (stack buffer avoids 2 KB static BSS). */
        uint8_t chunk[512];
        int n = fs_read(s.lfs_h, chunk, sizeof chunk);
        if (n < 0) { fail_seq("LittleFS read error"); return; }
        if (n > 0) {
            if (feed_step_bytes(chunk, (size_t)n) != 0) return;
            s.file_off += (uint32_t)n;
            emit_progress(false);
        } else {
            if (s.file_off < s.file_size) {
                fail_seq("LittleFS file ended early");
                return;
            }
            finish_current_step();
        }
    }
}

size_t ota_seq_status_json(char *dst, size_t cap) {
    uint8_t pct = (s.file_size > 0)
                      ? (uint8_t)(((uint64_t)s.file_off * 100ULL) / s.file_size)
                      : (s.state == SEQ_DONE ? 100u : 0u);
    if (pct > 100u) pct = 100u;
    char esc_err[128] = "";
    if (s.error[0]) api_json_escape(esc_err, sizeof esc_err, s.error);
    char cur_path[OTA_SEQ_PATH_MAX] = "";
    if (s.cur_step < s.plan.count) {
        api_json_escape(cur_path, sizeof cur_path, s.plan.steps[s.cur_step].src);
    } else if (s.manifest_path[0]) {
        api_json_escape(cur_path, sizeof cur_path, s.manifest_path);
    }
    int n = snprintf(dst, cap,
                     "{\"state\":\"%s\",\"step\":%u,\"steps\":%u,\"path\":\"%s\","
                     "\"off\":%lu,\"len\":%lu,\"pct\":%u,"
                     "\"host_fw\":%s,\"armed\":%s,\"rebooting\":%s,"
                     "\"staged_files\":%u,\"coproc_pending\":%s,\"error\":\"%s\"}",
                     state_name(s.state), (unsigned)s.cur_step, (unsigned)s.plan.count,
                     cur_path, (unsigned long)s.file_off, (unsigned long)s.file_size,
                     (unsigned)pct,
                     s.host_fw_written ? "true" : "false",
                     s.armed ? "true" : "false",
                     s.rebooting ? "true" : "false",
                     (unsigned)s.staged_files,
                     ota_seq_coproc_pending() ? "true" : "false",
                     esc_err);
    if (n < 0) { if (cap) dst[0] = '\0'; return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}
