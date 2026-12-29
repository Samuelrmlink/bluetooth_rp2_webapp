/*
 * rl78_tool0: Renesas RL78/L13 (Protocol A) 1-wire TOOL0 PIO serial flash
 * programmer PEX module.
 *
 * Bus ops:
 *   rl78.ctl   — connect, disconnect, status, signature, reset_run,
 *                security_get, security_set (requires confirm:true)
 *   rl78.flash — erase, blank_check, checksum, write_chunk, verify_chunk,
 *                start / program_file (sd:/ or lfs:/ .bin or .tar), status, abort
 */
#include "pex.h"
#include "rl78_pex.h"
#include "rl78_phy.h"
#include "rl78_proto.h"

#include <stdint.h>
#include <string.h>

PEX_WEAK_IMPORT(pex_pio_load);
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_bus_declare_events);

#define RL78_DEFAULT_TOOL0_PIN 20u
#define RL78_DEFAULT_RESET_PIN 21
#define RL78_DEFAULT_BAUD      500000u
#define RL78_DEFAULT_VDD_MV    3300u

#define RL78_MAX_TAR_SEGS      4u

typedef struct {
    char     file[48];
    uint32_t addr;
    uint32_t data_off;   /* byte offset inside .tar or 0 for raw .bin */
    uint32_t size;
    uint16_t expect_cs;
    uint8_t  has_cs;
    uint8_t  found;
} rl78_seg_t;

typedef enum {
    JOB_IDLE = 0,
    JOB_OPEN,
    JOB_TAR_SCAN_SEEK,
    JOB_TAR_SCAN_READ,
    JOB_TAR_MAN_SEEK,
    JOB_TAR_MAN_READ,
    JOB_ERASE,
    JOB_PROG_SEEK,
    JOB_PROG_READ,
    JOB_VERIFY_SEEK,
    JOB_VERIFY_READ,
    JOB_CHECKSUM,
} rl78_job_phase_t;

typedef struct {
    rl78_ctx_t            ctx;
    const rl78_phy_ops_t *phy;
    const rl78_phy_ops_t *phy_override;
    int                   ops_registered;

    /* Async cooperative file/.tar flash job (supports both lfs:/ and async sd:/) */
    rl78_job_phase_t      phase;
    int                   job_fd;
    int                   job_task_id;
    int                   job_rc;
    int                   fs_pending;
    uint8_t               is_tar;
    uint8_t               opt_erase;
    uint8_t               opt_verify;
    uint8_t               opt_reset;
    uint32_t              default_addr;
    uint32_t              tar_pos;
    uint32_t              tar_man_off;
    uint32_t              tar_man_sz;
    uint8_t               tar_pass;       /* 0=find manifest, 1=resolve segment offsets */
    rl78_seg_t            segs[RL78_MAX_TAR_SEGS];
    uint8_t               nsegs;
    uint8_t               cur_seg;
    uint32_t              seg_off;
    uint32_t              chunk_len;
    uint32_t              total_bytes;
    uint32_t              done_bytes;
    uint32_t              start_ms;
    char                  job_err[80];
    uint8_t               io_buf[1024];
} rl78_app_t;

static rl78_app_t s_app;

/* Allow unit tests to inject a simulated PHY before PEX_APP_RUN */
void rl78_set_phy_override(const rl78_phy_ops_t *phy) {
    s_app.phy_override = phy;
}

static const rl78_phy_ops_t *rl78_phy_select(const char *name) {
    if (s_app.phy_override) {
        return s_app.phy_override;
    }
    if (!name || !name[0] || strcmp(name, "auto") == 0) {
        if (pex_has(PEX_GROUP_PIO) && pex_avail(pex_pio_load)) {
            return &rl78_phy_pio;
        }
        if (pex_has(PEX_GROUP_GPIO) && pex_avail(pex_gpio_claim)) {
            return &rl78_phy_gpio;
        }
        return NULL;
    }
    if (strcmp(name, "pio") == 0) {
        return (pex_has(PEX_GROUP_PIO) && pex_avail(pex_pio_load)) ? &rl78_phy_pio : NULL;
    }
    if (strcmp(name, "gpio") == 0) {
        return (pex_has(PEX_GROUP_GPIO) && pex_avail(pex_gpio_claim)) ? &rl78_phy_gpio : NULL;
    }
    return NULL;
}

static const rl78_phy_ops_t *active_phy(void) {
    if (s_app.ctx.connected && s_app.ctx.phy) {
        return s_app.ctx.phy;
    }
    if (s_app.phy) {
        return s_app.phy;
    }
    return rl78_phy_select("auto");
}

/* ---- Helpers -------------------------------------------------------------- */
static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    if (reply && cap > 0u) {
        pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    }
    return rc < 0 ? rc : PEX_EINVAL;
}

static int parse_u32_field(const char *json, const char *key, uint32_t *out) {
    int64_t iv = 0;
    if (pex_json_int(json, key, &iv)) {
        *out = (uint32_t)iv;
        return 1;
    }
    char buf[24];
    if (!pex_json_str(json, key, buf, sizeof buf)) { return 0; }
    const char *p = buf;
    uint32_t v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) { return 0; }
        while (*p) {
            char c = *p++;
            uint32_t d;
            if (c >= '0' && c <= '9')      { d = (uint32_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint32_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint32_t)(c - 'A' + 10); }
            else { return 0; }
            v = (v << 4) | d;
        }
        *out = v;
        return 1;
    }
    if (!*p) { return 0; }
    while (*p) {
        if (*p < '0' || *p > '9') { return 0; }
        v = v * 10u + (uint32_t)(*p++ - '0');
    }
    *out = v;
    return 1;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

static int b64_decode(const char *in, uint8_t *out, size_t max_out) {
    if (!in || !out) { return PEX_EINVAL; }
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (; *in; in++) {
        char c = *in;
        if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t') { continue; }
        int v = b64_val(c);
        if (v < 0) { return PEX_EINVAL; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= max_out) { return PEX_ENOSPC; }
            out[n++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return (int)n;
}

static int hex_decode(const char *hex, uint8_t *out, size_t max_out) {
    if (!hex || !out) { return PEX_EINVAL; }
    size_t n = 0;
    while (hex[0] && hex[1]) {
        int hi = (hex[0] >= '0' && hex[0] <= '9') ? (hex[0] - '0')
               : (hex[0] >= 'a' && hex[0] <= 'f') ? (hex[0] - 'a' + 10)
               : (hex[0] >= 'A' && hex[0] <= 'F') ? (hex[0] - 'A' + 10) : -1;
        int lo = (hex[1] >= '0' && hex[1] <= '9') ? (hex[1] - '0')
               : (hex[1] >= 'a' && hex[1] <= 'f') ? (hex[1] - 'a' + 10)
               : (hex[1] >= 'A' && hex[1] <= 'F') ? (hex[1] - 'A' + 10) : -1;
        if (hi < 0 || lo < 0) { return PEX_EINVAL; }
        if (n >= max_out) { return PEX_ENOSPC; }
        out[n++] = (uint8_t)((hi << 4) | lo);
        hex += 2;
    }
    return (int)n;
}

static int ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

static uint32_t parse_octal(const uint8_t *p, size_t n) {
    uint32_t v = 0;
    for (size_t i = 0; i < n && p[i] != 0u && p[i] != ' '; i++) {
        if (p[i] >= '0' && p[i] <= '7') { v = (v << 3) | (uint32_t)(p[i] - '0'); }
    }
    return v;
}

static void write_sig_json(pex_jw_t *w, const rl78_signature_t *s) {
    char hex[16];
    pex_jw_str(w, "device_name", s->device_name);
    pex_snprintf(hex, sizeof hex, "%02x%02x%02x", s->device_code[0], s->device_code[1], s->device_code[2]);
    pex_jw_str(w, "device_code", hex);
    pex_jw_int(w, "code_flash_end", (int64_t)s->code_flash_end);
    pex_jw_int(w, "code_flash_size", (int64_t)s->code_flash_size);
    pex_jw_int(w, "data_flash_end", (int64_t)s->data_flash_end);
    pex_jw_int(w, "data_flash_size", (int64_t)s->data_flash_size);
    pex_snprintf(hex, sizeof hex, "%u.%u.%u", s->fw_ver[0], s->fw_ver[1], s->fw_ver[2]);
    pex_jw_str(w, "boot_fw", hex);
}

/* ---- Cooperative Async File / Tar Flash State Machine --------------------- */
static void job_schedule(void);

static void job_cleanup(void) {
    if (s_app.job_task_id > 0) {
        (void)pex_sched_cancel(s_app.job_task_id);
        s_app.job_task_id = 0;
    }
    if (s_app.job_fd >= 0) {
        pex_fs_close(s_app.job_fd);
        s_app.job_fd = -1;
    }
    s_app.phase = JOB_IDLE;
    s_app.fs_pending = 0;
}

static void job_finish(int rc, const char *err) {
    s_app.job_rc = rc;
    pex_snprintf(s_app.job_err, sizeof s_app.job_err, "%s", err ? err : (rc == PEX_OK ? "" : "error"));
    uint32_t elapsed = (uint32_t)(pex_ms() - s_app.start_ms);
    if (s_app.job_task_id > 0) {
        (void)pex_sched_cancel(s_app.job_task_id);
        s_app.job_task_id = 0;
    }
    if (s_app.job_fd >= 0) {
        pex_fs_close(s_app.job_fd);
        s_app.job_fd = -1;
    }
    s_app.phase = JOB_IDLE;
    s_app.fs_pending = 0;

    char ev[224];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof ev);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", rc == PEX_OK);
    pex_jw_int(&w, "rc", rc);
    pex_jw_int(&w, "bytes", (int64_t)s_app.done_bytes);
    pex_jw_int(&w, "total", (int64_t)s_app.total_bytes);
    pex_jw_int(&w, "ms", (int64_t)elapsed);
    if (rc != PEX_OK) { pex_jw_str(&w, "error", s_app.job_err); }
    pex_jw_end(&w);
    (void)pex_jw_finish(&w);
    pex_bus_emit("rl78.done", ev);
}

static void job_emit_progress(const char *stage) {
    char ev[160];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof ev);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "stage", stage);
    pex_jw_int(&w, "seg", (int64_t)s_app.cur_seg);
    pex_jw_int(&w, "nsegs", (int64_t)s_app.nsegs);
    pex_jw_int(&w, "done", (int64_t)s_app.done_bytes);
    pex_jw_int(&w, "total", (int64_t)s_app.total_bytes);
    pex_jw_end(&w);
    (void)pex_jw_finish(&w);
    pex_bus_emit("rl78.progress", ev);
}

static void job_fs_cb(void *arg, int rc);

/*
 * BTGW pex_fs_* contract (src/pex/pex_gw_fs.c):
 *  - Async volumes (sd:/): return PEX_EAGAIN and invoke cb later.
 *  - Sync volumes (lfs:/): return fd / bytes / 0 (>= 0) or error (< 0) directly
 *    WITHOUT invoking cb.
 */
static void job_fs_dispatch(int rc) {
    if (rc == PEX_EAGAIN) { return; }
    job_fs_cb(NULL, rc);
}

static void job_fs_cb(void *arg, int rc) {
    (void)arg;
    if (s_app.phase == JOB_IDLE) { return; }
    s_app.fs_pending = 0;

    if (s_app.phase == JOB_OPEN) {
        if (rc < 0) { job_finish(rc, "open failed"); return; }
        s_app.job_fd = rc;
        if (s_app.is_tar) {
            s_app.tar_pos = 0u;
            s_app.tar_pass = 0u;
            s_app.tar_man_sz = 0u;
            s_app.phase = JOB_TAR_SCAN_SEEK;
        } else {
            int32_t sz = pex_fs_size(s_app.job_fd);
            if (sz <= 0) { job_finish(PEX_ENOENT, "empty binary file"); return; }
            rl78_seg_t *sg = &s_app.segs[0];
            memset(sg, 0, sizeof *sg);
            sg->addr = s_app.default_addr;
            sg->data_off = 0u;
            sg->size = (uint32_t)sz;
            sg->found = 1u;
            s_app.nsegs = 1u;
            s_app.total_bytes = (uint32_t)sz;
            s_app.cur_seg = 0u;
            s_app.seg_off = 0u;
            s_app.phase = JOB_ERASE;
        }
        job_schedule();
        return;
    }

    if (s_app.phase == JOB_TAR_SCAN_SEEK) {
        if (rc < 0) { job_finish(rc, "tar seek failed"); return; }
        s_app.phase = JOB_TAR_SCAN_READ;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_read(s_app.job_fd, s_app.io_buf, 512u, job_fs_cb, NULL));
        return;
    }

    if (s_app.phase == JOB_TAR_SCAN_READ) {
        if (rc < 512) {
            if (s_app.tar_pass == 0u) { job_finish(PEX_ENOENT, "manifest.json not in tar"); return; }
            /* End of pass 1: verify all segments were located */
            for (uint8_t i = 0; i < s_app.nsegs; i++) {
                if (!s_app.segs[i].found || s_app.segs[i].size == 0u) {
                    job_finish(PEX_ENOENT, "segment payload missing in tar");
                    return;
                }
            }
            s_app.cur_seg = 0u;
            s_app.seg_off = 0u;
            s_app.phase = JOB_ERASE;
            job_schedule();
            return;
        }
        int all_zero = 1;
        for (size_t i = 0; i < 64u; i++) { if (s_app.io_buf[i] != 0u) { all_zero = 0; break; } }
        if (all_zero) {
            if (s_app.tar_pass == 0u) { job_finish(PEX_ENOENT, "manifest.json not in tar"); return; }
            for (uint8_t i = 0; i < s_app.nsegs; i++) {
                if (!s_app.segs[i].found || s_app.segs[i].size == 0u) {
                    job_finish(PEX_ENOENT, "segment payload missing in tar");
                    return;
                }
            }
            s_app.cur_seg = 0u;
            s_app.seg_off = 0u;
            s_app.phase = JOB_ERASE;
            job_schedule();
            return;
        }

        uint32_t sz = parse_octal(&s_app.io_buf[124], 12u);
        char name[101];
        memcpy(name, s_app.io_buf, 100u);
        name[100] = 0;
        const char *cmp = (name[0] == '.' && name[1] == '/') ? (name + 2) : name;
        uint32_t data_off = s_app.tar_pos + 512u;
        uint32_t blocks = (sz + 511u) / 512u;
        s_app.tar_pos += 512u + blocks * 512u;

        if (s_app.tar_pass == 0u && strcmp(cmp, "manifest.json") == 0) {
            if (sz == 0u || sz >= sizeof s_app.io_buf) {
                job_finish(PEX_EINVAL, "invalid manifest.json size");
                return;
            }
            s_app.tar_man_off = data_off;
            s_app.tar_man_sz  = sz;
            s_app.phase = JOB_TAR_MAN_SEEK;
            job_schedule();
            return;
        }
        if (s_app.tar_pass == 1u) {
            for (uint8_t i = 0; i < s_app.nsegs; i++) {
                if (!s_app.segs[i].found && strcmp(cmp, s_app.segs[i].file) == 0) {
                    s_app.segs[i].data_off = data_off;
                    s_app.segs[i].size = sz;
                    s_app.segs[i].found = 1u;
                    s_app.total_bytes += sz;
                }
            }
        }
        s_app.phase = JOB_TAR_SCAN_SEEK;
        job_schedule();
        return;
    }

    if (s_app.phase == JOB_TAR_MAN_SEEK) {
        if (rc < 0) { job_finish(rc, "manifest seek failed"); return; }
        s_app.phase = JOB_TAR_MAN_READ;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_read(s_app.job_fd, s_app.io_buf, s_app.tar_man_sz, job_fs_cb, NULL));
        return;
    }

    if (s_app.phase == JOB_TAR_MAN_READ) {
        if (rc != (int)s_app.tar_man_sz) { job_finish(PEX_EIO, "manifest read failed"); return; }
        s_app.io_buf[s_app.tar_man_sz] = 0;
        const char *mjson = (const char *)s_app.io_buf;
        int n = pex_json_len(mjson, "segments");
        if (n <= 0 || n > (int)RL78_MAX_TAR_SEGS) {
            job_finish(PEX_EINVAL, "manifest needs 1..4 segments");
            return;
        }
        s_app.nsegs = 0u;
        s_app.total_bytes = 0u;
        for (int i = 0; i < n; i++) {
            char kp[40];
            rl78_seg_t *sg = &s_app.segs[s_app.nsegs];
            memset(sg, 0, sizeof *sg);
            pex_snprintf(kp, sizeof kp, "segments.%d.file", i);
            if (!pex_json_str(mjson, kp, sg->file, sizeof sg->file)) {
                job_finish(PEX_EINVAL, "segment missing file");
                return;
            }
            pex_snprintf(kp, sizeof kp, "segments.%d.addr", i);
            (void)parse_u32_field(mjson, kp, &sg->addr);
            uint32_t cs = 0;
            pex_snprintf(kp, sizeof kp, "segments.%d.checksum", i);
            if (parse_u32_field(mjson, kp, &cs)) {
                sg->expect_cs = (uint16_t)(cs & 0xFFFFu);
                sg->has_cs = 1u;
            }
            s_app.nsegs++;
        }
        /* Pass 1: walk tar again to record each segment's byte offset & size */
        s_app.tar_pass = 1u;
        s_app.tar_pos = 0u;
        s_app.phase = JOB_TAR_SCAN_SEEK;
        job_schedule();
        return;
    }

    if (s_app.phase == JOB_PROG_SEEK) {
        if (rc < 0) { job_finish(rc, "program seek failed"); return; }
        s_app.phase = JOB_PROG_READ;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_read(s_app.job_fd, s_app.io_buf, s_app.chunk_len, job_fs_cb, NULL));
        return;
    }

    if (s_app.phase == JOB_PROG_READ) {
        if (rc != (int)s_app.chunk_len) { job_finish(PEX_EIO, "program read failed"); return; }
        rl78_seg_t *seg = &s_app.segs[s_app.cur_seg];
        int prc = rl78_cmd_program(&s_app.ctx, seg->addr + s_app.seg_off, s_app.io_buf, s_app.chunk_len);
        if (prc < 0) {
            uint8_t st = s_app.ctx.last_st2 != RL78_ST_ACK ? s_app.ctx.last_st2 : s_app.ctx.last_st1;
            job_finish(prc, rl78_status_str(st));
            return;
        }
        s_app.seg_off += s_app.chunk_len;
        s_app.done_bytes += s_app.chunk_len;
        job_emit_progress("program");
        s_app.phase = JOB_PROG_SEEK;
        job_schedule();
        return;
    }

    if (s_app.phase == JOB_VERIFY_SEEK) {
        if (rc < 0) { job_finish(rc, "verify seek failed"); return; }
        s_app.phase = JOB_VERIFY_READ;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_read(s_app.job_fd, s_app.io_buf, s_app.chunk_len, job_fs_cb, NULL));
        return;
    }

    if (s_app.phase == JOB_VERIFY_READ) {
        if (rc != (int)s_app.chunk_len) { job_finish(PEX_EIO, "verify read failed"); return; }
        rl78_seg_t *seg = &s_app.segs[s_app.cur_seg];
        int vrc = rl78_cmd_verify(&s_app.ctx, seg->addr + s_app.seg_off, s_app.io_buf, s_app.chunk_len);
        if (vrc < 0) { job_finish(vrc, "verify mismatch"); return; }
        s_app.seg_off += s_app.chunk_len;
        job_emit_progress("verify");
        s_app.phase = JOB_VERIFY_SEEK;
        job_schedule();
        return;
    }
}

static int job_tick_cb(void *arg) {
    (void)arg;
    s_app.job_task_id = 0;
    if (s_app.phase == JOB_IDLE || s_app.fs_pending) { return PEX_TASK_DONE; }
    if (!s_app.ctx.connected) {
        job_finish(PEX_ESTATE, "disconnected");
        return PEX_TASK_DONE;
    }

    if (s_app.phase == JOB_TAR_SCAN_SEEK) {
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_seek(s_app.job_fd, s_app.tar_pos, job_fs_cb, NULL));
        return PEX_TASK_DONE;
    }
    if (s_app.phase == JOB_TAR_MAN_SEEK) {
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_seek(s_app.job_fd, s_app.tar_man_off, job_fs_cb, NULL));
        return PEX_TASK_DONE;
    }

    if (s_app.cur_seg >= s_app.nsegs) {
        if (s_app.opt_reset) {
            (void)rl78_reset_run(&s_app.ctx);
        }
        job_finish(PEX_OK, NULL);
        return PEX_TASK_DONE;
    }

    rl78_seg_t *seg = &s_app.segs[s_app.cur_seg];

    if (s_app.phase == JOB_ERASE) {
        if (!s_app.opt_erase) {
            s_app.phase = JOB_PROG_SEEK;
            s_app.seg_off = 0u;
            job_schedule();
            return PEX_TASK_DONE;
        }
        uint32_t blk_start = seg->addr & ~((uint32_t)RL78_BLOCK_SIZE - 1u);
        uint32_t blk_end   = (seg->addr + seg->size + RL78_BLOCK_SIZE - 1u) & ~((uint32_t)RL78_BLOCK_SIZE - 1u);
        uint32_t cur_addr  = blk_start + s_app.seg_off;
        if (cur_addr >= blk_end) {
            s_app.phase = JOB_PROG_SEEK;
            s_app.seg_off = 0u;
            job_schedule();
            return PEX_TASK_DONE;
        }
        int rc = rl78_cmd_block_erase(&s_app.ctx, cur_addr);
        if (rc < 0) {
            job_finish(rc, rl78_status_str(s_app.ctx.last_st1));
            return PEX_TASK_DONE;
        }
        s_app.seg_off += RL78_BLOCK_SIZE;
        job_emit_progress("erase");
        job_schedule();
        return PEX_TASK_DONE;
    }

    if (s_app.phase == JOB_PROG_SEEK) {
        if (s_app.seg_off >= seg->size) {
            s_app.phase = s_app.opt_verify ? JOB_VERIFY_SEEK : JOB_CHECKSUM;
            s_app.seg_off = 0u;
            job_schedule();
            return PEX_TASK_DONE;
        }
        uint32_t chunk = seg->size - s_app.seg_off;
        if (chunk > sizeof s_app.io_buf) { chunk = sizeof s_app.io_buf; }
        s_app.chunk_len = chunk;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_seek(s_app.job_fd, seg->data_off + s_app.seg_off, job_fs_cb, NULL));
        return PEX_TASK_DONE;
    }

    if (s_app.phase == JOB_VERIFY_SEEK) {
        if (s_app.seg_off >= seg->size) {
            s_app.phase = JOB_CHECKSUM;
            s_app.seg_off = 0u;
            job_schedule();
            return PEX_TASK_DONE;
        }
        uint32_t chunk = seg->size - s_app.seg_off;
        if (chunk > sizeof s_app.io_buf) { chunk = sizeof s_app.io_buf; }
        s_app.chunk_len = chunk;
        s_app.fs_pending = 1;
        job_fs_dispatch(pex_fs_seek(s_app.job_fd, seg->data_off + s_app.seg_off, job_fs_cb, NULL));
        return PEX_TASK_DONE;
    }

    if (s_app.phase == JOB_CHECKSUM) {
        if (seg->has_cs && seg->size > 0u) {
            uint16_t got_cs = 0;
            int rc = rl78_cmd_checksum(&s_app.ctx, seg->addr, seg->addr + seg->size - 1u, &got_cs);
            if (rc < 0) { job_finish(rc, "checksum command failed"); return PEX_TASK_DONE; }
            if (got_cs != seg->expect_cs) { job_finish(PEX_ECRC, "checksum mismatch"); return PEX_TASK_DONE; }
        }
        s_app.cur_seg++;
        s_app.phase = JOB_ERASE;
        s_app.seg_off = 0u;
        job_schedule();
        return PEX_TASK_DONE;
    }

    job_finish(PEX_ESTATE, "bad state");
    return PEX_TASK_DONE;
}

static void job_schedule(void) {
    if (s_app.job_task_id > 0 || s_app.phase == JOB_IDLE) { return; }
    int tid = pex_sched_after(1u, job_tick_cb, NULL);
    if (tid > 0) { s_app.job_task_id = tid; }
    else { job_finish(tid, "sched failed"); }
}

static int start_file_job(const char *path, uint32_t default_addr, int opt_erase, int opt_verify, int opt_reset) {
    if (s_app.phase != JOB_IDLE) { return PEX_EBUSY; }
    if (!s_app.ctx.connected) { return PEX_ESTATE; }
    if (!path || !path[0]) { return PEX_EINVAL; }

    s_app.job_fd       = -1;
    s_app.is_tar       = (uint8_t)ends_with(path, ".tar");
    s_app.default_addr = default_addr;
    s_app.opt_erase    = (uint8_t)(opt_erase != 0);
    s_app.opt_verify   = (uint8_t)(opt_verify != 0);
    s_app.opt_reset    = (uint8_t)(opt_reset != 0);
    s_app.nsegs        = 0u;
    s_app.cur_seg      = 0u;
    s_app.seg_off      = 0u;
    s_app.done_bytes   = 0u;
    s_app.total_bytes  = 0u;
    s_app.job_rc       = 0;
    s_app.job_err[0]   = 0;
    s_app.start_ms     = pex_ms();
    s_app.phase        = JOB_OPEN;
    s_app.fs_pending   = 1;

    int rc = pex_fs_open(path, PEX_FS_READ, job_fs_cb, NULL);
    if (rc < 0 && rc != PEX_EAGAIN) {
        job_cleanup();
        return rc;
    }
    if (rc >= 0) {
        job_fs_cb(NULL, rc);
    }
    return PEX_OK;
}

/* ---- Bus Op: rl78.ctl ----------------------------------------------------- */
static int op_rl78_ctl(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[24] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "status") == 0 || strcmp(act, "info") == 0) {
        const rl78_phy_ops_t *phy = active_phy();
        const char *phy_name = phy ? phy->name : "none";
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "target", "rl78_l13");
        pex_jw_str(&w, "transport", "tool0");
        pex_jw_str(&w, "phy", phy_name);
        pex_jw_str(&w, "driver", phy_name);
        pex_jw_bool(&w, "connected", s_app.ctx.connected);
        pex_jw_int(&w, "tool0", (int64_t)(s_app.ctx.connected ? s_app.ctx.cfg.tool0_pin : RL78_DEFAULT_TOOL0_PIN));
        pex_jw_int(&w, "reset", (int64_t)(s_app.ctx.connected ? s_app.ctx.cfg.reset_pin : RL78_DEFAULT_RESET_PIN));
        pex_jw_int(&w, "baud", (int64_t)(s_app.ctx.connected ? s_app.ctx.cfg.baud : RL78_DEFAULT_BAUD));
        pex_jw_int(&w, "vdd_mv", (int64_t)(s_app.ctx.connected ? s_app.ctx.vdd_mv : RL78_DEFAULT_VDD_MV));
        if (s_app.ctx.connected) {
            write_sig_json(&w, &s_app.ctx.sig);
        }
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "connect") == 0) {
        if (s_app.phase != JOB_IDLE) { return reply_err(reply, cap, PEX_EBUSY, "flash job running"); }
        char phy_name[16] = "auto";
        if (!pex_json_str(params, "phy", phy_name, sizeof phy_name)) {
            pex_json_str(params, "driver", phy_name, sizeof phy_name);
        }
        const rl78_phy_ops_t *phy = rl78_phy_select(phy_name);
        if (!phy) {
            return reply_err(reply, cap, PEX_ENOTSUP, "no matching RL78 TOOL0 PHY");
        }

        rl78_phy_cfg_t cfg;
        cfg.tool0_pin = RL78_DEFAULT_TOOL0_PIN;
        cfg.reset_pin = RL78_DEFAULT_RESET_PIN;
        cfg.baud      = RL78_DEFAULT_BAUD;
        cfg.reset_od  = 1u;

        int64_t iv = 0;
        if (pex_json_int(params, "tool0", &iv) && iv >= 0 && iv < 48) { cfg.tool0_pin = (uint8_t)iv; }
        if (pex_json_int(params, "reset", &iv) && iv >= -1 && iv < 48) { cfg.reset_pin = (int8_t)iv; }
        if (pex_json_int(params, "baud", &iv) && iv > 0) { cfg.baud = (uint32_t)iv; }
        int od = 1;
        if (pex_json_bool(params, "reset_od", &od)) { cfg.reset_od = (uint8_t)(od != 0); }

        uint16_t vdd_mv = RL78_DEFAULT_VDD_MV;
        if (pex_json_int(params, "vdd_mv", &iv) && iv >= 1800 && iv <= 5500) { vdd_mv = (uint16_t)iv; }

        if (s_app.ctx.connected) {
            rl78_disconnect(&s_app.ctx);
        }
        s_app.phy = NULL;

        int rc = rl78_connect(&s_app.ctx, phy, &cfg, vdd_mv);
        if (rc < 0) {
            char msg[80];
            pex_snprintf(msg, sizeof msg, "RL78 TOOL0 connect failed (rc=%d st1=0x%02x)", rc, s_app.ctx.last_st1);
            return reply_err(reply, cap, rc, msg);
        }
        s_app.phy = phy;
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "connected", 1);
        pex_jw_str(&w, "phy", phy->name);
        pex_jw_str(&w, "driver", phy->name);
        pex_jw_int(&w, "tool0", (int64_t)s_app.ctx.cfg.tool0_pin);
        pex_jw_int(&w, "reset", (int64_t)s_app.ctx.cfg.reset_pin);
        pex_jw_int(&w, "baud", (int64_t)s_app.ctx.cfg.baud);
        pex_jw_int(&w, "vdd_mv", (int64_t)s_app.ctx.vdd_mv);
        pex_jw_int(&w, "freq_mhz", (int64_t)s_app.ctx.mode_freq_mhz);
        write_sig_json(&w, &s_app.ctx.sig);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "disconnect") == 0) {
        job_cleanup();
        rl78_disconnect(&s_app.ctx);
        s_app.phy = NULL;
        pex_snprintf(reply, cap, "{\"connected\":false}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "reset_run") == 0 || strcmp(act, "reset") == 0) {
        job_cleanup();
        int rc = rl78_reset_run(&s_app.ctx);
        if (rc < 0) { return reply_err(reply, cap, rc, "reset_run failed (need reset pin)"); }
        pex_snprintf(reply, cap, "{\"reset\":true,\"connected\":false}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "signature") == 0) {
        rl78_signature_t sig;
        int rc = rl78_cmd_signature(&s_app.ctx, &sig);
        if (rc < 0) { return reply_err(reply, cap, rc, rl78_status_str(s_app.ctx.last_st1)); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        write_sig_json(&w, &sig);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "security_get") == 0) {
        rl78_security_t sec;
        int rc = rl78_cmd_security_get(&s_app.ctx, &sec);
        if (rc < 0) { return reply_err(reply, cap, rc, rl78_status_str(s_app.ctx.last_st1)); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_hex(&w, "hex", sec.raw, 8u);
        pex_jw_int(&w, "flags", (int64_t)sec.flags);
        pex_jw_bool(&w, "chip_erase_disabled", (sec.flags & 0x01u) == 0u);
        pex_jw_bool(&w, "block_erase_disabled", (sec.flags & 0x02u) == 0u);
        pex_jw_bool(&w, "write_disabled", (sec.flags & 0x04u) == 0u);
        pex_jw_bool(&w, "boot_swap_disabled", (sec.flags & 0x10u) == 0u);
        pex_jw_int(&w, "boot_cluster", (int64_t)sec.boot_cluster);
        pex_jw_int(&w, "shield_start", (int64_t)sec.shield_start);
        pex_jw_int(&w, "shield_end", (int64_t)sec.shield_end);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "security_set") == 0) {
        int confirm = 0;
        pex_json_bool(params, "confirm", &confirm);
        if (!confirm) {
            return reply_err(reply, cap, PEX_EINVAL, "security_set requires confirm:true");
        }
        char hex[24];
        uint8_t sec8[8];
        if (!pex_json_str(params, "hex", hex, sizeof hex) || hex_decode(hex, sec8, 8u) != 8) {
            return reply_err(reply, cap, PEX_EINVAL, "need 8-byte (16 hex char) security payload");
        }
        int rc = rl78_cmd_security_set(&s_app.ctx, sec8);
        if (rc < 0) { return reply_err(reply, cap, rc, rl78_status_str(s_app.ctx.last_st1)); }
        pex_snprintf(reply, cap, "{\"ok\":true}");
        return (int)strlen(reply);
    }

    return reply_err(reply, cap, PEX_EINVAL, "unknown rl78.ctl action");
}

/* ---- Bus Op: rl78.flash --------------------------------------------------- */
static int op_rl78_flash(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[24] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "status") == 0) {
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "active", s_app.phase != JOB_IDLE);
        pex_jw_int(&w, "phase", (int64_t)s_app.phase);
        pex_jw_int(&w, "done", (int64_t)s_app.done_bytes);
        pex_jw_int(&w, "total", (int64_t)s_app.total_bytes);
        pex_jw_int(&w, "rc", (int64_t)s_app.job_rc);
        if (s_app.job_err[0]) { pex_jw_str(&w, "error", s_app.job_err); }
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "abort") == 0) {
        job_cleanup();
        pex_snprintf(reply, cap, "{\"aborted\":true}");
        return (int)strlen(reply);
    }

    if (!s_app.ctx.connected) {
        return reply_err(reply, cap, PEX_ESTATE, "not connected");
    }
    if (s_app.phase != JOB_IDLE) {
        return reply_err(reply, cap, PEX_EBUSY, "flash job already active");
    }

    if (strcmp(act, "erase") == 0) {
        uint32_t addr = 0u, size = RL78_BLOCK_SIZE;
        if (!parse_u32_field(params, "addr", &addr)) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr");
        }
        (void)parse_u32_field(params, "size", &size);
        if (size == 0u) { size = RL78_BLOCK_SIZE; }
        uint32_t start = addr & ~((uint32_t)RL78_BLOCK_SIZE - 1u);
        uint32_t end   = (addr + size + RL78_BLOCK_SIZE - 1u) & ~((uint32_t)RL78_BLOCK_SIZE - 1u);
        uint32_t blocks = 0u;
        for (uint32_t a = start; a < end; a += RL78_BLOCK_SIZE) {
            int rc = rl78_cmd_block_erase(&s_app.ctx, a);
            if (rc < 0) {
                char msg[64];
                pex_snprintf(msg, sizeof msg, "erase failed at 0x%05x (%s)", (unsigned)a, rl78_status_str(s_app.ctx.last_st1));
                return reply_err(reply, cap, rc, msg);
            }
            blocks++;
        }
        pex_snprintf(reply, cap, "{\"erased\":true,\"addr\":%lu,\"blocks\":%lu}",
                     (unsigned long)start, (unsigned long)blocks);
        return (int)strlen(reply);
    }

    if (strcmp(act, "blank_check") == 0) {
        uint32_t addr = 0u, size = RL78_BLOCK_SIZE;
        if (!parse_u32_field(params, "addr", &addr)) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr");
        }
        (void)parse_u32_field(params, "size", &size);
        if (size == 0u) { return reply_err(reply, cap, PEX_EINVAL, "size must be > 0"); }
        int is_blank = 0;
        int rc = rl78_cmd_blank_check(&s_app.ctx, addr, addr + size - 1u, &is_blank);
        if (rc < 0) { return reply_err(reply, cap, rc, rl78_status_str(s_app.ctx.last_st1)); }
        pex_snprintf(reply, cap, "{\"blank\":%s,\"addr\":%lu,\"size\":%lu}",
                     is_blank ? "true" : "false", (unsigned long)addr, (unsigned long)size);
        return (int)strlen(reply);
    }

    if (strcmp(act, "checksum") == 0) {
        uint32_t addr = 0u, size = 0u;
        if (!parse_u32_field(params, "addr", &addr) || !parse_u32_field(params, "size", &size) || size == 0u) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr and size > 0");
        }
        uint16_t cs = 0;
        int rc = rl78_cmd_checksum(&s_app.ctx, addr, addr + size - 1u, &cs);
        if (rc < 0) { return reply_err(reply, cap, rc, rl78_status_str(s_app.ctx.last_st1)); }
        pex_snprintf(reply, cap, "{\"addr\":%lu,\"size\":%lu,\"checksum\":%u,\"hex\":\"0x%04x\"}",
                     (unsigned long)addr, (unsigned long)size, (unsigned)cs, (unsigned)cs);
        return (int)strlen(reply);
    }

    if (strcmp(act, "write_chunk") == 0 || strcmp(act, "verify_chunk") == 0) {
        uint32_t addr = 0u;
        if (!parse_u32_field(params, "addr", &addr)) {
            return reply_err(reply, cap, PEX_EINVAL, "need addr");
        }
        char b64[400];
        if (!pex_json_str(params, "b64", b64, sizeof b64) || !b64[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need b64 payload (<= 256 bytes)");
        }
        uint8_t raw[RL78_MAX_FRAME_DATA];
        int n = b64_decode(b64, raw, sizeof raw);
        if (n <= 0) { return reply_err(reply, cap, PEX_EINVAL, "invalid b64 or > 256 bytes"); }
        int is_verify = (strcmp(act, "verify_chunk") == 0);
        int rc = is_verify
               ? rl78_cmd_verify(&s_app.ctx, addr, raw, (uint32_t)n)
               : rl78_cmd_program(&s_app.ctx, addr, raw, (uint32_t)n);
        if (rc < 0) {
            uint8_t st = s_app.ctx.last_st2 != RL78_ST_ACK ? s_app.ctx.last_st2 : s_app.ctx.last_st1;
            return reply_err(reply, cap, rc, rl78_status_str(st));
        }
        pex_snprintf(reply, cap, "{\"ok\":true,\"addr\":%lu,\"bytes\":%d}", (unsigned long)addr, n);
        return (int)strlen(reply);
    }

    if (strcmp(act, "start") == 0 || strcmp(act, "program_file") == 0) {
        char path[128] = "";
        if (!pex_json_str(params, "path", path, sizeof path) || !path[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need path (sd:/... or lfs:/...)");
        }
        uint32_t addr = 0u;
        (void)parse_u32_field(params, "addr", &addr);
        int opt_erase = 1, opt_verify = 1, opt_reset = 1;
        pex_json_bool(params, "erase", &opt_erase);
        pex_json_bool(params, "verify", &opt_verify);
        if (!pex_json_bool(params, "reset_run", &opt_reset)) {
            pex_json_bool(params, "reset", &opt_reset);
        }
        int rc = start_file_job(path, addr, opt_erase, opt_verify, opt_reset);
        if (rc < 0) { return reply_err(reply, cap, rc, "failed to start RL78 flash job"); }
        pex_snprintf(reply, cap, "{\"started\":true}");
        return (int)strlen(reply);
    }

    return reply_err(reply, cap, PEX_EINVAL, "unknown rl78.flash action");
}

/* ---- Exported C ABI ------------------------------------------------------- */
int rl78_exp_connect(uint8_t tool0_pin, int8_t reset_pin, uint32_t baud, uint16_t vdd_mv) {
    const rl78_phy_ops_t *phy = rl78_phy_select("auto");
    if (!phy) { return PEX_ENOTSUP; }
    if (s_app.ctx.connected) { rl78_disconnect(&s_app.ctx); }
    s_app.phy = NULL;
    rl78_phy_cfg_t cfg = { tool0_pin, reset_pin, baud ? baud : RL78_DEFAULT_BAUD, 1u };
    int rc = rl78_connect(&s_app.ctx, phy, &cfg, vdd_mv ? vdd_mv : RL78_DEFAULT_VDD_MV);
    if (rc == PEX_OK) { s_app.phy = phy; }
    return rc;
}
PEX_EXPORT(rl78_exp_connect);

int rl78_exp_disconnect(void) {
    job_cleanup();
    rl78_disconnect(&s_app.ctx);
    s_app.phy = NULL;
    return PEX_OK;
}
PEX_EXPORT(rl78_exp_disconnect);

int rl78_exp_erase_block(uint32_t addr) {
    return rl78_cmd_block_erase(&s_app.ctx, addr);
}
PEX_EXPORT(rl78_exp_erase_block);

int rl78_exp_program(uint32_t addr, const uint8_t *data, uint32_t len) {
    return rl78_cmd_program(&s_app.ctx, addr, data, len);
}
PEX_EXPORT(rl78_exp_program);

int rl78_exp_verify(uint32_t addr, const uint8_t *data, uint32_t len) {
    return rl78_cmd_verify(&s_app.ctx, addr, data, len);
}
PEX_EXPORT(rl78_exp_verify);

int rl78_exp_checksum(uint32_t start_addr, uint32_t end_addr, uint16_t *out_cs) {
    return rl78_cmd_checksum(&s_app.ctx, start_addr, end_addr, out_cs);
}
PEX_EXPORT(rl78_exp_checksum);

int rl78_exp_reset_run(void) {
    job_cleanup();
    return rl78_reset_run(&s_app.ctx);
}
PEX_EXPORT(rl78_exp_reset_run);

/* ---- PEX Entrypoint ------------------------------------------------------- */
static void stop_all(void) {
    job_cleanup();
    rl78_disconnect(&s_app.ctx);
    s_app.phy = NULL;
    if (s_app.ops_registered) {
        pex_bus_op_remove("rl78.ctl");
        pex_bus_op_remove("rl78.flash");
        s_app.ops_registered = 0;
    }
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_INIT:
        {
            const rl78_phy_ops_t *saved_override = s_app.phy_override;
            memset(&s_app, 0, sizeof s_app);
            s_app.phy_override = saved_override;
            s_app.job_fd = -1;
        }
        return PEX_OK;

    case PEX_APP_RUN:
        if (!s_app.ops_registered) {
            int rc = pex_bus_op("rl78.ctl", op_rl78_ctl, NULL);
            if (rc < 0) { return rc; }
            rc = pex_bus_op("rl78.flash", op_rl78_flash, NULL);
            if (rc < 0) {
                pex_bus_op_remove("rl78.ctl");
                return rc;
            }
            if (pex_avail(pex_bus_declare_events)) {
                static const pex_ev_desc_t k_evs[] = {
                    { "rl78.progress", PEX_EV_HIGH, 0u },
                    { "rl78.done",     PEX_EV_RPC,  0u },
                };
                (void)pex_bus_declare_events(k_evs, 2u);
            }
            s_app.ops_registered = 1;
        }
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        stop_all();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}
