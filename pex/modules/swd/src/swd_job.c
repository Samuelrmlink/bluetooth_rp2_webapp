#include "pex.h"
#include "cm_debug.h"
#include "swd_job.h"
#include "swd_tar.h"
#ifdef CONFIG_SWD_TARGET_LFS
#include "swd_lfs.h"
#endif
#if defined(CONFIG_SWD_TARGET_EFR32MG21) || defined(CONFIG_SWD_TARGET_EFR32MG24)
#define SWD_HAS_EFR32_DCI 1
#include "targets/efr32s2_dci.h"
#endif

PEX_WEAK_IMPORT(pex_bus_stream_reg);
PEX_WEAK_IMPORT(pex_bus_stream_unreg);
PEX_WEAK_IMPORT(pex_bus_caller);
PEX_WEAK_IMPORT(pex_bus_caller_id);
PEX_WEAK_IMPORT(pex_bus_emit_to);

#ifndef CONFIG_SWD_MAX_INFLIGHT
#define CONFIG_SWD_MAX_INFLIGHT 4
#endif
#ifndef CONFIG_SWD_MAX_INLINE_STEPS
#define CONFIG_SWD_MAX_INLINE_STEPS 16
#endif
#ifndef CONFIG_SWD_MAX_INLINE_BYTES
#define CONFIG_SWD_MAX_INLINE_BYTES 1024
#endif
#ifndef CONFIG_SWD_FLASH_ROWS_PER_TICK
#define CONFIG_SWD_FLASH_ROWS_PER_TICK 4
#endif

enum {
    JOB_INLINE = 1,
    JOB_TAR    = 2,
    JOB_BIN    = 3,
};

enum {
    ST_IDLE = 0,
    ST_OPEN_FILE,
    ST_TAR_INDEX,
    ST_TAR_MANIFEST,
    ST_FETCH_STEP,
    ST_RUN_STEP,
    ST_DELAY_WAIT,
    ST_POLL_WAIT,
    ST_WAIT_READY,
    ST_ERASE_LOOP,
    ST_WRITE_OPEN,
    ST_WRITE_READ,
    ST_WRITE_PROG,
    ST_WRITE_DATA,
    ST_READ_LOOP,
    ST_VERIFY_PREP,
    ST_VERIFY_READ,
    ST_VERIFY_CHECK,
    ST_VERIFY_POLL,
#ifdef CONFIG_SWD_TARGET_LFS
    ST_LFS_MOUNT_STEP,
    ST_LFS_WRITE_READ,
    ST_LFS_WRITE_PROG,
    ST_LFS_POLL,
#endif
#ifdef SWD_HAS_EFR32_DCI
    ST_DCI_READ,
    ST_DCI_EXEC,
    ST_DCI_ERASE_RECONNECT,
#endif
};

typedef struct {
    uint8_t  used;
    uint8_t  kind;
    char     ref_raw[40];
    char     path[96];
    /* Inline steps JSON array (heap allocated while queued) */
    char    *inline_json;
    uint32_t inline_len;
    /* .bin options */
    uint32_t bin_addr;
    uint8_t  bin_verify;
    uint8_t  bin_reset;
    uint64_t caller;
    int32_t  rid;
} job_slot_t;

static struct {
    adiv5_ctx_t            *dap;
    const swd_target_ops_t *tgt;
    swd_target_info_t      *tinfo;
    job_slot_t              q[CONFIG_SWD_MAX_INFLIGHT];
    int                     head;
    int                     count;
    int                     running;
    int                     state;
    int                     task_id;
    int                     step_idx;
    int                     bin_phase; /* 0..4 synthetic steps for JOB_BIN */
    /* Current step parameters */
    char                    step_op[32];
    uint32_t                cur_addr;
    uint32_t                cur_size;
    uint32_t                cur_done;
    uint32_t                cur_val;
    uint32_t                cur_clear;
    uint32_t                cur_set;
    uint32_t                cur_mask;
    uint32_t                cur_expect;
    uint32_t                cur_timeout_ms;
    uint32_t                cur_interval_ms;
    uint32_t                cur_start_ms;
    int                     cur_halt;
    int                     cur_nreset;
    uint8_t                 cur_finish;
    uint8_t                 cur_on_error_continue;
    uint8_t                 in_step;
    uint8_t                 wr_use_async;
    uint8_t                 wr_busy;
    uint8_t                 wr_staged;
    uint8_t                 wait_mode;    /* 0=swd, 1=unlocked, 2=dci */
    uint32_t                wait_attempts;
    uint32_t                wr_io_off;
    uint32_t                wr_last_emit;
#ifdef SWD_HAS_EFR32_DCI
    uint8_t                 dci_op;     /* 1=status,2=pubkey,3=aes128,4=otp_cfg,5=lock,6=dis_erase,7=erase,8=en_sec_dbg */
    uint8_t                 dci_slot;   /* 1=sign, 2=command */
    uint8_t                 dci_verify;
    uint8_t                 dci_reconn_phase;
    uint8_t                 dci_did_nreset;
#endif
    char                    cur_file[128];
    /* Active file / tar state */
    swd_tar_t               tar;
    int                     bin_fd;
    uint32_t                file_off;
    uint32_t                file_size;
    uint32_t                crc32;
    uint32_t                verify_crc;
    uint32_t                verify_done;
    uint8_t                 use_readback_crc;
    int                     lfs_poll_next;
    uint8_t                 lfs_poll_fin;
    uint8_t                 io_buf[4096];
    uint32_t                io_have;
    uint8_t                 coal_buf[4096];
    uint32_t                coal_addr;
    uint32_t                coal_len;
    char                    step_buf[1280];
    /* Results accumulator for inline / step outputs */
    char                    res_buf[1024];
    pex_jw_t                res_jw;
} s_job;

static int b64_char_val(char c) {
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

static int b64_decode_buf(const char *s, uint8_t *out, uint32_t cap) {
    uint32_t acc = 0, out_n = 0;
    int bits = 0;
    for (; *s; s++) {
        char c = *s;
        if (c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (c == '=') { break; }
            continue;
        }
        int v = b64_char_val(c);
        if (v < 0) { return PEX_EINVAL; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out_n >= cap) { return PEX_ENOSPC; }
            out[out_n++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return (int)out_n;
}

static int hex_decode_buf(const char *hex, uint8_t *out, uint32_t cap) {
    size_t n = strlen(hex);
    if ((n & 1u) != 0 || n / 2u > cap) { return PEX_EINVAL; }
    for (size_t i = 0; i < n / 2u; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2u + (size_t)j];
            uint8_t d;
            if (c >= '0' && c <= '9') { d = (uint8_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint8_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint8_t)(c - 'A' + 10); }
            else { return PEX_EINVAL; }
            b = (uint8_t)((b << 4) | d);
        }
        out[i] = b;
    }
    return (int)(n / 2u);
}

/* ---- helpers -------------------------------------------------------------- */
static uint32_t swd_crc32_update(uint32_t crc, const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    crc = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static int parse_u32(const char *json, const char *path, uint32_t *out) {
    int64_t iv = 0;
    if (pex_json_int(json, path, &iv)) {
        *out = (uint32_t)iv;
        return 1;
    }
    char buf[24];
    if (!pex_json_str(json, path, buf, sizeof buf)) { return 0; }
    const char *p = buf;
    uint32_t v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) { return 0; }
        while (*p) {
            char c = *p++;
            uint32_t d;
            if (c >= '0' && c <= '9') { d = (uint32_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint32_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint32_t)(c - 'A' + 10); }
            else { return 0; }
            v = (v << 4) | d;
        }
    } else {
        if (!*p) { return 0; }
        while (*p) {
            if (*p < '0' || *p > '9') { return 0; }
            v = v * 10u + (uint32_t)(*p++ - '0');
        }
    }
    *out = v;
    return 1;
}

static void emit_step(const job_slot_t *slot, int step, int rc, uint32_t done, uint32_t total) {
    char buf[160];
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_raw(&w, "ref", slot->ref_raw);
    pex_jw_int(&w, "step", step);
    pex_jw_int(&w, "rc", rc);
    if (total > 0) {
        pex_jw_int(&w, "bytes_done", (int64_t)done);
        pex_jw_int(&w, "bytes_total", (int64_t)total);
    }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        if (slot->caller != 0u && pex_avail(pex_bus_emit_to)) {
            (void)pex_bus_emit_to(slot->caller, slot->rid, "swd.job.step", buf);
        } else {
            (void)pex_bus_emit("swd.job.step", buf);
        }
    }
}

static void close_active_files(void) {
    if (s_job.bin_fd >= 0 && s_job.bin_fd != s_job.tar.fd) {
        pex_fs_close(s_job.bin_fd);
    }
    s_job.bin_fd = -1;
    swd_tar_close(&s_job.tar);
}

static void free_slot(job_slot_t *slot) {
    if (slot->inline_json) {
        pex_free(slot->inline_json);
        slot->inline_json = NULL;
    }
    memset(slot, 0, sizeof *slot);
}

static void kick_next(void);

static int step_task(void *arg);

static void schedule_soon(uint32_t delay_ms) {
    if (s_job.task_id > 0) {
        pex_sched_cancel(s_job.task_id);
        s_job.task_id = 0;
    }
    if (delay_ms == 0) {
        s_job.task_id = pex_sched_post(step_task, NULL);
    } else {
        s_job.task_id = pex_sched_after(delay_ms, step_task, NULL);
    }
}

static void finish_active(int rc) {
    job_slot_t *slot = &s_job.q[s_job.head];
    close_active_files();

    pex_jw_end(&s_job.res_jw);
    int rlen = pex_jw_finish(&s_job.res_jw);
    static char ev[1200];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof ev);
    pex_jw_obj(&w, NULL);
    pex_jw_raw(&w, "ref", slot->ref_raw);
    pex_jw_int(&w, "rc", rc);
    pex_jw_int(&w, "step", s_job.step_idx);
    if (rlen > 0) { pex_jw_raw(&w, "results", s_job.res_buf); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        if (slot->caller != 0u && pex_avail(pex_bus_emit_to)) {
            (void)pex_bus_emit_to(slot->caller, slot->rid, "swd.job.done", ev);
        } else {
            (void)pex_bus_emit("swd.job.done", ev);
        }
    }

    free_slot(slot);
    s_job.head = (s_job.head + 1) % CONFIG_SWD_MAX_INFLIGHT;
    s_job.count--;
    s_job.running = 0;
    s_job.state = ST_IDLE;
    if (s_job.count > 0) { kick_next(); }
}

static void add_u32_result(int step, uint32_t val) {
    char hex[12];
    pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)val);
    pex_jw_obj(&s_job.res_jw, NULL);
    pex_jw_int(&s_job.res_jw, "step", step);
    pex_jw_str(&s_job.res_jw, "val", hex);
    pex_jw_end(&s_job.res_jw);
}

static void add_hex_result(int step, const uint8_t *data, uint32_t len) {
    pex_jw_obj(&s_job.res_jw, NULL);
    pex_jw_int(&s_job.res_jw, "step", step);
    pex_jw_hex(&s_job.res_jw, "hex", data, len);
    pex_jw_end(&s_job.res_jw);
}

static void fail_or_continue_step(int rc, uint16_t se_st, int has_se) {
    job_slot_t *slot = &s_job.q[s_job.head];
    if (s_job.cur_on_error_continue) {
        pex_jw_obj(&s_job.res_jw, NULL);
        pex_jw_int(&s_job.res_jw, "step", s_job.step_idx);
        pex_jw_str(&s_job.res_jw, "op", s_job.step_op);
        pex_jw_int(&s_job.res_jw, "rc", rc);
        if (has_se) { pex_jw_int(&s_job.res_jw, "se_status", (int64_t)se_st); }
        pex_jw_bool(&s_job.res_jw, "continued", 1);
        pex_jw_end(&s_job.res_jw);
        emit_step(slot, s_job.step_idx, rc, 0, 0);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
        return;
    }
    finish_active(rc);
}

static int flush_write_coal(int finish) {
    if (s_job.coal_len > 0u) {
        if (!s_job.tgt || !s_job.tgt->write_page) { return PEX_ENOTSUP; }
        uint32_t psz = (s_job.tinfo && s_job.tinfo->page_size) ? s_job.tinfo->page_size : 64u;
        uint32_t off = 0u;
        while (off < s_job.coal_len) {
            uint32_t plen = s_job.coal_len - off;
            if (plen > psz) { plen = psz; }
            int rc = s_job.tgt->write_page(s_job.dap, s_job.tinfo,
                                           s_job.coal_addr + off, s_job.coal_buf + off, plen);
            if (rc < 0) { return rc; }
            off += plen;
        }
        s_job.coal_len = 0u;
    }
    if (finish && s_job.tgt && s_job.tgt->flash_finish) {
        int frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
        if (frc < 0) { return frc; }
    }
    return PEX_OK;
}

static int parse_and_start_step(const char *step_json) {
    job_slot_t *slot = &s_job.q[s_job.head];
    if (!pex_json_str(step_json, "op", s_job.step_op, sizeof s_job.step_op)) {
        return PEX_EINVAL;
    }
    if (strcmp(s_job.step_op, "write_data") != 0 && s_job.coal_len > 0u) {
        int frc = flush_write_coal(0);
        if (frc < 0) { return frc; }
    }
    s_job.cur_addr = 0;
    s_job.cur_size = 0;
    s_job.cur_done = 0;
    s_job.cur_val = 0;
    s_job.cur_clear = 0;
    s_job.cur_set = 0;
    s_job.cur_mask = 0;
    s_job.cur_expect = 0;
    s_job.cur_timeout_ms = 50;
    s_job.cur_interval_ms = 5;
    s_job.cur_halt = 0;
    s_job.cur_nreset = 0;
    s_job.cur_finish = 1;
    s_job.cur_on_error_continue = 0;
    s_job.cur_file[0] = 0;

    char oe[16];
    if (pex_json_str(step_json, "on_error", oe, sizeof oe)) {
        if (strcmp(oe, "continue") == 0) { s_job.cur_on_error_continue = 1u; }
        else if (strcmp(oe, "halt") == 0) { s_job.cur_on_error_continue = 0u; }
        else { return PEX_EINVAL; }
    }

    if (slot->kind != JOB_INLINE) {
        emit_step(slot, s_job.step_idx, 0, 0, 0);
    }

    const char *op = s_job.step_op;
    if (strcmp(op, "halt") == 0) {
        int rc = cm_halt(s_job.dap);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "resume") == 0) {
        int detach = 0;
        pex_json_bool(step_json, "detach", &detach);
        int rc = cm_resume(s_job.dap, detach);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "step") == 0) {
        int rc = cm_step(s_job.dap);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "reset") == 0) {
        pex_json_bool(step_json, "halt", &s_job.cur_halt);
        pex_json_bool(step_json, "nreset", &s_job.cur_nreset);
        int rc = (s_job.tgt && s_job.tgt->reset) ? s_job.tgt->reset(s_job.dap, s_job.cur_halt, s_job.cur_nreset)
                                                 : cm_reset(s_job.dap, s_job.cur_halt, s_job.cur_nreset);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "delay_ms") == 0) {
        uint32_t ms = 1;
        parse_u32(step_json, "ms", &ms);
        s_job.cur_timeout_ms = ms;
        s_job.cur_start_ms = pex_ms();
        s_job.state = ST_DELAY_WAIT;
        schedule_soon(ms);
        return PEX_EPENDING;
    }
    if (strcmp(op, "wait_ready") == 0) {
        char mode[16] = "swd";
        uint32_t timeout_ms = 2000u, interval_ms = 25u, settle_ms = 15u;
        pex_json_str(step_json, "mode", mode, sizeof mode);
        parse_u32(step_json, "timeout_ms", &timeout_ms);
        parse_u32(step_json, "interval_ms", &interval_ms);
        parse_u32(step_json, "settle_ms", &settle_ms);
        if (interval_ms < 5u) { interval_ms = 5u; }
        if (strcmp(mode, "swd") == 0) {
            s_job.wait_mode = 0u;
        } else if (strcmp(mode, "unlocked") == 0) {
            s_job.wait_mode = 1u;
#ifdef SWD_HAS_EFR32_DCI
        } else if (strcmp(mode, "dci") == 0) {
            s_job.wait_mode = 2u;
#endif
        } else {
            return PEX_EINVAL;
        }
        s_job.cur_timeout_ms = timeout_ms;
        s_job.cur_interval_ms = interval_ms;
        s_job.cur_start_ms = pex_ms();
        s_job.wait_attempts = 0u;
        s_job.state = ST_WAIT_READY;
        schedule_soon(settle_ms);
        return PEX_EPENDING;
    }
    if (strcmp(op, "read_u32") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr)) { return PEX_EINVAL; }
        uint32_t v = 0;
        int rc = adiv5_mem_read32(s_job.dap, s_job.cur_addr, &v);
        if (rc < 0) { return rc; }
        add_u32_result(s_job.step_idx, v);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "write_u32") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr) ||
            !parse_u32(step_json, "val", &s_job.cur_val)) { return PEX_EINVAL; }
        int rc = adiv5_mem_write32(s_job.dap, s_job.cur_addr, s_job.cur_val);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "rmw_u32") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr)) { return PEX_EINVAL; }
        parse_u32(step_json, "clear", &s_job.cur_clear);
        parse_u32(step_json, "set", &s_job.cur_set);
        uint32_t v = 0;
        int rc = adiv5_mem_read32(s_job.dap, s_job.cur_addr, &v);
        if (rc < 0) { return rc; }
        v = (v & ~s_job.cur_clear) | s_job.cur_set;
        rc = adiv5_mem_write32(s_job.dap, s_job.cur_addr, v);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "poll_mask") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr) ||
            !parse_u32(step_json, "mask", &s_job.cur_mask) ||
            !parse_u32(step_json, "expect", &s_job.cur_expect)) { return PEX_EINVAL; }
        parse_u32(step_json, "timeout_ms", &s_job.cur_timeout_ms);
        parse_u32(step_json, "interval_ms", &s_job.cur_interval_ms);
        if (s_job.cur_interval_ms == 0) { s_job.cur_interval_ms = 1; }
        s_job.cur_start_ms = pex_ms();
        s_job.state = ST_POLL_WAIT;
        return PEX_OK;
    }
    if (strcmp(op, "erase_chip") == 0) {
        if (!s_job.tgt || !s_job.tgt->chip_erase) { return PEX_ENOTSUP; }
        int rc = s_job.tgt->chip_erase(s_job.dap);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "erase_sectors") == 0) {
        if (!s_job.tgt || !s_job.tgt->flash_prep || (!s_job.tgt->erase_sector && !s_job.tgt->erase_block)) {
            return PEX_ENOTSUP;
        }
        if (!parse_u32(step_json, "addr", &s_job.cur_addr) ||
            !parse_u32(step_json, "size", &s_job.cur_size)) { return PEX_EINVAL; }
        int fin = 1;
        pex_json_bool(step_json, "finish", &fin);
        s_job.cur_finish = (uint8_t)(fin != 0);
        int rc = s_job.tgt->flash_prep(s_job.dap, s_job.tinfo);
        if (rc < 0) { return rc; }
        uint32_t ssz = s_job.tinfo->sector_size ? s_job.tinfo->sector_size : 256u;
        s_job.cur_size = (s_job.cur_size + ssz - 1u) & ~(ssz - 1u);
        s_job.cur_done = 0;
        s_job.state = ST_ERASE_LOOP;
        return PEX_OK;
    }
    if (strcmp(op, "flash_finish") == 0) {
        if (s_job.tgt && s_job.tgt->flash_finish) {
            int rc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
            if (rc < 0) { return rc; }
        }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "write_data") == 0) {
        if (!s_job.tgt || !s_job.tgt->write_page || !s_job.tgt->flash_prep) { return PEX_ENOTSUP; }
        if (!parse_u32(step_json, "addr", &s_job.cur_addr)) { return PEX_EINVAL; }
        int fin = 1;
        pex_json_bool(step_json, "finish", &fin);
        s_job.cur_finish = (uint8_t)(fin != 0);
        static char enc[1536];
        int n = PEX_EINVAL;
        if (pex_json_str(step_json, "b64", enc, sizeof enc)) {
            n = b64_decode_buf(enc, s_job.io_buf, sizeof s_job.io_buf);
        } else if (pex_json_str(step_json, "hex", enc, sizeof enc)) {
            n = hex_decode_buf(enc, s_job.io_buf, sizeof s_job.io_buf);
        }
        if (n <= 0) { return (n < 0) ? n : PEX_EINVAL; }
        int rc = s_job.tgt->flash_prep(s_job.dap, s_job.tinfo);
        if (rc < 0) { return rc; }
        s_job.io_have = (uint32_t)n;
        s_job.cur_size = (uint32_t)n;
        s_job.cur_done = 0;
        s_job.state = ST_WRITE_DATA;
        return PEX_OK;
    }
    if (strcmp(op, "verify_crc32") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr) ||
            !parse_u32(step_json, "size", &s_job.cur_size) ||
            !parse_u32(step_json, "crc32", &s_job.crc32)) { return PEX_EINVAL; }
        s_job.verify_crc = 0;
        s_job.verify_done = 0;
        s_job.use_readback_crc = 0;
        s_job.state = ST_VERIFY_CHECK;
        return PEX_OK;
    }
    if (strcmp(op, "write_sectors") == 0 || strcmp(op, "verify") == 0) {
        if (!s_job.tgt || !s_job.tgt->write_page) { return PEX_ENOTSUP; }
        if (!parse_u32(step_json, "addr", &s_job.cur_addr)) { return PEX_EINVAL; }
        int fin = 1;
        pex_json_bool(step_json, "finish", &fin);
        s_job.cur_finish = (uint8_t)(fin != 0);
        int is_verify = (strcmp(op, "verify") == 0);
        if (slot->kind == JOB_TAR) {
            if (!pex_json_str(step_json, "file", s_job.cur_file, sizeof s_job.cur_file)) {
                return PEX_EINVAL;
            }
            const swd_tar_entry_t *e = swd_tar_find(&s_job.tar, s_job.cur_file);
            if (!e) { return PEX_ENOENT; }
            s_job.bin_fd = s_job.tar.fd;
            s_job.file_off = e->data_off;
            s_job.file_size = e->size;
        } else if (slot->kind == JOB_BIN) {
            s_job.file_off = 0;
        } else {
            return PEX_EINVAL;
        }
        uint32_t sub_off = 0, sub_sz = s_job.file_size;
        parse_u32(step_json, "offset", &sub_off);
        parse_u32(step_json, "size", &sub_sz);
        if (sub_off > s_job.file_size || sub_sz > s_job.file_size - sub_off) { return PEX_EINVAL; }
        s_job.file_off += sub_off;
        s_job.cur_size = sub_sz;
        s_job.cur_done = 0;
        s_job.crc32 = 0;
        s_job.verify_crc = 0;
        s_job.verify_done = 0;
        s_job.use_readback_crc = 0;
        if (!is_verify) {
            int rc = s_job.tgt->flash_prep(s_job.dap, s_job.tinfo);
            if (rc < 0) { return rc; }
            s_job.wr_use_async = (s_job.tgt->write_async_stage &&
                                  s_job.tgt->write_async_poll &&
                                  s_job.tgt->write_async_kick &&
                                  SWD_FLASHER_STUB_ENABLED(s_job.dap)) ? 1u : 0u;
            s_job.wr_busy = 0u;
            s_job.wr_staged = 0u;
            s_job.wr_io_off = 0u;
            s_job.wr_last_emit = 0u;
            s_job.state = ST_WRITE_READ;
        } else {
            s_job.state = ST_VERIFY_READ;
        }
        return PEX_OK;
    }
    if (strcmp(op, "read_sectors") == 0) {
        if (!parse_u32(step_json, "addr", &s_job.cur_addr) ||
            !parse_u32(step_json, "size", &s_job.cur_size)) { return PEX_EINVAL; }
        if (s_job.cur_size > CONFIG_SWD_MAX_INLINE_BYTES) { return PEX_EINVAL; }
        s_job.cur_done = 0;
        s_job.state = ST_READ_LOOP;
        return PEX_OK;
    }
#ifdef CONFIG_SWD_TARGET_LFS
    if (strcmp(op, "lfs_mount") == 0) {
        uint32_t off = 0, bsz = 4096u, blocks = 0, nmax = 0;
        if (!parse_u32(step_json, "offset", &off) && !parse_u32(step_json, "addr", &off)) {
            return PEX_EINVAL;
        }
        parse_u32(step_json, "block_size", &bsz);
        parse_u32(step_json, "blocks", &blocks);
        parse_u32(step_json, "name_max", &nmax);
        int rc = swd_lfs_job_mount_begin(off, bsz, blocks, nmax);
        if (rc < 0) { return rc; }
        s_job.state = ST_LFS_MOUNT_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "lfs_format") == 0) {
        uint32_t off = 0, bsz = 4096u, blocks = 0, nmax = 64u;
        if (!parse_u32(step_json, "offset", &off) && !parse_u32(step_json, "addr", &off)) {
            return PEX_EINVAL;
        }
        parse_u32(step_json, "block_size", &bsz);
        if (!parse_u32(step_json, "blocks", &blocks)) { return PEX_EINVAL; }
        parse_u32(step_json, "name_max", &nmax);
        int rc = swd_lfs_job_format(off, bsz, blocks, nmax);
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "lfs_mkdir") == 0) {
        char p[128];
        if (!pex_json_str(step_json, "path", p, sizeof p)) { return PEX_EINVAL; }
        int rc = swd_lfs_job_mkdir(p);
        if (rc == PEX_EPENDING) {
            s_job.cur_start_ms = pex_ms();
            s_job.lfs_poll_next = ST_FETCH_STEP;
            s_job.lfs_poll_fin = 1;
            s_job.state = ST_LFS_POLL;
            schedule_soon(5);
            return PEX_EPENDING;
        }
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "lfs_rm") == 0) {
        char p[128];
        if (!pex_json_str(step_json, "path", p, sizeof p)) { return PEX_EINVAL; }
        int rc = swd_lfs_job_rm(p);
        if (rc == PEX_EPENDING) {
            s_job.cur_start_ms = pex_ms();
            s_job.lfs_poll_next = ST_FETCH_STEP;
            s_job.lfs_poll_fin = 1;
            s_job.state = ST_LFS_POLL;
            schedule_soon(5);
            return PEX_EPENDING;
        }
        if (rc < 0) { return rc; }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "lfs_unmount") == 0) {
        swd_lfs_unmount();
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        return PEX_OK;
    }
    if (strcmp(op, "lfs_write") == 0) {
        char dst[128];
        char src[128];
        int has_dst = pex_json_str(step_json, "dst", dst, sizeof dst);
        if (slot->kind == JOB_TAR && pex_json_str(step_json, "file", src, sizeof src)) {
            const swd_tar_entry_t *e = swd_tar_find(&s_job.tar, src);
            if (!e) { return PEX_ENOENT; }
            pex_snprintf(s_job.cur_file, sizeof s_job.cur_file, "%s", has_dst ? dst : src);
            s_job.bin_fd = s_job.tar.fd;
            s_job.file_off = e->data_off;
            s_job.cur_size = e->size;
            s_job.cur_done = 0;
            if (s_job.cur_size == 0) {
                int rc = swd_lfs_job_write_chunk(s_job.cur_file, 0, s_job.io_buf, 0, 1, NULL);
                if (rc == PEX_EPENDING) {
                    s_job.cur_start_ms = pex_ms();
                    s_job.lfs_poll_next = ST_FETCH_STEP;
                    s_job.lfs_poll_fin = 1;
                    s_job.state = ST_LFS_POLL;
                    schedule_soon(5);
                    return PEX_EPENDING;
                }
                if (rc < 0) { return rc; }
                s_job.step_idx++;
                s_job.state = ST_FETCH_STEP;
                return PEX_OK;
            }
            s_job.state = ST_LFS_WRITE_READ;
            return PEX_OK;
        }
        return PEX_EINVAL;
    }
#endif
#ifdef SWD_HAS_EFR32_DCI
    if (strcmp(op, "dci_se_status") == 0) {
        s_job.dci_op = 1u;
        s_job.state = ST_DCI_EXEC;
        return PEX_OK;
    }
    if (strcmp(op, "dci_write_pubkey") == 0 ||
        strcmp(op, "dci_write_aes_key") == 0 ||
        strcmp(op, "dci_write_otp_config") == 0 ||
        strcmp(op, "dci_lock_debug") == 0 ||
        strcmp(op, "dci_enable_secure_debug") == 0 ||
        strcmp(op, "dci_disable_device_erase") == 0 ||
        strcmp(op, "dci_erase_device") == 0) {
        int confirm = 0;
        pex_json_bool(step_json, "confirm", &confirm);
        if (!confirm) { s_job.cur_on_error_continue = 0; return PEX_EINVAL; }

        if (strcmp(op, "dci_lock_debug") == 0) { s_job.dci_op = 5u; s_job.state = ST_DCI_EXEC; return PEX_OK; }
        if (strcmp(op, "dci_disable_device_erase") == 0) { s_job.dci_op = 6u; s_job.state = ST_DCI_EXEC; return PEX_OK; }
        if (strcmp(op, "dci_erase_device") == 0) { s_job.dci_op = 7u; s_job.state = ST_DCI_EXEC; return PEX_OK; }
        if (strcmp(op, "dci_enable_secure_debug") == 0) { s_job.dci_op = 8u; s_job.state = ST_DCI_EXEC; return PEX_OK; }

        uint32_t need_len = 0u;
        int verify = 1;
        pex_json_bool(step_json, "verify", &verify);
        s_job.dci_verify = (uint8_t)(verify != 0);

        if (strcmp(op, "dci_write_pubkey") == 0) {
            char sl[16] = "";
            if (!pex_json_str(step_json, "slot", sl, sizeof sl)) { return PEX_EINVAL; }
            if (strcmp(sl, "sign") == 0) { s_job.dci_slot = EFR32_DCI_SLOT_SIGN; }
            else if (strcmp(sl, "command") == 0 || strcmp(sl, "cmd") == 0) { s_job.dci_slot = EFR32_DCI_SLOT_COMMAND; }
            else { return PEX_EINVAL; }
            s_job.dci_op = 2u;
            need_len = 64u;
        } else if (strcmp(op, "dci_write_aes_key") == 0) {
            s_job.dci_op = 3u;
            need_len = 16u;
        } else {
            s_job.dci_op = 4u;
            need_len = 24u;
        }

        char src[128];
        if (slot->kind == JOB_TAR && pex_json_str(step_json, "file", src, sizeof src)) {
            const swd_tar_entry_t *e = swd_tar_find(&s_job.tar, src);
            if (!e) { return PEX_ENOENT; }
            if (e->size != need_len) { return PEX_EINVAL; }
            s_job.bin_fd = s_job.tar.fd;
            s_job.file_off = e->data_off;
            s_job.cur_size = need_len;
            s_job.state = ST_DCI_READ;
            return PEX_OK;
        }
        static char hbuf[140];
        if (pex_json_str(step_json, "hex", hbuf, sizeof hbuf)) {
            size_t hl = strlen(hbuf);
            if (hl != need_len * 2u) { return PEX_EINVAL; }
            for (uint32_t i = 0; i < need_len; i++) {
                uint8_t b = 0;
                for (int k = 0; k < 2; k++) {
                    char c = hbuf[i * 2u + (uint32_t)k];
                    uint8_t d;
                    if (c >= '0' && c <= '9') { d = (uint8_t)(c - '0'); }
                    else if (c >= 'a' && c <= 'f') { d = (uint8_t)(c - 'a' + 10); }
                    else if (c >= 'A' && c <= 'F') { d = (uint8_t)(c - 'A' + 10); }
                    else { return PEX_EINVAL; }
                    b = (uint8_t)((b << 4) | d);
                }
                s_job.io_buf[i] = b;
            }
            memset(hbuf, 0, sizeof hbuf);
            s_job.io_have = need_len;
            s_job.cur_size = need_len;
            s_job.state = ST_DCI_EXEC;
            return PEX_OK;
        }
        return PEX_EINVAL;
    }
#endif
    return PEX_EINVAL;
}

/* ---- FS callbacks for tar / bin / steps ----------------------------------- */
static void on_next_step_read(void *arg, int rc) {
    (void)arg;
    if (rc < 0) { finish_active(rc); return; }
    if (rc == 0) {
        finish_active(PEX_OK);
        return;
    }
    s_job.state = ST_RUN_STEP;
    int prc = parse_and_start_step(s_job.step_buf);
    if (prc == PEX_EPENDING) { return; }
    if (prc < 0) { fail_or_continue_step(prc, 0u, 0); return; }
    schedule_soon(0);
}

static void on_manifest_ready(void *arg, int rc) {
    (void)arg;
    if (rc < 0) { finish_active(rc); return; }
    s_job.state = ST_FETCH_STEP;
    schedule_soon(0);
}

static void on_tar_indexed(void *arg, int rc) {
    (void)arg;
    if (rc < 0) { finish_active(rc); return; }
    const swd_tar_entry_t *m = swd_tar_find(&s_job.tar, "manifest.json");
    if (!m) { m = swd_tar_find(&s_job.tar, "swd.json"); }
    if (!m) { finish_active(PEX_ENOENT); return; }
    s_job.state = ST_TAR_MANIFEST;
    swd_tar_steps_begin(&s_job.tar, m, on_manifest_ready, NULL);
}

static void on_file_open(void *arg, int rc) {
    (void)arg;
    if (rc < 0) { finish_active(rc); return; }
    job_slot_t *slot = &s_job.q[s_job.head];
    int32_t sz = pex_fs_size(rc);
    if (sz <= 0) { pex_fs_close(rc); finish_active(PEX_EFORMAT); return; }
    s_job.file_size = (uint32_t)sz;
    if (slot->kind == JOB_TAR) {
        s_job.state = ST_TAR_INDEX;
        swd_tar_index_start(&s_job.tar, rc, (uint32_t)sz, on_tar_indexed, NULL);
    } else {
        s_job.bin_fd = rc;
        s_job.bin_phase = 0;
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
    }
}

static void on_chunk_read(void *arg, int rc) {
    (void)arg;
    if (rc <= 0) { finish_active(rc < 0 ? rc : PEX_EIO); return; }
    s_job.io_have = (uint32_t)rc;
    if (s_job.state == ST_WRITE_READ) {
        s_job.wr_io_off = 0u;
        s_job.state = ST_WRITE_PROG;
    } else if (s_job.state == ST_VERIFY_READ) {
        s_job.crc32 = swd_crc32_update(s_job.crc32, s_job.io_buf, s_job.io_have);
        s_job.cur_done += s_job.io_have;
        if (s_job.cur_done >= s_job.cur_size) {
            s_job.state = ST_VERIFY_CHECK;
        }
#ifdef CONFIG_SWD_TARGET_LFS
    } else if (s_job.state == ST_LFS_WRITE_READ) {
        s_job.state = ST_LFS_WRITE_PROG;
#endif
#ifdef SWD_HAS_EFR32_DCI
    } else if (s_job.state == ST_DCI_READ) {
        s_job.state = ST_DCI_EXEC;
#endif
    }
    if (!s_job.in_step) {
        schedule_soon(0);
    }
}

/* ---- cooperative job state machine ---------------------------------------- */
static int step_task(void *arg) {
    (void)arg;
    s_job.task_id = 0;
    uint32_t t0 = pex_ms();
    int iters = 0, done_jobs = 0;
    while (s_job.running && iters++ < 256) {
    job_slot_t *slot = &s_job.q[s_job.head];

    switch (s_job.state) {
    case ST_FETCH_STEP: {
        if (slot->kind == JOB_INLINE) {
            char key[24];
            size_t len = 0;
            pex_snprintf(key, sizeof key, "%d", s_job.step_idx);
            const char *elem = pex_json_find(slot->inline_json, key, &len);
            if (!elem) {
                finish_active(PEX_OK);
                done_jobs++;
                if (s_job.running && s_job.state == ST_FETCH_STEP &&
                    s_job.q[s_job.head].kind == JOB_INLINE &&
                    done_jobs < 4 && (uint32_t)(pex_ms() - t0) < 60u) {
                    if (s_job.task_id > 0) {
                        pex_sched_cancel(s_job.task_id);
                        s_job.task_id = 0;
                    }
                    continue;
                }
                return PEX_TASK_DONE;
            }
            if (len >= sizeof s_job.step_buf) { finish_active(PEX_ENOSPC); return PEX_TASK_DONE; }
            memcpy(s_job.step_buf, elem, len);
            s_job.step_buf[len] = 0;
            s_job.state = ST_RUN_STEP;
            int prc = parse_and_start_step(s_job.step_buf);
            if (prc == PEX_EPENDING) { return PEX_TASK_DONE; }
            if (prc < 0) { fail_or_continue_step(prc, 0u, 0); return PEX_TASK_DONE; }
            if ((s_job.state == ST_FETCH_STEP || s_job.state == ST_WRITE_DATA) &&
                (uint32_t)(pex_ms() - t0) < 60u) {
                continue;
            }
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        if (slot->kind == JOB_TAR) {
            swd_tar_next_step(&s_job.tar, s_job.step_buf, sizeof s_job.step_buf, on_next_step_read, NULL);
            return PEX_TASK_DONE;
        }
        if (slot->kind == JOB_BIN) {
            if (s_job.bin_phase == 0) {
                pex_snprintf(s_job.step_buf, sizeof s_job.step_buf, "{\"op\":\"halt\"}");
            } else if (s_job.bin_phase == 1) {
                pex_snprintf(s_job.step_buf, sizeof s_job.step_buf,
                             "{\"op\":\"erase_sectors\",\"addr\":%u,\"size\":%u}",
                             (unsigned)slot->bin_addr, (unsigned)s_job.file_size);
            } else if (s_job.bin_phase == 2) {
                pex_snprintf(s_job.step_buf, sizeof s_job.step_buf,
                             "{\"op\":\"write_sectors\",\"addr\":%u}",
                             (unsigned)slot->bin_addr);
            } else if (s_job.bin_phase == 3 && slot->bin_verify) {
                pex_snprintf(s_job.step_buf, sizeof s_job.step_buf,
                             "{\"op\":\"verify\",\"addr\":%u}",
                             (unsigned)slot->bin_addr);
            } else if (s_job.bin_phase == 4 && slot->bin_reset) {
                pex_snprintf(s_job.step_buf, sizeof s_job.step_buf,
                             "{\"op\":\"reset\",\"halt\":false}");
            } else if (s_job.bin_phase >= 5) {
                finish_active(PEX_OK);
                return PEX_TASK_DONE;
            } else {
                s_job.bin_phase++;
                schedule_soon(0);
                return PEX_TASK_DONE;
            }
            s_job.bin_phase++;
            on_next_step_read(NULL, (int)strlen(s_job.step_buf));
            return PEX_TASK_DONE;
        }
        finish_active(PEX_EINVAL);
        return PEX_TASK_DONE;
    }

    case ST_DELAY_WAIT:
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
        return PEX_TASK_DONE;

    case ST_POLL_WAIT: {
        uint32_t v = 0;
        int rc = adiv5_mem_read32(s_job.dap, s_job.cur_addr, &v);
        if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
        if ((v & s_job.cur_mask) == s_job.cur_expect) {
            add_u32_result(s_job.step_idx, v);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        if ((uint32_t)(pex_ms() - s_job.cur_start_ms) >= s_job.cur_timeout_ms) {
            fail_or_continue_step(PEX_EAGAIN, 0u, 0);
            return PEX_TASK_DONE;
        }
        schedule_soon(s_job.cur_interval_ms);
        return PEX_TASK_DONE;
    }

    case ST_WAIT_READY: {
        s_job.wait_attempts++;
        int ready = 0;
        if (s_job.wait_mode == 0u) {
            /* "swd": verify DP responds; re-attach if reset dropped SWD DP */
            uint32_t dpidr = 0;
            if (s_job.dap->connected &&
                adiv5_dp_read(s_job.dap, ADIV5_DP_DPIDR, &dpidr) == PEX_OK &&
                dpidr != 0u && dpidr != 0xFFFFFFFFu) {
                ready = 1;
            } else {
                uint8_t saved_no_stub = s_job.dap->no_flasher_stub;
                int rc = adiv5_connect_target(s_job.dap, s_job.dap->phy,
                                              s_job.tgt ? s_job.tgt->targetsel : 0u,
                                              s_job.tgt ? s_job.tgt->dormant : 0u,
                                              s_job.tgt ? s_job.tgt->ap_base : 0u);
                s_job.dap->no_flasher_stub = saved_no_stub;
                if (rc == PEX_OK && s_job.tgt && s_job.tgt->probe) {
                    rc = s_job.tgt->probe(s_job.dap, s_job.tinfo);
                }
                if (rc == PEX_OK) { ready = 1; }
            }
        } else if (s_job.wait_mode == 1u) {
            /* "unlocked": verify SWD DP + AHB-AP #0 is unlocked */
            uint32_t dpidr = 0;
            if (s_job.dap->connected && s_job.tinfo && !s_job.tinfo->locked &&
                adiv5_dp_read(s_job.dap, ADIV5_DP_DPIDR, &dpidr) == PEX_OK &&
                dpidr != 0u && dpidr != 0xFFFFFFFFu) {
                ready = 1;
            } else {
                uint8_t saved_no_stub = s_job.dap->no_flasher_stub;
                int rc = adiv5_connect_target(s_job.dap, s_job.dap->phy,
                                              s_job.tgt ? s_job.tgt->targetsel : 0u,
                                              s_job.tgt ? s_job.tgt->dormant : 0u,
                                              s_job.tgt ? s_job.tgt->ap_base : 0u);
                s_job.dap->no_flasher_stub = saved_no_stub;
                if (rc == PEX_OK && s_job.tgt && s_job.tgt->probe) {
                    rc = s_job.tgt->probe(s_job.dap, s_job.tinfo);
                }
                if (rc == PEX_OK && s_job.tinfo && !s_job.tinfo->locked) { ready = 1; }
            }
        }
#ifdef SWD_HAS_EFR32_DCI
        else if (s_job.wait_mode == 2u) {
            /* "dci": wait for EFR32 SE DCI to respond with se_status == 0 (re-attaching DP if reset dropped it) */
            uint32_t words[9];
            uint32_t nw = 0;
            uint16_t se_st = 0;
            int rc = efr32_dci_read_se_status(s_job.dap, words, &nw, &se_st);
            if (rc != PEX_OK) {
                uint8_t saved_no_stub = s_job.dap->no_flasher_stub;
                int crc = adiv5_connect_target(s_job.dap, s_job.dap->phy,
                                               s_job.tgt ? s_job.tgt->targetsel : 0u,
                                               s_job.tgt ? s_job.tgt->dormant : 0u,
                                               s_job.tgt ? s_job.tgt->ap_base : 0u);
                s_job.dap->no_flasher_stub = saved_no_stub;
                if (crc == PEX_OK) {
                    if (s_job.tgt && s_job.tgt->probe) {
                        (void)s_job.tgt->probe(s_job.dap, s_job.tinfo);
                    }
                    rc = efr32_dci_read_se_status(s_job.dap, words, &nw, &se_st);
                }
            }
            if (rc == PEX_OK && se_st == 0u) { ready = 1; }
        }
#endif
        if (ready) {
            uint32_t elapsed = pex_ms() - s_job.cur_start_ms;
            pex_jw_obj(&s_job.res_jw, NULL);
            pex_jw_int(&s_job.res_jw, "step", s_job.step_idx);
            pex_jw_str(&s_job.res_jw, "op", "wait_ready");
            pex_jw_int(&s_job.res_jw, "elapsed_ms", (int64_t)elapsed);
            pex_jw_int(&s_job.res_jw, "attempts", (int64_t)s_job.wait_attempts);
            pex_jw_end(&s_job.res_jw);
            emit_step(slot, s_job.step_idx, 1, 1, 1);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        if ((uint32_t)(pex_ms() - s_job.cur_start_ms) >= s_job.cur_timeout_ms) {
            fail_or_continue_step(PEX_EAGAIN, 0u, 0);
            return PEX_TASK_DONE;
        }
        schedule_soon(s_job.cur_interval_ms);
        return PEX_TASK_DONE;
    }

    case ST_ERASE_LOOP: {
        uint32_t ssz = s_job.tinfo->sector_size ? s_job.tinfo->sector_size : 256u;
        if (s_job.tgt->erase_block) {
            uint32_t erased = 0;
            int rc = s_job.tgt->erase_block(s_job.dap, s_job.tinfo,
                                            s_job.cur_addr + s_job.cur_done,
                                            s_job.cur_size - s_job.cur_done, &erased);
            if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
            s_job.cur_done += (erased ? erased : ssz);
        } else {
            for (int r = 0; r < CONFIG_SWD_FLASH_ROWS_PER_TICK && s_job.cur_done < s_job.cur_size; r++) {
                int rc = s_job.tgt->erase_sector(s_job.dap, s_job.tinfo, s_job.cur_addr + s_job.cur_done);
                if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
                s_job.cur_done += ssz;
            }
        }
        if (s_job.cur_done >= s_job.cur_size) {
            if (s_job.cur_finish && s_job.tgt && s_job.tgt->flash_finish) {
                int frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
                if (frc < 0) { fail_or_continue_step(frc, 0u, 0); return PEX_TASK_DONE; }
            }
            emit_step(slot, s_job.step_idx, 1, s_job.cur_done, s_job.cur_size);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
        } else {
            emit_step(slot, s_job.step_idx, 0, s_job.cur_done, s_job.cur_size);
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_WRITE_DATA: {
        uint32_t psz = s_job.tinfo->page_size ? s_job.tinfo->page_size : 64u;
        uint32_t coal_max = (psz >= 1024u) ? (psz > sizeof s_job.coal_buf ? (uint32_t)sizeof s_job.coal_buf : psz) : 0u;
        if (coal_max > 0u && s_job.io_have <= coal_max) {
            int crosses_blk = s_job.coal_len > 0u &&
                              ((s_job.coal_addr & ~(coal_max - 1u)) !=
                               ((s_job.cur_addr + s_job.io_have - 1u) & ~(coal_max - 1u)));
            if (s_job.coal_len > 0u &&
                (s_job.cur_addr != s_job.coal_addr + s_job.coal_len ||
                 s_job.coal_len + s_job.io_have > coal_max || crosses_blk)) {
                int frc = flush_write_coal(0);
                if (frc < 0) { finish_active(frc); return PEX_TASK_DONE; }
            }
            if (s_job.coal_len == 0u) {
                s_job.coal_addr = s_job.cur_addr;
            }
            memcpy(s_job.coal_buf + s_job.coal_len, s_job.io_buf, s_job.io_have);
            s_job.coal_len += s_job.io_have;
            if (s_job.coal_len >= coal_max || s_job.cur_finish) {
                int frc = flush_write_coal(s_job.cur_finish);
                if (frc < 0) { finish_active(frc); return PEX_TASK_DONE; }
            }
        } else {
            int frc = flush_write_coal(0);
            if (frc < 0) { finish_active(frc); return PEX_TASK_DONE; }
            uint32_t off = 0;
            while (off < s_job.io_have) {
                uint32_t plen = s_job.io_have - off;
                if (plen > psz) { plen = psz; }
                int rc = s_job.tgt->write_page(s_job.dap, s_job.tinfo,
                                               s_job.cur_addr + off, s_job.io_buf + off, plen);
                if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
                off += plen;
            }
            if (s_job.cur_finish && s_job.tgt && s_job.tgt->flash_finish) {
                frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
                if (frc < 0) { finish_active(frc); return PEX_TASK_DONE; }
            }
        }
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        if ((uint32_t)(pex_ms() - t0) < 60u) {
            continue;
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_WRITE_READ: {
        if (s_job.cur_done >= s_job.cur_size) {
            if (s_job.wr_use_async && (s_job.wr_busy || s_job.wr_staged)) {
                if (s_job.wr_busy) {
                    int prc = s_job.tgt->write_async_poll(s_job.dap);
                    if (prc < 0 && prc != PEX_EPENDING) {
                        finish_active(prc);
                        return PEX_TASK_DONE;
                    }
                    if (prc == PEX_OK) { s_job.wr_busy = 0u; }
                }
                if (!s_job.wr_busy && s_job.wr_staged) {
                    int krc = s_job.tgt->write_async_kick(s_job.dap);
                    if (krc < 0) {
                        finish_active(krc);
                        return PEX_TASK_DONE;
                    }
                    s_job.wr_staged = 0u;
                    s_job.wr_busy = 1u;
                }
                if (s_job.wr_busy || s_job.wr_staged) {
                    if ((uint32_t)(pex_ms() - t0) < 25u) { continue; }
                    schedule_soon(0);
                    return PEX_TASK_DONE;
                }
            }
            if (s_job.cur_finish && s_job.tgt && s_job.tgt->flash_finish) {
                int frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
                if (frc < 0) { finish_active(frc); return PEX_TASK_DONE; }
            }
            emit_step(slot, s_job.step_idx, 1, s_job.cur_done, s_job.cur_size);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
            if ((uint32_t)(pex_ms() - t0) < 25u) { continue; }
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        uint32_t ssz = s_job.tinfo->sector_size ? s_job.tinfo->sector_size : 256u;
        uint32_t batch = ssz * CONFIG_SWD_FLASH_ROWS_PER_TICK;
        if (batch > sizeof s_job.io_buf) { batch = sizeof s_job.io_buf; }
        uint32_t rem = s_job.cur_size - s_job.cur_done;
        if (batch > rem) { batch = rem; }
        s_job.in_step = 1u;
        swd_fs_pread(s_job.bin_fd, s_job.file_off + s_job.cur_done, s_job.io_buf, batch, on_chunk_read, NULL);
        s_job.in_step = 0u;
        if (!s_job.running) { return PEX_TASK_DONE; }
        if (s_job.state == ST_WRITE_PROG) {
            if ((uint32_t)(pex_ms() - t0) < 25u) { continue; }
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        /* Async FS (e.g. sd:/): wait for on_chunk_read callback to schedule us */
        return PEX_TASK_DONE;
    }

    case ST_WRITE_PROG: {
        uint32_t psz = s_job.tinfo->page_size ? s_job.tinfo->page_size : 64u;
        if (s_job.wr_use_async) {
            if (s_job.wr_busy) {
                int prc = s_job.tgt->write_async_poll(s_job.dap);
                if (prc < 0 && prc != PEX_EPENDING) {
                    finish_active(prc);
                    return PEX_TASK_DONE;
                }
                if (prc == PEX_OK) { s_job.wr_busy = 0u; }
            }
            if (!s_job.wr_busy && s_job.wr_staged) {
                int krc = s_job.tgt->write_async_kick(s_job.dap);
                if (krc < 0) {
                    finish_active(krc);
                    return PEX_TASK_DONE;
                }
                s_job.wr_staged = 0u;
                s_job.wr_busy = 1u;
            }
            if (!s_job.wr_staged && s_job.wr_io_off < s_job.io_have) {
                uint32_t plen = s_job.io_have - s_job.wr_io_off;
                if (plen > psz) { plen = psz; }
                int src_rc = s_job.tgt->write_async_stage(
                    s_job.dap, s_job.tinfo,
                    s_job.cur_addr + s_job.cur_done + s_job.wr_io_off,
                    s_job.io_buf + s_job.wr_io_off, plen);
                if (src_rc == PEX_ENOTSUP) {
                    s_job.wr_use_async = 0u;
                    continue;
                }
                if (src_rc < 0) {
                    finish_active(src_rc);
                    return PEX_TASK_DONE;
                }
                s_job.wr_io_off += plen;
                s_job.wr_staged = 1u;
                if (!s_job.wr_busy) {
                    int krc = s_job.tgt->write_async_kick(s_job.dap);
                    if (krc < 0) {
                        finish_active(krc);
                        return PEX_TASK_DONE;
                    }
                    s_job.wr_staged = 0u;
                    s_job.wr_busy = 1u;
                }
            }
            if (s_job.wr_io_off >= s_job.io_have) {
                s_job.cur_done += s_job.io_have;
                s_job.wr_io_off = 0u;
                if (s_job.cur_done - s_job.wr_last_emit >= 65536u || s_job.cur_done >= s_job.cur_size) {
                    s_job.wr_last_emit = s_job.cur_done;
                    emit_step(slot, s_job.step_idx, 0, s_job.cur_done, s_job.cur_size);
                }
                s_job.state = ST_WRITE_READ;
            }
            if ((uint32_t)(pex_ms() - t0) < 25u) { continue; }
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        uint32_t off = s_job.wr_io_off;
        while (off < s_job.io_have) {
            uint32_t plen = s_job.io_have - off;
            if (plen > psz) { plen = psz; }
            int rc = s_job.tgt->write_page(s_job.dap, s_job.tinfo,
                                           s_job.cur_addr + s_job.cur_done + off,
                                           s_job.io_buf + off, plen);
            if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
            off += plen;
        }
        s_job.cur_done += s_job.io_have;
        s_job.wr_io_off = 0u;
        emit_step(slot, s_job.step_idx, 0, s_job.cur_done, s_job.cur_size);
        s_job.state = ST_WRITE_READ;
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_READ_LOOP: {
        uint32_t n = s_job.cur_size > sizeof s_job.io_buf ? sizeof s_job.io_buf : s_job.cur_size;
        int rc = adiv5_mem_read(s_job.dap, s_job.cur_addr, s_job.io_buf, n);
        if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
        add_hex_result(s_job.step_idx, s_job.io_buf, n);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        if ((uint32_t)(pex_ms() - t0) < 60u) {
            continue;
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_VERIFY_READ: {
        if (s_job.cur_done >= s_job.cur_size) {
            s_job.state = ST_VERIFY_CHECK;
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        uint32_t batch = sizeof s_job.io_buf;
        uint32_t rem = s_job.cur_size - s_job.cur_done;
        if (batch > rem) { batch = rem; }
        swd_fs_pread(s_job.bin_fd, s_job.file_off + s_job.cur_done, s_job.io_buf, batch, on_chunk_read, NULL);
        return PEX_TASK_DONE;
    }

    case ST_VERIFY_CHECK: {
        uint32_t aligned_len = s_job.cur_size & ~3u;
        uint32_t hw_crc = 0;
        if (!s_job.use_readback_crc && s_job.tgt && s_job.tgt->hw_crc32_start &&
            aligned_len == s_job.cur_size && aligned_len > 0) {
            /* Launch on-target CRC32 stub across entire region and poll cooperatively */
            int rc = s_job.tgt->hw_crc32_start(s_job.dap, s_job.cur_addr, s_job.cur_size, 0u);
            if (rc == PEX_ENOTSUP) {
                s_job.use_readback_crc = 1;
                s_job.verify_crc = 0;
                s_job.verify_done = 0;
                schedule_soon(0);
                return PEX_TASK_DONE;
            }
            if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
            s_job.cur_start_ms = pex_ms();
            s_job.state = ST_VERIFY_POLL;
            schedule_soon(5);
            return PEX_TASK_DONE;
        } else if (!s_job.use_readback_crc && s_job.tgt && s_job.tgt->hw_crc32_seed &&
                   aligned_len == s_job.cur_size && aligned_len > 0) {
            uint32_t slice = s_job.cur_size - s_job.verify_done;
            if (slice > 32768u) { slice = 32768u; }
            int rc = s_job.tgt->hw_crc32_seed(s_job.dap, s_job.cur_addr + s_job.verify_done,
                                              slice, s_job.verify_crc, &hw_crc);
            if (rc == PEX_ENOTSUP) {
                s_job.use_readback_crc = 1;
                s_job.verify_crc = 0;
                s_job.verify_done = 0;
                schedule_soon(0);
                return PEX_TASK_DONE;
            }
            if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
            s_job.verify_crc = hw_crc;
            s_job.verify_done += slice;
            if (s_job.verify_done < s_job.cur_size) {
                schedule_soon(0);
                return PEX_TASK_DONE;
            }
            if (s_job.verify_crc != s_job.crc32) { fail_or_continue_step(PEX_ECRC, 0u, 0); return PEX_TASK_DONE; }
        } else if (!s_job.use_readback_crc && s_job.tgt && s_job.tgt->hw_crc32 &&
                   aligned_len == s_job.cur_size && aligned_len > 0) {
            int rc = s_job.tgt->hw_crc32(s_job.dap, s_job.cur_addr, aligned_len, &hw_crc);
            if (rc == PEX_ENOTSUP) {
                s_job.use_readback_crc = 1;
                s_job.verify_crc = 0;
                s_job.verify_done = 0;
                schedule_soon(0);
                return PEX_TASK_DONE;
            }
            if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
            if (hw_crc != s_job.crc32) { fail_or_continue_step(PEX_ECRC, 0u, 0); return PEX_TASK_DONE; }
        } else {
            /* Cooperative chunked readback CRC so large flashes stay well under PEX hang limit */
            if (s_job.verify_done < s_job.cur_size) {
                uint32_t n = s_job.cur_size - s_job.verify_done;
                if (n > sizeof s_job.io_buf) { n = sizeof s_job.io_buf; }
                int rc = adiv5_mem_read(s_job.dap, s_job.cur_addr + s_job.verify_done, s_job.io_buf, n);
                if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
                s_job.verify_crc = swd_crc32_update(s_job.verify_crc, s_job.io_buf, n);
                s_job.verify_done += n;
                if (s_job.verify_done < s_job.cur_size) {
                    schedule_soon(0);
                    return PEX_TASK_DONE;
                }
            }
            if (s_job.verify_crc != s_job.crc32) { fail_or_continue_step(PEX_ECRC, 0u, 0); return PEX_TASK_DONE; }
        }
        emit_step(slot, s_job.step_idx, 1, s_job.cur_size, s_job.cur_size);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        if ((uint32_t)(pex_ms() - t0) < 60u) {
            continue;
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_VERIFY_POLL: {
        uint32_t hw_crc = 0;
        int rc = cm_call_poll(s_job.dap, &hw_crc);
        if (rc == PEX_EPENDING) {
            if ((uint32_t)(pex_ms() - s_job.cur_start_ms) >= 20000u) {
                fail_or_continue_step(PEX_EAGAIN, 0u, 0);
                return PEX_TASK_DONE;
            }
            schedule_soon(5);
            return PEX_TASK_DONE;
        }
        if (rc < 0) { fail_or_continue_step(rc, 0u, 0); return PEX_TASK_DONE; }
        if (hw_crc != s_job.crc32) { fail_or_continue_step(PEX_ECRC, 0u, 0); return PEX_TASK_DONE; }
        emit_step(slot, s_job.step_idx, 1, s_job.cur_size, s_job.cur_size);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

#ifdef CONFIG_SWD_TARGET_LFS
    case ST_LFS_MOUNT_STEP: {
        int rc = swd_lfs_job_mount_step();
        if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
        if (rc > 0) {
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        emit_step(slot, s_job.step_idx, 1, 1, 1);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        if ((uint32_t)(pex_ms() - t0) < 60u) {
            continue;
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_LFS_WRITE_READ: {
        if (s_job.cur_done >= s_job.cur_size) {
            emit_step(slot, s_job.step_idx, 1, s_job.cur_done, s_job.cur_size);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        uint32_t batch = (s_job.tinfo && s_job.tinfo->page_size >= 1024u) ? sizeof s_job.io_buf : 256u;
        uint32_t rem = s_job.cur_size - s_job.cur_done;
        if (batch > rem) { batch = rem; }
        swd_fs_pread(s_job.bin_fd, s_job.file_off + s_job.cur_done, s_job.io_buf, batch, on_chunk_read, NULL);
        return PEX_TASK_DONE;
    }

    case ST_LFS_WRITE_PROG: {
        int fin = (s_job.cur_done + s_job.io_have) >= s_job.cur_size;
        int rc = swd_lfs_job_write_chunk(s_job.cur_file, s_job.cur_done,
                                         s_job.io_buf, s_job.io_have, fin, NULL);
        if (rc == PEX_EPENDING) {
            s_job.cur_done += s_job.io_have;
            s_job.cur_start_ms = pex_ms();
            s_job.lfs_poll_next = fin ? ST_FETCH_STEP : ST_LFS_WRITE_READ;
            s_job.lfs_poll_fin = (uint8_t)fin;
            s_job.state = ST_LFS_POLL;
            schedule_soon(5);
            return PEX_TASK_DONE;
        }
        if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
        s_job.cur_done += s_job.io_have;
        emit_step(slot, s_job.step_idx, fin ? 1 : 0, s_job.cur_done, s_job.cur_size);
        if (fin) {
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
        } else {
            s_job.state = ST_LFS_WRITE_READ;
        }
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_LFS_POLL: {
        int rc = swd_lfs_job_poll();
        if (rc == PEX_EPENDING) {
            if ((uint32_t)(pex_ms() - s_job.cur_start_ms) >= 15000u) {
                finish_active(PEX_EAGAIN);
                return PEX_TASK_DONE;
            }
            schedule_soon(5);
            return PEX_TASK_DONE;
        }
        if (rc < 0) { finish_active(rc); return PEX_TASK_DONE; }
        if (s_job.lfs_poll_next == ST_FETCH_STEP) {
            emit_step(slot, s_job.step_idx, 1, s_job.cur_done, s_job.cur_size);
            s_job.step_idx++;
        } else {
            emit_step(slot, s_job.step_idx, 0, s_job.cur_done, s_job.cur_size);
        }
        s_job.state = s_job.lfs_poll_next;
        schedule_soon(0);
        return PEX_TASK_DONE;
    }
#endif
#ifdef SWD_HAS_EFR32_DCI
    case ST_DCI_READ:
        swd_fs_pread(s_job.bin_fd, s_job.file_off, s_job.io_buf, s_job.cur_size, on_chunk_read, NULL);
        return PEX_TASK_DONE;

    case ST_DCI_EXEC: {
        uint16_t se_st = 0;
        int rc = PEX_EINVAL;
        if (s_job.dci_op == 1u) {
            uint32_t words[9];
            uint32_t n = 0;
            rc = efr32_dci_read_se_status(s_job.dap, words, &n, &se_st);
            if (rc == PEX_OK) {
                pex_jw_obj(&s_job.res_jw, NULL);
                pex_jw_int(&s_job.res_jw, "step", s_job.step_idx);
                if (n >= 6u) {
                    char fw[24];
                    uint32_t v = words[5];
                    pex_snprintf(fw, sizeof fw, "%u.%u.%u",
                                 (unsigned)((v >> 16) & 0xFFu),
                                 (unsigned)((v >> 8) & 0xFFu),
                                 (unsigned)(v & 0xFFu));
                    pex_jw_str(&s_job.res_jw, "se_fw", fw);
                }
                if (n >= 9u) {
                    int otp_init = (words[8] != 0xFFFFFFFFu);
                    pex_jw_bool(&s_job.res_jw, "otp_init", otp_init);
                    pex_jw_bool(&s_job.res_jw, "secure_boot", otp_init && ((words[8] & 1u) != 0u));
                }
                pex_jw_end(&s_job.res_jw);
            }
        } else if (s_job.dci_op == 2u && s_job.io_have == 64u) {
            rc = efr32_dci_write_pubkey(s_job.dap, s_job.dci_slot, s_job.io_buf, s_job.dci_verify, &se_st);
        } else if (s_job.dci_op == 3u && s_job.io_have == 16u) {
            rc = efr32_dci_write_aes128(s_job.dap, s_job.io_buf, &se_st);
            memset(s_job.io_buf, 0, 16u);
        } else if (s_job.dci_op == 4u && s_job.io_have == 24u) {
            uint32_t cfg[6];
            for (uint32_t i = 0; i < 6u; i++) {
                cfg[i] = (uint32_t)s_job.io_buf[i * 4u] | ((uint32_t)s_job.io_buf[i * 4u + 1u] << 8) |
                         ((uint32_t)s_job.io_buf[i * 4u + 2u] << 16) | ((uint32_t)s_job.io_buf[i * 4u + 3u] << 24);
            }
            rc = efr32_dci_write_otp_config(s_job.dap, cfg, s_job.dci_verify, &se_st);
        } else if (s_job.dci_op == 5u) {
            rc = efr32_dci_lock_debug(s_job.dap, &se_st);
        } else if (s_job.dci_op == 6u) {
            rc = efr32_dci_disable_device_erase(s_job.dap, &se_st);
        } else if (s_job.dci_op == 7u) {
            rc = efr32_dci_erase_device(s_job.dap, &se_st);
            if (slot->kind != JOB_INLINE) {
                /* Autonomous tar/psram/sd job: ERASE_DEVICE resets the chip and drops
                 * the SWD DP (and SE FW 1.2.6 needs an nRESET pulse to exit se_status=5).
                 * Re-attach + unlock asynchronously before proceeding to halt/erase/write. */
                s_job.cur_start_ms = pex_ms();
                s_job.dci_reconn_phase = 0u;
                s_job.dci_did_nreset = 0u;
                s_job.state = ST_DCI_ERASE_RECONNECT;
                schedule_soon(100);
                return PEX_TASK_DONE;
            }
        } else if (s_job.dci_op == 8u) {
            rc = efr32_dci_enable_secure_debug(s_job.dap, &se_st);
        }
        if (rc < 0) { fail_or_continue_step(rc, se_st, 1); return PEX_TASK_DONE; }
        emit_step(slot, s_job.step_idx, 1, 1, 1);
        s_job.step_idx++;
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
        return PEX_TASK_DONE;
    }

    case ST_DCI_ERASE_RECONNECT: {
        uint8_t saved_no_stub = s_job.dap->no_flasher_stub;
        int rc = adiv5_connect_target(s_job.dap, s_job.dap->phy,
                                      s_job.tgt ? s_job.tgt->targetsel : 0u,
                                      s_job.tgt ? s_job.tgt->dormant : 0u,
                                      s_job.tgt ? s_job.tgt->ap_base : 0u);
        s_job.dap->no_flasher_stub = saved_no_stub;
        if (rc == PEX_OK && s_job.tgt && s_job.tgt->probe) {
            rc = s_job.tgt->probe(s_job.dap, s_job.tinfo);
        }
        if (rc == PEX_OK && s_job.tinfo && !s_job.tinfo->locked) {
            emit_step(slot, s_job.step_idx, 1, 1, 1);
            s_job.step_idx++;
            s_job.state = ST_FETCH_STEP;
            schedule_soon(0);
            return PEX_TASK_DONE;
        }
        if (rc == PEX_OK && s_job.tinfo && s_job.tinfo->locked) {
            if (s_job.dci_reconn_phase == 0u && !s_job.dci_did_nreset &&
                s_job.dap->phy && s_job.dap->phy->set_nreset) {
                if (s_job.dap->phy->set_nreset(1) == PEX_OK) {
                    uint32_t t0 = pex_ms();
                    while ((uint32_t)(pex_ms() - t0) < 5u) { }
                    (void)s_job.dap->phy->set_nreset(0);
                    s_job.dci_did_nreset = 1u;
                    s_job.dci_reconn_phase = 1u;
                    schedule_soon(40);
                    return PEX_TASK_DONE;
                }
            } else if (s_job.dci_reconn_phase == 1u) {
                uint32_t words[9];
                uint32_t nw = 0;
                uint16_t se_st = 0;
                if (efr32_dci_read_se_status(s_job.dap, words, &nw, &se_st) == PEX_OK && nw >= 8u) {
                    s_job.dci_reconn_phase = 2u;
                    if ((words[7] & (1u << 5)) == 0u) {
                        (void)efr32_dci_erase_device(s_job.dap, &se_st);
                        schedule_soon(120);
                        return PEX_TASK_DONE;
                    }
                }
            }
        }
        if ((uint32_t)(pex_ms() - s_job.cur_start_ms) >= 8000u) {
            fail_or_continue_step(PEX_EIO, 0, 0);
            return PEX_TASK_DONE;
        }
        schedule_soon(25);
        return PEX_TASK_DONE;
    }
#endif

    default:
        finish_active(PEX_ESTATE);
        return PEX_TASK_DONE;
    }
    }
    if (s_job.running && s_job.task_id == 0) {
        schedule_soon(0);
    }
    return PEX_TASK_DONE;
}

static void kick_next(void) {
    if (s_job.running || s_job.count <= 0) { return; }
    job_slot_t *slot = &s_job.q[s_job.head];
    s_job.running = 1;
    s_job.step_idx = 0;
    s_job.bin_phase = 0;
    s_job.bin_fd = -1;
    swd_tar_init(&s_job.tar);
    pex_jw_init(&s_job.res_jw, s_job.res_buf, sizeof s_job.res_buf);
    pex_jw_arr(&s_job.res_jw, NULL);

    if (!s_job.dap || !s_job.dap->connected) {
        finish_active(PEX_ESTATE);
        return;
    }
    if (slot->kind == JOB_INLINE) {
        s_job.state = ST_FETCH_STEP;
        schedule_soon(0);
        return;
    }
    s_job.state = ST_OPEN_FILE;
    int rc = pex_fs_open(slot->path, PEX_FS_READ, on_file_open, NULL);
    if (rc != PEX_EPENDING) {
        on_file_open(NULL, rc);
    }
}

/* ---- public API ----------------------------------------------------------- */
void swd_job_init(adiv5_ctx_t *dap, const swd_target_ops_t *target, swd_target_info_t *tinfo) {
    memset(&s_job, 0, sizeof s_job);
    s_job.dap = dap;
    s_job.tgt = target;
    s_job.tinfo = tinfo;
    s_job.bin_fd = -1;
    swd_tar_init(&s_job.tar);
}

void swd_job_deinit(void) {
    swd_job_abort(NULL);
}

static int ends_with(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

int swd_job_submit(const char *params_json, char *reply, size_t cap) {
    if (!params_json) { return PEX_EINVAL; }
    if (!s_job.dap || !s_job.dap->connected) {
        pex_snprintf(reply, cap, "target not connected");
        return PEX_ESTATE;
    }
    if (s_job.count >= CONFIG_SWD_MAX_INFLIGHT) {
        pex_snprintf(reply, cap, "in-flight queue full (%d/%d)", s_job.count, CONFIG_SWD_MAX_INFLIGHT);
        return PEX_EBUSY;
    }

    size_t rlen = 0;
    const char *rraw = pex_json_find(params_json, "ref", &rlen);
    if (!rraw || rlen == 0 || rlen >= sizeof s_job.q[0].ref_raw) {
        pex_snprintf(reply, cap, "need scalar \"ref\"");
        return PEX_EINVAL;
    }
    char ref_tok[40];
    memcpy(ref_tok, rraw, rlen);
    ref_tok[rlen] = 0;

    /* Reject duplicate active ref */
    for (int i = 0; i < s_job.count; i++) {
        int idx = (s_job.head + i) % CONFIG_SWD_MAX_INFLIGHT;
        if (strcmp(s_job.q[idx].ref_raw, ref_tok) == 0) {
            pex_snprintf(reply, cap, "duplicate active ref");
            return PEX_EEXIST;
        }
    }

    int tail = (s_job.head + s_job.count) % CONFIG_SWD_MAX_INFLIGHT;
    job_slot_t *slot = &s_job.q[tail];
    memset(slot, 0, sizeof *slot);
    memcpy(slot->ref_raw, ref_tok, rlen + 1);

    char path[96];
    size_t slen = 0;
    const char *steps = pex_json_find(params_json, "steps", &slen);
    if (steps && slen > 0 && steps[0] == '[') {
        int nsteps = pex_json_len(params_json, "steps");
        if (nsteps < 0 || nsteps > CONFIG_SWD_MAX_INLINE_STEPS) {
            pex_snprintf(reply, cap, "inline steps exceed limit (%d)", CONFIG_SWD_MAX_INLINE_STEPS);
            return PEX_EINVAL;
        }
        slot->inline_json = pex_malloc(slen + 1);
        if (!slot->inline_json) { return PEX_ENOMEM; }
        memcpy(slot->inline_json, steps, slen);
        slot->inline_json[slen] = 0;
        slot->inline_len = (uint32_t)slen;
        slot->kind = JOB_INLINE;
    } else if (pex_json_str(params_json, "path", path, sizeof path)) {
        pex_snprintf(slot->path, sizeof slot->path, "%s", path);
        if (ends_with(path, ".tar")) {
#ifdef CONFIG_SWD_JOB_TAR
            slot->kind = JOB_TAR;
#else
            pex_snprintf(reply, cap, "tar support disabled in Kconfig");
            return PEX_ENOTSUP;
#endif
        } else {
            slot->kind = JOB_BIN;
            slot->bin_addr = (s_job.tinfo && s_job.tinfo->flash_base) ? s_job.tinfo->flash_base : 0u;
            parse_u32(params_json, "addr", &slot->bin_addr);
            int ver = 1, rst = 1;
            pex_json_bool(params_json, "verify", &ver);
            pex_json_bool(params_json, "reset", &rst);
            slot->bin_verify = (uint8_t)(ver != 0);
            slot->bin_reset = (uint8_t)(rst != 0);
        }
    } else {
        pex_snprintf(reply, cap, "need \"steps\" or \"path\"");
        return PEX_EINVAL;
    }

    slot->used = 1;
    slot->caller = pex_avail(pex_bus_caller) ? pex_bus_caller() : 0u;
    slot->rid    = pex_avail(pex_bus_caller_id) ? pex_bus_caller_id() : 0;
    s_job.count++;

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "accepted", 1);
    pex_jw_raw(&w, "ref", slot->ref_raw);
    pex_jw_int(&w, "inflight", s_job.count);
    pex_jw_int(&w, "max_inflight", CONFIG_SWD_MAX_INFLIGHT);
    pex_jw_end(&w);
    int outlen = pex_jw_finish(&w);

    kick_next();
    return outlen;
}

int swd_job_abort(const char *ref_raw) {
    if (!ref_raw) {
        if (s_job.task_id > 0) {
            pex_sched_cancel(s_job.task_id);
            s_job.task_id = 0;
        }
        close_active_files();
        for (int i = 0; i < CONFIG_SWD_MAX_INFLIGHT; i++) {
            free_slot(&s_job.q[i]);
        }
        s_job.head = 0;
        s_job.count = 0;
        s_job.running = 0;
        s_job.coal_len = 0;
        s_job.state = ST_IDLE;
        return PEX_OK;
    }
    for (int i = 0; i < s_job.count; i++) {
        int idx = (s_job.head + i) % CONFIG_SWD_MAX_INFLIGHT;
        if (strcmp(s_job.q[idx].ref_raw, ref_raw) == 0) {
            if (i == 0 && s_job.running) {
                if (s_job.task_id > 0) {
                    pex_sched_cancel(s_job.task_id);
                    s_job.task_id = 0;
                }
                finish_active(PEX_EINVAL);
                return PEX_OK;
            }
            free_slot(&s_job.q[idx]);
            for (int j = i; j + 1 < s_job.count; j++) {
                int a = (s_job.head + j) % CONFIG_SWD_MAX_INFLIGHT;
                int b = (s_job.head + j + 1) % CONFIG_SWD_MAX_INFLIGHT;
                s_job.q[a] = s_job.q[b];
                memset(&s_job.q[b], 0, sizeof s_job.q[b]);
            }
            s_job.count--;
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

int swd_job_inflight(void) { return s_job.count; }
int swd_job_max_inflight(void) { return CONFIG_SWD_MAX_INFLIGHT; }

int swd_job_status_json(char *dst, size_t cap) {
    pex_jw_t w;
    pex_jw_init(&w, dst, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "inflight", s_job.count);
    pex_jw_int(&w, "max_inflight", CONFIG_SWD_MAX_INFLIGHT);
    pex_jw_bool(&w, "running", s_job.running);
    if (s_job.running) {
        pex_jw_raw(&w, "ref", s_job.q[s_job.head].ref_raw);
        pex_jw_int(&w, "step", s_job.step_idx);
        pex_jw_str(&w, "op", s_job.step_op);
    }
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

/* ---- Quadruple-buffered raw binary HTTP stream (POST /api/pex/stream/swd.write) ----
 * Overlaps:
 *   1. Wi-Fi TCP RX -> 4 x 4 KiB = 16 KiB RAM ring buffer on BTGW (lwIP backpressure)
 *   2. PIO SWD upload -> inactive target SRAM ping-pong buffer (write_async_stage)
 *   3. Target Cortex-M33 flash programming <- active target SRAM buffer (write_async_kick/poll)
 */
#define SWD_STREAM_MAX_SLOTS 4u

typedef struct {
    uint8_t  registered;
    uint8_t  active;
    uint8_t  use_async;
    uint8_t  finish;
    uint8_t  staged;
    uint8_t  busy;
    uint8_t  n_slots;
    uint32_t slot_sz;
    uint8_t *extra_ring;                       /* heap-allocated extra slots (slots 2..n_slots-1) */
    uint8_t *slot_ptr[SWD_STREAM_MAX_SLOTS];   /* 0=io_buf, 1=coal_buf, 2..3=extra_ring */
    uint32_t slot_addr[SWD_STREAM_MAX_SLOTS];
    uint32_t slot_len[SWD_STREAM_MAX_SLOTS];
    uint32_t rd_idx;
    uint32_t wr_idx;
    uint32_t ready_cnt;
    uint32_t fill_len;
    uint32_t cur_addr;
    uint32_t total_rx;
    uint32_t total_prog;
    uint32_t start_ms;
} swd_stream_t;

static swd_stream_t s_stream;

static int parse_query_u32(const char *query, const char *key, uint32_t *out) {
    if (!query || !key || !out) { return 0; }
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1;
            uint32_t val = 0u;
            int base = 10;
            if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
                base = 16;
                v += 2;
            }
            int any = 0;
            while (*v && *v != '&') {
                int d = -1;
                if (*v >= '0' && *v <= '9') { d = *v - '0'; }
                else if (base == 16 && *v >= 'a' && *v <= 'f') { d = *v - 'a' + 10; }
                else if (base == 16 && *v >= 'A' && *v <= 'F') { d = *v - 'A' + 10; }
                else { return 0; }
                val = val * (uint32_t)base + (uint32_t)d;
                any = 1;
                v++;
            }
            if (!any) { return 0; }
            *out = val;
            return 1;
        }
        while (*p && *p != '&') { p++; }
        if (*p == '&') { p++; }
    }
    return 0;
}

static void swd_stream_cleanup(void) {
    if (s_stream.extra_ring) {
        pex_free(s_stream.extra_ring);
        s_stream.extra_ring = NULL;
    }
    uint8_t reg = s_stream.registered;
    memset(&s_stream, 0, sizeof s_stream);
    s_stream.registered = reg;
}

static int swd_stream_begin(void *arg, const char *query, uint32_t content_len) {
    (void)arg;
    (void)content_len;
    if (!s_job.dap || !s_job.dap->connected || !s_job.tgt || !s_job.tgt->write_page) {
        return PEX_ESTATE;
    }
    if (s_job.running || s_stream.active) {
        return PEX_EBUSY;
    }
    uint32_t addr = (s_job.tinfo) ? s_job.tinfo->flash_base : 0u;
    (void)parse_query_u32(query, "addr", &addr);
    if ((addr & 3u) != 0u) { return PEX_EINVAL; }

    uint32_t fin = 1u;
    (void)parse_query_u32(query, "finish", &fin);

    uint32_t slot_sz = 4096u;
    if (s_job.tinfo && s_job.tinfo->page_size >= 1024u && s_job.tinfo->page_size <= 4096u) {
        slot_sz = s_job.tinfo->page_size;
    }

    /* Reuse idle s_job.io_buf & s_job.coal_buf as slots 0..1 (zero extra RAM for
     * double buffering), and dynamically allocate 2 more slots (8 KiB) for full
     * 4 x 4 KiB quadruple buffering! */
    s_job.coal_len = 0u;
    uint8_t *extra = NULL;
    uint8_t n_slots = 2u;
    for (uint8_t extra_n = SWD_STREAM_MAX_SLOTS - 2u; extra_n >= 1u; extra_n--) {
        extra = (uint8_t *)pex_malloc((size_t)extra_n * slot_sz);
        if (extra) {
            n_slots = (uint8_t)(2u + extra_n);
            break;
        }
    }

    if (s_job.tgt->flash_prep) {
        int rc = s_job.tgt->flash_prep(s_job.dap, s_job.tinfo);
        if (rc < 0) {
            if (extra) { pex_free(extra); }
            return rc;
        }
    }

    uint8_t reg = s_stream.registered;
    memset(&s_stream, 0, sizeof s_stream);
    s_stream.registered = reg;
    s_stream.active = 1u;
    s_stream.finish = (uint8_t)(fin != 0u);
    s_stream.n_slots = n_slots;
    s_stream.slot_sz = slot_sz;
    s_stream.extra_ring = extra;
    s_stream.slot_ptr[0] = s_job.io_buf;
    s_stream.slot_ptr[1] = s_job.coal_buf;
    for (uint8_t i = 2u; i < n_slots; i++) {
        s_stream.slot_ptr[i] = extra + (size_t)(i - 2u) * slot_sz;
    }
    s_stream.cur_addr = addr;
    s_stream.start_ms = pex_ms();
    s_stream.use_async = (s_job.tgt->write_async_stage &&
                          s_job.tgt->write_async_poll &&
                          s_job.tgt->write_async_kick &&
                          SWD_FLASHER_STUB_ENABLED(s_job.dap)) ? 1u : 0u;
    return PEX_OK;
}

static int swd_stream_data(void *arg, const uint8_t *buf, uint32_t len) {
    (void)arg;
    if (!s_stream.active) { return PEX_ESTATE; }
    uint32_t accepted = 0u;
    while (accepted < len) {
        if (s_stream.ready_cnt >= s_stream.n_slots) {
            break; /* all slots full -> TCP backpressure */
        }
        uint32_t room = s_stream.slot_sz - s_stream.fill_len;
        uint32_t rem = len - accepted;
        uint32_t take = rem < room ? rem : room;
        memcpy(s_stream.slot_ptr[s_stream.wr_idx] + s_stream.fill_len,
               buf + accepted, take);
        s_stream.fill_len += take;
        accepted += take;
        s_stream.total_rx += take;
        if (s_stream.fill_len >= s_stream.slot_sz) {
            s_stream.slot_addr[s_stream.wr_idx] = s_stream.cur_addr;
            s_stream.slot_len[s_stream.wr_idx] = s_stream.slot_sz;
            s_stream.cur_addr += s_stream.slot_sz;
            s_stream.wr_idx = (s_stream.wr_idx + 1u) % s_stream.n_slots;
            s_stream.fill_len = 0u;
            s_stream.ready_cnt++;
        }
    }
    return (int)accepted;
}

static int swd_stream_poll(void *arg, int eof, char *reply, size_t cap) {
    (void)arg;
    if (!s_stream.active) { return PEX_ESTATE; }

    if (eof && s_stream.fill_len > 0u && s_stream.ready_cnt < s_stream.n_slots) {
        s_stream.slot_addr[s_stream.wr_idx] = s_stream.cur_addr;
        s_stream.slot_len[s_stream.wr_idx] = s_stream.fill_len;
        s_stream.cur_addr += s_stream.fill_len;
        s_stream.wr_idx = (s_stream.wr_idx + 1u) % s_stream.n_slots;
        s_stream.fill_len = 0u;
        s_stream.ready_cnt++;
    }

    if (s_stream.use_async) {
        /* 1. Poll any in-flight flash write on the active target SRAM buffer */
        if (s_stream.busy) {
            int prc = s_job.tgt->write_async_poll(s_job.dap);
            if (prc < 0 && prc != PEX_EPENDING) {
                pex_snprintf(reply, cap, "async poll failed (%d)", prc);
                swd_stream_cleanup();
                return prc;
            }
            if (prc == PEX_OK) {
                s_stream.busy = 0u;
            }
        }

        /* 2. If target is now idle and we already staged the next buffer, kick it immediately */
        if (!s_stream.busy && s_stream.staged) {
            int krc = s_job.tgt->write_async_kick(s_job.dap);
            if (krc < 0) {
                pex_snprintf(reply, cap, "async kick failed (%d)", krc);
                swd_stream_cleanup();
                return krc;
            }
            s_stream.staged = 0u;
            s_stream.busy = 1u;
        }

        /* 3. Overlap: upload next ready quad-buffer slot into inactive target SRAM buffer
         *    even while target CPU is busy programming the other SRAM buffer! */
        if (!s_stream.staged && s_stream.ready_cnt > 0u) {
            uint32_t idx = s_stream.rd_idx;
            uint32_t addr = s_stream.slot_addr[idx];
            uint32_t slen = s_stream.slot_len[idx];
            const uint8_t *src = s_stream.slot_ptr[idx];
            int src_rc = s_job.tgt->write_async_stage(s_job.dap, s_job.tinfo, addr, src, slen);
            if (src_rc == PEX_ENOTSUP) {
                s_stream.use_async = 0u;
            } else if (src_rc < 0) {
                pex_snprintf(reply, cap, "async stage failed (%d)", src_rc);
                swd_stream_cleanup();
                return src_rc;
            } else {
                s_stream.rd_idx = (idx + 1u) % s_stream.n_slots;
                s_stream.ready_cnt--;
                s_stream.total_prog += slen;
                s_stream.staged = 1u;
                if (!s_stream.busy) {
                    int krc = s_job.tgt->write_async_kick(s_job.dap);
                    if (krc < 0) {
                        pex_snprintf(reply, cap, "async kick failed (%d)", krc);
                        swd_stream_cleanup();
                        return krc;
                    }
                    s_stream.staged = 0u;
                    s_stream.busy = 1u;
                }
            }
        }

        if (eof && s_stream.fill_len == 0u && s_stream.ready_cnt == 0u &&
            !s_stream.staged && !s_stream.busy) {
            int frc = PEX_OK;
            if (s_stream.finish && s_job.tgt->flash_finish) {
                frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
            }
            uint32_t bytes = s_stream.total_prog;
            uint32_t elapsed = pex_ms() - s_stream.start_ms;
            uint8_t nslots = s_stream.n_slots;
            swd_stream_cleanup();
            if (frc < 0) {
                pex_snprintf(reply, cap, "flash_finish failed (%d)", frc);
                return frc;
            }
            pex_snprintf(reply, cap,
                         "{\"ok\":true,\"bytes\":%u,\"ms\":%u,\"slots\":%u,\"async\":true}",
                         (unsigned)bytes, (unsigned)elapsed, (unsigned)nslots);
            return (int)strlen(reply);
        }
        return PEX_EPENDING;
    }

    /* Synchronous fallback (no flasher stub or non-async target): 1 quad-buffer slot per tick */
    if (s_stream.ready_cnt > 0u) {
        uint32_t idx = s_stream.rd_idx;
        uint32_t addr = s_stream.slot_addr[idx];
        uint32_t slen = s_stream.slot_len[idx];
        const uint8_t *src = s_stream.slot_ptr[idx];
        uint32_t psz = (s_job.tinfo && s_job.tinfo->page_size) ? s_job.tinfo->page_size : 256u;
        uint32_t off = 0u;
        while (off < slen) {
            uint32_t plen = slen - off;
            if (plen > psz) { plen = psz; }
            int rc = s_job.tgt->write_page(s_job.dap, s_job.tinfo, addr + off, src + off, plen);
            if (rc < 0) {
                pex_snprintf(reply, cap, "write_page failed (%d)", rc);
                swd_stream_cleanup();
                return rc;
            }
            off += plen;
        }
        s_stream.rd_idx = (idx + 1u) % s_stream.n_slots;
        s_stream.ready_cnt--;
        s_stream.total_prog += slen;
    }

    if (eof && s_stream.fill_len == 0u && s_stream.ready_cnt == 0u) {
        int frc = PEX_OK;
        if (s_stream.finish && s_job.tgt->flash_finish) {
            frc = s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
        }
        uint32_t bytes = s_stream.total_prog;
        uint32_t elapsed = pex_ms() - s_stream.start_ms;
        uint8_t nslots = s_stream.n_slots;
        swd_stream_cleanup();
        if (frc < 0) {
            pex_snprintf(reply, cap, "flash_finish failed (%d)", frc);
            return frc;
        }
        pex_snprintf(reply, cap,
                     "{\"ok\":true,\"bytes\":%u,\"ms\":%u,\"slots\":%u,\"async\":false}",
                     (unsigned)bytes, (unsigned)elapsed, (unsigned)nslots);
        return (int)strlen(reply);
    }
    return PEX_EPENDING;
}

static void swd_stream_abort(void *arg) {
    (void)arg;
    if (s_stream.active && s_job.tgt && s_job.tgt->flash_finish && s_job.dap && s_job.dap->connected) {
        (void)s_job.tgt->flash_finish(s_job.dap, s_job.tinfo);
    }
    swd_stream_cleanup();
}

int swd_stream_register(void) {
    if (!pex_avail(pex_bus_stream_reg)) {
        return PEX_ENOTSUP;
    }
    static PEX_PTR_TABLE pex_stream_ops_t ops = {
        .begin = swd_stream_begin,
        .data  = swd_stream_data,
        .poll  = swd_stream_poll,
        .abort = swd_stream_abort,
    };
    int rc = pex_bus_stream_reg("swd.write", &ops, NULL);
    if (rc == PEX_OK) {
        s_stream.registered = 1u;
    }
    return rc;
}

void swd_stream_unregister(void) {
    swd_stream_abort(NULL);
    if (s_stream.registered && pex_avail(pex_bus_stream_unreg)) {
        pex_bus_stream_unreg("swd.write");
    }
    s_stream.registered = 0u;
}

int swd_stream_available(void) {
    return s_stream.registered ? 1 : 0;
}
