/*
 * Standalone host C unit tests for meter_log.c (.mlog/.mpd binary logging,
 * 4 KiB buffering, sync + async PEX_EPENDING FS state machine, O(1) seek +
 * binary-search time-range decimated queries, cursor pagination, <= 1200 B
 * frame sizing, RAM ring wraparound, and quota rotation).
 *
 * Build & run:
 *   cc -Wall -Wextra -Werror -Ipex/modules/drivers/usb_meter \
 *      pex/modules/drivers/usb_meter/meter_log.c \
 *      pex/modules/drivers/usb_meter/host_test_log.c -o /tmp/test_log && /tmp/test_log
 */
#include "meter_log.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- Test host POSIX FS backend (supports both sync and simulated async) - */
#define MAX_HOST_FDS 16

static FILE *s_fds[MAX_HOST_FDS];
static uint32_t s_now_ms = 1000u;
static int64_t  s_unix_s = 1750000000LL;
static int      s_async_mode = 0;
static size_t   s_max_write_chunk = 4096u; /* test partial writes when < 4096 */
static uint64_t s_sd_free = 1024ull * 1024ull * 1024ull;
static uint64_t s_sd_total = 4096ull * 1024ull * 1024ull;

typedef struct {
    int           active;
    meter_fs_cb_t cb;
    void         *arg;
    int           rc;
} deferred_cb_t;

static deferred_cb_t s_deferred[64];
static int s_def_head = 0, s_def_tail = 0;

static void defer_push(meter_fs_cb_t cb, void *arg, int rc) {
    int next = (s_def_tail + 1) % 64;
    assert(next != s_def_head);
    s_deferred[s_def_tail].active = 1;
    s_deferred[s_def_tail].cb = cb;
    s_deferred[s_def_tail].arg = arg;
    s_deferred[s_def_tail].rc = rc;
    s_def_tail = next;
}

static void pump_deferred(void) {
    int guard = 0;
    while (s_def_head != s_def_tail && guard++ < 512) {
        deferred_cb_t d = s_deferred[s_def_head];
        s_def_head = (s_def_head + 1) % 64;
        if (d.active && d.cb) { d.cb(d.arg, d.rc); }
    }
}

static int host_media(meter_fs_media_t *out) {
    out->sd_ok = 1;
    out->sd_free = s_sd_free;
    out->sd_total = s_sd_total;
    return 0;
}

static int host_open(const char *path, int mode, meter_fs_cb_t cb, void *arg) {
    int fd = -1;
    for (int i = 0; i < MAX_HOST_FDS; i++) {
        if (!s_fds[i]) { fd = i; break; }
    }
    if (fd < 0) { return -2; }
    const char *fm = (mode == METER_LOG_FS_READ) ? "rb"
                   : (mode == METER_LOG_FS_WRITE) ? "wb"
                   : "ab";
    FILE *f = fopen(path, fm);
    int rc = f ? fd : -11;
    if (f) { s_fds[fd] = f; }
    if (s_async_mode && cb) {
        defer_push(cb, arg, rc);
        return METER_LOG_EPENDING;
    }
    return rc;
}

static int host_read(int fd, void *buf, size_t n, meter_fs_cb_t cb, void *arg) {
    if (fd < 0 || fd >= MAX_HOST_FDS || !s_fds[fd]) { return -1; }
    size_t r = fread(buf, 1, n, s_fds[fd]);
    if (s_async_mode && cb) {
        defer_push(cb, arg, (int)r);
        return METER_LOG_EPENDING;
    }
    return (int)r;
}

static int host_write(int fd, const void *buf, size_t n, meter_fs_cb_t cb, void *arg) {
    if (fd < 0 || fd >= MAX_HOST_FDS || !s_fds[fd]) { return -1; }
    if (n > s_max_write_chunk) { n = s_max_write_chunk; }
    size_t w = fwrite(buf, 1, n, s_fds[fd]);
    fflush(s_fds[fd]);
    if (s_async_mode && cb) {
        defer_push(cb, arg, (int)w);
        return METER_LOG_EPENDING;
    }
    return (int)w;
}

static int host_seek(int fd, uint32_t pos, meter_fs_cb_t cb, void *arg) {
    if (fd < 0 || fd >= MAX_HOST_FDS || !s_fds[fd]) { return -1; }
    int rc = (fseek(s_fds[fd], (long)pos, SEEK_SET) == 0) ? (int)pos : -12;
    if (s_async_mode && cb) {
        defer_push(cb, arg, rc);
        return METER_LOG_EPENDING;
    }
    return rc;
}

static int32_t host_size(int fd) {
    if (fd < 0 || fd >= MAX_HOST_FDS || !s_fds[fd]) { return -1; }
    long cur = ftell(s_fds[fd]);
    fseek(s_fds[fd], 0, SEEK_END);
    long end = ftell(s_fds[fd]);
    fseek(s_fds[fd], cur, SEEK_SET);
    return (int32_t)end;
}

static int host_close(int fd) {
    if (fd < 0 || fd >= MAX_HOST_FDS || !s_fds[fd]) { return -1; }
    fclose(s_fds[fd]);
    s_fds[fd] = NULL;
    return 0;
}

static int host_mkdir(const char *path, meter_fs_cb_t cb, void *arg) {
    int rc = (mkdir(path, 0755) == 0) ? 0 : (errno == EEXIST ? -17 : -12);
    if (s_async_mode && cb) {
        defer_push(cb, arg, rc);
        return METER_LOG_EPENDING;
    }
    return rc;
}

static int host_remove(const char *path, meter_fs_cb_t cb, void *arg) {
    int rc = (unlink(path) == 0) ? 0 : -11;
    if (s_async_mode && cb) {
        defer_push(cb, arg, rc);
        return METER_LOG_EPENDING;
    }
    return rc;
}

static int host_rename(const char *from, const char *to, meter_fs_cb_t cb, void *arg) {
    int rc = (rename(from, to) == 0) ? 0 : -11;
    if (s_async_mode && cb) {
        defer_push(cb, arg, rc);
        return METER_LOG_EPENDING;
    }
    return rc;
}

static int host_list(const char *dir, meter_fs_list_cb_t each, void *arg) {
    DIR *d = opendir(dir);
    if (!d) { return -11; }
    struct dirent *de;
    int cnt = 0;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) { continue; }
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) { continue; }
        meter_fs_entry_t e;
        memset(&e, 0, sizeof(e));
        snprintf(e.name, sizeof(e.name), "%.64s", de->d_name);
        e.is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
        e.size = (uint32_t)st.st_size;
        each(arg, &e);
        cnt++;
    }
    closedir(d);
    each(arg, NULL);
    return cnt;
}

static uint32_t host_now_ms(void) { return s_now_ms; }
static int64_t  host_unix_s(void) { return s_unix_s; }

static meter_log_fs_t make_host_fs(void) {
    meter_log_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.media  = host_media;
    fs.open   = host_open;
    fs.read   = host_read;
    fs.write  = host_write;
    fs.seek   = host_seek;
    fs.size   = host_size;
    fs.close  = host_close;
    fs.mkdir  = host_mkdir;
    fs.remove = host_remove;
    fs.rename = host_rename;
    fs.list   = host_list;
    fs.alloc  = malloc;
    fs.free   = free;
    fs.now_ms = host_now_ms;
    fs.unix_s = host_unix_s;
    return fs;
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static meter_desc_t make_km001_desc(const char *serial) {
    meter_desc_t d;
    memset(&d, 0, sizeof(d));
    d.usb_handle = 1;
    d.vid = 0x0483u;
    d.pid = 0x5750u;
    snprintf(d.driver_name, sizeof(d.driver_name), "km001");
    snprintf(d.model, sizeof(d.model), "KM001C");
    snprintf(d.serial, sizeof(d.serial), "%s", serial);
    d.caps = METER_CAP_DPDM | METER_CAP_TEMP | METER_CAP_PD;
    d.n_channels = 5u;
    snprintf(d.channels[0].id, sizeof(d.channels[0].id), "vbus");
    snprintf(d.channels[1].id, sizeof(d.channels[1].id), "ibus");
    snprintf(d.channels[2].id, sizeof(d.channels[2].id), "dp");
    snprintf(d.channels[3].id, sizeof(d.channels[3].id), "dm");
    snprintf(d.channels[4].id, sizeof(d.channels[4].id), "temp");
    return d;
}

/* ---- Tests --------------------------------------------------------------- */
static void test_base64_vectors(void) {
    char out[32];
    assert(meter_log_b64_encode((const uint8_t *)"", 0, out, sizeof(out)) == 0);
    assert(strcmp(out, "") == 0);
    assert(meter_log_b64_encode((const uint8_t *)"f", 1, out, sizeof(out)) == 4);
    assert(strcmp(out, "Zg==") == 0);
    assert(meter_log_b64_encode((const uint8_t *)"fo", 2, out, sizeof(out)) == 4);
    assert(strcmp(out, "Zm8=") == 0);
    assert(meter_log_b64_encode((const uint8_t *)"foo", 3, out, sizeof(out)) == 4);
    assert(strcmp(out, "Zm9v") == 0);
    assert(meter_log_b64_encode((const uint8_t *)"foobar", 6, out, sizeof(out)) == 8);
    assert(strcmp(out, "Zm9vYmFy") == 0);
    printf("PASS test_base64_vectors\n");
}

static void test_mlog_write_seek_decimate_and_paginate(const char *root_dir, int async_mode) {
    s_async_mode = async_mode;
    s_max_write_chunk = async_mode ? 1024u : 4096u; /* exercise partial writes in async mode */
    meter_log_fs_t fs = make_host_fs();
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    cfg.flush_ms = 500u;
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("81645");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    char mlog_path[128], mpd_path[128];
    snprintf(mlog_path, sizeof(mlog_path), "%s", st->mlog_path);
    snprintf(mpd_path, sizeof(mpd_path), "%s", st->mpd_path);

    /* Push 500 samples (500 * 32 B = 16000 B -> spans 4+ 4KiB chunks!) */
    for (uint32_t i = 0; i < 500u; i++) {
        meter_sample_t smp;
        memset(&smp, 0, sizeof(smp));
        smp.ts_us = 1000000ull + (uint64_t)i * 10000ull; /* 100 Hz */
        smp.seq = i;
        smp.values[0] = 5000000 + (int32_t)i * 1000; /* 5.000V..5.499V */
        smp.values[1] = 1000000 + (int32_t)i * 100;  /* 1.000A..1.0499A */
        smp.values[2] = 600;
        smp.values[3] = 600;
        smp.values[4] = 315;
        assert(meter_log_push_samples(&lg, 1u, &smp, 1u) == 1);
        if ((i % 40u) == 0u) {
            s_now_ms += 100u;
            meter_log_poll(&lg);
            pump_deferred();
        }
    }

    /* Push 20 PD events (poll periodically just like real cooperative tick) */
    for (uint32_t i = 0; i < 20u; i++) {
        meter_pd_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.ts_us = 1000000ull + (uint64_t)i * 200000ull;
        ev.meter_ms = i * 200u;
        ev.kind = METER_PD_EV_MSG;
        ev.sop = 0u;
        ev.cc_pin = 1u;
        ev.data_len = 6u;
        ev.data[0] = (uint8_t)i;
        ev.data[1] = 0xAAu;
        assert(meter_log_push_pd(&lg, 1u, &ev) == 0);
        if ((i % 4u) == 3u) {
            meter_log_poll(&lg);
            pump_deferred();
        }
    }

    /* Verify RAM ring wrapped cleanly (holds last 256 of 500 samples) */
    meter_log_query_res_t ram_q;
    assert(meter_log_query_ram(st, 0, 0, 256, 0, &ram_q) == 0);
    assert(ram_q.total_records == METER_LOG_RAM_CAP);
    assert(ram_q.t_start_us == 1000000ull + (uint64_t)(500u - METER_LOG_RAM_CAP) * 10000ull);
    assert(ram_q.t_end_us == 1000000ull + 499ull * 10000ull);

    /* Flush & close stream (drains async queue completely) */
    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 64; k++) {
        meter_log_poll(&lg);
        pump_deferred();
    }

    /* Switch to sync reads for query verification */
    s_async_mode = 0;

    /* 1. Verify .mlog header & full decimated query (500 -> 20 buckets of 25;
     *    20 * 32 B = 640 B raw fits in one <= 1200 B page) */
    mlog_file_hdr_t hdr;
    meter_log_query_res_t qres;
    assert(meter_log_query_file_sync(&fs, mlog_path, 0, 0, 20, 0, &qres, &hdr) == 0);
    assert(hdr.magic == MLOG_MAGIC);
    assert(hdr.n_channels == 5u);
    assert(hdr.rec_size == 32u);
    assert(strcmp(hdr.desc.serial, "81645") == 0);
    assert(strcmp(hdr.desc.channels[0].id, "vbus") == 0);
    assert(qres.total_records == 500u);
    assert(qres.stride_records == 25u);
    assert(qres.n_points == 20u);
    assert(qres.done == 1u);
    /* First bucket averages samples 0..24 -> vbus avg = 5000000 + 12000 = 5012000 */
    int32_t v0 = (int32_t)rd_u32_le(qres.raw + 12u);
    assert(v0 == 5012000);
    /* Verify base64 + JSON envelope stays strictly <= 1200 B */
    char b64[1024];
    size_t b64_len = meter_log_b64_encode(qres.raw, qres.raw_len, b64, sizeof(b64));
    assert(b64_len > 0u && b64_len + 220u <= 1200u);

    /* 2. Verify O(1) seek binary-search time-range query [2.0s .. 3.0s] */
    uint64_t ts_lo = 1000000ull + 100ull * 10000ull; /* idx 100 */
    uint64_t ts_hi = 1000000ull + 199ull * 10000ull; /* idx 199 -> 100 samples */
    assert(meter_log_query_file_sync(&fs, mlog_path, ts_lo, ts_hi, 100, 0, &qres, NULL) == 0);
    assert(qres.total_records == 100u);
    assert(qres.t_start_us == ts_lo);
    assert(qres.t_end_us == ts_hi);
    assert(qres.stride_records == 1u);

    /* 3. Walk all pages of those 100 records via cursor pagination */
    uint32_t cursor = 0u, got_pts = 0u;
    int pages = 0;
    do {
        assert(meter_log_query_file_sync(&fs, mlog_path, ts_lo, ts_hi, 100, cursor, &qres, NULL) == 0);
        size_t bl = meter_log_b64_encode(qres.raw, qres.raw_len, b64, sizeof(b64));
        assert(bl + 220u <= 1200u);
        for (uint16_t p = 0; p < qres.n_points; p++) {
            int32_t vbus = (int32_t)rd_u32_le(qres.raw + (size_t)p * 32u + 12u);
            int32_t expect = 5000000 + (int32_t)(100u + got_pts) * 1000;
            assert(vbus == expect);
            got_pts++;
        }
        cursor = qres.cursor_next;
        pages++;
        assert(pages < 20);
    } while (!qres.done);
    assert(got_pts == 100u);
    assert(pages >= 5); /* 100 * 32 B = 3200 B -> >= 5 pages under 680 B raw cap */

    /* 4. Verify .mpd write & paged O(1) seek query */
    meter_pd_query_res_t pdq;
    uint32_t pcur = 0u, pd_got = 0u;
    do {
        assert(meter_log_pd_query_file_sync(&fs, mpd_path, 0, 0, 6, pcur, &pdq) == 0);
        assert(pdq.total_events == 20u);
        for (uint8_t i = 0; i < pdq.n_events; i++) {
            assert(pdq.events[i].data[0] == (uint8_t)pd_got);
            assert(pdq.events[i].data[1] == 0xAAu);
            pd_got++;
        }
        pcur = pdq.cursor_next;
    } while (!pdq.done);
    assert(pd_got == 20u);

    /* 5. Verify time-filtered .mpd query */
    assert(meter_log_pd_query_file_sync(&fs, mpd_path, 1400000ull, 2000000ull, 16, 0, &pdq) == 0);
    assert(pdq.total_events == 4u); /* indices 2, 3, 4, 5 */
    assert(pdq.events[0].data[0] == 2u);
    assert(pdq.events[3].data[0] == 5u);

    meter_log_deinit(&lg);
    printf("PASS test_mlog_write_seek_decimate_and_paginate (async=%d, pages=%d)\n",
           async_mode, pages);
}

static void test_quota_rotation(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 4096u;
    meter_log_fs_t fs = make_host_fs();
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    cfg.quota_mb = 1u; /* 1 MiB */
    meter_log_set_cfg(&lg, &cfg);

    /* Create two synthetic sessions and exceed quota */
    meter_desc_t desc = make_km001_desc("99001");
    s_unix_s = 1750000100LL;
    meter_log_stream_t *s1 = meter_log_stream_open(&lg, 10u, &desc);
    assert(s1 != NULL);
    char path1[128];
    snprintf(path1, sizeof(path1), "%s", s1->mlog_path);
    meter_sample_t smp = { .ts_us = 1000000ull, .seq = 0, .values = {5000000, 100000, 0, 0, 250} };
    meter_log_push_samples(&lg, 10u, &smp, 1u);
    meter_log_stream_close(&lg, 10u);
    meter_log_poll(&lg);

    s_unix_s = 1750000200LL;
    meter_log_stream_t *s2 = meter_log_stream_open(&lg, 11u, &desc);
    assert(s2 != NULL);
    meter_log_push_samples(&lg, 11u, &smp, 1u);
    meter_log_flush_all(&lg);

    /* Simulate total_sd_bytes > 1 MiB -> must rotate s1 (inactive oldest) and keep s2 (active) */
    lg.total_sd_bytes = 2ull * 1024ull * 1024ull;
    meter_log_enforce_quota(&lg);
    assert(lg.quota_drops == 1u);
    /* path1 must have been removed from disk */
    struct stat st;
    assert(stat(path1, &st) != 0);
    /* s2 is still active */
    assert(meter_log_stream_find(&lg, 11u) != NULL);

    meter_log_stream_close(&lg, 11u);
    meter_log_poll(&lg);
    meter_log_deinit(&lg);
    printf("PASS test_quota_rotation\n");
}

static void test_min_free_pct_and_async_del_queue(const char *root_dir) {
    s_async_mode = 1;
    s_max_write_chunk = 4096u;
    s_sd_total = 1000ull * 1024ull * 1024ull; /* 1000 MiB */
    s_sd_free  = 500ull * 1024ull * 1024ull;  /* 50% free initially */

    meter_log_fs_t fs = make_host_fs();
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    assert(lg.cfg.min_free_pct == 10u);
    assert(lg.cfg.pd_enabled == 1u);

    /* Clamp min_free_pct > 50 -> 50 */
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    cfg.quota_mb = 512u; /* huge quota so only min_free_pct triggers pruning */
    cfg.min_free_pct = 99u;
    meter_log_set_cfg(&lg, &cfg);
    assert(lg.cfg.min_free_pct == 50u);

    cfg.min_free_pct = 10u;
    meter_log_set_cfg(&lg, &cfg);
    assert(lg.cfg.min_free_pct == 10u);

    /* Create 3 inactive sessions on disk */
    meter_desc_t desc = make_km001_desc("77001");
    char paths[3][128];
    meter_sample_t smp = { .ts_us = 1000000ull, .seq = 0, .values = {5000000, 100000, 0, 0, 250} };
    for (int i = 0; i < 3; i++) {
        s_unix_s = 1750001000LL + i * 100;
        meter_log_stream_t *s = meter_log_stream_open(&lg, (uint32_t)(20 + i), &desc);
        assert(s != NULL);
        snprintf(paths[i], sizeof(paths[i]), "%s", s->mlog_path);
        meter_log_push_samples(&lg, (uint32_t)(20 + i), &smp, 1u);
        meter_log_stream_close(&lg, (uint32_t)(20 + i));
        for (int k = 0; k < 32; k++) { meter_log_poll(&lg); pump_deferred(); }
    }
    /* All 3 files exist on disk */
    struct stat st;
    for (int i = 0; i < 3; i++) { assert(stat(paths[i], &st) == 0); }

    /* Drop free space to 5% (< 10% min_free_pct) -> must enqueue async pruning of old sessions */
    s_sd_free = 50ull * 1024ull * 1024ull; /* 5% */
    lg.sd_free_bytes = s_sd_free;
    meter_log_enforce_quota(&lg);
    assert(lg.quota_drops == 3u);
    /* Drain async deletion queue cooperatively */
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); pump_deferred(); }
    for (int i = 0; i < 3; i++) { assert(stat(paths[i], &st) != 0); }
    assert(lg.del_q_cnt == 0u);
    assert(lg.del_pending == 0u);
    assert(lg.sd_full == 0u); /* 5% > 0.5% floor */

    /* Drop free space below 0.5% with nothing left to prune -> sd_full engages */
    s_sd_free = 2ull * 1024ull * 1024ull; /* 0.2% */
    lg.sd_free_bytes = s_sd_free;
    meter_log_enforce_quota(&lg);
    assert(lg.sd_full == 1u);

    /* Free space recovers to 11% (within 2% hysteresis band of 10%) -> stays full */
    s_sd_free = 110ull * 1024ull * 1024ull; /* 11% */
    lg.sd_free_bytes = s_sd_free;
    meter_log_enforce_quota(&lg);
    assert(lg.sd_full == 1u);

    /* Free space recovers to 13% (> 10% + 2% hysteresis) -> sd_full clears */
    s_sd_free = 130ull * 1024ull * 1024ull; /* 13% */
    lg.sd_free_bytes = s_sd_free;
    meter_log_enforce_quota(&lg);
    assert(lg.sd_full == 0u);

    /* Restore media defaults for any later tests */
    s_sd_free = 1024ull * 1024ull * 1024ull;
    s_sd_total = 4096ull * 1024ull * 1024ull;
    s_async_mode = 0;
    meter_log_deinit(&lg);
    printf("PASS test_min_free_pct_and_async_del_queue\n");
}

typedef struct {
    meter_live_batch_t batch;
    uint32_t           frames;
    uint32_t           total_pts;
    uint8_t            last_fmt;
    uint16_t           frame_pts[32];
    meter_sample_t     decoded[256];
} v2_capture_t;

static uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static void capture_flush_cb(void *ctx) {
    v2_capture_t *cap = (v2_capture_t *)ctx;
    meter_live_batch_t *b = &cap->batch;
    if (b->pts == 0u) { return; }
    assert(cap->frames < 32u);
    cap->frame_pts[cap->frames++] = b->pts;
    cap->last_fmt = b->fmt;

    /* Verify base64 + JSON envelope stays strictly under 1400 B live frame cap */
    char b64[1100];
    size_t bl = meter_log_b64_encode(b->raw, b->len, b64, sizeof(b64));
    assert(bl > 0u);
    assert(bl + 260u <= 1400u);

    uint16_t stride = meter_live_batch_stride(b->fmt, b->n_ch);
    assert(b->len == (uint16_t)(b->pts * stride));

    uint64_t ts = b->t0_us;
    for (uint16_t i = 0; i < b->pts; i++) {
        assert(cap->total_pts < 256u);
        meter_sample_t *out = &cap->decoded[cap->total_pts++];
        memset(out, 0, sizeof(*out));
        const uint8_t *p = b->raw + (size_t)i * stride;
        if (b->fmt == 2u) {
            uint16_t dt = rd_u16_le(p);
            if (i == 0u) { assert(dt == 0u); }
            ts += (uint64_t)dt;
            out->ts_us = ts;
            out->seq = b->seq0 + i;
            p += 2;
        } else {
            out->ts_us = rd_u64_le(p);
            out->seq = rd_u32_le(p + 8);
            p += 12;
        }
        for (uint8_t c = 0; c < b->n_ch; c++) {
            out->values[c] = (int32_t)rd_u32_le(p + (size_t)c * 4u);
        }
    }
    meter_live_batch_reset(b);
}

static void test_live_batch_v2_zero_drop(void) {
    v2_capture_t cap;
    memset(&cap, 0, sizeof(cap));

    /* 1. Push 100 consecutive 1000 SPS 6-channel samples (26 B/pt -> 29 pts/frame) */
    for (uint32_t i = 0; i < 100u; i++) {
        int32_t vals[6] = {
            5000000 + (int32_t)i * 100,
            1000000 + (int32_t)i * 10,
            600000, 600000, 1200000, 0
        };
        meter_live_batch_push(&cap.batch, 6u, 1000u,
                              1000000ull + (uint64_t)i * 1000ull, i, vals,
                              capture_flush_cb, &cap);
    }
    capture_flush_cb(&cap);

    assert(cap.last_fmt == 2u);
    assert(cap.frames == 4u);
    assert(cap.frame_pts[0] == 27u);
    assert(cap.frame_pts[1] == 27u);
    assert(cap.frame_pts[2] == 27u);
    assert(cap.frame_pts[3] == 19u);
    assert(cap.total_pts == 100u);
    for (uint32_t i = 0; i < 100u; i++) {
        assert(cap.decoded[i].ts_us == 1000000ull + (uint64_t)i * 1000ull);
        assert(cap.decoded[i].seq == i);
        assert(cap.decoded[i].values[0] == 5000000 + (int32_t)i * 100);
        assert(cap.decoded[i].values[1] == 1000000 + (int32_t)i * 10);
    }

    /* 2. Boundary flushes in fmt 2: dt > 65534, seq gap, ts rollback */
    memset(&cap, 0, sizeof(cap));
    int32_t v[6] = {5000000, 500000, 0, 0, 0, 0};
    meter_live_batch_push(&cap.batch, 6u, 50u, 100000ull, 10u, v, capture_flush_cb, &cap);
    meter_live_batch_push(&cap.batch, 6u, 50u, 120000ull, 11u, v, capture_flush_cb, &cap); /* dt=20000 fits */
    assert(cap.frames == 0u);
    meter_live_batch_push(&cap.batch, 6u, 50u, 200000ull, 12u, v, capture_flush_cb, &cap); /* dt=80000 > 65534 -> flush */
    assert(cap.frames == 1u && cap.frame_pts[0] == 2u);
    meter_live_batch_push(&cap.batch, 6u, 50u, 220000ull, 15u, v, capture_flush_cb, &cap); /* seq gap 12->15 -> flush */
    assert(cap.frames == 2u && cap.frame_pts[1] == 1u);
    meter_live_batch_push(&cap.batch, 6u, 50u, 210000ull, 16u, v, capture_flush_cb, &cap); /* ts rollback -> flush */
    assert(cap.frames == 3u && cap.frame_pts[2] == 1u);
    capture_flush_cb(&cap);
    assert(cap.frames == 4u && cap.total_pts == 5u);
    assert(cap.decoded[2].ts_us == 200000ull && cap.decoded[2].seq == 12u);
    assert(cap.decoded[3].ts_us == 220000ull && cap.decoded[3].seq == 15u);
    assert(cap.decoded[4].ts_us == 210000ull && cap.decoded[4].seq == 16u);

    /* 3. Slow rate (<= 10 SPS) selects fmt 1 and never splits on 100 ms dt */
    memset(&cap, 0, sizeof(cap));
    for (uint32_t i = 0; i < 10u; i++) {
        meter_live_batch_push(&cap.batch, 6u, 10u,
                              5000000ull + (uint64_t)i * 100000ull, i, v,
                              capture_flush_cb, &cap);
    }
    capture_flush_cb(&cap);
    assert(cap.last_fmt == 1u);
    assert(cap.frames == 1u && cap.frame_pts[0] == 10u);
    assert(cap.decoded[9].ts_us == 5900000ull && cap.decoded[9].seq == 9u);

    printf("PASS test_live_batch_v2_zero_drop\n");
}

static int s_psram_allocs = 0;
static int s_psram_frees = 0;
static void *host_psram_alloc(size_t n) { s_psram_allocs++; return malloc(n); }
static void  host_psram_free(void *p)   { if (p) { s_psram_frees++; free(p); } }

static void test_pd_flush_independence(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 512u;
    s_now_ms = 1000u;
    meter_log_fs_t fs = make_host_fs();
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    cfg.flush_ms = 500u;
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("55100");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    assert(st->pd_last_flush_ms == 1000u);

    /* Push 1 PD event (partial buffer, will wait for flush_ms) */
    meter_pd_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.ts_us = 1000000ull;
    ev.kind = METER_PD_EV_ATTACH;
    ev.cc_pin = 1u;
    assert(meter_log_push_pd(&lg, 1u, &ev) == 0);
    assert(st->pd_bytes_written == 0u);

    /* Trigger frequent .mlog flushes every 200 ms; they must NOT reset pd_last_flush_ms */
    uint32_t seq = 0u;
    for (int step = 0; step < 3; step++) {
        s_now_ms += 200u; /* 1200, 1400, 1600 */
        for (uint32_t k = 0; k < 140u; k++) {
            meter_sample_t smp;
            memset(&smp, 0, sizeof(smp));
            smp.ts_us = 1000000ull + (uint64_t)seq * 1000ull;
            smp.seq = seq++;
            smp.values[0] = 5000000;
            meter_log_push_samples(&lg, 1u, &smp, 1u);
        }
        meter_log_poll(&lg);
    }
    /* At t=1600 ms (600 ms since open >= 500 ms flush_ms), .mpd MUST have flushed! */
    assert(st->sd_bytes_written > 0u);
    assert(st->pd_bytes_written == sizeof(mpd_file_hdr_t) + sizeof(meter_pd_event_t));
    assert(st->pd_last_flush_ms == 1600u);

    meter_log_stream_close(&lg, 1u);
    meter_log_poll(&lg);
    meter_log_deinit(&lg);
    printf("PASS test_pd_flush_independence\n");
}

static void test_psram_alloc_and_burst_absorption(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 512u;
    s_now_ms = 5000u;
    s_psram_allocs = 0;
    s_psram_frees = 0;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;

    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    assert(lg.cfg.default_sps == 10u);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("66200");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    assert(st->sd_in_psram == 1u && st->sd_cap == METER_LOG_PSRAM_SD_CAP);
    assert(st->pd_sd_in_psram == 1u && st->pd_buf_cap == METER_LOG_PSRAM_PD_CAP);
    assert(st->ram_in_psram == 1u && st->ram_cap == METER_LOG_PSRAM_RAM_CAP);
    assert(st->pd_ring_in_psram == 1u && st->pd_cap == METER_LOG_PSRAM_PD_RAM);
    assert(st->mrol != NULL && st->mrol_in_psram == 1u);
    assert(s_psram_allocs == 8); /* sd_buf, sd_tx, pd_buf, pd_tx, ram_ring, pd_ring, mrol_tx, mrol_state */

    char mlog_path[128], mpd_path[128];
    snprintf(mlog_path, sizeof(mlog_path), "%s", st->mlog_path);
    snprintf(mpd_path, sizeof(mpd_path), "%s", st->mpd_path);

    /* Burst 1100 samples (>32 KiB) + 30 PD events (2.6 KiB) with ZERO meter_log_poll() -> 0 drops! */
    for (uint32_t i = 0; i < 1100u; i++) {
        meter_sample_t smp;
        memset(&smp, 0, sizeof(smp));
        smp.ts_us = 1000000ull + (uint64_t)i * 1000ull;
        smp.seq = i;
        smp.values[0] = 5000000 + (int32_t)i;
        assert(meter_log_push_samples(&lg, 1u, &smp, 1u) == 1);
    }
    for (uint32_t i = 0; i < 30u; i++) {
        meter_pd_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.ts_us = 1000000ull + (uint64_t)i * 10000ull;
        ev.kind = METER_PD_EV_MSG;
        ev.cc_pin = 2u;
        ev.data_len = 2u;
        ev.data[0] = (uint8_t)i;
        ev.data[1] = 0x55u;
        assert(meter_log_push_pd(&lg, 1u, &ev) == 0);
    }
    assert(lg.sd_drops == 0u);
    assert(meter_log_has_urgent_write(&lg) == 1);
    assert(st->ram_count == 1100u);
    assert(st->pd_count == 30u);

    /* Close drains entire PSRAM buffer and frees all PSRAM blocks cleanly */
    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); }
    assert(s_psram_frees == s_psram_allocs);

    /* Verify all 1100 samples and 30 PD events landed cleanly on disk */
    meter_log_query_res_t qres;
    assert(meter_log_query_file_sync(&fs, mlog_path, 0, 0, 100, 0, &qres, NULL) == 0);
    assert(qres.total_records == 1100u);
    meter_pd_query_res_t pdq;
    assert(meter_log_pd_query_file_sync(&fs, mpd_path, 0, 0, 16, 0, &pdq) == 0);
    assert(pdq.total_events == 30u);

    meter_log_deinit(&lg);
    assert(s_psram_frees == s_psram_allocs);
    printf("PASS test_psram_alloc_and_burst_absorption\n");
}

typedef struct {
    mrol_record_t recs[256];
    uint32_t      n;
} mrol_cap_t;

static void mrol_cap_cb(void *ctx, const mrol_record_t *r) {
    mrol_cap_t *c = (mrol_cap_t *)ctx;
    if (c->n < 256u) { c->recs[c->n++] = *r; }
}

static void test_mrol_all_tiers_and_1ms_spike_survival(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 512u;
    s_now_ms = 10000u;
    s_psram_allocs = 0;
    s_psram_frees = 0;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;

    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("MROL01");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    /* Before sps > 10 is reported, t100ms is inactive -> mask = 0x1D */
    assert(st->tiers_mask == (MLOG_TIER_BIT_RAW | MLOG_TIER_BIT_1S | MLOG_TIER_BIT_10S | MLOG_TIER_BIT_1M));

    /* Set 1000 SPS -> t100ms activates -> mask = 0x1F */
    meter_log_set_stream_sps(&lg, 1u, 1000u);
    assert(st->tiers_mask == 0x1Fu);

    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Push 65,000 samples (65 s at 1000 SPS) starting at t = 120.000000 s.
     * Inject a single 1 ms negative IBUS excursion (-2.5 A) at t = 150.123 s
     * and a single 1 ms positive VBUS spike (+20.5 V) at t = 165.678 s. */
    uint64_t base_ts = 120000000ull;
    for (uint32_t i = 0; i < 65000u; i++) {
        meter_sample_t smp;
        memset(&smp, 0, sizeof(smp));
        smp.ts_us = base_ts + (uint64_t)i * 1000ull;
        smp.seq = i;
        smp.values[0] = (i == 45678u) ? 20500000 : 5000000;
        smp.values[1] = (i == 30123u) ? -2500000 : 500000;
        smp.values[2] = 600000;
        smp.values[3] = 600000;
        smp.values[4] = 30000;
        assert(meter_log_push_samples(&lg, 1u, &smp, 1u) == 1);
        if ((i % 200u) == 199u) {
            s_now_ms += 200u;
            meter_log_poll(&lg);
        }
    }
    assert(lg.sd_drops == 0u);

    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); }
    assert(s_psram_frees == s_psram_allocs);

    /* Verify .m100ms, .m1s, .m10s, .m1m files and 1 ms spike survival into t1m! */
    char path[128];
    mrol_file_hdr_t hdr;
    mrol_cap_t cap;

    /* 1. t1m: 65 s starting at 120 s -> 2 buckets (idx 0 = 60000 samples, idx 1 = 5000 samples) */
    meter_log_build_tier_path(&lg, "MROL01", sid, MLOG_TIER_1M, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    int n1m = meter_log_mrol_read_file_sync(&fs, path, 0u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap);
    assert(n1m == 2 && cap.n == 2u);
    assert(hdr.magic == MROL_MAGIC && hdr.version == 1u && hdr.hdr_size == 64u);
    assert(hdr.tier_id == MLOG_TIER_1M && hdr.bucket_us == 60000000u && hdr.t0_us == 120000000ull);
    assert(hdr.n_channels == 5u && hdr.minmax_ch == 2u);
    assert(cap.recs[0].bucket_idx == 0u && cap.recs[0].count == 60000u);
    assert(cap.recs[0].max[0] == 20500000);  /* 1 ms VBUS spike survived into 1-minute rollup! */
    assert(cap.recs[0].min[0] == 5000000);
    assert(cap.recs[0].min[1] == -2500000);  /* 1 ms negative IBUS excursion survived into t1m! */
    assert(cap.recs[0].max[1] == 500000);
    /* Exact integer mean of bucket 0 VBUS: (59999*5000000 + 20500000) / 60000 = 5000258 */
    assert(cap.recs[0].mean[0] == 5000258);
    assert(cap.recs[1].bucket_idx == 1u && cap.recs[1].count == 5000u);
    assert(cap.recs[1].mean[0] == 5000000 && cap.recs[1].max[0] == 5000000);

    /* 2. t10s: 7 buckets (0..6); spike at i=45678 -> bucket 4, neg at i=30123 -> bucket 3 */
    meter_log_build_tier_path(&lg, "MROL01", sid, MLOG_TIER_10S, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    int n10s = meter_log_mrol_read_file_sync(&fs, path, 0u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap);
    assert(n10s == 7 && cap.n == 7u);
    assert(cap.recs[3].min[1] == -2500000 && cap.recs[3].count == 10000u);
    assert(cap.recs[4].max[0] == 20500000 && cap.recs[4].count == 10000u);

    /* 3. t1s: 65 buckets; O(1) direct probe at idx 45 finds VBUS spike */
    meter_log_build_tier_path(&lg, "MROL01", sid, MLOG_TIER_1S, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    int n1s = meter_log_mrol_read_file_sync(&fs, path, 45u, 45u, &hdr, mrol_cap_cb, &cap);
    assert(n1s == 1 && cap.recs[0].bucket_idx == 45u && cap.recs[0].max[0] == 20500000);
    assert(cap.recs[0].count == 1000u);

    /* 4. t100ms: 650 buckets; O(1) direct probe at idx 301 finds neg IBUS */
    meter_log_build_tier_path(&lg, "MROL01", sid, MLOG_TIER_100MS, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    int n100 = meter_log_mrol_read_file_sync(&fs, path, 301u, 301u, &hdr, mrol_cap_cb, &cap);
    assert(n100 == 1 && cap.recs[0].bucket_idx == 301u && cap.recs[0].min[1] == -2500000);
    assert(cap.recs[0].count == 100u);

    meter_log_deinit(&lg);
    printf("PASS test_mrol_all_tiers_and_1ms_spike_survival\n");
}

static void test_mrol_conditional_t100ms_and_sram_fallback(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 512u;
    s_now_ms = 20000u;

    /* Case A: PSRAM available, starts at 10 SPS (no t100ms), switches mid-session to 50 SPS */
    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("COND01");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    meter_log_set_stream_sps(&lg, 1u, 10u);
    assert((st->tiers_mask & MLOG_TIER_BIT_100MS) == 0u);

    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Push 5 samples in [10.0s .. 10.4s] at 10 SPS (VBUS = 5V) */
    for (uint32_t i = 0; i < 5u; i++) {
        meter_sample_t smp = { .ts_us = 10000000ull + (uint64_t)i * 100000ull, .seq = i,
                               .values = {5000000, 100000, 0, 0, 0} };
        meter_log_push_samples(&lg, 1u, &smp, 1u);
    }
    /* Mid-session rate switch 10 -> 50 SPS: t100ms lazily activates! */
    meter_log_set_stream_sps(&lg, 1u, 50u);
    assert((st->tiers_mask & MLOG_TIER_BIT_100MS) != 0u);
    /* Push 25 samples in [10.50s .. 10.98s] at 50 SPS (VBUS = 9V, one spike 12V) */
    for (uint32_t i = 0; i < 25u; i++) {
        meter_sample_t smp = { .ts_us = 10500000ull + (uint64_t)i * 20000ull, .seq = 5u + i,
                               .values = {i == 10u ? 12000000 : 9000000, 200000, 0, 0, 0} };
        meter_log_push_samples(&lg, 1u, &smp, 1u);
    }
    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); }

    /* Verify t1s bucket 0 has ALL 30 samples (5 from pre-switch + 25 from post-switch),
     * min=5V, max=12V, exact mean = (5*5M + 24*9M + 12M)/30 = 8,433,333 */
    char path[128];
    mrol_cap_t cap;
    mrol_file_hdr_t hdr;
    meter_log_build_tier_path(&lg, "COND01", sid, MLOG_TIER_1S, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    assert(meter_log_mrol_read_file_sync(&fs, path, 0u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap) == 1);
    assert(cap.recs[0].count == 30u);
    assert(cap.recs[0].min[0] == 5000000 && cap.recs[0].max[0] == 12000000);
    assert(cap.recs[0].mean[0] == 8433333);

    /* Verify .m100ms exists for the post-switch 5 buckets */
    meter_log_build_tier_path(&lg, "COND01", sid, MLOG_TIER_100MS, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    assert(meter_log_mrol_read_file_sync(&fs, path, 0u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap) == 5);
    meter_log_deinit(&lg);

    /* Case B: No PSRAM (SRAM fallback) -> skips t100ms even at 1000 SPS, writes t1s/t10s/t1m */
    meter_log_fs_t sram_fs = make_host_fs();
    meter_log_init(&lg, &sram_fs);
    meter_log_set_cfg(&lg, &cfg);
    meter_desc_t desc2 = make_km001_desc("SRAM01");
    st = meter_log_stream_open(&lg, 2u, &desc2);
    assert(st != NULL && st->mrol != NULL && st->mrol_in_psram == 0u);
    meter_log_set_stream_sps(&lg, 2u, 1000u);
    assert((st->tiers_mask & MLOG_TIER_BIT_100MS) == 0u);
    assert(st->tiers_mask == (MLOG_TIER_BIT_RAW | MLOG_TIER_BIT_1S | MLOG_TIER_BIT_10S | MLOG_TIER_BIT_1M));
    snprintf(sid, sizeof(sid), "%s", st->session_id);
    for (uint32_t i = 0; i < 30u; i++) {
        meter_sample_t smp = { .ts_us = 1000000ull + (uint64_t)i * 100000ull, .seq = i,
                               .values = {5000000, 300000, 0, 0, 0} };
        meter_log_push_samples(&lg, 2u, &smp, 1u);
    }
    meter_log_stream_close(&lg, 2u);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); }

    struct stat fst;
    meter_log_build_tier_path(&lg, "SRAM01", sid, MLOG_TIER_100MS, path, sizeof(path));
    assert(stat(path, &fst) != 0); /* no .m100ms in SRAM fallback */
    meter_log_build_tier_path(&lg, "SRAM01", sid, MLOG_TIER_1S, path, sizeof(path));
    assert(stat(path, &fst) == 0); /* .m1s written cleanly */
    meter_log_deinit(&lg);
    printf("PASS test_mrol_conditional_t100ms_and_sram_fallback\n");
}

static void test_mrol_pause_sparse_probe_and_ram_tail(const char *root_dir) {
    s_async_mode = 0;
    s_max_write_chunk = 512u;
    s_now_ms = 30000u;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("PAUSE01");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Push 10 s of samples (t = 100..109 s, bucket_idx 0..9) */
    for (uint32_t s = 0; s < 10u; s++) {
        meter_sample_t smp = { .ts_us = (100ull + s) * 1000000ull, .seq = s,
                               .values = {5000000 + (int32_t)s * 10000, 100000, 0, 0, 0} };
        meter_log_push_samples(&lg, 1u, &smp, 1u);
    }
    /* Pause -> flush completed buckets, then resume 500 s later (t = 610..615 s, bucket_idx 510..515) */
    assert(meter_log_rec_control(&lg, 1u, MLOG_ACT_PAUSE) == 0);
    meter_log_poll(&lg);
    assert(meter_log_rec_control(&lg, 1u, MLOG_ACT_RESUME) == 0);
    for (uint32_t s = 0; s < 6u; s++) {
        meter_sample_t smp = { .ts_us = (610ull + s) * 1000000ull, .seq = 10u + s,
                               .values = {9000000 + (int32_t)s * 10000, 200000, 0, 0, 0} };
        meter_log_push_samples(&lg, 1u, &smp, 1u);
    }

    /* Before closing: verify RAM tail returns unflushed buckets + live open accumulator! */
    uint64_t t0_live = 0u;
    uint32_t disk_recs = 0u;
    assert(meter_log_mrol_stream_info(st, MLOG_TIER_1S, &t0_live, &disk_recs) == 1);
    assert(t0_live == 100000000ull);
    mrol_cap_t tail;
    memset(&tail, 0, sizeof(tail));
    uint32_t got_tail = meter_log_mrol_ram_tail(st, MLOG_TIER_1S, 510u, 0xFFFFFFFFu, mrol_cap_cb, &tail);
    assert(got_tail == 6u && tail.n == 6u);
    assert(tail.recs[0].bucket_idx == 510u && tail.recs[0].mean[0] == 9000000);
    assert(tail.recs[5].bucket_idx == 515u && tail.recs[5].mean[0] == 9050000);

    /* Also verify live t1m open accumulator synthesizes from finer tier open bucket! */
    memset(&tail, 0, sizeof(tail));
    uint32_t got_1m = meter_log_mrol_ram_tail(st, MLOG_TIER_1M, 0u, 0xFFFFFFFFu, mrol_cap_cb, &tail);
    assert(got_1m >= 2u); /* bucket 1 (t=100s) and bucket 10 (t=610s) */

    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); }

    /* Verify on-disk .m1s is strictly sparse (16 records: 0..9 and 510..515, zero empty buckets) */
    char path[128];
    mrol_file_hdr_t hdr;
    mrol_cap_t cap;
    meter_log_build_tier_path(&lg, "PAUSE01", sid, MLOG_TIER_1S, path, sizeof(path));
    memset(&cap, 0, sizeof(cap));
    assert(meter_log_mrol_read_file_sync(&fs, path, 0u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap) == 16);
    assert(cap.recs[9].bucket_idx == 9u && cap.recs[10].bucket_idx == 510u && cap.recs[15].bucket_idx == 515u);

    /* Probe inside pause gap (start=250) -> lands cleanly on 510 */
    memset(&cap, 0, sizeof(cap));
    assert(meter_log_mrol_read_file_sync(&fs, path, 250u, 0xFFFFFFFFu, &hdr, mrol_cap_cb, &cap) == 6);
    assert(cap.recs[0].bucket_idx == 510u);

    /* Probe after pause gap (start=512) -> binary search fallback lands cleanly on 512 */
    memset(&cap, 0, sizeof(cap));
    assert(meter_log_mrol_read_file_sync(&fs, path, 512u, 514u, &hdr, mrol_cap_cb, &cap) == 3);
    assert(cap.recs[0].bucket_idx == 512u && cap.recs[2].bucket_idx == 514u);

    meter_log_deinit(&lg);
    printf("PASS test_mrol_pause_sparse_probe_and_ram_tail\n");
}

static void test_mrol_dir_scan_and_6file_quota_delete(const char *root_dir) {
    s_async_mode = 1;
    s_max_write_chunk = 512u;
    s_now_ms = 40000u;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    /* 1. Record a session that produces ALL 6 files (.mlog, .mpd, .m100ms, .m1s, .m10s, .m1m) */
    meter_desc_t desc = make_km001_desc("DEL6");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    meter_log_set_stream_sps(&lg, 1u, 1000u);
    char sid_full[32];
    snprintf(sid_full, sizeof(sid_full), "%s", st->session_id);

    meter_sample_t smp = { .ts_us = 1000000ull, .seq = 0, .values = {5000000, 100000, 0, 0, 0} };
    meter_log_push_samples(&lg, 1u, &smp, 1u);
    meter_pd_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.ts_us = 1000000ull; ev.kind = METER_PD_EV_ATTACH;
    meter_log_push_pd(&lg, 1u, &ev);
    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 128; k++) { meter_log_poll(&lg); pump_deferred(); }

    /* Verify all 6 files exist on disk */
    const char *exts[6] = { ".mlog", ".mpd", ".m100ms", ".m1s", ".m10s", ".m1m" };
    struct stat fst;
    for (int e = 0; e < 6; e++) {
        char p[160];
        snprintf(p, sizeof(p), "%s/DEL6/%s%s", root_dir, sid_full, exts[e]);
        assert(stat(p, &fst) == 0);
    }

    /* 2. Create a legacy raw-only .mlog file alongside it */
    char leg_path[160];
    snprintf(leg_path, sizeof(leg_path), "%s/DEL6/legacy_raw.mlog", root_dir);
    FILE *lf = fopen(leg_path, "wb");
    assert(lf != NULL);
    mlog_file_hdr_t lhdr;
    memset(&lhdr, 0, sizeof(lhdr));
    lhdr.magic = MLOG_MAGIC; lhdr.version = MLOG_VERSION;
    lhdr.hdr_size = sizeof(lhdr); lhdr.n_channels = 2u; lhdr.rec_size = 20u;
    fwrite(&lhdr, 1, sizeof(lhdr), lf);
    fclose(lf);

    meter_log_deinit(&lg);

    /* 3. Fresh logger scans directory: verify tiers_mask & rollup_bytes */
    meter_log_init(&lg, &fs);
    meter_log_set_cfg(&lg, &cfg);
    meter_log_request_scan(&lg);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); pump_deferred(); }

    int found_full = 0, found_leg = 0;
    for (uint32_t i = 0; i < lg.n_sessions; i++) {
        if (strcmp(lg.sessions[i].session_id, sid_full) == 0) {
            assert(lg.sessions[i].tiers_mask == 0x1Fu);
            assert(lg.sessions[i].rollup_bytes > 0u);
            assert(lg.sessions[i].has_pd == 1u);
            found_full = 1;
        } else if (strcmp(lg.sessions[i].session_id, "legacy_raw") == 0) {
            assert(lg.sessions[i].tiers_mask == MLOG_TIER_BIT_RAW);
            assert(lg.sessions[i].rollup_bytes == 0u);
            found_leg = 1;
        }
    }
    assert(found_full == 1 && found_leg == 1);

    /* 4. Async delete of 6-file session removes ALL 6 files cleanly */
    assert(meter_log_delete_session(&lg, "DEL6", sid_full) == 0);
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(lg.del_pending == 0u && lg.del_q_cnt == 0u);
    for (int e = 0; e < 6; e++) {
        char p[160];
        snprintf(p, sizeof(p), "%s/DEL6/%s%s", root_dir, sid_full, exts[e]);
        assert(stat(p, &fst) != 0);
    }
    /* Legacy session still intact */
    assert(stat(leg_path, &fst) == 0);

    s_async_mode = 0;
    meter_log_deinit(&lg);
    printf("PASS test_mrol_dir_scan_and_6file_quota_delete\n");
}

static void test_stop_zero_writes_restart_rotation_meta_and_rename(const char *root_dir, int async_mode) {
    s_async_mode = async_mode;
    s_max_write_chunk = 512u;
    s_now_ms = 50000u;
    s_unix_s = 1798900000LL;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    meter_desc_t desc = make_km001_desc("ROT01");
    desc.caps |= METER_CAP_PD;
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    meter_log_set_stream_sps(&lg, 1u, 10u);
    char sid_a[32];
    snprintf(sid_a, sizeof(sid_a), "%s", st->session_id);

    /* 1. Push 25 samples + 2 PD events + energy while recording */
    for (uint32_t i = 0; i < 25u; i++) {
        meter_sample_t s = { .ts_us = (1000ull + i) * 100000ull, .seq = i,
                             .values = { 5000000, 1000000, 0, 0, 0 } };
        meter_log_push_samples(&lg, 1u, &s, 1u);
    }
    meter_pd_event_t pev;
    memset(&pev, 0, sizeof(pev));
    pev.ts_us = 100500000ull;
    pev.kind = METER_PD_EV_MSG;
    pev.data_len = 2u;
    pev.data[0] = 0x41;
    pev.data[1] = 0x00;
    meter_log_push_pd(&lg, 1u, &pev);
    meter_log_set_stream_energy(&lg, 1u, 1234567890LL, 45678900LL);

    /* 2. Stop & Save -> drain all files completely */
    assert(meter_log_rec_control(&lg, 1u, MLOG_ACT_STOP) == 0);
    assert(st->rec_state == MLOG_REC_STOPPED);
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(meter_log_stream_is_flushing(&lg, 1u) == 0);

    char path_a_mlog[160], path_a_mpd[160], path_a_m1s[160], path_a_meta[160];
    snprintf(path_a_mlog, sizeof(path_a_mlog), "%s/ROT01/%s.mlog", root_dir, sid_a);
    snprintf(path_a_mpd,  sizeof(path_a_mpd),  "%s/ROT01/%s.mpd",  root_dir, sid_a);
    snprintf(path_a_m1s,  sizeof(path_a_m1s),  "%s/ROT01/%s.m1s",  root_dir, sid_a);
    snprintf(path_a_meta, sizeof(path_a_meta), "%s/ROT01/%s.meta", root_dir, sid_a);
    struct stat sa_mlog, sa_mpd, sa_m1s, sa_meta;
    assert(stat(path_a_mlog, &sa_mlog) == 0 && sa_mlog.st_size > (off_t)sizeof(mlog_file_hdr_t));
    assert(stat(path_a_mpd,  &sa_mpd)  == 0 && sa_mpd.st_size  > (off_t)sizeof(mpd_file_hdr_t));
    assert(stat(path_a_m1s,  &sa_m1s)  == 0 && sa_m1s.st_size  > (off_t)sizeof(mrol_file_hdr_t));
    assert(stat(path_a_meta, &sa_meta) == 0 && sa_meta.st_size > 10);

    /* 3. Push 100 MORE samples + PD + energy while STOPPED -> ZERO bytes appended to file A! */
    for (uint32_t i = 0; i < 100u; i++) {
        meter_sample_t s = { .ts_us = (2000ull + i) * 100000ull, .seq = 100u + i,
                             .values = { 9000000, 2000000, 0, 0, 0 } };
        meter_log_push_samples(&lg, 1u, &s, 1u);
    }
    meter_log_push_pd(&lg, 1u, &pev);
    meter_log_set_stream_energy(&lg, 1u, 9999999999LL, 88888888LL);
    s_now_ms += 5000u;
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); pump_deferred(); }

    struct stat sa2_mlog, sa2_mpd, sa2_m1s, sa2_meta;
    assert(stat(path_a_mlog, &sa2_mlog) == 0 && sa2_mlog.st_size == sa_mlog.st_size);
    assert(stat(path_a_mpd,  &sa2_mpd)  == 0 && sa2_mpd.st_size  == sa_mpd.st_size);
    assert(stat(path_a_m1s,  &sa2_m1s)  == 0 && sa2_m1s.st_size  == sa_m1s.st_size);
    assert(stat(path_a_meta, &sa2_meta) == 0 && sa2_meta.st_size == sa_meta.st_size);
    assert(st->energy_nwh == 1234567890LL);

    /* 4. Start fresh session -> rotates to brand-new file B, clears RAM rings & resets energy */
    assert(meter_log_rec_control(&lg, 1u, MLOG_ACT_START) == 0);
    for (int k = 0; k < 32; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(st->rec_state == MLOG_REC_RECORDING);
    assert(strcmp(st->session_id, sid_a) != 0);
    assert(st->ram_count == 0u && st->pd_count == 0u && st->total_samples == 0u);
    assert(st->energy_nwh == 0 && st->charge_nah == 0);
    char sid_b[32];
    snprintf(sid_b, sizeof(sid_b), "%s", st->session_id);

    /* Push samples into session B, then call atomic MLOG_ACT_RESTART WHILE flushing -> rotates cleanly to C! */
    for (uint32_t i = 0; i < 15u; i++) {
        meter_sample_t s = { .ts_us = (5000ull + i) * 100000ull, .seq = 500u + i,
                             .values = { 12000000, 500000, 0, 0, 0 } };
        meter_log_push_samples(&lg, 1u, &s, 1u);
    }
    meter_log_set_stream_energy(&lg, 1u, 500000000LL, 20000000LL);
    assert(meter_log_rec_control(&lg, 1u, MLOG_ACT_RESTART) == 0);
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(st->rec_state == MLOG_REC_RECORDING);
    assert(strcmp(st->session_id, sid_a) != 0 && strcmp(st->session_id, sid_b) != 0);
    assert(st->energy_nwh == 0 && st->ram_count == 0u);
    char sid_c[32];
    snprintf(sid_c, sizeof(sid_c), "%s", st->session_id);

    /* File A STILL untouched! */
    assert(stat(path_a_mlog, &sa2_mlog) == 0 && sa2_mlog.st_size == sa_mlog.st_size);
    /* File B has its 15 samples + .meta! */
    char path_b_mlog[160], path_b_meta[160];
    snprintf(path_b_mlog, sizeof(path_b_mlog), "%s/ROT01/%s.mlog", root_dir, sid_b);
    snprintf(path_b_meta, sizeof(path_b_meta), "%s/ROT01/%s.meta", root_dir, sid_b);
    struct stat sb;
    assert(stat(path_b_mlog, &sb) == 0 && sb.st_size == (off_t)(sizeof(mlog_file_hdr_t) + 15u * meter_log_record_size(5u)));
    assert(stat(path_b_meta, &sb) == 0 && sb.st_size > 10);

    /* 5. Rename refuses active session C, succeeds on stopped session A */
    char clean[32];
    assert(meter_log_rename_session(&lg, "ROT01", sid_c, "nope", clean, sizeof(clean)) == -10);
    assert(meter_log_rename_session(&lg, "ROT01", sid_a, "  charge test! ", clean, sizeof(clean)) == 0);
    assert(strcmp(clean, "charge_test_") == 0);
    for (int k = 0; k < 64; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(lg.ren_pending == 0u);

    /* Verify old A files gone and renamed files exist */
    assert(stat(path_a_mlog, &sb) != 0);
    char path_ren_mlog[160], path_ren_meta[160];
    snprintf(path_ren_mlog, sizeof(path_ren_mlog), "%s/ROT01/charge_test_.mlog", root_dir);
    snprintf(path_ren_meta, sizeof(path_ren_meta), "%s/ROT01/charge_test_.meta", root_dir);
    assert(stat(path_ren_mlog, &sb) == 0 && sb.st_size == sa_mlog.st_size);
    assert(stat(path_ren_meta, &sb) == 0);

    /* 6. Fresh logger scans directory and hydrates persisted Wh from .meta! */
    meter_log_deinit(&lg);
    meter_log_init(&lg, &fs);
    meter_log_set_cfg(&lg, &cfg);
    meter_log_request_scan(&lg);
    for (int k = 0; k < 128; k++) { meter_log_poll(&lg); pump_deferred(); }

    int found_a = 0, found_b = 0;
    for (uint32_t i = 0; i < lg.n_sessions; i++) {
        if (strcmp(lg.sessions[i].session_id, "charge_test_") == 0) {
            assert(lg.sessions[i].has_energy == 1u);
            assert(lg.sessions[i].energy_nwh == 1234567890LL);
            assert(lg.sessions[i].charge_nah == 45678900LL);
            found_a = 1;
        } else if (strcmp(lg.sessions[i].session_id, sid_b) == 0) {
            assert(lg.sessions[i].has_energy == 1u);
            assert(lg.sessions[i].energy_nwh == 500000000LL);
            found_b = 1;
        }
    }
    assert(found_a == 1 && found_b == 1);

    /* 7. Session table cap eviction: fill to METER_LOG_MAX_SESSIONS, new active session still fits */
    while (lg.n_sessions < METER_LOG_MAX_SESSIONS) {
        meter_log_session_t *se = &lg.sessions[lg.n_sessions++];
        memset(se, 0, sizeof(*se));
        snprintf(se->serial, sizeof(se->serial), "ROT01");
        snprintf(se->session_id, sizeof(se->session_id), "old_%u", (unsigned)lg.n_sessions);
        se->on_sd = 1u;
    }
    meter_log_stream_t *st2 = meter_log_stream_open(&lg, 2u, &desc);
    assert(st2 != NULL);
    int found_new = 0;
    for (uint32_t i = 0; i < lg.n_sessions; i++) {
        if (strcmp(lg.sessions[i].session_id, st2->session_id) == 0 && lg.sessions[i].active) {
            found_new = 1;
        }
    }
    assert(found_new == 1);

    s_async_mode = 0;
    meter_log_deinit(&lg);
    printf("PASS test_stop_zero_writes_restart_rotation_meta_and_rename (async=%d)\n", async_mode);
}

static void test_legacy_mrol_wh_and_duration_hydration(const char *root_dir, int async_mode) {
    s_async_mode = async_mode;
    s_max_write_chunk = 512u;
    s_now_ms = 60000u;
    s_unix_s = 1798910000LL;

    meter_log_fs_t fs = make_host_fs();
    fs.psram_alloc = host_psram_alloc;
    fs.psram_free  = host_psram_free;
    meter_logger_t lg;
    meter_log_init(&lg, &fs);
    meter_log_cfg_t cfg = lg.cfg;
    snprintf(cfg.root_dir, sizeof(cfg.root_dir), "%s", root_dir);
    meter_log_set_cfg(&lg, &cfg);

    /* Record 120 seconds at 10 V * 1 A = 10 W -> expected 0.3333 Wh (333,333,333 nWh) */
    meter_desc_t desc = make_km001_desc("LEG01");
    meter_log_stream_t *st = meter_log_stream_open(&lg, 1u, &desc);
    assert(st != NULL);
    meter_log_set_stream_sps(&lg, 1u, 10u);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    for (uint32_t s = 0; s < 120u; s++) {
        meter_sample_t smp = { .ts_us = (1000ull + s) * 1000000ull, .seq = s,
                               .values = { 10000000, 1000000, 0, 0, 0 } };
        meter_log_push_samples(&lg, 1u, &smp, 1u);
    }
    meter_log_stream_close(&lg, 1u);
    for (int k = 0; k < 128; k++) { meter_log_poll(&lg); pump_deferred(); }
    meter_log_deinit(&lg);

    /* Delete the .meta file to simulate a legacy SD recording created before .meta existed */
    char meta_path[160];
    snprintf(meta_path, sizeof(meta_path), "%s/LEG01/%s.meta", root_dir, sid);
    (void)unlink(meta_path);

    /* Fresh logger scans directory: MUST hydrate duration & Wh from coarsest MROL tier (.m1m) */
    meter_log_init(&lg, &fs);
    meter_log_set_cfg(&lg, &cfg);
    meter_log_request_scan(&lg);
    for (int k = 0; k < 128; k++) { meter_log_poll(&lg); pump_deferred(); }
    assert(lg.scan_active == 0u && lg.meta_scan_active == 0u);

    int found = 0;
    for (uint32_t i = 0; i < lg.n_sessions; i++) {
        if (strcmp(lg.sessions[i].session_id, sid) == 0) {
            found = 1;
            assert(lg.sessions[i].has_meta == 0u);
            assert(lg.sessions[i].has_energy == 1u);
            assert(lg.sessions[i].meta_checked == 1u);
            uint64_t dur_s = (lg.sessions[i].t_end_us - lg.sessions[i].t_start_us) / 1000000ull;
            assert(dur_s >= 120ull && dur_s <= 180ull);
            /* 10 V * 1 A over 2-3 minute buckets -> ~0.33-0.50 Wh (positive & realistic) */
            assert(lg.sessions[i].energy_nwh >= 300000000LL && lg.sessions[i].energy_nwh <= 550000000LL);
            assert(lg.sessions[i].sample_count == 120u);
        }
    }
    assert(found == 1);

    s_async_mode = 0;
    meter_log_deinit(&lg);
    printf("PASS test_legacy_mrol_wh_and_duration_hydration (async=%d)\n", async_mode);
}

int main(void) {
    char tmp_sync[]  = "/tmp/mlog_test_sync_XXXXXX";
    char tmp_async[] = "/tmp/mlog_test_async_XXXXXX";
    char tmp_quota[] = "/tmp/mlog_test_quota_XXXXXX";
    char tmp_minf[]  = "/tmp/mlog_test_minf_XXXXXX";
    char tmp_pdi[]   = "/tmp/mlog_test_pdi_XXXXXX";
    char tmp_psram[] = "/tmp/mlog_test_psram_XXXXXX";
    char tmp_mrol1[] = "/tmp/mlog_test_mrol1_XXXXXX";
    char tmp_mrol2[] = "/tmp/mlog_test_mrol2_XXXXXX";
    char tmp_mrol3[] = "/tmp/mlog_test_mrol3_XXXXXX";
    char tmp_mrol4[] = "/tmp/mlog_test_mrol4_XXXXXX";
    char tmp_rot0[]  = "/tmp/mlog_test_rot0_XXXXXX";
    char tmp_rot1[]  = "/tmp/mlog_test_rot1_XXXXXX";
    char tmp_leg0[]  = "/tmp/mlog_test_leg0_XXXXXX";
    char tmp_leg1[]  = "/tmp/mlog_test_leg1_XXXXXX";
    assert(mkdtemp(tmp_sync) != NULL);
    assert(mkdtemp(tmp_async) != NULL);
    assert(mkdtemp(tmp_quota) != NULL);
    assert(mkdtemp(tmp_minf) != NULL);
    assert(mkdtemp(tmp_pdi) != NULL);
    assert(mkdtemp(tmp_psram) != NULL);
    assert(mkdtemp(tmp_mrol1) != NULL);
    assert(mkdtemp(tmp_mrol2) != NULL);
    assert(mkdtemp(tmp_mrol3) != NULL);
    assert(mkdtemp(tmp_mrol4) != NULL);
    assert(mkdtemp(tmp_rot0) != NULL);
    assert(mkdtemp(tmp_rot1) != NULL);
    assert(mkdtemp(tmp_leg0) != NULL);
    assert(mkdtemp(tmp_leg1) != NULL);

    test_base64_vectors();
    test_mlog_write_seek_decimate_and_paginate(tmp_sync, 0);
    test_mlog_write_seek_decimate_and_paginate(tmp_async, 1);
    test_quota_rotation(tmp_quota);
    test_min_free_pct_and_async_del_queue(tmp_minf);
    test_live_batch_v2_zero_drop();
    test_pd_flush_independence(tmp_pdi);
    test_psram_alloc_and_burst_absorption(tmp_psram);
    test_mrol_all_tiers_and_1ms_spike_survival(tmp_mrol1);
    test_mrol_conditional_t100ms_and_sram_fallback(tmp_mrol2);
    test_mrol_pause_sparse_probe_and_ram_tail(tmp_mrol3);
    test_mrol_dir_scan_and_6file_quota_delete(tmp_mrol4);
    test_stop_zero_writes_restart_rotation_meta_and_rename(tmp_rot0, 0);
    test_stop_zero_writes_restart_rotation_meta_and_rename(tmp_rot1, 1);
    test_legacy_mrol_wh_and_duration_hydration(tmp_leg0, 0);
    test_legacy_mrol_wh_and_duration_hydration(tmp_leg1, 1);

    printf("ALL meter_log host tests PASSED!\n");
    return 0;
}
