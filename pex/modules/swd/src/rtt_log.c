/*
 * Headless backend SEGGER RTT logger for pex/modules/swd.
 *
 * Streams RTT up-channel bytes into a non-blocking ring buffer and flushes
 * cooperatively via PEX Group 10 (pex_fs_*), supporting both synchronous
 * volumes (lfs:/ on RP2 & ESP32, sd:/ on ESP32) and asynchronous PEX_EPENDING
 * volumes (sd:/ on RP2350/RP2040).
 *
 * Volume selection ("auto"):
 *   - Prefers sd:/rtt_logs (default 64 MB quota) whenever an SD card is mounted.
 *   - Falls back cleanly to lfs:/rtt_logs (default 256 KB quota) on boards
 *     without an attached microSD card.
 */
#include "pex.h"
#include "rtt_log.h"

#ifdef CONFIG_SWD_RTT

PEX_WEAK_IMPORT(pex_fs_media);
PEX_WEAK_IMPORT(pex_fs_mkdir);
PEX_WEAK_IMPORT(pex_fs_open);
PEX_WEAK_IMPORT(pex_fs_write);
PEX_WEAK_IMPORT(pex_fs_close);
PEX_WEAK_IMPORT(pex_fs_remove);
PEX_WEAK_IMPORT(pex_sys_time);

#define RTT_LOG_RING_CAP        2048u
#define RTT_LOG_CHUNK_MAX       512u
#define RTT_LOG_FLUSH_MS        500u
#define RTT_LOG_SD_QUOTA_KB     (64u * 1024u) /* 64 MB default on SD */
#define RTT_LOG_LFS_QUOTA_KB    256u          /* 256 KB default on LittleFS */

enum {
    LOG_IO_IDLE = 0,
    LOG_IO_MKDIR,
    LOG_IO_OPEN,
    LOG_IO_WRITE,
};

static struct {
    int      rec_state;       /* RTT_LOG_STOPPED / RECORDING / PAUSED */
    int      io_state;        /* LOG_IO_* */
    int      fd;
    int      pending_close;
    int      full;
    int      task_id;
    uint32_t seq;
    uint32_t ch_mask;
    uint32_t quota_bytes;
    uint32_t bytes_written;
    uint32_t drops;
    uint32_t write_errors;
    uint32_t last_flush_ms;
    uint32_t inflight_len;
    char     vol[8];          /* "sd" or "lfs" */
    char     dir[64];         /* e.g. "sd:/rtt_logs" */
    char     file[48];        /* e.g. "rtt_1797863200_1.log" */
    char     path[116];       /* e.g. "sd:/rtt_logs/rtt_1797863200_1.log" */
    char     last_error[64];
    uint8_t  ring[RTT_LOG_RING_CAP];
    uint32_t r_wr;
    uint32_t r_rd;
    uint8_t  chunk[RTT_LOG_CHUNK_MAX];
} s_log;

static uint32_t ring_used(void) {
    return (s_log.r_wr >= s_log.r_rd)
               ? (s_log.r_wr - s_log.r_rd)
               : (RTT_LOG_RING_CAP - s_log.r_rd + s_log.r_wr);
}

static uint32_t ring_free(void) {
    return (RTT_LOG_RING_CAP - 1u) - ring_used();
}

static void set_err(const char *msg) {
    pex_snprintf(s_log.last_error, sizeof s_log.last_error, "%s", msg ? msg : "");
}

static void stop_flush_task(void) {
    if (s_log.task_id > 0) {
        (void)pex_sched_cancel(s_log.task_id);
        s_log.task_id = 0;
    }
}

static void close_now(void) {
    if (s_log.fd >= 0 && pex_avail(pex_fs_close)) {
        (void)pex_fs_close(s_log.fd);
    }
    s_log.fd = -1;
    s_log.io_state = LOG_IO_IDLE;
    s_log.pending_close = 0;
    s_log.rec_state = RTT_LOG_STOPPED;
    stop_flush_task();
}

static void emit_log_state(void) {
    char ev[320];
    if (swd_rtt_log_status_json(ev, sizeof ev) > 0) {
        (void)pex_bus_emit("swd.rtt.log", ev);
    }
}

static void handle_io_done(int rc);

static void fs_cb(void *arg, int rc) {
    (void)arg;
    handle_io_done(rc);
}

static void remove_cb(void *arg, int rc) {
    (void)arg;
    (void)rc;
}

static void kick_open(void) {
    if (!pex_avail(pex_fs_open)) {
        set_err("pex_fs_open unavailable");
        close_now();
        return;
    }
    s_log.io_state = LOG_IO_OPEN;
    int rc = pex_fs_open(s_log.path, PEX_FS_WRITE, fs_cb, NULL);
    if (rc != PEX_EPENDING) {
        handle_io_done(rc);
    }
}

static void kick_write(void) {
    if (s_log.io_state != LOG_IO_IDLE || s_log.fd < 0) { return; }
    uint32_t avail = ring_used();
    if (avail == 0u) {
        if (s_log.pending_close) {
            close_now();
            emit_log_state();
        }
        return;
    }

    uint32_t want = avail > RTT_LOG_CHUNK_MAX ? RTT_LOG_CHUNK_MAX : avail;
    if (s_log.quota_bytes > 0u) {
        if (s_log.bytes_written >= s_log.quota_bytes) {
            s_log.full = 1;
            s_log.r_rd = s_log.r_wr;
            s_log.pending_close = 1;
            set_err("log quota reached");
            close_now();
            emit_log_state();
            return;
        }
        uint32_t rem = s_log.quota_bytes - s_log.bytes_written;
        if (want > rem) {
            want = rem;
            s_log.full = 1;
            s_log.pending_close = 1;
        }
    }

    for (uint32_t i = 0; i < want; i++) {
        s_log.chunk[i] = s_log.ring[s_log.r_rd];
        s_log.r_rd = (s_log.r_rd + 1u) % RTT_LOG_RING_CAP;
    }
    s_log.inflight_len = want;
    s_log.last_flush_ms = pex_ms();
    s_log.io_state = LOG_IO_WRITE;

    int rc = pex_fs_write(s_log.fd, s_log.chunk, want, fs_cb, NULL);
    if (rc != PEX_EPENDING) {
        handle_io_done(rc);
    }
}

static void handle_io_done(int rc) {
    int st = s_log.io_state;
    s_log.io_state = LOG_IO_IDLE;

    if (st == LOG_IO_MKDIR) {
        /* PEX_OK or PEX_EEXIST are both fine */
        if (rc < 0 && rc != PEX_EEXIST) {
            s_log.write_errors++;
            set_err("mkdir failed");
            close_now();
            emit_log_state();
            return;
        }
        if (s_log.pending_close) {
            close_now();
            emit_log_state();
            return;
        }
        kick_open();
        return;
    }

    if (st == LOG_IO_OPEN) {
        if (rc < 0) {
            s_log.write_errors++;
            set_err("open log file failed");
            close_now();
            emit_log_state();
            return;
        }
        s_log.fd = rc;
        s_log.last_flush_ms = pex_ms();
        emit_log_state();
        if (ring_used() > 0u || s_log.pending_close) {
            kick_write();
        }
        return;
    }

    if (st == LOG_IO_WRITE) {
        if (rc < 0) {
            s_log.write_errors++;
            set_err("write failed");
            close_now();
            emit_log_state();
            return;
        }
        s_log.bytes_written += (rc > 0) ? (uint32_t)rc : s_log.inflight_len;
        s_log.inflight_len = 0u;
        if (s_log.pending_close) {
            if (ring_used() > 0u && !s_log.full) {
                kick_write();
            } else {
                if (s_log.full) { set_err("log quota reached"); }
                close_now();
                emit_log_state();
            }
        } else if (ring_used() >= RTT_LOG_CHUNK_MAX) {
            kick_write();
        }
    }
}

static int flush_task(void *arg) {
    (void)arg;
    if (s_log.rec_state == RTT_LOG_STOPPED && s_log.io_state == LOG_IO_IDLE && s_log.fd < 0) {
        s_log.task_id = 0;
        return PEX_TASK_DONE;
    }
    swd_rtt_log_pump();
    return PEX_TASK_AGAIN;
}

static int sanitize_seg(const char *in, char *out, size_t cap) {
    if (!in || !in[0] || cap < 2u) { return 0; }
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 1u < cap; p++) {
        unsigned char c = *p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) { return 0; }
        out[o++] = (char)c;
    }
    if (o == 0u || (o == 1u && out[0] == '.') || (o == 2u && out[0] == '.' && out[1] == '.')) {
        return 0;
    }
    out[o] = '\0';
    return 1;
}

void swd_rtt_log_init(void) {
    memset(&s_log, 0, sizeof s_log);
    s_log.fd = -1;
}

void swd_rtt_log_deinit(void) {
    swd_rtt_log_stop();
    if (s_log.fd >= 0) {
        close_now();
    }
}

int swd_rtt_log_start(const char *vol_req, const char *dir_req, const char *name_req,
                      uint32_t ch_mask, uint32_t quota_kb, char *err_out, size_t err_cap) {
    if (!pex_avail(pex_fs_open) || !pex_avail(pex_fs_write)) {
        if (err_out) { pex_snprintf(err_out, err_cap, "filesystem API unavailable"); }
        return PEX_ENOTSUP;
    }
    if (s_log.rec_state != RTT_LOG_STOPPED || s_log.io_state != LOG_IO_IDLE || s_log.fd >= 0) {
        if (err_out) { pex_snprintf(err_out, err_cap, "logger already active"); }
        return PEX_EBUSY;
    }

    pex_fs_media_t m;
    memset(&m, 0, sizeof m);
    if (pex_avail(pex_fs_media)) {
        (void)pex_fs_media(&m);
    }
    int sd_ok = (strcmp(m.sd_state, "ok") == 0);
    int use_sd = 0;

    if (vol_req && strcmp(vol_req, "sd") == 0) {
        if (!sd_ok) {
            if (err_out) { pex_snprintf(err_out, err_cap, "SD card not mounted (state=%s)", m.sd_state[0] ? m.sd_state : "none"); }
            return PEX_ENOENT;
        }
        use_sd = 1;
    } else if (vol_req && strcmp(vol_req, "lfs") == 0) {
        use_sd = 0;
    } else {
        use_sd = sd_ok ? 1 : 0;
    }

    char sub[32] = "rtt_logs";
    if (dir_req && dir_req[0]) {
        if (!sanitize_seg(dir_req, sub, sizeof sub)) {
            if (err_out) { pex_snprintf(err_out, err_cap, "invalid dir name"); }
            return PEX_EINVAL;
        }
    }

    s_log.seq++;
    char fname[48];
    if (name_req && name_req[0]) {
        if (!sanitize_seg(name_req, fname, sizeof fname)) {
            if (err_out) { pex_snprintf(err_out, err_cap, "invalid file name"); }
            return PEX_EINVAL;
        }
    } else {
        int64_t now_unix = pex_avail(pex_sys_time) ? pex_sys_time() : 0;
        if (now_unix > 1700000000LL) {
            pex_snprintf(fname, sizeof fname, "rtt_%lu_%u.log",
                         (unsigned long)now_unix, (unsigned)s_log.seq);
        } else {
            pex_snprintf(fname, sizeof fname, "rtt_b%lu_%u.log",
                         (unsigned long)(pex_ms() / 1000u), (unsigned)s_log.seq);
        }
    }

    pex_snprintf(s_log.vol, sizeof s_log.vol, "%s", use_sd ? "sd" : "lfs");
    pex_snprintf(s_log.dir, sizeof s_log.dir, "%s:/%s", s_log.vol, sub);
    pex_snprintf(s_log.file, sizeof s_log.file, "%s", fname);
    pex_snprintf(s_log.path, sizeof s_log.path, "%s/%s", s_log.dir, s_log.file);

    s_log.ch_mask = ch_mask ? ch_mask : 0xFFu;
    uint32_t qkb = quota_kb ? quota_kb : (use_sd ? RTT_LOG_SD_QUOTA_KB : RTT_LOG_LFS_QUOTA_KB);
    s_log.quota_bytes = (qkb > (0xFFFFFFFFu / 1024u)) ? 0xFFFFFFFFu : (qkb * 1024u);
    s_log.bytes_written = 0u;
    s_log.drops = 0u;
    s_log.write_errors = 0u;
    s_log.full = 0;
    s_log.pending_close = 0;
    s_log.r_wr = s_log.r_rd = 0u;
    s_log.last_error[0] = '\0';
    s_log.rec_state = RTT_LOG_RECORDING;
    s_log.last_flush_ms = pex_ms();

    if (s_log.task_id <= 0) {
        int tid = pex_sched_every(250u, flush_task, NULL);
        if (tid > 0) { s_log.task_id = tid; }
    }

    if (pex_avail(pex_fs_mkdir)) {
        s_log.io_state = LOG_IO_MKDIR;
        int rc = pex_fs_mkdir(s_log.dir, fs_cb, NULL);
        if (rc != PEX_EPENDING) {
            handle_io_done(rc);
        }
    } else {
        kick_open();
    }

    if (s_log.rec_state == RTT_LOG_STOPPED) {
        if (err_out) { pex_snprintf(err_out, err_cap, "%s", s_log.last_error[0] ? s_log.last_error : "start failed"); }
        return PEX_EIO;
    }
    return PEX_OK;
}

int swd_rtt_log_pause(void) {
    if (s_log.rec_state != RTT_LOG_RECORDING) { return PEX_ESTATE; }
    s_log.rec_state = RTT_LOG_PAUSED;
    swd_rtt_log_pump();
    emit_log_state();
    return PEX_OK;
}

int swd_rtt_log_resume(void) {
    if (s_log.rec_state != RTT_LOG_PAUSED) { return PEX_ESTATE; }
    s_log.rec_state = RTT_LOG_RECORDING;
    emit_log_state();
    return PEX_OK;
}

void swd_rtt_log_stop(void) {
    if (s_log.rec_state == RTT_LOG_STOPPED && s_log.io_state == LOG_IO_IDLE && s_log.fd < 0) {
        return;
    }
    s_log.pending_close = 1;
    s_log.rec_state = RTT_LOG_STOPPED;
    if (s_log.io_state == LOG_IO_IDLE) {
        if (s_log.fd >= 0 && ring_used() > 0u) {
            kick_write();
        } else {
            close_now();
            emit_log_state();
        }
    }
}

int swd_rtt_log_delete(const char *path, char *err_out, size_t err_cap) {
    if (!path || !path[0]) {
        if (err_out) { pex_snprintf(err_out, err_cap, "missing path"); }
        return PEX_EINVAL;
    }
    if (!pex_avail(pex_fs_remove)) {
        if (err_out) { pex_snprintf(err_out, err_cap, "remove unavailable"); }
        return PEX_ENOTSUP;
    }
    if ((s_log.rec_state != RTT_LOG_STOPPED || s_log.io_state != LOG_IO_IDLE || s_log.fd >= 0) &&
        strcmp(path, s_log.path) == 0) {
        if (err_out) { pex_snprintf(err_out, err_cap, "cannot delete active log file"); }
        return PEX_EBUSY;
    }
    if (strncmp(path, "sd:/rtt_logs/", 13) != 0 && strncmp(path, "lfs:/rtt_logs/", 14) != 0) {
        if (err_out) { pex_snprintf(err_out, err_cap, "path must be under sd:/rtt_logs/ or lfs:/rtt_logs/"); }
        return PEX_EINVAL;
    }
    int rc = pex_fs_remove(path, remove_cb, NULL);
    if (rc < 0 && rc != PEX_EPENDING) {
        if (err_out) { pex_snprintf(err_out, err_cap, "remove failed (rc=%d)", rc); }
        return rc;
    }
    return PEX_OK;
}

void swd_rtt_log_feed(uint32_t ch, const uint8_t *data, uint32_t len) {
    if (s_log.rec_state != RTT_LOG_RECORDING || !data || len == 0u || s_log.full) { return; }
    if (ch < 32u && !(s_log.ch_mask & (1u << ch))) { return; }

    uint32_t avail = ring_free();
    uint32_t take = len > avail ? avail : len;
    if (take < len) {
        s_log.drops += (len - take);
    }
    for (uint32_t i = 0; i < take; i++) {
        s_log.ring[s_log.r_wr] = data[i];
        s_log.r_wr = (s_log.r_wr + 1u) % RTT_LOG_RING_CAP;
    }
    if (s_log.io_state == LOG_IO_IDLE && s_log.fd >= 0 && ring_used() >= RTT_LOG_CHUNK_MAX) {
        kick_write();
    }
}

void swd_rtt_log_pump(void) {
    if (s_log.io_state != LOG_IO_IDLE || s_log.fd < 0) { return; }
    uint32_t u = ring_used();
    if (s_log.pending_close) {
        kick_write();
        return;
    }
    if (u >= RTT_LOG_CHUNK_MAX ||
        (u > 0u && (uint32_t)(pex_ms() - s_log.last_flush_ms) >= RTT_LOG_FLUSH_MS)) {
        kick_write();
    }
}

static const char *rec_state_str(int st) {
    if (st == RTT_LOG_RECORDING) { return "recording"; }
    if (st == RTT_LOG_PAUSED)    { return "paused"; }
    return "stopped";
}

void swd_rtt_log_write_fields(pex_jw_t *w) {
    pex_fs_media_t m;
    memset(&m, 0, sizeof m);
    if (pex_avail(pex_fs_media)) {
        (void)pex_fs_media(&m);
    }
    int sd_ok = (strcmp(m.sd_state, "ok") == 0);
    pex_jw_str(w, "state", rec_state_str(s_log.rec_state));
    pex_jw_str(w, "vol", s_log.vol[0] ? s_log.vol : (sd_ok ? "sd" : "lfs"));
    pex_jw_str(w, "dir", s_log.dir[0] ? s_log.dir : (sd_ok ? "sd:/rtt_logs" : "lfs:/rtt_logs"));
    pex_jw_str(w, "file", s_log.file);
    pex_jw_str(w, "path", s_log.path);
    pex_jw_bool(w, "sd_ok", sd_ok);
    pex_jw_str(w, "sd_state", m.sd_state[0] ? m.sd_state : "none");
    pex_jw_int(w, "sd_free", (int64_t)m.sd_free);
    pex_jw_int(w, "lfs_free", (int64_t)m.lfs_free);
    pex_jw_int(w, "bytes", (int64_t)s_log.bytes_written);
    pex_jw_int(w, "buffered", (int64_t)ring_used());
    pex_jw_int(w, "quota", (int64_t)s_log.quota_bytes);
    pex_jw_int(w, "drops", (int64_t)s_log.drops);
    pex_jw_int(w, "write_errors", (int64_t)s_log.write_errors);
    pex_jw_bool(w, "full", s_log.full);
    pex_jw_int(w, "ch_mask", (int64_t)s_log.ch_mask);
    pex_jw_str(w, "error", s_log.last_error);
}

int swd_rtt_log_status_json(char *dst, size_t cap) {
    pex_jw_t w;
    pex_jw_init(&w, dst, cap);
    pex_jw_obj(&w, NULL);
    swd_rtt_log_write_fields(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

#endif /* CONFIG_SWD_RTT */
